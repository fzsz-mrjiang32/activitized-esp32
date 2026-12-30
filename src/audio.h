#pragma once
#include <Arduino.h>

// ES8311 + I2S + minimp3 播放任务（单独跑在 core0）
// 支持本地 SD 文件与 HTTP 在线流（网易云外链）。
enum MusicPlayState : uint8_t { MUSIC_IDLE = 0, MUSIC_PLAYING, MUSIC_PAUSED, MUSIC_ERROR };

struct MusicInfo {
  uint8_t  state = MUSIC_IDLE;
  uint32_t pos = 0;        // 本地文件：已解码到的字节位置
  uint32_t size = 0;       // 本地文件大小；在线流为 0（未知）
  uint16_t rate = 0;
  uint16_t kbps = 0;
  uint8_t  channels = 0;
  uint8_t  volume = 70;
  bool     stream = false; // true=在线流
  uint32_t elapsedMs = 0;  // 已播放时长
  uint32_t totalMs = 0;    // 总时长（在线为搜索得到的时长；本地 0 表示按 size/kbps 估算）
  char     path[160] = {0};
  char     title[96] = {0};
};

void     musicInit();
void     musicPlay(const char* path);
void     musicPlayStream(const char* url, const char* title, uint32_t durationMs);
void     musicTogglePause();
void     musicStop();
void     musicSetVolume(uint8_t vol);   // 0..100
uint8_t  musicGetVolume();
void     musicGetInfo(MusicInfo& out);

enum MusicDlState : uint8_t { DL_IDLE = 0, DL_RUNNING, DL_DONE, DL_ERROR };

struct MusicDlInfo {
  uint8_t  state = DL_IDLE;
  uint32_t bytes = 0;
  uint32_t total = 0;
  char     path[160] = {0};
};

bool     musicDownload(const char* url, const char* destPath);
void     musicGetDownloadInfo(MusicDlInfo& out);

// 板载麦克风（ES8311 ADC + I2S DIN=16）录音为 16kHz 单声道 16-bit WAV；
// 返回 PSRAM 缓冲区（调用方 free），失败返回 nullptr。
uint8_t* micRecordWav(size_t& outLen, uint32_t maxMs = 4000);
