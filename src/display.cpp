#include "display.h"
#include "config.h"

void EpaperDisplay::begin() {
  // 给屏 + 触摸供电
  pinMode(PIN_EPD_EN, OUTPUT);
  digitalWrite(PIN_EPD_EN, HIGH);
  delay(20);

  SPI.begin(PIN_EPD_SCK, -1, PIN_EPD_MOSI, -1);
  _epd.init(115200, true, 2, false);
  _epd.setRotation(0);
  _epd.setFullWindow();
  _epd.fillScreen(GxEPD_WHITE);
  // 首次全刷交给第一次 flush(forceFull=true) 完成，这里不重复刷
  _prev.fillScreen(1);   // 让第一帧 diff 变成整屏
  _partialCount = 0;
}

bool EpaperDisplay::flush(const Canvas& c, bool forceFull) {
  Rect r = forceFull ? Rect{0, 0, SCR_W, SCR_H} : c.diff(_prev);
  if (r.empty()) return false;

  bool full = forceFull ||
              ((int32_t)r.w * r.h > REFRESH_FULL_AREA * SCR_W * SCR_H) ||
              (_partialCount >= REFRESH_PARTIAL_MAX);

  Rect win = full ? Rect{0, 0, SCR_W, SCR_H} : r;
  if (full) _epd.setFullWindow();
  else      _epd.setPartialWindow(win.x, win.y, win.w, win.h);

  // 只推窗口内的像素进 GxEPD2 的缓冲；drawPixel 在局刷模式下会按窗口裁剪
  for (int16_t y = win.y; y < win.y + win.h; y++) {
    for (int16_t x = win.x; x < win.x + win.w; x++) {
      _epd.drawPixel(x, y, c.pixel(x, y) ? GxEPD_BLACK : GxEPD_WHITE);
    }
  }
  _epd.display(!full);   // true = 局刷(0.3~0.4s)，false = 全刷(~2s)

  if (full) _partialCount = 0;
  else      _partialCount++;
  _prev = c;             // 记下这一帧
  return true;
}

void EpaperDisplay::hibernate() {
  _epd.hibernate();
  digitalWrite(PIN_EPD_EN, LOW);   // 断电省电，屏上内容会保留
}
