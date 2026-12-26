#pragma once
#include <Arduino.h>

struct SdEntry {
  String name;
  bool isDir;
  uint32_t size;
};

struct TotpItem {
  String issuer;
  String secret;
  uint8_t digits = 6;
  uint8_t period = 30;
};

// ---- SD 卡（SDMMC 1-bit：CLK39 CMD41 D0 40，官方 sdcard_bsp 引脚）----
// 路径说明：SD_MMC.begin 挂载点为 SD_MOUNT("/sdcard")，但 SD_MMC.open() 会自动
// 追加挂载点前缀，所以应用层/FS 接口的路径一律以 SD_ROOT("/") 开头。
bool sdBegin();
bool sdRemount();          // 重新挂载（不格式化）
bool sdFormat();           // 格式化并挂载为 FAT32（危险：清空卡）
bool sdReady();
const char* sdStatusText(); // 供 UI 显示的状态描述
uint32_t sdSizeMB();
int  sdList(const String& dir, SdEntry* out, int max, bool onlyDirs = false);
bool sdReadText(const String& path, String& out, size_t maxBytes = 12000);
bool sdWriteText(const String& path, const String& text);

// ---- TOTP 令牌：/sdcard/totp.txt，格式见 README ----
int  totpLoadFromSD();                 // 重新从 SD 加载，返回条数（失败时保留旧数据）
int  totpCount();
const TotpItem* totpAt(int i);

// ---- Authenticator 密码（NVS Preferences "auth"/"pin"）----
String authPinGet();
void   authPinSet(const String& pin);
void   authPinClear();
