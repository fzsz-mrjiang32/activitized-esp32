#pragma once
#include <GxEPD2_BW.h>
#include "canvas.h"
#include "config.h"

// 1.54" 200x200，SSD1681 类控制器 -> GxEPD2_154_D67。
// 如果微雪这块 V2 用的是别的驱动（看 wiki 例程里的型号），
// 只改下面这一行类型即可。
typedef GxEPD2_154_D67 Panel;

class EpaperDisplay {
 public:
  void begin();
  // 把 canvas 推到屏上：自动判断全刷还是局刷。返回是否真的刷了。
  bool flush(const Canvas& c, bool forceFull = false);
  void hibernate();

 private:
  GxEPD2_BW<Panel, Panel::HEIGHT> _epd{
      Panel(PIN_EPD_CS, PIN_EPD_DC, PIN_EPD_RST, PIN_EPD_BUSY)};
  Canvas  _prev;            // 上一帧，用来算 diff
  uint8_t _partialCount = 0;
};
