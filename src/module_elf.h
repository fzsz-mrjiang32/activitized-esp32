#pragma once
#include <Arduino.h>
#include "module.h"
#include "elf_loader.h"
#include "store_proto.h"
#include "act_meta.h"

/* 固件侧一次性 ELF 运行摘要：只保存脱离模块生命周期的副本。 */
struct ElfModuleRunSummary {
  bool ok = false;
  int32_t exit_code = 0;
  actelf::ElfError error = actelf::ELF_OK;
  uint32_t duration_ms = 0;
  uint32_t block_bytes = 0;
  bool log_truncated = false;
  String err_name;      // 例如 ELF_OK / ELF_ERR_BAD_MAGIC
  String message;       // 中文可读摘要或具体拒绝原因
  String log_text;      // 截断后的宿主日志（不超过 512 字节，遇首个 NUL 截断显示）
};

/* 只读检查 SD 上的 .elf：不分配可执行内存、绝不执行模块入口。 */
bool elfModuleInspectFile(const char* path, uint32_t* out_size, String& err_text);

/* 用户显式二次确认后一次性执行；任何路径均释放文件缓冲与内部可执行块。 */
bool elfModuleRunFile(const char* path, const char* arg, uint32_t arg_len,
                      ElfModuleRunSummary& out);

/* ---- 驻留 ELF App（elfapp Activity 专用，见 src/apps_elfapp.cpp） ----
 * 加载：读文件缓冲 + actelf::elfLoad（复用 MALLOC_CAP_INTERNAL|EXEC 分配钩子）
 *      并以传入的 v2 API 表调 act_module_entry 做初始化（rc!=0 视为拒绝驻留）。
 * 调用方随后用 actelf::elfFindSymbol 解析 act_app_*；模块地址空间在卸载前一直有效。
 * 卸载：elfUnload 归还全部 EXEC/数据块。同一时刻仅允许 1 份驻留镜像。 */
bool elfAppLoadFile(const char* path, const ActModuleApi* api,
                    actelf::ElfLoadedImage& out_img, String& err_text);
void elfAppUnload(actelf::ElfLoadedImage& io_img);
bool elfAppLoaded();
/* 当前存活的内部可执行块计数（0 = 无泄漏；elfAppUnload 后必须归零）。 */
int elfExecLiveBlocks();

enum AppPkgTag : uint8_t {
  APP_PKG_TAG_READY = 0,
  APP_PKG_TAG_UNPACKED,
  APP_PKG_TAG_PARTIAL_META,
  APP_PKG_TAG_BAD_META,
  APP_PKG_TAG_ELF_BAD
};

struct AppPkgEntry {
  uint32_t fileSize;
  char appPath[96];
  char fileName[65];
  char id[33];
  char name[65];
  char version[33];
  uint8_t icon[ACT_ICON_BYTES];
  uint8_t metaStatus;
  uint8_t verified;
  uint8_t hasIcon;
  uint8_t stateTag;
};

static_assert(sizeof(AppPkgEntry) == 500, "AppPkgEntry layout 500 bytes");
static_assert(__builtin_offsetof(AppPkgEntry, icon) == 296 &&
              __builtin_offsetof(AppPkgEntry, metaStatus) == 496, "AppPkgEntry offsets");
static_assert(APP_PKG_MAX == 32 && ACT_MODULE_MAX == 16, "module scan caps");

/* 独立只读扫描模块目录内 .elf（<=max），跳过 .part/.bak/隐藏文件，不执行任何入口。 */
int appPkgsScan(AppPkgEntry* out, int max);
/* 只读提取内嵌元数据与图标；appPath 为应用层路径（也兼容 /sdcard 前缀）。 */
ActMetaStatus appPkgReadEmbedded(const char* appPath, ActPkgMeta& meta,
                                 uint8_t icon[ACT_ICON_BYTES], uint32_t& flagsOut,
                                 ActMetaErr& err);
/* 启动/挂载恢复遗留 .part/.bak 事务文件，返回处理的包数。 */
int appPkgRecoverTxns();
