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
    // calc/stopwatch 已 ELF 化外置，名称由 .act.meta 提供
    {"battery",   "电量"},
    {"settings",  "设置"},
    {"about",     "关于"},
    {"power",     "关机"},
    {"touchcal",  "触摸校准"},
    {"github",    "GitHub"},
    {"mail",      "邮件"},
    {"remote",    "远程"},
    {"elfapp",    "外置应用"},
    {"ai",        "AI"},
    {"voice",     "语音"},
    {"timeroff",  "定时关机"},
  };
  for (const auto& p : kMap) if (strcmp(p.k, key) == 0) return p.v;
  return key;
}

// ----------------------------- 状态栏 -----------------------------
// 所有状态图标均来自网络素材生成的图标包（见 icons.cpp），禁止手绘。
static void drawBatteryStatus(Canvas& c) {
  uint8_t pct = powerBatteryPercent();
  bool chg = powerCharging();
  char ps[8];
  snprintf(ps, sizeof(ps), "%u%%", (unsigned)pct);
  uiIconScaled(c, chg ? IC_BATTERY_CHG : IC_BATTERY, 152, 1, 12);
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
  txtDraw(c, 3, 11, hm, TF_SMALL);

  const char* key = mgr.top() ? mgr.top()->name : "";
  String nm = txtEllipsize(c, String(appDisplayName(key)), 60, TF_SMALL);
  txtCenter(c, 100, 11, nm.c_str(), TF_SMALL);

  uiIconScaled(c, netConnected() ? IC_WIFI : IC_WIFI_OFF, 137, 1, 12);
  drawBatteryStatus(c);
}

uint32_t uiStatusSignature() {
  time_t now = time(nullptr);
  uint32_t minute = (uint32_t)(now / 60);
  uint8_t pct = powerBatteryPercent();
  uint32_t ws = (netConnected() ? 1u : 0u) + (powerCharging() ? 8u : 0u);
  uint32_t app = (uint32_t)(uintptr_t)(mgr.top() ? mgr.top() : nullptr);
  return (minute * 2654435761u) ^ ((uint32_t)pct * 131u) ^ (ws * 1009u) ^ (app * 7u);
}

// ----------------------------- 图标 -----------------------------
void uiIcon(Canvas& c, uint8_t kind, int16_t cx, int16_t cy, uint8_t color) {
  if (kind >= IC_COUNT) return;
  const uint8_t* p = iconsPack() + (uint32_t)kind * ICON_BYTES;
  int16_t x0 = cx - ICON_PX / 2;
  int16_t y0 = cy - ICON_PX / 2;
  for (int y = 0; y < ICON_PX; y++) {
    const uint8_t* row = p + y * ICON_STRIDE;
    for (int x = 0; x < ICON_PX; x++) {
      if (row[x >> 3] & (0x80 >> (x & 7))) c.drawPixel(x0 + x, y0 + y, color);
    }
  }
}

void uiIconScaled(Canvas& c, uint8_t kind, int16_t x, int16_t y, int16_t size, uint8_t color) {
  if (kind >= IC_COUNT || size <= 0) return;
  const uint8_t* p = iconsPack() + (uint32_t)kind * ICON_BYTES;
  for (int dy = 0; dy < size; dy++) {
    int y0 = dy * ICON_PX / size;
    int y1 = (dy + 1) * ICON_PX / size;
    if (y1 <= y0) y1 = y0 + 1;
    for (int dx = 0; dx < size; dx++) {
      int x0 = dx * ICON_PX / size;
      int x1 = (dx + 1) * ICON_PX / size;
      if (x1 <= x0) x1 = x0 + 1;
      int cnt = 0, tot = (x1 - x0) * (y1 - y0);
      for (int sy = y0; sy < y1; sy++) {
        const uint8_t* row = p + sy * ICON_STRIDE;
        for (int sx = x0; sx < x1; sx++) {
          if (row[sx >> 3] & (0x80 >> (sx & 7))) cnt++;
        }
      }
      // 小尺寸（<=12px）用 1/8 墨迹阈值保住细线（40x40 缩到 12px 时 1/4 会把
      // WiFi 弧线、充电闪电抹成实心块），大尺寸仍用 1/4 避免线条糊成一团
      int denom = (size <= 12) ? 8 : 4;
      if (cnt * denom >= tot) c.drawPixel(x + dx, y + dy, color);
    }
  }
}

// ----------------------------- 组件 -----------------------------
void uiCard(Canvas& c, int16_t x, int16_t y, int16_t w, int16_t h, bool filled) {
  if (filled) c.fillRoundRect(x, y, w, h, UI_RADIUS, 1);
  else        c.drawRoundRect(x, y, w, h, UI_RADIUS, 1);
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
    uiScrollBar(c, y, h, total, _visible, _top);
  }
}

void uiScrollBar(Canvas& c, int16_t y, int16_t h, int total, int visible, int top) {
  if (total <= visible || visible <= 0) return;
  // 贴边细滚动条：紧贴右边缘 2px，不占用内容边距
  int16_t barX = SCR_W - 2;
  c.drawLine(barX, y, barX, y + h - 1, 1);
  int32_t thumbH = (int32_t)h * visible / total;
  if (thumbH < 6) thumbH = 6;
  if (thumbH > h) thumbH = h;
  int16_t maxTop = total - visible;
  int16_t ty = y + (int16_t)((int32_t)(h - thumbH) * top / (maxTop > 0 ? maxTop : 1));
  c.fillRect(barX, ty, 2, (int16_t)thumbH, 1);
}

void uiDivider(Canvas& c, int16_t y, int16_t x0, int16_t x1) {
  c.drawLine(x0, y, x1, y, 1);
}

void uiOutlined(Canvas& c, int16_t x, int16_t y, int16_t w, int16_t h, bool active) {
  c.drawRoundRect(x, y, w, h, UI_RADIUS, 1);
  if (active) c.fillRect(x + 2, y + h - 2, w - 4, 2, 1);   // Material tab 激活指示条
}

void uiPageHeader(Canvas& c, const char* title) {
  String t = txtEllipsize(c, String(title ? title : ""), 186, TF_SMALL);
  txtDraw(c, 6, UI_HEADER_Y, t.c_str(), TF_SMALL);
  c.drawLine(0, UI_DIVIDER_Y, SCR_W - 1, UI_DIVIDER_Y, 1);
}

void uiFooterHint(Canvas& c, const char* hint) {
  if (!hint || !hint[0]) return;
  String t = txtEllipsize(c, String(hint), 190, TF_SMALL);
  txtRight(c, 196, UI_FOOTER_Y, t.c_str(), TF_SMALL);
}

void uiTabs(Canvas& c, const char* const* names, int n, int active) {
  for (int i = 0; i < n; i++) {
    int x = 4 + i * UI_TAB_PITCH;
    txtCenter(c, x + UI_TAB_W / 2, UI_TAB_Y + 16, names[i], TF_SMALL);
    if (i == active) c.fillRect(x, UI_TAB_Y + UI_TAB_H - 2, UI_TAB_W, 2, 1);
  }
  c.drawLine(0, UI_TAB_Y + UI_TAB_H, SCR_W - 1, UI_TAB_Y + UI_TAB_H, 1);
}

void uiActionList(Canvas& c, const char* const* labels, int n, int sel,
                  int16_t y0, int16_t rh) {
  for (int i = 0; i < n; i++) {
    int y = y0 + i * rh;
    uiOutlined(c, 5, y, 190, rh - 2, i == sel);
    txtCenter(c, 100, y + rh / 2 + 4, labels[i], TF_BODY);
  }
}
