#pragma once
#include <Arduino.h>

// 电池：ADC1_CH3(GPIO4) 读 1/2 分压，官方 01_ADC_Test 做法
void powerInit();
uint16_t powerBatteryMilliVolts();   // 电池端电压 mV
uint8_t  powerBatteryPercent();      // 0..100（3.3V=0%, 4.2V=100%）
