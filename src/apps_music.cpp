#include "apps.h"
#include "ui.h"
#include "config.h"
#include "audio.h"
#include "store.h"
#include <SD_MMC.h>
#include <Preferences.h>
#include <stdio.h>

static const int MAX_TRACKS = 32;

static void scanMp3(const String& dir, int depth, String* out, int& count) {
  if (depth > 3 || count >= MAX_TRACKS) return;
  SdEntry arr[24];
  int k = sdList(dir, arr, 24);
  for (int i = 0; i < k && count < MAX_TRACKS; i++) {
    if (arr[i].name == "..") continue;
    String full = dir.endsWith("/") ? dir + arr[i].name : dir + "/" + arr[i].name;
    if (arr[i].isDir) {
      scanMp3(full, depth + 1, out, count);
    } else {
      String l = arr[i].name;
      l.toLowerCase();
      if (l.endsWith(".mp3")) out[count++] = full;
    }
  }
}

static String prettyName(const String& path) {
  int slash = path.lastIndexOf('/');
  String base = slash >= 0 ? path.substring(slash + 1) : path;
  String l = base;
  l.toLowerCase();
  if (l.endsWith(".mp3")) base = base.substring(0, base.length() - 4);
  return base;
}

static String fmtTime(uint32_t sec) {
  char b[16];
  snprintf(b, sizeof(b), "%02lu:%02lu", (unsigned long)(sec / 60), (unsigned long)(sec % 60));
  return String(b);
}

enum MView : uint8_t { MV_LIST, MV_PLAYER };

struct MusicState {
  MView view = MV_LIST;
  String tracks[MAX_TRACKS];
  int n = 0;
  int first = 0;
  int curIdx = -1;
  uint8_t lastState = 255;
  uint32_t lastBucket = 0xFFFFFFFF;
  uint32_t lastSize = 0;
  uint8_t lastVol = 255;
};

static const int ML_Y0 = 40, ML_RH = 24, ML_ROWS = 6;

static void* musicCreate() {
  MusicState* s = new MusicState();
  Preferences p;
  p.begin("music", true);
  uint8_t v = p.getUChar("vol", 70);
  p.end();
  if (v > 100) v = 70;
  musicSetVolume(v);

  if (sdReady()) scanMp3(SD_MOUNT, 0, s->tracks, s->n);
  MusicInfo info;
  musicGetInfo(info);
  if (s->n > 0 && info.state != MUSIC_IDLE) {
    // 从 Files 点歌进来时直接进播放页
    s->view = MV_PLAYER;
    for (int i = 0; i < s->n; i++) {
      if (s->tracks[i] == String(info.path)) { s->curIdx = i; break; }
    }
  }
  return s;
}

static void musicDestroy(void* p) {
  MusicState* s = (MusicState*)p;
  Preferences pr;
  pr.begin("music", false);
  pr.putUChar("vol", musicGetVolume());
  pr.end();
  delete s;
}

static void musicDrawList(MusicState* s, Canvas& c) {
  if (s->n == 0) {
    uiCenter(c, SCR_W / 2, 84, "No MP3 files", &FreeSans12pt7b);
    uiCenter(c, SCR_W / 2, 108, sdReady() ? "put .mp3 in /sdcard" : "SD card not mounted",
             &FreeSans9pt7b);
    return;
  }
  for (int i = 0; i < ML_ROWS; i++) {
    int idx = s->first + i;
    if (idx >= s->n) break;
    int y = ML_Y0 + i * ML_RH;
    bool cur = false;
    MusicInfo info;
    musicGetInfo(info);
    if (info.state != MUSIC_IDLE && String(info.path) == s->tracks[idx]) cur = true;
    if (cur) c.fillRect(4, y, 192, ML_RH - 2, 1);
    String nm = uiEllipsize(c, prettyName(s->tracks[idx]), 174, &FreeSans9pt7b);
    uiText(c, 12, y + 16, nm.c_str(), &FreeSans9pt7b);
    if (cur) {
      // 反白文字：重画为白字（1-bit 里用 0 色）
      c.fillRect(4, y, 192, ML_RH - 2, 1);
      c.setTextColor(0);
      c.setFont(&FreeSans9pt7b);
      c.setCursor(12, y + 16);
      c.print(nm);
      c.setTextColor(1);
    }
    c.drawLine(8, y + ML_RH - 2, 192, y + ML_RH - 2, 1);
  }
  if (s->n > ML_ROWS) {
    c.drawRect(195, ML_Y0, 3, ML_ROWS * ML_RH, 1);
    int th = ML_ROWS * ML_RH * ML_ROWS / s->n;
    if (th < 8) th = 8;
    int maxFirst = s->n - ML_ROWS;
    int ty = ML_Y0 + (ML_ROWS * ML_RH - th) * s->first / (maxFirst > 0 ? maxFirst : 1);
    c.fillRect(195, ty, 3, th, 1);
  }
  // 底部提示改为显示体积（剩余很少）
  uiCenter(c, SCR_W / 2, 189, "tap: play  BOOT/PWR: scroll", nullptr, 1);
}

static void musicDrawPlayer(MusicState* s, Canvas& c) {
  MusicInfo info;
  musicGetInfo(info);
  String title = info.path[0] ? prettyName(String(info.path)) : String("(stopped)");
  uiCenter(c, SCR_W / 2, 51, uiEllipsize(c, title, 184, &FreeSans9pt7b).c_str(), &FreeSans9pt7b);

  // 进度条
  int px = 14, py = 58, pw = 172, ph = 8;
  c.drawRect(px, py, pw, ph, 1);
  uint32_t total = info.size ? info.size : 1;
  uint32_t pos = info.pos > total ? total : info.pos;
  int fill = (int)((uint64_t)(pw - 4) * pos / total);
  if (fill > 0) c.fillRect(px + 2, py + 2, fill, ph - 4, 1);

  // 时间（按 128kbps 估算总时长，仅作进度参考）
  uint32_t rateKbps = info.kbps ? info.kbps : 128;
  uint32_t durSec = (uint32_t)((uint64_t)info.size * 8 / (rateKbps * 1000UL));
  uint32_t posSec = (uint32_t)((uint64_t)info.pos * 8 / (rateKbps * 1000UL));
  String tPos = fmtTime(posSec), tDur = fmtTime(durSec);
  uiText(c, 14, 80, tPos.c_str(), &FreeSans9pt7b);
  int16_t dw = uiTextW(c, tDur.c_str(), &FreeSans9pt7b);
  uiText(c, 186 - dw, 80, tDur.c_str(), &FreeSans9pt7b);

  // 控制按钮
  c.drawRoundRect(14, 90, 40, 36, 5, 1);
  uiCenter(c, 34, 115, "|<", &FreeSans12pt7b);
  c.fillRect(68, 86, 64, 44, 1);
  if (info.state == MUSIC_PLAYING) {
    c.fillRect(88, 98, 6, 20, 0);
    c.fillRect(106, 98, 6, 20, 0);
  } else {
    c.fillTriangle(88, 97, 88, 119, 112, 108, 0);
  }
  c.drawRoundRect(146, 90, 40, 36, 5, 1);
  uiCenter(c, 166, 115, ">|", &FreeSans12pt7b);

  // 音量
  c.drawRoundRect(14, 138, 34, 26, 4, 1);
  uiCenter(c, 31, 156, "-", &FreeSans12pt7b);
  int vx = 54, vy = 146, vw = 92, vh = 10;
  c.drawRect(vx, vy, vw, vh, 1);
  int vf = (vw - 4) * info.volume / 100;
  if (vf > 0) c.fillRect(vx + 2, vy + 2, vf, vh - 4, 1);
  c.drawRoundRect(152, 138, 34, 26, 4, 1);
  uiCenter(c, 169, 156, "+", &FreeSans12pt7b);

  // 状态 / 音量文字
  char st[40];
  if (info.state == MUSIC_ERROR) snprintf(st, sizeof(st), "decode failed  vol %u%%", info.volume);
  else if (info.state == MUSIC_PAUSED) snprintf(st, sizeof(st), "PAUSED  vol %u%%", info.volume);
  else if (info.state == MUSIC_PLAYING) snprintf(st, sizeof(st), "%u kbps  %u Hz  vol %u%%",
           (unsigned)info.kbps, (unsigned)info.rate, info.volume);
  else snprintf(st, sizeof(st), "STOPPED  vol %u%%", info.volume);
  uiCenter(c, SCR_W / 2, 178, st, nullptr, 1);

  // 列表按钮
  c.drawRoundRect(72, 183, 56, 16, 3, 1);
  uiCenter(c, SCR_W / 2, 190, "LIST", nullptr, 1);
}

static void musicDraw(void* p, Canvas& c) {
  MusicState* s = (MusicState*)p;
  c.fillScreen(0);
  uiTitle(c, "Music");
  if (s->view == MV_PLAYER) musicDrawPlayer(s, c);
  else musicDrawList(s, c);
}

static bool musicEvent(void* p, const Event& e) {
  MusicState* s = (MusicState*)p;

  if (e.type == Event::BACK) {
    if (s->view == MV_PLAYER) { s->view = MV_LIST; return true; }
    return false;
  }

  if (s->view == MV_LIST) {
    if (e.type == Event::KEY || e.type == Event::KEY2) {
      int step = (e.type == Event::KEY) ? 3 : -3;
      int maxFirst = s->n > ML_ROWS ? s->n - ML_ROWS : 0;
      s->first = constrain(s->first + step, 0, maxFirst);
      return true;
    }
    if (e.type == Event::SWIPE) {
      int step = e.dy < 0 ? 3 : -3;
      int maxFirst = s->n > ML_ROWS ? s->n - ML_ROWS : 0;
      s->first = constrain(s->first + step, 0, maxFirst);
      return true;
    }
    if (e.type == Event::TAP) {
      if (e.y < ML_Y0) return false;
      int row = (e.y - ML_Y0) / ML_RH;
      if (row < 0 || row >= ML_ROWS) return false;
      int idx = s->first + row;
      if (idx < 0 || idx >= s->n) return false;
      s->curIdx = idx;
      s->view = MV_PLAYER;
      s->lastState = 255;
      s->lastBucket = 0xFFFFFFFF;
      musicPlay(s->tracks[idx].c_str());
      return true;
    }
    return false;
  }

  // PLAYER
  if (e.type == Event::TICK) {
    MusicInfo info;
    musicGetInfo(info);
    uint32_t bucket = info.pos / 2000;    // 每 2 秒更新一次进度，减少墨水屏刷新
    if (info.state != s->lastState || bucket != s->lastBucket ||
        info.size != s->lastSize || info.volume != s->lastVol) {
      s->lastState = info.state;
      s->lastBucket = bucket;
      s->lastSize = info.size;
      s->lastVol = info.volume;
      return true;
    }
    return false;
  }
  if (e.type == Event::TAP) {
    // 列表按钮
    if (e.y >= 181 && e.x >= 68 && e.x <= 132) {
      s->view = MV_LIST;
      return true;
    }
    // 播放控制
    if (e.y >= 82 && e.y < 132) {
      if (e.x >= 60 && e.x < 140) {
        musicTogglePause();
        s->lastState = 255;
        return true;
      }
      if (e.x < 60) {
        if (s->n > 0) {
          if (s->curIdx < 0) s->curIdx = 0;
          else s->curIdx = (s->curIdx + s->n - 1) % s->n;
          s->lastState = 255; s->lastBucket = 0xFFFFFFFF;
          musicPlay(s->tracks[s->curIdx].c_str());
          return true;
        }
        return false;
      }
      if (e.x >= 140 && s->n > 0) {
        if (s->curIdx < 0) s->curIdx = 0;
        else s->curIdx = (s->curIdx + 1) % s->n;
        s->lastState = 255; s->lastBucket = 0xFFFFFFFF;
        musicPlay(s->tracks[s->curIdx].c_str());
        return true;
      }
    }
    // 音量
    if (e.y >= 134 && e.y < 168) {
      uint8_t v = musicGetVolume();
      if (e.x < 52) {
        musicSetVolume(v > 5 ? v - 5 : 0);
      } else if (e.x > 148) {
        musicSetVolume(v < 95 ? v + 5 : 100);
      } else {
        // 点进度条直接设定音量
        int nv = (int)(e.x - 54) * 100 / 92;
        musicSetVolume((uint8_t)constrain(nv, 0, 100));
      }
      s->lastVol = 255;
      return true;
    }
    return false;
  }
  return false;
}

const App musicApp = {
  "music", musicCreate, musicDestroy, nullptr, nullptr,
  musicDraw, musicEvent, 1000
};
