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
    s->msg = "输入 PIN 解锁";
  } else {
    s->phase = PH_SET;
    s->msg = "请设置 4 位 PIN";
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
    s->msg = "再次输入确认";
  } else if (s->phase == PH_CONFIRM) {
    if (s->input == s->first) {
      authPinSet(s->input);
      s->pin = s->input;
      authEnterView(s);
    } else {
      s->first = "";
      s->input = "";
      s->phase = PH_SET;
      s->msg = "两次不一致，请重新设置";
    }
  } else if (s->phase == PH_ENTER) {
    if (s->input == s->pin) {
      authEnterView(s);
    } else {
      s->input = "";
      s->msg = "PIN 错误，请重试";
    }
  }
}

static const int PK_X0 = 27, PK_Y0 = 100, PK_W = 46, PK_H = 20, PK_GX = 4, PK_GY = 2;

static int authPinKeyAt(int16_t x, int16_t y) {
  // 3x4 键盘：1..9 / CLR 0 DEL
  for (int r = 0; r < 4; r++) {
    for (int c = 0; c < 3; c++) {
      int kx = PK_X0 + c * (PK_W + PK_GX), ky = PK_Y0 + r * (PK_H + PK_GY);
      if (x >= kx && x < kx + PK_W && y >= ky && y < ky + PK_H) return r * 3 + c;
    }
  }
  return -1;
}

static void authDrawPin(AuthState* s, Canvas& c) {
  c.fillScreen(0);
  const char* sub = (s->phase == PH_SET) ? "设置解锁密码" :
                    (s->phase == PH_CONFIRM) ? "确认解锁密码" : "身份验证器";
  txtCenter(c, SCR_W / 2, 36, sub, TF_BODY);

  // 4 个密码格
  const int bw = 24, bh = 26, gap = 10;
  int x0 = (SCR_W - (PIN_LEN * bw + (PIN_LEN - 1) * gap)) / 2;
  for (int i = 0; i < PIN_LEN; i++) {
    int x = x0 + i * (bw + gap);
    c.drawRoundRect(x, 46, bw, bh, 4, 1);
    if (i < (int)s->input.length()) {
      c.fillCircle(x + bw / 2, 46 + bh / 2, 4, 1);
    }
  }
  String m = txtEllipsize(c, s->msg, 190, TF_SMALL);
  txtCenter(c, SCR_W / 2, 92, m.c_str(), TF_SMALL);

  // 键盘
  const char* labels[12] = {"1","2","3","4","5","6","7","8","9","CLR","0","DEL"};
  for (int i = 0; i < 12; i++) {
    int r = i / 3, col = i % 3;
    int x = PK_X0 + col * (PK_W + PK_GX), y = PK_Y0 + r * (PK_H + PK_GY);
    bool digit = !(i == 9 || i == 11);
    if (digit) {
      c.fillRoundRect(x, y, PK_W, PK_H, 4, 1);
      txtCenter(c, x + PK_W / 2, y + 15, labels[i], TF_BODY, 0);
    } else {
      c.drawRoundRect(x, y, PK_W, PK_H, 4, 1);
      txtCenter(c, x + PK_W / 2, y + 14, labels[i], TF_SMALL);
    }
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
  int n = totpCount();
  if (n == 0) {
    txtCenter(c, SCR_W / 2, 84, "暂无令牌", TF_MID);
    txtCenter(c, SCR_W / 2, 112, "在 /totp.txt 写入令牌", TF_SMALL);
    txtCenter(c, SCR_W / 2, 130, "格式见 README", TF_SMALL);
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
  String issuer = txtEllipsize(c, it->issuer, 156, TF_BODY);
  txtDraw(c, 6, 36, issuer.c_str(), TF_BODY);

  char idxBuf[16];
  snprintf(idxBuf, sizeof(idxBuf), "%d/%d", s->idx + 1, n);
  txtRight(c, SCR_W - 6, 34, idxBuf, TF_SMALL);

  char codeBuf[16];
  if (keyOk) {
    snprintf(codeBuf, sizeof(codeBuf), "%0*lu", (int)(it->digits ? it->digits : 6),
             (unsigned long)code);
  } else {
    snprintf(codeBuf, sizeof(codeBuf), "--");
  }
  txtCenter(c, SCR_W / 2, 96, codeBuf, TF_HUGE);

  // 倒计时条：3 段
  const int barW = 138, barH = 8, barX = (SCR_W - barW) / 2, barY = 110;
  int seg = totpSegFor(it, now);
  int gap = 3;
  int bw = (barW - gap * 2) / 3;
  for (int i = 0; i < 3; i++) {
    int x = barX + i * (bw + gap);
    if (i < seg) c.fillRoundRect(x, barY, bw, barH, 2, 1);
    else c.drawRoundRect(x, barY, bw, barH, 2, 1);
  }

  txtCenter(c, SCR_W / 2, 158, "点按 / 左右滑动切换令牌", TF_SMALL);
  txtCenter(c, SCR_W / 2, 182, "BOOT 下一个   2xBOOT 返回", TF_SMALL);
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
