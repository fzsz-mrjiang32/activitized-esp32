#pragma once
#include <Arduino.h>

// ------------------------- 外部模块契约与真实能力说明 -------------------------
// 目录：/.act.data/modules/（POSIX 路径 /sdcard/.act.data/modules/），扫描只读不自动执行。
// 1) .bin 模块：ACTM 清单 + 尺寸 + CRC32 校验；kind=0 资源包、kind=1 原生 ABI 清单
//    目前均只做校验与展示，绝不把 .bin 当原生机器码执行。
// 2) .elf 模块：独立的裸 Xtensa ELF32 ET_DYN 原生模块路径（不伪造 ACTM 头/CRC），
//    由 src/elf_loader.* 严格校验、PT_DYNAMIC 白名单重定位与显式符号表解析，
//    经内部可执行 RAM 映射后一次性调用 act_module_entry 并立即卸载释放。
//    用户必须进入内置确认页二次确认后才执行；ESP32-S3 无 MMU，仅限来源可信模块。
//    要更新内置 App 原生代码请使用 ota.h 双分区 OTA 升级。
#define ACT_MODULE_MAGIC 0x4D544341U   // "ACTM"（小端）
#define ACT_MODULE_ABI   1
#define ACT_MODULE_DIR   "/.act.data/modules/"
#define ACT_MODULE_MAX   16

#define ACT_MODULE_FORMAT_BIN 0
#define ACT_MODULE_FORMAT_ELF 1

struct ActModuleHeader {
  uint32_t magic;          // ACT_MODULE_MAGIC
  uint16_t abiVersion;     // ACT_MODULE_ABI
  uint16_t flags;          // 保留
  uint32_t imageSize;      // 整个 bin 文件大小
  uint32_t crc32;          // 头部之后所有字节的 CRC32
  char     name[24];       // 模块名（UTF-8，以 0 结尾）
  char     version[16];    // 版本串
  uint8_t  icon;           // IconKind
  uint8_t  slot;           // Launcher 排序（>=20 追加在内置之后）
  uint8_t  kind;           // .bin 内：0=资源包 1=原生 ABI 清单（均仅校验展示，不按 .bin 执行）
  uint8_t  reserved;
};

struct ActModuleInfo {
  ActModuleHeader hdr;     // .elf 条目清零，绝不伪造 ACTM 头或 CRC
  char path[96];           // .elf 存应用层路径 "/.act.data/modules/<name>"
  uint8_t format;          // ACT_MODULE_FORMAT_BIN / ACT_MODULE_FORMAT_ELF
  uint8_t verified;        // 只读预检是否通过（.elf 通过不代表已执行）
  uint16_t reserved2;
  uint32_t fileSize;       // 文件字节数（展示用）
  char note[48];           // 校验状态或简短错误原因，强制 NUL 终止
};

// 扫描 SD 卡模块目录：.bin 校验 ACTM/CRC32，.elf 做只读 ELF 预检，绝不执行任何模块
void modulesScan();
int  modulesCount();
const ActModuleInfo& modulesAt(int i);
bool moduleVerify(const char* path, ActModuleHeader* out, String* err);
uint32_t moduleCrc32(const uint8_t* data, size_t len);
