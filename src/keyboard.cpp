#include "keyboard.h"
#include "ui.h"
#include "cnfont.h"
#include "component.h"
#include <string.h>

// 尺寸静态断言：九宫格按键、弹出菜单按钮都必须足够大
COMPONENT_ASSERT_TOUCHABLE(62, 36);   // 九宫格
COMPONENT_ASSERT_TOUCHABLE(62, 28);   // 种类菜单
COMPONENT_ASSERT_TOUCHABLE(62, 34);   // 编辑菜单

namespace {
const char* kMenuLabels[12] = {
  "中文", "英文", "123",
  "abc", "jkl", "stu",
  "ABC", "JKL", "STU",
  "符号", "空格", "关闭",
};
const char* kEditLabels[9] = {
  "OK", "退格", "换行",
  "DEL", "左移", "右移",
  "空格", "清空", "关闭",
};

const char* kindChars(uint8_t kind) {
  switch (kind) {
    case 0: return "abcdefghi";   // K_LOW1
    case 1: return "jklmnopqr";   // K_LOW2
    case 2: return "stuvwxyz";    // K_LOW3 (+DEL at 8)
    case 3: return "ABCDEFGHI";
    case 4: return "JKLMNOPQR";
    case 5: return "STUVWXYZ";
    case 7: return "123456789";
    case 8: return "0.,?!:;@_";
    default: return "123456789";
  }
}

int nextCp(const char* s, int len, int pos) {
  if (pos >= len) return len;
  unsigned char c = (unsigned char)s[pos];
  int n = 1;
  if ((c & 0xE0) == 0xC0) n = 2;
  else if ((c & 0xF0) == 0xE0) n = 3;
  else if ((c & 0xF8) == 0xF0) n = 4;
  if (pos + n > len) n = len - pos;
  return pos + n;
}

int prevCp(const char* s, int pos) {
  if (pos <= 0) return 0;
  int p = pos - 1;
  while (p > 0 && (((unsigned char)s[p]) & 0xC0) == 0x80) p--;
  return p;
}
}  // namespace

void SoftKeyboard::open(const char* title, const char* initial, uint8_t maxLen, bool masked) {
  _open = true;
  _masked = masked;
  if (maxLen > 190) maxLen = 190;
  _maxLen = maxLen;
  _kind = K_LOW1;
  _cn = false;
  _menu = MN_NONE;
  _menuFocus = 0;
  _py[0] = 0;
  _candIdx = 0;
  _candCount = 0;
  _candGrp = 0xFFFF;
  snprintf(_title, sizeof(_title), "%s", title ? title : "");
  setText(initial ? initial : "");
}

void SoftKeyboard::setText(const char* s) {
  _len = 0;
  _cur = 0;
  _buf[0] = 0;
  if (!s) return;
  while (*s && _len < _maxLen) {
    uint32_t cp;
    int k = utf8Next(s, cp);
    if (k <= 0) break;
    if (_len + k > _maxLen) break;
    memcpy(_buf + _len, s, k);
    _len += (uint8_t)k;
    s += k;
  }
  _buf[_len] = 0;
  _cur = _len;
}

bool SoftKeyboard::insertBytes(const char* s, int n) {
  if (!s) return false;
  if (n < 0) n = (int)strlen(s);
  if (n <= 0) return false;
  if ((int)_len + n > (int)_maxLen) return false;
  if (_cur > _len) _cur = _len;
  memmove(_buf + _cur + n, _buf + _cur, (size_t)(_len - _cur));
  memcpy(_buf + _cur, s, (size_t)n);
  _len = (uint8_t)(_len + n);
  _cur = (uint8_t)(_cur + n);
  _buf[_len] = 0;
  return true;
}

bool SoftKeyboard::backspace() {
  if (_cn && _py[0]) {
    int l = (int)strlen(_py);
    if (l > 0) _py[l - 1] = 0;
    updatePinyin();
    return true;
  }
  if (_cur == 0) return false;
  int prev = prevCp(_buf, _cur);
  int n = _cur - prev;
  memmove(_buf + prev, _buf + _cur, (size_t)(_len - _cur));
  _len = (uint8_t)(_len - n);
  _cur = (uint8_t)prev;
  _buf[_len] = 0;
  return true;
}

bool SoftKeyboard::deleteForward() {
  if (_cn && _py[0]) {
    _py[0] = 0;
    updatePinyin();
    return true;
  }
  if (_cur >= _len) return false;
  int nx = nextCp(_buf, _len, _cur);
  int n = nx - _cur;
  memmove(_buf + _cur, _buf + nx, (size_t)(_len - nx));
  _len = (uint8_t)(_len - n);
  _buf[_len] = 0;
  return true;
}

bool SoftKeyboard::moveCursor(int dir) {
  if (_cn && _py[0]) return false;
  if (dir < 0) {
    if (_cur == 0) return false;
    _cur = (uint8_t)prevCp(_buf, _cur);
  } else {
    if (_cur >= _len) return false;
    _cur = (uint8_t)nextCp(_buf, _len, _cur);
  }
  return true;
}

void SoftKeyboard::normalizeCursor() {
  if (_cur > _len) _cur = _len;
  while (_cur > 0 && (((unsigned char)_buf[_cur]) & 0xC0) == 0x80) _cur--;
}

void SoftKeyboard::setKind(Kind k, bool cn) {
  _kind = k;
  _cn = cn;
  _py[0] = 0;
  _candIdx = 0;
  _candCount = 0;
  _candGrp = 0xFFFF;
  _menu = MN_NONE;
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
  if (!candidateMode() || _candCount <= 0) return 0;
  _candIdx = (_candIdx + d) % _candCount;
  if (_candIdx < 0) _candIdx += _candCount;
  return 1;
}

int SoftKeyboard::commitCandidate() {
  if (_candGrp == 0xFFFF || _candCount <= 0) {
    flushPinyinAsText();
    return 1;
  }
  char utf[5] = {0};
  pyCandidateUtf8(_candGrp, _candIdx, utf);
  insertBytes(utf);
  _py[0] = 0;
  _candIdx = 0;
  _candCount = 0;
  _candGrp = 0xFFFF;
  return 1;
}

void SoftKeyboard::flushPinyinAsText() {
  if (_py[0]) insertBytes(_py);
  _py[0] = 0;
  _candIdx = 0;
  _candCount = 0;
  _candGrp = 0xFFFF;
}

// ------------------------- 命中测试 -------------------------
int SoftKeyboard::gridIndexAt(int16_t x, int16_t y) const {
  if (y < K_Y0 || y >= K_Y0 + 3 * K_CELL_H - K_G) return -1;
  int col = (x - K_X0) / K_CELL_W;
  int row = (y - K_Y0) / K_CELL_H;
  if (col < 0 || col >= 3 || row < 0 || row >= 3) return -1;
  int cx = K_X0 + col * K_CELL_W, cy = K_Y0 + row * K_CELL_H;
  if (x >= cx + K_W || y >= cy + K_H) return -1;   // 点在缝隙里
  return row * 3 + col;
}

int SoftKeyboard::menuIndexAt(int16_t x, int16_t y) const {
  if (_menu == MN_KIND) {
    // 3x4: y=64.. rows 32 apart, button 62x28
    if (y < 64 || y >= 64 + 4 * 32 - 4) return -1;
    int col = (x - 4) / 66;
    int row = (y - 64) / 32;
    if (col < 0 || col >= 3 || row < 0 || row >= 4) return -1;
    int cx = 4 + col * 66, cy = 64 + row * 32;
    if (x >= cx + 62 || y >= cy + 28) return -1;
    return row * 3 + col;
  }
  if (_menu == MN_EDIT) {
    if (y < 74 || y >= 74 + 3 * 38 - 4) return -1;
    int col = (x - 4) / 66;
    int row = (y - 74) / 38;
    if (col < 0 || col >= 3 || row < 0 || row >= 3) return -1;
    int cx = 4 + col * 66, cy = 74 + row * 38;
    if (x >= cx + 62 || y >= cy + 34) return -1;
    return row * 3 + col;
  }
  return -1;
}

int SoftKeyboard::candIndexAt(int16_t x, int16_t y) const {
  if (!candidateMode() || _candCount <= 0) return -1;
  if (y < 42 || y > 63) return -1;
  int slot = (x - 4) / 32;
  if (slot < 0 || slot >= 6) return -1;
  int page = (_candIdx / 6) * 6;
  int ci = page + slot;
  if (ci >= _candCount) return -1;
  return ci;
}

bool SoftKeyboard::tapGrid(int idx) {
  if (idx < 0 || idx >= 9) return false;
  const char* set = kindChars((uint8_t)_kind);
  bool isDel = ((_kind == K_LOW3 || _kind == K_UP3) && idx == 8);
  if (isDel) return backspace();
  char ch = set[idx];
  if (!ch) return false;
  if (_cn && _kind <= K_LOW3) {
    size_t l = strlen(_py);
    if (l < 14) {
      _py[l] = (char)(ch >= 'A' && ch <= 'Z' ? ch - 'A' + 'a' : ch);
      _py[l + 1] = 0;
      updatePinyin();
    }
    return true;
  }
  char s[2] = {ch, 0};
  return insertBytes(s, 1);
}

void SoftKeyboard::doKindMenuAction(int idx) {
  switch (idx) {
    case 0: setKind(_cn ? _kind : K_LOW1, true); break;            // 中文
    case 1: setKind(K_LOW1, false); break;                         // 英文
    case 2: setKind(K_NUM, false); _menu = MN_NONE; break;         // 123
    case 3: setKind(K_LOW1, _cn); _menu = MN_NONE; break;          // abc
    case 4: setKind(K_LOW2, _cn); _menu = MN_NONE; break;          // jkl
    case 5: setKind(K_LOW3, _cn); _menu = MN_NONE; break;          // stu
    case 6: setKind(K_UP1, false); _menu = MN_NONE; break;
    case 7: setKind(K_UP2, false); _menu = MN_NONE; break;
    case 8: setKind(K_UP3, false); _menu = MN_NONE; break;
    case 9: setKind(K_SYM, false); _menu = MN_NONE; break;         // 符号
    case 10: insertBytes(" ", 1); _menu = MN_NONE; break;          // 空格
    case 11: _menu = MN_NONE; break;                               // 关闭
  }
  // 中文/英文切换后保留菜单以便继续选分组；其他动作关闭菜单
}

void SoftKeyboard::doEditAction(int idx) {
  switch (idx) {
    case 0: break;                     // OK 由 handleEvent 直接返回 2
    case 1: backspace(); break;
    case 2: insertBytes("\n", 1); break;
    case 3: deleteForward(); break;
    case 4: moveCursor(-1); break;
    case 5: moveCursor(1); break;
    case 6: insertBytes(" ", 1); break;
    case 7:
      _len = 0; _cur = 0; _buf[0] = 0;
      _py[0] = 0; _candCount = 0; _candGrp = 0xFFFF; _candIdx = 0;
      break;
    case 8: _menu = MN_NONE; break;
  }
}

bool SoftKeyboard::tapMenu(int idx) {
  if (_menu == MN_KIND) {
    if (idx >= 0 && idx < 12) { doKindMenuAction(idx); return true; }
    return false;
  }
  return false;
}

bool SoftKeyboard::tapEdit(int idx) {
  if (idx < 0 || idx >= 9) return false;
  doEditAction(idx);
  return true;
}

bool SoftKeyboard::tapCandidate(int idx) {
  if (idx < 0 || idx >= _candCount) return false;
  _candIdx = idx;
  commitCandidate();
  return true;
}

// ------------------------- 事件入口 -------------------------
int SoftKeyboard::handleEvent(const Event& e) {
  if (!_open) return 0;
  switch (e.type) {
    case Event::BACK:
      if (_menu != MN_NONE) { _menu = MN_NONE; return 1; }
      close();
      return -1;

    case Event::KEY:   // BOOT 单击
      if (_cn) { /* 中文模式下可快速开关菜单 */ }
      if (_menu == MN_KIND) { _menu = MN_NONE; return 1; }
      if (_menu == MN_EDIT) { _menu = MN_NONE; return 1; }
      _menu = MN_KIND;
      // 打开时焦点落在当前语言/分组附近
      _menuFocus = _cn ? 0 : 1;
      return 1;

    case Event::KEY2:  // PWR 单击 -> 编辑菜单 / 菜单内下一项
      if (_menu != MN_NONE) {
        _menuFocus = (_menuFocus + 1) % (_menu == MN_KIND ? 12 : 9);
        return 1;
      }
      _menu = MN_EDIT;
      _menuFocus = 0;
      return 1;

    case Event::CONFIRM:  // PWR 双击：候选滚动 / 菜单确认
      if (_menu == MN_EDIT) {
        if (_menuFocus == EA_OK) { _menu = MN_NONE; return 2; }
        doEditAction(_menuFocus);
        return 1;
      }
      if (_menu == MN_KIND) {
        if (_menuFocus >= 0 && _menuFocus < 12) doKindMenuAction(_menuFocus);
        return 1;
      }
      if (candidateMode()) {
        return moveCandidate(1) ? 1 : 0;
      }
      return 0;

    case Event::KEY_LONG:  // BOOT 长按：提交
      _menu = MN_NONE;
      if (candidateMode()) commitCandidate();
      else if (_py[0]) flushPinyinAsText();
      return 2;

    case Event::TAP: {
      if (_menu == MN_KIND) {
        int i = menuIndexAt(e.x, e.y);
        if (i >= 0) { doKindMenuAction(i); return 1; }
        return 0;
      }
      if (_menu == MN_EDIT) {
        int i = menuIndexAt(e.x, e.y);
        if (i < 0) return 0;
        if (i == EA_OK) { _menu = MN_NONE; return 2; }
        doEditAction(i);
        return 1;
      }
      int ci = candIndexAt(e.x, e.y);
      if (ci >= 0) return tapCandidate(ci) ? 1 : 0;
      int gi = gridIndexAt(e.x, e.y);
      if (gi >= 0) return tapGrid(gi) ? 1 : 0;
      return 0;
    }

    case Event::SWIPE: {
      if (_menu != MN_NONE) return 0;
      if (candidateMode() && abs(e.dx) >= abs(e.dy)) {
        return moveCandidate(e.dx < 0 ? 1 : -1) ? 1 : 0;
      }
      if (abs(e.dx) >= abs(e.dy)) return moveCursor(e.dx < 0 ? 1 : -1) ? 1 : 0;
      return 0;
    }

    default:
      return 0;
  }
}

// ------------------------- 渲染 -------------------------
void SoftKeyboard::drawTextBox(Canvas& c) const {
  c.drawRoundRect(2, 17, 196, 22, 5, 1);
  const int maxW = 184;
  String before, after;
  if (_masked) {
    int nBefore = utf8Len(String(_buf).substring(0, _cur).c_str());
    int nAll = utf8Len(_buf);
    for (int i = 0; i < nBefore; i++) before += '*';
    for (int i = nBefore; i < nAll; i++) after += '*';
  } else {
    before = String(_buf).substring(0, _cur);
    before.replace("\n", " ");
    after = String(_buf).substring(_cur);
    after.replace("\n", " ");
  }
  if (before.length() == 0 && after.length() == 0 && _title[0]) {
    String ph = txtEllipsize(c, String(_title), maxW - 4, TF_SMALL);
    txtDraw(c, 7, 32, ph.c_str(), TF_SMALL);
    c.fillRect(8, 21, 2, 14, 1);   // 光标
    return;
  }
  // 光标靠近右侧时滚动文本
  while (before.length() > 0) {
    String withCur = before + "_";
    if (txtWidth(c, withCur.c_str(), TF_SMALL) <= maxW - 4) break;
    uint32_t cp; int k = utf8Next(before.c_str(), cp);
    if (k <= 0) break;
    before.remove(0, k);
  }
  txtDraw(c, 6, 32, before.c_str(), TF_SMALL);
  int16_t cx = 6 + txtWidth(c, before.c_str(), TF_SMALL);
  c.fillRect(cx, 21, 2, 14, 1);
  if (after.length() > 0) {
    int16_t avail = 194 - (cx + 4);
    if (avail > 8) {
      String right = txtEllipsize(c, after, avail, TF_SMALL);
      txtDraw(c, cx + 4, 32, right.c_str(), TF_SMALL);
    }
  }
}

void SoftKeyboard::drawCandidates(Canvas& c) const {
  if (!_cn) return;
  if (!_py[0]) return;
  if (_candCount <= 0 || _candGrp == 0xFFFF) {
    String msg = String("拼音 ") + _py + "（无候选）";
    txtDraw(c, 5, 57, txtEllipsize(c, msg, 190, TF_SMALL).c_str(), TF_SMALL);
    return;
  }
  int page = (_candIdx / 6) * 6;
  for (int i = 0; i < 6; i++) {
    int ci = page + i;
    if (ci >= _candCount) break;
    char utf[5] = {0};
    pyCandidateUtf8(_candGrp, ci, utf);
    int x = 4 + i * 32;
    if (ci == _candIdx) {
      c.drawRoundRect(x, 44, 30, 18, 4, 1);
      c.fillRoundRect(x + 3, 60, 24, 2, 1, 1);
    }
    txtCenter(c, x + 15, 59, utf, TF_BODY);
  }
}

void SoftKeyboard::drawGrid(Canvas& c) const {
  const char* set = kindChars((uint8_t)_kind);
  for (int i = 0; i < 9; i++) {
    int col = i % 3, row = i / 3;
    int x = K_X0 + col * K_CELL_W;
    int y = K_Y0 + row * K_CELL_H;
    c.fillRoundRect(x, y, K_W, K_H, 6, 0);
    c.drawRoundRect(x, y, K_W, K_H, 6, 1);
    bool isDel = ((_kind == K_LOW3 || _kind == K_UP3) && i == 8);
    if (isDel) {
      txtCenter(c, x + K_W / 2, y + 23, "删", TF_BODY);
    } else {
      char s[2] = {set[i], 0};
      txtCenter(c, x + K_W / 2, y + 24, s, TF_BODY);
    }
  }
}

void SoftKeyboard::drawKindMenu(Canvas& c) const {
  c.fillRect(0, 64, SCR_W, 126, 0);
  for (int i = 0; i < 12; i++) {
    int col = i % 3, row = i / 3;
    int x = 4 + col * 66, y = 64 + row * 32;
    bool foc = (i == _menuFocus);
    c.fillRoundRect(x, y, 62, 28, 5, 0);
    c.drawRoundRect(x, y, 62, 28, 5, 1);
    if (foc) {
      c.drawRoundRect(x + 1, y + 1, 60, 26, 4, 1);
      c.fillRoundRect(x + 2, y + 7, 3, 14, 1, 1);
    }
    txtCenter(c, x + 31, y + 19, kMenuLabels[i], TF_SMALL);
  }
}

void SoftKeyboard::drawEditMenu(Canvas& c) const {
  c.fillRect(0, 66, SCR_W, 124, 0);
  for (int i = 0; i < 9; i++) {
    int col = i % 3, row = i / 3;
    int x = 4 + col * 66, y = 74 + row * 38;
    bool foc = (i == _menuFocus);
    c.fillRoundRect(x, y, 62, 34, 6, 0);
    c.drawRoundRect(x, y, 62, 34, 6, 1);
    if (foc) {
      c.drawRoundRect(x + 1, y + 1, 60, 32, 5, 1);
      c.fillRoundRect(x + 2, y + 8, 3, 18, 1, 1);
    }
    txtCenter(c, x + 31, y + 22, kEditLabels[i], TF_SMALL);
  }
}

void SoftKeyboard::drawTips(Canvas& c, const char* s) const {
  String t = txtEllipsize(c, String(s), 192, TF_SMALL);
  txtCenter(c, SCR_W / 2, 197, t.c_str(), TF_SMALL);
}

void SoftKeyboard::draw(Canvas& c) const {
  if (!_open) return;
  c.fillScreen(0);
  drawTextBox(c);
  if (_menu == MN_NONE) {
    drawCandidates(c);
    drawGrid(c);
  } else if (_menu == MN_KIND) {
    drawKindMenu(c);
  } else {
    drawEditMenu(c);
  }
  if (_menu == MN_NONE) {
    if (_cn && _py[0]) drawTips(c, "点候选上屏  PWR双击切换");
    else                 drawTips(c, "BOOT菜单  PWR编辑  长BOOT确定");
  } else if (_menu == MN_KIND) {
    drawTips(c, "点选分组  PWR双击确认");
  } else {
    drawTips(c, "PWR下一项  PWR双击确认");
  }
}
