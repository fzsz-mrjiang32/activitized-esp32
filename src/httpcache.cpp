#include "httpcache.h"
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <string.h>

// ------------------------- 全局缓存 -------------------------
namespace {
const int kMaxEntries = 6;
const int kMaxBodyBytes = 24576;
const int kMaxFetchBytes = 49152;

struct CacheEntry {
  String url;
  String body;
  uint32_t storedMs = 0;
  uint32_t ttlMs = 0;
  bool used = false;
};
CacheEntry s_cache[kMaxEntries];
uint32_t s_hits = 0;

bool cacheLookup(const String& url, String& out) {
  uint32_t now = millis();
  for (int i = 0; i < kMaxEntries; i++) {
    CacheEntry& e = s_cache[i];
    if (!e.used || e.url != url) continue;
    // millis 回绕也按过期处理
    if (now < e.storedMs || now - e.storedMs > e.ttlMs) {
      e.used = false;
      e.body = "";
      e.url = "";
      continue;
    }
    out = e.body;
    s_hits++;
    return true;
  }
  return false;
}

void cacheStore(const String& url, const String& body, uint32_t ttlMs) {
  if (ttlMs == 0 || body.length() == 0 || (int)body.length() > kMaxBodyBytes) return;
  int slot = -1;
  uint32_t oldest = 0xFFFFFFFFu;
  for (int i = 0; i < kMaxEntries; i++) {
    if (!s_cache[i].used) { slot = i; break; }
    if (s_cache[i].storedMs < oldest) { oldest = s_cache[i].storedMs; slot = i; }
  }
  if (slot < 0) return;
  s_cache[slot].url = url;
  s_cache[slot].body = body;
  s_cache[slot].ttlMs = ttlMs;
  s_cache[slot].storedMs = millis();
  s_cache[slot].used = true;
}

void addHeaders(HTTPClient& http, const String& headers) {
  int p = 0;
  while (p < (int)headers.length()) {
    int nl = headers.indexOf('\n', p);
    if (nl < 0) nl = (int)headers.length();
    String line = headers.substring(p, nl);
    line.trim();
    p = nl + 1;
    if (line.length() == 0) continue;
    int c = line.indexOf(':');
    if (c <= 0) continue;
    String k = line.substring(0, c);
    String v = line.substring(c + 1);
    k.trim();
    v.trim();
    if (k.length() && v.length()) http.addHeader(k, v);
  }
}

bool isHttps(const String& u) { return u.startsWith("https://"); }

// 解析相对/绝对 Location；只接受 https（或相对路径拼接为 https）
String resolveLocation(const String& base, const String& loc) {
  if (loc.startsWith("https://")) return loc;
  if (loc.startsWith("http://")) return String();
  if (loc.startsWith("//")) return String("https:") + loc;
  if (loc.startsWith("/")) {
    int slash = base.indexOf('/', 8);
    String origin = slash > 0 ? base.substring(0, slash) : base;
    return origin + loc;
  }
  // 相对路径：保守地拼到目录
  int slash = base.lastIndexOf('/');
  return (slash > 8 ? base.substring(0, slash + 1) : base + "/") + loc;
}
}  // namespace

bool httpsGetRaw(const String& url, const String& headers, String& out,
                 int* statusOut, uint32_t timeoutMs) {
  out = "";
  if (statusOut) *statusOut = 0;
  if (!isHttps(url)) {
    Serial.printf("[http] refuse non-HTTPS url: %s\n", url.c_str());
    return false;
  }
  if (WiFi.status() != WL_CONNECTED) return false;

  String cur = url;
  for (int hop = 0; hop < 4; hop++) {
    WiFiClientSecure client;
    client.setInsecure();                 // 无 RTC 校准的嵌入式环境，不做证书链校验
    client.setTimeout(timeoutMs);
    HTTPClient http;
    http.setTimeout((int)timeoutMs);
    http.setFollowRedirects(HTTPC_DISABLE_FOLLOW_REDIRECTS);
    http.setReuse(false);
    if (!http.begin(client, cur)) return false;
    const char* collectKeys[] = {"Location"};
    http.collectHeaders(collectKeys, 1);
    addHeaders(http, headers);
    int code = http.GET();
    if (statusOut) *statusOut = code;
    if (code == HTTP_CODE_MOVED_PERMANENTLY || code == HTTP_CODE_FOUND ||
        code == HTTP_CODE_SEE_OTHER || code == HTTP_CODE_TEMPORARY_REDIRECT ||
        code == HTTP_CODE_PERMANENT_REDIRECT) {
      String loc = http.header("Location");
      http.end();
      client.stop();
      String next = resolveLocation(cur, loc);
      if (next.length() == 0 || !isHttps(next)) {
        Serial.printf("[http] refuse non-HTTPS redirect: %s\n", loc.c_str());
        return false;
      }
      cur = next;
      continue;
    }
    if (code != HTTP_CODE_OK) {
      Serial.printf("[http] GET %s -> %d\n", cur.c_str(), code);
      http.end();
      client.stop();
      return false;
    }
    // 限制响应体大小，防止 OOM
    int size = http.getSize();
    if (size > kMaxFetchBytes && size > 0) {
      Serial.printf("[http] body too large: %d\n", size);
      http.end();
      client.stop();
      return false;
    }
    out = http.getString();
    http.end();
    client.stop();
    if ((int)out.length() > kMaxFetchBytes) {
      out = "";
      return false;
    }
    return true;
  }
  return false;
}

bool httpGetCached(const String& url, const String& headers, uint32_t ttlMs,
                   String& out, bool force, int* statusOut) {
  if (statusOut) *statusOut = 0;
  if (!isHttps(url)) {
    Serial.printf("[http] refuse non-HTTPS url: %s\n", url.c_str());
    return false;
  }
  if (!force && cacheLookup(url, out)) {
    if (statusOut) *statusOut = 200;
    return true;
  }
  int code = 0;
  bool ok = httpsGetRaw(url, headers, out, &code);
  if (statusOut) *statusOut = code;
  if (ok) cacheStore(url, out, ttlMs);
  return ok;
}

void httpCacheClear() {
  for (int i = 0; i < kMaxEntries; i++) {
    s_cache[i].used = false;
    s_cache[i].url = "";
    s_cache[i].body = "";
  }
}

int httpCacheCount() {
  int n = 0;
  for (int i = 0; i < kMaxEntries; i++) if (s_cache[i].used) n++;
  return n;
}

uint32_t httpCacheHits() { return s_hits; }
