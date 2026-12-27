#include "apps.h"
#include "ui.h"
#include "config.h"
#include "totp.h"
#include "store.h"
#include "component.h"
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
  Button* keys[12] = {nullptr};
  ComponentPanel panel;
};

static void authSubmit(AuthState* s);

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

// 大尺寸 PIN 键盘（62x24，ComponentPanel 统一焦点/触摸）
static const int PK_X0 = 3, PK_Y0 = 88, PK_W = 62, PK_H = 24, PK_G = 4;
COMPONENT_ASSERT_TOUCHABLE(PK_W, PK_H);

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
  static const char* labels[12] = {"1","2","3","4","5","6","7","8","9","CLR","0","DEL"};
  for (int i = 0; i < 12; i++) {
    int r = i / 3, col = i % 3;
    CBox b(PK_X0 + col * (PK_W + PK_G), PK_Y0 + r * (PK_H + PK_G), PK_W, PK_H);
    bool digit = !(i == 9 || i == 11);
    s->keys[i] = new Button(b, labels[i], [s, i]() {
      if (s->phase == PH_VIEW) return;
      if (i == 9) {                       // CLR
        s->input = "";
      } else if (i == 11) {               // DEL
        if (s->input.length() > 0) s->input.remove(s->input.length() - 1);
      } else if (s->input.length() < PIN_LEN) {
        static const char* d[12] = {"1","2","3","4","5","6","7","8","9","CLR","0","DEL"};
        s->input += d[i];
        if (s->input.length() == PIN_LEN) authSubmit(s);
      }
    }, (uint8_t)i, false, digit ? TF_BODY : TF_SMALL, Button::ALIGN_CENTER);
    if (s->keys[i]) s->panel.add(s->keys[i]);
  }
  s->panel.focus(0);
  return s;
}

static void authDestroy(void* p) {
  AuthState* s = (AuthState*)p;
  for (int i = 0; i < 12; i++) delete s->keys[i];
  delete s;
}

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

static void authDrawPin(AuthState* s, Canvas& c) {
  c.fillScreen(0);
  const char* sub = (s->phase == PH_SET) ? "设置解锁密码" :
                    (s->phase == PH_CONFIRM) ? "确认解锁密码" : "身份验证器";
  txtCenter(c, SCR_W / 2, 31, sub, TF_BODY);

  // 4 个密码格
  const int bw = 28, bh = 24, gap = 8;
  int x0 = (SCR_W - (PIN_LEN * bw + (PIN_LEN - 1) * gap)) / 2;
  for (int i = 0; i < PIN_LEN; i++) {
    int x = x0 + i * (bw + gap);
    c.drawRoundRect(x, 38, bw, bh, 5, 1);
    if (i < (int)s->input.length()) {
      c.fillCircle(x + bw / 2, 38 + bh / 2, 4, 1);
    }
  }
  String m = txtEllipsize(c, s->msg, 190, TF_SMALL);
  txtCenter(c, SCR_W / 2, 80, m.c_str(), TF_SMALL);

  s->panel.draw(c);
  txtCenter(c, SCR_W / 2, 197, "点按数字  PWR双击确定", TF_SMALL);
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
    // 触摸点按直接输入；BOOT=上一键，PWR=下一键，PWR 双击=确定
    return s->panel.handle(e);
  }

  // VIEW
  if (e.type == Event::KEY || e.type == Event::KEY2) {
    int n = totpCount();
    if (n > 0) {
      int delta = (e.type == Event::KEY) ? n - 1 : 1;   // BOOT 上一个 / PWR 下一个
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
