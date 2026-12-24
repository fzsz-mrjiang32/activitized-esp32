#include "apps.h"
#include "config.h"
#include "totp.h"
#include <time.h>
#include <stdio.h>
#include <Fonts/FreeSans9pt7b.h>
#include <Fonts/FreeSans12pt7b.h>
#include <Fonts/FreeSansBold18pt7b.h>
#include <Fonts/FreeSansBold24pt7b.h>

extern AppManager mgr;

static void textCentered(Canvas& c, const char* s, const GFXfont* f,
                         int16_t cx, int16_t yBase) {
  int16_t x1, y1; uint16_t w, h;
  c.setFont(f);
  c.getTextBounds(s, 0, 0, &x1, &y1, &w, &h);
  c.setCursor(cx - w / 2 - x1, yBase);
  c.print(s);
}

// ------------------------------------------------------------------ Launcher
static void launcherDraw(void*, Canvas& c) {
  c.fillScreen(0);
  c.setTextColor(1);
  c.setFont(&FreeSans12pt7b);
  c.setCursor(8, 24);
  c.print("APPS");

  c.drawRect(8, 38, 184, 58, 1);
  textCentered(c, "TOTP",  &FreeSansBold18pt7b, 100, 74);

  c.drawRect(8, 106, 184, 58, 1);
  textCentered(c, "CLOCK", &FreeSansBold18pt7b, 100, 142);

  c.setFont(&FreeSans9pt7b);
  c.setCursor(8, 192);
  c.print("tap a row");
}

static bool launcherEvent(void*, const Event& e) {
  if (e.type == Event::TAP) {
    if (e.y >= 38 && e.y < 96)  { mgr.push(&totpApp);  return true; }
    if (e.y >= 106 && e.y < 164) { mgr.push(&clockApp); return true; }
  }
  return false;
}

const App launcherApp = {
  "launcher", nullptr, nullptr, nullptr, nullptr,
  launcherDraw, launcherEvent, 0
};

// --------------------------------------------------------------------- TOTP
struct TotpAcc { const char* issuer; const char* secret; };
static const TotpAcc kAccs[] = {
  {"DEMO-A", "JBSWY3DPEHPK3PXP"},   // 示例密钥，换成你自己的
  {"DEMO-B", "GEZDGNBVGY3TQOJQ"},
};
static const int kAccCount = sizeof(kAccs) / sizeof(kAccs[0]);

struct TotpState { int idx = 0; };

static void* totpCreate() { return new TotpState(); }
static void  totpDestroy(void* s) { delete (TotpState*)s; }

static bool totpEvent(void* s, const Event& e) {
  TotpState* st = (TotpState*)s;
  if (e.type == Event::TAP) {
    st->idx = (st->idx + 1) % kAccCount;   // 点一下换下一个账号
    return true;
  }
  return e.type == Event::TICK;            // 每秒重画，diff 会挡掉没变的部分
}

static void totpDraw(void* s, Canvas& c) {
  TotpState* st = (TotpState*)s;
  const TotpAcc& a = kAccs[st->idx];

  time_t now = time(nullptr);
  uint64_t counter = (uint64_t)now / 30;
  int rem = 30 - (int)(now % 30);

  uint8_t key[32];
  int klen = base32Decode(a.secret, key, sizeof(key));
  uint32_t code = totpGenerate(key, klen, counter, 6);

  c.fillScreen(0);
  c.setTextColor(1);

  // 账号名 + 序号
  c.setFont(&FreeSans9pt7b);
  c.setCursor(6, 18);
  c.print(a.issuer);
  char idxBuf[8];
  snprintf(idxBuf, sizeof(idxBuf), "%d/%d", st->idx + 1, kAccCount);
  int16_t x1, y1; uint16_t w, h;
  c.getTextBounds(idxBuf, 0, 0, &x1, &y1, &w, &h);
  c.setCursor(SCR_W - 6 - w - x1, 18);
  c.print(idxBuf);

  // 6 位大数字
  char codeBuf[8];
  snprintf(codeBuf, sizeof(codeBuf), "%06lu", (unsigned long)code);
  textCentered(c, codeBuf, &FreeSansBold24pt7b, SCR_W / 2, 122);

  // 提示
  c.setFont(&FreeSans9pt7b);
  c.setCursor(6, 158);
  c.print("tap: next");

  // 底部倒计时条，按 5 秒分段（避免每秒都刷屏）
  int seg = (rem + 4) / 5;
  if (seg > 6) seg = 6;
  if (seg < 1) seg = 1;
  c.fillRect(0, SCR_H - 12, seg * SCR_W / 6, 8, 1);
}

const App totpApp = {
  "totp", totpCreate, totpDestroy, nullptr, nullptr,
  totpDraw, totpEvent, 1000
};

// -------------------------------------------------------------------- Clock
static void clockDraw(void*, Canvas& c) {
  time_t now = time(nullptr);
  struct tm t;
  localtime_r(&now, &t);

  char hm[12], date[24];
  snprintf(hm, sizeof(hm), "%02d:%02d:%02d", t.tm_hour, t.tm_min, t.tm_sec);
  snprintf(date, sizeof(date), "%04d-%02d-%02d", t.tm_year + 1900, t.tm_mon + 1, t.tm_mday);

  c.fillScreen(0);
  c.setTextColor(1);
  textCentered(c, hm, &FreeSansBold18pt7b, SCR_W / 2, 108);
  textCentered(c, date, &FreeSans9pt7b, SCR_W / 2, 148);
}

static bool clockEvent(void*, const Event& e) {
  return e.type == Event::TICK;
}

const App clockApp = {
  "clock", nullptr, nullptr, nullptr, nullptr,
  clockDraw, clockEvent, 1000
};
