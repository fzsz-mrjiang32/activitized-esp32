#include "store_proto.h"
#include "ssh_crypto.h"
#include <string.h>

namespace {

size_t bLen(const char* s, size_t cap = 1024u) {
  size_t n = 0;
  if (!s) return 0;
  while (n < cap && s[n]) ++n;
  return n;
}

bool strEq(const char* a, const char* b) {
  if (!a || !b) return false;
  size_t i = 0;
  while (a[i] && b[i]) {
    if (a[i] != b[i]) return false;
    ++i;
  }
  return a[i] == b[i];
}

bool startsWith(const char* s, const char* prefix) {
  if (!s || !prefix) return false;
  size_t i = 0;
  while (prefix[i]) {
    if (s[i] != prefix[i]) return false;
    ++i;
  }
  return true;
}

bool endsWithLower(const char* s, const char* suffix) {
  if (!s || !suffix) return false;
  size_t ns = bLen(s, 2048u), nf = bLen(suffix, 64u);
  if (nf == 0 || ns < nf) return false;
  size_t base = ns - nf;
  for (size_t i = 0; i < nf; ++i) {
    char a = s[base + i];
    if (a >= 'A' && a <= 'Z') a = (char)(a - 'A' + 'a');
    char b = suffix[i];
    if (b >= 'A' && b <= 'Z') b = (char)(b - 'A' + 'a');
    if (a != b) return false;
  }
  return true;
}

bool containsSubN(const char* s, size_t n, const char* sub, size_t sn) {
  if (sn == 0 || n < sn) return false;
  for (size_t i = 0; i + sn <= n; ++i) {
    bool same = true;
    for (size_t k = 0; k < sn; ++k) {
      if (s[i + k] != sub[k]) { same = false; break; }
    }
    if (same) return true;
  }
  return false;
}

void copyOut(char* dst, size_t cap, const char* src) {
  if (!dst || cap == 0) return;
  size_t n = bLen(src, 4096u);
  if (n >= cap) n = cap - 1u;
  for (size_t i = 0; i < n; ++i) dst[i] = src[i];
  dst[n] = '\0';
}

struct Writer {
  char* out;
  size_t cap;
  size_t len;
  bool ok;
};

void wAddN(Writer& w, const char* s, size_t n) {
  if (!w.ok || !w.out || w.cap == 0) { w.ok = false; return; }
  if (w.len >= w.cap || n >= w.cap - w.len) { w.ok = false; w.out[0] = '\0'; return; }
  for (size_t i = 0; i < n; ++i) w.out[w.len + i] = s[i];
  w.len += n;
  w.out[w.len] = '\0';
}

void wAdd(Writer& w, const char* s) {
  wAddN(w, s, bLen(s, 2048u));
}

bool isWsChar(char c) {
  return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

bool hasCtrlOrSpace(const char* s, size_t n) {
  for (size_t i = 0; i < n; ++i) {
    unsigned char c = (unsigned char)s[i];
    if (c <= 0x20u || c == 0x7F) return true;
  }
  return false;
}

bool tokenOwnerRepo(const char* s) {
  if (!s) return false;
  size_t n = bLen(s, 128u);
  if (n < 1 || n > 64) return false;
  if ((n == 1 && s[0] == '.') || (n == 2 && s[0] == '.' && s[1] == '.')) return false;
  for (size_t i = 0; i < n; ++i) {
    char c = s[i];
    if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
          (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-')) return false;
  }
  return true;
}

bool tokenRef(const char* s) {
  if (!s) return false;
  size_t n = bLen(s, 256u);
  if (n < 1 || n > 128 || s[0] == '/' || s[n - 1] == '/') return false;
  for (size_t i = 0; i < n; ++i) {
    char c = s[i];
    if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
          (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '/' || c == '-')) return false;
  }
  if (containsSubN(s, n, "//", 2u) || containsSubN(s, n, "..", 2u)) return false;
  return true;
}

bool rawUrlShapeOk(const char* url) {
  if (!url || !startsWith(url, "https://")) return false;
  size_t n = bLen(url, STORE_URL_MAX);
  if (n <= 8u || n >= STORE_URL_MAX || startsWith(url, "https://https://")) return false;
  if (url[8] == '/' || hasCtrlOrSpace(url, n)) return false;
  if (containsSubN(url, n, "#", 1u) || containsSubN(url, n, "?", 1u) ||
      containsSubN(url, n, "\\", 1u) || containsSubN(url, n, "..", 2u)) return false;
  return true;
}

int hexNib(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

bool shaHexFormat(const char* hex, bool lowerOnly, char* lowerOut) {
  if (!hex || bLen(hex, 80u) != 64u) return false;
  for (int i = 0; i < 64; ++i) {
    char c = hex[i];
    bool digit = (c >= '0' && c <= '9');
    bool lower = (c >= 'a' && c <= 'f');
    bool upper = (c >= 'A' && c <= 'F');
    if (!digit && !lower && !(upper && !lowerOnly)) return false;
    if (lowerOut) lowerOut[i] = upper ? (char)(c - 'A' + 'a') : c;
  }
  if (lowerOut) lowerOut[64] = '\0';
  return true;
}

bool nameBytesValid(const char* s, size_t cap, size_t maxLen) {
  size_t n = bLen(s, cap);
  if (n < 1 || n > maxLen) return false;
  for (size_t i = 0; i < n; ++i) {
    if (s[i] == '\0') return false;
  }
  for (size_t i = 0; i < n; ++i) {
    uint8_t c = (uint8_t)s[i];
    if (c == 0x7Fu || c < 0x20u) return false;
  }
  return true;
}

struct PkgPaths {
  char target[128];
  char part[128];
  char bak[128];
};

bool makePkgPaths(const char* id, PkgPaths& p) {
  return storePkgAppPath(id, p.target, sizeof(p.target)) &&
         storePkgPartPath(id, p.part, sizeof(p.part)) &&
         storePkgBakPath(id, p.bak, sizeof(p.bak));
}

void reportInit(StoreInstallReport& report) {
  report.err = STORE_OK;
  report.kind = STORE_INST_NEW;
  report.installedSize = 0;
  report.message[0] = '\0';
}

bool removePresent(PkgFs& fs, const char* p) {
  if (!fs.exists(fs.ctx, p)) return true;
  return fs.remove(fs.ctx, p);
}

void cleanupFailedTxn(PkgFs& fs, const PkgPaths& paths) {
  if (!fs.remove || !fs.rename || !fs.exists) return;
  removePresent(fs, paths.part);
  if (fs.exists(fs.ctx, paths.bak)) {
    if (!fs.exists(fs.ctx, paths.target)) {
      fs.rename(fs.ctx, paths.bak, paths.target);
    }
    if (fs.exists(fs.ctx, paths.bak)) {
      fs.remove(fs.ctx, paths.bak);
    }
  }
}

bool finishFail(PkgFs& fs, const PkgPaths& paths, StoreInstallReport& report,
                StoreErr e, const char* msg) {
  cleanupFailedTxn(fs, paths);
  report.err = e;
  report.kind = STORE_INST_NEW;
  report.installedSize = 0;
  copyOut(report.message, sizeof(report.message), msg ? msg : storeErrText(e));
  return false;
}

bool fsReadyAndDir(PkgFs& fs) {
  if (!fs.ready || !fs.ensureDir || !fs.exists || !fs.size ||
      !fs.openRead || !fs.openWriteTrunc || !fs.read || !fs.write ||
      !fs.close || !fs.rename || !fs.remove) return false;
  return fs.ready(fs.ctx);
}

bool hashFsFile(PkgFs& fs, const char* path, uint8_t digest[32], uint32_t& totalOut) {
  totalOut = 0;
  uint8_t buf[1024];
  PkgFd fd = fs.openRead(fs.ctx, path);
  if (!fd) return false;
  ssh::Sha256 h;
  bool ok = true;
  for (;;) {
    int32_t r = fs.read(fs.ctx, fd, buf, 1024u);
    if (r < 0) { ok = false; break; }
    if (r == 0) break;
    if (totalOut + (uint32_t)r > STORE_ABS_MAX_PKG_BYTES) { ok = false; break; }
    h.update(buf, (size_t)r);
    totalOut += (uint32_t)r;
  }
  if (!fs.close(fs.ctx, fd)) ok = false;
  if (ok) h.finish(digest);
  return ok;
}

StoreErr checkHookMeta(StoreInspectHooks& hooks, const char* path, ActPkgMeta& meta) {
  memset(&meta, 0, sizeof(meta));
  uint8_t icon[ACT_ICON_BYTES];
  memset(icon, 0, sizeof(icon));
  ActMetaErr me = ACT_META_ERR_OK;
  ActMetaStatus st = hooks.readMeta(hooks.ctx, path, meta, icon, me);
  if (st == ACT_META_OK) return STORE_OK;
  if (me == ACT_META_ERR_ABI) return STORE_ERR_ABI;
  if (st == ACT_META_NO_EMBED || st == ACT_META_META_ONLY || st == ACT_META_ICON_ONLY) {
    return STORE_ERR_META_MISSING;
  }
  return STORE_ERR_META_INVALID;
}

// 同目录 .part -> .bak -> .elf 提交，失败尽力回滚并清临时文件。
StoreErr commitPartInner(PkgFs& fs, const PkgPaths& paths, StoreInstallReport& report) {
  if (!fs.exists(fs.ctx, paths.part) || fs.size(fs.ctx, paths.part) <= 0) {
    return STORE_ERR_PART_OPEN;
  }
  if (!fs.exists(fs.ctx, paths.target)) {
    if (!fs.rename(fs.ctx, paths.part, paths.target)) {
      removePresent(fs, paths.part);
      return STORE_ERR_COMMIT_RENAME;
    }
    return STORE_OK;
  }
  if (fs.exists(fs.ctx, paths.bak)) {
    if (!fs.remove(fs.ctx, paths.bak)) return STORE_ERR_BACKUP_RENAME;
  }
  if (!fs.rename(fs.ctx, paths.target, paths.bak)) {
    removePresent(fs, paths.part);
    return STORE_ERR_BACKUP_RENAME;
  }
  if (fs.rename(fs.ctx, paths.part, paths.target)) {
    for (int i = 0; i < 3 && fs.exists(fs.ctx, paths.bak); ++i) {
      fs.remove(fs.ctx, paths.bak);
    }
    if (fs.exists(fs.ctx, paths.bak)) {
      copyOut(report.message, sizeof(report.message), "安装成功，旧备份待下次启动清理");
    }
    return STORE_OK;
  }
  bool rolledBack = fs.rename(fs.ctx, paths.bak, paths.target);
  removePresent(fs, paths.part);
  return rolledBack ? STORE_ERR_COMMIT_RENAME : STORE_ERR_ROLLBACK;
}

bool storeItemSelfValid(const StoreItemMeta& item) {
  if (!actMetaIdValid(item.id) || !actMetaVersionValid(item.version)) return false;
  if (!nameBytesValid(item.name, sizeof(item.name), ACT_NAME_MAX)) return false;
  if (item.size < STORE_MIN_PKG_BYTES || item.size > STORE_MAX_PKG_BYTES) return false;
  return shaHexFormat(item.sha256Hex, false, nullptr);
}

}  // namespace

const char* storeErrText(StoreErr e) {
  switch (e) {
    case STORE_OK: return "成功";
    case STORE_ERR_URL_SCHEME: return "只允许 HTTPS 地址";
    case STORE_ERR_PROXY: return "代理前缀不合法";
    case STORE_ERR_URL_PART: return "仓库或分支参数不合法";
    case STORE_ERR_URL_TOO_LONG: return "URL 过长";
    case STORE_ERR_ID:
    case STORE_ERR_ITEM_FIELD: return "条目字段不合法";
    case STORE_ERR_INDEX_SIZE: return "商店索引为空或超过大小上限";
    case STORE_ERR_INDEX_JSON: return "商店索引 JSON 不合法";
    case STORE_ERR_INDEX_FORMAT: return "商店索引格式版本或字段结构不符";
    case STORE_ERR_INDEX_ITEMS: return "商店索引条目数超限";
    case STORE_ERR_INDEX_DUP_ID: return "商店索引存在重复 id";
    case STORE_ERR_SIZE_VALUE: return "条目大小字段不合法";
    case STORE_ERR_SHA_FORMAT: return "条目 SHA-256 格式不合法";
    case STORE_ERR_SD_NOT_READY: return "SD 卡未挂载";
    case STORE_ERR_DIR: return "无法创建模块目录";
    case STORE_ERR_HTTP: return "服务器返回非 200 状态";
    case STORE_ERR_REDIRECT: return "重定向超限或跳转到非 HTTPS";
    case STORE_ERR_DOWNLOAD: return "网络下载失败";
    case STORE_ERR_TIMEOUT: return "下载超时";
    case STORE_ERR_TOO_LARGE: return "下载数据超过大小上限";
    case STORE_ERR_SIZE_MISMATCH: return "包大小与索引不符";
    case STORE_ERR_SHA256_MISMATCH: return "包 SHA-256 校验不符";
    case STORE_ERR_ELF_PRECHECK: return "ELF 预检未通过";
    case STORE_ERR_META_MISSING: return "缺少内嵌元数据或图标";
    case STORE_ERR_META_INVALID: return "内嵌元数据无效";
    case STORE_ERR_ABI: return "模块 ABI 不兼容";
    case STORE_ERR_META_ID: return "包内 id 与商店索引不符";
    case STORE_ERR_META_VERSION: return "包内版本与商店索引不符";
    case STORE_ERR_META_NAME: return "包内名称与商店索引不符";
    case STORE_ERR_SOURCE_PATH: return "源文件路径不合法或不可读";
    case STORE_ERR_PART_OPEN: return "无法创建临时 .part 文件";
    case STORE_ERR_PART_WRITE: return "写入 SD 卡失败";
    case STORE_ERR_BACKUP_RENAME: return "旧包备份改名失败，已保留原包";
    case STORE_ERR_COMMIT_RENAME: return "安装提交改名失败，已回滚旧包";
    case STORE_ERR_ROLLBACK: return "回滚失败，请保留现场检查 .bak";
    case STORE_ERR_UNINSTALL: return "卸载删除失败";
    default: return "操作失败";
  }
}

bool storeValidateOwnerRepoRef(const char* owner, const char* repo, const char* ref) {
  return tokenOwnerRepo(owner) && tokenOwnerRepo(repo) && tokenRef(ref);
}

bool storeBuildRawIndexUrl(const char* owner, const char* repo, const char* ref,
                           char* out, size_t outCap) {
  if (!out || outCap == 0) return false;
  out[0] = '\0';
  if (!storeValidateOwnerRepoRef(owner, repo, ref)) return false;
  Writer w{out, outCap, 0, true};
  wAdd(w, "https://raw.githubusercontent.com/");
  wAdd(w, owner);
  wAdd(w, "/");
  wAdd(w, repo);
  wAdd(w, "/");
  wAdd(w, ref);
  wAdd(w, "/store/index.json");
  if (!w.ok || !rawUrlShapeOk(out)) { if (out) out[0] = '\0'; return false; }
  return true;
}

bool storeBuildRawPkgUrl(const char* owner, const char* repo, const char* ref, const char* id,
                         char* out, size_t outCap) {
  if (!out || outCap == 0) return false;
  out[0] = '\0';
  if (!storeValidateOwnerRepoRef(owner, repo, ref) || !actMetaIdValid(id)) return false;
  Writer w{out, outCap, 0, true};
  wAdd(w, "https://raw.githubusercontent.com/");
  wAdd(w, owner);
  wAdd(w, "/");
  wAdd(w, repo);
  wAdd(w, "/");
  wAdd(w, ref);
  wAdd(w, "/store/packages/");
  wAdd(w, id);
  wAdd(w, ".elf");
  if (!w.ok || !rawUrlShapeOk(out)) { out[0] = '\0'; return false; }
  return true;
}

bool storeBuildUrl(const char* proxyPrefix, const char* rawUrl, char* out, size_t outCap) {
  if (!out || outCap == 0) return false;
  out[0] = '\0';
  if (!rawUrlShapeOk(rawUrl)) return false;
  const char* ps = proxyPrefix ? proxyPrefix : "";
  size_t pn = bLen(ps, 512u);
  while (pn > 0 && isWsChar(ps[0])) { ++ps; --pn; }
  while (pn > 0 && isWsChar(ps[pn - 1])) --pn;
  if (pn == 0) {
    if (bLen(rawUrl, STORE_URL_MAX) >= outCap) return false;
    copyOut(out, outCap, rawUrl);
    return true;
  }
  if (pn > 128u) return false;
  if (containsSubN(ps, pn, "raw.githubusercontent.com", 23u) ||
      containsSubN(ps, pn, "/store/", 7u) || containsSubN(ps, pn, "..", 2u)) return false;
  char norm[160];
  size_t k = 0;
  for (size_t i = 0; i < pn; ++i) {
    char c = ps[i];
    if (c == '\\' || c == '?' || c == '#' || isWsChar(c) || (unsigned char)c < 0x20u) return false;
    if (k + 1 < sizeof(norm)) norm[k++] = c;
  }
  norm[k] = '\0';
  if (!startsWith(norm, "https://")) return false;
  while (k > 8u && norm[k - 1] == '/') --k;
  if (k <= 8u || norm[8] == '/') return false;
  norm[k++] = '/';
  norm[k] = '\0';

  // 幂等：原地址已带规范化代理前缀则直接返回。
  size_t rn = bLen(rawUrl, STORE_URL_MAX);
  if (rn >= k && containsSubN(rawUrl, k, norm, k)) {
    if (rn >= outCap) return false;
    copyOut(out, outCap, rawUrl);
    return rawUrlShapeOk(out);
  }
  Writer w{out, outCap, 0, true};
  wAdd(w, norm);
  wAdd(w, rawUrl);
  if (!w.ok || !rawUrlShapeOk(out) || startsWith(out, "https://https://")) {
    out[0] = '\0';
    return false;
  }
  return true;
}

bool storeResolveRedirect(const char* curUrl, const char* location, char* out, size_t cap) {
  if (!out || cap == 0) return false;
  out[0] = '\0';
  if (!rawUrlShapeOk(curUrl) || !location) return false;
  const char* ls = location;
  size_t ln = bLen(ls, STORE_URL_MAX * 2u);
  while (ln > 0 && isWsChar(ls[0])) { ++ls; --ln; }
  while (ln > 0 && isWsChar(ls[ln - 1])) --ln;
  if (ln == 0 || ln >= STORE_URL_MAX || hasCtrlOrSpace(ls, ln)) return false;

  Writer w{out, cap < STORE_URL_MAX ? cap : STORE_URL_MAX, 0, true};
  if (startsWith(ls, "https://")) {
    wAddN(w, ls, ln);
    if (!w.ok || !rawUrlShapeOk(out)) { out[0] = '\0'; return false; }
    return true;
  }
  if (ls[0] != '/' || (ln >= 2u && ls[1] == '/')) return false;
  // 只允许站内绝对路径跳转，从当前 URL 提取 https://authority 源点。
  const char* originStart = curUrl + 8;
  size_t on = 0;
  while (originStart[on] && originStart[on] != '/') ++on;
  if (on == 0) return false;
  for (size_t i = 0; i < on; ++i) {
    char c = originStart[i];
    if (c == '@' || c == '?' || c == '\\' || (unsigned char)c <= 0x20u) return false;
  }
  wAdd(w, "https://");
  wAddN(w, originStart, on);
  wAddN(w, ls, ln);
  if (!w.ok || !rawUrlShapeOk(out)) { out[0] = '\0'; return false; }
  return true;
}

bool storeIsValidId(const char* id) {
  return actMetaIdValid(id);
}

bool storeIsSafeAppPath(const char* p, bool requireElfSuffix) {
  if (!p || p[0] != '/') return false;
  size_t n = bLen(p, 512u);
  if (n < 2 || n > 255) return false;
  if ((n == 7u && strEq(p, "/sdcard")) || startsWith(p, "/sdcard/")) return false;
  for (size_t i = 0; i < n; ++i) {
    uint8_t c = (uint8_t)p[i];
    if (c <= 0x20u || c == 0x7Fu || p[i] == '\\') return false;
  }
  size_t i = 1;
  while (i < n) {
    size_t segStart = i;
    while (i < n && p[i] != '/') ++i;
    size_t segLen = i - segStart;
    if (segLen == 0) return false;
    if ((segLen == 1u && p[segStart] == '.') ||
        (segLen == 2u && p[segStart] == '.' && p[segStart + 1] == '.')) return false;
    if (i < n) ++i;
  }
  if (p[n - 1] == '/') return false;
  if (requireElfSuffix && !endsWithLower(p, ".elf")) return false;
  return true;
}

bool storeIsModuleElfName(const char* fileName) {
  if (!fileName || fileName[0] == '.' || fileName[0] == '\0') return false;
  size_t n = bLen(fileName, 128u);
  if (n < 5u || n > 64u) return false;
  for (size_t i = 0; i < n; ++i) {
    uint8_t c = (uint8_t)fileName[i];
    if (c <= 0x20u || c == 0x7Fu || fileName[i] == '/' || fileName[i] == '\\') return false;
  }
  if (containsSubN(fileName, n, "..", 2u)) return false;
  return endsWithLower(fileName, ".elf");
}

bool storePkgAppPath(const char* id, char* out, size_t cap) {
  if (!out || !actMetaIdValid(id)) { if (out) out[0] = '\0'; return false; }
  Writer w{out, cap, 0, true};
  wAdd(w, STORE_MODULE_APP_DIR);
  wAdd(w, id);
  wAdd(w, ".elf");
  if (!w.ok) { out[0] = '\0'; return false; }
  return true;
}

bool storePkgPartPath(const char* id, char* out, size_t cap) {
  if (!out || !actMetaIdValid(id)) { if (out) out[0] = '\0'; return false; }
  Writer w{out, cap, 0, true};
  wAdd(w, STORE_MODULE_APP_DIR);
  wAdd(w, id);
  wAdd(w, ".elf.part");
  if (!w.ok) { out[0] = '\0'; return false; }
  return true;
}

bool storePkgBakPath(const char* id, char* out, size_t cap) {
  if (!out || !actMetaIdValid(id)) { if (out) out[0] = '\0'; return false; }
  Writer w{out, cap, 0, true};
  wAdd(w, STORE_MODULE_APP_DIR);
  wAdd(w, id);
  wAdd(w, ".elf.bak");
  if (!w.ok) { out[0] = '\0'; return false; }
  return true;
}

bool storeSha256HexToBytes(const char* hex, uint8_t out32[32]) {
  if (!hex || !out32 || !shaHexFormat(hex, false, nullptr)) return false;
  for (int i = 0; i < 32; ++i) {
    out32[i] = (uint8_t)((hexNib(hex[i * 2]) << 4) | hexNib(hex[i * 2 + 1]));
  }
  return true;
}

bool storeHexEqualsIgnoreCase(const char* a, const char* b64) {
  if (!a || !b64 || bLen(a, 80u) != 64u || bLen(b64, 80u) != 64u) return false;
  for (int i = 0; i < 64; ++i) {
    int x = hexNib(a[i]), y = hexNib(b64[i]);
    if (x < 0 || y < 0 || x != y) return false;
  }
  return true;
}

bool storeIndexParse(const uint8_t* data, size_t len,
                     StoreItemMeta* outItems, uint16_t maxItems,
                     uint16_t& outCount, StoreErr& err) {
  outCount = 0;
  err = STORE_OK;
  if (!data || len == 0 || len > STORE_INDEX_MAX_BYTES) {
    err = STORE_ERR_INDEX_SIZE;
    return false;
  }
  if (!outItems || maxItems == 0) {
    err = STORE_ERR_ARG;
    return false;
  }
  actjson::Parser p;
  if (!actjson::init(p, data, len)) {
    err = STORE_ERR_INDEX_JSON;
    return false;
  }
  bool fmtSeen = false, pkgSeen = false;
  uint16_t count = 0;
  StoreErr localErr = STORE_OK;

  for (;;) {
    bool has = false;
    actjson::Slice key;
    size_t valuePos = 0;
    if (!actjson::nextMember(p, has, key, valuePos)) { localErr = STORE_ERR_INDEX_JSON; break; }
    if (!has) break;
    if (actjson::keyEquals(p, key, "format_version")) {
      int64_t v = 0;
      size_t vp = valuePos;
      if (!actjson::readInt(p, vp, v) || v != 1) { localErr = STORE_ERR_INDEX_FORMAT; break; }
      fmtSeen = true;
    } else if (actjson::keyEquals(p, key, "packages")) {
      size_t ap = valuePos;
      if (!actjson::beginArray(p, ap)) { localErr = STORE_ERR_INDEX_FORMAT; break; }
      for (;;) {
        bool hasItem = false;
        size_t itemPos = 0;
        if (!actjson::nextArrayItem(p, ap, hasItem, itemPos)) {
          localErr = STORE_ERR_INDEX_JSON;
          break;
        }
        if (!hasItem) break;
        if (count >= STORE_INDEX_MAX_ITEMS || count >= maxItems) {
          localErr = STORE_ERR_INDEX_ITEMS;
          break;
        }
        size_t op = itemPos;
        if (!actjson::beginObject(p, op)) { localErr = STORE_ERR_ITEM_FIELD; break; }
        StoreItemMeta tmp;
        memset(&tmp, 0, sizeof(tmp));
        uint32_t req = 0;
        StoreErr itemErr = STORE_OK;
        for (;;) {
          bool hm = false;
          actjson::Slice k2;
          size_t v2 = 0;
          if (!actjson::nextMemberAt(p, op, hm, k2, v2)) { itemErr = STORE_ERR_INDEX_JSON; break; }
          if (!hm) break;
          if (actjson::keyEquals(p, k2, "id")) {
            size_t rp = v2, ol = 0;
            bool isS = false;
            if (!actjson::readString(p, rp, tmp.id, sizeof(tmp.id), ol, &isS) ||
                !actMetaIdValid(tmp.id)) { itemErr = STORE_ERR_ITEM_FIELD; break; }
            req |= 1u;
          } else if (actjson::keyEquals(p, k2, "name")) {
            size_t rp = v2, ol = 0;
            bool isS = false;
            if (!actjson::readString(p, rp, tmp.name, sizeof(tmp.name), ol, &isS) ||
                !nameBytesValid(tmp.name, sizeof(tmp.name), ACT_NAME_MAX)) { itemErr = STORE_ERR_ITEM_FIELD; break; }
            req |= 2u;
          } else if (actjson::keyEquals(p, k2, "version")) {
            size_t rp = v2, ol = 0;
            bool isS = false;
            if (!actjson::readString(p, rp, tmp.version, sizeof(tmp.version), ol, &isS) ||
                !actMetaVersionValid(tmp.version)) { itemErr = STORE_ERR_ITEM_FIELD; break; }
            req |= 4u;
          } else if (actjson::keyEquals(p, k2, "author")) {
            size_t rp = v2, ol = 0;
            bool isS = false;
            if (!actjson::readString(p, rp, tmp.author, sizeof(tmp.author), ol, &isS) ||
                ol > ACT_AUTHOR_MAX) { itemErr = STORE_ERR_ITEM_FIELD; break; }
            for (size_t i = 0; i < ol; ++i) {
              uint8_t c = (uint8_t)tmp.author[i];
              if (c == 0 || c == 0x7Fu || c < 0x20u) { itemErr = STORE_ERR_ITEM_FIELD; break; }
            }
            if (itemErr != STORE_OK) break;
          } else if (actjson::keyEquals(p, k2, "description")) {
            char fullD[ACT_DESC_MAX + 1];
            size_t rp = v2, ol = 0;
            bool isS = false;
            if (!actjson::readString(p, rp, fullD, sizeof(fullD), ol, &isS) ||
                ol > ACT_DESC_MAX) { itemErr = STORE_ERR_ITEM_FIELD; break; }
            for (size_t i = 0; i < ol; ++i) {
              uint8_t c = (uint8_t)fullD[i];
              if (c == 0 || c == 0x7Fu || (c < 0x20u && c != 0x0Au)) {
                itemErr = STORE_ERR_ITEM_FIELD;
                break;
              }
            }
            if (itemErr != STORE_OK) break;
            size_t take = ol < 128u ? ol : 128u;
            if (ol > 128u) {
              while (take > 0 && ((uint8_t)fullD[take] & 0xC0u) == 0x80u) --take;
            }
            for (size_t i = 0; i < take; ++i) tmp.description[i] = fullD[i];
            tmp.description[take] = '\0';
          } else if (actjson::keyEquals(p, k2, "size")) {
            size_t rp = v2;
            int64_t v = 0;
            if (!actjson::readInt(p, rp, v)) { itemErr = STORE_ERR_SIZE_VALUE; break; }
            if (v < (int64_t)STORE_MIN_PKG_BYTES || v > (int64_t)STORE_MAX_PKG_BYTES) {
              itemErr = STORE_ERR_SIZE_VALUE;
              break;
            }
            tmp.size = (uint32_t)v;
            req |= 8u;
          } else if (actjson::keyEquals(p, k2, "sha256")) {
            size_t rp = v2, ol = 0;
            bool isS = false;
            if (!actjson::readString(p, rp, tmp.sha256Hex, sizeof(tmp.sha256Hex), ol, &isS) ||
                !shaHexFormat(tmp.sha256Hex, false, tmp.sha256Hex)) {
              itemErr = STORE_ERR_SHA_FORMAT;
              break;
            }
            req |= 16u;
          } else {
            if (!actjson::skipValue(p, v2)) { itemErr = STORE_ERR_INDEX_JSON; break; }
          }
        }
        if (itemErr == STORE_OK && (req & 31u) != 31u) itemErr = STORE_ERR_ITEM_FIELD;
        if (itemErr != STORE_OK) { localErr = itemErr; break; }
        for (uint16_t j = 0; j < count; ++j) {
          if (strEq(outItems[j].id, tmp.id)) { localErr = STORE_ERR_INDEX_DUP_ID; break; }
        }
        if (localErr != STORE_OK) break;
        outItems[count++] = tmp;
      }
      if (localErr != STORE_OK) break;
      pkgSeen = true;
    } else {
      if (!actjson::skipValue(p, valuePos)) { localErr = STORE_ERR_INDEX_JSON; break; }
    }
  }

  if (localErr == STORE_OK && (!fmtSeen || !pkgSeen)) localErr = STORE_ERR_INDEX_FORMAT;
  if (localErr != STORE_OK) {
    for (uint16_t i = 0; i < count && i < maxItems; ++i) memset(&outItems[i], 0, sizeof(StoreItemMeta));
    outCount = 0;
    err = localErr;
    return false;
  }
  outCount = count;
  err = STORE_OK;
  return true;
}

uint8_t storeVerifyIntegrity(uint32_t expectedSize, uint32_t receivedBytes, int64_t partSize,
                             const char* shaHex, const uint8_t digest32[32]) {
  if (receivedBytes != expectedSize || partSize != (int64_t)expectedSize) return 1;
  if (!digest32) return 2;
  uint8_t want[32];
  if (!storeSha256HexToBytes(shaHex, want)) return 2;
  uint8_t diff = 0;
  for (int i = 0; i < 32; ++i) diff |= (uint8_t)(want[i] ^ digest32[i]);
  return diff == 0 ? 0 : 2;
}

namespace {

struct SinkCtx {
  PkgFs* fs;
  PkgFd fd;
  uint32_t written;
  bool failed;
  bool tooLarge;
};

bool sinkWriteCb(void* p, const uint8_t* data, uint32_t len) {
  SinkCtx* c = static_cast<SinkCtx*>(p);
  if (!c || c->failed || !data) return false;
  if (c->written > STORE_MAX_PKG_BYTES || len > STORE_MAX_PKG_BYTES - c->written) {
    c->failed = true;
    c->tooLarge = true;
    return false;
  }
  uint32_t off = 0;
  while (off < len) {
    int32_t w = c->fs->write(c->fs->ctx, c->fd, data + off, len - off);
    if (w <= 0) { c->failed = true; return false; }
    off += (uint32_t)w;
  }
  c->written += len;
  return true;
}

}  // namespace

bool storeInstallItem(const StoreItemMeta& item, const char* finalPkgUrl,
                      PkgFs& fs, StoreDownloader& dl, StoreInspectHooks& hooks,
                      StoreInstallReport& report) {
  reportInit(report);
  PkgPaths paths;
  memset(&paths, 0, sizeof(paths));
  bool pathsOk = makePkgPaths(item.id, paths);
  bool ok = false;
  StoreErr errCode = STORE_OK;
  const char* msgOverride = nullptr;

  do {
    if (!pathsOk || !storeItemSelfValid(item)) { errCode = STORE_ERR_ID; break; }
    if (!finalPkgUrl || !startsWith(finalPkgUrl, "https://") || !rawUrlShapeOk(finalPkgUrl)) {
      errCode = STORE_ERR_URL_SCHEME;
      break;
    }
    if (!fsReadyAndDir(fs)) { errCode = STORE_ERR_SD_NOT_READY; break; }
    if (!fs.ensureDir(fs.ctx, STORE_MODULE_APP_DIR)) { errCode = STORE_ERR_DIR; break; }
    if (!dl.get || !hooks.elfPrecheck || !hooks.readMeta) { errCode = STORE_ERR_ARG; break; }

    // 先处理崩溃遗留：有 target 的孤儿 bak 清掉；无 target 的 bak 恢复成正式包；清孤儿 part。
    if (fs.exists(fs.ctx, paths.bak)) {
      if (!fs.exists(fs.ctx, paths.target)) {
        if (!fs.rename(fs.ctx, paths.bak, paths.target)) { errCode = STORE_ERR_BACKUP_RENAME; break; }
      } else {
        removePresent(fs, paths.bak);
      }
    }
    removePresent(fs, paths.part);

    // 去重：本地文件大小、SHA-256 与内嵌元数据（id/version/name）全部一致时不重复下载。
    // 任一不满足则不报错、直接落空走下方完整下载+校验路径（信息级遗留清零）。
    if (fs.exists(fs.ctx, paths.target) && fs.size(fs.ctx, paths.target) == (int64_t)item.size) {
      uint8_t d[32];
      uint32_t tot = 0;
      if (hashFsFile(fs, paths.target, d, tot)) {
        if (storeVerifyIntegrity(item.size, item.size, item.size, item.sha256Hex, d) == 0) {
          ActPkgMeta m;
          if (checkHookMeta(hooks, paths.target, m) == STORE_OK &&
              strEq(m.id, item.id) && strEq(m.version, item.version) &&
              strEq(m.name, item.name)) {
            report.kind = STORE_INST_SAME;
            report.installedSize = item.size;
            report.err = STORE_OK;
            copyOut(report.message, sizeof(report.message), "已安装相同版本（无需重复下载）");
            ok = true;
            break;
          }
        }
      }
    }

    bool hadTarget = fs.exists(fs.ctx, paths.target);
    PkgFd fd = fs.openWriteTrunc(fs.ctx, paths.part);
    if (!fd) { errCode = STORE_ERR_PART_OPEN; break; }
    SinkCtx sctx{&fs, fd, 0, false, false};
    StoreByteSink sink{&sctx, sinkWriteCb};
    StoreDownloadResult res = dl.get(dl.ctx, finalPkgUrl, STORE_MAX_PKG_BYTES, STORE_PKG_TIMEOUT_MS, &sink);
    bool closed = fs.close(fs.ctx, fd);

    if (sctx.failed) {
      errCode = sctx.tooLarge ? STORE_ERR_TOO_LARGE : STORE_ERR_PART_WRITE;
      break;
    }
    if (!closed) { errCode = STORE_ERR_PART_WRITE; break; }
    if (!res.ok) {
      if (res.timedOut || res.err == STORE_ERR_TIMEOUT) errCode = STORE_ERR_TIMEOUT;
      else if (res.err != STORE_OK && res.err != STORE_ERR_HTTP) errCode = res.err;
      else if (res.httpStatus != 200 && res.httpStatus != 0) {
        msgOverride = "服务器返回非 200 状态（已拒绝安装）";
        errCode = STORE_ERR_HTTP;
      } else {
        errCode = STORE_ERR_HTTP;
      }
      break;
    }
    if (res.httpStatus != 200) {
      errCode = STORE_ERR_HTTP;
      break;
    }

    uint8_t digest[32];
    uint32_t readTotal = 0;
    if (!hashFsFile(fs, paths.part, digest, readTotal)) {
      errCode = STORE_ERR_PART_OPEN;
      break;
    }
    uint8_t ver = storeVerifyIntegrity(item.size, res.receivedBytes, fs.size(fs.ctx, paths.part),
                                       item.sha256Hex, digest);
    if (ver == 1 || readTotal != item.size) { errCode = STORE_ERR_SIZE_MISMATCH; break; }
    if (ver == 2) { errCode = STORE_ERR_SHA256_MISMATCH; break; }

    if (!hooks.elfPrecheck(hooks.ctx, paths.part)) { errCode = STORE_ERR_ELF_PRECHECK; break; }
    ActPkgMeta meta;
    errCode = checkHookMeta(hooks, paths.part, meta);
    if (errCode != STORE_OK) break;
    if (!strEq(meta.id, item.id)) { errCode = STORE_ERR_META_ID; break; }
    if (!strEq(meta.version, item.version)) { errCode = STORE_ERR_META_VERSION; break; }
    if (!strEq(meta.name, item.name)) { errCode = STORE_ERR_META_NAME; break; }

    StoreErr ce = commitPartInner(fs, paths, report);
    if (ce != STORE_OK) { errCode = ce; break; }
    report.err = STORE_OK;
    report.kind = hadTarget ? STORE_INST_UPDATED : STORE_INST_NEW;
    report.installedSize = item.size;
    copyOut(report.message, sizeof(report.message), hadTarget ? "更新成功" : "安装成功");
    ok = true;
  } while (false);

  if (!ok) {
    return finishFail(fs, paths, report, errCode, msgOverride);
  }
  return true;
}

bool storeImportLocal(const char* sourceAppPath,
                      PkgFs& fs, StoreInspectHooks& hooks,
                      StoreInstallReport& report) {
  reportInit(report);
  PkgPaths paths;
  memset(&paths, 0, sizeof(paths));
  bool pathsOk = false;
  bool ok = false;
  StoreErr errCode = STORE_OK;
  char srcMetaId[33];
  srcMetaId[0] = '\0';
  int64_t srcSize = -1;

  do {
    if (!storeIsSafeAppPath(sourceAppPath, true)) { errCode = STORE_ERR_SOURCE_PATH; break; }
    if (!fsReadyAndDir(fs)) { errCode = STORE_ERR_SD_NOT_READY; break; }
    if (!hooks.elfPrecheck || !hooks.readMeta) { errCode = STORE_ERR_ARG; break; }
    if (!fs.exists(fs.ctx, sourceAppPath)) { errCode = STORE_ERR_SOURCE_PATH; break; }
    srcSize = fs.size(fs.ctx, sourceAppPath);
    if (srcSize < (int64_t)STORE_MIN_PKG_BYTES || srcSize > (int64_t)STORE_MAX_PKG_BYTES) {
      errCode = STORE_ERR_SIZE_VALUE;
      break;
    }
    if (!hooks.elfPrecheck(hooks.ctx, sourceAppPath)) { errCode = STORE_ERR_ELF_PRECHECK; break; }
    ActPkgMeta meta;
    errCode = checkHookMeta(hooks, sourceAppPath, meta);
    if (errCode != STORE_OK) break;
    copyOut(srcMetaId, sizeof(srcMetaId), meta.id);
    if (!makePkgPaths(srcMetaId, paths)) { errCode = STORE_ERR_ID; break; }
    pathsOk = true;

    // 自路径幂等：源文件就是模块目录规范目标时不产生 .part。
    if (strEq(sourceAppPath, paths.target)) {
      report.err = STORE_OK;
      report.kind = STORE_INST_SAME;
      report.installedSize = (uint32_t)srcSize;
      copyOut(report.message, sizeof(report.message), "该包已在应用管理中，无需重复导入");
      ok = true;
      break;
    }
    if (!fs.ensureDir(fs.ctx, STORE_MODULE_APP_DIR)) { errCode = STORE_ERR_DIR; break; }
    removePresent(fs, paths.part);

    PkgFd inFd = fs.openRead(fs.ctx, sourceAppPath);
    if (!inFd) { errCode = STORE_ERR_SOURCE_PATH; break; }
    PkgFd outFd = fs.openWriteTrunc(fs.ctx, paths.part);
    if (!outFd) {
      fs.close(fs.ctx, inFd);
      errCode = STORE_ERR_PART_OPEN;
      break;
    }
    uint8_t buf[1024];
    uint32_t copied = 0;
    bool copyBad = false;
    for (;;) {
      int32_t r = fs.read(fs.ctx, inFd, buf, sizeof(buf));
      if (r < 0) { copyBad = true; break; }
      if (r == 0) break;
      copied += (uint32_t)r;
      if (copied > STORE_MAX_PKG_BYTES) { copyBad = true; break; }
      uint32_t off = 0;
      while (off < (uint32_t)r) {
        int32_t w = fs.write(fs.ctx, outFd, buf + off, (uint32_t)r - off);
        if (w <= 0) { copyBad = true; break; }
        off += (uint32_t)w;
      }
      if (copyBad) break;
    }
    bool c1 = fs.close(fs.ctx, inFd);
    bool c2 = fs.close(fs.ctx, outFd);
    if (copyBad || !c1 || !c2 || copied != (uint32_t)srcSize ||
        fs.size(fs.ctx, paths.part) != srcSize) {
      errCode = copyBad ? STORE_ERR_PART_WRITE : STORE_ERR_SIZE_MISMATCH;
      break;
    }
    // 落盘后复检内容与预检，避免半读或拷贝期间源被改动。
    if (!hooks.elfPrecheck(hooks.ctx, paths.part)) { errCode = STORE_ERR_ELF_PRECHECK; break; }
    ActPkgMeta m2;
    errCode = checkHookMeta(hooks, paths.part, m2);
    if (errCode != STORE_OK) break;
    if (!strEq(m2.id, srcMetaId)) { errCode = STORE_ERR_META_ID; break; }

    bool hadTarget = fs.exists(fs.ctx, paths.target);
    StoreErr ce = commitPartInner(fs, paths, report);
    if (ce != STORE_OK) { errCode = ce; break; }
    report.err = STORE_OK;
    report.kind = hadTarget ? STORE_INST_UPDATED : STORE_INST_NEW;
    report.installedSize = (uint32_t)srcSize;
    copyOut(report.message, sizeof(report.message), hadTarget ? "已导入更新（来源文件保留）" : "已导入安装（来源文件保留）");
    ok = true;
  } while (false);

  if (!ok) {
    if (!pathsOk) {
      report.err = errCode;
      copyOut(report.message, sizeof(report.message), storeErrText(errCode));
      return ok;
    }
    return finishFail(fs, paths, report, errCode, nullptr);
  }
  return ok;
}

bool storeCommitPart(PkgFs& fs, const char* id, StoreInstallReport& report) {
  reportInit(report);
  PkgPaths paths;
  memset(&paths, 0, sizeof(paths));
  if (!makePkgPaths(id, paths) || !fsReadyAndDir(fs)) {
    report.err = STORE_ERR_ARG;
    copyOut(report.message, sizeof(report.message), storeErrText(report.err));
    return false;
  }
  bool hadTarget = fs.exists(fs.ctx, paths.target);
  StoreErr ce = commitPartInner(fs, paths, report);
  if (ce != STORE_OK) return finishFail(fs, paths, report, ce, nullptr);
  report.err = STORE_OK;
  report.kind = hadTarget ? STORE_INST_UPDATED : STORE_INST_NEW;
  report.installedSize = (uint32_t)fs.size(fs.ctx, paths.target);
  if (!report.message[0]) copyOut(report.message, sizeof(report.message), "提交成功");
  return true;
}

PkgRecoveryAction storeRecoveryDecide(bool targetExists, bool partExists, bool bakExists) {
  if (!targetExists && bakExists) return PKG_REC_RESTORE_BAK;
  if (targetExists && bakExists && partExists) return PKG_REC_REMOVE_PART_AND_BAK;
  if (targetExists && bakExists) return PKG_REC_REMOVE_BAK;
  if (partExists) return PKG_REC_REMOVE_PART;
  return PKG_REC_NONE;
}

bool storeUninstallPackage(const char* fileNameInModuleDir, PkgFs& fs, StoreInstallReport& report) {
  reportInit(report);
  if (!storeIsModuleElfName(fileNameInModuleDir)) {
    report.err = STORE_ERR_ARG;
    copyOut(report.message, sizeof(report.message), storeErrText(report.err));
    return false;
  }
  if (!fsReadyAndDir(fs)) {
    report.err = STORE_ERR_SD_NOT_READY;
    copyOut(report.message, sizeof(report.message), storeErrText(report.err));
    return false;
  }
  char appPath[128];
  Writer w{appPath, sizeof(appPath), 0, true};
  wAdd(w, STORE_MODULE_APP_DIR);
  wAdd(w, fileNameInModuleDir);
  if (!w.ok || !fs.exists(fs.ctx, appPath) || !fs.remove(fs.ctx, appPath) || fs.exists(fs.ctx, appPath)) {
    report.err = STORE_ERR_UNINSTALL;
    copyOut(report.message, sizeof(report.message), storeErrText(report.err));
    return false;
  }
  size_t fn = bLen(fileNameInModuleDir, 80u);
  char baseId[33];
  size_t bl = fn >= 4u ? fn - 4u : 0u;
  if (bl < sizeof(baseId)) {
    for (size_t i = 0; i < bl; ++i) baseId[i] = fileNameInModuleDir[i];
    baseId[bl] = '\0';
    if (actMetaIdValid(baseId)) {
      PkgPaths paths;
      if (makePkgPaths(baseId, paths)) {
        removePresent(fs, paths.part);
        removePresent(fs, paths.bak);
      }
    }
  }
  report.err = STORE_OK;
  copyOut(report.message, sizeof(report.message), "已卸载（不影响外部来源文件）");
  return true;
}
