#pragma once
#include <Arduino.h>

// ES8311 + I2S + minimp3 播放任务（单独跑在 core0）
enum MusicPlayState : uint8_t { MUSIC_IDLE = 0, MUSIC_PLAYING, MUSIC_PAUSED, MUSIC_ERROR };

struct MusicInfo {
  uint8_t  state = MUSIC_IDLE;
  uint32_t pos = 0;
  uint32_t size = 0;
  uint16_t rate = 0;
  uint16_t kbps = 0;
  uint8_t  channels = 0;
  uint8_t  volume = 70;
  char     path[160] = {0};
};

void     musicInit();
void     musicPlay(const char* path);
void     musicTogglePause();
void     musicStop();
void     musicSetVolume(uint8_t vol);   // 0..100
uint8_t  musicGetVolume();
void     musicGetInfo(MusicInfo& out);
