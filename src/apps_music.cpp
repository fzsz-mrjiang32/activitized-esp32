#include "apps.h"
#include "ui.h"
#include "config.h"
#include "audio.h"
#include "store.h"
#include "online.h"
#include "net.h"
#include "keyboard.h"
#include <Preferences.h>
#include <SD_MMC.h>
#include <stdio.h>

static const int MAX_TRACKS = 32;
static const int MAX_ONLINE = 16;
static const int MAX_PLAYLISTS = 12;
static const int MAX_PL_TRACKS = 32;
static const char* FAV_PL_PATH = "/music/fav.m3u";

enum MView : uint8_t { MV_LOCAL, MV_PLAYLIST, MV_ONLINE, MV_PLAYER };
enum OPhase : uint8_t { OP_INPUT, OP_SEARCHING, OP_READY, OP_ERROR };
enum PlayMode : uint8_t { PM_LOOP = 0, PM_SINGLE = 1, PM_SHUFFLE = 2, PM_SEQ = 3 };
enum PlaySrc : uint8_t { PS_LOCAL = 0, PS_PLAYLIST = 1, PS_ONLINE = 2 };

struct PlaylistEntry {
  String path;
  String name;
  int count = 0;
};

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

static void scanM3u(const String& dir, int depth, String* out, int& count) {
  if (depth > 2 || count >= MAX_PLAYLISTS) return;
  SdEntry arr[24];
  int k = sdList(dir, arr, 24);
  for (int i = 0; i < k && count < MAX_PLAYLISTS; i++) {
    if (arr[i].name == ".." || arr[i].name.startsWith(".")) continue;
    String full = dir.endsWith("/") ? dir + arr[i].name : dir + "/" + arr[i].name;
    if (arr[i].isDir) {
      scanM3u(full, depth + 1, out, count);
    } else {
      String l = arr[i].name;
      l.toLowerCase();
      if (l.endsWith(".m3u") && full != FAV_PL_PATH) out[count++] = full;
    }
  }
}

static String prettyName(const String& path) {
  int slash = path.lastIndexOf('/');
  String base = slash >= 0 ? path.substring(slash + 1) : path;
  String l = base;
  l.toLowerCase();
  if (l.endsWith(".mp3") || l.endsWith(".m3u")) base = base.substring(0, base.length() - 4);
  return base;
}

static String utf8Limit(const String& s, int maxBytes) {
  if ((int)s.length() <= maxBytes) return s;
  int n = maxBytes;
  while (n > 0 && ((uint8_t)s[n] & 0xC0) == 0x80) n--;
  return s.substring(0, n);
}

static String sanitizeFileName(String s) {
  const char* bad = "/\\:*?\"<>|";
  for (size_t i = 0; i < strlen(bad); i++) s.replace(bad[i], '_');
  s.trim();
  return utf8Limit(s, 72);
}

static String makeDestPath(const OnlineSong& sg) {
  String base = sg.name;
  if (sg.artist.length()) base += " - " + sg.artist;
  base = sanitizeFileName(base);
  if (base.length() == 0) {
    char idb[32];
    snprintf(idb, sizeof(idb), "song_%lld", (long long)sg.id);
    base = String(idb);
  }
  return String("/music/") + base + ".mp3";
}

static String fmtTime(uint32_t sec) {
  char b[16];
  snprintf(b, sizeof(b), "%02lu:%02lu", (unsigned long)(sec / 60), (unsigned long)(sec % 60));
  return String(b);
}

static const char* playModeLabel(PlayMode m) {
  switch (m) {
    case PM_LOOP:    return "循环";
    case PM_SINGLE:  return "单曲";
    case PM_SHUFFLE: return "随机";
    case PM_SEQ:     return "顺序";
  }
  return "循环";
}

static int loadM3uTracks(const String& plPath, String* out, int maxCount) {
  if (!sdReady()) return 0;
  String txt;
  if (!sdReadText(plPath, txt, 12000)) return 0;
  int cnt = 0;
  int p = 0;
  while (p < (int)txt.length() && cnt < maxCount) {
    int nl = txt.indexOf('\n', p);
    if (nl < 0) nl = (int)txt.length();
    String line = txt.substring(p, nl);
    p = nl + 1;
    line.trim();
    if (line.length() == 0 || line.startsWith("#")) continue;
    if (!line.startsWith("/")) line = String("/") + line;
    out[cnt++] = line;
  }
  return cnt;
}

static bool saveM3uTracks(const String& plPath, const String* tracks, int count) {
  if (!sdReady()) return false;
  SD_MMC.mkdir("/music");
  String content = "#EXTM3U\n";
  for (int i = 0; i < count; i++) {
    content += tracks[i];
    content += '\n';
  }
  return sdWriteText(plPath, content);
}

struct MusicState {
  MView view = MV_LOCAL;
  MView backView = MV_LOCAL;
  PlayMode mode = PM_LOOP;
  PlaySrc playSrc = PS_LOCAL;

  // 本地全部曲目
  String tracks[MAX_TRACKS];
  int n = 0;
  int firstL = 0;
  int curIdx = -1;

  // 本地歌单
  PlaylistEntry playlists[MAX_PLAYLISTS];
  int plCount = 0;
  int firstPl = 0;
  int openPl = -1;                      // -1=歌单列表, >=0=正在查看的歌单索引
  String plTracks[MAX_PL_TRACKS];
  int plTrackCount = 0;
  int firstPlTrack = 0;
  int activePl = -1;                    // 当前正在播放的歌单索引
  int curPlTrack = -1;

  // 我喜欢缓存（用于播放页快速显示收藏状态）
  String favTracks[MAX_PL_TRACKS];
  int favCount = 0;

  // 在线
  OnlineSong songs[MAX_ONLINE];
  int sn = 0;
  int firstO = 0;
  int curOnline = -1;
  OPhase ophase = OP_INPUT;
  String keyword;
  String oerr;
  String notice;
  SoftKeyboard kb;

  // 刷新检测
  uint8_t lastState = 255;
  uint8_t prevPlayState = MUSIC_IDLE;
  uint32_t lastBucket = 0xFFFFFFFF;
  uint32_t lastSize = 0;
  uint8_t lastVol = 255;
  uint8_t lastDlState = DL_IDLE;
  uint32_t lastDlBucket = 0xFFFFFFFF;
};

static const int LOC_Y0 = 46, LOC_RH = 34, LOC_ROWS = 4;
static const int PL_Y0  = 46, PL_RH  = 34, PL_ROWS  = 4;
static const int PLD_Y0 = 46, PLD_RH = 34, PLD_ROWS = 4;
static const int ONL_Y0 = 74, ONL_RH = 34, ONL_ROWS = 3;

static bool isTrackSaved(const MusicState* s, const String& path) {
  for (int i = 0; i < s->n; i++) {
    if (s->tracks[i] == path) return true;
  }
  return false;
}

static bool isFavTrack(const MusicState* s, const String& path) {
  for (int i = 0; i < s->favCount; i++) {
    if (s->favTracks[i] == path) return true;
  }
  return false;
}

static void refreshFavCache(MusicState* s) {
  s->favCount = loadM3uTracks(FAV_PL_PATH, s->favTracks, MAX_PL_TRACKS);
}

static void refreshPlaylists(MusicState* s) {
  refreshFavCache(s);
  s->plCount = 0;
  s->playlists[0].path = FAV_PL_PATH;
  s->playlists[0].name = "我喜欢";
  s->playlists[0].count = s->favCount;
  s->plCount = 1;

  String found[MAX_PLAYLISTS];
  int fn = 0;
  if (sdReady()) scanM3u(SD_ROOT, 0, found, fn);
  String tmp[MAX_PL_TRACKS];
  for (int i = 0; i < fn && s->plCount < MAX_PLAYLISTS; i++) {
    s->playlists[s->plCount].path = found[i];
    s->playlists[s->plCount].name = prettyName(found[i]);
    s->playlists[s->plCount].count = loadM3uTracks(found[i], tmp, MAX_PL_TRACKS);
    s->plCount++;
  }
}

static void openPlaylistDetail(MusicState* s, int plIdx) {
  if (plIdx < 0 || plIdx >= s->plCount) return;
  s->openPl = plIdx;
  s->firstPlTrack = 0;
  s->plTrackCount = loadM3uTracks(s->playlists[plIdx].path, s->plTracks, MAX_PL_TRACKS);
  s->playlists[plIdx].count = s->plTrackCount;
}

static void refreshLocalTracks(MusicState* s) {
  s->n = 0;
  if (sdReady()) scanMp3(SD_ROOT, 0, s->tracks, s->n);
}

static void* musicCreate() {
  MusicState* s = new MusicState();
  Preferences p;
  p.begin("music", true);
  uint8_t v = p.getUChar("vol", 70);
  uint8_t m = p.getUChar("mode", PM_LOOP);
  p.end();
  if (v > 100) v = 70;
  if (m > PM_SEQ) m = PM_LOOP;
  musicSetVolume(v);
  s->mode = (PlayMode)m;

  refreshLocalTracks(s);
  refreshPlaylists(s);
  MusicInfo info;
  musicGetInfo(info);
  s->prevPlayState = info.state;
  if (info.state != MUSIC_IDLE) {
    s->view = MV_PLAYER;
    s->backView = info.stream ? MV_ONLINE : MV_LOCAL;
    s->playSrc = info.stream ? PS_ONLINE : PS_LOCAL;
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
  pr.putUChar("mode", (uint8_t)s->mode);
  pr.end();
  delete s;
}

static void playLocal(MusicState* s, int idx) {
  if (s->n <= 0) return;
  idx = ((idx % s->n) + s->n) % s->n;
  s->curIdx = idx;
  s->playSrc = PS_LOCAL;
  s->backView = MV_LOCAL;
  s->lastState = 255;
  s->prevPlayState = MUSIC_PLAYING;
  s->lastBucket = 0xFFFFFFFF;
  s->notice = "";
  musicPlay(s->tracks[idx].c_str());
  s->view = MV_PLAYER;
}

static void playFromPlaylist(MusicState* s, int plIdx, int idx) {
  if (plIdx < 0 || plIdx >= s->plCount) return;
  if (s->openPl != plIdx) openPlaylistDetail(s, plIdx);
  if (s->plTrackCount <= 0) { s->notice = "歌单暂无歌曲"; return; }
  idx = ((idx % s->plTrackCount) + s->plTrackCount) % s->plTrackCount;
  s->activePl = plIdx;
  s->curPlTrack = idx;
  s->playSrc = PS_PLAYLIST;
  s->backView = MV_PLAYLIST;
  s->lastState = 255;
  s->prevPlayState = MUSIC_PLAYING;
  s->lastBucket = 0xFFFFFFFF;
  s->notice = "";
  musicPlay(s->plTracks[idx].c_str());
  s->view = MV_PLAYER;
}

static void playOnline(MusicState* s, int idx) {
  if (s->sn <= 0) return;
  idx = ((idx % s->sn) + s->sn) % s->sn;
  s->curOnline = idx;
  s->playSrc = PS_ONLINE;
  s->backView = MV_ONLINE;
  s->lastState = 255;
  s->prevPlayState = MUSIC_PLAYING;
  s->lastBucket = 0xFFFFFFFF;
  s->notice = "";
  const OnlineSong& sg = s->songs[idx];
  String title = sg.name;
  if (sg.artist.length()) title += " - " + sg.artist;
  title = utf8Limit(title, 88);
  String url = onlineStreamUrl(sg.id);
  musicPlayStream(url.c_str(), title.c_str(), sg.durationMs);
  s->view = MV_PLAYER;
}

static void toggleFavorite(MusicState* s, const String& trackPath) {
  if (!sdReady()) { s->notice = "SD卡未挂载"; return; }
  if (trackPath.length() == 0) return;
  refreshFavCache(s);
  int found = -1;
  for (int i = 0; i < s->favCount; i++) {
    if (s->favTracks[i] == trackPath) { found = i; break; }
  }
  if (found >= 0) {
    for (int i = found; i < s->favCount - 1; i++) s->favTracks[i] = s->favTracks[i + 1];
    s->favCount--;
    if (saveM3uTracks(FAV_PL_PATH, s->favTracks, s->favCount)) {
      s->notice = "已移出我喜欢";
    }
  } else {
    if (s->favCount >= MAX_PL_TRACKS) { s->notice = "我喜欢已满"; return; }
    s->favTracks[s->favCount++] = trackPath;
    if (saveM3uTracks(FAV_PL_PATH, s->favTracks, s->favCount)) {
      s->notice = "已加入我喜欢";
    }
  }
  s->playlists[0].count = s->favCount;
  if (s->openPl == 0) openPlaylistDetail(s, 0);
}

static void removeTrackFromOpenPlaylist(MusicState* s, int idx) {
  if (s->openPl < 0 || s->openPl >= s->plCount) return;
  if (idx < 0 || idx >= s->plTrackCount) return;
  for (int i = idx; i < s->plTrackCount - 1; i++) s->plTracks[i] = s->plTracks[i + 1];
  s->plTrackCount--;
  saveM3uTracks(s->playlists[s->openPl].path, s->plTracks, s->plTrackCount);
  s->playlists[s->openPl].count = s->plTrackCount;
  if (s->openPl == 0) refreshFavCache(s);
  s->notice = "已从歌单移除";
}

static void stepTrack(MusicState* s, int dir, bool isAutoEnd) {
  if (isAutoEnd && s->mode == PM_SINGLE) {
    if (s->playSrc == PS_ONLINE && s->curOnline >= 0) playOnline(s, s->curOnline);
    else if (s->playSrc == PS_PLAYLIST && s->activePl >= 0) playFromPlaylist(s, s->activePl, s->curPlTrack);
    else if (s->curIdx >= 0) playLocal(s, s->curIdx);
    return;
  }

  auto pickNext = [&](int cur, int count) -> int {
    if (count <= 0) return -1;
    if (s->mode == PM_SHUFFLE && count > 1) {
      int r = (int)(esp_random() % (uint32_t)count);
      if (r == cur) r = (cur + 1) % count;
      return r;
    }
    if (isAutoEnd && s->mode == PM_SEQ && cur + dir >= count) return -1;
    return cur + dir;
  };

  if (s->playSrc == PS_ONLINE && s->sn > 0) {
    int cur = s->curOnline < 0 ? 0 : s->curOnline;
    int nxt = pickNext(cur, s->sn);
    if (nxt >= 0) playOnline(s, nxt);
    return;
  }
  if (s->playSrc == PS_PLAYLIST && s->activePl >= 0) {
    String tmp[MAX_PL_TRACKS];
    int cnt = loadM3uTracks(s->playlists[s->activePl].path, tmp, MAX_PL_TRACKS);
    if (cnt > 0) {
      int cur = s->curPlTrack < 0 ? 0 : s->curPlTrack;
      int nxt = pickNext(cur, cnt);
      if (nxt >= 0) playFromPlaylist(s, s->activePl, nxt);
    }
    return;
  }
  if (s->n > 0) {
    int cur = s->curIdx < 0 ? 0 : s->curIdx;
    int nxt = pickNext(cur, s->n);
    if (nxt >= 0) playLocal(s, nxt);
  }
}

static void startDownloadSong(MusicState* s, int idx) {
  if (idx < 0 || idx >= s->sn) return;
  if (!sdReady()) { s->notice = "SD卡未挂载，无法下载"; return; }
  if (!netConnected()) { s->notice = "未连接WiFi，无法下载"; return; }
  MusicDlInfo dl;
  musicGetDownloadInfo(dl);
  if (dl.state == DL_RUNNING) { s->notice = "已有歌曲正在下载"; return; }

  const OnlineSong& sg = s->songs[idx];
  String dest = makeDestPath(sg);
  if (isTrackSaved(s, dest)) {
    s->notice = "已存在: " + prettyName(dest);
    return;
  }
  String url = onlineStreamUrl(sg.id);
  if (musicDownload(url.c_str(), dest.c_str())) {
    s->notice = "开始下载: " + sg.name;
    s->lastDlState = DL_RUNNING;
    s->lastDlBucket = 0xFFFFFFFF;
  } else {
    s->notice = "启动下载失败";
  }
}

// ------------------------- 绘制 -------------------------
// 简洁布局：列表页 = 顶部 3 个标签 + 4 行列表 + 底部提示
//           播放页 = 返回/来源 + 标题信息 + 进度条 + 3 个主控 + 4 个功能键
static const int TAB_Y = 17, TAB_H = 24;
static const int ROW_H = 30, ROW_GAP = 4;

static void drawTabs(Canvas& c, MView view) {
  const char* names[3] = {"本地", "歌单", "在线"};
  int sel = (view == MV_LOCAL) ? 0 : (view == MV_PLAYLIST ? 1 : 2);
  for (int i = 0; i < 3; i++) {
    int x = 4 + i * 65;
    if (i == sel) {
      c.fillRoundRect(x, TAB_Y, 62, TAB_H, 6, 1);
      txtCenter(c, x + 31, TAB_Y + 17, names[i], TF_SMALL, 0);
    } else {
      c.drawRoundRect(x, TAB_Y, 62, TAB_H, 6, 1);
      txtCenter(c, x + 31, TAB_Y + 17, names[i], TF_SMALL, 1);
    }
  }
}

static void drawBottomFooter(Canvas& c, MusicState* s, const char* defaultTip) {
  MusicDlInfo dl;
  musicGetDownloadInfo(dl);
  if (dl.state == DL_RUNNING) {
    char b[48];
    if (dl.total > 0) {
      int pct = (int)((uint64_t)dl.bytes * 100 / dl.total);
      if (pct > 100) pct = 100;
      snprintf(b, sizeof(b), "下载中 %d%% (%luKB)", pct, (unsigned long)(dl.bytes / 1024));
    } else {
      snprintf(b, sizeof(b), "下载中 %luKB...", (unsigned long)(dl.bytes / 1024));
    }
    txtCenter(c, SCR_W / 2, 195, b, TF_SMALL);
    return;
  }
  if (s->notice.length()) {
    String m = txtEllipsize(c, s->notice, 192, TF_SMALL);
    txtCenter(c, SCR_W / 2, 195, m.c_str(), TF_SMALL);
    return;
  }
  txtCenter(c, SCR_W / 2, 195, defaultTip, TF_SMALL);
}

static void drawScrollBar(Canvas& c, int y0, int h, int rows, int total, int first) {
  if (total <= rows) return;
  c.drawRect(195, y0, 3, h, 1);
  int th = h * rows / total;
  if (th < 8) th = 8;
  int maxFirst = total - rows;
  int ty = y0 + (h - th) * first / (maxFirst > 0 ? maxFirst : 1);
  c.fillRect(195, ty, 3, th, 1);
}

static void drawLocal(Canvas& c, MusicState* s) {
  if (s->n == 0) {
    txtCenter(c, 100, 96, "暂无本地 MP3", TF_BODY);
    txtCenter(c, 100, 122, sdReady() ? "把 .mp3 放到 SD 卡根目录" : "SD 卡未挂载", TF_SMALL);
    txtCenter(c, 100, 146, "或到「在线」搜索下载", TF_SMALL);
    drawBottomFooter(c, s, "点顶部「在线」");
    return;
  }

  int total = s->n;
  if (s->firstL > total - LOC_ROWS) s->firstL = total > LOC_ROWS ? total - LOC_ROWS : 0;
  if (s->firstL < 0) s->firstL = 0;

  MusicInfo info;
  musicGetInfo(info);

  for (int i = 0; i < LOC_ROWS; i++) {
    int idx = s->firstL + i;
    if (idx >= total) break;
    int y = LOC_Y0 + i * LOC_RH;
    bool cur = (info.state != MUSIC_IDLE && !info.stream &&
                String(info.path) == s->tracks[idx]);
    c.drawRoundRect(4, y, 188, ROW_H, 6, 1);
    char num[8];
    snprintf(num, sizeof(num), "%02d", idx + 1);
    int tx = 12;
    if (cur) {
      c.fillRoundRect(8, y + 7, 3, 16, 1, 1);
      c.fillCircle(184, y + 15, 3, 1);
      tx = 15;
    }
    txtDraw(c, tx, y + 20, num, TF_SMALL);
    String nm = txtEllipsize(c, prettyName(s->tracks[idx]), cur ? 132 : 140, TF_BODY);
    txtDraw(c, 36, y + 20, nm.c_str(), TF_BODY);
  }
  drawScrollBar(c, LOC_Y0, LOC_ROWS * LOC_RH - ROW_GAP, LOC_ROWS, total, s->firstL);
  drawBottomFooter(c, s, "点歌名播放 · 上下翻页");
}

static void drawPlaylist(Canvas& c, MusicState* s) {
  if (s->openPl < 0) {
    int total = s->plCount;
    if (s->firstPl > total - PL_ROWS) s->firstPl = total > PL_ROWS ? total - PL_ROWS : 0;
    if (s->firstPl < 0) s->firstPl = 0;

    for (int i = 0; i < PL_ROWS; i++) {
      int idx = s->firstPl + i;
      if (idx >= total) break;
      int y = PL_Y0 + i * PL_RH;
      const PlaylistEntry& pl = s->playlists[idx];
      bool cur = (s->playSrc == PS_PLAYLIST && s->activePl == idx);
      c.drawRoundRect(4, y, 188, ROW_H, 6, 1);
      int tx = 12;
      if (cur) { c.fillRoundRect(8, y + 7, 3, 16, 1, 1); tx = 15; }
      String nm = txtEllipsize(c, pl.name, 128, TF_BODY);
      txtDraw(c, tx, y + 20, nm.c_str(), TF_BODY);
      char cntb[16];
      snprintf(cntb, sizeof(cntb), "%d 首", pl.count);
      txtRight(c, 184, y + 20, cntb, TF_SMALL);
    }
    drawScrollBar(c, PL_Y0, PL_ROWS * PL_RH - ROW_GAP, PL_ROWS, total, s->firstPl);
    drawBottomFooter(c, s, "点歌单进入 · /music/*.m3u");
    return;
  }

  // 歌单详情：顶部返回 + 歌名，下面 4 行（歌名 + 移出）
  const PlaylistEntry& pl = s->playlists[s->openPl];
  c.drawRoundRect(4, 17, 48, 24, 6, 1);
  txtCenter(c, 28, 34, "返回", TF_SMALL);
  String hdr = pl.name + " (" + String(s->plTrackCount) + ")";
  hdr = txtEllipsize(c, hdr, 134, TF_SMALL);
  txtDraw(c, 58, 35, hdr.c_str(), TF_SMALL);

  if (s->plTrackCount == 0) {
    txtCenter(c, 100, 102, "歌单还是空的", TF_BODY);
    txtCenter(c, 100, 128, "播放时点「收藏」加入", TF_SMALL);
    drawBottomFooter(c, s, "点左上角返回");
    return;
  }

  int total = s->plTrackCount;
  if (s->firstPlTrack > total - PLD_ROWS) s->firstPlTrack = total > PLD_ROWS ? total - PLD_ROWS : 0;
  if (s->firstPlTrack < 0) s->firstPlTrack = 0;

  MusicInfo info;
  musicGetInfo(info);

  for (int i = 0; i < PLD_ROWS; i++) {
    int idx = s->firstPlTrack + i;
    if (idx >= total) break;
    int y = PLD_Y0 + i * PLD_RH;
    bool cur = (info.state != MUSIC_IDLE && !info.stream &&
                String(info.path) == s->plTracks[idx]);
    c.drawRoundRect(4, y, 136, ROW_H, 6, 1);
    int tx = 12;
    if (cur) { c.fillRoundRect(8, y + 7, 3, 16, 1, 1); tx = 15; }
    String nm = txtEllipsize(c, prettyName(s->plTracks[idx]), cur ? 118 : 124, TF_BODY);
    txtDraw(c, tx, y + 20, nm.c_str(), TF_BODY);

    c.drawRoundRect(144, y, 48, ROW_H, 6, 1);
    txtCenter(c, 168, y + 20, "移出", TF_SMALL);
  }
  drawScrollBar(c, PLD_Y0, PLD_ROWS * PLD_RH - ROW_GAP, PLD_ROWS, total, s->firstPlTrack);
  drawBottomFooter(c, s, "点歌名播放 · 右侧移出");
}

static void drawOnline(Canvas& c, MusicState* s) {
  c.drawRoundRect(4, 46, 188, 24, 6, 1);
  String kw = s->keyword.length() ? ("搜: " + s->keyword) : String("搜索歌曲 / 歌手");
  kw = txtEllipsize(c, kw, 172, TF_SMALL);
  txtDraw(c, 12, 63, kw.c_str(), TF_SMALL);

  if (s->ophase == OP_INPUT) {
    txtCenter(c, 100, 106, "在线搜索与下载", TF_BODY);
    txtCenter(c, 100, 130, "点上方搜索框输入关键词", TF_SMALL);
    txtCenter(c, 100, 152, "支持拼音 · 下载到 /music", TF_SMALL);
    drawBottomFooter(c, s, "需要先连接 WiFi");
    return;
  }
  if (s->ophase == OP_SEARCHING) {
    txtCenter(c, 100, 108, "正在搜索...", TF_BODY);
    drawBottomFooter(c, s, "请稍候");
    return;
  }
  if (s->ophase == OP_ERROR) {
    txtCenter(c, 100, 106, "搜索失败", TF_BODY);
    String e = txtEllipsize(c, s->oerr, 184, TF_SMALL);
    txtCenter(c, 100, 130, e.c_str(), TF_SMALL);
    txtCenter(c, 100, 152, "点搜索框重试", TF_SMALL);
    drawBottomFooter(c, s, "检查 WiFi 连接");
    return;
  }
  if (s->sn <= 0) {
    txtCenter(c, 100, 108, "未找到相关歌曲", TF_BODY);
    txtCenter(c, 100, 132, "点上方搜索框换个关键词", TF_SMALL);
    drawBottomFooter(c, s, "");
    return;
  }

  int total = s->sn;
  if (s->firstO > total - ONL_ROWS) s->firstO = total > ONL_ROWS ? total - ONL_ROWS : 0;
  if (s->firstO < 0) s->firstO = 0;

  MusicInfo info;
  musicGetInfo(info);
  MusicDlInfo dl;
  musicGetDownloadInfo(dl);

  for (int i = 0; i < ONL_ROWS; i++) {
    int idx = s->firstO + i;
    if (idx >= total) break;
    int y = ONL_Y0 + i * ONL_RH;
    const OnlineSong& sg = s->songs[idx];
    String dest = makeDestPath(sg);
    bool cur = (info.state != MUSIC_IDLE && info.stream && idx == s->curOnline);

    c.drawRoundRect(4, y, 136, ROW_H, 6, 1);
    int tx = 10;
    if (cur) { c.fillRoundRect(8, y + 7, 3, 16, 1, 1); tx = 14; }
    String line = sg.name;
    if (sg.artist.length()) line += " - " + sg.artist;
    line = txtEllipsize(c, line, cur ? 120 : 126, TF_SMALL);
    txtDraw(c, tx, y + 19, line.c_str(), TF_SMALL);

    bool saved = isTrackSaved(s, dest);
    bool isThisDl = (dl.state == DL_RUNNING && String(dl.path) == dest);
    if (saved) {
      c.fillRoundRect(144, y, 48, ROW_H, 6, 1);
      txtCenter(c, 168, y + 19, "已存", TF_SMALL, 0);
    } else {
      c.drawRoundRect(144, y, 48, ROW_H, 6, 1);
      if (isThisDl) {
        if (dl.total > 0) {
          int pct = (int)((uint64_t)dl.bytes * 100 / dl.total);
          char b[12];
          snprintf(b, sizeof(b), "%d%%", pct > 100 ? 100 : pct);
          txtCenter(c, 168, y + 19, b, TF_SMALL);
        } else {
          txtCenter(c, 168, y + 19, "下..", TF_SMALL);
        }
      } else {
        txtCenter(c, 168, y + 19, "下载", TF_SMALL);
      }
    }
  }
  drawScrollBar(c, ONL_Y0, ONL_ROWS * ONL_RH - ROW_GAP, ONL_ROWS, total, s->firstO);
  drawBottomFooter(c, s, "点歌名播放 · 右侧下载");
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

  // 顶部：返回按钮 + 来源标签
  c.drawRoundRect(4, 17, 48, 24, 6, 1);
  txtCenter(c, 28, 34, "返回", TF_SMALL);
  txtRight(c, 196, 34, info.stream ? "在线" : "本地", TF_SMALL);

  String tMain = txtEllipsize(c, title, 188, TF_BODY);
  txtDraw(c, 4, 57, tMain.c_str(), TF_BODY);

  // 状态行：播放状态/码率 + 音量
  char base[40];
  if (info.state == MUSIC_ERROR) {
    snprintf(base, sizeof(base), "%s", info.stream ? "无法播放(网络/版权)" : "解码失败");
  } else if (info.state == MUSIC_PAUSED) {
    snprintf(base, sizeof(base), "已暂停");
  } else if (info.state == MUSIC_PLAYING) {
    if (info.kbps) snprintf(base, sizeof(base), "%u kbps  %u Hz", (unsigned)info.kbps, (unsigned)info.rate);
    else           snprintf(base, sizeof(base), "缓冲中...");
  } else {
    snprintf(base, sizeof(base), "已停止");
  }
  char sub[72];
  snprintf(sub, sizeof(sub), "%s · 音量 %u%%", base, (unsigned)info.volume);
  String tSub = txtEllipsize(c, String(sub), 190, TF_SMALL);
  txtDraw(c, 4, 74, tSub.c_str(), TF_SMALL);

  // 进度条与时间
  const int px = 8, py = 80, pw = 184, ph = 7;
  c.drawRoundRect(px, py, pw, ph, 3, 1);
  uint32_t total = info.totalMs;
  uint32_t elapsed = info.elapsedMs;
  if (total > 0) {
    if (elapsed > total) elapsed = total;
    int fill = (int)((uint64_t)(pw - 4) * elapsed / total);
    if (fill > 0) c.fillRoundRect(px + 2, py + 2, fill, ph - 4, 1, 1);
  }
  txtDraw(c, px, 102, fmtTime(elapsed / 1000).c_str(), TF_SMALL);
  txtRight(c, px + pw, 102, (total > 0 ? fmtTime(total / 1000) : String("--:--")).c_str(), TF_SMALL);

  // 主控制：上一首 / 播放暂停 / 下一首
  bool playing = (info.state == MUSIC_PLAYING);
  c.drawRoundRect(10, 109, 48, 44, 8, 1);
  uiIcon(c, IC_PREV, 34, 131, 1);
  c.fillRoundRect(70, 106, 60, 50, 12, 1);
  uiIcon(c, playing ? IC_PAUSE : IC_PLAY, 100, 131, 0);
  c.drawRoundRect(142, 109, 48, 44, 8, 1);
  uiIcon(c, IC_NEXT, 166, 131, 1);

  // 功能键：音量- / 音量+ / 模式 / 收藏或下载
  const int by = 162, bh = 30, bw = 44;
  c.drawRoundRect(4, by, bw, bh, 6, 1);
  c.fillRect(20, by + 14, 12, 2, 1);
  c.drawRoundRect(52, by, bw, bh, 6, 1);
  c.fillRect(68, by + 14, 12, 2, 1);
  c.fillRect(73, by + 9, 2, 12, 1);
  c.drawRoundRect(100, by, bw, bh, 6, 1);
  txtCenter(c, 122, by + 20, playModeLabel(s->mode), TF_SMALL);

  if (info.stream && s->curOnline >= 0 && s->curOnline < s->sn) {
    MusicDlInfo dl;
    musicGetDownloadInfo(dl);
    String dest = makeDestPath(s->songs[s->curOnline]);
    bool saved = isTrackSaved(s, dest);
    bool isThisDl = (dl.state == DL_RUNNING && String(dl.path) == dest);
    if (saved) {
      c.fillRoundRect(148, by, bw, bh, 6, 1);
      txtCenter(c, 170, by + 20, "已存", TF_SMALL, 0);
    } else {
      c.drawRoundRect(148, by, bw, bh, 6, 1);
      char db[12];
      if (isThisDl) {
        if (dl.total > 0) {
          int pct = (int)((uint64_t)dl.bytes * 100 / dl.total);
          snprintf(db, sizeof(db), "%d%%", pct > 100 ? 100 : pct);
        } else {
          snprintf(db, sizeof(db), "下..");
        }
        txtCenter(c, 170, by + 20, db, TF_SMALL);
      } else {
        txtCenter(c, 170, by + 20, "下载", TF_SMALL);
      }
    }
  } else {
    bool fav = (!info.stream && info.path[0] && isFavTrack(s, String(info.path)));
    if (fav) {
      c.fillRoundRect(148, by, bw, bh, 6, 1);
      txtCenter(c, 170, by + 20, "已藏", TF_SMALL, 0);
    } else {
      c.drawRoundRect(148, by, bw, bh, 6, 1);
      txtCenter(c, 170, by + 20, "收藏", TF_SMALL);
    }
  }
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
  if (s->view == MV_PLAYLIST && s->openPl >= 0) {   // 歌单详情自带顶部栏，不画标签
    drawPlaylist(c, s);
    return;
  }
  drawTabs(c, s->view);
  if (s->view == MV_LOCAL) drawLocal(c, s);
  else if (s->view == MV_PLAYLIST) drawPlaylist(c, s);
  else drawOnline(c, s);
}

// ------------------------- 事件 -------------------------
static bool pollDownloadChanged(MusicState* s) {
  MusicDlInfo dl;
  musicGetDownloadInfo(dl);
  uint32_t dlBucket = dl.total > 0 ? (dl.bytes * 20 / dl.total) : (dl.bytes / 16384);
  if (dl.state != s->lastDlState ||
      (dl.state == DL_RUNNING && dlBucket != s->lastDlBucket)) {
    uint8_t prev = s->lastDlState;
    s->lastDlState = dl.state;
    s->lastDlBucket = dlBucket;
    if (prev == DL_RUNNING && dl.state == DL_DONE) {
      refreshLocalTracks(s);
      s->notice = "已保存: " + prettyName(String(dl.path));
    } else if (prev == DL_RUNNING && dl.state == DL_ERROR) {
      s->notice = "下载失败";
    }
    return true;
  }
  return false;
}

static bool pollPlaybackTick(MusicState* s) {
  MusicInfo info;
  musicGetInfo(info);
  bool changed = false;
  if (s->prevPlayState == MUSIC_PLAYING && info.state == MUSIC_IDLE) {
    s->prevPlayState = MUSIC_IDLE;
    stepTrack(s, 1, true);
    musicGetInfo(info);
    changed = true;
  }
  s->prevPlayState = info.state;

  uint32_t bucket = (info.stream ? info.elapsedMs : info.pos) / 2000;
  if (info.state != s->lastState || bucket != s->lastBucket ||
      info.size != s->lastSize || info.volume != s->lastVol) {
    s->lastState = info.state;
    s->lastBucket = bucket;
    s->lastSize = info.size;
    s->lastVol = info.volume;
    changed = true;
  }
  return changed;
}

static bool musicEvent(void* p, const Event& e) {
  MusicState* s = (MusicState*)p;

  // 键盘优先
  if (s->kb.isOpen()) {
    int r = s->kb.handleEvent(e);
    if (r == 2) {
      s->keyword = String(s->kb.text());
      s->keyword.trim();
      s->kb.close();
      s->notice = "";
      if (s->keyword.length() == 0) {
        s->ophase = OP_INPUT;
      } else {
        s->ophase = OP_SEARCHING;
        s->firstO = 0;
        s->view = MV_ONLINE;
      }
      return true;
    }
    if (r < 0) { s->kb.close(); return true; }
    return r != 0;
  }

  if (e.type == Event::BACK) {
    if (s->view == MV_PLAYER) { s->view = s->backView; return true; }
    if (s->view == MV_PLAYLIST && s->openPl >= 0) { s->openPl = -1; return true; }
    return false;
  }

  // ---- 播放页 ----
  if (s->view == MV_PLAYER) {
    if (e.type == Event::TICK) {
      bool changed = pollDownloadChanged(s);
      if (pollPlaybackTick(s)) changed = true;
      return changed;
    }
    if (e.type == Event::KEY || e.type == Event::KEY2) {
      uint8_t v = musicGetVolume();
      if (e.type == Event::KEY) musicSetVolume(v > 5 ? v - 5 : 0);
      else                      musicSetVolume(v < 95 ? v + 5 : 100);
      s->lastVol = 255;
      return true;
    }
    if (e.type == Event::CONFIRM) {
      musicTogglePause();
      s->lastState = 255;
      return true;
    }
    if (e.type != Event::TAP) return false;

    // 左上角返回
    if (e.x >= 4 && e.x < 52 && e.y >= 15 && e.y <= 43) {
      s->view = s->backView;
      return true;
    }
    // 主控制：上一首 / 暂停 / 下一首
    if (e.y >= 104 && e.y <= 158) {
      if (e.x >= 66 && e.x < 134) {
        musicTogglePause();
        s->lastState = 255;
        return true;
      }
      stepTrack(s, e.x < 66 ? -1 : 1, false);
      return true;
    }
    // 底部功能键：音量- / 音量+ / 模式 / 收藏或下载
    if (e.y >= 160 && e.y < 196) {
      if (e.x < 50) {
        uint8_t v = musicGetVolume();
        musicSetVolume(v > 5 ? v - 5 : 0);
        s->lastVol = 255;
        return true;
      }
      if (e.x < 98) {
        uint8_t v = musicGetVolume();
        musicSetVolume(v < 95 ? v + 5 : 100);
        s->lastVol = 255;
        return true;
      }
      if (e.x < 146) {
        s->mode = (PlayMode)(((uint8_t)s->mode + 1) % 4);
        s->notice = String("模式: ") + playModeLabel(s->mode);
        return true;
      }
      MusicInfo info;
      musicGetInfo(info);
      if (info.stream && s->curOnline >= 0 && s->curOnline < s->sn) {
        startDownloadSong(s, s->curOnline);
      } else if (!info.stream && info.path[0]) {
        toggleFavorite(s, String(info.path));
      }
      return true;
    }
    return false;
  }

  // ---- 列表页：顶部 3 个标签（歌单详情页顶部是返回按钮，不按标签处理）----
  if (e.type == Event::TAP && e.y >= 15 && e.y <= 43 &&
      !(s->view == MV_PLAYLIST && s->openPl >= 0)) {
    s->notice = "";
    MView target = (e.x < 68) ? MV_LOCAL : (e.x < 133 ? MV_PLAYLIST : MV_ONLINE);
    if (s->view != target) {
      s->view = target;
      if (target == MV_PLAYLIST) refreshPlaylists(s);
      return true;
    }
    return false;
  }

  if (e.type == Event::TICK) {
    bool changed = pollDownloadChanged(s);
    if (pollPlaybackTick(s)) changed = true;
    if (s->view == MV_ONLINE && s->ophase == OP_SEARCHING) {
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
    return changed;
  }

  int total = 0, rows = LOC_ROWS;
  int* firstPtr = &s->firstL;
  if (s->view == MV_LOCAL) {
    total = s->n; rows = LOC_ROWS; firstPtr = &s->firstL;
  } else if (s->view == MV_PLAYLIST) {
    if (s->openPl < 0) { total = s->plCount; rows = PL_ROWS; firstPtr = &s->firstPl; }
    else               { total = s->plTrackCount; rows = PLD_ROWS; firstPtr = &s->firstPlTrack; }
  } else {
    total = (s->ophase == OP_READY) ? s->sn : 0;
    rows = ONL_ROWS;
    firstPtr = &s->firstO;
  }
  int maxFirst = total > rows ? total - rows : 0;

  if (e.type == Event::SWIPE) {
    if (abs(e.dx) > abs(e.dy)) {
      int dir = (e.dx < 0) ? 1 : -1;
      int cur = (s->view == MV_LOCAL) ? 0 : (s->view == MV_PLAYLIST ? 1 : 2);
      s->view = (MView)((cur + dir + 3) % 3);
      if (s->view == MV_PLAYLIST) refreshPlaylists(s);
      s->notice = "";
      return true;
    }
    int step = e.dy < 0 ? rows : -rows;
    *firstPtr = constrain(*firstPtr + step, 0, maxFirst);
    return true;
  }
  if (e.type == Event::KEY || e.type == Event::KEY2) {
    int step = (e.type == Event::KEY) ? -rows : rows;
    *firstPtr = constrain(*firstPtr + step, 0, maxFirst);
    return true;
  }
  if (e.type != Event::TAP) return false;

  // ---- 在线列表 ----
  if (s->view == MV_ONLINE) {
    if (s->ophase == OP_SEARCHING) return false;
    if (e.y >= 44 && e.y <= 72) {
      s->kb.open("搜索歌曲", s->keyword.c_str(), 60, false);
      return true;
    }
    if (s->ophase != OP_READY || s->sn <= 0) {
      if (e.y >= 74 && e.y <= 178) {
        s->kb.open("搜索歌曲", s->keyword.c_str(), 60, false);
        return true;
      }
      return false;
    }
    if (e.y < ONL_Y0 || e.y >= ONL_Y0 + ONL_ROWS * ONL_RH) return false;
    int idx = s->firstO + (e.y - ONL_Y0) / ONL_RH;
    if (idx < 0 || idx >= s->sn) return false;
    if (e.x >= 142) startDownloadSong(s, idx);
    else            playOnline(s, idx);
    return true;
  }

  // ---- 歌单页 ----
  if (s->view == MV_PLAYLIST) {
    if (s->openPl < 0) {
      if (e.y < PL_Y0 || e.y >= PL_Y0 + PL_ROWS * PL_RH) return false;
      int idx = s->firstPl + (e.y - PL_Y0) / PL_RH;
      if (idx < 0 || idx >= s->plCount) return false;
      openPlaylistDetail(s, idx);
      return true;
    }
    if (e.y >= 15 && e.y <= 43 && e.x < 56) {
      s->openPl = -1;
      return true;
    }
    if (e.y < PLD_Y0 || e.y >= PLD_Y0 + PLD_ROWS * PLD_RH) return false;
    int idx = s->firstPlTrack + (e.y - PLD_Y0) / PLD_RH;
    if (idx < 0 || idx >= s->plTrackCount) return false;
    if (e.x >= 142) removeTrackFromOpenPlaylist(s, idx);
    else            playFromPlaylist(s, s->openPl, idx);
    return true;
  }

  // ---- 本地列表 ----
  if (s->n <= 0) {
    if (e.y >= 74 && e.y <= 170) { s->view = MV_ONLINE; return true; }
    return false;
  }
  if (e.y < LOC_Y0 || e.y >= LOC_Y0 + LOC_ROWS * LOC_RH) return false;
  int idx = s->firstL + (e.y - LOC_Y0) / LOC_RH;
  if (idx < 0 || idx >= s->n) return false;
  playLocal(s, idx);
  return true;
}

const App musicApp = {
  "music", musicCreate, musicDestroy, nullptr, nullptr,
  musicDraw, musicEvent, 250
};
