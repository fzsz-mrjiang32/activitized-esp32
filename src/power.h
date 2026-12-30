#pragma once
#include <Arduino.h>

// 电池：ADC1_CH3(GPIO4) 读 1/2 分压（官方 01_ADC_Test）
// 非线性 OCV 曲线 + 中值/EMA 滤波 + 充电检测 + 百分比限速，避免跳变。
void powerInit();
void powerLoop();                    // 主循环调用（内部每 500ms 采样一次）
uint16_t powerBatteryMilliVolts();   // 滤波后的电池端电压 mV
uint8_t  powerBatteryPercent();      // 0..100（平滑后的显示值）
bool     powerCharging();            // 是否检测到正在充电

// 定时关机（分钟；0 = 取消）。到点后 powerShutdownDue() 为真，由主循环执行完整关机流程。
void     powerSetShutdownMinutes(uint32_t minutes);
uint32_t powerShutdownMinutes();
uint32_t powerShutdownRemainingMs();
bool     powerShutdownDue();
