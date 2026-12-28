#include "display.h"

// ===================== 官方波形 LUT（逐字节照抄） =====================
// 来源：waveshareteam/ESP32-S3-ePaper-1.54
//       02_Example/Arduino/07_BATT_PWR_Test/src/display/epaper_driver_bsp.cpp
static const uint8_t WF_Full_1IN54[159] = {
    0x80, 0x48, 0x40, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0,
    0x40, 0x48, 0x80, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0,
    0x80, 0x48, 0x40, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0,
    0x40, 0x48, 0x80, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0,
    0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0,
    0xA, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0,
    0x8, 0x1, 0x0, 0x8, 0x1, 0x0, 0x2,
    0xA, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0,
    0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0,
    0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0,
    0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0,
    0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0,
    0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0,
    0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0,
    0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0,
    0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0,
    0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0,
    0x22, 0x22, 0x22, 0x22, 0x22, 0x22, 0x0, 0x0, 0x0,
    0x22, 0x17, 0x41, 0x0, 0x32, 0x20
};

static const uint8_t WF_PARTIAL_1IN54_0[159] = {
    0x0, 0x40, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0,
    0x80, 0x80, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0,
    0x40, 0x40, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0,
    0x0, 0x80, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0,
    0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0,
    0xF, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0,
    0x1, 0x1, 0x0, 0x0, 0x0, 0x0, 0x0,
    0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0,
    0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0,
    0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0,
    0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0,
    0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0,
    0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0,
    0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0,
    0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0,
    0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0,
    0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0,
    0x22, 0x22, 0x22, 0x22, 0x22, 0x22, 0x0, 0x0, 0x0,
    0x02, 0x17, 0x41, 0xB0, 0x32, 0x28,
};

// ============================ 底层 SPI ============================
void EpaperDisplay::sendCmd(uint8_t cmd) {
  digitalWrite(PIN_EPD_DC, LOW);
  digitalWrite(PIN_EPD_CS, LOW);
  SPI.transfer(cmd);
  digitalWrite(PIN_EPD_CS, HIGH);
}

void EpaperDisplay::sendData(uint8_t data) {
  digitalWrite(PIN_EPD_DC, HIGH);
  digitalWrite(PIN_EPD_CS, LOW);
  SPI.transfer(data);
  digitalWrite(PIN_EPD_CS, HIGH);
}

void EpaperDisplay::writeBytes(const uint8_t* data, int len) {
  digitalWrite(PIN_EPD_DC, HIGH);
  digitalWrite(PIN_EPD_CS, LOW);
  SPI.writeBytes(data, (uint32_t)len);
  digitalWrite(PIN_EPD_CS, HIGH);
}

// 官方 read_busy(): LOW=idle, HIGH=busy
void EpaperDisplay::readBusy(uint32_t timeoutMs) {
  uint32_t t0 = millis();
  while (digitalRead(PIN_EPD_BUSY) == HIGH) {
    if (millis() - t0 >= timeoutMs) {
      Serial.printf("[epd] WARN busy timeout %lums\n", (unsigned long)(millis() - t0));
      return;
    }
    delay(5);
  }
}

// ====================== 控制器命令序列（照抄官方） ======================
void EpaperDisplay::setWindows(uint16_t xs, uint16_t ys, uint16_t xe, uint16_t ye) {
  sendCmd(0x44);              // SET_RAM_X_ADDRESS_START_END_POSITION
  sendData((xs >> 3) & 0xFF);
  sendData((xe >> 3) & 0xFF);

  sendCmd(0x45);              // SET_RAM_Y_ADDRESS_START_END_POSITION
  sendData(ys & 0xFF);
  sendData((ys >> 8) & 0xFF);
  sendData(ye & 0xFF);
  sendData((ye >> 8) & 0xFF);
}

void EpaperDisplay::setCursor(uint16_t xs, uint16_t ys) {
  sendCmd(0x4E);              // SET_RAM_X_ADDRESS_COUNTER
  sendData(xs & 0xFF);

  sendCmd(0x4F);              // SET_RAM_Y_ADDRESS_COUNTER
  sendData(ys & 0xFF);
  sendData((ys >> 8) & 0xFF);
}

void EpaperDisplay::setLut(const uint8_t* lut) {
  sendCmd(0x32);
  writeBytes(lut, 153);
  readBusy();

  sendCmd(0x3f);
  sendData(lut[153]);

  sendCmd(0x03);
  sendData(lut[154]);

  sendCmd(0x04);
  sendData(lut[155]);
  sendData(lut[156]);
  sendData(lut[157]);

  sendCmd(0x2c);
  sendData(lut[158]);
}

void EpaperDisplay::turnOnDisplay() {
  sendCmd(0x22);
  sendData(0xC7);
  sendCmd(0x20);
  readBusy();
}

void EpaperDisplay::turnOnDisplayPart() {
  sendCmd(0x22);
  sendData(0xCF);
  sendCmd(0x20);
  readBusy();
}

void EpaperDisplay::epdInit() {
  digitalWrite(PIN_EPD_RST, HIGH);
  delay(50);
  digitalWrite(PIN_EPD_RST, LOW);
  delay(20);
  digitalWrite(PIN_EPD_RST, HIGH);
  delay(50);

  readBusy();
  sendCmd(0x12);              // SWRESET
  readBusy();

  sendCmd(0x01);              // Driver output control
  sendData(0xC7);
  sendData(0x00);
  sendData(0x01);

  sendCmd(0x11);              // data entry mode
  sendData(0x01);

  setWindows(0, SCR_W - 1, SCR_H - 1, 0);

  sendCmd(0x3C);              // BorderWavefrom
  sendData(0x01);

  sendCmd(0x18);
  sendData(0x80);

  sendCmd(0x22);              // Load Temperature and waveform setting
  sendData(0xB1);
  sendCmd(0x20);

  setCursor(0, SCR_H - 1);
  readBusy();

  setLut(WF_Full_1IN54);
}

void EpaperDisplay::initPartial() {
  digitalWrite(PIN_EPD_RST, HIGH);
  delay(50);
  digitalWrite(PIN_EPD_RST, LOW);
  delay(20);
  digitalWrite(PIN_EPD_RST, HIGH);
  delay(50);

  readBusy();

  setLut(WF_PARTIAL_1IN54_0);

  sendCmd(0x37);
  sendData(0x00);
  sendData(0x00);
  sendData(0x00);
  sendData(0x00);
  sendData(0x00);
  sendData(0x40);
  sendData(0x00);
  sendData(0x00);
  sendData(0x00);
  sendData(0x00);

  sendCmd(0x3C);              // BorderWavefrom
  sendData(0x80);

  sendCmd(0x22);
  sendData(0xC0);
  sendCmd(0x20);
  readBusy();
}

// 全刷 + 同时写入 old/new RAM 作为局刷基准图（官方 EPD_DisplayPartBaseImage）
void EpaperDisplay::displayBaseImage() {
  sendCmd(0x24);
  writeBytes(_buf, kBufBytes);
  sendCmd(0x26);
  writeBytes(_buf, kBufBytes);
  turnOnDisplay();
}

// 局刷（官方 EPD_DisplayPart）：整帧 0x24 写入 + 0x22 0xCF，约 0.3s
void EpaperDisplay::displayPart() {
  sendCmd(0x24);
  writeBytes(_buf, kBufBytes);
  turnOnDisplayPart();
}

// ============================== 对外接口 ==============================
void EpaperDisplay::begin() {
  // 给屏 + 触摸供电（EPD3V3 EN 低有效：LOW 开屏，HIGH 关屏）
  pinMode(PIN_EPD_EN, OUTPUT);
  digitalWrite(PIN_EPD_EN, LOW);
  delay(20);

  pinMode(PIN_EPD_CS, OUTPUT);
  pinMode(PIN_EPD_DC, OUTPUT);
  pinMode(PIN_EPD_RST, OUTPUT);
  pinMode(PIN_EPD_BUSY, INPUT);
  digitalWrite(PIN_EPD_CS, HIGH);
  digitalWrite(PIN_EPD_DC, HIGH);
  digitalWrite(PIN_EPD_RST, HIGH);

  SPI.begin(PIN_EPD_SCK, -1, PIN_EPD_MOSI, -1);
  SPI.beginTransaction(_spi);

  epdInit();
  memset(_buf, 0xFF, sizeof(_buf));   // 全白
  _partialReady = false;
}

bool EpaperDisplay::flush(const Canvas& c, bool forceFull) {
  uint32_t t0 = millis();

  // Canvas: 1=黑 0=白；面板 RAM: 1=白 0=黑，逐字节取反
  const uint8_t* src = c.raw();
  for (int i = 0; i < kBufBytes; i++) _buf[i] = (uint8_t)~src[i];

  if (forceFull || !_partialReady) {
    displayBaseImage();               // 开机第一帧：全刷并写入 old RAM 基准
    initPartial();                    // 切官方局刷 LUT/波形
    _partialReady = true;
    Serial.printf("[epd] full(base) in %lums\n", (unsigned long)(millis() - t0));
  } else {
    displayPart();                    // 每次刷新（含切页）都走局刷，无闪屏
    Serial.printf("[epd] part %dx%d in %lums\n", SCR_W, SCR_H,
                  (unsigned long)(millis() - t0));
  }
  return true;
}

void EpaperDisplay::flushFullAndSleep(const Canvas& c) {
  uint32_t t0 = millis();

  // 开机之后屏一直工作在局刷 LUT + 0x37 局刷模式；这里不能直接调用
  // displayBaseImage()：那样 0xC7 会沿用局刷波形，加上随后又做 initPartial()
  // 复位触发一次 0xC0，屏幕经常只刷了一部分就被断电（关机后屏保没刷完）。
  // 正确做法：先重新初始化回完整波形（epdInit 内含硬件复位 + 全刷 LUT），
  // 再写新旧 RAM 做全刷，最后直接让面板深睡，不再切回局刷。
  digitalWrite(PIN_EPD_EN, LOW);    // 确保屏供电
  delay(10);
  epdInit();

  const uint8_t* src = c.raw();
  for (int i = 0; i < kBufBytes; i++) _buf[i] = (uint8_t)~src[i];

  displayBaseImage();               // 0x24/0x26 写入 + 0x22 0xC7 全刷，内部 readBusy 阻塞等待
  _partialReady = false;
  delay(20);                        // 刷新完成后给电荷泵/面板留一点收尾时间
  hibernate();                      // 0x10 0x01 深睡 + 关闭 EPD 供电
  delay(30);

  Serial.printf("[epd] full(poweroff) in %lums\n", (unsigned long)(millis() - t0));
}

void EpaperDisplay::hibernate() {
  sendCmd(0x10);              // Deep sleep
  sendData(0x01);
  delay(20);                  // 等深睡命令被面板接收再断电
  digitalWrite(PIN_EPD_EN, HIGH);   // 断电省电（高电平关屏），屏上内容会保留
}
