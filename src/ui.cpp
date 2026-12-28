#include "ui.h"
#include "config.h"
#include "net.h"
#include "power.h"
#include "app.h"
#include "cnfont.h"
#include "icons.h"
#include <time.h>
#include <stdio.h>
#include <math.h>
#include <string.h>

// ----------------------------- App 显示名 -----------------------------
const char* appDisplayName(const char* key) {
  if (!key) return "";
  struct Pair { const char* k; const char* v; };
  static const Pair kMap[] = {
    {"launcher",  "主页"},
    {"auth",      "验证器"},
    {"clock",     "时钟"},
    {"files",     "文件"},
    {"music",     "音乐"},
    {"weather",   "天气"},
    {"wifi",      "WiFi"},
    {"sync",      "时间同步"},
    {"reader",    "阅读"},
    {"notes",     "笔记"},
    {"calc",      "计算器"},
    {"stopwatch", "秒表"},
    {"battery",   "电量"},
    {"settings",  "设置"},
    {"about",     "关于"},
    {"power",     "关机"},
    {"touchcal",  "触摸校准"},
    {"github",    "GitHub"},
    {"mail",      "邮件"},
    {"ble",       "蓝牙"},
    {"ssh",       "SSH"},
  };
  for (const auto& p : kMap) if (strcmp(p.k, key) == 0) return p.v;
  return key;
}

// ----------------------------- 状态栏 -----------------------------
static int wifiLevelNow() {
  if (!netConnected()) return 0;
  int r = netRSSI();
  if (r >= -55) return 4;
  if (r >= -67) return 3;
  if (r >= -78) return 2;
  return 1;
}

static void drawWifiBars(Canvas& c, int16_t x, int16_t baseY) {
  int lv = wifiLevelNow();
  for (int i = 0; i < 4; i++) {
    int bh = 3 + i * 2;
    int bx = x + i * 4;
    int by = baseY - bh;
    if (i < lv) c.fillRect(bx, by, 2, bh, 1);
    else        c.drawRect(bx, by, 2, bh, 1);
  }
  if (lv == 0) {
    // 未连接：斜杠
    c.drawLine(x - 1, baseY, x + 13, baseY - 9, 1);
  }
}

static void drawBatteryStatus(Canvas& c) {
  uint8_t pct = powerBatteryPercent();
  bool chg = powerCharging();
  char ps[8];
  snprintf(ps, sizeof(ps), "%u%%", (unsigned)pct);

  // 右侧布局：WiFi 4 格 (118..131) + 外部充电闪电 (134..141) + 电池图标 (145..159) + 百分比右对齐 198
  const int16_t bx = 145, bw = 14, bh = 8;
  int16_t ty = 3;
  c.drawRect(bx, ty, bw, bh, 1);
  c.fillRect(bx + bw, ty + 2, 2, 4, 1);
  int inner = bw - 4;
  int fill = inner * (int)pct / 100;
  if (fill > 0) c.fillRect(bx + 2, ty + 2, fill, bh - 4, 1);
  if (chg) {
    // 闪电放在电池图标外部左侧，不遮挡电量格
    int16_t lx = 134, ly = 2;
    c.drawLine(lx + 5, ly,     lx + 1, ly + 5, 1);
    c.drawLine(lx + 1, ly + 5, lx + 4, ly + 5, 1);
    c.drawLine(lx + 4, ly + 5, lx + 2, ly + 10, 1);
    c.drawLine(lx + 2, ly + 10, lx + 7, ly + 4, 1);
    c.drawLine(lx + 7, ly + 4, lx + 4, ly + 4, 1);
  }
  txtRight(c, SCR_W - 2, 11, ps, TF_SMALL);
}

void uiStatusBar(Canvas& c) {
  c.fillRect(0, 0, SCR_W, STATUS_H, 0);
  c.drawLine(0, STATUS_H - 1, SCR_W - 1, STATUS_H - 1, 1);

  time_t now = time(nullptr);
  struct tm lt;
  localtime_r(&now, &lt);
  char hm[8];
  snprintf(hm, sizeof(hm), "%02d:%02d", lt.tm_hour, lt.tm_min);
  txtDraw(c, 4, 11, hm, TF_SMALL);

  const char* key = mgr.top() ? mgr.top()->name : "";
  String nm = txtEllipsize(c, String(appDisplayName(key)), 50, TF_SMALL);
  txtCenter(c, 100, 11, nm.c_str(), TF_SMALL);

  drawWifiBars(c, 118, 11);
  drawBatteryStatus(c);
}

uint32_t uiStatusSignature() {
  time_t now = time(nullptr);
  uint32_t minute = (uint32_t)(now / 60);
  uint8_t pct = powerBatteryPercent();
  uint32_t ws = (uint32_t)wifiLevelNow() + (powerCharging() ? 8u : 0u);
  uint32_t app = (uint32_t)(uintptr_t)(mgr.top() ? mgr.top() : nullptr);
  return (minute * 2654435761u) ^ ((uint32_t)pct * 131u) ^ (ws * 1009u) ^ (app * 7u);
}

// ----------------------------- 图标 -----------------------------
void uiIcon(Canvas& c, uint8_t kind, int16_t cx, int16_t cy, uint8_t color) {
  if (kind >= IC_COUNT) return;
  const uint8_t* p = kIconData[kind];
  int16_t x0 = cx - ICON_PX / 2;
  int16_t y0 = cy - ICON_PX / 2;
  for (int y = 0; y < ICON_PX; y++) {
    const uint8_t* row = p + y * ICON_STRIDE;
    for (int x = 0; x < ICON_PX; x++) {
      if (row[x >> 3] & (0x80 >> (x & 7))) c.drawPixel(x0 + x, y0 + y, color);
    }
  }
}

// ----------------------------- 组件 -----------------------------
void uiCard(Canvas& c, int16_t x, int16_t y, int16_t w, int16_t h, bool filled) {
  if (filled) c.fillRoundRect(x, y, w, h, 4, 1);
  else        c.drawRoundRect(x, y, w, h, 4, 1);
}

void uiBar(Canvas& c, int16_t x, int16_t y, int16_t w, int16_t h, uint8_t pct) {
  if (pct > 100) pct = 100;
  c.drawRect(x, y, w, h, 1);
  int inner = w - 4;
  int fill = inner * (int)pct / 100;
  if (fill > 0) c.fillRect(x + 2, y + 2, fill, h - 4, 1);
}

void uiCheck(Canvas& c, int16_t x, int16_t y, bool on) {
  c.drawRoundRect(x, y, 11, 11, 2, 1);
  if (on) {
    c.fillRect(x + 2, y + 2, 7, 7, 1);
    c.drawLine(x + 2, y + 5, x + 5, y + 8, 0);
    c.drawLine(x + 5, y + 8, x + 8, y + 2, 0);
  }
}

// ----------------------------- ScrollView -----------------------------
void ScrollView::reset() { _top = 0; _visible = 0; }

void ScrollView::wrap(Canvas& c, const String& text, int16_t widthPx, TextFont font) {
  _font = font;
  _top = 0;
  txtWrap(c, text, widthPx, font, _lines);
}

void ScrollView::clamp() {
  int maxTop = (int)_lines.size() - _visible;
  if (maxTop < 0) maxTop = 0;
  if (_top > maxTop) _top = maxTop;
  if (_top < 0) _top = 0;
}

void ScrollView::scrollBy(int dLines) {
  _top += dLines;
  clamp();
}

void ScrollView::scrollTo(int line) {
  _top = line;
  clamp();
}

void ScrollView::draw(Canvas& c, int16_t x, int16_t y, int16_t w, int16_t h,
                      int16_t lineH, TextFont font, uint8_t color) {
  if (lineH <= 0) lineH = txtHeight(font) + 3;
  _visible = visibleCount(h, lineH);
  if (_visible < 1) _visible = 1;
  clamp();
  int total = (int)_lines.size();
  for (int i = 0; i < _visible; i++) {
    int li = _top + i;
    if (li >= total) break;
    int16_t by = y + i * lineH + (lineH - (font == TF_SMALL ? 1 : 3));
    txtDraw(c, x, by, _lines[li].c_str(), font, color);
  }
  if (total > _visible) {
    int16_t barX = x + w - 3;
    c.drawRect(barX, y, 3, h, 1);
    int32_t thumbH = (int32_t)h * _visible / total;
    if (thumbH < 6) thumbH = 6;
    int16_t maxTop = total - _visible;
    int16_t ty = y + (int16_t)((int32_t)(h - thumbH) * _top / (maxTop > 0 ? maxTop : 1));
    c.fillRect(barX, ty, 3, (int16_t)thumbH, 1);
  }
}
