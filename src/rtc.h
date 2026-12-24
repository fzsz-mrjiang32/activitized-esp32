#pragma once
#include <time.h>

// PCF85063 最小驱动：只做“读时间 / 写时间”，够 TOTP 用。
// 第一次开机 RTC 里是脏数据（秒寄存器 bit7 = OS 标志），要重设一次。
bool rtcBegin();
bool rtcValid();
bool rtcRead(struct tm& t);
bool rtcWrite(const struct tm& t);
