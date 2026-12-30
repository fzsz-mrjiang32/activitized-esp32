#include "httpcache.h"
#include "config.h"
#include "store.h"
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <SD_MMC.h>
#include <dirent.h>
#include <sys/stat.h>
#include <time.h>
#include <string.h>
#include <vector>

// ------------------------- 全局缓存（RAM + SD 持久化） -------------------------
// RAM 层负责毫秒级命中；SD 层 /cache/<hash>.cache 保存过期 UTC 时间戳 + 响应体，
// 使天气 / GitHub / 邮件 / 音乐元数据在重启、断电后依然命中，避免重复请求。
namespace {
const int kMaxEntries = 8;
const int kMaxBodyBytes = 24576;
const int kMaxFetchBytes = 49152;
const int kMaxSdFiles = 64;
const char* kSdCacheDir = ACT_CACHE_DIR;                 // SD_MMC.open 路径
const char* kSdCacheFsDir = ACT_CACHE_FS_ROOT;      // POSIX 路径

struct CacheEntry {
  String key;
  String body;
  uint32_t storedMs = 0;
  uint32_t ttlMs = 0;
  bool used = false;
};
CacheEntry s_cache[kMaxEntries];
uint32_t s_hits = 0;
bool s_sdChecked = false;

uint32_t fnv1a(const char* s, size_t n) {
  uint32_t h = 2166136261u;
  for (size_t i = 0; i < n; i++) {
    h ^= (uint8_t)s[i];
    h *= 16777619u;
  }
  return h;
}

String cacheKey(const String& url, const String& headers) {
  uint32_t h = fnv1a(url.c_str(), url.length());
  if (headers.length()) h ^= fnv1a(headers.c_str(), headers.length()) * 31u;
  char b[16];
  snprintf(b, sizeof(b), "%08x", (unsigned)h);
  return String(b);
}

bool clockSynced() {
  return time(nullptr) >= 1600000000L;   // 2020-09-13 之后，认为 NTP/RTC 已校准
}

String sdCachePath(const String& key) {
  return String(kSdCacheDir) + "/" + key + ".cache";
}

bool cacheLookupRam(const String& key, String& out) {
  uint32_t now = millis();
  for (int i = 0; i < kMaxEntries; i++) {
    CacheEntry& e = s_cache[i];
    if (!e.used || e.key != key) continue;
    if (now < e.storedMs || now - e.storedMs > e.ttlMs) {
      e.used = false;
      e.body = "";
      e.key = "";
      continue;
    }
    out = e.body;
    s_hits++;
    return true;
  }
  return false;
}

bool cacheLookupSd(const String& key, String& out) {
  if (!sdReady() || !clockSynced()) return false;
  String path = sdCachePath(key);
  File f = SD_MMC.open(path, FILE_READ);
  if (!f) return false;
  long expire = f.parseInt();
  // 吃掉第一行剩下的换行
  int c = f.read();
  while (c == '\r' || c == '\n') c = f.read();
  if (c >= 0) {
    out = String((char)c);
    char buf[256];
    while (f.available()) {
      int n = f.readBytes(buf, sizeof(buf));
      if (n <= 0) break;
      out.concat(buf, n);
      if ((int)out.length() > kMaxBodyBytes) { f.close(); return false; }
    }
  }
  f.close();
  if (expire <= (long)time(nullptr)) return false;
  if (out.length() == 0) return false;
  s_hits++;
  Serial.printf("[cache] SD hit %s (%u bytes)\n", key.c_str(), (unsigned)out.length());
  return true;
}

void cacheStoreRam(const String& key, const String& body, uint32_t ttlMs) {
  int slot = -1;
  uint32_t oldest = 0xFFFFFFFFu;
  for (int i = 0; i < kMaxEntries; i++) {
    if (!s_cache[i].used) { slot = i; break; }
    if (s_cache[i].storedMs < oldest) { oldest = s_cache[i].storedMs; slot = i; }
  }
  if (slot < 0) return;
  s_cache[slot].key = key;
  s_cache[slot].body = body;
  s_cache[slot].ttlMs = ttlMs;
  s_cache[slot].storedMs = millis();
  s_cache[slot].used = true;
}

void sdPruneCache() {
  DIR* d = opendir(kSdCacheFsDir);
  if (!d) return;
  struct Entry { String path; time_t mtime; };
  std::vector<Entry> items;
  struct dirent* de;
  while ((de = readdir(d)) != nullptr) {
    const char* nm = de->d_name;
    if (!nm || !strstr(nm, ".cache")) continue;
    String p = String(kSdCacheFsDir) + "/" + nm;
    struct stat st;
    if (stat(p.c_str(), &st) == 0) items.push_back({p, st.st_mtime});
  }
  closedir(d);
  if ((int)items.size() <= kMaxSdFiles) return;
  // 按 mtime 升序删除最旧文件
  for (int i = 1; i < (int)items.size(); i++) {
    Entry key = items[i];
    int j = i - 1;
    while (j >= 0 && items[j].mtime > key.mtime) { items[j + 1] = items[j]; j--; }
    items[j + 1] = key;
  }
  int toDel = (int)items.size() - kMaxSdFiles;
  for (int i = 0; i < toDel; i++) SD_MMC.remove(items[i].path.c_str());
}

void cacheStoreSd(const String& key, const String& body, uint32_t ttlMs) {
  if (!sdReady() || !clockSynced()) return;
  if (!s_sdChecked) {
    SD_MMC.mkdir(kSdCacheDir);
    s_sdChecked = true;
  }
  uint32_t expire = (uint32_t)time(nullptr) + ttlMs / 1000u;
  String content = String(expire) + "\n" + body;
  File f = SD_MMC.open(sdCachePath(key), FILE_WRITE);
  if (!f) return;
  f.write((const uint8_t*)content.c_str(), content.length());
  f.close();
  sdPruneCache();
}

bool cacheLookup(const String& key, String& out) {
  if (cacheLookupRam(key, out)) return true;
  if (cacheLookupSd(key, out)) {
    cacheStoreRam(key, out, 60000);   // 回填 RAM，短期避免重复读 SD
    return true;
  }
  return false;
}

void cacheStore(const String& key, const String& body, uint32_t ttlMs) {
  if (ttlMs == 0 || body.length() == 0 || (int)body.length() > kMaxBodyBytes) return;
  cacheStoreRam(key, body, ttlMs);
  cacheStoreSd(key, body, ttlMs);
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
  String key = cacheKey(url, headers);
  if (!force && cacheLookup(key, out)) {
    if (statusOut) *statusOut = 200;
    return true;
  }
  int code = 0;
  bool ok = httpsGetRaw(url, headers, out, &code);
  if (statusOut) *statusOut = code;
  if (ok) cacheStore(key, out, ttlMs);
  return ok;
}

bool httpsPostRaw(const String& url, const String& headers, const uint8_t* body, size_t bodyLen,
                  String& out, int* statusOut, uint32_t timeoutMs) {
  out = "";
  if (statusOut) *statusOut = 0;
  if (!isHttps(url)) {
    Serial.printf("[http] refuse non-HTTPS POST: %s\n", url.c_str());
    return false;
  }
  if (WiFi.status() != WL_CONNECTED) return false;
  WiFiClientSecure client;
  client.setInsecure();
  client.setTimeout(timeoutMs);
  HTTPClient http;
  http.setTimeout((int)timeoutMs);
  http.setFollowRedirects(HTTPC_DISABLE_FOLLOW_REDIRECTS);
  http.setReuse(false);
  if (!http.begin(client, url)) return false;
  addHeaders(http, headers);
  int code = http.POST((uint8_t*)body, bodyLen);
  if (statusOut) *statusOut = code;
  if (code != HTTP_CODE_OK) {
    Serial.printf("[http] POST %s -> %d\n", url.c_str(), code);
    http.end();
    client.stop();
    return false;
  }
  int size = http.getSize();
  if (size > 65536 && size > 0) {
    http.end(); client.stop();
    return false;
  }
  out = http.getString();
  http.end();
  client.stop();
  return out.length() <= 65536;
}

void httpCacheClear() {
  for (int i = 0; i < kMaxEntries; i++) {
    s_cache[i].used = false;
    s_cache[i].key = "";
    s_cache[i].body = "";
  }
  if (!sdReady()) return;
  DIR* d = opendir(kSdCacheFsDir);
  if (!d) return;
  String names[128];
  int n = 0;
  struct dirent* de;
  while (n < 128 && (de = readdir(d)) != nullptr) {
    if (!strstr(de->d_name, ".cache")) continue;
    names[n++] = String(kSdCacheFsDir) + "/" + de->d_name;
  }
  closedir(d);
  for (int i = 0; i < n; i++) SD_MMC.remove(names[i].c_str());
}

int httpCacheCount() {
  int n = 0;
  for (int i = 0; i < kMaxEntries; i++) if (s_cache[i].used) n++;
  return n;
}

uint32_t httpCacheHits() { return s_hits; }
