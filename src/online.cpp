#include "online.h"
#include "cnfont.h"
#include <WiFi.h>
#include <HTTPClient.h>
#include <ctype.h>
#include <stdio.h>

String urlEncode(const String& s) {
  static const char* hex = "0123456789ABCDEF";
  String out;
  out.reserve(s.length() * 3);
  for (int i = 0; i < (int)s.length(); i++) {
    uint8_t c = (uint8_t)s[i];
    if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
        c == '-' || c == '_' || c == '.' || c == '~') {
      out += (char)c;
    } else if (c == ' ') {
      out += '%'; out += '2'; out += '0';
    } else {
      out += '%'; out += hex[c >> 4]; out += hex[c & 0x0F];
    }
  }
  return out;
}

// ------------------------- 极简 JSON 读取工具 -------------------------
static void skipWs(const String& s, int& p) {
  int n = (int)s.length();
  while (p < n) {
    char c = s[p];
    if (c == ' ' || c == '\t' || c == '\r' || c == '\n') p++;
    else break;
  }
}

static int hexVal(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

static bool parseStr(const String& s, int& p, String& out) {
  skipWs(s, p);
  int n = (int)s.length();
  if (p >= n || s[p] != '"') return false;
  p++;
  out = "";
  while (p < n) {
    char c = s[p++];
    if (c == '"') return true;
    if (c == '\\') {
      if (p >= n) break;
      char e = s[p++];
      switch (e) {
        case '"': out += '"'; break;
        case '\\': out += '\\'; break;
        case '/': out += '/'; break;
        case 'b': out += '\b'; break;
        case 'f': out += '\f'; break;
        case 'n': out += '\n'; break;
        case 'r': out += '\r'; break;
        case 't': out += '\t'; break;
        case 'u': {
          uint32_t cp = 0;
          bool ok = (p + 4 <= n);
          for (int i = 0; i < 4 && ok; i++) {
            int h = hexVal(s[p + i]);
            if (h < 0) { ok = false; break; }
            cp = (cp << 4) | (uint32_t)h;
          }
          if (ok) {
            p += 4;
            // 代理对
            if (cp >= 0xD800 && cp <= 0xDBFF && p + 6 <= n && s[p] == '\\' && s[p + 1] == 'u') {
              uint32_t lo = 0;
              bool ok2 = true;
              for (int i = 0; i < 4; i++) {
                int h = hexVal(s[p + 2 + i]);
                if (h < 0) { ok2 = false; break; }
                lo = (lo << 4) | (uint32_t)h;
              }
              if (ok2 && lo >= 0xDC00 && lo <= 0xDFFF) {
                p += 6;
                cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
              }
            }
            char enc[5];
            utf8Encode(cp, enc);
            out += enc;
          }
          break;
        }
        default: out += e; break;
      }
    } else {
      out += c;
    }
  }
  return false;
}

static void skipValue(const String& s, int& p) {
  skipWs(s, p);
  int n = (int)s.length();
  if (p >= n) return;
  char ch = s[p];
  if (ch == '"') { String dummy; parseStr(s, p, dummy); return; }
  if (ch == '{' || ch == '[') {
    int depth = 0;
    while (p < n) {
      char c = s[p];
      if (c == '"') { String dummy; if (!parseStr(s, p, dummy)) return; continue; }
      if (c == '{' || c == '[') depth++;
      else if (c == '}' || c == ']') {
        depth--;
        if (depth <= 0) { p++; return; }
      }
      p++;
    }
    return;
  }
  while (p < n) {
    char c = s[p];
    if (c == ',' || c == '}' || c == ']' || c == ' ' || c == '\r' || c == '\n' || c == '\t') break;
    p++;
  }
}

// 从 p 处解析数字（整数或小数），返回 double
static double parseNumber(const String& s, int& p) {
  skipWs(s, p);
  int n = (int)s.length();
  int start = p;
  if (p < n && (s[p] == '-' || s[p] == '+')) p++;
  while (p < n && (isdigit((unsigned char)s[p]) || s[p] == '.' || s[p] == 'e' || s[p] == 'E' ||
                   ((s[p] == '+' || s[p] == '-') && p > start && (s[p-1] == 'e' || s[p-1] == 'E')))) p++;
  String t = s.substring(start, p);
  return t.toDouble();
}

// 解析数组第一个对象里的指定字符串字段
static void parseArtists(const String& s, int& p, String& artist) {
  skipWs(s, p);
  int arrStart = p;
  skipValue(s, p);
  String arr = s.substring(arrStart, p);
  int a = arr.indexOf('{');
  if (a < 0) return;
  int depth = 0, end = -1;
  for (int i = a; i < (int)arr.length(); i++) {
    char c = arr[i];
    if (c == '"') {
      i++;
      while (i < (int)arr.length() && arr[i] != '"') {
        if (arr[i] == '\\') i++;
        i++;
      }
    } else if (c == '{') depth++;
    else if (c == '}') {
      depth--;
      if (depth == 0) { end = i; break; }
    }
  }
  if (end < 0) return;
  String obj = arr.substring(a, end + 1);
  int q = 1;
  while (q < (int)obj.length()) {
    skipWs(obj, q);
    if (q >= (int)obj.length() || obj[q] == '}') break;
    String k;
    if (!parseStr(obj, q, k)) break;
    skipWs(obj, q);
    if (q < (int)obj.length() && obj[q] == ':') q++;
    skipWs(obj, q);
    if (k == "name") { parseStr(obj, q, artist); break; }
    skipValue(obj, q);
    skipWs(obj, q);
    if (q < (int)obj.length() && obj[q] == ',') q++;
  }
}

static bool parseSongObject(const String& s, int& p, OnlineSong& out) {
  skipWs(s, p);
  int n = (int)s.length();
  if (p >= n || s[p] != '{') return false;
  p++;
  out.id = 0;
  out.name = "";
  out.artist = "";
  out.durationMs = 0;
  while (p < n) {
    skipWs(s, p);
    if (p < n && s[p] == '}') { p++; return out.id > 0; }
    String key;
    if (!parseStr(s, p, key)) return false;
    skipWs(s, p);
    if (p < n && s[p] == ':') p++;
    skipWs(s, p);
    if (key == "id") out.id = (int64_t)parseNumber(s, p);
    else if (key == "name") parseStr(s, p, out.name);
    else if (key == "duration") out.durationMs = (uint32_t)parseNumber(s, p);
    else if (key == "artists") parseArtists(s, p, out.artist);
    else skipValue(s, p);
    skipWs(s, p);
    if (p < n && s[p] == ',') { p++; continue; }
  }
  return false;
}

int onlineSearch(const String& keyword, OnlineSong* out, int max) {
  if (keyword.length() == 0 || max <= 0) return 0;
  if (WiFi.status() != WL_CONNECTED) return 0;
  String url = String("http://music.163.com/api/search/get/web?csrf_token=&s=") +
               urlEncode(keyword) + "&type=1&offset=0&total=true&limit=" + String(max);
  WiFiClient client;
  HTTPClient http;
  http.setTimeout(8000);
  http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
  if (!http.begin(client, url)) return 0;
  http.addHeader("User-Agent", "Mozilla/5.0 (Windows NT 10.0; Win64; x64)");
  http.addHeader("Referer", "http://music.163.com/");
  int code = http.GET();
  if (code != HTTP_CODE_OK) { http.end(); return 0; }
  String payload = http.getString();
  http.end();

  int idx = payload.indexOf("\"songs\":");
  if (idx < 0) return 0;
  int p = idx + 8;
  skipWs(payload, p);
  if (p >= (int)payload.length() || payload[p] != '[') return 0;
  p++;
  int count = 0;
  while (p < (int)payload.length() && count < max) {
    skipWs(payload, p);
    if (p >= (int)payload.length()) break;
    if (payload[p] == ']') break;
    if (payload[p] == ',') { p++; continue; }
    if (payload[p] != '{') break;
    OnlineSong song;
    int before = p;
    if (!parseSongObject(payload, p, song)) { if (p <= before) break; continue; }
    if (song.id > 0) {
      out[count++] = song;
    }
  }
  return count;
}

String onlineStreamUrl(int64_t id) {
  char buf[64];
  snprintf(buf, sizeof(buf), "http://music.163.com/song/media/outer/url?id=%lld.mp3", (long long)id);
  return String(buf);
}
