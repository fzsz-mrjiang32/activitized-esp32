#include "canvas.h"

void Canvas::drawPixel(int16_t x, int16_t y, uint16_t color) {
  if (x < 0 || x >= SCR_W || y < 0 || y >= SCR_H) return;
  uint32_t i = (uint32_t)y * SCR_W + x;
  uint8_t  m = 1 << (7 - (x & 7));
  if (color) _buf[i >> 3] |= m;
  else       _buf[i >> 3] &= ~m;
}

void Canvas::fillScreen(uint16_t color) {
  memset(_buf, color ? 0xFF : 0x00, sizeof(_buf));
}

bool Canvas::pixel(int16_t x, int16_t y) const {
  uint32_t i = (uint32_t)y * SCR_W + x;
  return (_buf[i >> 3] >> (7 - (x & 7))) & 1;
}

Rect Canvas::diff(const Canvas& prev) const {
  Rect r;
  if (memcmp(_buf, prev._buf, sizeof(_buf)) == 0) return r;  // 整屏没变

  int16_t minx = SCR_W, miny = SCR_H, maxx = -1, maxy = -1;
  for (int16_t y = 0; y < SCR_H; y++) {
    for (int16_t x = 0; x < SCR_W; x++) {
      if (pixel(x, y) != prev.pixel(x, y)) {
        if (x < minx) minx = x;
        if (x > maxx) maxx = x;
        if (y < miny) miny = y;
        if (y > maxy) maxy = y;
      }
    }
  }
  r.x = minx; r.y = miny; r.w = maxx - minx + 1; r.h = maxy - miny + 1;
  return r;
}
