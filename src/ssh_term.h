#pragma once
// 极简终端缓冲：解析 SSH 远端输出的常见控制序列并维护 28 列文本行。
// 支持：\r \n \b \t、ESC[K / ESC[J / ESC[C / ESC[D / ESC[G、SGR(忽略)、OSC(忽略)。
// 不支持完整光标寻址（vim/top 之类的全屏程序无法正常显示），适合普通 shell 命令交互。
#include <stdint.h>
#include <stddef.h>
#include <string>
#include <vector>
#include <deque>

namespace ssh {

class Terminal {
 public:
  static const int COLS = 28;       // 与 pty 声明的列数一致
  static const int MAX_HIST = 120;  // 历史行上限

  Terminal() { reset(); }
  void reset();
  void feed(const uint8_t* data, size_t len);

  int lineCount() const { return (int)_hist.size() + 1; }  // 含当前行
  // idx: 0 = 最早的历史行，lineCount()-1 = 当前正在输入/输出的行
  std::string lineAt(int idx) const;

 private:
  std::deque<std::string> _hist;
  std::vector<std::string> _cur;   // COLS 个单元格
  int _col = 0;

  // 转义序列解析状态
  uint8_t _st = 0;                 // 0 普通 1 ESC 2 CSI 3 OSC 4 ESC 跳过 1 字节
  std::string _csi;
  std::string _u8;
  int _u8need = 0;

  void putCell(const std::string& ch, int width);
  void newline();
  void eraseLine(int mode);
  void clearLine();
  void handleCsi(uint8_t finalByte);
  void feedByte(uint8_t b);
};

}  // namespace ssh
