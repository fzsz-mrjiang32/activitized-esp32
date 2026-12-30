#include "keyboard.h"
#include "ui.h"
#include "cnfont.h"
#include "component.h"
#include "voice_input.h"
#include <ctype.h>
#include <string.h>

namespace {

constexpr int kKeyW = 45;          // 4 列：(45+4)*4-4 = 192 宽
constexpr int kKeyH = 36;          // 3 行：(36+4)*3-4 = 116 高
constexpr int kGridX = 4;
constexpr int kGridY = 68;
constexpr int kColPitch = 49;
constexpr int kRowPitch = 40;

constexpr int kMenuKeyW = 62, kMenuKeyH = 34;
constexpr int kMenuX = 4, kMenuY = 74;
constexpr int kMenuColPitch = 66, kMenuRowPitch = 38;

constexpr int kCandPerPage = 6;

// 尺寸静态断言：网格键与菜单键必须满足 40x20 触控下限
COMPONENT_ASSERT_TOUCHABLE(kKeyW, kKeyH);
COMPONENT_ASSERT_TOUCHABLE(kMenuKeyW, kMenuKeyH);

// 字母三组，每组 9 格；第三组最后一格为空格
const char* const kLetterPanels[3][9] = {
  {"a", "b", "c", "d", "e", "f", "g", "h", "i"},
  {"j", "k", "l", "m", "n", "o", "p", "q", "r"},
  {"s", "t", "u", "v", "w", "x", "y", "z", " "},
};
// 数字页左侧 3x3：1~9；右列顶为 0
const char* const kNumKeys[9] = {"1", "2", "3", "4", "5", "6", "7", "8", "9"};
// 符号页左侧 3x3；0 同样在右列顶
const char* const kSymKeys[9] = {".", ",", "?", "!", ":", ";", "@", "_", "-"};

// 字符种类菜单（3x3）
const char* const kKindLabels[9] = {
  "中文", "英文", "数字符号",
  "abc", "jkl", "stu",
  "空格", "关闭", "清空",
};
// 编辑菜单（3x3）
const char* const kEditLabels[9] = {
  "OK", "退格", "换行",
  "DEL", "左移", "右移",
  "空格", "清空", "关闭",
};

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

void drawMenu(Canvas& c, const char* const* labels, int focus) {
  c.fillRect(0, 64, SCR_W, 128, 0);   // 清掉候选栏与网格区，保留文本框
  for (int i = 0; i < 9; i++) {
    int col = i % 3, row = i / 3;
    int x = kMenuX + col * kMenuColPitch;
    int y = kMenuY + row * kMenuRowPitch;
    c.fillRoundRect(x, y, kMenuKeyW, kMenuKeyH, UI_RADIUS, 0);
    c.drawRoundRect(x, y, kMenuKeyW, kMenuKeyH, UI_RADIUS, 1);
    if (i == focus) {
      c.drawRoundRect(x + 1, y + 1, kMenuKeyW - 2, kMenuKeyH - 2, UI_RADIUS, 1);
      c.fillRoundRect(x + 2, y + 8, 3, kMenuKeyH - 16, 1, 1);
    }
    txtCenter(c, x + kMenuKeyW / 2, y + 22, labels[i], TF_SMALL);
  }
}

}  // namespace

void SoftKeyboard::close() {
  _open = false;
  _voiceActive = false;
  voiceCancel();
}

void SoftKeyboard::open(const char* title, const char* initial, uint8_t maxLen, bool masked) {
  _open = true;
  _masked = masked;
  if (maxLen > 190) maxLen = 190;
  _maxLen = maxLen;
  _kind = K_LOW1;
  _cn = false;
  _upper = false;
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
  if (_cur >= _len) {
    // 光标在末尾时右边没有字符，回退为向左退格，避免点击 DEL 毫无反应
    return backspace();
  }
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

void SoftKeyboard::setPanel(Kind k, bool cn) {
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

// 候选翻页（每页 6 个）；PWR 双击与候选栏左右滑动均走这里
int SoftKeyboard::pageCandidate(int dir) {
  if (!candidateMode() || _candCount <= 0) return 0;
  int pages = (_candCount + kCandPerPage - 1) / kCandPerPage;
  if (pages <= 1) return 0;
  int page = _candIdx / kCandPerPage;
  int next = (page + dir) % pages;
  if (next < 0) next += pages;
  if (next == page) return 0;
  _candIdx = next * kCandPerPage;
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
  if (x < kGridX || y < kGridY) return -1;
  if (x >= kGridX + 4 * kColPitch - (kColPitch - kKeyW)) return -1;   // > 196
  if (y >= kGridY + 3 * kRowPitch - (kRowPitch - kKeyH)) return -1;   // > 184
  int col = (x - kGridX) / kColPitch;
  int row = (y - kGridY) / kRowPitch;
  if (col < 0 || col >= 4 || row < 0 || row >= 3) return -1;
  int cx = kGridX + col * kColPitch;
  int cy = kGridY + row * kRowPitch;
  if (x >= cx + kKeyW || y >= cy + kKeyH) return -1;   // 点在缝隙里
  return row * 4 + col;
}

int SoftKeyboard::menuIndexAt(int16_t x, int16_t y) const {
  if (_menu == MN_NONE) return -1;
  // 3x3 菜单：y=74..184，含缝隙容错
  if (y < 70 || y >= 188) return -1;
  int col = (x < kMenuX) ? 0 : (int)((x - kMenuX) / kMenuColPitch);
  int row = (y < kMenuY) ? 0 : (int)((y - kMenuY) / kMenuRowPitch);
  if (col > 2) col = 2;
  if (row > 2) row = 2;
  return row * 3 + col;
}

int SoftKeyboard::candIndexAt(int16_t x, int16_t y) const {
  if (!candidateMode() || _candCount <= 0) return -1;
  if (y < 42 || y > 63) return -1;
  int slot = (x - 4) / 32;
  if (slot < 0) slot = 0;
  if (slot > 5) slot = 5;
  int page = (_candIdx / kCandPerPage) * kCandPerPage;
  int ci = page + slot;
  if (ci >= _candCount) return -1;
  return ci;
}

int SoftKeyboard::activeKindMenuItem() const {
  switch (_kind) {
    case K_LOW1: return 3;
    case K_LOW2: return 4;
    case K_LOW3: return 5;
    case K_NUM:
    case K_SYM:  return 2;
  }
  return 3;
}

// 左侧 3x3 内容键：contentIdx = row*3 + col
bool SoftKeyboard::tapGrid(int contentIdx) {
  if (contentIdx < 0 || contentIdx >= 9) return false;
  if (_kind == K_NUM) {
    return insertBytes(kNumKeys[contentIdx], 1);
  }
  if (_kind == K_SYM) {
    return insertBytes(kSymKeys[contentIdx], 1);
  }
  const char* key = kLetterPanels[(int)_kind][contentIdx];
  char ch = key[0];
  if (ch == ' ') {
    // 空格：拼音候选中 = 选当前候选上屏；否则插入空格
    if (candidateMode()) return commitCandidate() != 0;
    return insertBytes(" ", 1);
  }
  if (_cn && !_upper) {
    size_t l = strlen(_py);
    if (l < sizeof(_py) - 2) {
      _py[l] = ch;
      _py[l + 1] = 0;
      updatePinyin();
    }
    return true;
  }
  char out[2] = {(char)(_upper ? toupper((unsigned char)ch) : ch), 0};
  return insertBytes(out, 1);
}

void SoftKeyboard::doKindMenuAction(int idx) {
  switch (idx) {
    case 0:   // 中文
      if (_cn) { _menu = MN_NONE; break; }
      if (_py[0]) flushPinyinAsText();
      _cn = true;
      _upper = false;
      if (_kind > K_LOW3) _kind = K_LOW1;
      _menuFocus = 0;
      return;   // 保留菜单，方便接着选 abc/jkl/stu
    case 1:   // 英文
      if (_cn && _py[0]) flushPinyinAsText();
      _cn = false;
      _upper = false;
      if (_kind > K_LOW3) _kind = K_LOW1;
      _menuFocus = 1;
      return;   // 保留菜单，方便接着选分组
    case 2:   // 数字符号（默认数字页，网格左右滑动切符号页）
      if (_py[0]) flushPinyinAsText();
      _upper = false;
      setPanel(K_NUM, false);
      break;
    case 3: _kind = K_LOW1; _menu = MN_NONE; break;
    case 4: _kind = K_LOW2; _menu = MN_NONE; break;
    case 5: _kind = K_LOW3; _menu = MN_NONE; break;
    case 6: insertBytes(" ", 1); _menu = MN_NONE; break;
    case 7: _menu = MN_NONE; break;
    case 8:
      _len = 0; _cur = 0; _buf[0] = 0;
      _py[0] = 0; _candIdx = 0; _candCount = 0; _candGrp = 0xFFFF;
      _menu = MN_NONE;
      break;
  }
}

void SoftKeyboard::doEditAction(int idx) {
  _menuFocus = idx;
  switch (idx) {
    case EA_OK: break;                 // OK 由 handleEvent 直接返回 2
    case EA_BACKSPACE: backspace(); break;
    case EA_ENTER: insertBytes("\n", 1); _menu = MN_NONE; break;
    case EA_DELETE: deleteForward(); break;
    case EA_LEFT: moveCursor(-1); break;
    case EA_RIGHT: moveCursor(1); break;
    case EA_SPACE: insertBytes(" ", 1); _menu = MN_NONE; break;
    case EA_CLEAR:
      _len = 0; _cur = 0; _buf[0] = 0;
      _py[0] = 0; _candCount = 0; _candGrp = 0xFFFF; _candIdx = 0;
      _menu = MN_NONE;
      break;
    case EA_CLOSE: _menu = MN_NONE; break;
    default: break;
  }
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
  if (e.type == Event::TICK) {
    if (!_voiceActive) return 0;
    String text, err;
    int r = voiceTick(text, err);
    if (r == 0) return 0;
    _voiceActive = false;
    if (r == 1) insertBytes(text.c_str());
    return 1;
  }
  switch (e.type) {
    case Event::BACK:
      if (_menu != MN_NONE) { _menu = MN_NONE; return 1; }
      close();
      return -1;

    case Event::KEY:   // BOOT 单击：打开/关闭字符种类菜单
      if (_menu != MN_NONE) { _menu = MN_NONE; return 1; }
      _menu = MN_KIND;
      _menuFocus = activeKindMenuItem();
      return 1;

    case Event::KEY2:  // PWR 单击：编辑菜单 / 菜单内下一项
      if (_menu != MN_NONE) {
        _menuFocus = (_menuFocus + 1) % 9;
        return 1;
      }
      _menu = MN_EDIT;
      _menuFocus = 0;
      return 1;

    case Event::CONFIRM:  // PWR 双击：候选翻页 / 菜单确认
      if (_menu == MN_EDIT) {
        int act = _menuFocus;
        if (act == EA_OK) {
          if (candidateMode()) commitCandidate();
          else if (_py[0]) flushPinyinAsText();
          _menu = MN_NONE;
          return 2;
        }
        doEditAction(act);
        return 1;
      }
      if (_menu == MN_KIND) {
        if (_menuFocus >= 0 && _menuFocus < 9) doKindMenuAction(_menuFocus);
        return 1;
      }
      if (candidateMode()) return pageCandidate(1) ? 1 : 0;
      return 0;

    case Event::KEY_LONG:  // BOOT 长按：提交
      _menu = MN_NONE;
      if (candidateMode()) commitCandidate();
      else if (_py[0]) flushPinyinAsText();
      return 2;

    case Event::TAP: {
      if (_menu == MN_KIND) {
        int i = menuIndexAt(e.x, e.y);
        if (i >= 0) doKindMenuAction(i);
        else _menu = MN_NONE;
        return 1;
      }
      if (_menu == MN_EDIT) {
        int i = menuIndexAt(e.x, e.y);
        if (i < 0) { _menu = MN_NONE; return 1; }
        if (i == EA_OK) {
          if (candidateMode()) commitCandidate();
          else if (_py[0]) flushPinyinAsText();
          _menu = MN_NONE;
          return 2;
        }
        doEditAction(i);
        return 1;
      }
      // 文本框右侧语音输入按钮（42x22）
      if (e.y >= 16 && e.y <= 40 && e.x >= 152) {
        if (!_voiceActive) {
          if (voiceBeginRecord(4000)) _voiceActive = true;
        }
        return 1;
      }
      int ci = candIndexAt(e.x, e.y);
      if (ci >= 0) return tapCandidate(ci) ? 1 : 0;
      int cell = gridIndexAt(e.x, e.y);
      if (cell < 0) return 0;
      int col = cell % 4;
      int row = cell / 4;
      if (col == 3) {
        if (row == 1) {                      // OK
          if (candidateMode()) commitCandidate();
          else if (_py[0]) flushPinyinAsText();
          return 2;
        }
        if (row == 2) {                      // 删除
          return backspace() ? 1 : 0;
        }
        if (_kind == K_NUM || _kind == K_SYM) {
          return insertBytes("0", 1) ? 1 : 0;   // 数字/符号页右列顶 = 0
        }
        // 字母页右列顶 = 大小写切换
        if (_upper) {
          _upper = false;
          return 1;
        }
        if (_cn && _py[0]) flushPinyinAsText();
        _upper = true;
        return 1;
      }
      return tapGrid(row * 3 + col) ? 1 : 0;
    }

    case Event::SWIPE: {
      if (_menu != MN_NONE) return 0;
      if (abs(e.dx) < abs(e.dy)) return 0;
      int dir = (e.dx < 0) ? 1 : -1;   // 左滑下一组，右滑上一组
      if (e.y < 42) {
        return moveCursor(e.dx > 0 ? 1 : -1) ? 1 : 0;
      }
      if (e.y < kGridY) {
        // 候选栏：左右滑翻页候选
        if (candidateMode()) return pageCandidate(dir) ? 1 : 0;
        return 0;
      }
      if (_cn) {
        // 中文模式：只在三组字母间切换，保留拼音缓冲
        int cur = (_kind <= K_LOW3) ? (int)_kind : 0;
        _kind = (Kind)((cur + dir + 3) % 3);
      } else {
        // 非中文：字母三组 + 数字页 + 符号页 循环
        static const Kind order[5] = {K_LOW1, K_LOW2, K_LOW3, K_NUM, K_SYM};
        int cur = 0;
        for (int i = 0; i < 5; i++) {
          if (order[i] == _kind) { cur = i; break; }
        }
        _kind = order[(cur + dir + 5) % 5];
      }
      return 1;
    }

    default:
      return 0;
  }
}

// ------------------------- 渲染 -------------------------
void SoftKeyboard::drawTextBox(Canvas& c) const {
  c.drawRoundRect(2, 17, 196, 22, UI_RADIUS, 1);
  // 右上角留给语音输入按钮（42x22），文本区最大 144px
  const int maxW = 144;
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
    int16_t avail = 150 - (cx + 4);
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
  int page = (_candIdx / kCandPerPage) * kCandPerPage;
  for (int i = 0; i < kCandPerPage; i++) {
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
  for (int row = 0; row < 3; row++) {
    int y = kGridY + row * kRowPitch;
    for (int col = 0; col < 4; col++) {
      int x = kGridX + col * kColPitch;
      c.fillRoundRect(x, y, kKeyW, kKeyH, UI_RADIUS, 0);
      c.drawRoundRect(x, y, kKeyW, kKeyH, UI_RADIUS, 1);

      char label[8] = {0};
      bool small = false;
      if (col < 3) {
        int idx = row * 3 + col;
        if (_kind == K_NUM) {
          snprintf(label, sizeof(label), "%s", kNumKeys[idx]);
        } else if (_kind == K_SYM) {
          snprintf(label, sizeof(label), "%s", kSymKeys[idx]);
        } else {
          const char* key = kLetterPanels[(int)_kind][idx];
          if (key[0] == ' ') {
            snprintf(label, sizeof(label), "空格");
            small = true;
          } else {
            label[0] = (char)(_upper ? toupper((unsigned char)key[0]) : key[0]);
            label[1] = 0;
          }
        }
      } else {
        small = true;
        if (row == 0) {
          if (_kind == K_NUM || _kind == K_SYM) snprintf(label, sizeof(label), "0");
          else snprintf(label, sizeof(label), "%s", _upper ? "小写" : "大写");
        } else if (row == 1) {
          snprintf(label, sizeof(label), "OK");
        } else {
          snprintf(label, sizeof(label), "删");
        }
      }

      int ty = y + (small ? 23 : 24);
      txtCenter(c, x + kKeyW / 2, ty, label, small ? TF_SMALL : TF_BODY);
    }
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
  // 语音输入按钮（网络图标包，禁止手绘）；识别中实心反白
  if (_voiceActive) c.fillRoundRect(154, 17, 42, 22, 4, 1);
  else              c.drawRoundRect(154, 17, 42, 22, 4, 1);
  uiIconScaled(c, IC_VOICE, 168, 22, 12, _voiceActive ? 0 : 1);

  if (_menu == MN_NONE) {
    if (candidateMode()) drawCandidates(c);
    drawGrid(c);
    if (voiceStatus()[0]) {
      drawTips(c, voiceStatus());
    } else if (candidateMode()) {
      int pages = (_candCount + kCandPerPage - 1) / kCandPerPage;
      if (_candCount <= 0) {
        drawTips(c, "无此拼音");
      } else if (pages > 1) {
        int page = _candIdx / kCandPerPage + 1;
        char b[32];
        snprintf(b, sizeof(b), "%d/%d 页", page, pages);
        drawTips(c, b);
      }
    }
  } else if (_menu == MN_KIND) {
    drawMenu(c, kKindLabels, _menuFocus);
  } else {
    drawMenu(c, kEditLabels, _menuFocus);
  }
}
