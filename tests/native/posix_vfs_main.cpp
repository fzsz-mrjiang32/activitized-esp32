// POSIX 沙盒文件事务 harness：链接生产 store_proto / act_meta / elf_loader / ssh_crypto。
// 通过 PkgFs 注入真实 POSIX 系统调用与可编程故障，StoreDownloader 使用脚本化假下载器。
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#include <map>
#include <string>
#include <vector>

#include "store_proto.h"
#include "elf_loader.h"
#include "ssh_crypto.h"

namespace {

const uint32_t kMaxFileBuf = STORE_ABS_MAX_PKG_BYTES + 16u;
uint8_t g_fileBuf[kMaxFileBuf];

struct PosixCtx {
  std::string root;
  bool ready = true;
  bool failEnsureDir = false;
  bool failOpenPart = false;
  int failWriteCall = -1;       // 第几次 write 返回 -1（1 起）
  int shortWriteCall = -1;      // 第几次 write 只返回一半（1 起）
  bool failClosePart = false;   // 写句柄 close 落盘后返回 false
  uint32_t failRenameMask = 0;  // 第 N 次 rename 失败：bit (N-1)
  int writeCalls = 0;
  int renameCalls = 0;
  int closePartCalls = 0;
  long long bytesWritten = 0;
  int fdIsWrite[1024];
};

std::string toPosixPath(const PosixCtx* c, const char* appPath) {
  if (!c || !appPath || appPath[0] != '/') return std::string();
  if (strstr(appPath, "..") != nullptr) return std::string();
  return c->root + appPath;
}

bool mkdirs(const std::string& path) {
  if (path.empty()) return false;
  std::string cur;
  size_t i = 0;
  if (path[0] == '/') { cur = "/"; i = 1; }
  while (i < path.size()) {
    size_t slash = path.find('/', i);
    std::string seg = path.substr(i, slash == std::string::npos ? std::string::npos : slash - i);
    if (!seg.empty()) {
      if (cur.size() > 1 || (cur.size() == 1 && cur[0] != '/')) {
        if (cur[cur.size() - 1] != '/') cur += '/';
      } else if (cur.empty()) {
        // 相对路径段
      }
      cur += seg;
      if (::mkdir(cur.c_str(), 0755) != 0 && errno != EEXIST) return false;
    }
    if (slash == std::string::npos) break;
    i = slash + 1;
  }
  return true;
}

bool ensureParentDirs(const std::string& fullPath) {
  size_t slash = fullPath.find_last_of('/');
  if (slash == std::string::npos) return true;
  return mkdirs(fullPath.substr(0, slash));
}

bool writeWholeFile(const std::string& fullPath, const uint8_t* data, size_t len) {
  if (!ensureParentDirs(fullPath)) return false;
  int fd = ::open(fullPath.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
  if (fd < 0) return false;
  size_t off = 0;
  bool ok = true;
  while (off < len) {
    ssize_t w = ::write(fd, data + off, len - off);
    if (w <= 0) { ok = false; break; }
    off += (size_t)w;
  }
  if (::close(fd) != 0) ok = false;
  return ok;
}

bool readWholeFile(const std::string& fullPath, uint8_t* out, uint32_t cap, uint32_t& outLen) {
  outLen = 0;
  int fd = ::open(fullPath.c_str(), O_RDONLY);
  if (fd < 0) return false;
  struct stat st;
  if (fstat(fd, &st) != 0 || st.st_size < 0 || (uint64_t)st.st_size > cap) {
    ::close(fd);
    return false;
  }
  uint32_t total = 0;
  for (;;) {
    ssize_t r = ::read(fd, out + total, cap - total);
    if (r < 0) { if (errno == EINTR) continue; ::close(fd); return false; }
    if (r == 0) break;
    total += (uint32_t)r;
  }
  ::close(fd);
  outLen = total;
  return true;
}

bool endsWith(const char* s, const char* suf) {
  if (!s || !suf) return false;
  size_t ns = strlen(s), nf = strlen(suf);
  return ns >= nf && strcmp(s + ns - nf, suf) == 0;
}

bool pxReady(void* p) { return p && static_cast<PosixCtx*>(p)->ready; }

bool pxEnsureDir(void* p, const char* appDir) {
  PosixCtx* c = static_cast<PosixCtx*>(p);
  if (!c || c->failEnsureDir) return false;
  std::string full = toPosixPath(c, appDir);
  if (full.empty()) return false;
  while (full.size() > c->root.size() + 1 && full[full.size() - 1] == '/') full.pop_back();
  return mkdirs(full);
}

bool pxExists(void* p, const char* appPath) {
  std::string full = toPosixPath(static_cast<PosixCtx*>(p), appPath);
  if (full.empty()) return false;
  struct stat st;
  return ::stat(full.c_str(), &st) == 0;
}

int64_t pxSize(void* p, const char* appPath) {
  std::string full = toPosixPath(static_cast<PosixCtx*>(p), appPath);
  if (full.empty()) return -1;
  struct stat st;
  if (::stat(full.c_str(), &st) != 0) return -1;
  return (int64_t)st.st_size;
}

PkgFd pxOpenRead(void* p, const char* appPath) {
  PosixCtx* c = static_cast<PosixCtx*>(p);
  std::string full = toPosixPath(c, appPath);
  if (full.empty()) return nullptr;
  int fd = ::open(full.c_str(), O_RDONLY);
  if (fd < 0 || fd >= 1024) { if (fd >= 0) ::close(fd); return nullptr; }
  c->fdIsWrite[fd] = 0;
  return reinterpret_cast<PkgFd>((intptr_t)(fd + 1));
}

PkgFd pxOpenWriteTrunc(void* p, const char* appPath) {
  PosixCtx* c = static_cast<PosixCtx*>(p);
  if (!endsWith(appPath, ".part")) return nullptr;  // 仅允许写 .part 临时文件
  if (c->failOpenPart) return nullptr;
  std::string full = toPosixPath(c, appPath);
  if (full.empty() || !ensureParentDirs(full)) return nullptr;
  int fd = ::open(full.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
  if (fd < 0 || fd >= 1024) { if (fd >= 0) ::close(fd); return nullptr; }
  c->fdIsWrite[fd] = 1;
  return reinterpret_cast<PkgFd>((intptr_t)(fd + 1));
}

int32_t pxRead(void*, PkgFd fd, uint8_t* dst, uint32_t len) {
  if (!fd) return -1;
  int realFd = (int)(intptr_t)fd - 1;
  ssize_t r;
  do { r = ::read(realFd, dst, len); } while (r < 0 && errno == EINTR);
  return (int32_t)r;
}

int32_t pxWrite(void* p, PkgFd fd, const uint8_t* src, uint32_t len) {
  PosixCtx* c = static_cast<PosixCtx*>(p);
  if (!fd) return -1;
  int realFd = (int)(intptr_t)fd - 1;
  ++c->writeCalls;
  if (c->failWriteCall == c->writeCalls) return -1;
  uint32_t want = len;
  if (c->shortWriteCall == c->writeCalls && len >= 2u) want = len / 2u;
  ssize_t w;
  do { w = ::write(realFd, src, want); } while (w < 0 && errno == EINTR);
  if (w > 0) c->bytesWritten += w;
  return (int32_t)w;
}

bool pxClose(void* p, PkgFd fd) {
  PosixCtx* c = static_cast<PosixCtx*>(p);
  if (!fd) return false;
  int realFd = (int)(intptr_t)fd - 1;
  bool isWrite = realFd >= 0 && realFd < 1024 && c->fdIsWrite[realFd] == 1;
  if (realFd >= 0 && realFd < 1024) c->fdIsWrite[realFd] = 0;
  int rc = ::close(realFd);
  if (isWrite) ++c->closePartCalls;
  if (isWrite && c->failClosePart) return false;
  return rc == 0;
}

bool pxRename(void* p, const char* fromApp, const char* toApp) {
  PosixCtx* c = static_cast<PosixCtx*>(p);
  ++c->renameCalls;
  if ((c->failRenameMask & (1u << (c->renameCalls - 1))) != 0u) return false;
  std::string fromFull = toPosixPath(c, fromApp);
  std::string toFull = toPosixPath(c, toApp);
  if (fromFull.empty() || toFull.empty()) return false;
  return ::rename(fromFull.c_str(), toFull.c_str()) == 0;
}

bool pxRemove(void* p, const char* appPath) {
  std::string full = toPosixPath(static_cast<PosixCtx*>(p), appPath);
  if (full.empty()) return false;
  return ::unlink(full.c_str()) == 0;
}

PkgFs makePkgFs(PosixCtx& c) {
  PkgFs fs;
  fs.ctx = &c;
  fs.ready = pxReady;
  fs.ensureDir = pxEnsureDir;
  fs.exists = pxExists;
  fs.size = pxSize;
  fs.openRead = pxOpenRead;
  fs.openWriteTrunc = pxOpenWriteTrunc;
  fs.read = pxRead;
  fs.write = pxWrite;
  fs.close = pxClose;
  fs.rename = pxRename;
  fs.remove = pxRemove;
  return fs;
}

// 脚本化假下载器：记录每次 URL，按脚本模拟 302 链、状态码、超时、半包、多字节与翻转 bit。
struct FakeDl {
  std::vector<uint8_t> payload;
  int httpStatus = 200;
  bool timedOut = false;
  int mode = 0;  // 0=完整 1=半包 2=多1字节 3=翻转1bit
  struct Hop { int status; char loc[600]; } hops[8];
  int hopCount = 0;
  int calls = 0;
  char lastUrl[1024];
};

StoreDownloadResult fakeGet(void* p, const char* httpsUrl, uint32_t maxBytes,
                            uint32_t timeoutMs, StoreByteSink* sink) {
  (void)maxBytes; (void)timeoutMs;
  FakeDl* f = static_cast<FakeDl*>(p);
  StoreDownloadResult r;
  r.ok = false; r.httpStatus = 0; r.receivedBytes = 0; r.timedOut = false; r.err = STORE_OK;
  ++f->calls;
  snprintf(f->lastUrl, sizeof(f->lastUrl), "%s", httpsUrl ? httpsUrl : "");

  char cur[STORE_URL_MAX];
  snprintf(cur, sizeof(cur), "%s", httpsUrl ? httpsUrl : "");
  int redirs = 0;
  for (int i = 0; i < f->hopCount; ++i) {
    if (f->hops[i].status != 301 && f->hops[i].status != 302 && f->hops[i].status != 307) continue;
    if (redirs >= STORE_MAX_REDIRECTS) {
      r.err = STORE_ERR_REDIRECT; r.httpStatus = (uint32_t)f->hops[i].status;
      return r;
    }
    char next[STORE_URL_MAX];
    if (!storeResolveRedirect(cur, f->hops[i].loc, next, sizeof(next))) {
      r.err = STORE_ERR_REDIRECT; r.httpStatus = (uint32_t)f->hops[i].status;
      return r;
    }
    if (strncmp(next, "https://", 8) != 0) {
      r.err = STORE_ERR_URL_SCHEME; return r;
    }
    snprintf(cur, sizeof(cur), "%s", next);
    ++redirs;
  }

  if (f->timedOut) {
    r.timedOut = true; r.httpStatus = 0; r.err = STORE_ERR_TIMEOUT;
    return r;
  }
  r.httpStatus = (uint32_t)f->httpStatus;
  if (f->httpStatus != 200) {
    r.err = STORE_ERR_HTTP;
    return r;
  }

  std::vector<uint8_t> body(f->payload.begin(), f->payload.end());
  if (f->mode == 1) body.resize(body.size() / 2u);
  else if (f->mode == 2) body.push_back(0xA5);
  else if (f->mode == 3 && body.size() > 100u) body[100] ^= 0x01u;

  uint32_t sent = 0;
  bool writeOk = true;
  while (sent < body.size()) {
    uint32_t chunk = (uint32_t)(body.size() - sent);
    if (chunk > 256u) chunk = 256u;
    if (!sink->write(sink->ctx, body.data() + sent, chunk)) { writeOk = false; break; }
    sent += chunk;
  }
  r.receivedBytes = sent;
  r.ok = writeOk;
  r.err = writeOk ? STORE_OK : STORE_ERR_DOWNLOAD;
  return r;
}

StoreDownloader makeDl(FakeDl& f) {
  StoreDownloader d;
  d.ctx = &f; d.get = fakeGet;
  return d;
}

bool hookElfPrecheck(void* ctx, const char* appPath) {
  PosixCtx* c = static_cast<PosixCtx*>(ctx);
  std::string full = toPosixPath(c, appPath);
  uint32_t n = 0;
  if (full.empty() || !readWholeFile(full, g_fileBuf, kMaxFileBuf, n)) return false;
  return actelf::elfInspect(g_fileBuf, n, nullptr, nullptr, nullptr) == actelf::ELF_OK;
}

ActMetaStatus hookReadMeta(void* ctx, const char* appPath, ActPkgMeta& meta,
                           uint8_t icon[ACT_ICON_BYTES], ActMetaErr& metaErr) {
  PosixCtx* c = static_cast<PosixCtx*>(ctx);
  std::string full = toPosixPath(c, appPath);
  uint32_t n = 0;
  metaErr = ACT_META_ERR_ELF_HDR;
  if (full.empty() || !readWholeFile(full, g_fileBuf, kMaxFileBuf, n)) {
    memset(&meta, 0, sizeof(meta));
    return ACT_META_INVALID;
  }
  uint32_t flags = 0;
  return actMetaParse(g_fileBuf, n, meta, icon, flags, metaErr);
}

StoreInspectHooks makeHooks(PosixCtx& c) {
  StoreInspectHooks h;
  h.ctx = &c; h.elfPrecheck = hookElfPrecheck; h.readMeta = hookReadMeta;
  return h;
}

std::string sha256Hex(const uint8_t* data, size_t len) {
  ssh::Sha256 h;
  h.update(data, len);
  uint8_t d[32];
  h.finish(d);
  static const char* hex = "0123456789abcdef";
  std::string out;
  for (int i = 0; i < 32; ++i) { out += hex[d[i] >> 4]; out += hex[d[i] & 15]; }
  return out;
}

std::string fileSha256(const std::string& fullPath) {
  uint32_t n = 0;
  if (!readWholeFile(fullPath, g_fileBuf, kMaxFileBuf, n)) return "MISSING";
  return sha256Hex(g_fileBuf, n);
}

StoreItemMeta makeItem(const char* id, const char* name, const char* version,
                       const std::vector<uint8_t>& raw) {
  StoreItemMeta it;
  memset(&it, 0, sizeof(it));
  snprintf(it.id, sizeof(it.id), "%s", id);
  snprintf(it.name, sizeof(it.name), "%s", name);
  snprintf(it.version, sizeof(it.version), "%s", version);
  snprintf(it.author, sizeof(it.author), "activitized");
  snprintf(it.description, sizeof(it.description), "integration fixture");
  it.size = (uint32_t)raw.size();
  snprintf(it.sha256Hex, sizeof(it.sha256Hex), "%s", sha256Hex(raw.data(), raw.size()).c_str());
  return it;
}

bool countResidualRec(const std::string& dir, int& partCount, int& bakCount) {
  DIR* d = opendir(dir.c_str());
  if (!d) return true;  // 目录尚未创建视为无残留
  struct dirent* de;
  bool ok = true;
  while ((de = readdir(d)) != nullptr) {
    if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) continue;
    std::string sub = dir + "/" + de->d_name;
    struct stat st;
    if (stat(sub.c_str(), &st) != 0) { ok = false; break; }
    if (S_ISDIR(st.st_mode)) {
      if (!countResidualRec(sub, partCount, bakCount)) { ok = false; break; }
    } else {
      if (endsWith(de->d_name, ".part")) ++partCount;
      if (endsWith(de->d_name, ".bak")) ++bakCount;
    }
  }
  closedir(d);
  return ok;
}

bool placeInSandbox(PosixCtx& ctx, const char* appPath, const std::vector<uint8_t>& raw) {
  std::string full = toPosixPath(&ctx, appPath);
  return !full.empty() && writeWholeFile(full, raw.data(), raw.size());
}

struct Fix {
  std::map<std::string, std::vector<uint8_t>> files;
  std::map<std::string, std::string> strings;

  std::vector<uint8_t> bytes(const char* key) const {
    auto it = files.find(key);
    return it == files.end() ? std::vector<uint8_t>() : it->second;
  }
};

bool loadFixtures(const std::string& dir, Fix& fix) {
  std::string mf = dir + "/manifest.txt";
  FILE* f = fopen(mf.c_str(), "r");
  if (!f) return false;
  char line[2048];
  while (fgets(line, sizeof(line), f)) {
    char* nl = strchr(line, '\n');
    if (nl) *nl = '\0';
    char* eq = strchr(line, '=');
    if (!eq) continue;
    *eq = '\0';
    std::string key(line), path(eq + 1);
    uint32_t n = 0;
    if (!readWholeFile(path, g_fileBuf, kMaxFileBuf, n)) { fclose(f); return false; }
    fix.files[key] = std::vector<uint8_t>(g_fileBuf, g_fileBuf + n);
  }
  fclose(f);
  return true;
}

#define CHECK_OR_FAIL(cond, msg) do { if (!(cond)) { \
  printf("CHECK_FAIL scenario=%s line=%d msg=%s\n", name, __LINE__, msg); return 1; } } while (0)

int runScenario(const char* name, PosixCtx& ctx, Fix& fix) {
  PkgFs fs = makePkgFs(ctx);
  FakeDl fake;
  fake.payload = fix.bytes("v1");
  StoreDownloader dl = makeDl(fake);
  StoreInspectHooks hooks = makeHooks(ctx);
  StoreInstallReport rep;
  StoreErr reportErr = STORE_OK;

  std::vector<uint8_t> v1 = fix.bytes("v1");
  std::vector<uint8_t> v2 = fix.bytes("v2");
  std::vector<uint8_t> mix = fix.bytes("mix_echo");
  std::string v1Sha = sha256Hex(v1.data(), v1.size());
  std::string v2Sha = sha256Hex(v2.data(), v2.size());
  std::string itemMetaJsonName = "Hello 演示";
  StoreItemMeta it1 = makeItem("hello_demo", itemMetaJsonName.c_str(), "1.0.0", v1);
  StoreItemMeta it2 = makeItem("hello_demo", itemMetaJsonName.c_str(), "2.0.0", v2);
  char targetPath[128];
  storePkgAppPath("hello_demo", targetPath, sizeof(targetPath));
  std::string targetFull = toPosixPath(&ctx, targetPath);
  char rawBuf[STORE_URL_MAX];
  char urlBuf[STORE_URL_MAX];
  storeBuildRawPkgUrl("fzsz-mrjiang32", "activitized-esp32", "main", "hello_demo", rawBuf, sizeof(rawBuf));
  storeBuildUrl("", rawBuf, urlBuf, sizeof(urlBuf));

  auto runInstall = [&](const StoreItemMeta& it, const char* url) -> bool {
    bool ok = storeInstallItem(it, url, fs, dl, hooks, rep);
    if (!ok) {
      printf("INSTALL_FAIL_INFO err=%d text=%s msg=%s item_size=%u bytesWritten=%lld partSizeNow=%lld\n",
             (int)rep.err, storeErrText(rep.err), rep.message, it.size, ctx.bytesWritten, (long long)pxSize(&ctx, "/.act.data/modules/hello_demo.elf.part"));
    }
    return ok;
  };
  auto expectOldV1AndClean = [&]() -> bool {
    return fileSha256(targetFull) == v1Sha;
  };
  auto buildUrl = [&](const char* proxy) -> std::string {
    char b[STORE_URL_MAX];
    if (!storeBuildUrl(proxy, rawBuf, b, sizeof(b))) return std::string();
    return std::string(b);
  };

  bool expectedOk = false;
  StoreErr expectedErr = STORE_OK;

  if (strcmp(name, "install_direct") == 0) {
    std::string u = buildUrl("");
    std::string exp = std::string("https://raw.githubusercontent.com/fzsz-mrjiang32/activitized-esp32/main/store/packages/hello_demo.elf");
    CHECK_OR_FAIL(u == exp, "direct url mismatch");
    expectedOk = true;
    CHECK_OR_FAIL(runInstall(it1, u.c_str()), "install failed");
    CHECK_OR_FAIL(rep.kind == STORE_INST_NEW && strcmp(fake.lastUrl, exp.c_str()) == 0 && fake.calls == 1, "direct report/url");
    CHECK_OR_FAIL(fileSha256(targetFull) == v1Sha, "installed sha mismatch");
  } else if (strcmp(name, "install_default_proxy") == 0) {
    std::string u = buildUrl(STORE_PROXY_DEFAULT);
    CHECK_OR_FAIL(!u.empty(), "default proxy url build failed");
    std::string exp = std::string(STORE_PROXY_DEFAULT) + rawBuf;
    expectedOk = true;
    CHECK_OR_FAIL(runInstall(it1, u.c_str()), "proxy install failed");
    CHECK_OR_FAIL(rep.kind == STORE_INST_NEW && strcmp(fake.lastUrl, exp.c_str()) == 0 && fake.calls == 1, "proxy report/url");
  } else if (strcmp(name, "install_backup_proxy") == 0) {
    std::string u = buildUrl(STORE_PROXY_BACKUP);
    std::string exp = std::string(STORE_PROXY_BACKUP) + rawBuf;
    // 幂等验证：对已被默认/备用代理包装过的完整 URL 再套同一代理前缀，不重复拼接
    char idemBuf[STORE_URL_MAX];
    bool idemOk = storeBuildUrl(STORE_PROXY_BACKUP, u.c_str(), idemBuf, sizeof(idemBuf));
    CHECK_OR_FAIL(u == exp && idemOk && strcmp(idemBuf, u.c_str()) == 0, "backup proxy or idempotency mismatch");
    expectedOk = true;
    CHECK_OR_FAIL(runInstall(it1, u.c_str()), "backup proxy install failed");
    CHECK_OR_FAIL(strcmp(fake.lastUrl, exp.c_str()) == 0, "backup last url");
  } else if (strcmp(name, "http_404") == 0 || strcmp(name, "http_403") == 0 || strcmp(name, "http_500") == 0) {
    fake.httpStatus = atoi(name + 5);
    expectedErr = STORE_ERR_HTTP;
    CHECK_OR_FAIL(!runInstall(it1, urlBuf), "http error accepted");
    CHECK_OR_FAIL(rep.err == expectedErr && fake.calls == 1, "http err code/calls");
  } else if (strcmp(name, "redirect_https_ok") == 0) {
    fake.hopCount = 1; fake.hops[0].status = 302;
    snprintf(fake.hops[0].loc, sizeof(fake.hops[0].loc), "https://cdn.example.com/hello_demo.elf");
    expectedOk = true;
    CHECK_OR_FAIL(runInstall(it1, urlBuf), "https redirect install failed");
    CHECK_OR_FAIL(fileSha256(targetFull) == v1Sha, "redirect target sha");
  } else if (strcmp(name, "redirect_relative_ok") == 0) {
    fake.hopCount = 1; fake.hops[0].status = 302;
    snprintf(fake.hops[0].loc, sizeof(fake.hops[0].loc), "/mirror/hello_demo.elf");
    expectedOk = true;
    CHECK_OR_FAIL(runInstall(it1, urlBuf), "relative redirect failed");
  } else if (strcmp(name, "redirect_http_reject") == 0) {
    fake.hopCount = 1; fake.hops[0].status = 302;
    snprintf(fake.hops[0].loc, sizeof(fake.hops[0].loc), "http://evil.example.com/a.elf");
    CHECK_OR_FAIL(!runInstall(it1, urlBuf), "http redirect accepted");
    CHECK_OR_FAIL(rep.err == STORE_ERR_REDIRECT || rep.err == STORE_ERR_URL_SCHEME, "http redirect err");
  } else if (strcmp(name, "redirect_too_many") == 0) {
    fake.hopCount = 4;
    for (int i = 0; i < 4; ++i) {
      fake.hops[i].status = 302;
      snprintf(fake.hops[i].loc, sizeof(fake.hops[i].loc), "https://cdn.example.com/hop%d.elf", i);
    }
    CHECK_OR_FAIL(!runInstall(it1, urlBuf), "4 redirects accepted");
    CHECK_OR_FAIL(rep.err == STORE_ERR_REDIRECT, "4 redirects err code");
  } else if (strcmp(name, "timeout") == 0) {
    fake.timedOut = true;
    expectedErr = STORE_ERR_TIMEOUT;
    CHECK_OR_FAIL(!runInstall(it1, urlBuf) && rep.err == STORE_ERR_TIMEOUT, "timeout handling");
  } else if (strcmp(name, "half_body") == 0) {
    fake.mode = 1; expectedErr = STORE_ERR_SIZE_MISMATCH;
    CHECK_OR_FAIL(!runInstall(it1, urlBuf) && rep.err == STORE_ERR_SIZE_MISMATCH, "half body accepted");
  } else if (strcmp(name, "extra_1_byte") == 0) {
    fake.mode = 2; expectedErr = STORE_ERR_SIZE_MISMATCH;
    CHECK_OR_FAIL(!runInstall(it1, urlBuf) && rep.err == STORE_ERR_SIZE_MISMATCH, "extra byte accepted");
  } else if (strcmp(name, "flip_1bit") == 0) {
    fake.mode = 3; expectedErr = STORE_ERR_SHA256_MISMATCH;
    CHECK_OR_FAIL(!runInstall(it1, urlBuf) && rep.err == STORE_ERR_SHA256_MISMATCH, "1bit flip accepted");
  } else if (strcmp(name, "index_size_wrong") == 0) {
    StoreItemMeta bad = it1; bad.size -= 1u; expectedErr = STORE_ERR_SIZE_MISMATCH;
    CHECK_OR_FAIL(!runInstall(bad, urlBuf) && rep.err == STORE_ERR_SIZE_MISMATCH, "size mismatch accepted");
  } else if (strcmp(name, "meta_id_mismatch") == 0) {
    fake.payload = (mix);
    StoreItemMeta it = makeItem("hello_demo", itemMetaJsonName.c_str(), "1.2.0", mix);
    expectedErr = STORE_ERR_META_ID;
    CHECK_OR_FAIL(!runInstall(it, urlBuf) && rep.err == STORE_ERR_META_ID, "id mismatch accepted");
  } else if (strcmp(name, "meta_version_mismatch") == 0) {
    StoreItemMeta bad = it1; snprintf(bad.version, sizeof(bad.version), "9.9.9");
    expectedErr = STORE_ERR_META_VERSION;
    CHECK_OR_FAIL(!runInstall(bad, urlBuf) && rep.err == STORE_ERR_META_VERSION, "version mismatch accepted");
  } else if (strcmp(name, "meta_name_mismatch") == 0) {
    StoreItemMeta bad = it1; snprintf(bad.name, sizeof(bad.name), "Wrong Name");
    expectedErr = STORE_ERR_META_NAME;
    CHECK_OR_FAIL(!runInstall(bad, urlBuf) && rep.err == STORE_ERR_META_NAME, "name mismatch accepted");
  } else if (strcmp(name, "meta_only") == 0) {
    fake.payload = (fix.bytes("meta_only"));
    std::vector<uint8_t> b = fix.bytes("meta_only");
    StoreItemMeta it = makeItem("hello_demo", itemMetaJsonName.c_str(), "1.0.0", b);
    expectedErr = STORE_ERR_META_MISSING;
    CHECK_OR_FAIL(!runInstall(it, urlBuf) && rep.err == STORE_ERR_META_MISSING, "meta_only accepted");
  } else if (strcmp(name, "abi3") == 0) {
    /* ABI 放宽 1..2 后：abi=2 合法入库（abi2_ok 场景），abi=3/0 仍拒绝 */
    fake.payload = (fix.bytes("abi3"));
    std::vector<uint8_t> b = fix.bytes("abi3");
    StoreItemMeta it = makeItem("hello_demo", itemMetaJsonName.c_str(), "1.0.0", b);
    expectedErr = STORE_ERR_ABI;
    CHECK_OR_FAIL(!runInstall(it, urlBuf) && rep.err == STORE_ERR_ABI, "abi3 accepted");
  } else if (strcmp(name, "abi2_ok") == 0) {
    fake.payload = (fix.bytes("abi2"));
    std::vector<uint8_t> b = fix.bytes("abi2");
    StoreItemMeta it = makeItem("hello_demo", itemMetaJsonName.c_str(), "1.0.0", b);
    std::string abi2Sha = sha256Hex(b.data(), b.size());
    expectedOk = true;
    CHECK_OR_FAIL(runInstall(it, urlBuf), "abi2 install failed");
    CHECK_OR_FAIL(rep.kind == STORE_INST_NEW && fileSha256(targetFull) == abi2Sha,
                  "abi2 target wrong");
  } else if (strcmp(name, "bad_machine") == 0) {
    fake.payload = (fix.bytes("bad_machine"));
    std::vector<uint8_t> b = fix.bytes("bad_machine");
    StoreItemMeta it = makeItem("hello_demo", itemMetaJsonName.c_str(), "1.0.0", b);
    expectedErr = STORE_ERR_ELF_PRECHECK;
    CHECK_OR_FAIL(!runInstall(it, urlBuf) && rep.err == STORE_ERR_ELF_PRECHECK, "bad machine accepted");
  } else if (strcmp(name, "not_elf") == 0) {
    fake.payload = (fix.bytes("not_elf"));
    std::vector<uint8_t> b = fix.bytes("not_elf");
    StoreItemMeta it = makeItem("hello_demo", itemMetaJsonName.c_str(), "1.0.0", b);
    expectedErr = STORE_ERR_ELF_PRECHECK;
    CHECK_OR_FAIL(!runInstall(it, urlBuf) && rep.err == STORE_ERR_ELF_PRECHECK, "not elf accepted");
  } else if (strcmp(name, "bare_no_meta") == 0) {
    fake.payload = (fix.bytes("bare"));
    std::vector<uint8_t> b = fix.bytes("bare");
    StoreItemMeta it = makeItem("hello_demo", itemMetaJsonName.c_str(), "1.0.0", b);
    expectedErr = STORE_ERR_META_MISSING;
    CHECK_OR_FAIL(!runInstall(it, urlBuf) && rep.err == STORE_ERR_META_MISSING, "bare elf accepted");
  } else if (strcmp(name, "bad_index_matrix") == 0) {
    StoreItemMeta arr[4];
    uint16_t cnt = 0;
    StoreErr ie = STORE_OK;
    const char* bad1 = "not json at all";
    CHECK_OR_FAIL(!storeIndexParse((const uint8_t*)bad1, strlen(bad1), arr, 4, cnt, ie) && ie == STORE_ERR_INDEX_JSON, "non-json index accepted");
    const char* bad2 = "{\"format_version\":1}";
    CHECK_OR_FAIL(!storeIndexParse((const uint8_t*)bad2, strlen(bad2), arr, 4, cnt, ie) && ie == STORE_ERR_INDEX_FORMAT, "missing packages accepted");
    std::string big(33000u, ' ');
    CHECK_OR_FAIL(!storeIndexParse((const uint8_t*)big.data(), big.size(), arr, 4, cnt, ie) && ie == STORE_ERR_INDEX_SIZE, "oversize index accepted");
    const char* bad4 = "{\"format_version\":1,\"packages\":[{\"id\":\"pkg_one\",\"name\":\"A\",\"version\":\"1.0.0\",\"size\":100,\"sha256\":\"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef\"},{\"id\":\"pkg_one\",\"name\":\"B\",\"version\":\"1.0.0\",\"size\":100,\"sha256\":\"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef\"}]}";
    CHECK_OR_FAIL(!storeIndexParse((const uint8_t*)bad4, strlen(bad4), arr, 4, cnt, ie) && ie == STORE_ERR_INDEX_DUP_ID, "dup id index accepted");
    // 正向对照：真实 store/index.json 能解析且包体请求计数仍为 0
    std::vector<uint8_t> goodIdx = fix.bytes("index_json");
    CHECK_OR_FAIL(storeIndexParse(goodIdx.data(), goodIdx.size(), arr, 4, cnt, ie) && cnt == 4 && ie == STORE_OK, "real index rejected");
    CHECK_OR_FAIL(fake.calls == 0, "index parse triggered package download");
    reportErr = STORE_OK;
  } else if (strcmp(name, "update_ok") == 0) {
    fake.payload = v2;
    CHECK_OR_FAIL(placeInSandbox(ctx, targetPath, v1), "preinstall v1 failed");
    expectedOk = true;
    CHECK_OR_FAIL(runInstall(it2, urlBuf), "update to v2 failed");
    CHECK_OR_FAIL(rep.kind == STORE_INST_UPDATED && fileSha256(targetFull) == v2Sha, "update target not v2");
  } else if (strcmp(name, "dedup_version_differs") == 0) {
    /* 同 size+sha 但索引 version 与包内嵌 version 不一致：去重捷径不得命中，
     * 必须触发完整下载校验路径（fake.calls==1）并由逐字段校验拒绝 */
    CHECK_OR_FAIL(placeInSandbox(ctx, targetPath, v1), "preinstall v1 failed");
    StoreItemMeta bad = it1;
    snprintf(bad.version, sizeof(bad.version), "9.9.9");
    fake.payload = v1;
    expectedErr = STORE_ERR_META_VERSION;
    CHECK_OR_FAIL(!runInstall(bad, urlBuf) && rep.err == STORE_ERR_META_VERSION,
                  "stale version deduped");
    CHECK_OR_FAIL(fake.calls == 1, "dedup fallthrough did not download");
  } else if (strcmp(name, "dedup_same") == 0) {
    CHECK_OR_FAIL(placeInSandbox(ctx, targetPath, v1), "preinstall v1 failed");
    expectedOk = true;
    CHECK_OR_FAIL(runInstall(it1, urlBuf), "dedup install failed");
    CHECK_OR_FAIL(rep.kind == STORE_INST_SAME && fake.calls == 0 && fileSha256(targetFull) == v1Sha, "dedup not skipped");
  } else if (strcmp(name, "upd_bad_sha") == 0) {
    fake.payload = v2;
    CHECK_OR_FAIL(placeInSandbox(ctx, targetPath, v1), "preinstall v1 failed");
    StoreItemMeta bad = it2; snprintf(bad.sha256Hex, sizeof(bad.sha256Hex), "%064d", 0);
    expectedErr = STORE_ERR_SHA256_MISMATCH;
    CHECK_OR_FAIL(!runInstall(bad, urlBuf) && rep.err == STORE_ERR_SHA256_MISMATCH, "bad sha accepted");
    CHECK_OR_FAIL(expectOldV1AndClean(), "old target modified");
  } else if (strcmp(name, "upd_bad_size") == 0) {
    fake.payload = v2;
    CHECK_OR_FAIL(placeInSandbox(ctx, targetPath, v1), "preinstall v1 failed");
    StoreItemMeta bad = it2; bad.size += 1u; expectedErr = STORE_ERR_SIZE_MISMATCH;
    CHECK_OR_FAIL(!runInstall(bad, urlBuf) && rep.err == STORE_ERR_SIZE_MISMATCH, "bad size accepted");
    CHECK_OR_FAIL(expectOldV1AndClean(), "old target modified");
  } else if (strcmp(name, "upd_write_fail") == 0) {
    fake.payload = v2;
    CHECK_OR_FAIL(placeInSandbox(ctx, targetPath, v1), "preinstall v1 failed");
    ctx.failWriteCall = 3; expectedErr = STORE_ERR_PART_WRITE;
    CHECK_OR_FAIL(!runInstall(it2, urlBuf) && rep.err == STORE_ERR_PART_WRITE, "write fail accepted");
    CHECK_OR_FAIL(expectOldV1AndClean(), "old target modified after write fail");
  } else if (strcmp(name, "upd_short_write_fail") == 0) {
    fake.payload = v2;
    CHECK_OR_FAIL(placeInSandbox(ctx, targetPath, v1), "preinstall v1 failed");
    ctx.shortWriteCall = 2; ctx.failWriteCall = 5; expectedErr = STORE_ERR_PART_WRITE;
    CHECK_OR_FAIL(!runInstall(it2, urlBuf) && rep.err == STORE_ERR_PART_WRITE, "short write fail accepted");
    CHECK_OR_FAIL(expectOldV1AndClean(), "old target modified after short write");
  } else if (strcmp(name, "upd_close_fail") == 0) {
    fake.payload = v2;
    CHECK_OR_FAIL(placeInSandbox(ctx, targetPath, v1), "preinstall v1 failed");
    ctx.failClosePart = true; expectedErr = STORE_ERR_PART_WRITE;
    CHECK_OR_FAIL(!runInstall(it2, urlBuf) && rep.err == STORE_ERR_PART_WRITE, "close fail accepted");
    CHECK_OR_FAIL(expectOldV1AndClean(), "old target modified after close fail");
  } else if (strcmp(name, "part_open_fail") == 0) {
    fake.payload = v2;
    CHECK_OR_FAIL(placeInSandbox(ctx, targetPath, v1), "preinstall v1 failed");
    ctx.failOpenPart = true; expectedErr = STORE_ERR_PART_OPEN;
    CHECK_OR_FAIL(!runInstall(it2, urlBuf) && rep.err == STORE_ERR_PART_OPEN && fake.calls == 0, "part open fail handling");
    CHECK_OR_FAIL(expectOldV1AndClean(), "old target modified on part open fail");
  } else if (strcmp(name, "upd_bak_rename_fail") == 0) {
    fake.payload = v2;
    CHECK_OR_FAIL(placeInSandbox(ctx, targetPath, v1), "preinstall v1 failed");
    ctx.failRenameMask = 1u << 0; expectedErr = STORE_ERR_BACKUP_RENAME;
    CHECK_OR_FAIL(!runInstall(it2, urlBuf) && rep.err == STORE_ERR_BACKUP_RENAME, "backup rename fail accepted");
    CHECK_OR_FAIL(expectOldV1AndClean(), "old target modified after backup rename fail");
  } else if (strcmp(name, "upd_commit_rename_fail") == 0) {
    fake.payload = v2;
    CHECK_OR_FAIL(placeInSandbox(ctx, targetPath, v1), "preinstall v1 failed");
    ctx.failRenameMask = 1u << 1; expectedErr = STORE_ERR_COMMIT_RENAME;
    CHECK_OR_FAIL(!runInstall(it2, urlBuf) && rep.err == STORE_ERR_COMMIT_RENAME, "commit rename fail accepted");
    CHECK_OR_FAIL(expectOldV1AndClean(), "old target modified after rollback");
  } else if (strcmp(name, "upd_rollback_fail_cleanup") == 0) {
    fake.payload = v2;
    CHECK_OR_FAIL(placeInSandbox(ctx, targetPath, v1), "preinstall v1 failed");
    ctx.failRenameMask = (1u << 1) | (1u << 2);  // commit rename 与首次回滚都失败
    expectedErr = STORE_ERR_ROLLBACK;
    CHECK_OR_FAIL(!runInstall(it2, urlBuf) && rep.err == STORE_ERR_ROLLBACK, "rollback fail code mismatch");
    CHECK_OR_FAIL(expectOldV1AndClean(), "cleanupFailedTxn did not restore old target");
  } else if (strcmp(name, "sd_not_ready") == 0) {
    ctx.ready = false; expectedErr = STORE_ERR_SD_NOT_READY;
    CHECK_OR_FAIL(!runInstall(it1, urlBuf) && rep.err == STORE_ERR_SD_NOT_READY && fake.calls == 0, "sd not ready install");
  } else if (strcmp(name, "http_scheme_reject") == 0) {
    expectedErr = STORE_ERR_URL_SCHEME;
    CHECK_OR_FAIL(!runInstall(it1, "http://raw.githubusercontent.com/x/y.elf") && rep.err == STORE_ERR_URL_SCHEME && fake.calls == 0,
                  "non https url accepted");
  } else if (strcmp(name, "import_ok") == 0) {
    CHECK_OR_FAIL(placeInSandbox(ctx, "/import_src/hello_demo.elf", v1), "place import src failed");
    expectedOk = true;
    CHECK_OR_FAIL(storeImportLocal("/import_src/hello_demo.elf", fs, hooks, rep), "import failed");
    CHECK_OR_FAIL(rep.kind == STORE_INST_NEW && fileSha256(targetFull) == v1Sha, "import target wrong");
    CHECK_OR_FAIL(fileSha256(toPosixPath(&ctx, "/import_src/hello_demo.elf")) == v1Sha, "import source deleted");
  } else if (strcmp(name, "import_bare_reject") == 0) {
    std::vector<uint8_t> b = fix.bytes("bare");
    CHECK_OR_FAIL(placeInSandbox(ctx, "/import_src/bare.elf", b), "place bare src failed");
    expectedErr = STORE_ERR_META_MISSING;
    CHECK_OR_FAIL(!storeImportLocal("/import_src/bare.elf", fs, hooks, rep) && rep.err == STORE_ERR_META_MISSING, "bare import accepted");
    CHECK_OR_FAIL(!pxExists(&ctx, targetPath) && fileSha256(toPosixPath(&ctx, "/import_src/bare.elf")) == sha256Hex(b.data(), b.size()),
                  "bare import side effect");
  } else if (strcmp(name, "import_self_path") == 0) {
    CHECK_OR_FAIL(placeInSandbox(ctx, targetPath, v1), "preinstall v1 failed");
    expectedOk = true;
    CHECK_OR_FAIL(storeImportLocal(targetPath, fs, hooks, rep), "self import failed");
    CHECK_OR_FAIL(rep.kind == STORE_INST_SAME && fileSha256(targetFull) == v1Sha, "self import not idempotent");
  } else if (strcmp(name, "uninstall_ok") == 0) {
    CHECK_OR_FAIL(placeInSandbox(ctx, targetPath, v1), "preinstall v1 failed");
    CHECK_OR_FAIL(placeInSandbox(ctx, "/import_src/hello_demo.elf", v2), "place external src failed");
    std::string extSha = fileSha256(toPosixPath(&ctx, "/import_src/hello_demo.elf"));
    expectedOk = true;
    CHECK_OR_FAIL(storeUninstallPackage("hello_demo.elf", fs, rep), "uninstall failed");
    CHECK_OR_FAIL(!pxExists(&ctx, targetPath) && fileSha256(toPosixPath(&ctx, "/import_src/hello_demo.elf")) == extSha,
                  "uninstall touched wrong file");
    CHECK_OR_FAIL(!storeUninstallPackage("../hello_demo.elf", fs, rep) && rep.err == STORE_ERR_ARG, "traversal uninstall accepted");
    CHECK_OR_FAIL(!storeUninstallPackage("hello_demo.elf.part", fs, rep) && rep.err == STORE_ERR_ARG, ".part uninstall accepted");
  } else if (strcmp(name, "recovery_and_names") == 0) {
    // storeRecoveryDecide 全 8 组合
    for (int t = 0; t < 2; ++t) for (int p = 0; p < 2; ++p) for (int b = 0; b < 2; ++b) {
      PkgRecoveryAction act = storeRecoveryDecide(t != 0, p != 0, b != 0);
      PkgRecoveryAction want = (!t && b) ? PKG_REC_RESTORE_BAK :
                               (t && b && p) ? PKG_REC_REMOVE_PART_AND_BAK :
                               (t && b) ? PKG_REC_REMOVE_BAK :
                               (p ? PKG_REC_REMOVE_PART : PKG_REC_NONE);
      CHECK_OR_FAIL(act == want, "recovery decide truth table mismatch");
    }
    CHECK_OR_FAIL(storeIsModuleElfName("abc.elf") && storeIsModuleElfName("a.elf"), "valid elf name rejected");
    CHECK_OR_FAIL(!storeIsModuleElfName("abc.bin") && !storeIsModuleElfName("abc.elf.part") &&
                  !storeIsModuleElfName("abc.elf.bak") && !storeIsModuleElfName(".hidden.elf") &&
                  !storeIsModuleElfName("../abc.elf") && !storeIsModuleElfName("a b.elf"), "bad module name accepted");
    CHECK_OR_FAIL(storeIsSafeAppPath("/import_src/a.elf", true) && !storeIsSafeAppPath("/sdcard/a.elf", true) &&
                  !storeIsSafeAppPath("/a/../b.elf", true), "safe app path check failed");
    // storeCommitPart 直接提交新包与覆盖旧包
    char partPath[128];
    storePkgPartPath("hello_demo", partPath, sizeof(partPath));
    CHECK_OR_FAIL(placeInSandbox(ctx, partPath, v1), "place part failed");
    expectedOk = true;
    CHECK_OR_FAIL(storeCommitPart(fs, "hello_demo", rep) && rep.kind == STORE_INST_NEW && fileSha256(targetFull) == v1Sha,
                  "commitPart new failed");
    CHECK_OR_FAIL(placeInSandbox(ctx, partPath, v2), "place part v2 failed");
    CHECK_OR_FAIL(storeCommitPart(fs, "hello_demo", rep) && rep.kind == STORE_INST_UPDATED && fileSha256(targetFull) == v2Sha,
                  "commitPart update failed");
  } else {
    printf("UNKNOWN_SCENARIO %s\n", name);
    return 2;
  }

  (void)expectedOk; (void)expectedErr; (void)reportErr;
  // 校验沙盒中 16 个 .bin 模块不会被误当作 ELF（独立上限与过滤不混淆）
  if (strcmp(name, "recovery_and_names") == 0) {
    char binName[64];
    for (int i = 0; i < 16; ++i) {
      snprintf(binName, sizeof(binName), "mod%02d.bin", i);
      CHECK_OR_FAIL(!storeIsModuleElfName(binName), ".bin module confused as ELF");
    }
  }
  int partCount = 0, bakCount = 0;
  CHECK_OR_FAIL(countResidualRec(ctx.root, partCount, bakCount), "residual walk failed");
  CHECK_OR_FAIL(partCount == 0 && bakCount == 0, "residual .part/.bak found");

  std::string tsha = fileSha256(targetFull);
  printf("TARGET_SHA %s\n", tsha.c_str());
  printf("TXN_OK scenario=%s dl_calls=%d write_calls=%d rename_calls=%d part=0 bak=0\n",
         name, fake.calls, ctx.writeCalls, ctx.renameCalls);
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  std::string scenario, sandbox, fixtures;
  for (int i = 1; i + 1 < argc; i += 2) {
    std::string k(argv[i]), v(argv[i + 1]);
    if (k == "--scenario") scenario = v;
    else if (k == "--sandbox") sandbox = v;
    else if (k == "--fixtures") fixtures = v;
  }
  if (scenario.empty() || sandbox.empty() || fixtures.empty()) {
    fprintf(stderr, "usage: posix_vfs --scenario S --sandbox DIR --fixtures DIR\n");
    return 2;
  }
  Fix fix;
  if (!loadFixtures(fixtures, fix)) {
    fprintf(stderr, "failed to load fixtures from %s\n", fixtures.c_str());
    return 2;
  }
  PosixCtx ctx;
  ctx.root = sandbox;
  memset(ctx.fdIsWrite, 0, sizeof(ctx.fdIsWrite));
  if (::mkdir(sandbox.c_str(), 0755) != 0 && errno != EEXIST) {
    fprintf(stderr, "mkdir sandbox failed\n");
    return 2;
  }
  return runScenario(scenario.c_str(), ctx, fix);
}
