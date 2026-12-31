#pragma once
#include <stdint.h>
#include <stddef.h>
#include "act_meta.h"

#ifndef STORE_INDEX_MAX_BYTES
#define STORE_INDEX_MAX_BYTES 32768u
#endif
#ifndef STORE_INDEX_MAX_ITEMS
#define STORE_INDEX_MAX_ITEMS 64
#endif
#ifndef STORE_MAX_PKG_BYTES
#define STORE_MAX_PKG_BYTES 524288u
#endif
#ifndef APP_PKG_MAX
#define APP_PKG_MAX 32
#endif

#define STORE_ABS_MAX_PKG_BYTES 1048576u
#define STORE_INDEX_TIMEOUT_MS 15000u
#define STORE_PKG_TIMEOUT_MS 20000u
#define STORE_MAX_REDIRECTS 3
#define STORE_URL_MAX 512
#define STORE_MIN_PKG_BYTES 52u
#define STORE_MODULE_APP_DIR "/.act.data/modules/"

#define STORE_GH_DEFAULT_OWNER "fzsz-mrjiang32"
#define STORE_GH_DEFAULT_REPO "activitized-esp32"
#define STORE_GH_DEFAULT_REF "main"
#define STORE_PROXY_DEFAULT "https://gh-proxy.com/"
#define STORE_PROXY_BACKUP "https://ghproxy.net/"

#ifndef STORE_GH_OWNER
#define STORE_GH_OWNER STORE_GH_DEFAULT_OWNER
#endif
#ifndef STORE_GH_REPO
#define STORE_GH_REPO STORE_GH_DEFAULT_REPO
#endif
#ifndef STORE_GH_REF
#define STORE_GH_REF STORE_GH_DEFAULT_REF
#endif

static_assert(STORE_MAX_PKG_BYTES >= 4096u && STORE_MAX_PKG_BYTES <= STORE_ABS_MAX_PKG_BYTES,
              "store package byte limit out of range");
static_assert(STORE_INDEX_MAX_BYTES >= 1024u && STORE_INDEX_MAX_BYTES <= 65536u,
              "store index max bytes range");
static_assert(STORE_INDEX_MAX_ITEMS >= 4 && STORE_INDEX_MAX_ITEMS <= 128,
              "store index max items range");
static_assert(APP_PKG_MAX >= 16 && APP_PKG_MAX <= 64, "app package scan cap range");
static_assert(STORE_URL_MAX >= 256 && STORE_URL_MAX <= 1024, "store url buffer size");

struct StoreItemMeta {
  uint32_t size;
  char id[33];
  char name[65];
  char version[33];
  char author[65];
  char description[129];
  char sha256Hex[65];
};
static_assert(sizeof(StoreItemMeta) == 396, "StoreItemMeta layout size");
static_assert(__builtin_offsetof(StoreItemMeta, id) == 4 &&
              __builtin_offsetof(StoreItemMeta, description) == 200 &&
              __builtin_offsetof(StoreItemMeta, sha256Hex) == 329, "StoreItemMeta offsets");

enum StoreErr : uint16_t {
  STORE_OK = 0,
  STORE_ERR_ARG, STORE_ERR_URL_SCHEME, STORE_ERR_PROXY, STORE_ERR_URL_PART, STORE_ERR_URL_TOO_LONG,
  STORE_ERR_ID, STORE_ERR_INDEX_SIZE, STORE_ERR_INDEX_JSON, STORE_ERR_INDEX_FORMAT,
  STORE_ERR_INDEX_ITEMS, STORE_ERR_INDEX_DUP_ID, STORE_ERR_ITEM_FIELD, STORE_ERR_SIZE_VALUE,
  STORE_ERR_SHA_FORMAT, STORE_ERR_SD_NOT_READY, STORE_ERR_DIR,
  STORE_ERR_HTTP, STORE_ERR_REDIRECT, STORE_ERR_DOWNLOAD, STORE_ERR_TIMEOUT, STORE_ERR_TOO_LARGE,
  STORE_ERR_SIZE_MISMATCH, STORE_ERR_SHA256_MISMATCH, STORE_ERR_ELF_PRECHECK,
  STORE_ERR_META_MISSING, STORE_ERR_META_INVALID, STORE_ERR_ABI,
  STORE_ERR_META_ID, STORE_ERR_META_VERSION, STORE_ERR_META_NAME,
  STORE_ERR_SOURCE_PATH, STORE_ERR_PART_OPEN, STORE_ERR_PART_WRITE,
  STORE_ERR_BACKUP_RENAME, STORE_ERR_COMMIT_RENAME, STORE_ERR_ROLLBACK, STORE_ERR_UNINSTALL,
  STORE_ERR_COUNT
};
static_assert(STORE_OK == 0 && STORE_ERR_COUNT > 1 && STORE_ERR_COUNT <= 64, "StoreErr range");

const char* storeErrText(StoreErr e);

bool storeValidateOwnerRepoRef(const char* owner, const char* repo, const char* ref);
bool storeBuildRawIndexUrl(const char* owner, const char* repo, const char* ref,
                           char* out, size_t outCap);
bool storeBuildRawPkgUrl(const char* owner, const char* repo, const char* ref, const char* id,
                         char* out, size_t outCap);
bool storeBuildUrl(const char* proxyPrefix, const char* rawUrl, char* out, size_t outCap);
bool storeResolveRedirect(const char* curUrl, const char* location, char* out, size_t cap);

bool storeIsValidId(const char* id);
bool storeIsSafeAppPath(const char* appPath, bool requireElfSuffix);
bool storeIsModuleElfName(const char* fileName);
bool storePkgAppPath(const char* id, char* out, size_t cap);
bool storePkgPartPath(const char* id, char* out, size_t cap);
bool storePkgBakPath(const char* id, char* out, size_t cap);
bool storeSha256HexToBytes(const char* hex, uint8_t out32[32]);
bool storeHexEqualsIgnoreCase(const char* a, const char* b64);
bool storeIndexParse(const uint8_t* data, size_t len,
                     StoreItemMeta* outItems, uint16_t maxItems,
                     uint16_t& outCount, StoreErr& err);

// 完整性判定纯函数：0=通过，1=大小不符，2=SHA-256 不符。供安装状态机与反模式测试共用。
uint8_t storeVerifyIntegrity(uint32_t expectedSize, uint32_t receivedBytes, int64_t partSize,
                             const char* shaHex, const uint8_t digest32[32]);

typedef void* PkgFd;
struct PkgFs {
  void* ctx;
  bool     (*ready)(void* ctx);
  bool     (*ensureDir)(void* ctx, const char* appDir);
  bool     (*exists)(void* ctx, const char* appPath);
  int64_t  (*size)(void* ctx, const char* appPath);
  PkgFd    (*openRead)(void* ctx, const char* appPath);
  PkgFd    (*openWriteTrunc)(void* ctx, const char* appPath);
  int32_t  (*read)(void* ctx, PkgFd fd, uint8_t* dst, uint32_t len);
  int32_t  (*write)(void* ctx, PkgFd fd, const uint8_t* src, uint32_t len);
  bool     (*close)(void* ctx, PkgFd fd);
  bool     (*rename)(void* ctx, const char* fromApp, const char* toApp);
  bool     (*remove)(void* ctx, const char* appPath);
};

struct StoreByteSink {
  void* ctx;
  bool (*write)(void* ctx, const uint8_t* data, uint32_t len);
};

struct StoreDownloadResult {
  bool ok;
  uint32_t httpStatus;
  uint32_t receivedBytes;
  bool timedOut;
  StoreErr err;
};

struct StoreDownloader {
  void* ctx;
  StoreDownloadResult (*get)(void* ctx, const char* httpsUrl, uint32_t maxBytes,
                             uint32_t timeoutMs, StoreByteSink* sink);
};

struct StoreInspectHooks {
  void* ctx;
  bool (*elfPrecheck)(void* ctx, const char* appPath);
  ActMetaStatus (*readMeta)(void* ctx, const char* appPath,
                            ActPkgMeta& meta, uint8_t icon[ACT_ICON_BYTES],
                            ActMetaErr& metaErr);
};

enum StoreInstallKind : uint8_t { STORE_INST_NEW = 0, STORE_INST_UPDATED = 1, STORE_INST_SAME = 2 };
struct StoreInstallReport {
  StoreErr err;
  uint8_t kind;
  uint32_t installedSize;
  char message[128];
};

bool storeInstallItem(const StoreItemMeta& item, const char* finalPkgUrl,
                      PkgFs& fs, StoreDownloader& dl, StoreInspectHooks& hooks,
                      StoreInstallReport& report);
bool storeImportLocal(const char* sourceAppPath,
                      PkgFs& fs, StoreInspectHooks& hooks,
                      StoreInstallReport& report);
bool storeCommitPart(PkgFs& fs, const char* id, StoreInstallReport& report);

typedef uint8_t PkgRecoveryAction;
static const PkgRecoveryAction PKG_REC_NONE = 0;
static const PkgRecoveryAction PKG_REC_REMOVE_PART = 1;
static const PkgRecoveryAction PKG_REC_REMOVE_BAK = 2;
static const PkgRecoveryAction PKG_REC_REMOVE_PART_AND_BAK = 3;
static const PkgRecoveryAction PKG_REC_RESTORE_BAK = 4;
static_assert(PKG_REC_NONE == 0 && PKG_REC_RESTORE_BAK == 4, "recovery enum range");
PkgRecoveryAction storeRecoveryDecide(bool targetExists, bool partExists, bool bakExists);
bool storeUninstallPackage(const char* fileNameInModuleDir, PkgFs& fs, StoreInstallReport& report);
