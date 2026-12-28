#pragma once
#include <Arduino.h>
#include <SPI.h>
#include "canvas.h"
#include "config.h"

// 1.54" 200x200 SSD1681 黑白墨水屏。
// 驱动逐条移植自微雪官方 ESP32-S3-ePaper-1.54 仓库
// (02_Example/Arduino/*/src/display/epaper_driver_bsp.cpp)：
//   - 相同的初始化序列、全刷/局刷 LUT、0x37 / 0x3C / 0x22 波形命令
//   - 开机第一帧做一次全刷建立 base image，之后每次刷新（包括整页切换）
//     都走官方 EPD_DisplayPart()：0x24 写帧 + 0x22 0xCF 局刷，约 0.3s，
//     不会再有全刷那种黑白闪屏。
class EpaperDisplay {
 public:
  void begin();
  // 把 canvas 推到屏上。首次调用（或 forceFull=true）做全刷 base image
  // 并切到局刷模式，之后都是 0.3s 局刷。返回是否真的刷了。
  bool flush(const Canvas& c, bool forceFull = false);
  // 关机/深睡专用：当前处于局刷模式，先重新初始化恢复全刷 LUT/波形，
  // 写 0x24+0x26 做一次真正的全刷并阻塞等 BUSY 结束，再让面板进深睡。
  // 必须在切断电池锁存（PIN_VBAT_CTRL=LOW）之前调用。
  void flushFullAndSleep(const Canvas& c);
  void hibernate();

 private:
  static const int kBufBytes = SCR_W * SCR_H / 8;   // 5000
  uint8_t _buf[kBufBytes];      // 面板 RAM 布局：1=白 0=黑
  bool _partialReady = false;
  SPISettings _spi{40000000, MSBFIRST, SPI_MODE0};

  void sendCmd(uint8_t cmd);
  void sendData(uint8_t data);
  void writeBytes(const uint8_t* data, int len);
  void readBusy(uint32_t timeoutMs = 10000);
  void setWindows(uint16_t xs, uint16_t ys, uint16_t xe, uint16_t ye);
  void setCursor(uint16_t xs, uint16_t ys);
  void setLut(const uint8_t* lut);
  void turnOnDisplay();
  void turnOnDisplayPart();
  void epdInit();
  void initPartial();
  void displayBaseImage();
  void displayPart();
};
