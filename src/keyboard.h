#pragma once
#include <Arduino.h>
#include "canvas.h"
#include "app.h"

// 200x200 极速九宫格软键盘（彻底替代旧 QWERTY/两步确认方案）：
//   上：文本框（UTF-8 + 光标）
//   中：中文拼音候选栏
//   下：3x3 九个 62x36 大按钮，点按直接上屏（一步完成）
//   底：Tips
//
// 字符分组（9 个一组，每个字母一个独立大按钮）：
//   abc/def/ghi, jkl/mno/pqr, stu/vwx/yz+DEL
//   ABC/DEF/GHI, JKL/MNO/PQR, STU/VWX/YZ+DEL
//   123/456/789，符号 0 . , ? ! : ; @ _
// 中文：字母按键进入拼音缓冲 -> 候选栏 -> 点候选直接上屏（或 PWR 双击切候选）。
//
// 输入模式物理按键：
//   BOOT 单击 = 弹出/关闭字符种类菜单（中文/英文/数字/符号/字母分组）
//   BOOT 双击 = 返回/取消（由 handleEvent 返回 -1）
//   BOOT 长按 = 提交完成（返回 2）
//   PWR  单击 = 呼出编辑菜单（OK/退格/换行/DELETE/光标左右/空格/清空）
//   PWR  双击 = 中文候选词滚动切换
// 菜单打开时：BOOT/PWR 单击移动焦点，PWR 双击确认，也可直接触摸点选。
class SoftKeyboard {
 public:
  void open(const char* title, const char* initial = "", uint8_t maxLen = 60, bool masked = false);
  void close() { _open = false; }
  bool isOpen() const { return _open; }
  void draw(Canvas& c) const;

  // 返回值：1=画面变化，2=完成提交，-1=取消/关闭键盘，0=无变化
  int handleEvent(const Event& e);

  const char* text() const { return _buf; }
  void setText(const char* s);

 private:
  enum Kind : uint8_t { K_LOW1, K_LOW2, K_LOW3, K_UP1, K_UP2, K_UP3, K_NUM, K_SYM };
  enum MenuId : uint8_t { MN_NONE, MN_KIND, MN_EDIT };
  enum EditAct : uint8_t { EA_OK, EA_BACKSPACE, EA_ENTER, EA_DELETE, EA_LEFT, EA_RIGHT, EA_SPACE, EA_CLEAR, EA_CLOSE };

  bool _open = false;
  bool _masked = false;
  bool _cn = false;               // 中文拼音输入
  uint8_t _maxLen = 60;
  char _title[64] = {0};
  char _buf[193] = {0};
  uint8_t _len = 0;
  uint8_t _cur = 0;               // UTF-8 字节光标位置
  Kind _kind = K_LOW1;
  MenuId _menu = MN_NONE;
  int _menuFocus = 0;             // 菜单/编辑菜单焦点

  char _py[16] = {0};             // 拼音缓冲
  int _candIdx = 0;
  int _candCount = 0;
  uint16_t _candGrp = 0xFFFF;

  // 几何（编译期尺寸检查在 keyboard.cpp 里）
  static const int K_X0 = 4, K_Y0 = 68, K_W = 62, K_H = 36, K_G = 4;
  static const int K_CELL_W = K_W + K_G, K_CELL_H = K_H + K_G;

  bool candidateMode() const { return _cn && _py[0] != 0; }
  void setKind(Kind k, bool cn);
  void updatePinyin();
  int  moveCandidate(int d);
  int  commitCandidate();
  void flushPinyinAsText();

  bool insertBytes(const char* s, int n = -1);
  bool breakBytes(int n);
  bool backspace();
  bool deleteForward();
  bool moveCursor(int dir);
  void normalizeCursor();

  int  gridIndexAt(int16_t x, int16_t y) const;
  int  menuIndexAt(int16_t x, int16_t y) const;
  int  candIndexAt(int16_t x, int16_t y) const;
  bool tapGrid(int idx);
  bool tapMenu(int idx);
  bool tapEdit(int idx);
  bool tapCandidate(int idx);
  void doKindMenuAction(int idx);
  void doEditAction(int idx);

  void drawTextBox(Canvas& c) const;
  void drawCandidates(Canvas& c) const;
  void drawGrid(Canvas& c) const;
  void drawKindMenu(Canvas& c) const;
  void drawEditMenu(Canvas& c) const;
  void drawTips(Canvas& c, const char* s) const;
};
