#include "apps.h"
#include "ui.h"
#include "config.h"
#include "totp.h"
#include "store.h"
#include <time.h>
#include <stdio.h>

enum AuthPhase : uint8_t { PH_SET, PH_CONFIRM, PH_ENTER, PH_VIEW };

struct AuthState {
  AuthPhase phase = PH_ENTER;
  String pin;
  String first;
  String input;
  String msg;
  int idx = 0;
  uint64_t lastCounter = ~0ULL;
  int lastSeg = -1;
};

static void authResetView(AuthState* s) {
  s->lastCounter = ~0ULL;
  s->lastSeg = -1;
}

static void authEnterView(AuthState* s) {
  totpLoadFromSD();
  s->phase = PH_VIEW;
  s->input = "";
  s->msg = "";
  s->idx = 0;
  authResetView(s);
}

static void* authCreate() {
  AuthState* s = new AuthState();
  s->pin = authPinGet();
  if (s->pin.length() == PIN_LEN) {
    s->phase = PH_ENTER;
    s->msg = "Enter PIN";
  } else {
    s->phase = PH_SET;
    s->msg = "Set a 4-digit PIN";
  }
  return s;
}

static void authDestroy(void* p) { delete (AuthState*)p; }

static void authSubmit(AuthState* s) {
  if (s->input.length() != PIN_LEN) return;
  if (s->phase == PH_SET) {
    s->first = s->input;
    s->input = "";
    s->phase = PH_CONFIRM;
    s->msg = "Confirm PIN";
  } else if (s->phase == PH_CONFIRM) {
    if (s->input == s->first) {
      authPinSet(s->input);
      s->pin = s->input;
      authEnterView(s);
    } else {
      s->first = "";
      s->input = "";
      s->phase = PH_SET;
      s->msg = "Mismatch! Set PIN again";
    }
  } else if (s->phase == PH_ENTER) {
    if (s->input == s->pin) {
      authEnterView(s);
    } else {
      s->input = "";
      s->msg = "Wrong PIN, try again";
    }
  }
}

static int authPinKeyAt(int16_t x, int16_t y) {
  // 3x4 键盘：1..9 / CLR 0 DEL
  const int x0 = 27, y0 = 104, w = 46, h = 21, gx = 4, gy = 2;
  for (int r = 0; r < 4; r++) {
    for (int c = 0; c < 3; c++) {
      int kx = x0 + c * (w + gx), ky = y0 + r * (h + gy);
      if (x >= kx && x < kx + w && y >= ky && y < ky + h) return r * 3 + c;
    }
  }
  return -1;
}

static void authDrawPin(AuthState* s, Canvas& c) {
  c.fillScreen(0);
  uiTitle(c, "Authenticator");
  const char* sub = (s->phase == PH_SET) ? "Create PIN" :
                    (s->phase == PH_CONFIRM) ? "Confirm PIN" : "Unlock";
  uiCenter(c, SCR_W / 2, 54, sub, &FreeSans9pt7b);

  // 4 个密码格
  const int bw = 22, bh = 24, gap = 8;
  int x0 = (SCR_W - (PIN_LEN * bw + (PIN_LEN - 1) * gap)) / 2;
  for (int i = 0; i < PIN_LEN; i++) {
    int x = x0 + i * (bw + gap);
    c.fillRect(x, 60, bw, bh, 0);
    c.drawRect(x, 60, bw, bh, 1);
    if (i < (int)s->input.length()) {
      c.fillCircle(x + bw / 2, 60 + bh / 2, 4, 1);
    }
  }
  uiCenter(c, SCR_W / 2, 96, s->msg.c_str(), nullptr, 1);

  // 键盘
  const int kx0 = 27, ky0 = 104, kw = 46, kh = 21, gx = 4, gy = 2;
  const char* labels[12] = {"1","2","3","4","5","6","7","8","9","CLR","0","DEL"};
  for (int i = 0; i < 12; i++) {
    int r = i / 3, col = i % 3;
    int x = kx0 + col * (kw + gx), y = ky0 + r * (kh + gy);
    c.drawRoundRect(x, y, kw, kh, 3, 1);
    bool digit = !(i == 9 || i == 11);
    c.setFont((const GFXfont*)nullptr);
    c.setTextSize(digit ? 2 : 1);
    c.setTextColor(1);
    int tw = (int)strlen(labels[i]) * (digit ? 12 : 6);
    c.setCursor(x + (kw - tw) / 2, y + (kh - (digit ? 14 : 8)) / 2);
    c.print(labels[i]);
  }
}

static int totpSegFor(const TotpItem* it, time_t now) {
  int period = it->period ? it->period : 30;
  int rem = period - (int)(now % period);
  int seg = (rem + (period / 3) - 1) / (period / 3);
  if (seg > 3) seg = 3;
  if (seg < 1) seg = 1;
  return seg;
}

static void authDrawView(AuthState* s, Canvas& c) {
  c.fillScreen(0);
  uiTitle(c, "Authenticator");
  int n = totpCount();
  if (n == 0) {
    uiCenter(c, SCR_W / 2, 96, "No tokens", &FreeSans12pt7b);
    uiCenter(c, SCR_W / 2, 120, "Put tokens in /sdcard/totp.txt", &FreeSans9pt7b);
    return;
  }
  if (s->idx >= n) s->idx = 0;
  const TotpItem* it = totpAt(s->idx);
  time_t now = time(nullptr);
  uint64_t counter = (uint64_t)now / (it->period ? it->period : 30);

  uint8_t key[64];
  int klen = base32Decode(it->secret.c_str(), key, sizeof(key));
  bool keyOk = (klen > 0);
  uint32_t code = keyOk ? totpGenerate(key, klen, counter, it->digits ? it->digits : 6) : 0;

  // 账号名过长则截断
  String issuer = uiEllipsize(c, it->issuer, 170, &FreeSans9pt7b);
  uiText(c, 6, 50, issuer.c_str(), &FreeSans9pt7b);

  char idxBuf[16];
  snprintf(idxBuf, sizeof(idxBuf), "%d/%d", s->idx + 1, n);
  int16_t iw = uiTextW(c, idxBuf, &FreeSans9pt7b);
  uiText(c, SCR_W - 6 - iw, 50, idxBuf, &FreeSans9pt7b);

  char codeBuf[16];
  if (keyOk) {
    snprintf(codeBuf, sizeof(codeBuf), "%0*lu", (int)(it->digits ? it->digits : 6),
             (unsigned long)code);
  } else {
    snprintf(codeBuf, sizeof(codeBuf), "--");
  }
  uiCenter(c, SCR_W / 2, 106, codeBuf, &FreeSansBold24pt7b);

  // 倒计时条：3 段
  const int barW = 138, barH = 8, barX = (SCR_W - barW) / 2, barY = 118;
  int seg = totpSegFor(it, now);
  int gap = 3;
  int bw = (barW - gap * 2) / 3;
  for (int i = 0; i < 3; i++) {
    int x = barX + i * (bw + gap);
    if (i < seg) c.fillRect(x, barY, bw, barH, 1);
    else c.drawRect(x, barY, bw, barH, 1);
  }

  uiCenter(c, SCR_W / 2, 160, "tap / swipe: next token", &FreeSans9pt7b);
  uiCenter(c, SCR_W / 2, 182, "BOOT: next  2xBOOT: exit", nullptr, 1);
}

static void authDraw(void* p, Canvas& c) {
  AuthState* s = (AuthState*)p;
  if (s->phase == PH_VIEW) authDrawView(s, c);
  else authDrawPin(s, c);
}

static bool authEvent(void* p, const Event& e) {
  AuthState* s = (AuthState*)p;
  if (s->phase != PH_VIEW) {
    if (e.type == Event::KEY2) {          // PWR 短按 = 删除一位
      if (s->input.length() > 0) {
        s->input.remove(s->input.length() - 1);
        return true;
      }
      return false;
    }
    if (e.type == Event::TAP) {
      int k = authPinKeyAt(e.x, e.y);
      if (k < 0) return false;
      if (k == 9) {                       // CLR
        s->input = "";
        return true;
      }
      if (k == 11) {                      // DEL
        if (s->input.length() > 0) s->input.remove(s->input.length() - 1);
        return true;
      }
      const char* labels[12] = {"1","2","3","4","5","6","7","8","9","CLR","0","DEL"};
      if (s->input.length() < PIN_LEN) {
        s->input += labels[k];
        if (s->input.length() == PIN_LEN) authSubmit(s);
        return true;
      }
    }
    return false;
  }

  // VIEW
  if (e.type == Event::KEY || e.type == Event::KEY2) {
    int n = totpCount();
    if (n > 0) {
      int delta = (e.type == Event::KEY) ? 1 : n - 1;
      s->idx = (s->idx + delta) % n;
      authResetView(s);
      return true;
    }
    return false;
  }
  if (e.type == Event::TAP) {
    int n = totpCount();
    if (n > 0) s->idx = (s->idx + 1) % n;
    authResetView(s);
    return true;
  }
  if (e.type == Event::SWIPE) {
    int n = totpCount();
    if (n > 0) {
      if (e.dx < 0) s->idx = (s->idx + 1) % n;
      else if (e.dx > 0) s->idx = (s->idx + n - 1) % n;
    }
    authResetView(s);
    return true;
  }
  if (e.type == Event::TICK) {
    int n = totpCount();
    if (n == 0) return false;
    const TotpItem* it = totpAt(s->idx >= n ? 0 : s->idx);
    time_t now = time(nullptr);
    int period = it->period ? it->period : 30;
    uint64_t counter = (uint64_t)now / period;
    int seg = totpSegFor(it, now);
    if (counter == s->lastCounter && seg == s->lastSeg) return false;
    s->lastCounter = counter;
    s->lastSeg = seg;
    return true;
  }
  return false;
}

const App authApp = {
  "auth", authCreate, authDestroy, nullptr, nullptr,
  authDraw, authEvent, 250
};
