#include "keyboard.h"
#include "ui.h"
#include "cnfont.h"
#include <string.h>
#include <stdlib.h>

static const char* kRowLow[3] = {"qwertyuiop", "asdfghjkl", "zxcvbnm"};
static const char* kRowUp[3]  = {"QWERTYUIOP", "ASDFGHJKL", "ZXCVBNM"};
static const char* kRowNum[3] = {"1234567890", "!@#$%^&*()", "-_=+[]{}:;"};
static const char* kRowSym[3] = {"~!@#$%^&*(", ")-_=+[]{}", ";:'\"<>/?\\|"};

void SoftKeyboard::open(const char* title, const char* initial, uint8_t maxLen, bool masked) {
  _open = true;
  _masked = masked;
  if (maxLen > 190) maxLen = 190;
  _maxLen = maxLen;
  _mode = M_LOW;
  _sel = 0;
  _py[0] = 0;
  _candIdx = 0;
  _candCount = 0;
  _candGrp = 0xFFFF;
  snprintf(_title, sizeof(_title), "%s", title ? title : "");
  setText(initial ? initial : "");
}

void SoftKeyboard::setText(const char* s) {
  _len = 0;
  _buf[0] = 0;
  if (!s) return;
  while (*s && _len < _maxLen) {
    uint32_t cp;
    int k = utf8Next(s, cp);
    if (k <= 0) break;
    if (_len + k > _maxLen) break;
    memcpy(_buf + _len, s, k);
    _len += k;
    s += k;
  }
  _buf[_len] = 0;
}

void SoftKeyboard::appendBytes(const char* s) {
  if (!s) return;
  int n = (int)strlen(s);
  if (_len + n > _maxLen) return;
  memcpy(_buf + _len, s, n);
  _len += n;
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
  const int y0 = 50, rh = 32, step = 33;

  if (_mode == M_LOW || _mode == M_UP || _mode == M_CN) {
    const bool cn = (_mode == M_CN);
    const char** rows = (_mode == M_UP) ? kRowUp : kRowLow;
    for (int i = 0; i < 10; i++) {
      char s[2] = {rows[0][i], 0};
      add(i * 20, y0, 20, rh, s, K_CHAR, rows[0][i]);
    }
    for (int i = 0; i < 9; i++) {
      char s[2] = {rows[1][i], 0};
      add(10 + i * 20, y0 + step, 20, rh, s, K_CHAR, rows[1][i]);
    }
    // 第三行：左功能键 + 7 字母 + DEL
    if (cn) add(0, y0 + 2 * step, 30, rh, "英", K_LANG, 0);
    else    add(0, y0 + 2 * step, 30, rh, "SH", K_SHIFT, 0);
    for (int i = 0; i < 7; i++) {
      char s[2] = {rows[2][i], 0};
      add(31 + i * 20, y0 + 2 * step, 20, rh, s, K_CHAR, rows[2][i]);
    }
    add(172, y0 + 2 * step, 28, rh, "DEL", K_DEL, 0);

    // 第四行：[中/EN] [123] [空格/选字] [DEL] [OK]
    add(2, y0 + 3 * step, 34, rh, cn ? "EN" : "中", K_LANG, 0);
    add(38, y0 + 3 * step, 34, rh, "123", K_MODE, 0);
    add(74, y0 + 3 * step, 54, rh, (cn && _py[0]) ? "选" : "空格", K_SPACE, ' ');
    add(130, y0 + 3 * step, 32, rh, "删", K_DEL, 0);
    add(164, y0 + 3 * step, 34, rh, "OK", K_OK, 0);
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
    const char* modeLabel = (_mode == M_NUM) ? "符号" : "ABC";
    add(2, y0 + 3 * step, 34, rh, "中", K_LANG, 0);
    add(38, y0 + 3 * step, 34, rh, modeLabel, K_MODE, 0);
    add(74, y0 + 3 * step, 54, rh, "空格", K_SPACE, ' ');
    add(130, y0 + 3 * step, 32, rh, "删", K_DEL, 0);
    add(164, y0 + 3 * step, 34, rh, "OK", K_OK, 0);
  }
  return n;
}

void SoftKeyboard::updatePinyin() {
  _candIdx = 0;
  if (!_py[0]) { _candGrp = 0xFFFF; _candCount = 0; return; }
  uint16_t g = pyFindGroup(_py);
  if (g == 0xFFFF) { _candGrp = 0xFFFF; _candCount = 0; return; }
  _candGrp = g;
  _candCount = pyCandidateCount(g);
  if (_candCount < 0) _candCount = 0;
}

int SoftKeyboard::moveCandidate(int d) {
  if (!candidateMode()) return 0;
  if (_candCount <= 0) return 0;
  int n = _candCount;
  _candIdx = (_candIdx + d) % n;
  if (_candIdx < 0) _candIdx += n;
  return 1;
}

int SoftKeyboard::commitCandidate() {
  if (_candGrp == 0xFFFF || _candCount <= 0) {
    flushPinyinAsText();
    return 1;
  }
  char utf[5] = {0};
  pyCandidateUtf8(_candGrp, _candIdx, utf);
  appendBytes(utf);
  _py[0] = 0;
  _candIdx = 0;
  _candCount = 0;
  _candGrp = 0xFFFF;
  return 1;
}

void SoftKeyboard::flushPinyinAsText() {
  if (_py[0]) appendBytes(_py);
  _py[0] = 0;
  _candIdx = 0;
  _candCount = 0;
  _candGrp = 0xFFFF;
}

void SoftKeyboard::focusAction(uint8_t action) {
  Key keys[48];
  int n = buildKeys(keys, 48);
  for (int i = 0; i < n; i++) {
    if (keys[i].action == action) { _sel = i; return; }
  }
}

void SoftKeyboard::setModeSwitch() {
  if (_mode == M_NUM) _mode = M_SYM;
  else if (_mode == M_SYM) _mode = M_LOW;
  else _mode = M_NUM;      // LOW/UP/CN -> NUM
  _py[0] = 0;
  _candCount = 0;
  _candGrp = 0xFFFF;
  _sel = 0;
}

int SoftKeyboard::activateKey(int idx) {
  Key keys[48];
  int n = buildKeys(keys, 48);
  if (idx < 0 || idx >= n) return 0;
  const Key& k = keys[idx];
  switch (k.action) {
    case K_CHAR: {
      if (_mode == M_CN) {
        // 字母加入拼音缓冲
        if ((int)strlen(_py) < 12) {
          size_t l = strlen(_py);
          _py[l] = k.ch;
          _py[l + 1] = 0;
          updatePinyin();
        }
        return 1;
      }
      if (_len < _maxLen) {
        char s[2] = {k.ch, 0};
        appendBytes(s);
        if (_mode == M_UP) { _mode = M_LOW; focusAction(K_SHIFT); }
        return 1;
      }
      return 0;
    }
    case K_SHIFT:
      _mode = (_mode == M_LOW) ? M_UP : M_LOW;
      focusAction(K_SHIFT);
      return 1;
    case K_LANG:
      if (_mode == M_CN) {
        _mode = M_LOW;
        _py[0] = 0;
        updatePinyin();
      } else {
        _mode = M_CN;
      }
      _sel = 0;
      return 1;
    case K_MODE:
      setModeSwitch();
      return 1;
    case K_SPACE:
      if (_mode == M_CN && _py[0]) {
        if (_candCount > 0) commitCandidate();
        else flushPinyinAsText();
        return 1;
      }
      if (_len < _maxLen) { appendBytes(" "); return 1; }
      return 0;
    case K_DEL:
      return handleBackspace();
    case K_OK:
      return 2;
    default:
      return 0;
  }
}

int SoftKeyboard::handleConfirm() {
  if (!_open) return 0;
  if (candidateMode()) {
    if (_candCount > 0) return commitCandidate();
    flushPinyinAsText();
    return 1;
  }
  return activateKey(_sel);
}

int SoftKeyboard::handleBackspace() {
  if (!_open) return 0;
  if (_mode == M_CN && _py[0]) {
    int l = (int)strlen(_py);
    if (l > 0) _py[l - 1] = 0;
    updatePinyin();
    return 1;
  }
  if (_len > 0) {
    int l = (int)_len;
    utf8PopByte(_buf, l);
    _len = (uint8_t)l;
    return 1;
  }
  return 0;
}

void SoftKeyboard::moveSel(int dx, int dy) {
  Key keys[48];
  int n = buildKeys(keys, 48);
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
    if (dx > 0) { if (ddx <= 4) continue; along = ddx; perp = abs(ddy); }
    else if (dx < 0) { if (ddx >= -4) continue; along = -ddx; perp = abs(ddy); }
    else if (dy > 0) { if (ddy <= 4) continue; along = ddy; perp = abs(ddx); }
    else { if (ddy >= -4) continue; along = -ddy; perp = abs(ddx); }
    long score = along + perp * 4L;
    if (score < bestScore) { bestScore = score; best = i; }
  }
  if (best >= 0) _sel = best;
}

int SoftKeyboard::handleTap(int16_t x, int16_t y) {
  if (!_open) return 0;
  int dx = (int)x - SCR_W / 2;
  int dy = (int)y - SCR_H / 2;
  if (abs(dx) <= 30 && abs(dy) <= 30) return handleConfirm();
  if (candidateMode()) {
    if (abs(dx) >= abs(dy)) return moveCandidate(dx > 0 ? 1 : -1);
    return moveCandidate(dy > 0 ? 1 : -1);
  }
  int old = _sel;
  if (abs(dx) >= abs(dy)) moveSel(dx > 0 ? 1 : -1, 0);
  else                     moveSel(0, dy > 0 ? 1 : -1);
  return old != _sel ? 1 : 0;
}

int SoftKeyboard::handleSwipe(int16_t dx, int16_t dy) {
  if (!_open) return 0;
  if (candidateMode()) {
    if (abs(dx) >= abs(dy)) return moveCandidate(dx > 0 ? 1 : -1);
    return moveCandidate(dy > 0 ? 1 : -1);
  }
  int old = _sel;
  if (abs(dx) >= abs(dy)) moveSel(dx > 0 ? 1 : -1, 0);
  else                     moveSel(0, dy > 0 ? 1 : -1);
  return old != _sel ? 1 : 0;
}

void SoftKeyboard::draw(Canvas& c) const {
  if (!_open) return;

  // 标题
  String t = txtEllipsize(c, String(_title), 192, TF_SMALL);
  txtDraw(c, 4, 12, t.c_str(), TF_SMALL);

  // 输入框
  c.fillRect(2, 16, 196, 16, 0);
  c.drawRoundRect(2, 16, 196, 16, 3, 1);

  String shown;
  if (_masked) {
    int n = utf8Len(_buf);
    for (int i = 0; i < n; i++) shown += '*';
  } else {
    shown = _buf;
    if (_mode == M_CN) shown += _py;
  }
  shown += "_";
  while (shown.length() > 1 && txtWidth(c, shown.c_str(), TF_SMALL) > 188) {
    uint32_t cp; int k = utf8Next(shown.c_str(), cp);
    if (k <= 0) break;
    shown.remove(0, k);
  }
  txtDraw(c, 6, 28, shown.c_str(), TF_SMALL);

  // 候选条
  if (_mode == M_CN && _py[0]) {
    if (_candCount > 0) {
      int start = (_candIdx / 6) * 6;
      for (int i = 0; i < 6; i++) {
        int ci = start + i;
        if (ci >= _candCount) break;
        char utf[5] = {0};
        pyCandidateUtf8(_candGrp, ci, utf);
        int x = 4 + i * 24;
        bool sel = (ci == _candIdx);
        if (sel) c.fillRoundRect(x, 32, 22, 17, 3, 1);
        txtCenter(c, x + 11, 47, utf, TF_BODY, sel ? 0 : 1);
      }
    }
  }

  // 键位
  Key keys[48];
  int n = buildKeys(keys, 48);
  int sel = _sel;
  if (sel < 0 || sel >= n) sel = 0;

  auto drawKey = [&](const Key& k, bool selected) {
    int16_t x = k.x, y = k.y, w = k.w - 1, h = k.h - 1;
    if (selected) c.fillRoundRect(x, y, w, h, 3, 1);
    else          c.fillRoundRect(x, y, w, h, 3, 0);
    c.drawRoundRect(x, y, w, h, 3, 1);
    const bool isChar = (k.action == K_CHAR);
    TextFont f = isChar ? TF_BODY : TF_SMALL;
    uint8_t tc = selected ? 0 : 1;
    txtCenter(c, x + w / 2, k.y + 22, k.label, f, tc);
  };

  for (int i = 0; i < n; i++) {
    // 候选模式时高亮落在候选条上，键盘不再高亮
    drawKey(keys[i], i == sel && !candidateMode());
  }

  // 底部操作提示
  txtCenter(c, SCR_W / 2, 197, "BOOT选  PWR删  2xBOOT返回", TF_SMALL);
}
