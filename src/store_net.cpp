#include "store_net.h"

#include <Arduino.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <errno.h>
#include <string.h>
#include <stdio.h>

#include "httpcache.h"
#include "module_elf.h"
#include "store.h"

namespace {

void copyText(char* dst, size_t cap, const char* src) {
  if (!dst || cap == 0) return;
  size_t i = 0;
  if (src) {
    while (src[i] && i + 1u < cap) { dst[i] = src[i]; ++i; }
  }
  dst[i] = '\0';
}

// 应用层路径（/.act.data/...）转 POSIX SD 路径（/sdcard/.act.data/...），防重复加前缀。
bool toPosixSdPath(const char* appPath, char* out, size_t cap) {
  if (!out || cap == 0 || !appPath || appPath[0] != '/') return false;
  size_t n = strlen(appPath);
  if (n < 2u || n >= cap) return false;
  for (size_t i = 0; i < n; ++i) {
    uint8_t c = (uint8_t)appPath[i];
    if (c <= 0x20u || c == 0x7Fu || c == '\\') return false;
  }
  // 逐段拒绝 "." 与 ".."
  size_t i = 1;
  while (i < n) {
    size_t st = i;
    while (i < n && appPath[i] != '/') ++i;
    size_t sl = i - st;
    if (sl == 0) return false;
    if ((sl == 1u && appPath[st] == '.') ||
        (sl == 2u && appPath[st] == '.' && appPath[st + 1] == '.')) return false;
    if (i < n) ++i;
  }
  const char* prefix = "/sdcard";
  size_t pl = 7u;
  bool already = (n >= 8u && strncmp(appPath, "/sdcard/", 8u) == 0);
  if (already) {
    memcpy(out, appPath, n + 1u);
    return true;
  }
  if (pl + n + 1u > cap) return false;
  memcpy(out, prefix, pl);
  memcpy(out + pl, appPath, n + 1u);
  return true;
}

bool endsPartSuffix(const char* p) {
  size_t n = p ? strlen(p) : 0u;
  return n >= 5u && strcmp(p + n - 5u, ".part") == 0;
}

bool fsReady(void* ctx) {
  (void)ctx;
  return sdReady();
}

bool fsEnsureDir(void* ctx, const char* appDir) {
  (void)ctx;
  char posix[256];
  if (!toPosixSdPath(appDir, posix, sizeof(posix))) return false;
  size_t n = strlen(posix);
  for (size_t i = 1; i <= n; ++i) {
    if (posix[i] == '/' || posix[i] == '\0') {
      char saved = posix[i];
      posix[i] = '\0';
      int rc = ::mkdir(posix, 0755);
      posix[i] = saved;
      if (rc != 0 && errno != EEXIST) return false;
    }
  }
  return true;
}

bool fsExists(void* ctx, const char* appPath) {
  (void)ctx;
  char posix[256];
  struct stat st;
  if (!toPosixSdPath(appPath, posix, sizeof(posix))) return false;
  return ::stat(posix, &st) == 0;
}

int64_t fsSize(void* ctx, const char* appPath) {
  (void)ctx;
  char posix[256];
  struct stat st;
  if (!toPosixSdPath(appPath, posix, sizeof(posix))) return -1;
  if (::stat(posix, &st) != 0) return -1;
  return (int64_t)st.st_size;
}

PkgFd fsOpenRead(void* ctx, const char* appPath) {
  (void)ctx;
  char posix[256];
  if (!toPosixSdPath(appPath, posix, sizeof(posix))) return nullptr;
  int fd = ::open(posix, O_RDONLY);
  if (fd < 0) return nullptr;
  return (PkgFd)(intptr_t)(fd + 1);
}

PkgFd fsOpenWriteTrunc(void* ctx, const char* appPath) {
  (void)ctx;
  // 接口层硬约束：只允许打开 .part 临时文件，正式 .elf 只能由同目录 rename 提交。
  if (!endsPartSuffix(appPath)) return nullptr;
  char posix[256];
  if (!toPosixSdPath(appPath, posix, sizeof(posix))) return nullptr;
  int fd = ::open(posix, O_WRONLY | O_CREAT | O_TRUNC, 0644);
  if (fd < 0) return nullptr;
  return (PkgFd)(intptr_t)(fd + 1);
}

int32_t fsRead(void* ctx, PkgFd fd, uint8_t* dst, uint32_t len) {
  (void)ctx;
  if (!fd || !dst) return -1;
  for (;;) {
    ssize_t r = ::read((int)(intptr_t)fd - 1, dst, len);
    if (r < 0 && errno == EINTR) continue;
    return (int32_t)r;
  }
}

int32_t fsWrite(void* ctx, PkgFd fd, const uint8_t* src, uint32_t len) {
  (void)ctx;
  if (!fd || !src) return -1;
  for (;;) {
    ssize_t w = ::write((int)(intptr_t)fd - 1, src, len);
    if (w < 0 && errno == EINTR) continue;
    return (int32_t)w;
  }
}

bool fsClose(void* ctx, PkgFd fd) {
  (void)ctx;
  if (!fd) return false;
  return ::close((int)(intptr_t)fd - 1) == 0;
}

bool fsRename(void* ctx, const char* fromApp, const char* toApp) {
  (void)ctx;
  char p1[256], p2[256];
  if (!toPosixSdPath(fromApp, p1, sizeof(p1)) || !toPosixSdPath(toApp, p2, sizeof(p2))) return false;
  return ::rename(p1, p2) == 0;
}

bool fsRemove(void* ctx, const char* appPath) {
  (void)ctx;
  char posix[256];
  if (!toPosixSdPath(appPath, posix, sizeof(posix))) return false;
  return ::unlink(posix) == 0;
}

// 会话放堆上，避免把 TLS 缓冲、HTTPClient 和 1KB 读缓冲压入主任务栈。
struct HttpPkgSession {
  WiFiClientSecure secure;
  HTTPClient http;
  uint8_t buf[1024];
};

bool isRedirectCode(int code) {
  return code == 301 || code == 302 || code == 303 || code == 307 || code == 308;
}

void closeSession(HttpPkgSession* sess) {
  if (!sess) return;
  sess->http.end();
  sess->secure.stop();
}

StoreDownloadResult httpPkgGet(void* ctx, const char* httpsUrl, uint32_t maxBytes,
                               uint32_t timeoutMs, StoreByteSink* sink) {
  (void)ctx;
  StoreDownloadResult r;
  r.ok = false;
  r.httpStatus = 0;
  r.receivedBytes = 0u;
  r.timedOut = false;
  r.err = STORE_OK;

  if (!httpsUrl || strncmp(httpsUrl, "https://", 8) != 0 || !sink || !sink->write) {
    r.err = STORE_ERR_URL_SCHEME;
    return r;
  }
  if (WiFi.status() != WL_CONNECTED) {
    r.err = STORE_ERR_DOWNLOAD;
    return r;
  }

  HttpPkgSession* sess = new HttpPkgSession();
  if (!sess) {
    r.err = STORE_ERR_DOWNLOAD;
    return r;
  }

  uint32_t budget = timeoutMs ? timeoutMs : STORE_PKG_TIMEOUT_MS;
  uint32_t t0 = millis();
  String cur = httpsUrl;
  int redirects = 0;

  for (;;) {
    uint32_t elapsed = millis() - t0;
    if (elapsed >= budget) {
      r.err = STORE_ERR_TIMEOUT;
      r.timedOut = true;
      break;
    }
    uint32_t remainMs = budget - elapsed;
    if (remainMs > 60000u) remainMs = 60000u;

    closeSession(sess);
    sess->secure.setInsecure();
    if (!sess->http.begin(sess->secure, cur)) {
      r.err = STORE_ERR_DOWNLOAD;
      break;
    }
    sess->http.setTimeout((uint16_t)remainMs);
    sess->http.setFollowRedirects(HTTPC_DISABLE_FOLLOW_REDIRECTS);
    sess->http.setReuse(false);
    const char* collectKeys[] = {"Location"};
    sess->http.collectHeaders(collectKeys, 1);
    sess->http.addHeader("User-Agent", "Activitized-ePaper");

    int code = sess->http.GET();
    if (isRedirectCode(code)) {
      String loc = sess->http.header("Location");
      if (redirects >= STORE_MAX_REDIRECTS) {
        r.err = STORE_ERR_REDIRECT;
        break;
      }
      char nextBuf[STORE_URL_MAX];
      bool okRedir = storeResolveRedirect(cur.c_str(), loc.c_str(), nextBuf, sizeof(nextBuf));
      closeSession(sess);
      if (!okRedir || strncmp(nextBuf, "https://", 8) != 0) {
        r.err = STORE_ERR_REDIRECT;
        break;
      }
      ++redirects;
      cur = nextBuf;
      continue;
    }

    r.httpStatus = (uint32_t)(code > 0 ? code : 0);
    if (code != HTTP_CODE_OK) {
      r.err = (code <= 0) ? STORE_ERR_DOWNLOAD : STORE_ERR_HTTP;
      break;
    }

    int declared = sess->http.getSize();
    if (declared > 0 && (uint32_t)declared > maxBytes) {
      r.err = STORE_ERR_TOO_LARGE;
      break;
    }

    NetworkClient* stream = sess->http.getStreamPtr();
    if (!stream) {
      r.err = STORE_ERR_DOWNLOAD;
      break;
    }

    bool readFailed = false;
    for (;;) {
      uint32_t nowElapsed = millis() - t0;
      if (nowElapsed >= budget) {
        r.timedOut = true;
        r.err = STORE_ERR_TIMEOUT;
        readFailed = true;
        break;
      }
      int avail = stream->available();
      if (avail <= 0) {
        if (!sess->http.connected()) break;
        yield();
        delay(1);
        continue;
      }
      size_t want = (size_t)avail < sizeof(sess->buf) ? (size_t)avail : sizeof(sess->buf);
      size_t got = stream->read(sess->buf, want);
      if (got <= 0) {
        if (!sess->http.connected()) break;
        yield();
        continue;
      }
      if (r.receivedBytes > maxBytes || got > maxBytes - r.receivedBytes) {
        r.err = STORE_ERR_TOO_LARGE;
        readFailed = true;
        break;
      }
      if (!sink->write(sink->ctx, sess->buf, (uint32_t)got)) {
        r.err = STORE_ERR_PART_WRITE;
        readFailed = true;
        break;
      }
      r.receivedBytes += (uint32_t)got;
      yield();
    }
    if (readFailed) break;
    r.ok = true;
    r.err = STORE_OK;
    break;
  }

  closeSession(sess);
  delete sess;
  return r;
}

}  // namespace

PkgFs makeSdPkgFs() {
  PkgFs fs;
  fs.ctx = nullptr;
  fs.ready = fsReady;
  fs.ensureDir = fsEnsureDir;
  fs.exists = fsExists;
  fs.size = fsSize;
  fs.openRead = fsOpenRead;
  fs.openWriteTrunc = fsOpenWriteTrunc;
  fs.read = fsRead;
  fs.write = fsWrite;
  fs.close = fsClose;
  fs.rename = fsRename;
  fs.remove = fsRemove;
  return fs;
}

StoreDownloader makeHttpsStoreDownloader() {
  StoreDownloader d;
  d.ctx = nullptr;
  d.get = httpPkgGet;
  return d;
}

StoreErr storeFetchIndexHttps(const char* finalIndexUrl, StoreItemMeta* items,
                             uint16_t maxItems, uint16_t& outCount, char* errDetail, size_t cap) {
  outCount = 0;
  if (errDetail && cap) errDetail[0] = '\0';
  if (!finalIndexUrl || strncmp(finalIndexUrl, "https://", 8) != 0) {
    copyText(errDetail, cap, "索引地址非 HTTPS");
    return STORE_ERR_URL_SCHEME;
  }
  String body;
  int status = 0;
  bool ok = httpsGetRaw(String(finalIndexUrl), "User-Agent: Activitized-ePaper\nAccept: application/json\n",
                        body, &status, STORE_INDEX_TIMEOUT_MS);
  if (!ok || status != 200) {
    char msg[64];
    snprintf(msg, sizeof(msg), "索引拉取失败 HTTP %d", status);
    copyText(errDetail, cap, msg);
    return STORE_ERR_HTTP;
  }
  if (body.length() == 0 || body.length() > STORE_INDEX_MAX_BYTES) {
    copyText(errDetail, cap, "索引为空或超过 32KB");
    return STORE_ERR_INDEX_SIZE;
  }
  StoreErr perr = STORE_OK;
  bool pok = storeIndexParse((const uint8_t*)body.c_str(), body.length(), items, maxItems, outCount, perr);
  if (!pok) copyText(errDetail, cap, storeErrText(perr));
  return pok ? STORE_OK : perr;
}

bool sdHookElfPrecheck(void* ctx, const char* appPath) {
  (void)ctx;
  if (!appPath) return false;
  uint32_t sz = 0;
  String why;
  return elfModuleInspectFile(appPath, &sz, why);
}

ActMetaStatus sdHookReadMeta(void* ctx, const char* appPath,
                             ActPkgMeta& meta, uint8_t icon[ACT_ICON_BYTES], ActMetaErr& metaErr) {
  (void)ctx;
  uint32_t flags = 0;
  return appPkgReadEmbedded(appPath, meta, icon, flags, metaErr);
}
