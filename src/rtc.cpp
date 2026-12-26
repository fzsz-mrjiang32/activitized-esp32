#include "rtc.h"
#include <Wire.h>
#include "config.h"
#include "bus.h"
#include <string.h>

static uint8_t bcd2bin(uint8_t v) { return (v >> 4) * 10 + (v & 0x0F); }
static uint8_t bin2bcd(uint8_t v) { return ((v / 10) << 4) | (v % 10); }
static bool bcdValid(uint8_t v) { return ((v >> 4) <= 9) && ((v & 0x0F) <= 9); }

bool rtcBegin() {
  busLock();
  Wire.beginTransmission(PCF85063_ADDR);
  if (Wire.endTransmission() != 0) { busUnlock(); return false; }

  // Control_1: STOP(bit5)=0 振荡器运行、12/24(bit1)=0 24 小时制
  Wire.beginTransmission(PCF85063_ADDR);
  Wire.write(0x00);
  if (Wire.endTransmission(false) != 0) { busUnlock(); return false; }
  if (Wire.requestFrom((uint8_t)PCF85063_ADDR, (uint8_t)1) != 1) { busUnlock(); return false; }
  uint8_t ctrl = Wire.read();
  uint8_t want = ctrl & ~((1 << 5) | (1 << 1));
  if (want != ctrl) {
    Wire.beginTransmission(PCF85063_ADDR);
    Wire.write(0x00);
    Wire.write(want);
    bool ok = (Wire.endTransmission() == 0);
    busUnlock();
    return ok;
  }
  busUnlock();
  return true;
}

bool rtcValid() {
  busLock();
  Wire.beginTransmission(PCF85063_ADDR);
  Wire.write(0x04);
  if (Wire.endTransmission(false) != 0) { busUnlock(); return false; }
  if (Wire.requestFrom((uint8_t)PCF85063_ADDR, (uint8_t)1) != 1) { busUnlock(); return false; }
  bool ok = (Wire.read() & 0x80) == 0;
  busUnlock();
  return ok;
}

bool rtcRead(struct tm& t) {
  busLock();
  Wire.beginTransmission(PCF85063_ADDR);
  Wire.write(0x04);
  if (Wire.endTransmission(false) != 0) { busUnlock(); return false; }
  if (Wire.requestFrom((uint8_t)PCF85063_ADDR, (uint8_t)7) != 7) { busUnlock(); return false; }
  uint8_t s = Wire.read(), m = Wire.read(), h = Wire.read();
  uint8_t d = Wire.read();
  (void)Wire.read();                      // weekday
  uint8_t mo = Wire.read(), y = Wire.read();
  busUnlock();

  m &= 0x7F; h &= 0x3F; d &= 0x3F; mo &= 0x1F;
  if (!bcdValid(s) || !bcdValid(m) || !bcdValid(h) ||
      !bcdValid(d) || !bcdValid(mo) || !bcdValid(y)) return false;

  int sec = bcd2bin(s), min = bcd2bin(m), hour = bcd2bin(h);
  int mday = bcd2bin(d), mon = bcd2bin(mo), year = bcd2bin(y);
  if (sec > 59 || min > 59 || hour > 23 || mday < 1 || mday > 31 ||
      mon < 1 || mon > 12) return false;

  memset(&t, 0, sizeof(t));
  t.tm_sec  = sec;
  t.tm_min  = min;
  t.tm_hour = hour;
  t.tm_mday = mday;
  t.tm_mon  = mon - 1;
  t.tm_year = 2000 + year - 1900;
  return true;
}

bool rtcWrite(const struct tm& t) {
  uint8_t buf[8];
  buf[0] = 0x04;
  buf[1] = bin2bcd(t.tm_sec);
  buf[2] = bin2bcd(t.tm_min);
  buf[3] = bin2bcd(t.tm_hour);
  buf[4] = bin2bcd(t.tm_mday);
  buf[5] = 0;
  buf[6] = bin2bcd(t.tm_mon + 1);
  buf[7] = bin2bcd(t.tm_year + 1900 - 2000);
  busLock();
  Wire.beginTransmission(PCF85063_ADDR);
  Wire.write(buf, 8);
  bool ok = (Wire.endTransmission() == 0);
  busUnlock();
  return ok;
}
