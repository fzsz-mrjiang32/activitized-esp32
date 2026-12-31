#pragma once
#include <stddef.h>
#include <stdint.h>
#include "act_module_api.h"

namespace actelf {

enum ElfError : int32_t {
  ELF_OK = 0,
  ELF_ERR_BAD_MAGIC = 1,
  ELF_ERR_BAD_CLASS = 2,
  ELF_ERR_BAD_ENDIAN = 3,
  ELF_ERR_BAD_VERSION = 4,
  ELF_ERR_MACHINE = 5,
  ELF_ERR_ELF_TYPE = 6,
  ELF_ERR_PHDR = 7,
  ELF_ERR_SECTION_BOUNDS = 8,
  ELF_ERR_FILE_SIZE = 9,
  ELF_ERR_BOUNDS = 10,
  ELF_ERR_NO_LOAD = 11,
  ELF_ERR_SEGMENT_BOUNDS = 12,
  ELF_ERR_SEGMENT_SIZE = 13,
  ELF_ERR_SEGMENT_OVERLAP = 14,
  ELF_ERR_SEGMENT_LIMIT = 15,
  ELF_ERR_ALIGNMENT = 16,
  ELF_ERR_ADDR_OVERFLOW = 17,
  ELF_ERR_MEMORY_LIMIT = 18,
  ELF_ERR_INTERP = 19,
  ELF_ERR_DYNAMIC_MISSING = 20,
  ELF_ERR_DYNAMIC_BOUNDS = 21,
  ELF_ERR_DYNAMIC_NEEDED = 22,
  ELF_ERR_DYNAMIC_TAG = 23,
  ELF_ERR_RELA_FORMAT = 24,
  ELF_ERR_RELOC_BOUNDS = 25,
  ELF_ERR_UNSUPPORTED_RELOC = 26,
  ELF_ERR_SYMBOL_TABLE = 27,
  ELF_ERR_SYMBOL_NOT_EXPORTED = 28,
  ELF_ERR_ENTRY_NOT_FOUND = 29,
  ELF_ERR_ENTRY_TYPE = 30,
  ELF_ERR_ENTRY_RANGE = 31,
  ELF_ERR_ALLOC = 32,
  ELF_ERR_STACK_BUDGET = 33,
  ELF_ERR_PREPARE_EXEC = 34,
  ELF_ERR_API_ABI = 35,
  ELF_ERR_ARG = 36,
  ELF_ERR_BUSY = 37,
  ELF_ERR_MEMORY_FAULT = 38,       /* 逻辑分类标签：由宿主根据 QEMU 信号退出映射 */
  ELF_ERR_BUDGET_EXCEEDED = 39      /* 逻辑分类标签：由宿主根据墙钟超时映射 */
};

const char* elfErrorName(ElfError e);
const char* elfErrorText(ElfError e);

struct ElfLimits {
  uint32_t max_file_bytes;          /* 默认 1MB */
  uint32_t max_image_bytes;         /* 默认 512KB 映射跨度上限 */
  uint32_t min_stack_free_bytes;    /* 默认 12KB */
  uint32_t max_arg_bytes;           /* 默认 4096B */
  uint16_t max_phnum;               /* 默认 64 */
  uint8_t max_load_segments;        /* 默认 16 */
  uint8_t max_dynamic_entries;      /* 默认 64 */
  uint16_t max_relocs;              /* 默认 4096 */
  uint32_t max_symbols;             /* 默认 4096 */
  uint32_t max_strtab_bytes;        /* 默认 65536 */
};
void elfDefaultLimits(ElfLimits* out);

struct ElfExportSymbol {
  const char* name;
  uintptr_t address;
  uint32_t min_api_version;
};

struct ElfPlatformHooks {
  void* (*alloc_exec)(void* ctx, uint32_t size, uint32_t align);
  void  (*free_exec)(void* ctx, void* ptr, uint32_t size);
  bool  (*prepare_exec)(void* ctx, void* base, uint32_t size);
  uint32_t (*stack_free_bytes)(void* ctx);
  void* ctx;
};

struct ElfLoadedImage {
  void* block_base;
  uint32_t block_size;
  uintptr_t load_bias;
  uintptr_t entry_addr;
  uintptr_t exec_lo;
  uintptr_t exec_hi;
  uint32_t span_lo_vaddr;
  /* ---- v2 追加：.dynsym/.dynstr 运行期元数据（elfLoad 成功后回填，
   *      供 elfFindSymbol 按名解析 act_app_*；unload/clear 一并清零） ---- */
  uintptr_t symtab_addr;    /* 运行期 .dynsym 基址（load_bias + vaddr） */
  uintptr_t strtab_addr;    /* 运行期 .dynstr 基址 */
  uint32_t  strtab_bytes;   /* DT_STRSZ */
  uint32_t  sym_count;      /* nchain（validate_image 已校验 <= max_symbols） */
  bool loaded;
};

/* 按名查找已定义函数符号；返回运行时地址（含 load_bias），未找到/非法返回 nullptr。
 * 仅线性扫描（<=4096 符号、每次驻留仅 5 次查找）；名字与 NUL 边界由 validate_image
 * 对全部符号的既有预检保证，此处不再重复校验字符串边界。
 * 只接受 STT_FUNC / STT_NOTYPE 且非 SHN_UNDEF、地址落在可执行区间内的符号。 */
void* elfFindSymbol(const ElfLoadedImage* img, const char* name);

struct ElfImageInfo {
  uint16_t machine, type;
  uint32_t file_size, image_bytes, segment_count, reloc_count, entry_vaddr;
};

struct ElfRunResult {
  ElfError error;
  int32_t exit_code;
  uintptr_t entry_addr;
  uintptr_t exec_lo, exec_hi;
  uint32_t block_size;
  bool entry_called;
};

struct ElfErrorDetail {
  ElfError code;
  uint32_t aux;
  char name[64];
};
void elfClearDetail(ElfErrorDetail* d);

ElfError elfInspect(const uint8_t* data, uint32_t size,
                    const ElfLimits* limits_or_null,
                    ElfImageInfo* out_info,
                    ElfErrorDetail* detail = nullptr);

ElfError elfLoad(const ElfPlatformHooks* hooks,
                 const ElfLimits* limits_or_null,
                 const uint8_t* data, uint32_t size,
                 const ElfExportSymbol* exports, uint32_t export_count,
                 ElfLoadedImage* out_loaded,
                 ElfErrorDetail* detail = nullptr);

ElfError elfCallEntry(const ElfLoadedImage* img,
                      const ElfPlatformHooks* hooks_or_null_for_stack_check,
                      const ActModuleApi* api,
                      const char* arg, uint32_t arg_len,
                      int32_t* out_exit_code,
                      ElfErrorDetail* detail = nullptr,
                      const ElfLimits* limits_or_null = nullptr);

void elfUnload(const ElfPlatformHooks* hooks, ElfLoadedImage* io_loaded);

ElfError elfRun(const ElfPlatformHooks* hooks,
                const ElfLimits* limits_or_null,
                const uint8_t* data, uint32_t size,
                const ElfExportSymbol* exports, uint32_t export_count,
                const ActModuleApi* api,
                const char* arg, uint32_t arg_len,
                ElfRunResult* out_result,
                ElfErrorDetail* detail = nullptr);

}  // namespace actelf
