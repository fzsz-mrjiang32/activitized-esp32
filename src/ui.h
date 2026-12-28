#pragma once
#include <Arduino.h>
#include "canvas.h"
#include "text.h"

// 顶部状态栏高度（紧凑型 14px）：左时间，中 App 名称，右 WiFi 信号 + 电量
#define STATUS_H 14
// App 内容区起始 y（状态栏下方留 2px）
#define APP_Y    16

const char* appDisplayName(const char* key);

// 顶部状态栏（自动从 AppManager 取当前 App 名称）
void uiStatusBar(Canvas& c);
uint32_t uiStatusSignature();

// 点阵图标（Tabler Icons 40x40，见 icons_data.cpp）；顺序与 icons.h 生成表一致
enum IconKind : uint8_t {
  IC_AUTH, IC_CLOCK, IC_WEATHER, IC_MUSIC, IC_FILES, IC_NOTES, IC_READER,
  IC_CALC, IC_STOPWATCH, IC_BATTERY, IC_WIFI, IC_SYNC, IC_SETTINGS,
  IC_ABOUT, IC_POWER,
  // 天气状况
  IC_SUN, IC_CLOUD, IC_RAIN, IC_SNOW, IC_FOG, IC_THUNDER, IC_MOON,
  // 媒体控制
  IC_PREV, IC_NEXT, IC_PLAY, IC_PAUSE, IC_SEARCH, IC_DISC,
  // 新应用
  IC_GITHUB, IC_MAIL, IC_BLUETOOTH, IC_SSH,
  IC_COUNT
};
// 以 (cx, cy) 为中心绘制 40x40 图标；color=1 黑图标，color=0 反白
void uiIcon(Canvas& c, uint8_t kind, int16_t cx, int16_t cy, uint8_t color = 1);

// 卡片 / 进度条 / 复选
void uiCard(Canvas& c, int16_t x, int16_t y, int16_t w, int16_t h, bool filled = false);
void uiBar(Canvas& c, int16_t x, int16_t y, int16_t w, int16_t h, uint8_t pct);
void uiCheck(Canvas& c, int16_t x, int16_t y, bool on);

// 长文本自动换行 + 滚动视图（UTF-8）
class ScrollView {
 public:
  void wrap(Canvas& c, const String& text, int16_t widthPx, TextFont font = TF_BODY);
  void draw(Canvas& c, int16_t x, int16_t y, int16_t w, int16_t h,
            int16_t lineH = 0, TextFont font = TF_BODY, uint8_t color = 1);
  void scrollBy(int dLines);
  void scrollTo(int line);
  void reset();
  int  lineCount() const { return (int)_lines.size(); }
  int  visibleCount(int16_t h, int16_t lineH) const { return lineH > 0 ? h / lineH : 0; }
  int  topLine() const { return _top; }

 private:
  std::vector<String> _lines;
  TextFont _font = TF_BODY;
  int _top = 0;
  int _visible = 0;
  void clamp();
};
