#pragma once
#include <Adafruit_GFX.h>
#include <string.h>

#define SCR_W 200
#define SCR_H 200

struct Rect {
  int16_t x = 0, y = 0, w = 0, h = 0;
  bool empty() const { return w <= 0 || h <= 0; }
};

// 1-bit 画布：bit=1 表示黑（有墨），bit=0 表示白。
// 200x200 = 5000 字节，直接放内部 RAM。
// 继承 Adafruit_GFX，所以 setFont / print / fillRect 等都能直接用。
class Canvas : public Adafruit_GFX {
 public:
  Canvas() : Adafruit_GFX(SCR_W, SCR_H) {
    memset(_buf, 0, sizeof(_buf));
    setTextColor(1);
    setTextWrap(false);
  }

  void drawPixel(int16_t x, int16_t y, uint16_t color) override;
  void fillScreen(uint16_t color) override;

  bool pixel(int16_t x, int16_t y) const;
  // 原始位图（每行 25 字节，MSB 在左，1=黑），供显示驱动整帧拷贝
  const uint8_t* raw() const { return _buf; }
  // 与上一帧比较，返回所有不同像素的包围盒；无变化时返回空 Rect
  Rect diff(const Canvas& prev) const;

 private:
  uint8_t _buf[SCR_W * SCR_H / 8];
};
