#pragma once
// Waveshare ESP32-S3-Touch-ePaper-1.54 (V2) 引脚定义
// 来源：docs.waveshare.com/ESP32-S3-ePaper-1.54 的 Interface Introduction 表格
// 换板子时只改这一个文件。

// ---- e-Paper (SPI) ----
#define PIN_EPD_EN    6    // EPD3V3 EN，拉高给屏和触摸供电
#define PIN_EPD_BUSY  8
#define PIN_EPD_RST   9
#define PIN_EPD_DC    10
#define PIN_EPD_CS    11
#define PIN_EPD_SCK   12
#define PIN_EPD_MOSI  13

// ---- 触摸 FT6336 + RTC PCF85063 共用 I2C ----
#define PIN_TP_SDA    47
#define PIN_TP_SCL    48
#define PIN_TP_INT    21
#define PIN_TP_RST    7
#define FT6336_ADDR   0x38
#define PCF85063_ADDR 0x51

// ---- 按键 ----
#define PIN_KEY_BOOT  0    // BOOT 键，低电平有效，本示例里当“返回”

// ---- 触摸坐标修正（不同批次可能方向不同，改这三个宏即可）----
// 触摸原始坐标 0..199 映射到屏幕 0..199；若方向反了把对应宏改成 1。
#define TOUCH_SWAP_XY  0
#define TOUCH_INVERT_X 0
#define TOUCH_INVERT_Y 0

// ---- 刷屏策略 ----
#define REFRESH_FULL_AREA  0.35   // 脏矩形面积超过整屏 35% 就走全刷
#define REFRESH_PARTIAL_MAX 12    // 连续局刷次数上限，超过强制全刷去残影
