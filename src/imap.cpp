#include "imap.h"
#include "config.h"
#include "store.h"
#include <SD_MMC.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <Preferences.h>
#include <vector>
#include <ctype.h>
#include <stdlib.h>

namespace {

const uint32_t IO_TIMEOUT_MS = 8000;

// ------------------------- base64 / mime -------------------------
String b64Decode(const String& in, bool* ok = nullptr) {
  static const int8_t T[256] = {
    -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1, -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
    -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,62,-1,-1,-1,63, 52,53,54,55,56,57,58,59,60,61,-1,-1,-1,-1,-1,-1,
    -1, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9,10,11,12,13,14, 15,16,17,18,19,20,21,22,23,24,25,-1,-1,-1,-1,-1,
    -1,26,27,28,29,30,31,32,33,34,35,36,37,38,39,40, 41,42,43,44,45,46,47,48,49,50,51,-1,-1,-1,-1,-1,
    -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1, -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
    -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1, -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
    -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1, -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
    -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1, -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
  };
  String out;
  out.reserve(in.length() * 3 / 4 + 4);
  uint32_t acc = 0;
  int bits = 0;
  bool good = true;
  for (int i = 0; i < (int)in.length(); i++) {
    unsigned char c = (unsigned char)in[i];
    if (c == '=') break;
    int v = T[c];
    if (v < 0) continue;
    acc = (acc << 6) | (uint32_t)v;
    bits += 6;
    if (bits >= 8) {
      bits -= 8;
      out += (char)((acc >> bits) & 0xFF);
    }
  }
  if (ok) *ok = good && out.length() > 0;
  return out;
}

String decodeRfc2047(const String& s) {
  String out;
  int p = 0;
  while (p < (int)s.length()) {
    int a = s.indexOf("=?", p);
    if (a < 0) { out += s.substring(p); break; }
    out += s.substring(p, a);
    int q1 = s.indexOf('?', a + 2);
    int q2 = q1 >= 0 ? s.indexOf('?', q1 + 1) : -1;
    int end = q2 >= 0 ? s.indexOf("?=", q2 + 1) : -1;
    if (q1 < 0 || q2 < 0 || end < 0) { out += s.substring(a); break; }
    String charset = s.substring(a + 2, q1);
    charset.toLowerCase();
    char enc = (q2 > q1 + 1) ? s[q1 + 1] : 'B';
    String data = s.substring(q2 + 1, end);
    // 仅解码 UTF-8 / ASCII；GBK 等需要码表，保留原文避免乱码
    bool utf8 = (charset.indexOf("utf-8") >= 0 || charset.indexOf("utf8") >= 0 ||
                 charset.indexOf("ascii") >= 0 || charset.indexOf("us-ascii") >= 0);
    if (utf8) {
      if (enc == 'B' || enc == 'b') {
        out += b64Decode(data);
      } else {
        String t;
        for (int i = 0; i < (int)data.length(); i++) {
          char c = data[i];
          if (c == '_') t += ' ';
          else if (c == '=' && i + 2 < (int)data.length()) {
            char h[3] = {data[i + 1], data[i + 2], 0};
            t += (char)strtol(h, nullptr, 16);
            i += 2;
          } else t += c;
        }
        out += t;
      }
    } else {
      out += s.substring(a, end + 2);
    }
    p = end + 2;
  }
  return out;
}

String decodeQuotedPrintable(const String& in) {
  String out;
  for (int i = 0; i < (int)in.length(); i++) {
    char c = in[i];
    if (c == '=') {
      if (i + 2 < (int)in.length() && in[i + 1] == '\r' && in[i + 2] == '\n') { i += 2; continue; }
      if (i + 1 < (int)in.length() && in[i + 1] == '\n') { i += 1; continue; }
      if (i + 2 < (int)in.length()) {
        char h[3] = {in[i + 1], in[i + 2], 0};
        char* ep = nullptr;
        long v = strtol(h, &ep, 16);
        if (ep && *ep == 0) { out += (char)v; i += 2; continue; }
      }
    }
    out += c;
  }
  return out;
}

String sanitizeText(String s, size_t maxBytes) {
  String out;
  out.reserve(min((int)s.length(), (int)maxBytes) + 16);
  for (int i = 0; i < (int)s.length() && out.length() < maxBytes; i++) {
    uint8_t c = (uint8_t)s[i];
    if (c == '\r') continue;
    if (c == '\n') { out += '\n'; continue; }
    if (c == '\t') { out += ' '; continue; }
    if (c < 0x20 || c == 0x7F) continue;
    out += (char)c;
  }
  return out;
}

// ------------------------- IMAP 通信 -------------------------
struct Imap {
  WiFiClientSecure client;
  String buf;
  int pos = 0;
  int tagNo = 0;

  bool connect(const MailConfig& cfg, String& err) {
    if (WiFi.status() != WL_CONNECTED) { err = "未连接 WiFi"; return false; }
    if (cfg.host.length() == 0 || cfg.user.length() == 0) { err = "请先填写邮箱配置"; return false; }
    client.setInsecure();
    client.setTimeout(IO_TIMEOUT_MS);
    uint32_t t0 = millis();
    while (!client.connect(cfg.host.c_str(), cfg.port ? cfg.port : 993)) {
      if (millis() - t0 > 9000) { err = "连接服务器失败"; return false; }
      delay(50);
    }
    String line;
    if (!readLine(line, 6000) || !line.startsWith("* OK")) {
      err = "IMAP 握手失败";
      client.stop();
      return false;
    }
    return true;
  }

  bool fill(uint32_t timeoutMs) {
    uint32_t t0 = millis();
    while (millis() - t0 < timeoutMs) {
      int av = client.available();
      if (av > 0) {
        char tmp[128];
        int want = av > (int)sizeof(tmp) ? (int)sizeof(tmp) : av;
        int n = client.read((uint8_t*)tmp, want);
        if (n > 0) {
          if (pos > 512) { buf.remove(0, pos); pos = 0; }
          for (int i = 0; i < n; i++) buf += tmp[i];
          return true;
        }
      }
      if (!client.connected() && client.available() <= 0) {
        // 仍有缓冲则继续读，否则结束
        if (buf.length() - pos == 0) return false;
      }
      delay(1);
    }
    return false;
  }

  // 读一行（不含 CRLF），超时/断连返回 false（line 里保留已有内容）
  bool readLine(String& line, uint32_t timeoutMs) {
    line = "";
    uint32_t t0 = millis();
    while (millis() - t0 < timeoutMs) {
      while (pos < (int)buf.length()) {
        char c = buf[pos++];
        if (c == '\n') {
          if (line.endsWith("\r")) line.remove(line.length() - 1);
          return true;
        }
        line += c;
      }
      if (!fill(timeoutMs > 200 ? 200 : timeoutMs)) {
        if (!client.connected()) return line.length() > 0;
      }
    }
    return false;
  }

  bool readExact(String& out, int n, uint32_t timeoutMs) {
    out = "";
    uint32_t t0 = millis();
    while ((int)out.length() < n && millis() - t0 < timeoutMs) {
      while (pos < (int)buf.length() && (int)out.length() < n) out += buf[pos++];
      if ((int)out.length() >= n) break;
      if (!fill(200) && !client.connected()) break;
    }
    return (int)out.length() == n;
  }

  String tag() {
    char b[16];
    snprintf(b, sizeof(b), "a%d", ++tagNo);
    return String(b);
  }

  // 发送命令并等待 tag 响应，收集 * EXISTS 数量
  bool command(const String& cmd, const String& tag, int* existsOut, String& err) {
    client.print(cmd);
    client.print("\r\n");
    uint32_t t0 = millis();
    while (millis() - t0 < 12000) {
      String line;
      if (!readLine(line, 3000)) {
        if (!client.connected()) break;
        continue;
      }
      if (existsOut && line.startsWith("* ") && line.indexOf(" EXISTS") > 0) {
        *existsOut = line.substring(2).toInt();
      }
      if (line.startsWith(tag + " ")) {
        if (line.indexOf(" OK") > 0) return true;
        err = line;
        return false;
      }
    }
    err = "服务器响应超时";
    return false;
  }

  void logout() {
    String t = tag();
    client.print(t + " LOGOUT\r\n");
    client.stop();
  }
};

String quoteImap(const String& s) {
  String o = "\"";
  for (int i = 0; i < (int)s.length(); i++) {
    char c = s[i];
    if (c == '"' || c == '\\') o += '\\';
    o += c;
  }
  o += '"';
  return o;
}

void parseHeaders(const String& block, MailHeader& h) {
  h.from = "";
  h.subject = "";
  h.date = "";
  int p = 0;
  String from, subject, date;
  String curKey;
  String curVal;
  auto flush = [&]() {
    if (curKey == "from") from = curVal;
    else if (curKey == "subject") subject = curVal;
    else if (curKey == "date") date = curVal;
  };
  while (p <= (int)block.length()) {
    int nl = block.indexOf('\n', p);
    if (nl < 0) nl = (int)block.length();
    String line = block.substring(p, nl);
    if (line.endsWith("\r")) line.remove(line.length() - 1);
    p = nl + 1;
    if (line.length() == 0) break;
    if (line[0] == ' ' || line[0] == '\t') {
      if (curKey.length()) curVal += " " + line;
      continue;
    }
    flush();
    int c = line.indexOf(':');
    if (c <= 0) { curKey = ""; curVal = ""; continue; }
    curKey = line.substring(0, c);
    curKey.toLowerCase();
    curVal = line.substring(c + 1);
    curVal.trim();
  }
  flush();
  h.from = decodeRfc2047(from);
  h.subject = decodeRfc2047(subject);
  h.date = date;
}

int literalSize(const String& line) {
  int a = line.lastIndexOf('{');
  int b = line.lastIndexOf('}');
  if (a < 0 || b <= a) return -1;
  String n = line.substring(a + 1, b);
  for (int i = 0; i < (int)n.length(); i++) if (!isdigit((unsigned char)n[i])) return -1;
  return n.toInt();
}

}  // namespace

// 配置以 SD 卡 /mail.txt 为准（4 行：host / port / user / pass），NVS 作兜底
static const char* kMailCfgFile = "/.act.data/mail.txt";

static String mailCleanLine(const String& s) {
  String o;
  for (int i = 0; i < (int)s.length(); i++) {
    if (s[i] == '\n' || s[i] == '\r') break;
    o += s[i];
  }
  o.trim();
  return o;
}

void mailLoadConfig(MailConfig& cfg) {
  Preferences p;
  p.begin("mail", true);
  cfg.host = p.getString("host", "imap.qq.com");
  cfg.port = (uint16_t)p.getUShort("port", 993);
  cfg.user = p.getString("user", "");
  cfg.pass = p.getString("pass", "");
  p.end();
  if (sdReady()) {
    String txt;
    if (sdReadText(kMailCfgFile, txt, 512)) {
      String lines[4];
      int cur = 0, pos = 0;
      while (cur < 4 && pos <= (int)txt.length()) {
        int nl = txt.indexOf('\n', pos);
        if (nl < 0) nl = txt.length();
        lines[cur++] = mailCleanLine(txt.substring(pos, nl));
        pos = nl + 1;
      }
      if (lines[0].length()) cfg.host = lines[0];
      if (lines[1].toInt() > 0) cfg.port = (uint16_t)lines[1].toInt();
      cfg.user = lines[2];
      cfg.pass = lines[3];
    }
  }
}

void mailSaveConfig(const MailConfig& cfg) {
  Preferences p;
  p.begin("mail", false);
  p.putString("host", cfg.host);
  p.putUShort("port", cfg.port ? cfg.port : 993);
  p.putString("user", cfg.user);
  p.putString("pass", cfg.pass);
  p.end();
  if (sdReady()) {
    sdWriteText(kMailCfgFile, mailCleanLine(cfg.host) + "\n" +
                String(cfg.port ? cfg.port : 993) + "\n" +
                mailCleanLine(cfg.user) + "\n" + mailCleanLine(cfg.pass) + "\n");
  }
}

bool mailFetchHeaders(const MailConfig& cfg, MailHeader* out, int max, int& countOut, int& total, String& err) {
  countOut = 0;
  total = 0;
  err = "";
  if (max <= 0) return false;
  Imap im;
  if (!im.connect(cfg, err)) return false;
  String t = im.tag();
  String e;
  if (!im.command(t + " LOGIN " + quoteImap(cfg.user) + " " + quoteImap(cfg.pass), t, nullptr, e)) {
    err = "登录失败（检查账号/授权码）";
    im.logout();
    return false;
  }
  t = im.tag();
  int exists = 0;
  if (!im.command(t + " SELECT INBOX", t, &exists, e)) {
    err = "打开收件箱失败";
    im.logout();
    return false;
  }
  total = exists;
  if (exists <= 0) { im.logout(); return true; }

  int start = exists - max + 1;
  if (start < 1) start = 1;
  char cmd[128];
  snprintf(cmd, sizeof(cmd), " FETCH %d:%d (BODY.PEEK[HEADER.FIELDS (FROM SUBJECT DATE)])", start, exists);
  t = im.tag();
  im.client.print(t + cmd + "\r\n");
  int count = 0;
  uint32_t t0 = millis();
  while (millis() - t0 < 15000) {
    String line;
    if (!im.readLine(line, 3000)) {
      if (!im.client.connected()) break;
      continue;
    }
    if (line.startsWith(t + " ")) {
      if (line.indexOf(" OK") < 0) err = "读取邮件头失败";
      break;
    }
    int lit = literalSize(line);
    if (lit > 0 && lit < 32768) {
      String block;
      if (!im.readExact(block, lit, 8000)) break;
      // 消耗 literal 后的 CRLF / 右括号行
      String tail;
      im.readLine(tail, 800);
      int seq = start + count;
      // 从 "* 12 FETCH" 中解析序号
      if (line.startsWith("* ")) {
        int sp = line.indexOf(' ', 2);
        int parsed = line.substring(2, sp > 0 ? sp : line.length()).toInt();
        if (parsed > 0) seq = parsed;
      }
      if (count < max) {
        out[count].seq = seq;
        parseHeaders(block, out[count]);
        count++;
      }
    }
  }
  im.logout();
  countOut = count;
  // 新邮件在前（序号大的排前面）
  for (int i = 0; i < count / 2; i++) {
    MailHeader tmp = out[i];
    out[i] = out[count - 1 - i];
    out[count - 1 - i] = tmp;
  }
  return err.length() == 0;
}

bool mailFetchBody(const MailConfig& cfg, int seq, String& out, String& err) {
  out = "";
  err = "";
  Imap im;
  if (!im.connect(cfg, err)) return false;
  String t = im.tag();
  String e;
  if (!im.command(t + " LOGIN " + quoteImap(cfg.user) + " " + quoteImap(cfg.pass), t, nullptr, e)) {
    err = "登录失败";
    im.logout();
    return false;
  }
  t = im.tag();
  if (!im.command(t + " SELECT INBOX", t, nullptr, e)) {
    err = "打开收件箱失败";
    im.logout();
    return false;
  }
  char cmd[96];
  snprintf(cmd, sizeof(cmd), " FETCH %d BODY.PEEK[]", seq);
  t = im.tag();
  im.client.print(t + cmd + "\r\n");
  String raw;
  bool got = false;
  uint32_t t0 = millis();
  while (millis() - t0 < 15000) {
    String line;
    if (!im.readLine(line, 3000)) {
      if (!im.client.connected()) break;
      continue;
    }
    if (line.startsWith(t + " ")) break;
    int lit = literalSize(line);
    if (lit > 0) {
      if (lit > 65536) { err = "邮件过大"; break; }
      im.readExact(raw, lit, 12000);
      got = true;
      break;
    }
  }
  im.logout();
  if (!got) { if (err.length() == 0) err = "读取正文失败"; return false; }

  int headerEnd = raw.indexOf("\r\n\r\n");
  String headers = headerEnd >= 0 ? raw.substring(0, headerEnd) : String("");
  String body = headerEnd >= 0 ? raw.substring(headerEnd + 4) : raw;
  String enc;
  int p = 0;
  while (p < (int)headers.length()) {
    int nl = headers.indexOf('\n', p);
    if (nl < 0) nl = (int)headers.length();
    String line = headers.substring(p, nl);
    line.trim();
    p = nl + 1;
    String low = line; low.toLowerCase();
    if (low.startsWith("content-transfer-encoding:")) {
      enc = low.substring(low.indexOf(':') + 1);
      enc.trim();
    }
  }
  if (enc.indexOf("base64") >= 0) body = b64Decode(body);
  else if (enc.indexOf("quoted-printable") >= 0) body = decodeQuotedPrintable(body);
  out = sanitizeText(body, 6000);
  return true;
}
