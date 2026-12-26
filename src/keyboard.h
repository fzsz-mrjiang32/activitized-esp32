#pragma once
#include <Arduino.h>
#include "canvas.h"

// 200x200 屏幕上的全键盘：QWERTY / 大写 / 数字 / 符号 四页。
// 按键太小，不直接点按：改用“高亮 + 方向导航”：
//   - 触摸：滑动（或点击中心以外的上/下/左/右方向）移动高亮；
//           点击画面中心区域 = 按下当前高亮键。
//   - BOOT 单击 = 确认高亮键；BOOT 双击 = 返回；PWR 短按 = 退格。
class SoftKeyboard {
 public:
  void open(const char* title, const char* initial = "", uint8_t maxLen = 48, bool masked = false);
  void close() { _open = false; }
  bool isOpen() const { return _open; }
  void draw(Canvas& c) const;

  // 以下返回：0=无变化 1=画面变化(仍需重绘) 2=按了 OK，输入完成
  int handleTap(int16_t x, int16_t y);     // 中心=确认，其它=按方向移动
  int handleSwipe(int16_t dx, int16_t dy); // 滑动=按方向移动
  int handleConfirm();                     // BOOT 单击 / 确认当前高亮
  int handleBackspace();                   // PWR 短按 = 退格
  const char* text() const { return _buf; }
  void setText(const char* s);

 private:
  enum Mode : uint8_t { M_LOW, M_UP, M_NUM, M_SYM };
  enum Action : uint8_t { K_CHAR, K_SHIFT, K_MODE, K_SPACE, K_DEL, K_OK };
  struct Key { int16_t x, y, w, h; char label[8]; uint8_t action; char ch; };

  bool _open = false;
  bool _masked = false;
  uint8_t _maxLen = 48;
  Mode _mode = M_LOW;
  char _title[44] = {0};
  char _buf[65] = {0};
  uint8_t _len = 0;
  int _sel = 0;

  int buildKeys(Key* keys, int max) const;
  void setModeSwitch();
  int  activateKey(int idx);
  void moveSel(int dx, int dy);
  void focusAction(uint8_t action);
};
