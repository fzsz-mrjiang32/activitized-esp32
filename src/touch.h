#pragma once
#include <Wire.h>
#include "config.h"

// FT6336 只做“点一下”：检测按下沿，不需要 INT 脚、不需要手势。
// 读的是 P1_XH/P1_XL/P1_YH/P1_YL（FT6336 兼容 FT6x36 的寄存器布局）。
class Touch {
 public:
  bool begin();
  // 返回 true 表示刚按下（一次按压只返回一次），坐标已映射到 0..199
  bool readTap(int16_t& x, int16_t& y);

 private:
  bool _down = false;
};
