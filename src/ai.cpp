#include "ai.h"
#include "httpcache.h"
#include "online.h"
#include "net.h"
#include "store.h"
#include "cnfont.h"
#include <stdio.h>

#define AI_DEFAULT_URL "https://api.deepseek.com/chat/completions"
#define AI_DEFAULT_MODEL "deepseek-chat"

// API 凭证一律从 SD 卡 /.act.data/ai.txt 读取（不在设置里手填）：
// 第 1 行 = API Key（必需）；第 2 行 = API URL（可选）；第 3 行 = 模型名（可选）
// 同时兼容 KEY=/URL=/MODEL= 键值对写法。
AiConfig aiConfigGet() {
  AiConfig c;
  c.url = AI_DEFAULT_URL;
  c.model = AI_DEFAULT_MODEL;
  String txt;
  if (!sdReady() || !sdReadText(actPath("ai.txt"), txt, 2048)) return c;
  int pos = 0;
  int line = 0;
  while (pos < (int)txt.length()) {
    int nl = txt.indexOf('\n', pos);
    if (nl < 0) nl = txt.length();
    String s = txt.substring(pos, nl);
    pos = nl + 1;
    s.trim();
    if (s.length() == 0 || s.startsWith("#")) continue;
    if (s.startsWith("KEY=")) { c.key = s.substring(4); c.key.trim(); continue; }
    if (s.startsWith("URL=")) { c.url = s.substring(4); c.url.trim(); continue; }
    if (s.startsWith("MODEL=")) { c.model = s.substring(6); c.model.trim(); continue; }
    if (line == 0) c.key = s;
    else if (line == 1) c.url = s;
    else if (line == 2) c.model = s;
    line++;
  }
  return c;
}

// A2：真持久化到 /.act.data/ai.txt（KEY=/URL=/MODEL= 键值对，与 aiConfigGet 解析兼容）
bool aiConfigSet(const AiConfig& cfg) {
  if (!sdReady()) return false;
  String txt = "KEY=" + cfg.key + "\nURL=" + cfg.url + "\nMODEL=" + cfg.model + "\n";
  return sdWriteText(actPath("ai.txt"), txt);
}

// 从 JSON 响应中提取 choices[0].message.content（兼容 \\n、\\uXXXX 与 UTF-8 多语言）
static bool parseContent(const String& body, String& out) {
  int ci = body.indexOf("\"content\"");
  if (ci < 0) return false;
  int p = body.indexOf('"', ci + 9);
  if (p < 0) return false;
  p++;
  out = "";
  while (p < (int)body.length()) {
    char c = body[p++];
    if (c == '"') return out.length() > 0;
    if (c == '\\' && p < (int)body.length()) {
      char e = body[p++];
      switch (e) {
        case 'n': out += '\n'; break;
        case 'r': out += '\r'; break;
        case 't': out += ' ';  break;
        case '"': out += '"';  break;
        case '\\': out += '\\'; break;
        case 'u': {
          if (p + 4 <= (int)body.length()) {
            uint32_t cp = 0;
            bool ok = true;
            for (int i = 0; i < 4; i++) {
              char h = body[p + i];
              int v = (h >= '0' && h <= '9') ? h - '0' :
                      (h >= 'a' && h <= 'f') ? h - 'a' + 10 :
                      (h >= 'A' && h <= 'F') ? h - 'A' + 10 : -1;
              if (v < 0) { ok = false; break; }
              cp = (cp << 4) | (uint32_t)v;
            }
            if (ok) {
              p += 4;
              char enc[5];
              utf8Encode(cp, enc);
              out += enc;
            }
          }
          break;
        }
        default: out += e; break;
      }
    } else {
      out += c;
    }
  }
  return out.length() > 0;
}

bool aiAsk(const String& prompt, String& reply, String& err) {
  reply = "";
  err = "";
  AiConfig cfg = aiConfigGet();
  if (!cfg.url.startsWith("https://")) { err = "API 地址必须为 HTTPS"; return false; }
  if (!cfg.key.length()) { err = "请在 /.act.data/ai.txt 写入 API Key"; return false; }
  if (!netConnected()) { err = "未连接 WiFi"; return false; }

  // 构造 JSON（转义引号/反斜杠/换行）
  String escaped;
  escaped.reserve(prompt.length() + 16);
  for (int i = 0; i < (int)prompt.length(); i++) {
    char c = prompt[i];
    if (c == '"' || c == '\\') { escaped += '\\'; escaped += c; }
    else if (c == '\n') escaped += "\\n";
    else if (c == '\r') escaped += "\\r";
    else escaped += c;
  }
  String body = "{\"model\":\"" + cfg.model + "\",\"messages\":[{\"role\":\"user\",\"content\":\"";
  body += escaped;
  body += "\"}],\"max_tokens\":320,\"stream\":false}";

  String headers = "Authorization: Bearer " + cfg.key + "\n"
                   "Content-Type: application/json\n"
                   "Accept: application/json\n";
  String resp;
  int code = 0;
  bool ok = httpsPostRaw(cfg.url, headers, (const uint8_t*)body.c_str(), body.length(),
                         resp, &code, 25000);
  if (!ok) {
    err = "HTTP " + String(code);
    if (resp.length()) err += ": " + resp.substring(0, 80);
    return false;
  }
  if (!parseContent(resp, reply)) {
    err = "API 响应无 content（检查模型/额度）";
    return false;
  }
  return true;
}
