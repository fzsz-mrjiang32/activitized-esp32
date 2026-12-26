#include "keyboard.h"
#include "ui.h"
#include <string.h>
#include <stdlib.h>

static const char* kRowLow[3] = {"qwertyuiop", "asdfghjkl", "zxcvbnm"};
static const char* kRowUp[3]  = {"QWERTYUIOP", "ASDFGHJKL", "ZXCVBNM"};
static const char* kRowNum[3] = {"1234567890", "!@#$%^&*()", "-_=+[]{}:;"};
static const char* kRowSym[3] = {"~!@#$%^&*(", ")-_=+[]{}", ";:'\"<>/?\\|"};

void SoftKeyboard::open(const char* title, const char* initial, uint8_t maxLen, bool masked) {
  _open = true;
  _masked = masked;
  _maxLen = maxLen > 60 ? 60 : maxLen;
  _mode = M_LOW;
  _sel = 0;
  snprintf(_title, sizeof(_title), "%s", title ? title : "");
  setText(initial ? initial : "");
}

void SoftKeyboard::setText(const char* s) {
  _len = 0;
  if (s) {
    for (const char* p = s; *p && _len < _maxLen; p++) _buf[_len++] = *p;
  }
  _buf[_len] = 0;
}

int SoftKeyboard::buildKeys(Key* keys, int max) const {
  int n = 0;
  auto add = [&](int x, int y, int w, int h, const char* label, uint8_t act, char ch) {
    if (n >= max) return;
    Key& k = keys[n++];
    k.x = x; k.y = y; k.w = w; k.h = h;
    snprintf(k.label, sizeof(k.label), "%s", label);
    k.action = act;
    k.ch = ch;
  };
  const int y0 = 54, rh = 34, step = 35;

  if (_mode == M_LOW || _mode == M_UP) {
    const char** rows = (_mode == M_LOW) ? kRowLow : kRowUp;
    // 行 0：10 键铺满
    for (int i = 0; i < 10; i++) {
      char s[2] = {rows[0][i], 0};
      add(i * 20, y0, 20, rh, s, K_CHAR, rows[0][i]);
    }
    // 行 1：9 键居中
    for (int i = 0; i < 9; i++) {
      char s[2] = {rows[1][i], 0};
      add(10 + i * 20, y0 + step, 20, rh, s, K_CHAR, rows[1][i]);
    }
    // 行 2：SHIFT + 7 字母 + DEL
    add(0, y0 + 2 * step, 30, rh, "SH", K_SHIFT, 0);
    for (int i = 0; i < 7; i++) {
      char s[2] = {rows[2][i], 0};
      add(31 + i * 20, y0 + 2 * step, 20, rh, s, K_CHAR, rows[2][i]);
    }
    add(172, y0 + 2 * step, 28, rh, "DEL", K_DEL, 0);
    // 行 3：123 / SPACE / OK
    add(0, y0 + 3 * step, 38, rh, "123", K_MODE, 0);
    add(40, y0 + 3 * step, 120, rh, "SPACE", K_SPACE, ' ');
    add(162, y0 + 3 * step, 38, rh, "OK", K_OK, 0);
  } else {
    const char** rows = (_mode == M_NUM) ? kRowNum : kRowSym;
    for (int r = 0; r < 3; r++) {
      for (int i = 0; i < 10; i++) {
        char ch = rows[r][i];
        if (!ch) continue;
        char s[2] = {ch, 0};
        add(i * 20, y0 + r * step, 20, rh, s, K_CHAR, ch);
      }
    }
    const char* modeLabel = (_mode == M_NUM) ? "M_SYM" : "ABC";
    add(0, y0 + 3 * step, 38, rh, modeLabel, K_MODE, 0);
    add(40, y0 + 3 * step, 80, rh, "SPACE", K_SPACE, ' ');
    add(122, y0 + 3 * step, 38, rh, "DEL", K_DEL, 0);
    add(162, y0 + 3 * step, 38, rh, "OK", K_OK, 0);
  }
  return n;
}

void SoftKeyboard::focusAction(uint8_t action) {
  Key keys[40];
  int n = buildKeys(keys, 40);
  for (int i = 0; i < n; i++) {
    if (keys[i].action == action) { _sel = i; return; }
  }
}

void SoftKeyboard::setModeSwitch() {
  if (_mode == M_LOW || _mode == M_UP) _mode = M_NUM;
  else if (_mode == M_NUM) _mode = M_SYM;
  else _mode = M_LOW;
}

int SoftKeyboard::activateKey(int idx) {
  Key keys[40];
  int n = buildKeys(keys, 40);
  if (idx < 0 || idx >= n) return 0;
  const Key& k = keys[idx];
  switch (k.action) {
    case K_CHAR:
      if (_len < _maxLen) {
        _buf[_len++] = k.ch;
        _buf[_len] = 0;
        if (_mode == M_UP) _mode = M_LOW;   // 大写单次生效
        return 1;
      }
      return 0;
    case K_SHIFT:
      _mode = (_mode == M_LOW) ? M_UP : M_LOW;
      focusAction(K_SHIFT);
      return 1;
    case K_MODE:
      setModeSwitch();
      focusAction(K_MODE);
      return 1;
    case K_SPACE:
      if (_len < _maxLen) {
        _buf[_len++] = ' ';
        _buf[_len] = 0;
        return 1;
      }
      return 0;
    case K_DEL:
      return handleBackspace();
    case K_OK:
      return 2;
  }
  return 0;
}

int SoftKeyboard::handleConfirm() {
  if (!_open) return 0;
  return activateKey(_sel);
}

int SoftKeyboard::handleBackspace() {
  if (!_open) return 0;
  if (_len > 0) {
    _buf[--_len] = 0;
    return 1;
  }
  return 0;
}

void SoftKeyboard::moveSel(int dx, int dy) {
  Key keys[40];
  int n = buildKeys(keys, 40);
  if (n <= 0) return;
  if (_sel < 0 || _sel >= n) _sel = 0;
  int cx = keys[_sel].x + keys[_sel].w / 2;
  int cy = keys[_sel].y + keys[_sel].h / 2;
  int best = -1;
  long bestScore = 0x7fffffffL;
  for (int i = 0; i < n; i++) {
    if (i == _sel) continue;
    int ox = keys[i].x + keys[i].w / 2;
    int oy = keys[i].y + keys[i].h / 2;
    int ddx = ox - cx, ddy = oy - cy;
    long along, perp;
    if (dx > 0) {
      if (ddx <= 4) continue;
      along = ddx; perp = abs(ddy);
    } else if (dx < 0) {
      if (ddx >= -4) continue;
      along = -ddx; perp = abs(ddy);
    } else if (dy > 0) {
      if (ddy <= 4) continue;
      along = ddy; perp = abs(ddx);
    } else {
      if (ddy >= -4) continue;
      along = -ddy; perp = abs(ddx);
    }
    // 优先同列/同行，垂直偏差重罚
    long score = along + perp * 4L;
    if (score < bestScore) { bestScore = score; best = i; }
  }
  if (best >= 0) _sel = best;
}

int SoftKeyboard::handleTap(int16_t x, int16_t y) {
  if (!_open) return 0;
  int dx = (int)x - SCR_W / 2;
  int dy = (int)y - SCR_H / 2;
  // 画面中央区域 = 确定
  if (abs(dx) <= 30 && abs(dy) <= 30) {
    return handleConfirm();
  }
  int old = _sel;
  if (abs(dx) >= abs(dy)) moveSel(dx > 0 ? 1 : -1, 0);
  else                     moveSel(0, dy > 0 ? 1 : -1);
  return old != _sel ? 1 : 0;
}

int SoftKeyboard::handleSwipe(int16_t dx, int16_t dy) {
  if (!_open) return 0;
  int old = _sel;
  if (abs(dx) >= abs(dy)) moveSel(dx > 0 ? 1 : -1, 0);
  else                     moveSel(0, dy > 0 ? 1 : -1);
  return old != _sel ? 1 : 0;
}

void SoftKeyboard::draw(Canvas& c) const {
  if (!_open) return;

  // 标题
  String t = uiEllipsize(c, String(_title), 192, &FreeSans9pt7b);
  uiText(c, 4, 29, t.c_str(), &FreeSans9pt7b);

  // 输入框
  c.fillRect(4, 33, 192, 17, 0);
  c.drawRect(4, 33, 192, 17, 1);

  String shown;
  if (_masked) {
    for (int i = 0; i < _len; i++) shown += '*';
  } else {
    shown = _buf;
  }
  shown += "_";
  // 输入框放不下时从左侧截掉，保证光标（末尾）可见
  while (shown.length() > 1 && uiTextW(c, shown.c_str(), &FreeSans9pt7b) > 184) {
    shown.remove(0, 1);
  }
  uiText(c, 8, 46, shown.c_str(), &FreeSans9pt7b);

  // 键位
  Key keys[40];
  int n = buildKeys(keys, 40);
  int sel = _sel;
  if (sel < 0 || sel >= n) sel = 0;

  auto drawKey = [&](const Key& k, bool selected) {
    c.setFont((const GFXfont*)nullptr);
    c.setTextColor(1);
    if (selected) {
      c.fillRect(k.x, k.y, k.w, k.h, 1);
      c.drawRoundRect(k.x > 0 ? k.x - 1 : k.x, k.y, k.w + (k.x > 0 ? 1 : 0), k.h, 3, 1);
    } else {
      c.fillRect(k.x, k.y, k.w, k.h, 0);
      c.drawRoundRect(k.x, k.y, k.w, k.h, 3, 1);
    }
    const bool isChar = (k.action == K_CHAR);
    uint8_t size = isChar ? 2 : 1;
    int16_t tw = (int16_t)strlen(k.label) * (size == 2 ? 12 : 6);
    uint8_t tc = selected ? 0 : 1;
    c.setTextSize(size);
    c.setTextColor(tc);
    c.setCursor(k.x + (k.w - tw) / 2, k.y + (k.h - (size == 2 ? 14 : 8)) / 2);
    c.print(k.label);
  };

  for (int i = 0; i < n; i++) {
    drawKey(keys[i], i == sel);
  }
  c.setTextColor(1);
  c.setTextSize(1);
  c.setFont((const GFXfont*)nullptr);
}
