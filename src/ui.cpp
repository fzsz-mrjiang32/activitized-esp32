#include "ui.h"
#include "config.h"
#include "net.h"
#include "power.h"
#include "app.h"
#include "cnfont.h"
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
    {"auth",      "身份验证器"},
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
    int bx = x + i * 3;
    int by = baseY - bh;
    if (i < lv) c.fillRect(bx, by, 2, bh, 1);
    else        c.drawRect(bx, by, 2, bh, 1);
  }
  if (lv == 0) {
    // 未连接：斜杠
    c.drawLine(x - 1, baseY, x + 11, baseY - 9, 1);
  }
}

static void drawBatteryStatus(Canvas& c) {
  uint8_t pct = powerBatteryPercent();
  bool chg = powerCharging();
  int16_t x = 151, y = 2, w = 16, h = 9;
  c.drawRect(x, y, w, h, 1);
  c.fillRect(x + w, y + 3, 2, 4, 1);
  int inner = w - 4;
  int fill = inner * (int)pct / 100;
  if (fill > 0) c.fillRect(x + 2, y + 2, fill, h - 4, 1);
  if (chg) {
    // 小闪电（叠在电池内部，颜色根据填充反相）
    uint8_t col = (fill >= inner / 2) ? 0 : 1;
    int16_t bx = x + 8, by = y + 1;
    c.drawLine(bx + 1, by, bx - 2, by + 3, col);
    c.drawLine(bx - 2, by + 3, bx + 1, by + 3, col);
    c.drawLine(bx + 1, by + 3, bx - 1, by + 7, col);
  }
  char ps[8];
  snprintf(ps, sizeof(ps), "%u%%", (unsigned)pct);
  txtRight(c, SCR_W - 4, 11, ps, TF_SMALL);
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
  String nm = txtEllipsize(c, String(appDisplayName(key)), 58, TF_SMALL);
  txtCenter(c, 100, 11, nm.c_str(), TF_SMALL);

  drawWifiBars(c, 135, 11);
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
struct IPen {
  Canvas& c;
  int16_t cx, cy;
  float s;
  uint8_t col;

  int16_t X(float v) const { return (int16_t)lroundf(cx + v * s); }
  int16_t Y(float v) const { return (int16_t)lroundf(cy + v * s); }
  int T(float w) const { int t = (int)lroundf(w * s); return t < 1 ? 1 : t; }

  void dot(float x, float y, float r) {
    int rr = (int)lroundf(r * s);
    if (rr < 1) rr = 1;
    c.fillCircle(X(x), Y(y), rr, col);
  }
  void seg(float x0, float y0, float x1, float y1, float w) {
    int16_t ax = X(x0), ay = Y(y0), bx = X(x1), by = Y(y1);
    int t = T(w);
    if (t <= 1) { c.drawLine(ax, ay, bx, by, col); return; }
    float dx = (float)(bx - ax), dy = (float)(by - ay);
    float len = sqrtf(dx * dx + dy * dy);
    if (len < 0.5f) { c.fillCircle(ax, ay, t / 2 > 0 ? t / 2 : 1, col); return; }
    float nx = -dy / len, ny = dx / len;
    int lo = -(t - 1) / 2, hi = t + lo;
    for (int o = lo; o < hi; o++) {
      c.drawLine((int16_t)lroundf(ax + nx * o), (int16_t)lroundf(ay + ny * o),
                 (int16_t)lroundf(bx + nx * o), (int16_t)lroundf(by + ny * o), col);
    }
  }
  void ring(float x, float y, float r, float w) {
    int t = T(w);
    float rp = r * s;
    for (int i = 0; i < t; i++) {
      float rr = rp - (t - 1) * 0.5f + i;
      if (rr < 1) rr = 1;
      c.drawCircle(X(x), Y(y), (int16_t)lroundf(rr), col);
    }
  }
  void rect(float x, float y, float w, float h, bool fill, float sw) {
    if (fill) {
      c.fillRect(X(x), Y(y), (int16_t)lroundf(w * s), (int16_t)lroundf(h * s), col);
    } else {
      seg(x, y, x + w, y, sw);
      seg(x + w, y, x + w, y + h, sw);
      seg(x + w, y + h, x, y + h, sw);
      seg(x, y + h, x, y, sw);
    }
  }
  void arc(float x, float y, float r, float a0, float a1, float w) {
    int steps = (int)(fabsf(a1 - a0) * r * 3.0f) + 4;
    if (steps < 6) steps = 6;
    float px = x + r * cosf(a0), py = y + r * sinf(a0);
    for (int i = 1; i <= steps; i++) {
      float a = a0 + (a1 - a0) * (float)i / (float)steps;
      float qx = x + r * cosf(a), qy = y + r * sinf(a);
      seg(px, py, qx, qy, w);
      px = qx; py = qy;
    }
  }
  void arrow(float tipX, float tipY, float ang, float len, float w) {
    float spread = 0.55f;
    float bx = tipX - len * cosf(ang), by = tipY - len * sinf(ang);
    seg(tipX, tipY, tipX - len * cosf(ang - spread), tipY - len * sinf(ang - spread), w);
    seg(tipX, tipY, tipX - len * cosf(ang + spread), tipY - len * sinf(ang + spread), w);
    (void)bx; (void)by;
  }
};

void uiIcon(Canvas& c, uint8_t kind, int16_t cx, int16_t cy, int16_t r, uint8_t color) {
  IPen p{c, cx, cy, (float)r / 12.0f, color};
  switch (kind) {
    case IC_AUTH: {   // 盾牌 + 钥匙孔
      const float pts[][2] = {{0,-11},{9,-8},{9,0},{7,6},{0,11},{-7,6},{-9,0},{-9,-8}};
      for (int i = 0; i < 8; i++) {
        int j = (i + 1) % 8;
        p.seg(pts[i][0], pts[i][1], pts[j][0], pts[j][1], 1.6f);
      }
      p.dot(0, 0, 2.2f);
      p.seg(0, 2, 0, 6.5f, 1.6f);
      break;
    }
    case IC_CLOCK:
      p.ring(0, 0, 9.5f, 1.6f);
      p.dot(0, 0, 1.4f);
      p.seg(0, -6.5f, 0, 0, 1.6f);
      p.seg(0, 0, 4.5f, 2.5f, 1.6f);
      break;
    case IC_FILES: {  // 文件夹
      const float pts[][2] = {{-10,-7},{-3,-7},{-1,-4.5f},{10,-4.5f},{10,8},{-10,8}};
      for (int i = 0; i < 5; i++) p.seg(pts[i][0], pts[i][1], pts[i+1][0], pts[i+1][1], 1.6f);
      p.seg(-10, 8, -10, -7, 1.6f);
      break;
    }
    case IC_MUSIC:
      p.dot(-5.5f, 6.5f, 2.8f);
      p.dot(4.5f, 4.5f, 2.8f);
      p.seg(-2.8f, 6.5f, -2.8f, -8.5f, 1.5f);
      p.seg(7.2f, 4.5f, 7.2f, -10.0f, 1.5f);
      p.seg(-2.8f, -8.5f, 7.2f, -10.0f, 1.8f);
      p.seg(-2.8f, -4.5f, 7.2f, -6.0f, 1.4f);
      break;
    case IC_WIFI:
      p.dot(0, 8, 2.0f);
      p.arc(0, 8, 6.5f, -2.35f, -0.79f, 1.7f);
      p.arc(0, 8, 11.5f, -2.35f, -0.79f, 1.7f);
      break;
    case IC_WEATHER: { // 太阳 + 云
      p.ring(4.5f, -5.5f, 3.4f, 1.5f);
      for (int i = 0; i < 6; i++) {
        float a = i * 3.14159f / 3.0f;
        p.seg(4.5f + cosf(a) * 5.2f, -5.5f + sinf(a) * 5.2f,
              4.5f + cosf(a) * 7.2f, -5.5f + sinf(a) * 7.2f, 1.4f);
      }
      p.dot(-3.5f, 5.0f, 3.8f);
      p.dot(1.5f, 2.0f, 5.0f);
      p.dot(6.5f, 5.0f, 3.6f);
      p.rect(-4.5f, 4.5f, 12.5f, 4.5f, true, 1);
      break;
    }
    case IC_SYNC: {
      p.arc(0, 0, 9, 3.35f, 5.90f, 1.7f);
      float ex = 9 * cosf(5.90f), ey = 9 * sinf(5.90f);
      p.arrow(ex, ey, 5.90f + 1.57f, 4.0f, 1.7f);
      p.arc(0, 0, 9, 0.20f, 2.75f, 1.7f);
      ex = 9 * cosf(2.75f); ey = 9 * sinf(2.75f);
      p.arrow(ex, ey, 2.75f + 1.57f, 4.0f, 1.7f);
      break;
    }
    case IC_READER: { // 打开的书
      p.seg(0, -7, 0, 8, 1.5f);
      p.seg(-10, -6, 0, -8, 1.5f);
      p.seg(-10, -6, -10, 7, 1.5f);
      p.seg(-10, 7, 0, 8, 1.5f);
      p.seg(10, -6, 0, -8, 1.5f);
      p.seg(10, -6, 10, 7, 1.5f);
      p.seg(10, 7, 0, 8, 1.5f);
      p.seg(-7, -2.5f, -2.5f, -3.2f, 1.2f);
      p.seg(-7, 1.5f, -2.5f, 0.8f, 1.2f);
      p.seg(3, -3.2f, 7, -2.5f, 1.2f);
      p.seg(3, 0.8f, 7, 1.5f, 1.2f);
      break;
    }
    case IC_NOTES:
      p.seg(-10, -7, -2, -7, 1.6f);
      p.seg(-10, -2.5f, -2, -2.5f, 1.6f);
      p.seg(-10, 2, -4, 2, 1.6f);
      p.seg(-0.5f, 8.5f, 8.5f, -0.5f, 2.2f);
      p.seg(-2.5f, 10.5f, -0.5f, 8.5f, 1.4f);
      p.dot(9.5f, -1.5f, 1.3f);
      break;
    case IC_CALC:
      p.rect(-8, -10, 16, 20, false, 1.6f);
      p.rect(-5, -7.5f, 10, 3.5f, true, 1);
      for (int r = 0; r < 2; r++)
        for (int cc = 0; cc < 3; cc++)
          p.dot(-5 + cc * 5, -0.5f + r * 5, 1.4f);
      break;
    case IC_STOPWATCH:
      p.ring(0, 2, 8.5f, 1.6f);
      p.seg(-3, -10, 3, -10, 1.8f);
      p.seg(0, -9.5f, 0, -6.5f, 1.6f);
      p.seg(8, -5.5f, 10, -3.5f, 1.6f);
      p.seg(0, 2, 4, -2, 1.6f);
      p.dot(0, 2, 1.3f);
      break;
    case IC_BATTERY:
      p.rect(-10, -5, 17, 10, false, 1.6f);
      p.dot(8.5f, 0, 1.8f);
      p.seg(-7, -2.5f, -7, 2.5f, 1.5f);
      p.seg(-3, -2.5f, -3, 2.5f, 1.5f);
      p.seg(1, -2.5f, 1, 2.5f, 1.5f);
      break;
    case IC_SETTINGS:
      p.ring(0, 0, 4.6f, 1.8f);
      for (int i = 0; i < 8; i++) {
        float a = i * 3.14159265f / 4.0f;
        p.seg(cosf(a) * 6.2f, sinf(a) * 6.2f, cosf(a) * 10.0f, sinf(a) * 10.0f, 2.2f);
      }
      p.dot(0, 0, 1.7f);
      break;
    case IC_ABOUT:
      p.ring(0, 0, 10, 1.6f);
      p.dot(0, -5, 1.8f);
      p.seg(0, -1.5f, 0, 6, 2.0f);
      break;
    case IC_POWER:
      p.arc(0, 1, 9, -0.95f, 4.09f, 1.8f);
      p.seg(0, -9, 0, -1, 1.8f);
      break;
    default:
      p.rect(-9, -9, 18, 18, false, 1.6f);
      break;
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
