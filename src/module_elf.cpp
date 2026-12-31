#include "module_elf.h"
#include "config.h"
#include "store.h"
#include <SD_MMC.h>
#include <esp_heap_caps.h>
#include <esp_idf_version.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#if ESP_IDF_VERSION_MAJOR >= 5
#include <esp_cache.h>
#else
#include <rom/cache.h>
#endif

namespace {

constexpr uint32_t kMaxElfFileBytes = 1024u * 1024u;
constexpr uint32_t kMinElfFileBytes = 52u;
constexpr uint32_t kLogCap = 512u;
constexpr uint32_t kExecHdrMagic = 0x454C4658u;  // "ELFX"
constexpr size_t kExecHdrOffset = 16u;
constexpr uint32_t kAlignBytes = 64u;

struct ExecHdr {
  uint32_t raw_ptr;
  uint32_t magic;
};

static bool s_running = false;
static bool s_app_loaded = false;   /* 驻留 ELF App 单实例守卫 */
static int32_t s_exec_live = 0;     /* 存活内部可执行块计数（泄漏断言用） */
static char s_log[kLogCap + 1u];
static uint32_t s_log_len = 0;
static bool s_log_trunc = false;
static const char* s_cur_arg = nullptr;
static uint32_t s_cur_arg_len = 0;
static uint32_t s_last_alloc_bytes = 0;

String normalizeSdAppPath(const char* path) {
  String p = path ? path : "";
  const char* mount = SD_MOUNT;  // "/sdcard" 仅用于挂载/POSIX 前缀
  size_t mlen = strlen(mount);
  if (p.startsWith(mount) && (p.length() == (int)mlen || p[mlen] == '/')) {
    p = p.substring((unsigned)mlen);
    if (!p.startsWith("/")) p = "/" + p;
  }
  return p;
}

bool readElfFile(const char* path, uint8_t*& out_buf, uint32_t& out_size,
                 String& err_text) {
  out_buf = nullptr;
  out_size = 0;
  if (!sdReady()) {
    err_text = "SD 未挂载";
    return false;
  }
  String app_path = normalizeSdAppPath(path);
  File f = SD_MMC.open(app_path.c_str(), FILE_READ);
  if (!f) {
    err_text = "无法打开 ELF 文件";
    return false;
  }
  uint32_t size = (uint32_t)f.size();
  out_size = size;
  if (size < kMinElfFileBytes || size > kMaxElfFileBytes) {
    f.close();
    err_text = "ELF 文件大小超出允许范围（52B~1MB）";
    return false;
  }
  uint8_t* buf = static_cast<uint8_t*>(malloc(size));
  if (!buf) {
    f.close();
    err_text = "读取 ELF 的文件缓冲内存不足";
    return false;
  }
  uint32_t got = 0;
  while (got < size) {
    size_t want = size - got > 4096u ? 4096u : (size_t)(size - got);
    size_t r = f.read(buf + got, want);
    if (r == 0) break;
    got += (uint32_t)r;
  }
  f.close();
  if (got != size) {
    free(buf);
    err_text = "ELF 文件读取不完整";
    return false;
  }
  out_buf = buf;
  return true;
}

void* fw_alloc_exec(void* ctx, uint32_t size, uint32_t align) {
  (void)ctx;
  if (align == 0 || align > kAlignBytes) return nullptr;
  /* 额外空间容纳私有头与 64B 对齐偏移；只申请内部可执行 RAM。 */
  size_t alloc_size = (size_t)size + 96u;
  s_last_alloc_bytes = size;
  uint32_t raw = reinterpret_cast<uint32_t>(
      heap_caps_malloc(alloc_size, MALLOC_CAP_INTERNAL | MALLOC_CAP_EXEC));
  if (!raw) return nullptr;
  uint32_t aligned = (raw + (uint32_t)kExecHdrOffset + (kAlignBytes - 1u)) &
                     ~(kAlignBytes - 1u);
  ExecHdr hdr;
  hdr.raw_ptr = raw;
  hdr.magic = kExecHdrMagic;
  memcpy(reinterpret_cast<void*>(aligned - kExecHdrOffset), &hdr, sizeof(hdr));
  ++s_exec_live;
  return reinterpret_cast<void*>(aligned);
}

void fw_free_exec(void* ctx, void* ptr, uint32_t size) {
  (void)ctx;
  (void)size;
  if (!ptr) return;
  uint32_t aligned = reinterpret_cast<uint32_t>(ptr);
  ExecHdr hdr = {0, 0};
  memcpy(&hdr, reinterpret_cast<const void*>(aligned - kExecHdrOffset), sizeof(hdr));
  if (hdr.magic == kExecHdrMagic && hdr.raw_ptr != 0) {
    heap_caps_free(reinterpret_cast<void*>(hdr.raw_ptr));
    if (s_exec_live > 0) --s_exec_live;
  }
}

bool fw_prepare_exec(void* ctx, void* base, uint32_t size) {
  (void)ctx;
  if (!base || size == 0) return false;
#if ESP_IDF_VERSION_MAJOR >= 5
  /* D-cache 写回 + I-cache 失效；地址与长度按 64B 缓存行对齐后传入。 */
  uint32_t lo = reinterpret_cast<uint32_t>(base) & ~63u;
  uint32_t hi = (reinterpret_cast<uint32_t>(base) + size + 63u) & ~63u;
  if (hi <= lo) return false;
  esp_err_t w = esp_cache_msync(reinterpret_cast<void*>(lo), hi - lo,
                                ESP_CACHE_MSYNC_FLAG_DIR_C2M);
  esp_err_t i = esp_cache_msync(reinterpret_cast<void*>(lo), hi - lo,
                                ESP_CACHE_MSYNC_FLAG_DIR_M2C);
  return w == ESP_OK && i == ESP_OK;
#else
  uint32_t lo = reinterpret_cast<uint32_t>(base) & ~31u;
  uint32_t hi = (reinterpret_cast<uint32_t>(base) + size + 31u) & ~31u;
  if (hi <= lo) return false;
  Cache_WriteBack_Addr(lo, hi - lo);
  return true;
#endif
}

uint32_t fw_stack_free(void* ctx) {
  (void)ctx;
  /* ESP-IDF FreeRTOS 的 uxTaskGetStackHighWaterMark 返回单位为字节。 */
  return (uint32_t)uxTaskGetStackHighWaterMark(nullptr);
}

void fw_log_write(const uint8_t* data, uint32_t len) {
  if (len > 0u && !data) return;
  for (uint32_t i = 0; i < len; ++i) {
    if (s_log_len < kLogCap) {
      s_log[s_log_len++] = static_cast<char>(data[i]);
    } else {
      s_log_trunc = true;
      break;
    }
  }
  s_log[s_log_len] = '\0';
}

uint32_t fw_host_mix(uint32_t a, uint32_t b) {
  return (a * 0x45d9f3bU) ^ (b + 0x9e3779b9U);
}

const uint8_t* fw_arg_view(uint32_t* out_len) {
  if (out_len) *out_len = s_cur_arg_len;
  return reinterpret_cast<const uint8_t*>(s_cur_arg);
}

void make_msg_from_err(ElfModuleRunSummary& out, actelf::ElfError err,
                       const actelf::ElfErrorDetail& detail) {
  out.error = err;
  out.err_name = actelf::elfErrorName(err);
  out.message = String(actelf::elfErrorText(err)) + "（" + out.err_name + "）";
  if (detail.name[0] != '\0') {
    out.message += " 符号=";
    out.message += detail.name;
  }
}

}  // namespace

bool elfModuleInspectFile(const char* path, uint32_t* out_size, String& err_text) {
  if (out_size) *out_size = 0;
  uint8_t* buf = nullptr;
  uint32_t size = 0;
  String local_err;
  if (!readElfFile(path, buf, size, local_err)) {
    err_text = local_err;
    return false;
  }
  if (out_size) *out_size = size;
  actelf::ElfLimits limits;
  actelf::elfDefaultLimits(&limits);
  actelf::ElfImageInfo info;
  actelf::ElfErrorDetail detail;
  actelf::elfClearDetail(&detail);
  actelf::ElfError err = actelf::elfInspect(buf, size, &limits, &info, &detail);
  free(buf);  // 文件字节缓冲已释放，不保留内部指针

  if (err != actelf::ELF_OK) {
    err_text = String(actelf::elfErrorText(err));
    if (detail.aux != 0 && err != actelf::ELF_ERR_BAD_MAGIC) {
      // 简短附带上下文数值，便于定位段号/tag
      err_text += " (#";
      err_text += String((unsigned long)detail.aux);
      err_text += ")";
    }
    err_text += " " + String(actelf::elfErrorName(err));
    return false;
  }
  err_text = String("ELF 校验通过，段数 ") + String((unsigned long)info.segment_count) +
             "，重定位 " + String((unsigned long)info.reloc_count);
  return true;
}

bool elfModuleRunFile(const char* path, const char* arg, uint32_t arg_len,
                      ElfModuleRunSummary& out) {
  out = ElfModuleRunSummary();
  if (s_running) {
    out.error = actelf::ELF_ERR_BUSY;
    out.err_name = actelf::elfErrorName(out.error);
    out.message = "模块正在运行，拒绝重入";
    return false;
  }
  if ((arg_len > 0 && !arg) || arg_len > 4096u) {
    out.error = actelf::ELF_ERR_ARG;
    out.err_name = actelf::elfErrorName(out.error);
    out.message = "入口参数指针或长度非法";
    return false;
  }

  struct RunningGuard {
    bool* flag;
    explicit RunningGuard(bool* f) : flag(f) { *flag = true; }
    ~RunningGuard() { *flag = false; }
  } guard(&s_running);

  uint8_t* file_buf = nullptr;
  uint32_t file_size = 0;
  String err_text;
  if (!readElfFile(path, file_buf, file_size, err_text)) {
    out.error = actelf::ELF_ERR_FILE_SIZE;
    out.err_name = actelf::elfErrorName(out.error);
    out.message = err_text;
    return false;
  }

  actelf::ElfPlatformHooks hooks = {
      fw_alloc_exec, fw_free_exec, fw_prepare_exec, fw_stack_free, nullptr};
  actelf::ElfLimits limits;
  actelf::elfDefaultLimits(&limits);
  actelf::ElfErrorDetail detail;
  actelf::elfClearDetail(&detail);
  actelf::ElfLoadedImage img;

  actelf::ElfError err = actelf::elfLoad(&hooks, &limits, file_buf, file_size,
                                         nullptr, 0, &img, &detail);
  free(file_buf);  // 跳转前释放文件字节缓冲，降低内部 RAM 峰值
  file_buf = nullptr;

  if (err != actelf::ELF_OK) {
    actelf::elfUnload(&hooks, &img);
    make_msg_from_err(out, err, detail);
    if (err == actelf::ELF_ERR_ALLOC) {
      out.message += "，请求字节数 " + String((unsigned long)s_last_alloc_bytes) +
                     "（内部可执行 RAM 不足）";
    }
    Serial.printf("[elf] load reject %s err=%s\n", path ? path : "",
                  out.err_name.c_str());
    return false;
  }

  ActModuleApi api = {
    (uint32_t)sizeof(ActModuleApi),
    (uint32_t)ACT_MODULE_API_VERSION,
    fw_log_write,
    fw_host_mix,
    fw_arg_view,
  };
  s_log_len = 0;
  s_log[0] = '\0';
  s_log_trunc = false;
  s_cur_arg = arg;
  s_cur_arg_len = arg_len;

  int32_t rc = 0;
  uint32_t block_bytes = img.block_size;  // unload 会清零句柄，统计值须提前保存
  uint32_t t0 = millis();
  actelf::ElfError call_err = actelf::elfCallEntry(&img, &hooks, &api, arg, arg_len,
                                                    &rc, &detail, &limits);
  uint32_t duration_ms = millis() - t0;
  actelf::elfUnload(&hooks, &img);
  s_cur_arg = nullptr;
  s_cur_arg_len = 0;

  out.block_bytes = block_bytes;
  out.duration_ms = duration_ms;
  out.log_truncated = s_log_trunc;
  out.exit_code = (call_err == actelf::ELF_OK) ? rc : 0;
  out.error = call_err;
  out.err_name = actelf::elfErrorName(call_err);
  for (uint32_t i = 0; i < s_log_len && i < kLogCap; ++i) {
    if (s_log[i] == '\0') break;
    out.log_text += s_log[i];
  }

  if (call_err == actelf::ELF_OK) {
    out.ok = true;
    out.message = String("运行完成，返回码 ") + String((long)rc) +
                  "，耗时 " + String((unsigned long)duration_ms) + "ms";
  } else {
    make_msg_from_err(out, call_err, detail);
  }
  Serial.printf("[elf] run done %s err=%s rc=%ld blocksz=%lu\n",
                path ? path : "", out.err_name.c_str(), (long)out.exit_code,
                (unsigned long)out.block_bytes);
  return out.ok;
}

bool elfAppLoaded() { return s_app_loaded; }

int elfExecLiveBlocks() { return (int)s_exec_live; }

bool elfAppLoadFile(const char* path, const ActModuleApi* api,
                    actelf::ElfLoadedImage& out_img, String& err_text) {
  err_text = "";
  memset(&out_img, 0, sizeof(out_img));
  if (!path || !path[0]) {
    err_text = "未指定 .elf 应用路径";
    return false;
  }
  if (s_app_loaded) {
    err_text = "已有 ELF 应用驻留，请先退出";
    return false;
  }
  if (!api || api->abi_version < ACT_MODULE_API_VERSION ||
      api->struct_size < sizeof(ActModuleApi)) {
    err_text = "宿主 API 表不是完整 v2 结构";
    return false;
  }

  uint8_t* file_buf = nullptr;
  uint32_t file_size = 0;
  String local_err;
  if (!readElfFile(path, file_buf, file_size, local_err)) {
    err_text = local_err;
    return false;
  }

  actelf::ElfPlatformHooks hooks = {
      fw_alloc_exec, fw_free_exec, fw_prepare_exec, fw_stack_free, nullptr};
  actelf::ElfLimits limits;
  actelf::elfDefaultLimits(&limits);
  actelf::ElfErrorDetail detail;
  actelf::elfClearDetail(&detail);

  actelf::ElfError err = actelf::elfLoad(&hooks, &limits, file_buf, file_size,
                                         nullptr, 0, &out_img, &detail);
  free(file_buf);  // 加载完成后立即释放文件字节缓冲
  file_buf = nullptr;
  if (err != actelf::ELF_OK) {
    actelf::elfUnload(&hooks, &out_img);
    err_text = String(actelf::elfErrorText(err)) + "（" +
               String(actelf::elfErrorName(err)) + "）";
    if (err == actelf::ELF_ERR_ALLOC) {
      err_text += "，请求字节数 " + String((unsigned long)s_last_alloc_bytes) +
                  "（内部可执行 RAM 不足）";
    }
    return false;
  }

  // 以 v2 API 表做一次性初始化入口（arg = 包路径）；rc!=0 = 拒绝驻留
  int32_t rc = 0;
  err = actelf::elfCallEntry(&out_img, &hooks, api, path, (uint32_t)strlen(path),
                             &rc, &detail, &limits);
  if (err != actelf::ELF_OK) {
    actelf::elfUnload(&hooks, &out_img);
    err_text = String(actelf::elfErrorText(err)) + "（" +
               String(actelf::elfErrorName(err)) + "）";
    return false;
  }
  if (rc != 0) {
    actelf::elfUnload(&hooks, &out_img);
    err_text = String("模块初始化返回 ") + String((long)rc) + "，拒绝驻留";
    return false;
  }
  s_app_loaded = true;
  Serial.printf("[elfapp] loaded %s blocksz=%lu live=%d\n", path,
                (unsigned long)out_img.block_size, (int)s_exec_live);
  return true;
}

void elfAppUnload(actelf::ElfLoadedImage& io_img) {
  if (!io_img.loaded && io_img.block_base == nullptr) {
    s_app_loaded = false;
    return;
  }
  actelf::ElfPlatformHooks hooks = {
      fw_alloc_exec, fw_free_exec, fw_prepare_exec, fw_stack_free, nullptr};
  actelf::elfUnload(&hooks, &io_img);
  s_app_loaded = false;
  Serial.printf("[elfapp] unloaded live_exec_blocks=%d\n", (int)s_exec_live);
}

namespace {

// 应用层路径（/.act.data/...）转 POSIX 路径（/sdcard/.act.data/...），已带挂载点前缀则不重复拼接。
String toPosixSdPathOnce(const char* appPath) {
  String p = appPath ? appPath : "";
  if (p.length() == 0 || p[0] != '/') return String();
  const char* m = SD_MOUNT;
  size_t ml = strlen(m);
  if (p.startsWith(m) && (p.length() == (int)ml || p[ml] == '/')) return p;
  return String(SD_MOUNT) + p;
}

struct PosixMetaCtx {
  int fd;
  uint32_t size;
};

bool posixMetaReadAt(void* vctx, uint32_t off, uint8_t* dst, uint32_t len) {
  PosixMetaCtx* c = static_cast<PosixMetaCtx*>(vctx);
  if (!c || !dst || off > c->size || len > c->size - off) return false;
  if (len == 0) return true;
  if (::lseek(c->fd, (off_t)off, SEEK_SET) < 0) return false;
  uint32_t done = 0;
  while (done < len) {
    ssize_t n = ::read(c->fd, dst + done, len - done);
    if (n < 0) {
      if (errno == EINTR) continue;
      return false;
    }
    if (n == 0) return false;
    done += (uint32_t)n;
  }
  return true;
}

void copyBoundedC(char* dst, size_t cap, const char* src) {
  if (!dst || cap == 0) return;
  if (!src) src = "";
  snprintf(dst, cap, "%s", src);
}

String baseNameNoElf(const char* fileName) {
  String s = fileName ? fileName : "";
  if (s.endsWith(".elf")) return s.substring(0, s.length() - 4);
  return s;
}

bool posixPathExists(const char* p) {
  struct stat st;
  return p && ::stat(p, &st) == 0;
}

int collectOrphanStems(char stems[APP_PKG_MAX][33]) {
  String dirPath = String(ACT_FS_ROOT) + "/modules";
  DIR* d = opendir(dirPath.c_str());
  if (!d) return 0;
  int count = 0;
  struct dirent* de = nullptr;
  while ((de = readdir(d)) != nullptr && count < APP_PKG_MAX) {
    const char* n = de->d_name;
    if (!n || n[0] == '.') continue;
    size_t len = strlen(n);
    const char* suffix = nullptr;
    if (len > 9u && strcmp(n + len - 9u, ".elf.part") == 0) suffix = ".elf.part";
    else if (len > 8u && strcmp(n + len - 8u, ".elf.bak") == 0) suffix = ".elf.bak";
    if (!suffix) continue;
    size_t stemLen = len - strlen(suffix);
    if (stemLen < 2u || stemLen > 32u) continue;
    char stem[33];
    memcpy(stem, n, stemLen);
    stem[stemLen] = '\0';
    if (!storeIsValidId(stem)) continue;
    bool dup = false;
    for (int i = 0; i < count; ++i) if (strcmp(stems[i], stem) == 0) dup = true;
    if (!dup) {
      memcpy(stems[count], stem, stemLen + 1u);
      ++count;
    }
  }
  closedir(d);
  return count;
}

}  // namespace

ActMetaStatus appPkgReadEmbedded(const char* appPath, ActPkgMeta& meta,
                                 uint8_t icon[ACT_ICON_BYTES], uint32_t& flagsOut,
                                 ActMetaErr& err) {
  memset(&meta, 0, sizeof(meta));
  if (icon) memset(icon, 0, ACT_ICON_BYTES);
  flagsOut = 0;
  err = ACT_META_ERR_ARG;
  if (!appPath || !appPath[0]) return ACT_META_INVALID;
  String posix = toPosixSdPathOnce(appPath);
  if (!posix.length()) return ACT_META_INVALID;
  int fd = ::open(posix.c_str(), O_RDONLY);
  if (fd < 0) { err = ACT_META_ERR_ELF_HDR; return ACT_META_INVALID; }
  struct stat st;
  bool stOk = (::fstat(fd, &st) == 0) && st.st_size >= (off_t)kMinElfFileBytes &&
              st.st_size <= (off_t)kMaxElfFileBytes;
  if (!stOk) {
    ::close(fd);
    err = ACT_META_ERR_ELF_HDR;
    return ACT_META_INVALID;
  }
  PosixMetaCtx ctx{fd, (uint32_t)st.st_size};
  ActByteReader reader{&ctx, (uint32_t)st.st_size, posixMetaReadAt};
  uint8_t dummyIcon[ACT_ICON_BYTES];
  ActMetaStatus stt = actMetaParseReader(reader, meta, icon ? icon : dummyIcon, flagsOut, err);
  ::close(fd);
  return stt;
}

int appPkgsScan(AppPkgEntry* out, int max) {
  if (!out || max <= 0 || !sdReady()) return 0;
  int limit = max > APP_PKG_MAX ? APP_PKG_MAX : max;
  char names[APP_PKG_MAX][65];
  memset(names, 0, sizeof(names));
  int count = 0;

  String dirPath = String(ACT_FS_ROOT) + "/modules";
  DIR* d = opendir(dirPath.c_str());
  if (!d) return 0;
  struct dirent* de = nullptr;
  while ((de = readdir(d)) != nullptr && count < limit) {
    if (!storeIsModuleElfName(de->d_name)) continue;
    size_t nl = strlen(de->d_name);
    if (nl >= sizeof(names[0])) continue;
    memcpy(names[count], de->d_name, nl + 1u);
    ++count;
  }
  closedir(d);

  // 字典序插入排序，保证列表顺序稳定。
  for (int i = 1; i < count; ++i) {
    char key[65];
    memcpy(key, names[i], sizeof(key));
    int j = i - 1;
    while (j >= 0 && strcmp(names[j], key) > 0) {
      memcpy(names[j + 1], names[j], sizeof(names[j]));
      --j;
    }
    memcpy(names[j + 1], key, sizeof(key));
  }

  for (int i = 0; i < count; ++i) {
    AppPkgEntry& e = out[i];
    memset(&e, 0, sizeof(e));
    snprintf(e.fileName, sizeof(e.fileName), "%s", names[i]);
    String appP = String(ACT_MODULE_DIR) + names[i];
    snprintf(e.appPath, sizeof(e.appPath), "%s", appP.c_str());

    uint32_t fsz = 0;
    String why;
    bool preOk = elfModuleInspectFile(e.appPath, &fsz, why);
    e.verified = preOk ? 1u : 0u;
    e.fileSize = fsz;
    if (e.fileSize == 0) {
      struct stat st;
      String posix = toPosixSdPathOnce(e.appPath);
      if (posix.length() && ::stat(posix.c_str(), &st) == 0) e.fileSize = (uint32_t)st.st_size;
    }

    ActPkgMeta meta;
    ActMetaErr me = ACT_META_ERR_OK;
    uint32_t fl = 0;
    ActMetaStatus ms = appPkgReadEmbedded(e.appPath, meta, e.icon, fl, me);
    e.metaStatus = (uint8_t)ms;
    if (ms == ACT_META_OK) {
      copyBoundedC(e.id, sizeof(e.id), meta.id);
      copyBoundedC(e.name, sizeof(e.name), meta.name);
      copyBoundedC(e.version, sizeof(e.version), meta.version);
      e.hasIcon = 1;
      e.stateTag = preOk ? APP_PKG_TAG_READY : APP_PKG_TAG_ELF_BAD;
    } else if (ms == ACT_META_META_ONLY) {
      copyBoundedC(e.id, sizeof(e.id), meta.id);
      copyBoundedC(e.name, sizeof(e.name), meta.name);
      copyBoundedC(e.version, sizeof(e.version), meta.version);
      e.hasIcon = 0;
      e.stateTag = APP_PKG_TAG_PARTIAL_META;
    } else if (ms == ACT_META_ICON_ONLY) {
      String b = baseNameNoElf(names[i]);
      snprintf(e.name, sizeof(e.name), "%s", b.c_str());
      e.hasIcon = 1;
      e.stateTag = APP_PKG_TAG_PARTIAL_META;
    } else {
      String b = baseNameNoElf(names[i]);
      snprintf(e.name, sizeof(e.name), "%s", b.c_str());
      e.id[0] = '\0';
      e.version[0] = '\0';
      e.hasIcon = 0;
      e.stateTag = ms == ACT_META_INVALID ? APP_PKG_TAG_BAD_META : APP_PKG_TAG_UNPACKED;
    }
  }
  return count;
}

int appPkgRecoverTxns() {
  if (!sdReady()) return 0;
  char stems[APP_PKG_MAX][33];
  int n = collectOrphanStems(stems);
  String dirPrefix = String(ACT_FS_ROOT) + "/modules/";
  int recovered = 0;
  for (int i = 0; i < n; ++i) {
    String target = dirPrefix + stems[i] + ".elf";
    String part = target + ".part";
    String bak = target + ".bak";
    bool te = posixPathExists(target.c_str());
    bool pe = posixPathExists(part.c_str());
    bool be = posixPathExists(bak.c_str());
    PkgRecoveryAction act = storeRecoveryDecide(te, pe, be);
    if (act == PKG_REC_NONE) continue;
    if (act == PKG_REC_RESTORE_BAK) {
      if (pe) ::unlink(part.c_str());
      if (::rename(bak.c_str(), target.c_str()) == 0) ++recovered;
    } else {
      if (act == PKG_REC_REMOVE_PART || act == PKG_REC_REMOVE_PART_AND_BAK) ::unlink(part.c_str());
      if (act == PKG_REC_REMOVE_BAK || act == PKG_REC_REMOVE_PART_AND_BAK) ::unlink(bak.c_str());
      ++recovered;
    }
  }
  return recovered;
}
