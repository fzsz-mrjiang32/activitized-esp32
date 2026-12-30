#include "audio.h"
#include "config.h"
#include "bus.h"
#include <Wire.h>
#include <SD_MMC.h>
#include <ESP_I2S.h>
#include <WiFi.h>
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include <esp_heap_caps.h>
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
static volatile bool     s_stream = false;
static volatile uint32_t s_elapsedMs = 0, s_totalMs = 0;
static char s_path[160] = {0};
static char s_title[96] = {0};

static volatile uint8_t  s_dlState = DL_IDLE;
static volatile uint32_t s_dlBytes = 0, s_dlTotal = 0;
static char s_dlPath[160] = {0};

enum { CMD_PLAY = 1, CMD_TOGGLE = 2, CMD_STOP = 3 };
struct Cmd {
  uint8_t type;
  uint8_t isStream;
  uint32_t totalMs;
  char path[160];
  char title[96];
};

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
  if (esRead(0x00, reg)) esWrite(0x00, reg & ~0x40);
  esWrite(0x01, 0x3F);
  if (esRead(0x06, reg)) esWrite(0x06, reg & ~0x20);
  esWrite(0x13, 0x10);
  esWrite(0x1B, 0x0A);
  esWrite(0x1C, 0x6A);
  esWrite(0x44, 0x58);

  uint8_t dac = 0, adc = 0;
  esRead(0x09, dac);
  esRead(0x0A, adc);
  dac = (dac & 0xE0) | 0x0C;
  adc = (adc & 0xE0) | 0x0C;
  esWrite(0x09, dac);
  esWrite(0x0A, adc);
  es8311ConfigRate(rate);

  esWrite(0x00, 0x80);
  esWrite(0x01, 0x3F);
  esRead(0x09, dac);
  esRead(0x0A, adc);
  dac &= ~0x40;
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

// ------------------------- 音源（本地文件 / HTTPS 流） -------------------------
// 所有字段都在堆上分配（AudioSrc 本身由任务 new 出来），避免 TLS + HTTPClient
// 的大对象压在音频任务栈上导致 Stack canary / 崩溃。
struct AudioSrc {
  bool isUrl = false;
  bool eof = false;
  bool opened = false;
  File file;
  WiFiClientSecure secure;
  WiFiClient plain;
  HTTPClient http;
  NetworkClient* stream = nullptr;
  uint32_t total = 0;
  uint32_t pos = 0;
  uint8_t pending[16];
  int pendingLen = 0;
  int pendingPos = 0;

  static bool isHttps(const String& u) { return u.startsWith("https://"); }
  static bool isHttpOrHttps(const String& u) { return isHttps(u); }

  static String resolveLocation(const String& base, const String& loc) {
    if (loc.startsWith("https://")) return loc;
    if (loc.startsWith("http://")) return String();   // 全 HTTPS：拒绝明文跳转
    if (loc.startsWith("//")) return String("https:") + loc;
    if (loc.startsWith("/")) {
      int schemeEnd = base.indexOf("://");
      int slash = schemeEnd >= 0 ? base.indexOf('/', schemeEnd + 3) : -1;
      String origin = slash > 0 ? base.substring(0, slash) : base;
      return origin + loc;
    }
    int schemeEnd = base.indexOf("://");
    int slash = base.lastIndexOf('/');
    return (schemeEnd >= 0 && slash > schemeEnd + 2 ? base.substring(0, slash + 1) : base + "/") + loc;
  }

  bool open(const char* path, bool url, bool skipId3 = true) {
    isUrl = url;
    eof = false;
    opened = false;
    pendingLen = pendingPos = 0;
    pos = 0;
    total = 0;
    if (!path) return false;
    if (!url) {
      file = SD_MMC.open(path, FILE_READ);
      if (!file || file.isDirectory()) { if (file) file.close(); return false; }
      total = (uint32_t)file.size();
      if (total < 16) { file.close(); return false; }
      uint8_t hdr[10];
      if (skipId3 && file.read(hdr, 10) == 10 && hdr[0] == 'I' && hdr[1] == 'D' && hdr[2] == '3') {
        uint32_t tagSize = ((uint32_t)(hdr[6] & 0x7F) << 21) |
                           ((uint32_t)(hdr[7] & 0x7F) << 14) |
                           ((uint32_t)(hdr[8] & 0x7F) << 7) |
                           ((uint32_t)(hdr[9] & 0x7F));
        uint32_t skip = 10 + tagSize + ((hdr[5] & 0x10) ? 10 : 0);
        if (skip < total) file.seek(skip);
        else { file.close(); return false; }
      } else {
        file.seek(0);
      }
      pos = 0;
      opened = true;
      return true;
    }

    String cur(path);
    if (!isHttpOrHttps(cur)) {
      Serial.printf("[music] invalid stream url: %s\n", cur.c_str());
      return false;
    }
    if (WiFi.status() != WL_CONNECTED) return false;

    // 手动跟随重定向（音频 CDN 可能为 http://），最多 4 跳
    int code = 0;
    const char* collectKeys[] = {"Location", "Content-Type"};
    for (int hop = 0; hop < 4; hop++) {
      bool useTls = isHttps(cur);
      http.setTimeout(8000);
      http.setFollowRedirects(HTTPC_DISABLE_FOLLOW_REDIRECTS);
      http.setReuse(false);
      bool begun = false;
      if (useTls) {
        secure.setInsecure();
        secure.setTimeout(6000);
        begun = http.begin(secure, cur);
      } else {
        plain.setTimeout(6000);
        begun = http.begin(plain, cur);
      }
      if (!begun) return false;
      http.collectHeaders(collectKeys, 2);
      http.addHeader("User-Agent", "Mozilla/5.0 (Windows NT 10.0; Win64; x64)");
      http.addHeader("Referer", "https://music.163.com/");
      http.addHeader("Accept", "*/*");
      code = http.GET();
      if (code == HTTP_CODE_MOVED_PERMANENTLY || code == HTTP_CODE_FOUND ||
          code == HTTP_CODE_SEE_OTHER || code == HTTP_CODE_TEMPORARY_REDIRECT ||
          code == HTTP_CODE_PERMANENT_REDIRECT) {
        String loc = http.header("Location");
        http.end();
        secure.stop();
        plain.stop();
        String next = resolveLocation(cur, loc);
        if (next.length() == 0 || !isHttpOrHttps(next)) {
          Serial.printf("[music] bad redirect: %s\n", loc.c_str());
          return false;
        }
        cur = next;
        continue;
      }
      break;
    }
    if (code != HTTP_CODE_OK) {
      Serial.printf("[music] stream http %d: %s\n", code, cur.c_str());
      http.end();
      secure.stop();
      plain.stop();
      return false;
    }
    String ct = http.header("Content-Type");
    ct.toLowerCase();
    if (ct.length() && ct.indexOf("audio") < 0 && ct.indexOf("octet-stream") < 0 &&
        ct.indexOf("mpeg") < 0) {
      Serial.printf("[music] not audio: %s\n", ct.c_str());
      http.end(); secure.stop(); plain.stop();
      return false;
    }
    int sz = http.getSize();
    if (sz > 0 && sz < 4096) { http.end(); secure.stop(); plain.stop(); return false; }
    total = sz > 0 ? (uint32_t)sz : 0;
    stream = http.getStreamPtr();
    if (!stream) { http.end(); secure.stop(); plain.stop(); return false; }

    if (!skipId3) {
      opened = true;
      return true;
    }

    // 跳过 ID3v2（若前 10 字节不是 ID3，则放回 pending 缓冲）
    uint8_t hdr[10];
    int got = 0;
    uint32_t t0 = millis();
    while (got < 10 && millis() - t0 < 3500) {
      int av = stream->available();
      if (av > 0) {
        int n = stream->read(hdr + got, (10 - got) < av ? (10 - got) : av);
        if (n > 0) got += n;
        else vTaskDelay(pdMS_TO_TICKS(1));
      } else if (!stream->connected()) {
        break;
      } else {
        vTaskDelay(pdMS_TO_TICKS(2));
      }
    }
    pos = got;
    if (got == 10 && hdr[0] == 'I' && hdr[1] == 'D' && hdr[2] == '3') {
      uint32_t tagSize = ((uint32_t)(hdr[6] & 0x7F) << 21) |
                         ((uint32_t)(hdr[7] & 0x7F) << 14) |
                         ((uint32_t)(hdr[8] & 0x7F) << 7) |
                         ((uint32_t)(hdr[9] & 0x7F));
      uint32_t skip = tagSize + ((hdr[5] & 0x10) ? 10 : 0);
      // 防止超大 tag 让跳过循环卡死
      if (skip > 512UL * 1024UL) skip = 0;
      uint8_t tmp[64];
      uint32_t t1 = millis();
      while (skip > 0 && millis() - t1 < 6000) {
        int want = skip > sizeof(tmp) ? (int)sizeof(tmp) : (int)skip;
        int n = stream->read(tmp, want);
        if (n > 0) { skip -= (uint32_t)n; pos += (uint32_t)n; }
        else if (!stream->connected()) break;
        else vTaskDelay(pdMS_TO_TICKS(1));
      }
    } else {
      pendingLen = got;
      pendingPos = 0;
      if (got > 0) memcpy(pending, hdr, got);
    }
    opened = true;
    return true;
  }

  // >0 读到字节；0 暂时无数据；<0 EOF/错误
  int read(uint8_t* buf, int len) {
    if (eof) return -1;
    if (!isUrl) {
      int n = file.read(buf, len);
      if (n <= 0) { eof = true; return -1; }
      pos += (uint32_t)n;
      return n;
    }
    if (pendingPos < pendingLen) {
      int n = pendingLen - pendingPos;
      if (n > len) n = len;
      memcpy(buf, pending + pendingPos, n);
      pendingPos += n;
      return n;
    }
    if (!stream) { eof = true; return -1; }
    uint32_t t0 = millis();
    while (millis() - t0 < 2500) {
      int av = stream->available();
      if (av > 0) {
        int want = len < av ? len : av;
        int n = stream->read(buf, want);
        if (n > 0) { pos += (uint32_t)n; return n; }
        if (n < 0) break;
        vTaskDelay(pdMS_TO_TICKS(1));
      } else if (!stream->connected()) {
        eof = true;
        return -1;
      } else {
        vTaskDelay(pdMS_TO_TICKS(2));
      }
    }
    if (!stream->connected()) { eof = true; return -1; }
    return 0;
  }

  void close() {
    if (!opened) return;
    if (isUrl) {
      http.end();
      secure.stop();
      plain.stop();
      stream = nullptr;
    } else {
      file.close();
    }
    opened = false;
  }
};

// ------------------------- 播放任务 -------------------------
static const int BUF_SZ = 16384;

static void* allocLarge(size_t n) {
  void* p = nullptr;
  if (psramFound()) p = heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!p) p = malloc(n);
  return p;
}

static void audioTask(void*) {
  mp3dec_t* dec = (mp3dec_t*)malloc(sizeof(mp3dec_t));
  int16_t* pcm = (int16_t*)malloc(MINIMP3_MAX_SAMPLES_PER_FRAME * sizeof(int16_t));
  int16_t* out = (int16_t*)allocLarge(MINIMP3_MAX_SAMPLES_PER_FRAME * 2 * sizeof(int16_t));
  uint8_t* buf = (uint8_t*)allocLarge(BUF_SZ);
  uint8_t* zero = (uint8_t*)allocLarge(2048);
  if (!dec || !pcm || !out || !buf || !zero) {
    Serial.println("[music] alloc failed");
    s_state = MUSIC_ERROR;
    vTaskDelete(nullptr);
    return;
  }
  // 关键修复：allocLarge 不会清零，未初始化的 PSRAM 数据直接写进 I2S 会在暂停时
  // 变成满幅随机噪声（啸叫）。暂停期间写入的静音缓冲必须先清零。
  memset(zero, 0, 2048);

  while (true) {
    Cmd c;
    if (xQueueReceive(s_q, &c, portMAX_DELAY) != pdTRUE) continue;
    if (c.type != CMD_PLAY) continue;

    char curPath[160];
    strncpy(curPath, c.path, sizeof(curPath) - 1);
    curPath[sizeof(curPath) - 1] = 0;
    bool curStream = c.isStream != 0;
    uint32_t curTotalMs = c.totalMs;
    char curTitle[96];
    strncpy(curTitle, c.title, sizeof(curTitle) - 1);
    curTitle[sizeof(curTitle) - 1] = 0;

    bool pendingPlay = false;
    char nextPath[160] = {0};
    char nextTitle[96] = {0};
    bool nextStream = false;
    uint32_t nextTotalMs = 0;

    while (true) {
      AudioSrc* src = new AudioSrc();
      if (!src) { s_state = MUSIC_ERROR; break; }
      if (!src->open(curPath, curStream)) {
        Serial.printf("[music] open failed: %s\n", curPath);
        delete src;
        s_state = MUSIC_ERROR;
        Cmd cx;
        while (xQueueReceive(s_q, &cx, 0) == pdTRUE) {
          if (cx.type == CMD_PLAY) {
            pendingPlay = true;
            strncpy(nextPath, cx.path, sizeof(nextPath) - 1); nextPath[sizeof(nextPath)-1]=0;
            strncpy(nextTitle, cx.title, sizeof(nextTitle) - 1); nextTitle[sizeof(nextTitle)-1]=0;
            nextStream = cx.isStream != 0;
            nextTotalMs = cx.totalMs;
          }
        }
        if (pendingPlay) {
          pendingPlay = false;
          strncpy(curPath, nextPath, sizeof(curPath) - 1); curPath[sizeof(curPath)-1]=0;
          strncpy(curTitle, nextTitle, sizeof(curTitle) - 1); curTitle[sizeof(curTitle)-1]=0;
          curStream = nextStream;
          curTotalMs = nextTotalMs;
          continue;
        }
        break;
      }

      strncpy(s_path, curPath, sizeof(s_path) - 1); s_path[sizeof(s_path) - 1] = 0;
      strncpy(s_title, curTitle, sizeof(s_title) - 1); s_title[sizeof(s_title) - 1] = 0;
      s_stream = curStream;
      s_size = src->total;
      s_pos = 0;
      s_elapsedMs = 0;
      s_totalMs = curTotalMs;
      s_rate = 0;
      s_kbps = 0;
      s_channels = 0;
      s_appliedVol = 255;
      mp3dec_init(dec);
      s_state = MUSIC_PLAYING;
      bool paused = false;

      int offset = 0, bytes = 0;
      bool eof = false;

      // 整理缓冲：把未消费数据移到开头，再尽量填满
      auto refill = [&](bool force) {
        if (eof) return;
        if (offset > 0) {
          if (bytes > 0) memmove(buf, buf + offset, (size_t)bytes);
          offset = 0;
        }
        if (!force && bytes >= BUF_SZ / 2) return;
        if (bytes < BUF_SZ) {
          int n = src->read(buf + bytes, BUF_SZ - bytes);
          if (n > 0) bytes += n;
          else if (n < 0) eof = true;
        }
      };

      while (true) {
        // 1. 处理控制命令
        Cmd cx;
        bool stopReq = false;
        while (xQueueReceive(s_q, &cx, 0) == pdTRUE) {
          if (cx.type == CMD_STOP) stopReq = true;
          else if (cx.type == CMD_PLAY) {
            pendingPlay = true;
            strncpy(nextPath, cx.path, sizeof(nextPath) - 1); nextPath[sizeof(nextPath)-1]=0;
            strncpy(nextTitle, cx.title, sizeof(nextTitle) - 1); nextTitle[sizeof(nextTitle)-1]=0;
            nextStream = cx.isStream != 0;
            nextTotalMs = cx.totalMs;
          } else if (cx.type == CMD_TOGGLE) {
            paused = !paused;
            s_state = paused ? MUSIC_PAUSED : MUSIC_PLAYING;
          }
        }
        if (stopReq || pendingPlay) break;

        // 2. 暂停：持续写静音，避免 I2S DMA 循环播放最后一个 buffer
        if (paused) {
          if (s_hwOpen) s_i2s.write(zero, 2048);
          else vTaskDelay(pdMS_TO_TICKS(10));
          continue;
        }

        // 3. 补数据
        if (!eof) refill(false);
        if (bytes == 0) {
          if (eof) break;
          vTaskDelay(pdMS_TO_TICKS(2));
          continue;
        }

        // 4. 解码一帧
        mp3dec_frame_info_t mi;
        memset(&mi, 0, sizeof(mi));
        int samples = mp3dec_decode_frame(dec, buf + offset, bytes, pcm, &mi);
        if (mi.frame_bytes <= 0) {
          if (eof && bytes < 4) break;
          offset++; bytes--;   // 滑动一字节重新找同步字
          if (offset >= BUF_SZ || bytes <= 0) {
            if (eof) break;
            offset = 0; bytes = 0;
          }
          continue;
        }
        // 关键修复：帧长度大于当前缓冲（缓冲/流被截断时）绝不能直接相减，
        // 否则 bytes 变成负数，下一次 buf+offset 越界读取导致崩溃。
        if (mi.frame_bytes > bytes) {
          if (eof) break;
          refill(true);        // 会先把 offset>0 的部分挪到开头
          if (bytes == 0) { vTaskDelay(pdMS_TO_TICKS(2)); continue; }
          // 若剩余数据不足以组成完整帧且对端已断开，退出
          if (eof && mi.frame_bytes > bytes) break;
          continue;
        }
        offset += mi.frame_bytes;
        bytes -= mi.frame_bytes;
        s_pos = src->pos > (uint32_t)bytes ? src->pos - (uint32_t)bytes : 0;
        s_rate = (uint16_t)mi.hz;
        s_kbps = (uint16_t)mi.bitrate_kbps;
        s_channels = (uint8_t)mi.channels;

        if (samples <= 0 || mi.hz <= 0) continue;

        if (!src->isUrl && s_totalMs == 0 && s_size > 0 && mi.bitrate_kbps > 0) {
          s_totalMs = (uint32_t)((uint64_t)s_size * 8ULL / (uint64_t)mi.bitrate_kbps);
        }
        s_elapsedMs += (uint32_t)((uint64_t)samples * 1000ULL / (uint64_t)mi.hz);

        if (!hwOpen((uint32_t)mi.hz)) {
          s_state = MUSIC_ERROR;
          break;
        }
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
        if (nOut > 0) {
          s_i2s.write((const uint8_t*)out, (size_t)nOut * sizeof(int16_t));
        }
      }

      if (!pendingPlay) {
        if (s_state != MUSIC_ERROR) s_state = MUSIC_IDLE;
      }
      src->close();
      delete src;
      hwClose();
      if (pendingPlay) {
        pendingPlay = false;
        strncpy(curPath, nextPath, sizeof(curPath) - 1); curPath[sizeof(curPath)-1]=0;
        strncpy(curTitle, nextTitle, sizeof(curTitle) - 1); curTitle[sizeof(curTitle)-1]=0;
        curStream = nextStream;
        curTotalMs = nextTotalMs;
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
  // TLS/HTTP 曾在 16KB 栈上触发溢出：这里给足 24KB，并把大对象全部放到堆上
  BaseType_t ok = xTaskCreatePinnedToCore(audioTask, "music", 24 * 1024, nullptr, 2, nullptr, 0);
  if (ok != pdPASS) Serial.println("[music] task create failed");
}

static const char* baseName(const char* path) {
  if (!path) return "";
  const char* p = strrchr(path, '/');
  return p ? p + 1 : path;
}

void musicPlay(const char* path) {
  if (!s_q || !path) return;
  strncpy(s_path, path, sizeof(s_path) - 1);
  s_path[sizeof(s_path) - 1] = 0;
  strncpy(s_title, baseName(path), sizeof(s_title) - 1);
  s_title[sizeof(s_title) - 1] = 0;
  s_pos = 0;
  s_elapsedMs = 0;
  s_totalMs = 0;
  s_stream = false;
  s_state = MUSIC_PLAYING;
  Cmd* c = (Cmd*)calloc(1, sizeof(Cmd));
  if (!c) return;
  c->type = CMD_PLAY;
  c->isStream = 0;
  c->totalMs = 0;
  strncpy(c->path, path, sizeof(c->path) - 1);
  strncpy(c->title, s_title, sizeof(c->title) - 1);
  xQueueSend(s_q, c, 0);
  free(c);
}

void musicPlayStream(const char* url, const char* title, uint32_t durationMs) {
  if (!s_q || !url) return;
  strncpy(s_path, url, sizeof(s_path) - 1);
  s_path[sizeof(s_path) - 1] = 0;
  strncpy(s_title, title ? title : "", sizeof(s_title) - 1);
  s_title[sizeof(s_title) - 1] = 0;
  s_pos = 0;
  s_size = 0;
  s_elapsedMs = 0;
  s_totalMs = durationMs;
  s_stream = true;
  s_state = MUSIC_PLAYING;
  Cmd* c = (Cmd*)calloc(1, sizeof(Cmd));
  if (!c) return;
  c->type = CMD_PLAY;
  c->isStream = 1;
  c->totalMs = durationMs;
  strncpy(c->path, url, sizeof(c->path) - 1);
  strncpy(c->title, s_title, sizeof(c->title) - 1);
  xQueueSend(s_q, c, 0);
  free(c);
}

void musicTogglePause() {
  if (!s_q) return;
  if (s_state == MUSIC_PLAYING) s_state = MUSIC_PAUSED;
  else if (s_state == MUSIC_PAUSED) s_state = MUSIC_PLAYING;
  Cmd* c = (Cmd*)calloc(1, sizeof(Cmd));
  if (!c) return;
  c->type = CMD_TOGGLE;
  xQueueSend(s_q, c, 0);
  free(c);
}

void musicStop() {
  if (!s_q) return;
  Cmd* c = (Cmd*)calloc(1, sizeof(Cmd));
  if (!c) return;
  c->type = CMD_STOP;
  xQueueSend(s_q, c, 0);
  free(c);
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
  out.stream = s_stream;
  out.elapsedMs = s_elapsedMs;
  out.totalMs = s_totalMs;
  strncpy(out.path, s_path, sizeof(out.path) - 1);
  out.path[sizeof(out.path) - 1] = 0;
  strncpy(out.title, s_title, sizeof(out.title) - 1);
  out.title[sizeof(out.title) - 1] = 0;
}

struct DlArgs {
  char url[160];
  char dest[160];
};

static void dlTask(void* arg) {
  DlArgs* a = (DlArgs*)arg;
  AudioSrc* src = new AudioSrc();
  uint8_t* buf = (uint8_t*)malloc(2048);
  bool ok = false;

  if (src && buf && src->open(a->url, true, false)) {
    s_dlTotal = src->total;
    SD_MMC.mkdir("/.act.data/music");
    String tmpPath = String("/.act.data/music/.tmp_dl.mp3");
    SD_MMC.remove(tmpPath);
    File f = SD_MMC.open(tmpPath, FILE_WRITE);
    if (f) {
      uint32_t written = 0;
      uint32_t emptySince = 0;
      while (true) {
        int n = src->read(buf, 2048);
        if (n > 0) {
          emptySince = 0;
          if (f.write(buf, (size_t)n) != (size_t)n) { ok = false; break; }
          written += (uint32_t)n;
          s_dlBytes = written;
        } else if (n < 0) {
          ok = (written >= 4096) && (src->total == 0 || written >= src->total);
          break;
        } else {
          if (!emptySince) emptySince = millis();
          if (millis() - emptySince > 8000) break;
          vTaskDelay(pdMS_TO_TICKS(5));
        }
      }
      f.close();
      if (ok) {
        // 校验下载内容是 ID3 或 MPEG 帧同步，而不是 CDN/版权错误页的 HTML
        File chk = SD_MMC.open(tmpPath, FILE_READ);
        uint8_t head[4] = {0};
        bool audioOk = false;
        if (chk) {
          if (chk.read(head, 3) == 3) {
            audioOk = (head[0] == 'I' && head[1] == 'D' && head[2] == '3') ||
                      (head[0] == 0xFF && (head[1] & 0xE0) == 0xE0);
          }
          chk.close();
        }
        if (!audioOk) {
          Serial.printf("[music] downloaded non-audio (%02x %02x %02x)\n",
                        head[0], head[1], head[2]);
          ok = false;
        }
      }
      if (ok) {
        SD_MMC.remove(a->dest);
        ok = SD_MMC.rename(tmpPath, a->dest);
      }
      if (!ok) SD_MMC.remove(tmpPath);
    }
    src->close();
  }

  delete src;
  free(buf);
  free(a);
  s_dlState = ok ? DL_DONE : DL_ERROR;
  vTaskDelete(nullptr);
}

bool musicDownload(const char* url, const char* destPath) {
  if (!url || !destPath || s_dlState == DL_RUNNING) return false;
  DlArgs* a = (DlArgs*)calloc(1, sizeof(DlArgs));
  if (!a) return false;
  strncpy(a->url, url, sizeof(a->url) - 1);
  strncpy(a->dest, destPath, sizeof(a->dest) - 1);

  s_dlState = DL_RUNNING;
  s_dlBytes = 0;
  s_dlTotal = 0;
  strncpy(s_dlPath, destPath, sizeof(s_dlPath) - 1);
  s_dlPath[sizeof(s_dlPath) - 1] = 0;

  if (xTaskCreatePinnedToCore(dlTask, "music_dl", 24 * 1024, a, 1, nullptr, 0) != pdPASS) {
    free(a);
    s_dlState = DL_ERROR;
    return false;
  }
  return true;
}

void musicGetDownloadInfo(MusicDlInfo& out) {
  out.state = s_dlState;
  out.bytes = s_dlBytes;
  out.total = s_dlTotal;
  strncpy(out.path, s_dlPath, sizeof(out.path) - 1);
  out.path[sizeof(out.path) - 1] = 0;
}

// ------------------------- 麦克风录音（语音输入） -------------------------
static void writeLe16(uint8_t* p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void writeLe32(uint8_t* p, uint32_t v) {
  p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
  p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

uint8_t* micRecordWav(size_t& outLen, uint32_t maxMs) {
  outLen = 0;
  if (maxMs > 8000) maxMs = 8000;
  musicStop();
  delay(80);
  if (s_hwOpen) hwClose();

  pinMode(PIN_AUDIO_PWR, OUTPUT);
  digitalWrite(PIN_AUDIO_PWR, LOW);       // 音频电源开
  pinMode(PIN_PA_CTRL, OUTPUT);
  digitalWrite(PIN_PA_CTRL, LOW);         // 关功放，避免啸叫
  delay(30);

  // 启用 I2S DIN（板载麦克风经 ES8311 ASDOUT 接到 GPIO16）
  s_i2s.setPins(PIN_I2S_BCLK, PIN_I2S_WS, PIN_I2S_DOUT, PIN_I2S_DIN, PIN_I2S_MCLK);
  if (!s_i2s.begin(I2S_MODE_STD, 16000, I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO)) {
    digitalWrite(PIN_AUDIO_PWR, HIGH);
    return nullptr;
  }
  delay(10);
  es8311Init(16000);                      // 内含 ADC 使能（0x0A |= 0x40, 0x0D=0x01）
  s_hwOpen = true;
  s_hwRate = 16000;

  const size_t maxSamples = (size_t)(16000UL * maxMs / 1000UL);
  uint8_t* pcm = (uint8_t*)allocLarge(maxSamples * 2);
  if (!pcm) {
    hwClose();
    return nullptr;
  }

  int16_t frame[64];   // 立体声 32 帧
  size_t gotSamples = 0;
  uint32_t t0 = millis();
  while (gotSamples < maxSamples && millis() - t0 < maxMs) {
    size_t n = s_i2s.readBytes((char*)frame, sizeof(frame));
    if (n >= 4) {
      int frames = (int)(n / 4);
      int16_t* out = (int16_t*)(pcm + gotSamples * 2);
      for (int i = 0; i < frames && gotSamples < maxSamples; i++) {
        int32_t l = frame[i * 2], r = frame[i * 2 + 1];
        out[i] = (int16_t)((l + r) / 2);
        gotSamples++;
      }
    } else {
      vTaskDelay(pdMS_TO_TICKS(2));
    }
  }
  hwClose();

  if (gotSamples < 1600) {   // 不足 0.1s 视为录音失败
    free(pcm);
    return nullptr;
  }

  const size_t dataBytes = gotSamples * 2;
  uint8_t* wav = (uint8_t*)allocLarge(44 + dataBytes);
  if (!wav) { free(pcm); return nullptr; }
  memcpy(wav, "RIFF", 4);
  writeLe32(wav + 4, (uint32_t)(36 + dataBytes));
  memcpy(wav + 8, "WAVE", 4);
  memcpy(wav + 12, "fmt ", 4);
  writeLe32(wav + 16, 16);
  writeLe16(wav + 20, 1);      // PCM
  writeLe16(wav + 22, 1);      // mono
  writeLe32(wav + 24, 16000);
  writeLe32(wav + 28, 32000);  // byte rate
  writeLe16(wav + 32, 2);      // block align
  writeLe16(wav + 34, 16);     // bits per sample
  memcpy(wav + 36, "data", 4);
  writeLe32(wav + 40, (uint32_t)dataBytes);
  memcpy(wav + 44, pcm, dataBytes);
  free(pcm);
  outLen = 44 + dataBytes;
  Serial.printf("[mic] recorded %u samples (%u bytes)\n",
                (unsigned)gotSamples, (unsigned)outLen);
  return wav;
}
