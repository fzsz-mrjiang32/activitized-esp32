#pragma once
#include <Arduino.h>

// ------------------------- 外部模块 ABI -------------------------
// 目标：让内置 App 之外的扩展通过 /.act.data/modules/*.bin 分发，而不必刷固件。
// 能力边界（诚实说明）：
//   - ESP32-S3 Arduino 环境没有 MMU / ELF 动态链接器，无法安全地 dlopen 任意
//     .elf/.so 并执行原生代码；强行跳转未校验二进制会直接崩溃或变砖。
//   - 因此本 ABI 用于「资源型模块」（图标包、字库、节点包、界面主题等）的
//     校验与加载；要更新内置 App 的原生代码，使用 ota.h 的双分区 OTA 升级
//     （把新固件放到 /.act.data/update/firmware.bin，设置页一键升级，免插线）。
//   - 原生代码模块（kind=1）仅做清单校验与展示，不执行，避免半成品伪装成功。
#define ACT_MODULE_MAGIC 0x4D544341U   // "ACTM"（小端）
#define ACT_MODULE_ABI   1
#define ACT_MODULE_DIR   "/.act.data/modules/"
#define ACT_MODULE_MAX   16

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
  uint8_t  kind;           // 0=资源包 1=原生 ABI（仅校验，不执行）
  uint8_t  reserved;
};

struct ActModuleInfo {
  ActModuleHeader hdr;
  char path[96];
};

// 扫描 SD 卡模块目录，校验 magic / ABI / 尺寸 / CRC32，结果供设置页与 Launcher 使用
void modulesScan();
int  modulesCount();
const ActModuleInfo& modulesAt(int i);
bool moduleVerify(const char* path, ActModuleHeader* out, String* err);
uint32_t moduleCrc32(const uint8_t* data, size_t len);
