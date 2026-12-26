#pragma once
#include <Arduino.h>
#include "canvas.h"
#include <Fonts/FreeSans9pt7b.h>
#include <Fonts/FreeSans12pt7b.h>
#include <Fonts/FreeSansBold18pt7b.h>
#include <Fonts/FreeSansBold24pt7b.h>
#include <vector>

// 文本：font=nullptr 用内置 6x8 字体，y 为顶部；font!=nullptr 时 y 为基线
void uiText(Canvas& c, int16_t x, int16_t y, const char* s, const GFXfont* f = nullptr, uint8_t size = 1);
int16_t uiTextW(Canvas& c, const char* s, const GFXfont* f = nullptr, uint8_t size = 1);
void uiCenter(Canvas& c, int16_t cx, int16_t y, const char* s, const GFXfont* f = nullptr, uint8_t size = 1);
void uiTitle(Canvas& c, const char* title);          // y=18..34 的页面标题
void uiButton(Canvas& c, int16_t x, int16_t y, int16_t w, int16_t h,
              const char* label, bool filled = false);
String uiEllipsize(Canvas& c, const String& s, int16_t maxW,
                   const GFXfont* f = nullptr, uint8_t size = 1);

// 顶部状态栏：时间 / WiFi / 电量
void uiStatusBar(Canvas& c);
uint32_t uiStatusSignature();

// 矢量小图标（Launcher 用）
enum IconKind : uint8_t {
  IC_AUTH, IC_CLOCK, IC_FILES, IC_MUSIC, IC_WIFI, IC_SYNC, IC_READER, IC_NOTES,
  IC_CALC, IC_STOPWATCH, IC_BATTERY, IC_SETTINGS, IC_ABOUT, IC_POWER, IC_EMPTY
};
void uiIcon(Canvas& c, uint8_t kind, int16_t cx, int16_t cy, int16_t r = 12);

// 长文本自动换行 + 滚动视图
class ScrollView {
 public:
  void wrap(Canvas& c, const String& text, int16_t widthPx,
            const GFXfont* font = nullptr, uint8_t size = 1);
  void draw(Canvas& c, int16_t x, int16_t y, int16_t w, int16_t h,
            int16_t lineH, const GFXfont* font = nullptr, uint8_t size = 1);
  void scrollBy(int dLines);
  void reset();
  int  lineCount() const { return (int)_lines.size(); }
  int  visibleCount(int16_t h, int16_t lineH) const { return lineH > 0 ? h / lineH : 0; }

 private:
  std::vector<String> _lines;
  int _top = 0;
  int _visible = 0;
  void clamp();
};
