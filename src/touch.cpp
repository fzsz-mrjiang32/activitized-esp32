#include "touch.h"
#include "canvas.h"

bool Touch::begin() {
  pinMode(PIN_TP_RST, OUTPUT);
  digitalWrite(PIN_TP_RST, LOW);
  delay(5);
  digitalWrite(PIN_TP_RST, HIGH);
  delay(50);

  Wire.begin(PIN_TP_SDA, PIN_TP_SCL, 400000);
  Wire.beginTransmission(FT6336_ADDR);
  return Wire.endTransmission() == 0;
}

bool Touch::readTap(int16_t& x, int16_t& y) {
  Wire.beginTransmission(FT6336_ADDR);
  Wire.write(0x02);                       // TD_STATUS
  if (Wire.endTransmission(false) != 0) return false;
  if (Wire.requestFrom((uint8_t)FT6336_ADDR, (uint8_t)5) != 5) return false;

  uint8_t n  = Wire.read() & 0x0F;        // 触摸点数
  uint8_t xh = Wire.read();
  uint8_t xl = Wire.read();
  uint8_t yh = Wire.read();
  uint8_t yl = Wire.read();

  int16_t rx = ((xh & 0x0F) << 8) | xl;
  int16_t ry = ((yh & 0x0F) << 8) | yl;

  bool down = n > 0;
  bool edge = down && !_down;             // 只在按下的那一刻触发
  _down = down;
  if (!edge) return false;

#if TOUCH_SWAP_XY
  int16_t t = rx; rx = ry; ry = t;
#endif
#if TOUCH_INVERT_X
  rx = (SCR_W - 1) - rx;
#endif
#if TOUCH_INVERT_Y
  ry = (SCR_H - 1) - ry;
#endif

  x = constrain(rx, 0, SCR_W - 1);
  y = constrain(ry, 0, SCR_H - 1);
  return true;
}
