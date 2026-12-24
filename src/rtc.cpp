#include "rtc.h"
#include <Wire.h>
#include "config.h"
#include <string.h>

static uint8_t bcd2bin(uint8_t v) { return (v >> 4) * 10 + (v & 0x0F); }
static uint8_t bin2bcd(uint8_t v) { return ((v / 10) << 4) | (v % 10); }

bool rtcBegin() {
  Wire.beginTransmission(PCF85063_ADDR);
  return Wire.endTransmission() == 0;
}

bool rtcValid() {
  Wire.beginTransmission(PCF85063_ADDR);
  Wire.write(0x04);
  if (Wire.endTransmission(false) != 0) return false;
  if (Wire.requestFrom((uint8_t)PCF85063_ADDR, (uint8_t)1) != 1) return false;
  return (Wire.read() & 0x80) == 0;   // OS 位为 1 表示晶振停过，时间不可信
}

bool rtcRead(struct tm& t) {
  Wire.beginTransmission(PCF85063_ADDR);
  Wire.write(0x04);
  if (Wire.endTransmission(false) != 0) return false;
  if (Wire.requestFrom((uint8_t)PCF85063_ADDR, (uint8_t)7) != 7) return false;
  uint8_t s = Wire.read(), m = Wire.read(), h = Wire.read();
  uint8_t d = Wire.read(), wd = Wire.read(), mo = Wire.read(), y = Wire.read();
  memset(&t, 0, sizeof(t));
  t.tm_sec  = bcd2bin(s);
  t.tm_min  = bcd2bin(m & 0x7F);
  t.tm_hour = bcd2bin(h & 0x3F);
  t.tm_mday = bcd2bin(d & 0x3F);
  t.tm_mon  = bcd2bin(mo & 0x1F) - 1;
  t.tm_year = 2000 + bcd2bin(y) - 1900;
  return true;
}

bool rtcWrite(const struct tm& t) {
  uint8_t buf[8];
  buf[0] = 0x04;
  buf[1] = bin2bcd(t.tm_sec);            // bit7=0 顺手清掉 OS
  buf[2] = bin2bcd(t.tm_min);
  buf[3] = bin2bcd(t.tm_hour);
  buf[4] = bin2bcd(t.tm_mday);
  buf[5] = 0;
  buf[6] = bin2bcd(t.tm_mon + 1);
  buf[7] = bin2bcd(t.tm_year + 1900 - 2000);
  Wire.beginTransmission(PCF85063_ADDR);
  Wire.write(buf, 8);
  return Wire.endTransmission() == 0;
}
