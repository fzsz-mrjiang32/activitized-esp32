#pragma once
#include <Arduino.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>

// 共享 I2C 总线锁：触摸(主循环)、RTC(主循环)、ES8311(音频任务) 都会访问
// GPIO47/48 上的器件，Wire 不是线程安全的，统一用这把递归锁串行化。
void busInit();
bool busLock(uint32_t timeoutMs = 200);
void busUnlock();
