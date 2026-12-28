#include "ssh_term.h"
#include <string.h>

namespace ssh {

void Terminal::reset() {
  _hist.clear();
  _cur.assign(COLS, "");
  _col = 0;
  _st = 0;
  _csi.clear();
  _u8.clear();
  _u8need = 0;
}

void Terminal::clearLine() {
  _cur.assign(COLS, "");
}

void Terminal::newline() {
  std::string line;
  for (int i = 0; i < COLS; i++) line += _cur[i];
  // 去掉行尾空白
  size_t end = line.find_last_not_of(" \t\r");
  if (end == std::string::npos) line.clear();
  else if (end + 1 < line.size()) line.resize(end + 1);
  _hist.push_back(std::move(line));
  while ((int)_hist.size() > MAX_HIST) _hist.pop_front();
  clearLine();
  _col = 0;
}

void Terminal::putCell(const std::string& ch, int width) {
  if (width < 1) width = 1;
  if (_col + width > COLS) newline();
  if (_col >= COLS) return;
  _cur[_col] = ch;
  if (width == 2 && _col + 1 < COLS) _cur[_col + 1] = "";  // 宽字符占两列，后一格留空
  _col += width;
  if (_col > COLS) _col = COLS;
}

void Terminal::eraseLine(int mode) {
  if (mode == 0) {
    for (int i = _col; i < COLS; i++) _cur[i] = "";
  } else if (mode == 1) {
    for (int i = 0; i <= _col && i < COLS; i++) _cur[i] = "";
  } else if (mode == 2) {
    clearLine();
  }
}

void Terminal::handleCsi(uint8_t finalByte) {
  int p1 = 0, p2 = 0;
  bool has1 = false, has2 = false;
  int field = 0;
  for (char c : _csi) {
    if (c >= '0' && c <= '9') {
      if (field == 0) { p1 = p1 * 10 + (c - '0'); has1 = true; }
      else if (field == 1) { p2 = p2 * 10 + (c - '0'); has2 = true; }
    } else if (c == ';') {
      field++;
    } else if (c == '?') {
      // 私有模式（如 ESC[?25l 隐藏光标）：忽略参数前缀
    } else if (c >= 0x40) {
      break;  // 中间字节，忽略
    }
  }
  (void)has2;
  switch (finalByte) {
    case 'K':  // 擦除行
      eraseLine(has1 ? p1 : 0);
      break;
    case 'J': {  // 擦除屏幕
      int mode = has1 ? p1 : 0;
      if (mode == 2 || mode == 3) {
        _hist.clear();
        clearLine();
        _col = 0;
      } else if (mode == 0) {
        eraseLine(0);
      }
      break;
    }
    case 'C':  // 光标右移
      _col += has1 ? (p1 ? p1 : 1) : 1;
      if (_col > COLS) _col = COLS;
      break;
    case 'D':  // 光标左移
      _col -= has1 ? (p1 ? p1 : 1) : 1;
      if (_col < 0) _col = 0;
      break;
    case 'G':  // 光标移到指定列（1 基）
      _col = (has1 && p1 > 0 ? p1 - 1 : 0);
      if (_col > COLS - 1) _col = COLS - 1;
      break;
    default:
      // 'm' SGR、'H'/'f' 光标定位、'A'/'B' 上下移动等：暂不支持，忽略
      break;
  }
}

void Terminal::feedByte(uint8_t b) {
  // 转义状态机
  if (_st == 1) {  // 刚收到 ESC
    if (b == '[') { _st = 2; _csi.clear(); return; }
    if (b == ']') { _st = 3; return; }          // OSC：跳到 BEL 或 ST (ESC backslash)
    if (b == '(' || b == ')' || b == '*' || b == '#' || b == '%') { _st = 4; return; }
    if (b == '\\') { _st = 0; return; }         // ST
    _st = 0;                                    // 其它单字符 ESC 序列：忽略
    return;
  }
  if (_st == 2) {  // CSI 参数
    if (b >= 0x40 && b <= 0x7E) {
      handleCsi(b);
      _st = 0;
    } else if (_csi.size() < 24) {
      _csi.push_back((char)b);
    } else {
      _st = 0;
    }
    return;
  }
  if (_st == 3) {  // OSC
    if (b == 0x07) _st = 0;
    else if (b == 0x1B) _st = 5;                // 可能是 ST 的 ESC
    return;
  }
  if (_st == 5) {  // OSC 内 ESC
    _st = (b == '\\') ? 0 : 3;
    return;
  }
  if (_st == 4) {  // ESC ( B 等：跳过一字节
    _st = 0;
    return;
  }

  // UTF-8 多字节字符累积
  if (_u8need > 0) {
    if ((b & 0xC0) == 0x80) {
      _u8.push_back((char)b);
      _u8need--;
      if (_u8need == 0) {
        // 3/4 字节 UTF-8（汉字、emoji 等）按 2 列显示，2 字节字符按 1 列
        putCell(_u8, _u8.size() >= 3 ? 2 : 1);
        _u8.clear();
      }
      return;
    }
    _u8.clear();
    _u8need = 0;  // 非法序列，继续按单字节处理
  }

  if (b == 0x1B) { _st = 1; return; }
  if (b == '\r') { _col = 0; return; }
  if (b == '\n') { newline(); return; }
  if (b == '\b') { if (_col > 0) _col--; return; }
  if (b == '\t') {
    int next = (_col / 4 + 1) * 4;
    if (next > COLS) { newline(); return; }
    _col = next;
    return;
  }
  if (b == 0x07) return;                    // BEL
  if (b < 0x20) return;                     // 其它控制字符忽略
  if (b < 0x80) {
    putCell(std::string(1, (char)b), 1);
    return;
  }
  // UTF-8 首字节
  if ((b & 0xE0) == 0xC0) { _u8.assign(1, (char)b); _u8need = 1; }
  else if ((b & 0xF0) == 0xE0) { _u8.assign(1, (char)b); _u8need = 2; }
  else if ((b & 0xF8) == 0xF0) { _u8.assign(1, (char)b); _u8need = 3; }
  // 非法字节丢弃
}

void Terminal::feed(const uint8_t* data, size_t len) {
  for (size_t i = 0; i < len; i++) feedByte(data[i]);
}

std::string Terminal::lineAt(int idx) const {
  int total = (int)_hist.size() + 1;
  if (idx < 0) idx = 0;
  if (idx >= total) idx = total - 1;
  if (idx < (int)_hist.size()) return _hist[idx];
  std::string s;
  for (int i = 0; i < COLS; i++) s += _cur[i];
  size_t end = s.find_last_not_of(' ');
  if (end == std::string::npos) return "";
  return s.substr(0, end + 1);
}

}  // namespace ssh
