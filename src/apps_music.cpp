#include "apps.h"
#include "ui.h"
#include "config.h"
#include "audio.h"
#include "store.h"
#include "online.h"
#include "net.h"
#include "keyboard.h"
#include <Preferences.h>
#include <stdio.h>

static const int MAX_TRACKS = 32;
static const int MAX_ONLINE = 16;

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

static String utf8Limit(const String& s, int maxBytes) {
  if ((int)s.length() <= maxBytes) return s;
  int n = maxBytes;
  while (n > 0 && ((uint8_t)s[n] & 0xC0) == 0x80) n--;
  return s.substring(0, n);
}

static String fmtTime(uint32_t sec) {
  char b[16];
  snprintf(b, sizeof(b), "%02lu:%02lu", (unsigned long)(sec / 60), (unsigned long)(sec % 60));
  return String(b);
}

enum MView : uint8_t { MV_LOCAL, MV_ONLINE, MV_PLAYER };
enum OPhase : uint8_t { OP_INPUT, OP_SEARCHING, OP_READY, OP_ERROR };

struct MusicState {
  MView view = MV_LOCAL;
  MView backView = MV_LOCAL;
  // 本地
  String tracks[MAX_TRACKS];
  int n = 0;
  int firstL = 0;
  int curIdx = -1;
  // 在线
  OnlineSong songs[MAX_ONLINE];
  int sn = 0;
  int firstO = 0;
  int curOnline = -1;
  OPhase ophase = OP_INPUT;
  String keyword;
  String oerr;
  SoftKeyboard kb;
  // 刷新检测
  uint8_t lastState = 255;
  uint32_t lastBucket = 0xFFFFFFFF;
  uint32_t lastSize = 0;
  uint8_t lastVol = 255;
};

static const int ML_Y0 = 36, ML_RH = 24, ML_ROWS = 6;

static void* musicCreate() {
  MusicState* s = new MusicState();
  Preferences p;
  p.begin("music", true);
  uint8_t v = p.getUChar("vol", 70);
  p.end();
  if (v > 100) v = 70;
  musicSetVolume(v);

  if (sdReady()) scanMp3(SD_ROOT, 0, s->tracks, s->n);
  MusicInfo info;
  musicGetInfo(info);
  if (info.state != MUSIC_IDLE) {
    // 从 Files 点歌进来（或已有在线播放）时直接进播放页
    s->view = MV_PLAYER;
    s->backView = info.stream ? MV_ONLINE : MV_LOCAL;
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

static void playLocal(MusicState* s, int idx) {
  if (s->n <= 0) return;
  idx = ((idx % s->n) + s->n) % s->n;
  s->curIdx = idx;
  s->backView = MV_LOCAL;
  s->lastState = 255;
  s->lastBucket = 0xFFFFFFFF;
  musicPlay(s->tracks[idx].c_str());
  s->view = MV_PLAYER;
}

static void playOnline(MusicState* s, int idx) {
  if (s->sn <= 0) return;
  idx = ((idx % s->sn) + s->sn) % s->sn;
  s->curOnline = idx;
  s->backView = MV_ONLINE;
  s->lastState = 255;
  s->lastBucket = 0xFFFFFFFF;
  const OnlineSong& sg = s->songs[idx];
  String title = sg.name;
  if (sg.artist.length()) title += " - " + sg.artist;
  title = utf8Limit(title, 88);
  String url = onlineStreamUrl(sg.id);
  musicPlayStream(url.c_str(), title.c_str(), sg.durationMs);
  s->view = MV_PLAYER;
}

static void drawTabs(Canvas& c, MView view) {
  bool loc = (view == MV_LOCAL);
  // 左：本地
  if (loc) c.fillRoundRect(4, 17, 92, 16, 4, 1);
  else     c.drawRoundRect(4, 17, 92, 16, 4, 1);
  txtCenter(c, 50, 29, "本地", TF_SMALL, loc ? 0 : 1);
  // 右：在线
  if (!loc) c.fillRoundRect(104, 17, 92, 16, 4, 1);
  else       c.drawRoundRect(104, 17, 92, 16, 4, 1);
  txtCenter(c, 150, 29, "在线音乐", TF_SMALL, loc ? 1 : 0);
}

static void drawOnline(Canvas& c, MusicState* s) {
  if (s->ophase == OP_INPUT) {
    c.drawRoundRect(24, 62, 152, 34, 8, 1);
    if (s->keyword.length()) {
      String kw = txtEllipsize(c, s->keyword, 140, TF_BODY);
      txtCenter(c, SCR_W / 2, 85, kw.c_str(), TF_BODY);
    } else {
      txtCenter(c, SCR_W / 2, 84, "搜索歌曲 / 歌手", TF_BODY);
    }
    txtCenter(c, SCR_W / 2, 120, "支持中文拼音输入", TF_SMALL);
    txtCenter(c, SCR_W / 2, 142, "点按此处开始搜索", TF_SMALL);
    txtCenter(c, SCR_W / 2, 192, "需要先连接 WiFi", TF_SMALL);
    return;
  }
  if (s->ophase == OP_SEARCHING) {
    txtCenter(c, SCR_W / 2, 88, "正在搜索...", TF_MID);
    String kw = txtEllipsize(c, s->keyword, 180, TF_BODY);
    txtCenter(c, SCR_W / 2, 116, kw.c_str(), TF_BODY);
    txtCenter(c, SCR_W / 2, 142, "请稍候", TF_SMALL);
    return;
  }
  if (s->ophase == OP_ERROR) {
    txtCenter(c, SCR_W / 2, 82, "搜索失败", TF_MID);
    String e = txtEllipsize(c, s->oerr, 180, TF_SMALL);
    txtCenter(c, SCR_W / 2, 110, e.c_str(), TF_SMALL);
    txtCenter(c, SCR_W / 2, 140, "点按重新输入关键词", TF_SMALL);
    return;
  }
  // OP_READY
  if (s->sn <= 0) {
    txtCenter(c, SCR_W / 2, 84, "没有找到相关歌曲", TF_BODY);
    String kw = txtEllipsize(c, s->keyword, 180, TF_SMALL);
    txtCenter(c, SCR_W / 2, 110, kw.c_str(), TF_SMALL);
    txtCenter(c, SCR_W / 2, 138, "点按修改关键词", TF_SMALL);
    return;
  }
  int total = s->sn + 1;   // 第 0 项为搜索框
  if (s->firstO > total - ML_ROWS) s->firstO = total > ML_ROWS ? total - ML_ROWS : 0;
  if (s->firstO < 0) s->firstO = 0;

  MusicInfo info;
  musicGetInfo(info);

  for (int i = 0; i < ML_ROWS; i++) {
    int idx = s->firstO + i;
    if (idx >= total) break;
    int y = ML_Y0 + i * ML_RH;
    if (idx == 0) {
      // 搜索框行
      c.drawRoundRect(6, y + 1, 184, ML_RH - 4, 5, 1);
      String kw = "搜索: " + s->keyword;
      kw = txtEllipsize(c, kw, 172, TF_SMALL);
      txtDraw(c, 14, y + 16, kw.c_str(), TF_SMALL);
      continue;
    }
    int si = idx - 1;
    bool cur = (info.state != MUSIC_IDLE && info.stream && si == s->curOnline);
    if (cur) c.fillRoundRect(6, y, 184, ML_RH - 2, 4, 1);
    uint8_t tc = cur ? 0 : 1;
    String line = s->songs[si].name;
    if (s->songs[si].artist.length()) line += " - " + s->songs[si].artist;
    line = txtEllipsize(c, line, 178, TF_SMALL);
    txtDraw(c, 8, y + 16, line.c_str(), TF_SMALL, tc);
  }
  // 滚动条
  if (total > ML_ROWS) {
    c.drawRect(196, ML_Y0, 3, ML_ROWS * ML_RH, 1);
    int th = ML_ROWS * ML_RH * ML_ROWS / total;
    if (th < 8) th = 8;
    int maxFirst = total - ML_ROWS;
    int ty = ML_Y0 + (ML_ROWS * ML_RH - th) * s->firstO / (maxFirst > 0 ? maxFirst : 1);
    c.fillRect(196, ty, 3, th, 1);
  }
  txtCenter(c, SCR_W / 2, 192, "点按播放  点顶部搜索  BOOT/PWR 滚动", TF_SMALL);
}

static void drawLocal(Canvas& c, MusicState* s) {
  if (s->n == 0) {
    txtCenter(c, SCR_W / 2, 86, "没有 MP3 文件", TF_BODY);
    txtCenter(c, SCR_W / 2, 112, sdReady() ? "把 .mp3 放到 SD 卡根目录" : "SD 卡未挂载", TF_SMALL);
    txtCenter(c, SCR_W / 2, 134, "也可到 在线音乐 搜索收听", TF_SMALL);
    txtCenter(c, SCR_W / 2, 192, "点顶部切换 在线音乐", TF_SMALL);
    return;
  }
  int total = s->n;
  if (s->firstL > total - ML_ROWS) s->firstL = total > ML_ROWS ? total - ML_ROWS : 0;
  if (s->firstL < 0) s->firstL = 0;

  MusicInfo info;
  musicGetInfo(info);

  for (int i = 0; i < ML_ROWS; i++) {
    int idx = s->firstL + i;
    if (idx >= total) break;
    int y = ML_Y0 + i * ML_RH;
    bool cur = (info.state != MUSIC_IDLE && !info.stream &&
                String(info.path) == s->tracks[idx]);
    if (cur) c.fillRoundRect(6, y, 184, ML_RH - 2, 4, 1);
    uint8_t tc = cur ? 0 : 1;
    String nm = txtEllipsize(c, prettyName(s->tracks[idx]), 176, TF_BODY);
    txtDraw(c, 10, y + 17, nm.c_str(), TF_BODY, tc);
  }
  if (total > ML_ROWS) {
    c.drawRect(196, ML_Y0, 3, ML_ROWS * ML_RH, 1);
    int th = ML_ROWS * ML_RH * ML_ROWS / total;
    if (th < 8) th = 8;
    int maxFirst = total - ML_ROWS;
    int ty = ML_Y0 + (ML_ROWS * ML_RH - th) * s->firstL / (maxFirst > 0 ? maxFirst : 1);
    c.fillRect(196, ty, 3, th, 1);
  }
  txtCenter(c, SCR_W / 2, 192, "点按播放  BOOT/PWR 滚动  点顶部切在线", TF_SMALL);
}

static void drawPlayer(Canvas& c, MusicState* s) {
  MusicInfo info;
  musicGetInfo(info);

  String title;
  if (info.stream) {
    title = info.title[0] ? String(info.title) : String("在线音乐");
  } else if (info.path[0]) {
    title = prettyName(String(info.path));
  } else {
    title = "未播放";
  }
  title = txtEllipsize(c, title, 188, TF_BODY);
  txtCenter(c, SCR_W / 2, 36, title.c_str(), TF_BODY);

  // 进度条
  const int px = 12, py = 42, pw = 176, ph = 8;
  c.drawRoundRect(px, py, pw, ph, 3, 1);
  uint32_t total = info.totalMs;
  uint32_t elapsed = info.elapsedMs;
  if (total > 0) {
    if (elapsed > total) elapsed = total;
    int fill = (int)((uint64_t)(pw - 4) * elapsed / total);
    if (fill > 0) c.fillRect(px + 2, py + 2, fill, ph - 4, 1);
  }
  String tPos = fmtTime(elapsed / 1000);
  String tDur = total > 0 ? fmtTime(total / 1000) : String("--:--");
  txtDraw(c, px, 64, tPos.c_str(), TF_SMALL);
  txtRight(c, px + pw, 64, tDur.c_str(), TF_SMALL);

  // 控制按钮
  c.drawRoundRect(14, 72, 40, 34, 5, 1);
  txtCenter(c, 34, 94, "|<", TF_MID);
  c.fillRoundRect(68, 70, 64, 38, 6, 1);
  if (info.state == MUSIC_PLAYING) {
    c.fillRect(90, 80, 6, 18, 0);
    c.fillRect(104, 80, 6, 18, 0);
  } else {
    c.fillTriangle(91, 78, 91, 100, 112, 89, 0);
  }
  c.drawRoundRect(146, 72, 40, 34, 5, 1);
  txtCenter(c, 166, 94, ">|", TF_MID);

  // 音量
  c.drawRoundRect(12, 114, 34, 24, 4, 1);
  txtCenter(c, 29, 131, "-", TF_MID);
  const int vx = 54, vy = 121, vw = 92, vh = 10;
  c.drawRect(vx, vy, vw, vh, 1);
  int vf = (vw - 4) * info.volume / 100;
  if (vf > 0) c.fillRect(vx + 2, vy + 2, vf, vh - 4, 1);
  c.drawRoundRect(154, 114, 34, 24, 4, 1);
  txtCenter(c, 171, 131, "+", TF_MID);

  // 状态文字
  char st[72];
  if (info.state == MUSIC_ERROR) {
    if (info.stream) snprintf(st, sizeof(st), "无法播放（版权或网络）  音量 %u%%", info.volume);
    else             snprintf(st, sizeof(st), "解码失败  音量 %u%%", info.volume);
  } else if (info.state == MUSIC_PAUSED) {
    snprintf(st, sizeof(st), "已暂停  音量 %u%%", info.volume);
  } else if (info.state == MUSIC_PLAYING) {
    if (info.kbps) snprintf(st, sizeof(st), "%u kbps  %u Hz  音量 %u%%",
                            (unsigned)info.kbps, (unsigned)info.rate, info.volume);
    else snprintf(st, sizeof(st), "缓冲中...  音量 %u%%", info.volume);
  } else {
    snprintf(st, sizeof(st), "已停止  音量 %u%%", info.volume);
  }
  String sts = txtEllipsize(c, String(st), 190, TF_SMALL);
  txtCenter(c, SCR_W / 2, 152, sts.c_str(), TF_SMALL);

  // 返回列表
  c.drawRoundRect(62, 160, 76, 20, 4, 1);
  txtCenter(c, SCR_W / 2, 174, "返回列表", TF_SMALL);
  txtCenter(c, SCR_W / 2, 194, "2xBOOT 返回", TF_SMALL);
}

static void musicDraw(void* p, Canvas& c) {
  MusicState* s = (MusicState*)p;
  c.fillScreen(0);
  if (s->kb.isOpen()) {
    s->kb.draw(c);
    return;
  }
  if (s->view == MV_PLAYER) {
    drawPlayer(c, s);
    return;
  }
  drawTabs(c, s->view);
  if (s->view == MV_LOCAL) drawLocal(c, s);
  else drawOnline(c, s);
}

static bool musicEvent(void* p, const Event& e) {
  MusicState* s = (MusicState*)p;

  // 键盘优先
  if (s->kb.isOpen()) {
    if (e.type == Event::BACK) {
      s->kb.close();
      return true;
    }
    int r = 0;
    if (e.type == Event::TAP)        r = s->kb.handleTap(e.x, e.y);
    else if (e.type == Event::SWIPE) r = s->kb.handleSwipe(e.dx, e.dy);
    else if (e.type == Event::KEY)   r = s->kb.handleConfirm();
    else if (e.type == Event::KEY2)  r = s->kb.handleBackspace();
    else return false;
    if (r == 2) {
      s->keyword = String(s->kb.text());
      s->keyword.trim();
      s->kb.close();
      if (s->keyword.length() == 0) {
        s->ophase = OP_INPUT;
      } else {
        s->ophase = OP_SEARCHING;
        s->firstO = 0;
        s->view = MV_ONLINE;
      }
      return true;
    }
    return r == 1;
  }

  if (e.type == Event::BACK) {
    if (s->view == MV_PLAYER) { s->view = s->backView; return true; }
    return false;
  }

  // ---- 播放页 ----
  if (s->view == MV_PLAYER) {
    if (e.type == Event::TICK) {
      MusicInfo info;
      musicGetInfo(info);
      uint32_t bucket = (info.stream ? info.elapsedMs : info.pos) / 2000;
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
    if (e.type != Event::TAP) return false;
    // 返回列表按钮 / 底部区域
    if (e.y >= 156) { s->view = s->backView; return true; }
    // 播放控制
    if (e.y >= 66 && e.y < 112) {
      if (e.x >= 60 && e.x < 140) {
        musicTogglePause();
        s->lastState = 255;
        return true;
      }
      MusicInfo info;
      musicGetInfo(info);
      if (e.x < 60) {
        if (info.stream) playOnline(s, s->curOnline < 0 ? 0 : s->curOnline - 1);
        else             playLocal(s, s->curIdx < 0 ? 0 : s->curIdx - 1);
        return true;
      }
      if (e.x >= 140) {
        if (info.stream) playOnline(s, s->curOnline < 0 ? 0 : s->curOnline + 1);
        else             playLocal(s, s->curIdx < 0 ? 0 : s->curIdx + 1);
        return true;
      }
    }
    // 音量
    if (e.y >= 112 && e.y < 142) {
      uint8_t v = musicGetVolume();
      if (e.x < 50) musicSetVolume(v > 5 ? v - 5 : 0);
      else if (e.x > 150) musicSetVolume(v < 95 ? v + 5 : 100);
      else {
        int nv = (int)(e.x - 54) * 100 / 92;
        musicSetVolume((uint8_t)constrain(nv, 0, 100));
      }
      s->lastVol = 255;
      return true;
    }
    return false;
  }

  // ---- 列表页：顶部标签 ----
  if (e.type == Event::TAP && e.y >= 15 && e.y <= 34) {
    if (e.x < 100) {
      if (s->view != MV_LOCAL) { s->view = MV_LOCAL; return true; }
    } else {
      if (s->view != MV_ONLINE) {
        s->view = MV_ONLINE;
        return true;
      }
      // 再次点按“在线音乐”标签 → 输入搜索关键词
      s->kb.open("搜索歌曲", s->keyword.c_str(), 60, false);
      return true;
    }
  }

  bool isOnline = (s->view == MV_ONLINE);
  int total = isOnline ? ((s->ophase == OP_READY && s->sn > 0) ? s->sn + 1 : 0) : s->n;
  int& first = isOnline ? s->firstO : s->firstL;
  int maxFirst = total > ML_ROWS ? total - ML_ROWS : 0;

  if (e.type == Event::SWIPE) {
    int step = e.dy < 0 ? 2 : -2;
    first = constrain(first + step, 0, maxFirst);
    return true;
  }
  if (e.type == Event::KEY || e.type == Event::KEY2) {
    int step = (e.type == Event::KEY) ? 2 : -2;
    first = constrain(first + step, 0, maxFirst);
    return true;
  }
  if (e.type == Event::TICK) {
    if (isOnline && s->ophase == OP_SEARCHING) {
      if (!netConnected()) {
        s->oerr = "未连接 WiFi，请先到 WiFi 应用连接";
        s->ophase = OP_ERROR;
        return true;
      }
      int got = onlineSearch(s->keyword, s->songs, MAX_ONLINE);
      s->sn = got > 0 ? got : 0;
      s->firstO = 0;
      s->ophase = OP_READY;
      return true;
    }
    return false;
  }
  if (e.type != Event::TAP) return false;

  if (isOnline) {
    if (s->ophase == OP_SEARCHING) return false;
    if (s->ophase != OP_READY || s->sn <= 0) {
      s->kb.open("搜索歌曲", s->keyword.c_str(), 60, false);
      return true;
    }
    if (e.y < ML_Y0 || e.y >= ML_Y0 + ML_ROWS * ML_RH) return false;
    int row = (e.y - ML_Y0) / ML_RH;
    int idx = s->firstO + row;
    if (idx < 0 || idx >= s->sn + 1) return false;
    if (idx == 0) {
      s->kb.open("搜索歌曲", s->keyword.c_str(), 60, false);
      return true;
    }
    playOnline(s, idx - 1);
    return true;
  }

  // 本地列表
  if (s->n <= 0) {
    // 点空白切换到在线标签
    s->view = MV_ONLINE;
    return true;
  }
  if (e.y < ML_Y0 || e.y >= ML_Y0 + ML_ROWS * ML_RH) return false;
  int row = (e.y - ML_Y0) / ML_RH;
  int idx = s->firstL + row;
  if (idx < 0 || idx >= s->n) return false;
  playLocal(s, idx);
  return true;
}

const App musicApp = {
  "music", musicCreate, musicDestroy, nullptr, nullptr,
  musicDraw, musicEvent, 250
};
