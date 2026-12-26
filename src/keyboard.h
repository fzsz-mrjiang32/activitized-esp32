#pragma once
#include <Arduino.h>
#include "canvas.h"

// 200x200 软键盘：英文 QWERTY / 大写 / 数字 / 符号 / 中文拼音。
// 高亮导航：
//   - 触摸：滑动（或点击屏幕四向区域）移动高亮；点画面中心 = 确认当前高亮。
//   - BOOT 单击 = 确认；BOOT 双击 = 返回；PWR 短按 = 退格。
// 中文拼音模式：输入字母 -> 候选条出现 -> 左右滑动/点两侧切换候选 -> 中心/BOOT 选字。
class SoftKeyboard {
 public:
  void open(const char* title, const char* initial = "", uint8_t maxLen = 60, bool masked = false);
  void close() { _open = false; }
  bool isOpen() const { return _open; }
  void draw(Canvas& c) const;

  // 返回值：0=无变化 1=画面变化 2=按了 OK，输入完成
  int handleTap(int16_t x, int16_t y);
  int handleSwipe(int16_t dx, int16_t dy);
  int handleConfirm();
  int handleBackspace();
  const char* text() const { return _buf; }
  void setText(const char* s);

 private:
  enum Mode : uint8_t { M_LOW, M_UP, M_NUM, M_SYM, M_CN };
  enum Action : uint8_t { K_CHAR, K_SHIFT, K_MODE, K_SPACE, K_DEL, K_OK, K_LANG, K_UP, K_ABC };
  struct Key { int16_t x, y, w, h; char label[8]; uint8_t action; char ch; };

  bool _open = false;
  bool _masked = false;
  uint8_t _maxLen = 60;
  Mode _mode = M_LOW;
  char _title[64] = {0};
  char _buf[193] = {0};
  uint8_t _len = 0;
  int _sel = 0;
  char _py[16] = {0};        // 当前拼音缓冲
  int _candIdx = 0;          // 候选高亮
  uint16_t _candGrp = 0xFFFF;
  int _candCount = 0;

  int buildKeys(Key* keys, int max) const;
  void setModeSwitch();
  void focusAction(uint8_t action);
  void moveSel(int dx, int dy);
  int activateKey(int idx);
  void updatePinyin();
  bool candidateMode() const { return _mode == M_CN && _py[0] != 0; }
  int moveCandidate(int d);
  int commitCandidate();
  void flushPinyinAsText();
  void appendBytes(const char* s);
};
