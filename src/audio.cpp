#include "audio.h"
#include "config.h"
#include "bus.h"
#include <Wire.h>
#include <SD_MMC.h>
#include <ESP_I2S.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/queue.h>
#include "minimp3.h"

// 注：minimp3.h 是单头文件解码器（public domain），已放在 src/ 下。

static I2SClass s_i2s(I2S_NUM_0);
static bool     s_hwOpen = false;
static uint32_t s_hwRate = 0;
static uint8_t  s_appliedVol = 255;

static QueueHandle_t s_q = nullptr;
static volatile uint8_t  s_state = MUSIC_IDLE;
static volatile uint32_t s_pos = 0, s_size = 0;
static volatile uint16_t s_rate = 0, s_kbps = 0;
static volatile uint8_t  s_channels = 0;
static volatile uint8_t  s_volume = 70;
static char s_path[160] = {0};

enum { CMD_PLAY = 1, CMD_TOGGLE = 2, CMD_STOP = 3 };
struct Cmd { uint8_t type; char path[160]; };

// ------------------------- ES8311 (I2C) -------------------------
static bool esWrite(uint8_t reg, uint8_t val) {
  if (!busLock(300)) return false;
  Wire.beginTransmission(ES8311_ADDR);
  Wire.write(reg);
  Wire.write(val);
  bool ok = (Wire.endTransmission() == 0);
  busUnlock();
  return ok;
}

static bool esRead(uint8_t reg, uint8_t& val) {
  if (!busLock(300)) return false;
  Wire.beginTransmission(ES8311_ADDR);
  Wire.write(reg);
  bool ok = (Wire.endTransmission(false) == 0);
  if (ok) {
    if (Wire.requestFrom((uint8_t)ES8311_ADDR, (uint8_t)1) == 1) val = Wire.read();
    else ok = false;
  }
  busUnlock();
  return ok;
}

// 官方 es8311.c 的 config_sample：MCLK = 256 * fs 时常见采样率的系数
// 全部是 pre_div=1 / pre_multi=1 / adc_div=1 / dac_div=1 / fs_mode=0 /
// lrck_h=0 / lrck_l=0xff / bclk_div=4，只有 DAC OSR 在 8k/16k 时为 0x20。
static void es8311ConfigRate(uint32_t rate) {
  uint8_t dacOsr = (rate == 8000 || rate == 16000) ? 0x20 : 0x10;
  uint8_t reg = 0;
  esRead(0x02, reg); esWrite(0x02, reg & 0x07);
  esWrite(0x05, 0x00);
  esRead(0x03, reg); esWrite(0x03, (reg & 0x80) | 0x10);
  esRead(0x04, reg); esWrite(0x04, (reg & 0x80) | dacOsr);
  esRead(0x07, reg); esWrite(0x07, reg & 0xC0);
  esWrite(0x08, 0xff);
  esRead(0x06, reg); esWrite(0x06, (reg & 0xE0) | 0x03);
}

static bool es8311Init(uint32_t rate) {
  uint8_t reg = 0;
  esWrite(0x44, 0x08);
  esWrite(0x44, 0x08);
  esWrite(0x01, 0x30);
  esWrite(0x02, 0x00);
  esWrite(0x03, 0x10);
  esWrite(0x16, 0x24);
  esWrite(0x04, 0x10);
  esWrite(0x05, 0x00);
  esWrite(0x0B, 0x00);
  esWrite(0x0C, 0x00);
  esWrite(0x10, 0x1F);
  esWrite(0x11, 0x7F);
  esWrite(0x00, 0x80);
  // slave mode（I2S 主机由 ESP32 提供）
  if (esRead(0x00, reg)) esWrite(0x00, reg & ~0x40);
  // 使用 MCLK、不反相
  esWrite(0x01, 0x3F);
  if (esRead(0x06, reg)) esWrite(0x06, reg & ~0x20);
  esWrite(0x13, 0x10);
  esWrite(0x1B, 0x0A);
  esWrite(0x1C, 0x6A);
  esWrite(0x44, 0x58);

  // set_fs: 16bit + I2S normal
  uint8_t dac = 0, adc = 0;
  esRead(0x09, dac);
  esRead(0x0A, adc);
  dac = (dac & 0xE0) | 0x0C;   // bits[4:0] = 0x0C: 16bit, I2S
  adc = (adc & 0xE0) | 0x0C;
  esWrite(0x09, dac);
  esWrite(0x0A, adc);
  es8311ConfigRate(rate);

  // start（DAC 模式）
  esWrite(0x00, 0x80);
  esWrite(0x01, 0x3F);
  esRead(0x09, dac);
  esRead(0x0A, adc);
  dac &= ~0x40;               // DAC 使能：bit6=0
  adc |= 0x40;
  esWrite(0x09, dac);
  esWrite(0x0A, adc);
  esWrite(0x17, 0xBF);
  esWrite(0x0E, 0x02);
  esWrite(0x12, 0x00);
  esWrite(0x14, 0x1A);
  if (esRead(0x14, reg)) esWrite(0x14, reg & ~0x40);
  esWrite(0x0D, 0x01);
  esWrite(0x15, 0x40);
  esWrite(0x37, 0x08);
  esWrite(0x45, 0x00);
  s_appliedVol = 0;
  uint8_t v = s_volume;
  esWrite(0x32, (uint8_t)((uint16_t)v * 255 / 100));
  s_appliedVol = v;
  return true;
}

static bool hwOpen(uint32_t rate) {
  if (s_hwOpen && s_hwRate == rate) return true;
  if (s_hwOpen) {
    esWrite(0x32, 0);
    digitalWrite(PIN_PA_CTRL, LOW);
    s_i2s.end();
    s_hwOpen = false;
    s_hwRate = 0;
  }
  pinMode(PIN_AUDIO_PWR, OUTPUT);
  digitalWrite(PIN_AUDIO_PWR, LOW);     // 音频电源开（低有效）
  pinMode(PIN_PA_CTRL, OUTPUT);
  digitalWrite(PIN_PA_CTRL, LOW);       // 先关功放
  delay(30);

  s_i2s.setPins(PIN_I2S_BCLK, PIN_I2S_WS, PIN_I2S_DOUT, -1, PIN_I2S_MCLK);
  if (!s_i2s.begin(I2S_MODE_STD, rate, I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO)) {
    digitalWrite(PIN_AUDIO_PWR, HIGH);
    return false;
  }
  delay(10);
  es8311Init(rate);
  digitalWrite(PIN_PA_CTRL, HIGH);      // 开功放
  s_hwOpen = true;
  s_hwRate = rate;
  return true;
}

static void hwClose() {
  if (!s_hwOpen) return;
  esWrite(0x32, 0);
  digitalWrite(PIN_PA_CTRL, LOW);
  s_i2s.end();
  digitalWrite(PIN_AUDIO_PWR, HIGH);    // 关音频电源
  s_hwOpen = false;
  s_hwRate = 0;
}

// ------------------------- 播放任务 -------------------------
static const int BUF_SZ = 16384;

static void audioTask(void*) {
  mp3dec_t* dec = (mp3dec_t*)malloc(sizeof(mp3dec_t));
  int16_t* pcm = (int16_t*)malloc(MINIMP3_MAX_SAMPLES_PER_FRAME * sizeof(int16_t));
  int16_t* out = (int16_t*)malloc(MINIMP3_MAX_SAMPLES_PER_FRAME * 2 * sizeof(int16_t));
  uint8_t* buf = (uint8_t*)malloc(BUF_SZ);
  uint8_t* zero = (uint8_t*)calloc(1, 2048);
  if (!dec || !pcm || !out || !buf || !zero) {
    s_state = MUSIC_ERROR;
    vTaskDelete(nullptr);
    return;
  }

  while (true) {
    Cmd c;
    if (xQueueReceive(s_q, &c, portMAX_DELAY) != pdTRUE) continue;
    if (c.type != CMD_PLAY) continue;

    char curPath[160];
    strncpy(curPath, c.path, sizeof(curPath) - 1);
    curPath[sizeof(curPath) - 1] = 0;
    bool pendingPlay = false;
    char nextPath[160] = {0};

    while (true) {
      File f = SD_MMC.open(curPath, FILE_READ);
      if (!f || f.isDirectory()) {
        s_state = MUSIC_ERROR;
        break;
      }
      strncpy(s_path, curPath, sizeof(s_path) - 1);
      s_path[sizeof(s_path) - 1] = 0;
      s_size = (uint32_t)f.size();
      s_pos = 0;
      s_rate = 0;
      s_kbps = 0;
      s_channels = 0;
      s_appliedVol = 255;
      mp3dec_init(dec);
      s_state = MUSIC_PLAYING;
      bool paused = false;
      bool ended = false;

      // 跳过 ID3v2 标签
      uint8_t hdr[10];
      if (f.read(hdr, 10) == 10 && hdr[0] == 'I' && hdr[1] == 'D' && hdr[2] == '3') {
        uint32_t tagSize = ((uint32_t)(hdr[6] & 0x7F) << 21) |
                           ((uint32_t)(hdr[7] & 0x7F) << 14) |
                           ((uint32_t)(hdr[8] & 0x7F) << 7) |
                           ((uint32_t)(hdr[9] & 0x7F));
        uint32_t skip = 10 + tagSize + ((hdr[5] & 0x10) ? 10 : 0);
        if (skip < s_size) f.seek(skip);
      } else {
        f.seek(0);
      }

      int offset = 0, bytes = 0;
      bool eof = false;

      auto refill = [&]() {
        if (eof) return;
        if (offset > 0) {
          memmove(buf, buf + offset, bytes);
          offset = 0;
        }
        if (bytes < BUF_SZ) {
          int n = f.read(buf + bytes, BUF_SZ - bytes);
          if (n > 0) bytes += n;
          else { eof = true; return; }
        }
        if (f.position() >= s_size) eof = true;
      };

      while (true) {
        // 1. 处理控制命令
        Cmd cx;
        bool stopReq = false;
        while (xQueueReceive(s_q, &cx, 0) == pdTRUE) {
          if (cx.type == CMD_STOP) stopReq = true;
          else if (cx.type == CMD_PLAY) {
            pendingPlay = true;
            strncpy(nextPath, cx.path, sizeof(nextPath) - 1);
            nextPath[sizeof(nextPath) - 1] = 0;
          } else if (cx.type == CMD_TOGGLE) {
            paused = !paused;
            s_state = paused ? MUSIC_PAUSED : MUSIC_PLAYING;
          }
        }
        if (stopReq || pendingPlay) break;

        // 2. 暂停：持续写静音，避免 I2S DMA 循环播放最后一个 buffer 产生噪声
        if (paused) {
          if (s_hwOpen) s_i2s.write(zero, 2048);
          else vTaskDelay(pdMS_TO_TICKS(10));
          continue;
        }

        // 3. 补数据
        if (!eof && bytes < BUF_SZ / 2) refill();
        if (bytes == 0) {
          if (eof) { ended = true; break; }
          continue;
        }

        // 4. 解码一帧
        mp3dec_frame_info_t mi;
        int samples = mp3dec_decode_frame(dec, buf + offset, bytes, pcm, &mi);
        if (mi.frame_bytes <= 0) {
          if (eof) { ended = true; break; }
          if (bytes == BUF_SZ) { offset++; bytes--; }  // 整块无同步字，跳 1 字节
          continue;
        }
        offset += mi.frame_bytes;
        bytes -= mi.frame_bytes;
        uint32_t posNow = (uint32_t)f.position();
        s_pos = posNow > (uint32_t)bytes ? posNow - (uint32_t)bytes : 0;
        s_rate = (uint16_t)mi.hz;
        s_kbps = (uint16_t)mi.bitrate_kbps;
        s_channels = (uint8_t)mi.channels;

        if (samples <= 0 || mi.hz <= 0) continue;

        if (!hwOpen((uint32_t)mi.hz)) {
          s_state = MUSIC_ERROR;
          break;
        }
        // 音量变化即时生效
        uint8_t vol = s_volume;
        if (vol != s_appliedVol) {
          esWrite(0x32, (uint8_t)((uint16_t)vol * 255 / 100));
          s_appliedVol = vol;
        }

        int nOut = 0;
        if (mi.channels == 1) {
          for (int i = 0; i < samples; i++) {
            out[2 * i] = pcm[i];
            out[2 * i + 1] = pcm[i];
          }
          nOut = samples * 2;
        } else {
          nOut = samples * mi.channels;
          if (nOut > MINIMP3_MAX_SAMPLES_PER_FRAME) nOut = MINIMP3_MAX_SAMPLES_PER_FRAME;
          memcpy(out, pcm, (size_t)nOut * sizeof(int16_t));
        }
        s_i2s.write((const uint8_t*)out, (size_t)nOut * sizeof(int16_t));
      }

      if (!pendingPlay) {
        if (!(s_state == MUSIC_ERROR)) s_state = MUSIC_IDLE;
      }
      (void)ended;
      f.close();
      hwClose();
      if (pendingPlay) {
        pendingPlay = false;
        strncpy(curPath, nextPath, sizeof(curPath) - 1);
        curPath[sizeof(curPath) - 1] = 0;
        continue;
      }
      break;
    }
  }
}

// ------------------------- 对外接口 -------------------------
void musicInit() {
  if (s_q) return;
  s_q = xQueueCreate(4, sizeof(Cmd));
  xTaskCreatePinnedToCore(audioTask, "music", 14 * 1024, nullptr, 2, nullptr, 0);
}

void musicPlay(const char* path) {
  if (!s_q || !path) return;
  // 立即更新路径/状态，UI 紧接着 push 音乐 App 时能直接进播放页
  strncpy(s_path, path, sizeof(s_path) - 1);
  s_path[sizeof(s_path) - 1] = 0;
  s_pos = 0;
  s_state = MUSIC_PLAYING;
  Cmd c{CMD_PLAY, {0}};
  strncpy(c.path, path, sizeof(c.path) - 1);
  xQueueSend(s_q, &c, 0);
}

void musicTogglePause() {
  if (!s_q) return;
  // 先翻转对外状态，UI 立刻重绘不用等播放任务下一次循环
  if (s_state == MUSIC_PLAYING) s_state = MUSIC_PAUSED;
  else if (s_state == MUSIC_PAUSED) s_state = MUSIC_PLAYING;
  Cmd c{CMD_TOGGLE, {0}};
  xQueueSend(s_q, &c, 0);
}

void musicStop() {
  if (!s_q) return;
  Cmd c{CMD_STOP, {0}};
  xQueueSend(s_q, &c, 0);
}

void musicSetVolume(uint8_t vol) {
  s_volume = vol > 100 ? 100 : vol;
}

uint8_t musicGetVolume() { return s_volume; }

void musicGetInfo(MusicInfo& out) {
  out.state = s_state;
  out.pos = s_pos;
  out.size = s_size;
  out.rate = s_rate;
  out.kbps = s_kbps;
  out.channels = s_channels;
  out.volume = s_volume;
  strncpy(out.path, s_path, sizeof(out.path) - 1);
  out.path[sizeof(out.path) - 1] = 0;
}
