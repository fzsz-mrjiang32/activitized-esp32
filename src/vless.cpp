#include "vless.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <vector>

// ============================================================================
// VLESS over WebSocket (443:ws) 解析与隧道
// 参考 VLESS 协议：version(1) + UUID(16) + addonsLen(1) + addons +
//                  command(1) + addrType(1) + addr + port(2 big-endian)
// 响应：version(1) + addonsLen(1) + addons，之后为 TCP 载荷。
// ============================================================================

static int hexVal(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

static String urlDecodeOne(const String& s) {
  String out;
  for (size_t i = 0; i < s.length(); i++) {
    if (s[i] == '%' && i + 2 < s.length()) {
      int hi = hexVal(s[i + 1]), lo = hexVal(s[i + 2]);
      if (hi >= 0 && lo >= 0) { out += (char)((hi << 4) | lo); i += 2; continue; }
    }
    if (s[i] == '+') out += ' ';
    else out += s[i];
  }
  return out;
}
String vlessUrlDecode(const String& s) { return urlDecodeOne(s); }

static bool parseUuid(const String& hex, uint8_t out[16]) {
  String h = hex;
  h.replace("-", "");
  h.replace("{", "");
  h.replace("}", "");
  if (h.length() < 32) return false;
  for (int i = 0; i < 16; i++) {
    int hi = hexVal(h[i * 2]), lo = hexVal(h[i * 2 + 1]);
    if (hi < 0 || lo < 0) return false;
    out[i] = (uint8_t)((hi << 4) | lo);
  }
  return true;
}

static bool queryParam(const String& q, const char* key, String& val) {
  String k = key;
  int start = 0;
  while (start < q.length()) {
    int amp = q.indexOf('&', start);
    String part = (amp < 0) ? q.substring(start) : q.substring(start, amp);
    int eq = part.indexOf('=');
    if (eq >= 0 && part.substring(0, eq) == k) {
      val = urlDecodeOne(part.substring(eq + 1));
      return true;
    }
    if (amp < 0) break;
    start = amp + 1;
  }
  return false;
}

static bool vlessNodeFromUri(const String& uri, VlessNode& n) {
  if (!uri.startsWith("vless://")) return false;
  String body = uri.substring(8);
  int hash = body.indexOf('#');
  if (hash >= 0) {
    n.name = urlDecodeOne(body.substring(hash + 1));
    body = body.substring(0, hash);
  }
  int q = body.indexOf('?');
  String query;
  if (q >= 0) { query = body.substring(q + 1); body = body.substring(0, q); }
  int at = body.lastIndexOf('@');
  if (at < 0) return false;
  n.uuid = body.substring(0, at);
  String hp = body.substring(at + 1);
  int colon = hp.lastIndexOf(':');
  if (colon >= 0) {
    n.host = hp.substring(0, colon);
    long p = hp.substring(colon + 1).toInt();
    if (p >= 1 && p <= 65535) n.port = (uint16_t)p;
  } else {
    n.host = hp;
    n.port = 443;
  }
  n.path = "/";
  n.tls = true;
  String v;
  if (queryParam(query, "encryption", v)) { /* VLESS 固定 none */ }
  if (queryParam(query, "security", v)) n.tls = (v == "tls" || v == "reality");
  if (queryParam(query, "type", v)) { /* 仅支持 ws */ }
  if (queryParam(query, "path", v) && v.length()) n.path = v;
  if (queryParam(query, "host", v) && v.length()) n.sni = v;
  if (queryParam(query, "sni", v) && v.length()) n.sni = v;
  if (!n.name.length()) n.name = n.host + ":" + String(n.port);
  uint8_t check[16];
  return parseUuid(n.uuid, check);
}

static String jsonStr(const String& s, const char* key, size_t from = 0) {
  String k = String("\"") + key + "\"";
  int p = s.indexOf(k, from);
  if (p < 0) return "";
  p = s.indexOf(':', p + k.length());
  if (p < 0) return "";
  p++;
  while (p < (int)s.length() && isspace((unsigned char)s[p])) p++;
  if (p >= (int)s.length() || s[p] != '"') return "";
  p++;
  String v;
  while (p < (int)s.length() && s[p] != '"') {
    if (s[p] == '\\' && p + 1 < (int)s.length()) { p++; v += s[p]; }
    else v += s[p];
    p++;
  }
  return v;
}
static int jsonInt(const String& s, const char* key, size_t from = 0) {
  String k = String("\"") + key + "\"";
  int p = s.indexOf(k, from);
  if (p < 0) return 0;
  p = s.indexOf(':', p + k.length());
  if (p < 0) return 0;
  p++;
  while (p < (int)s.length() && isspace((unsigned char)s[p])) p++;
  return atoi(s.substring(p).c_str());
}

int vlessParse(const String& text, VlessNode* out, int max) {
  int count = 0;
  // 1) vless:// 分享链接
  size_t pos = 0;
  while (pos < text.length() && count < max) {
    int p = text.indexOf("vless://", pos);
    if (p < 0) break;
    int end = p + 8;
    while (end < (int)text.length() && text[end] != '\r' && text[end] != '\n' &&
           text[end] != ' ' && text[end] != '"' && text.indexOf("vless://", end) != end)
      end++;
    VlessNode n;
    if (vlessNodeFromUri(text.substring(p, end), n)) out[count++] = n;
    pos = (size_t)end;
  }
  if (count > 0) return count;

  // 2) v2rayN 导出的 JSON 配置（outbounds 中 protocol=vless）
  pos = 0;
  while (pos < text.length() && count < max) {
    int p = text.indexOf("\"vless\"", pos);
    if (p < 0) break;
    // outbound 片段从 "vless" 往前 160 字符（含 remark/tag），往后 700 字符（含 settings/streamSettings）
    size_t begin = (p > 160) ? (size_t)(p - 160) : 0;
    size_t end = (size_t)p + 700 < text.length() ? (size_t)p + 700 : text.length();
    String seg = text.substring(begin, end);
    VlessNode n;
    n.host = jsonStr(seg, "address");
    int port = jsonInt(seg, "port");
    n.uuid = jsonStr(seg, "id");
    n.name = jsonStr(seg, "remark");
    String network = jsonStr(seg, "network");
    String security = jsonStr(seg, "security");
    n.path = jsonStr(seg, "path");
    n.sni = jsonStr(seg, "host");
    String serverName = jsonStr(seg, "serverName");
    if (!n.name.length()) n.name = jsonStr(seg, "tag");
    if (port >= 1 && port <= 65535) n.port = (uint16_t)port;
    if (n.path.length() == 0) n.path = "/";
    n.tls = (security != "none");
    if (serverName.length()) n.sni = serverName;
    if (n.host.length() && n.uuid.length() && (network.isEmpty() || network == "ws")) {
      if (!n.name.length()) n.name = n.host + ":" + String(n.port);
      out[count++] = n;
    }
    pos = (size_t)p + 7;
  }
  return count;
}

// ------------------------- WebSocket 帧 -------------------------
static void makeWsKey(char key[25]) {
  static const char* tbl = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  uint8_t r[16];
  for (int i = 0; i < 16; i++) r[i] = (uint8_t)esp_random();
  int o = 0;
  for (int i = 0; i < 16; i += 3) {
    uint32_t v = ((uint32_t)r[i] << 16) |
                 ((i + 1 < 16) ? ((uint32_t)r[i + 1] << 8) : 0) |
                 ((i + 2 < 16) ? (uint32_t)r[i + 2] : 0);
    key[o++] = tbl[(v >> 18) & 63];
    key[o++] = tbl[(v >> 12) & 63];
    key[o++] = (i + 1 < 16) ? tbl[(v >> 6) & 63] : '=';
    key[o++] = (i + 2 < 16) ? tbl[v & 63] : '=';
  }
  key[o] = 0;
}

bool VlessClient::readRaw(uint8_t* buf, size_t len, int timeoutMs) {
  uint32_t t0 = millis();
  size_t got = 0;
  while (got < len) {
    int av = _sock->available();
    if (av > 0) {
      int n = _sock->read(buf + got, len - got);
      if (n <= 0) return false;
      got += (size_t)n;
    } else if (!_sock->connected()) {
      return false;
    } else if ((int32_t)(millis() - t0) >= timeoutMs) {
      return false;
    } else {
      delay(2);
    }
  }
  return true;
}

bool VlessClient::wsHandshake(const VlessNode& node, int timeoutMs) {
  char key[25];
  makeWsKey(key);
  String host = node.sni.length() ? node.sni : node.host;
  String req = "GET " + node.path + " HTTP/1.1\r\n"
               "Host: " + host + "\r\n"
               "Upgrade: websocket\r\n"
               "Connection: Upgrade\r\n"
               "Sec-WebSocket-Key: " + String(key) + "\r\n"
               "Sec-WebSocket-Version: 13\r\n\r\n";
  if (_sock->write((const uint8_t*)req.c_str(), req.length()) != req.length()) {
    _err = "WS 握手发送失败";
    return false;
  }
  String resp;
  uint8_t ch = 0;
  uint32_t t0 = millis();
  while ((int32_t)(millis() - t0) < timeoutMs) {
    if (!readRaw(&ch, 1, timeoutMs - (int)(millis() - t0))) {
      _err = "WS 握手无响应";
      return false;
    }
    resp += (char)ch;
    if (resp.endsWith("\r\n\r\n")) break;
    if (resp.length() > 4096) break;
  }
  if (!resp.startsWith("HTTP/1.1 101") && !resp.startsWith("HTTP/1.0 101")) {
    _err = "WS 握手被拒绝";
    return false;
  }
  return true;
}

bool VlessClient::wsSend(const uint8_t* data, size_t len, int timeoutMs) {
  uint8_t hdr[14];
  size_t h = 2;
  hdr[0] = 0x82;   // FIN + binary frame
  if (len < 126) {
    hdr[1] = (uint8_t)(0x80 | len);
  } else if (len <= 65535) {
    hdr[1] = 0x80 | 126;
    hdr[2] = (uint8_t)(len >> 8);
    hdr[3] = (uint8_t)(len & 0xff);
    h = 4;
  } else {
    hdr[1] = 0x80 | 127;
    for (int i = 0; i < 8; i++) hdr[2 + i] = (uint8_t)(len >> (56 - i * 8));
    h = 10;
  }
  uint8_t mask[4];
  for (int i = 0; i < 4; i++) mask[i] = (uint8_t)esp_random();
  memcpy(hdr + h, mask, 4);
  h += 4;
  if (_sock->write(hdr, h) != h) return false;

  uint8_t buf[256];
  size_t off = 0;
  uint32_t t0 = millis();
  while (off < len) {
    size_t n = len - off;
    if (n > sizeof(buf)) n = sizeof(buf);
    for (size_t i = 0; i < n; i++) buf[i] = data[off + i] ^ mask[(off + i) % 4];
    if (_sock->write(buf, n) != n) return false;
    off += n;
    if ((int32_t)(millis() - t0) > timeoutMs) return false;
  }
  return true;
}

bool VlessClient::wsRecv(String& out, int timeoutMs) {
  uint8_t h[2];
  if (!readRaw(h, 2, timeoutMs)) return false;
  uint8_t opcode = h[0] & 0x0f;
  if (opcode == 0x8) return false;   // close
  bool masked = (h[1] & 0x80) != 0;
  uint64_t len = h[1] & 0x7f;
  if (len == 126) {
    uint8_t l[2];
    if (!readRaw(l, 2, timeoutMs)) return false;
    len = ((uint64_t)l[0] << 8) | l[1];
  } else if (len == 127) {
    uint8_t l[8];
    if (!readRaw(l, 8, timeoutMs)) return false;
    len = 0;
    for (int i = 0; i < 8; i++) len = (len << 8) | l[i];
  }
  if (len > 65536) return false;
  uint8_t mask[4] = {0};
  if (masked && !readRaw(mask, 4, timeoutMs)) return false;

  out = "";
  uint8_t buf[256];
  uint64_t got = 0;
  while (got < len) {
    size_t want = (size_t)(len - got);
    if (want > sizeof(buf)) want = sizeof(buf);
    if (!readRaw(buf, want, timeoutMs)) return false;
    if (masked) for (size_t i = 0; i < want; i++) buf[i] ^= mask[(got + i) % 4];
    out.concat((const char*)buf, (unsigned int)want);
    got += want;
  }
  return true;
}

bool VlessClient::dial(const VlessNode& node, const char* targetHost, uint16_t targetPort,
                       int timeoutMs) {
  close();
  _err = "";
  _hdrPending = true;
  _rxBuf = "";
  uint8_t uuid[16];
  if (!parseUuid(node.uuid, uuid)) { _err = "UUID 格式错误"; return false; }
  if (!node.host.length()) { _err = "节点地址为空"; return false; }

  if (node.tls) {
    _tls.setInsecure();
    if (node.sni.length()) _tls.setHostname(node.sni);
    _sock = &_tls;
  } else {
    _sock = &_plain;
  }
  if (!_sock->connect(node.host.c_str(), node.port, timeoutMs)) {
    _err = "连接节点失败";
    close();
    return false;
  }
  _sock->setNoDelay(true);
  if (!wsHandshake(node, timeoutMs)) { close(); return false; }

  // VLESS 请求头
  std::vector<uint8_t> hdr;
  hdr.push_back(0);                       // version
  hdr.insert(hdr.end(), uuid, uuid + 16); // UUID
  hdr.push_back(0);                       // addons len
  hdr.push_back(0);                       // command = TCP
  String th = targetHost ? String(targetHost) : String("");
  // 简单 IPv4 判断
  bool ipv4 = false;
  int dots = 0;
  for (size_t i = 0; i < th.length(); i++) {
    if (th[i] == '.') dots++;
    else if (!isdigit((unsigned char)th[i])) { dots = 0; break; }
  }
  ipv4 = (dots == 3 && th.length() <= 15);
  if (ipv4) {
    hdr.push_back(0x01);
    int p = 0;
    for (int k = 0; k < 4; k++) {
      int v = 0;
      while (p < th.length() && th[p] != '.') v = v * 10 + (th[p++] - '0');
      hdr.push_back((uint8_t)v);
      if (p < th.length()) p++;
    }
  } else {
    hdr.push_back(0x02);
    hdr.push_back((uint8_t)th.length());
    for (size_t i = 0; i < th.length(); i++) hdr.push_back((uint8_t)th[i]);
  }
  hdr.push_back((uint8_t)(targetPort >> 8));
  hdr.push_back((uint8_t)(targetPort & 0xff));

  if (!wsSend(hdr.data(), hdr.size(), timeoutMs)) { _err = "VLESS 头发送失败"; close(); return false; }
  return true;
}

bool VlessClient::connected() { return _sock && _sock->connected(); }

bool VlessClient::write(const uint8_t* buf, size_t len) {
  if (!connected() || !buf || !len) return false;
  return wsSend(buf, len, 3000);
}

int VlessClient::read(uint8_t* buf, size_t len, int timeoutMs) {
  if (!connected()) return -1;
  uint32_t t0 = millis();
  while (_rxBuf.length() == 0) {
    int remain = timeoutMs - (int)(millis() - t0);
    if (remain <= 0) return 0;      // 超时且无数据
    if (!connected()) return -1;    // 对端已断开
    String frame;
    if (!wsRecv(frame, remain)) return connected() ? 0 : -1;
    if (_hdrPending) {
      _hdrPending = false;
      if (frame.length() < 2) continue;
      uint8_t addonsLen = (uint8_t)frame[1];
      _rxBuf = frame.substring(2 + addonsLen);
    } else {
      _rxBuf = frame;
    }
  }
  size_t n = _rxBuf.length();
  if (n > len) n = len;
  memcpy(buf, _rxBuf.c_str(), n);
  _rxBuf.remove(0, (int)n);
  return (int)n;
}

void VlessClient::close() {
  if (_sock) _sock->stop();
  _sock = nullptr;
  _rxBuf = "";
  _hdrPending = true;
}
