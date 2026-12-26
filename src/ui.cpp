#include "ui.h"
#include "config.h"
#include "net.h"
#include "power.h"
#include <time.h>
#include <stdio.h>
#include <math.h>

static void setFont(Canvas& c, const GFXfont* f, uint8_t size) {
  c.setTextColor(1);
  if (f) {
    c.setFont(f);
    c.setTextSize(1);
  } else {
    c.setFont((const GFXfont*)nullptr);
    c.setTextSize(size);
  }
}

void uiText(Canvas& c, int16_t x, int16_t y, const char* s, const GFXfont* f, uint8_t size) {
  setFont(c, f, size);
  c.setCursor(x, y);
  c.print(s);
}

int16_t uiTextW(Canvas& c, const char* s, const GFXfont* f, uint8_t size) {
  setFont(c, f, size);
  int16_t x1, y1; uint16_t w, h;
  c.getTextBounds(s, 0, 0, &x1, &y1, &w, &h);
  return (int16_t)w;
}

void uiCenter(Canvas& c, int16_t cx, int16_t y, const char* s, const GFXfont* f, uint8_t size) {
  setFont(c, f, size);
  int16_t x1, y1; uint16_t w, h;
  c.getTextBounds(s, 0, 0, &x1, &y1, &w, &h);
  c.setCursor(cx - (int16_t)w / 2 - x1, y);
  c.print(s);
}

void uiButton(Canvas& c, int16_t x, int16_t y, int16_t w, int16_t h,
              const char* label, bool filled) {
  if (filled) {
    c.fillRect(x, y, w, h, 1);
    c.setTextColor(0);
  } else {
    c.fillRect(x, y, w, h, 0);
    c.drawRect(x, y, w, h, 1);
    c.setTextColor(1);
  }
  // 按钮文字：内置字体 size 1（12px 高时用 size 1 居中）
  c.setFont((const GFXfont*)nullptr);
  c.setTextSize(1);
  int16_t tw = (int16_t)strlen(label) * 6;
  c.setCursor(x + (w - tw) / 2, y + (h - 8) / 2);
  c.print(label);
  c.setTextColor(1);
}

void uiTitle(Canvas& c, const char* title) {
  c.fillRect(0, STATUS_H, SCR_W, 17, 0);
  uiText(c, 4, 31, title, &FreeSans9pt7b);
  c.drawLine(0, 34, SCR_W - 1, 34, 1);
}

// 截断字符串以适配像素宽度（自动补 ..）
String uiEllipsize(Canvas& c, const String& s, int16_t maxW, const GFXfont* f, uint8_t size) {
  if (uiTextW(c, s.c_str(), f, size) <= maxW) return s;
  String t = s;
  while (t.length() > 1 && uiTextW(c, (t + "..").c_str(), f, size) > maxW) {
    t.remove(t.length() - 1);
  }
  return t + "..";
}

// ------------------------------ 状态栏 ------------------------------
static int wifiLevel() {
  int rssi = netRSSI();
  if (rssi > -60) return 4;
  if (rssi > -70) return 3;
  if (rssi > -80) return 2;
  return 1;
}

static void drawWifiMini(Canvas& c, int x, int yBase, bool connected) {
  if (!connected) {
    // 断开：画 Wi-Fi 图标加斜杠
    for (int i = 0; i < 4; i++) {
      int bh = 3 + i * 3;
      c.drawRect(x + i * 3, yBase - bh, 2, bh, 1);
    }
    c.drawLine(x - 1, yBase, x + 13, yBase - 12, 1);
    return;
  }
  int lv = wifiLevel();
  for (int i = 0; i < 4; i++) {
    int bh = 3 + i * 3;
    if (i < lv) c.fillRect(x + i * 3, yBase - bh, 2, bh, 1);
    else        c.drawRect(x + i * 3, yBase - bh, 2, bh, 1);
  }
}

static void drawBatteryMini(Canvas& c, int x, int y, int w, int h, uint8_t pct) {
  c.drawRect(x, y, w, h, 1);
  c.fillRect(x + w, y + 2, 2, h - 4, 1);
  int inner = w - 4;
  int fill = (int)inner * pct / 100;
  if (fill > 0) c.fillRect(x + 2, y + 2, fill, h - 4, 1);
  // 低电时仅保留少量填充（黑白屏没有红色），不再用白色叉号擦花
  if (pct <= 15 && fill > 0) c.fillRect(x + 2, y + 2, fill, h - 4, 1);
}

void uiStatusBar(Canvas& c) {
  c.fillRect(0, 0, SCR_W, STATUS_H, 0);
  c.drawLine(0, STATUS_H - 1, SCR_W - 1, STATUS_H - 1, 1);

  time_t now = time(nullptr);
  struct tm lt;
  localtime_r(&now, &lt);
  char hm[8];
  snprintf(hm, sizeof(hm), "%02d:%02d", lt.tm_hour, lt.tm_min);
  uiText(c, 4, 13, hm, &FreeSans9pt7b);

  drawWifiMini(c, 122, 14, netConnected());

  uint8_t pct = powerBatteryPercent();
  char ps[8];
  snprintf(ps, sizeof(ps), "%u%%", (unsigned)pct);
  int16_t pw = uiTextW(c, ps, &FreeSans9pt7b);
  uiText(c, 196 - pw, 13, ps, &FreeSans9pt7b);
  drawBatteryMini(c, 148, 4, 22, 10, pct);
}

uint32_t uiStatusSignature() {
  time_t now = time(nullptr);
  uint32_t minute = (uint32_t)(now / 60);
  uint8_t pct = powerBatteryPercent();
  int ws = netConnecting() ? 1 : (netConnected() ? 2 + wifiLevel() : 0);
  return (minute * 2654435761u) ^ ((uint32_t)pct * 131u) ^ ((uint32_t)ws * 1009u);
}

// ------------------------------ 图标 ------------------------------
static void thickLine(Canvas& c, int x0, int y0, int x1, int y1) {
  c.drawLine(x0, y0, x1, y1, 1);
  c.drawLine(x0 + 1, y0, x1 + 1, y1, 1);
}

void uiIcon(Canvas& c, uint8_t kind, int16_t cx, int16_t cy, int16_t r) {
  // 统一按 r=12 设计，其他尺寸用比例缩放坐标
  float s = r / 12.0f;
  auto X = [&](int v) { return cx + (int)(v * s); };
  auto Y = [&](int v) { return cy + (int)(v * s); };

  switch (kind) {
    case IC_AUTH: {  // 盾牌 + 钥匙孔
      int pts[][2] = {{0,-12},{10,-8},{10,1},{7,8},{0,12},{-7,8},{-10,1},{-10,-8},{0,-12}};
      for (int i = 0; i < 8; i++) thickLine(c, X(pts[i][0]), Y(pts[i][1]), X(pts[i+1][0]), Y(pts[i+1][1]));
      c.fillCircle(X(0), Y(0), 3, 1);
      c.fillRect(X(-1), Y(1), 2, 6, 1);
      break;
    }
    case IC_CLOCK:
      c.drawCircle(X(0), Y(0), 10, 1);
      c.fillCircle(X(0), Y(0), 1, 1);
      thickLine(c, X(0), Y(0), X(0), Y(-7));
      thickLine(c, X(0), Y(0), X(5), Y(2));
      break;
    case IC_FILES:
      c.drawRect(X(-11), Y(-4), 22, 14, 1);
      c.drawRect(X(-11), Y(-8), 10, 4, 1);
      c.drawLine(X(-8), Y(-4), X(-8), Y(10), 1);
      break;
    case IC_MUSIC:
      c.fillCircle(X(-5), Y(7), 3, 1);
      c.fillCircle(X(4), Y(5), 3, 1);
      thickLine(c, X(-2), Y(7), X(-2), Y(-8));
      thickLine(c, X(7), Y(5), X(7), Y(-10));
      thickLine(c, X(-2), Y(-8), X(7), Y(-10));
      break;
    case IC_WIFI:
      c.fillRect(X(-10), Y(4), 4, 8, 1);
      c.fillRect(X(-4), Y(0), 4, 12, 1);
      c.fillRect(X(2), Y(-4), 4, 16, 1);
      c.fillRect(X(8), Y(-8), 4, 20, 1);
      break;
    case IC_SYNC:
      thickLine(c, X(-9), Y(-4), X(8), Y(-4));
      thickLine(c, X(8), Y(-4), X(4), Y(-8));
      thickLine(c, X(8), Y(-4), X(4), Y(0));
      thickLine(c, X(9), Y(4), X(-8), Y(4));
      thickLine(c, X(-8), Y(4), X(-4), Y(0));
      thickLine(c, X(-8), Y(4), X(-4), Y(8));
      break;
    case IC_READER:
      c.drawRect(X(-11), Y(-8), 10, 17, 1);
      c.drawRect(X(1), Y(-8), 10, 17, 1);
      c.drawLine(X(-8), Y(-4), X(-3), Y(-4), 1);
      c.drawLine(X(-8), Y(1), X(-3), Y(1), 1);
      c.drawLine(X(4), Y(-4), X(9), Y(-4), 1);
      c.drawLine(X(4), Y(1), X(9), Y(1), 1);
      break;
    case IC_NOTES:
      c.drawLine(X(-11), Y(-6), X(2), Y(-6), 1);
      c.drawLine(X(-11), Y(-1), X(2), Y(-1), 1);
      c.drawLine(X(-11), Y(4), X(-2), Y(4), 1);
      thickLine(c, X(1), Y(9), X(10), Y(0));
      thickLine(c, X(2), Y(10), X(11), Y(1));
      c.drawLine(X(1), Y(9), X(2), Y(10), 1);
      break;
    case IC_CALC:
      c.drawRect(X(-9), Y(-11), 18, 22, 1);
      c.fillRect(X(-6), Y(-8), 12, 4, 1);
      c.fillRect(X(-6), Y(-1), 3, 3, 1);
      c.fillRect(X(-1), Y(-1), 3, 3, 1);
      c.fillRect(X(4), Y(-1), 3, 3, 1);
      c.fillRect(X(-6), Y(4), 3, 3, 1);
      c.fillRect(X(-1), Y(4), 3, 3, 1);
      c.fillRect(X(4), Y(4), 3, 3, 1);
      break;
    case IC_STOPWATCH:
      c.drawCircle(X(0), Y(2), 9, 1);
      c.fillRect(X(-3), Y(-12), 6, 3, 1);
      c.drawLine(X(0), Y(-9), X(0), Y(-7), 1);
      c.fillRect(X(8), Y(-7), 3, 2, 1);
      thickLine(c, X(0), Y(2), X(4), Y(-3));
      c.fillCircle(X(0), Y(2), 1, 1);
      break;
    case IC_BATTERY:
      c.drawRect(X(-11), Y(-5), 20, 11, 1);
      c.fillRect(X(9), Y(-2), 3, 5, 1);
      c.fillRect(X(-8), Y(-2), 11, 5, 1);
      break;
    case IC_SETTINGS:
      c.drawCircle(X(0), Y(0), 5, 1);
      c.drawCircle(X(0), Y(0), 2, 1);
      for (int i = 0; i < 8; i++) {
        float a = i * 3.14159265f / 4.0f;
        int x0 = (int)(cosf(a) * 6), y0 = (int)(sinf(a) * 6);
        int x1 = (int)(cosf(a) * 10), y1 = (int)(sinf(a) * 10);
        thickLine(c, X(x0), Y(y0), X(x1), Y(y1));
      }
      break;
    case IC_ABOUT:
      c.drawCircle(X(0), Y(0), 11, 1);
      c.fillCircle(X(0), Y(-5), 2, 1);
      c.fillRect(X(-1), Y(-1), 3, 8, 1);
      break;
    case IC_POWER: {
      c.drawCircle(X(0), Y(1), 9, 1);
      c.fillRect(X(-3), Y(-12), 6, 6, 0);
      thickLine(c, X(0), Y(-10), X(0), Y(0));
      break;
    }
    default:
      c.drawRect(X(-10), Y(-10), 20, 20, 1);
      break;
  }
}

// ------------------------------ ScrollView ------------------------------
void ScrollView::reset() { _top = 0; _visible = 0; }

void ScrollView::wrap(Canvas& c, const String& text, int16_t widthPx,
                      const GFXfont* font, uint8_t size) {
  _lines.clear();
  _top = 0;
  if (font) { c.setFont(font); c.setTextSize(1); }
  else { c.setFont((const GFXfont*)nullptr); c.setTextSize(size); }
  auto measure = [&](const String& s) -> int16_t {
    int16_t x1, y1; uint16_t w, h;
    c.getTextBounds(s.c_str(), 0, 0, &x1, &y1, &w, &h);
    return (int16_t)w;
  };
  String cur = "";
  int pos = 0;
  while (pos <= (int)text.length()) {
    char ch = (pos < (int)text.length()) ? text[pos] : '\n';
    if (ch == '\n') {
      _lines.push_back(cur);
      cur = "";
      pos++;
      continue;
    }
    String cand = cur + ch;
    if (cur.length() > 0 && measure(cand) > widthPx) {
      int sp = cur.lastIndexOf(' ');
      if (sp > 0 && ch != ' ') {
        _lines.push_back(cur.substring(0, sp));
        cur = cur.substring(sp + 1) + ch;
      } else {
        _lines.push_back(cur);
        cur = String(ch);
      }
    } else {
      cur = cand;
    }
    pos++;
    if (_lines.size() > 140) break;   // 安全上限
  }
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

void ScrollView::draw(Canvas& c, int16_t x, int16_t y, int16_t w, int16_t h,
                      int16_t lineH, const GFXfont* font, uint8_t size) {
  _visible = visibleCount(h, lineH);
  if (_visible < 1) _visible = 1;
  clamp();
  if (font) { c.setFont(font); c.setTextSize(1); }
  else { c.setFont((const GFXfont*)nullptr); c.setTextSize(size); }
  c.setTextColor(1);

  int total = (int)_lines.size();
  for (int i = 0; i < _visible; i++) {
    int li = _top + i;
    if (li >= total) break;
    int16_t by = y + i * lineH + (font ? (lineH - 3) : 1);
    c.setCursor(x, by);
    c.print(_lines[li]);
  }
  // 滚动条
  if (total > _visible) {
    int16_t barX = x + w - 3;
    c.drawRect(barX, y, 3, h, 1);
    int32_t thumbH = (int32_t)h * _visible / total;
    if (thumbH < 6) thumbH = 6;
    int16_t maxTop = total - _visible;
    int16_t ty = y + (int16_t)((int32_t)(h - thumbH) * _top / maxTop);
    c.fillRect(barX, ty, 3, (int16_t)thumbH, 1);
  }
}
