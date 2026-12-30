#include "icons.h"
#include "config.h"
#include "httpcache.h"
#include "store.h"
#include "net.h"
#include <Arduino.h>
#include <SD_MMC.h>
#include <Preferences.h>
#include <string.h>

// 图标包：42 个 40x40 1-bit 图标，共 8400 字节，按 tools/gen_icons.py 的 ICONS 顺序排列。
// 优先使用网络下发的图标包（并缓存到 SD /icons.bin），保证状态和桌面图标都来自网络素材；
// 断网时才退回到编译期由同一批网络 SVG 生成的内置点阵数组。
#ifndef ICON_PACK_URL
#define ICON_PACK_URL "https://raw.githubusercontent.com/fzsz-mrjiang32/activitized-esp32/main/tools/iconpack/icons.bin"
#endif

#define ICON_PACK_COUNT 42
#define ICON_PACK_BYTES (ICON_PACK_COUNT * ICON_BYTES)

static uint8_t s_pack[ICON_PACK_BYTES];
static bool    s_ready = false;
static bool    s_fromNet = false;
static uint32_t s_lastNetTryMs = 0;

static void fallbackBuiltin() {
  for (int i = 0; i < ICON_PACK_COUNT; i++) {
    memcpy(s_pack + i * ICON_BYTES, kIconData[i], ICON_BYTES);
  }
  s_ready = true;
  s_fromNet = false;
}

static bool loadFromHttp(const String& url) {
  if (!netConnected() || !url.startsWith("https://")) return false;
  String body;
  int code = 0;
  if (!httpsGetRaw(url, "", body, &code, 2500)) {
    Serial.printf("[icons] download failed: %d %s\n", code, url.c_str());
    return false;
  }
  if (body.length() != ICON_PACK_BYTES) {
    Serial.printf("[icons] bad pack size %u (want %u)\n",
                  (unsigned)body.length(), (unsigned)ICON_PACK_BYTES);
    return false;
  }
  memcpy(s_pack, body.c_str(), ICON_PACK_BYTES);
  // 缓存到 SD，供下次离线秒开
  if (sdReady()) {
    File f = SD_MMC.open(actPath("icons.bin").c_str(), FILE_WRITE);
    if (f) {
      f.write(s_pack, ICON_PACK_BYTES);
      f.close();
    }
  }
  s_fromNet = true;
  Serial.printf("[icons] loaded %d icons from network\n", ICON_PACK_COUNT);
  return true;
}

static bool loadFromSd() {
  if (!sdReady()) return false;
  File f = SD_MMC.open(actPath("icons.bin").c_str(), FILE_READ);
  if (!f) return false;
  size_t n = f.read(s_pack, ICON_PACK_BYTES);
  f.close();
  if (n != ICON_PACK_BYTES) return false;
  s_fromNet = false;
  Serial.printf("[icons] loaded %d icons from SD\n", ICON_PACK_COUNT);
  return true;
}

static String iconPackUrl() {
  Preferences p;
  String url = ICON_PACK_URL;
  if (p.begin("icons", true)) {
    String custom = p.getString("url", "");
    if (custom.length() > 8) url = custom;
    p.end();
  }
  return url;
}

void iconsInit() {
  if (s_ready) return;
  // 开机阶段严禁同步 HTTPS：SD 挂载 / WiFi 连接中任何网络握手超时都可能
  // 阻塞 setup（表现为"开机卡住"）。开机只读 SD 缓存，否则用内置点阵；
  // 网络图标包更新交给 loop 里的 iconsRefresh() 惰性完成。
  if (!loadFromSd()) fallbackBuiltin();
  s_ready = true;
}

// 仅在设置页手动触发：拉取最新网络图标包；返回 true 表示图标数据已更新，需要重绘。
// 绝不从主循环自动调用——同步 HTTPS 握手会阻塞数秒，造成周期性卡顿。
bool iconsRefresh() {
  if (!s_ready) iconsInit();
  uint32_t now = millis();
  // 防止用户连点导致连续阻塞，2 秒内只执行一次
  if (now - s_lastNetTryMs < 2000UL) return false;
  s_lastNetTryMs = now;
  return loadFromHttp(iconPackUrl());
}

const uint8_t* iconsPack() {
  if (!s_ready) fallbackBuiltin();
  return s_pack;
}

bool iconsLoadedFromNetwork() { return s_fromNet; }
