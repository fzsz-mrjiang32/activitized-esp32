#include "apps.h"
#include "ui.h"
#include "config.h"
#include "audio.h"
#include "store.h"
#include "online.h"
#include "net.h"
#include "keyboard.h"
#include "cnfont.h"
#include <Preferences.h>
#include <SD_MMC.h>
#include <stdio.h>
#include <string.h>

static const int MAX_TRACKS = 64;
static const int MAX_ONLINE = 10;      // 与 online.cpp kPageSize 一致
static const int MAX_BROWSE = 25;
static const int MAX_HIST = 30;
static const int MAX_ONLINE_FAV = 40;
static const int MAX_PLAYLISTS = 12;
static const int MAX_PL_TRACKS = 64;
static const int PAGE_SIZE = 10;
// 4 列按钮统一网格：左右 4px 边距、4px 间距、每键 45px（>=40x20 触控下限）
static const int16_t ROW4_X[4] = {4, 53, 102, 151};
static const int16_t ROW4_W = 45;
static const int16_t ROW4_MID[3] = {51, 100, 149};  // 触摸命中分界（间隙中点）

static const char* FAV_PL_PATH   = "/.act.data/music/fav.m3u";
static const char* FAV_ONL_PATH  = "/.act.data/music/fav_online.tsv";
static const char* SEARCH_HIST   = "/.act.data/music/search_hist.txt";
static const char* PLAY_HIST     = "/.act.data/music/play_hist.txt";

enum MView : uint8_t { MV_LOCAL, MV_PLAYLIST, MV_ONLINE, MV_SEARCH, MV_BROWSE, MV_LYRICS, MV_PLAYER };
enum OPhase : uint8_t { OP_READY, OP_SEARCHING, OP_ERROR };
enum PlayMode : uint8_t { PM_LOOP = 0, PM_SINGLE = 1, PM_SHUFFLE = 2, PM_SEQ = 3 };
enum PlaySrc : uint8_t { PS_LOCAL = 0, PS_PLAYLIST = 1, PS_ONLINE = 2 };

struct PlaylistEntry {
  String path;
  String name;
  int count = 0;
  int onlineFav = 0;   // 1 = 在线收藏虚拟歌单
};

// ------------------------- SD 文本工具 -------------------------
static int loadLines(const char* path, String* out, int max) {
  String txt;
  if (!sdReady() || !sdReadText(path, txt, 16000)) return 0;
  int n = 0, p = 0;
  while (p < (int)txt.length() && n < max) {
    int nl = txt.indexOf('\n', p);
    if (nl < 0) nl = (int)txt.length();
    String line = txt.substring(p, nl);
    p = nl + 1;
    line.trim();
    if (line.length()) out[n++] = line;
  }
  return n;
}

static bool saveLines(const char* path, const String* lines, int n) {
  if (!sdReady()) return false;
  SD_MMC.mkdir("/.act.data/music");
  String content;
  for (int i = 0; i < n; i++) { content += lines[i]; content += '\n'; }
  return sdWriteText(path, content);
}

// 最新记录放第一行，去重，上限 max
static void recordHistory(const char* path, const String& line, int max) {
  if (!sdReady() || line.length() == 0) return;
  String old[MAX_HIST];
  int n = loadLines(path, old, MAX_HIST);
  String out[MAX_HIST];
  int k = 0;
  if (k < max) out[k++] = line;
  for (int i = 0; i < n && k < max; i++) {
    if (old[i] == line) continue;
    out[k++] = old[i];
  }
  saveLines(path, out, k);
}

static String encField(const String& s) {
  String r = s;
  r.replace("|", "%7C");
  r.replace("\t", " ");
  r.replace("\r", " ");
  r.replace("\n", " ");
  return r;
}
static String decField(const String& s) {
  String r = s;
  r.replace("%7C", "|");
  return r;
}

static String songToLine(const OnlineSong& s) {
  char buf[32];
  snprintf(buf, sizeof(buf), "%u|%lld|%lu|", (unsigned)s.source, (long long)s.id,
           (unsigned long)s.durationMs);
  return String(buf) + encField(s.name) + "|" + encField(s.artist) + "|" +
         encField(s.album) + "|" + encField(s.albumId) + "|" +
         encField(s.artistId) + "|" + encField(s.streamUrl);
}

static bool lineToSong(const String& line, OnlineSong& s) {
  int parts[9];
  int n = 0, p = 0;
  while (n < 9 && p <= (int)line.length()) {
    parts[n++] = p;
    int bar = line.indexOf('|', p);
    if (bar < 0) break;
    p = bar + 1;
  }
  if (n < 9) return false;
  auto field = [&](int i) -> String {
    int end = (i + 1 < n) ? parts[i + 1] : (int)line.length();
    return decField(line.substring(parts[i], end - 1));
  };
  s.source = (uint8_t)field(0).toInt();
  s.id = (int64_t)field(1).toDouble();
  s.durationMs = (uint32_t)field(2).toInt();
  s.name = field(3);
  s.artist = field(4);
  s.album = field(5);
  s.albumId = field(6);
  s.artistId = field(7);
  s.streamUrl = field(8);
  return s.name.length() > 0;
}

// ------------------------- 文件扫描 -------------------------
static void scanMp3(const String& dir, int depth, String* out, int& count) {
  if (depth > 3 || count >= MAX_TRACKS) return;
  SdEntry arr[32];
  int k = sdList(dir, arr, 32);
  for (int i = 0; i < k && count < MAX_TRACKS; i++) {
    if (arr[i].name == ".." || arr[i].name.startsWith(".")) continue;
    String full = dir.endsWith("/") ? dir + arr[i].name : dir + "/" + arr[i].name;
    if (arr[i].isDir) scanMp3(full, depth + 1, out, count);
    else {
      String l = arr[i].name; l.toLowerCase();
      if (l.endsWith(".mp3")) out[count++] = full;
    }
  }
}

static void scanM3u(const String& dir, int depth, String* out, int& count) {
  if (depth > 2 || count >= MAX_PLAYLISTS) return;
  SdEntry arr[32];
  int k = sdList(dir, arr, 32);
  for (int i = 0; i < k && count < MAX_PLAYLISTS; i++) {
    if (arr[i].name == ".." || arr[i].name.startsWith(".")) continue;
    String full = dir.endsWith("/") ? dir + arr[i].name : dir + "/" + arr[i].name;
    if (arr[i].isDir) scanM3u(full, depth + 1, out, count);
    else {
      String l = arr[i].name; l.toLowerCase();
      if (l.endsWith(".m3u") && full != FAV_PL_PATH) out[count++] = full;
    }
  }
}

static String prettyName(const String& path) {
  int slash = path.lastIndexOf('/');
  String base = slash >= 0 ? path.substring(slash + 1) : path;
  String l = base; l.toLowerCase();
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
  return String("/.act.data/music/") + base + ".mp3";
}

static String fmtTime(uint32_t sec) {
  char b[16];
  snprintf(b, sizeof(b), "%02lu:%02lu", (unsigned long)(sec / 60), (unsigned long)(sec % 60));
  return String(b);
}

static const char* playModeLabel(PlayMode m) {
  switch (m) {
    case PM_LOOP: return "循环";
    case PM_SINGLE: return "单曲";
    case PM_SHUFFLE: return "随机";
    case PM_SEQ: return "顺序";
  }
  return "循环";
}

static int loadM3uTracks(const String& plPath, String* out, int maxCount) {
  return loadLines(plPath.c_str(), out, maxCount);
}

static bool saveM3uTracks(const String& plPath, const String* tracks, int count) {
  return saveLines(plPath.c_str(), tracks, count);
}

// ------------------------- 状态 -------------------------
struct MusicState {
  MView view = MV_LOCAL;
  MView backView = MV_LOCAL;
  PlayMode mode = PM_LOOP;
  PlaySrc playSrc = PS_LOCAL;

  String tracks[MAX_TRACKS];
  int n = 0, firstL = 0, curIdx = -1;

  PlaylistEntry playlists[MAX_PLAYLISTS];
  int plCount = 0, firstPl = 0, openPl = -1;
  String plTracks[MAX_PL_TRACKS];
  int plTrackCount = 0, firstPlTrack = 0;
  int activePl = -1, curPlTrack = -1;
  String favTracks[MAX_PL_TRACKS];
  int favCount = 0;
  OnlineSong favOnline[MAX_ONLINE_FAV];
  int favOnlineCount = 0;

  // 在线搜索 / 分页
  uint8_t source = SRC_NETEASE;
  uint8_t searchKind = SK_SONG;   // 搜索类型：单曲 / 专辑 / 歌手
  String keyword;
  int page = 1, totalResults = 0;
  OnlineSong songs[MAX_ONLINE];
  int sn = 0, firstO = 0;
  OPhase ophase = OP_READY;
  String oerr;
  String searchHist[MAX_HIST];
  int searchHistCount = 0;
  String playHist[MAX_HIST];
  int playHistCount = 0;

  // 浏览（专辑/歌手）与歌词
  String browseTitle;
  OnlineSong browseSongs[MAX_BROWSE];
  int bn = 0, firstB = 0;
  MView browseBack = MV_PLAYER;
  String lyrics;
  ScrollView lyricsView;
  String lyricsTitle;
  MView lyricsBack = MV_PLAYER;
  bool lyricsWrapped = false;

  // 当前播放的在线歌曲快照（保证播放页/歌词/收藏不依赖列表位置）
  OnlineSong curSong;
  bool hasCurSong = false;

  SoftKeyboard kb;
  bool kbSearchHist = false;

  uint8_t lastState = 255;
  uint8_t prevPlayState = MUSIC_IDLE;
  uint32_t lastBucket = 0xFFFFFFFF;
  uint32_t lastSize = 0xFFFFFFFF;
  uint8_t lastVol = 255;
  uint8_t lastDlState = DL_IDLE;
  uint32_t lastDlBucket = 0xFFFFFFFF;
  int marqueeTick = 0;
  String notice;
};

static const int TAB_Y = 16, TAB_H = 22;
static const int LIST_Y0 = 44, LIST_RH = 34, LIST_ROWS = 4;

static void refreshFavCache(MusicState* s) {
  s->favCount = loadM3uTracks(FAV_PL_PATH, s->favTracks, MAX_PL_TRACKS);
  String lines[MAX_ONLINE_FAV];
  int n = loadLines(FAV_ONL_PATH, lines, MAX_ONLINE_FAV);
  s->favOnlineCount = 0;
  for (int i = 0; i < n; i++) {
    if (lineToSong(lines[i], s->favOnline[s->favOnlineCount])) s->favOnlineCount++;
  }
}

static void refreshPlaylists(MusicState* s) {
  refreshFavCache(s);
  s->plCount = 0;
  s->playlists[s->plCount].path = FAV_PL_PATH;
  s->playlists[s->plCount].name = "我喜欢";
  s->playlists[s->plCount].count = s->favCount;
  s->playlists[s->plCount].onlineFav = 0;
  s->plCount++;
  s->playlists[s->plCount].path = FAV_ONL_PATH;
  s->playlists[s->plCount].name = "在线收藏";
  s->playlists[s->plCount].count = s->favOnlineCount;
  s->playlists[s->plCount].onlineFav = 1;
  s->plCount++;

  String found[MAX_PLAYLISTS];
  int fn = 0;
  if (sdReady()) scanM3u(SD_ROOT, 0, found, fn);
  String tmp[MAX_PL_TRACKS];
  for (int i = 0; i < fn && s->plCount < MAX_PLAYLISTS; i++) {
    s->playlists[s->plCount].path = found[i];
    s->playlists[s->plCount].name = prettyName(found[i]);
    s->playlists[s->plCount].count = loadM3uTracks(found[i], tmp, MAX_PL_TRACKS);
    s->playlists[s->plCount].onlineFav = 0;
    s->plCount++;
  }
}

static void openPlaylistDetail(MusicState* s, int plIdx) {
  if (plIdx < 0 || plIdx >= s->plCount) return;
  s->openPl = plIdx;
  s->firstPlTrack = 0;
  if (s->playlists[plIdx].onlineFav) s->plTrackCount = s->favOnlineCount;
  else s->plTrackCount = loadM3uTracks(s->playlists[plIdx].path, s->plTracks, MAX_PL_TRACKS);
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
  s->source = p.getUChar("src", SRC_NETEASE);
  p.end();
  if (v > 100) v = 70;
  if (m > PM_SEQ) m = PM_LOOP;
  if (s->source >= SRC_COUNT) s->source = SRC_NETEASE;
  musicSetVolume(v);
  s->mode = (PlayMode)m;

  refreshLocalTracks(s);
  refreshPlaylists(s);
  s->searchHistCount = loadLines(SEARCH_HIST, s->searchHist, MAX_HIST);
  s->playHistCount = loadLines(PLAY_HIST, s->playHist, MAX_HIST);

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

// 标准 Intent 入口：IA_PLAY 播放传入的本地 MP3 路径
static void musicOnIntent(void* p, const Intent& intent) {
  MusicState* s = (MusicState*)p;
  if (intent.action != IA_PLAY || intent.data.length() == 0) return;
  String fp = intent.data;
  musicPlay(fp.c_str());
  s->view = MV_PLAYER;
  s->backView = MV_LOCAL;
  s->playSrc = PS_LOCAL;
  for (int i = 0; i < s->n; i++) {
    if (s->tracks[i] == fp) { s->curIdx = i; break; }
  }
}

static void musicDestroy(void* p) {
  MusicState* s = (MusicState*)p;
  Preferences pr;
  pr.begin("music", false);
  pr.putUChar("vol", musicGetVolume());
  pr.putUChar("mode", (uint8_t)s->mode);
  pr.putUChar("src", s->source);
  pr.end();
  delete s;
}

static void addPlayHistory(MusicState* s, const OnlineSong& sg) {
  recordHistory(PLAY_HIST, sg.name + " - " + sg.artist, MAX_HIST);
  s->playHistCount = loadLines(PLAY_HIST, s->playHist, MAX_HIST);
}

static void playOnlineSong(MusicState* s, const OnlineSong& sg);

static void playLocal(MusicState* s, int idx) {
  if (s->n <= 0) return;
  idx = ((idx % s->n) + s->n) % s->n;
  s->curIdx = idx;
  s->playSrc = PS_LOCAL;
  s->backView = MV_LOCAL;
  s->hasCurSong = false;
  s->lastState = 255;
  s->prevPlayState = MUSIC_PLAYING;
  s->lastBucket = 0xFFFFFFFF;
  s->lastSize = 0xFFFFFFFF;
  s->notice = "";
  musicPlay(s->tracks[idx].c_str());
  s->view = MV_PLAYER;
}

static void playFromPlaylist(MusicState* s, int plIdx, int idx) {
  if (plIdx < 0 || plIdx >= s->plCount) return;
  if (s->openPl != plIdx) openPlaylistDetail(s, plIdx);
  if (s->plTrackCount <= 0) return;
  idx = ((idx % s->plTrackCount) + s->plTrackCount) % s->plTrackCount;
  s->activePl = plIdx;
  s->curPlTrack = idx;
  s->playSrc = PS_PLAYLIST;
  s->backView = MV_PLAYLIST;
  s->lastState = 255;
  s->prevPlayState = MUSIC_PLAYING;
  s->lastBucket = 0xFFFFFFFF;
  s->lastSize = 0xFFFFFFFF;
  s->notice = "";
  if (s->playlists[plIdx].onlineFav) {
    playOnlineSong(s, s->favOnline[idx]);
    return;
  }
  musicPlay(s->plTracks[idx].c_str());
  s->hasCurSong = false;
  s->view = MV_PLAYER;
}

static void playOnlineSong(MusicState* s, const OnlineSong& sg) {
  OnlineSong copy = sg;
  String url = onlineResolveStream(copy);
  if (url.length() == 0) {
    s->notice = "无可用音源（版权限制）";
    return;
  }
  s->curSong = copy;
  s->hasCurSong = true;
  s->playSrc = PS_ONLINE;
  s->lastState = 255;
  s->prevPlayState = MUSIC_PLAYING;
  s->lastBucket = 0xFFFFFFFF;
  s->lastSize = 0xFFFFFFFF;
  s->notice = "";
  String title = copy.name;
  if (copy.artist.length()) title += " - " + copy.artist;
  title = utf8Limit(title, 88);
  musicPlayStream(url.c_str(), title.c_str(), copy.durationMs);
  addPlayHistory(s, copy);
  s->view = MV_PLAYER;
}

static void playFromBrowse(MusicState* s, int idx) {
  if (idx < 0 || idx >= s->bn) return;
  s->backView = MV_BROWSE;
  playOnlineSong(s, s->browseSongs[idx]);
}

static void toggleFavoriteLocal(MusicState* s, const String& trackPath) {
  if (!sdReady() || trackPath.length() == 0) return;
  refreshFavCache(s);
  int found = -1;
  for (int i = 0; i < s->favCount; i++) {
    if (s->favTracks[i] == trackPath) { found = i; break; }
  }
  if (found >= 0) {
    for (int i = found; i < s->favCount - 1; i++) s->favTracks[i] = s->favTracks[i + 1];
    s->favCount--;
    s->notice = "已取消收藏";
  } else {
    if (s->favCount >= MAX_PL_TRACKS) { s->notice = "收藏已满"; return; }
    s->favTracks[s->favCount++] = trackPath;
    s->notice = "已收藏";
  }
  saveM3uTracks(FAV_PL_PATH, s->favTracks, s->favCount);
  refreshPlaylists(s);
}

static void toggleFavoriteOnline(MusicState* s, const OnlineSong& sg) {
  if (!sdReady()) return;
  String line = songToLine(sg);
  int found = -1;
  for (int i = 0; i < s->favOnlineCount; i++) {
    if (songToLine(s->favOnline[i]) == line) { found = i; break; }
  }
  if (found >= 0) {
    for (int i = found; i < s->favOnlineCount - 1; i++) s->favOnline[i] = s->favOnline[i + 1];
    s->favOnlineCount--;
    s->notice = "已取消在线收藏";
  } else {
    if (s->favOnlineCount >= MAX_ONLINE_FAV) { s->notice = "收藏已满"; return; }
    s->favOnline[s->favOnlineCount++] = sg;
    s->notice = "已收藏在线歌曲";
  }
  String lines[MAX_ONLINE_FAV];
  for (int i = 0; i < s->favOnlineCount; i++) lines[i] = songToLine(s->favOnline[i]);
  saveLines(FAV_ONL_PATH, lines, s->favOnlineCount);
  refreshPlaylists(s);
}

static bool isOnlineFav(const MusicState* s, const OnlineSong& sg) {
  String line = songToLine(sg);
  for (int i = 0; i < s->favOnlineCount; i++) {
    if (songToLine(s->favOnline[i]) == line) return true;
  }
  return false;
}

static bool isTrackSaved(const MusicState* s, const String& path) {
  for (int i = 0; i < s->n; i++) if (s->tracks[i] == path) return true;
  return false;
}

static bool isFavTrack(const MusicState* s, const String& path) {
  for (int i = 0; i < s->favCount; i++) if (s->favTracks[i] == path) return true;
  return false;
}

static void startDownloadSong(MusicState* s, const OnlineSong& sg) {
  if (!sdReady()) { s->notice = "SD卡未挂载"; return; }
  if (!netConnected()) { s->notice = "未连接WiFi"; return; }
  MusicDlInfo dl;
  musicGetDownloadInfo(dl);
  if (dl.state == DL_RUNNING) { s->notice = "已有下载任务"; return; }
  String dest = makeDestPath(sg);
  if (isTrackSaved(s, dest)) { s->notice = "文件已存在"; return; }
  String url = onlineResolveStream(const_cast<OnlineSong&>(sg));
  if (url.length() == 0) { s->notice = "无可用音源"; return; }
  if (musicDownload(url.c_str(), dest.c_str())) {
    s->notice = "";
    s->lastDlState = DL_RUNNING;
    s->lastDlBucket = 0xFFFFFFFF;
  } else {
    s->notice = "下载启动失败";
  }
}

static void stepTrack(MusicState* s, int dir, bool isAutoEnd) {
  if (isAutoEnd && s->mode == PM_SINGLE) {
    if (s->playSrc == PS_ONLINE && s->hasCurSong) playOnlineSong(s, s->curSong);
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
  if (s->playSrc == PS_ONLINE && s->hasCurSong) {
    // 在线列表按当前页顺序切歌；浏览列表按浏览顺序切歌
    if (s->backView == MV_BROWSE && s->bn > 0) {
      int cur = -1;
      for (int i = 0; i < s->bn; i++) {
        if (s->browseSongs[i].name == s->curSong.name &&
            s->browseSongs[i].artist == s->curSong.artist) { cur = i; break; }
      }
      int nxt = pickNext(cur < 0 ? 0 : cur, s->bn);
      if (nxt >= 0) { playFromBrowse(s, nxt); return; }
    }
    if (s->sn > 0) {
      int cur = -1;
      for (int i = 0; i < s->sn; i++) {
        if (s->songs[i].name == s->curSong.name &&
            s->songs[i].artist == s->curSong.artist) { cur = i; break; }
      }
      int nxt = pickNext(cur < 0 ? 0 : cur, s->sn);
      if (nxt >= 0) { s->backView = MV_ONLINE; playOnlineSong(s, s->songs[nxt]); return; }
    }
    if (s->favOnlineCount > 0) {
      int nxt = pickNext(0, s->favOnlineCount);
      if (nxt >= 0) { s->backView = MV_PLAYLIST; playOnlineSong(s, s->favOnline[nxt]); }
    }
    return;
  }
  if (s->playSrc == PS_PLAYLIST && s->activePl >= 0) {
    String tmp[MAX_PL_TRACKS];
    int cnt = s->playlists[s->activePl].onlineFav ? s->favOnlineCount
              : loadM3uTracks(s->playlists[s->activePl].path, tmp, MAX_PL_TRACKS);
    if (cnt > 0) {
      int nxt = pickNext(s->curPlTrack < 0 ? 0 : s->curPlTrack, cnt);
      if (nxt >= 0) playFromPlaylist(s, s->activePl, nxt);
    }
    return;
  }
  if (s->n > 0) {
    int nxt = pickNext(s->curIdx < 0 ? 0 : s->curIdx, s->n);
    if (nxt >= 0) playLocal(s, nxt);
  }
}

// ------------------------- 绘制工具 -------------------------
// 长文本按字符缓慢往返滚动；短文本直接显示，绝不粗暴省略关键信息
static void drawScrollText(Canvas& c, const String& text, int16_t x, int16_t baseline,
                           int16_t maxW, TextFont font, int tick) {
  if (txtWidth(c, text.c_str(), font) <= maxW) {
    txtDraw(c, x, baseline, text.c_str(), font);
    return;
  }
  // 计算最大可显示字符数
  int p = 0, fitChars = 0;
  while (p < (int)text.length()) {
    uint32_t cp;
    int k = utf8Next(text.c_str() + p, cp);
    if (k <= 0) break;
    if (txtWidth(c, text.substring(0, p + k).c_str(), font) > maxW) break;
    p += k;
    fitChars++;
  }
  int totalChars = utf8Len(text.c_str());
  int span = totalChars - fitChars;
  if (span < 1) { txtDraw(c, x, baseline, txtEllipsize(c, text, maxW, font).c_str(), font); return; }
  int cycle = span * 2 + 10;
  int pos = (tick / 3) % cycle;
  if (pos > span + 10) pos = cycle - pos;
  if (pos > span) pos = span;
  int q = 0;
  for (int i = 0; i < pos; i++) {
    uint32_t cp;
    int k = utf8Next(text.c_str() + q, cp);
    if (k <= 0) break;
    q += k;
  }
  txtDraw(c, x, baseline, txtEllipsize(c, text.substring(q), maxW, font).c_str(), font);
}

static void drawTabs(Canvas& c, MView view, bool downloading) {
  const char* names[3] = {"本地", "歌单", "在线"};
  int sel = (view == MV_LOCAL) ? 0 : (view == MV_PLAYLIST ? 1 : 2);
  uiTabs(c, names, 3, sel);
  if (downloading) {
    MusicDlInfo dl;
    musicGetDownloadInfo(dl);
    int pct = dl.total > 0 ? (int)((uint64_t)dl.bytes * 100 / dl.total) : -1;
    char b[16];
    if (pct >= 0) snprintf(b, sizeof(b), "↓%d%%", pct > 100 ? 100 : pct);
    else snprintf(b, sizeof(b), "↓%luk", (unsigned long)(dl.bytes / 1024));
    txtRight(c, 196, TAB_Y + 16, b, TF_SMALL);
  }
}

static void drawSongRow(Canvas& c, int16_t y, int16_t h, const String& title,
                        const String& sub, bool cur, int tick) {
  if (cur) c.fillRect(0, y + 3, 3, h - 7, 1);
  // 基线随行高按比例缩放，避免 30px 在线行与 34px 本地行文字挤压分隔线
  int16_t titleBase = y + (h * 13) / 34;
  int16_t subBase   = y + (h * 27) / 34;
  String t = txtEllipsize(c, title, 166, TF_SMALL);
  drawScrollText(c, cur ? title : t, 8, titleBase, 166, TF_SMALL, cur ? tick : 0);
  String s = txtEllipsize(c, sub, 166, TF_SMALL);
  txtDraw(c, 8, subBase, s.c_str(), TF_SMALL);
  uiDivider(c, y + h - 1);
}

static void drawLocal(Canvas& c, MusicState* s) {
  if (s->n == 0) {
    txtCenter(c, SCR_W / 2, 100, "暂无本地 MP3", TF_BODY);
    return;
  }
  if (s->firstL > s->n - LIST_ROWS) s->firstL = s->n > LIST_ROWS ? s->n - LIST_ROWS : 0;
  if (s->firstL < 0) s->firstL = 0;
  MusicInfo info;
  musicGetInfo(info);
  for (int i = 0; i < LIST_ROWS; i++) {
    int idx = s->firstL + i;
    if (idx >= s->n) break;
    int y = LIST_Y0 + i * LIST_RH;
    bool cur = (info.state != MUSIC_IDLE && !info.stream && String(info.path) == s->tracks[idx]);
    drawSongRow(c, y, LIST_RH, prettyName(s->tracks[idx]),
                cur ? "播放中" : "本地", cur, s->marqueeTick);
  }
  uiScrollBar(c, LIST_Y0, LIST_ROWS * LIST_RH, s->n, LIST_ROWS, s->firstL);
}

static void drawPlaylist(Canvas& c, MusicState* s) {
  if (s->openPl < 0) {
    if (s->firstPl > s->plCount - LIST_ROWS) s->firstPl = s->plCount > LIST_ROWS ? s->plCount - LIST_ROWS : 0;
    for (int i = 0; i < LIST_ROWS; i++) {
      int idx = s->firstPl + i;
      if (idx >= s->plCount) break;
      int y = LIST_Y0 + i * LIST_RH;
      const PlaylistEntry& pl = s->playlists[idx];
      bool cur = (s->playSrc == PS_PLAYLIST && s->activePl == idx);
      if (cur) c.fillRect(0, y + 3, 3, LIST_RH - 7, 1);
      String nm = txtEllipsize(c, pl.name, 130, TF_BODY);
      txtDraw(c, 8, y + 20, nm.c_str(), TF_BODY);
      char cntb[16];
      snprintf(cntb, sizeof(cntb), "%d", pl.count);
      txtRight(c, 192, y + 20, cntb, TF_SMALL);
      uiDivider(c, y + LIST_RH - 1);
    }
    uiScrollBar(c, LIST_Y0, LIST_ROWS * LIST_RH, s->plCount, LIST_ROWS, s->firstPl);
    return;
  }
  // 歌单详情
  txtDraw(c, 8, 33, "<", TF_BODY);
  String hdr = txtEllipsize(c, s->playlists[s->openPl].name, 160, TF_SMALL);
  txtDraw(c, 30, 32, hdr.c_str(), TF_SMALL);
  c.drawLine(0, 40, SCR_W - 1, 40, 1);

  bool onlinePl = s->playlists[s->openPl].onlineFav != 0;
  int total = s->plTrackCount;
  if (s->firstPlTrack > total - LIST_ROWS) s->firstPlTrack = total > LIST_ROWS ? total - LIST_ROWS : 0;
  for (int i = 0; i < LIST_ROWS; i++) {
    int idx = s->firstPlTrack + i;
    if (idx >= total) break;
    int y = LIST_Y0 + i * LIST_RH;
    String title, sub;
    if (onlinePl) {
      title = s->favOnline[idx].name;
      sub = s->favOnline[idx].artist + " · " + fmtTime(s->favOnline[idx].durationMs / 1000);
    } else {
      title = prettyName(s->plTracks[idx]);
      sub = "本地";
    }
    drawSongRow(c, y, LIST_RH, title, sub, false, 0);
  }
  uiScrollBar(c, LIST_Y0, LIST_ROWS * LIST_RH, total, LIST_ROWS, s->firstPlTrack);
}

static const char* searchKindName(uint8_t kind) {
  if (kind == SK_ALBUM) return "专辑";
  if (kind == SK_ARTIST) return "歌手";
  return "单曲";
}

// 在线首页：只放音源与搜索入口，结果在独立 MV_SEARCH 页展示
static void drawOnline(Canvas& c, MusicState* s) {
  // 顶部标签栏（drawTabs）占 16..40，此处从 44 开始，绝不与之重叠
  String src = String(sourceName(s->source)) + ">";
  uiOutlined(c, 4, 44, 64, 22);
  txtCenter(c, 36, 60, src.c_str(), TF_SMALL);
  uiOutlined(c, 72, 44, 124, 22);
  String kw = s->keyword.length() ? ("搜: " + s->keyword) : String("搜索歌曲");
  txtDraw(c, 78, 60, txtEllipsize(c, kw, 112, TF_SMALL).c_str(), TF_SMALL);

  // 搜索类型 + 历史
  const char* kinds[4] = {"单曲", "专辑", "歌手", "历史"};
  for (int i = 0; i < 4; i++) {
    uiOutlined(c, ROW4_X[i], 68, ROW4_W, 20, i == (int)s->searchKind);
    txtCenter(c, ROW4_X[i] + 22, 83, kinds[i], TF_SMALL);
  }
  txtCenter(c, SCR_W / 2, 120, "选择类型并输入关键词", TF_BODY);
  if (s->searchHistCount > 0) {
    String recent = String("最近: ") + txtEllipsize(c, s->searchHist[0], 140, TF_SMALL);
    txtCenter(c, SCR_W / 2, 146, recent.c_str(), TF_SMALL);
  }
}

// 独立搜索结果页：顶部仅保留分页与类别切换，列表占满剩余空间
static const int SEARCH_Y0 = 64, SEARCH_RH = 44, SEARCH_ROWS = 3;

static void drawSearch(Canvas& c, MusicState* s) {
  // 第一行：返回 + 关键词（点击可重新搜索）
  txtDraw(c, 4, 32, "<", TF_BODY);
  c.drawLine(0, 38, SCR_W - 1, 38, 1);
  String kw = s->keyword.length() ? s->keyword : String("搜索");
  txtDraw(c, 48, 32, txtEllipsize(c, kw, 148, TF_SMALL).c_str(), TF_SMALL);

  // 第二行：上一页 / 页码 / 下一页 / 搜索类别
  int pages = s->totalResults > 0 ? ((s->totalResults + PAGE_SIZE - 1) / PAGE_SIZE) : 1;
  if (pages < 1) pages = 1;
  for (int i = 0; i < 4; i++) uiOutlined(c, ROW4_X[i], 40, ROW4_W, 22);
  txtCenter(c, ROW4_X[0] + 22, 56, "<", TF_BODY);
  char pg[16];
  snprintf(pg, sizeof(pg), "%d/%d", s->page, pages);
  txtCenter(c, ROW4_X[1] + 22, 56, pg, TF_SMALL);
  txtCenter(c, ROW4_X[2] + 22, 56, ">", TF_BODY);
  txtCenter(c, ROW4_X[3] + 22, 56, searchKindName(s->searchKind), TF_SMALL);

  if (s->ophase == OP_SEARCHING) {
    txtCenter(c, SCR_W / 2, 130, "搜索中...", TF_BODY);
    return;
  }
  if (s->ophase == OP_ERROR) {
    txtCenter(c, SCR_W / 2, 120, "搜索失败", TF_BODY);
    txtCenter(c, SCR_W / 2, 146, txtEllipsize(c, s->oerr, 184, TF_SMALL).c_str(), TF_SMALL);
    return;
  }
  if (s->sn <= 0) {
    txtCenter(c, SCR_W / 2, 130, "无结果", TF_BODY);
    if (s->oerr.length())
      txtCenter(c, SCR_W / 2, 154, txtEllipsize(c, s->oerr, 184, TF_SMALL).c_str(), TF_SMALL);
    return;
  }
  for (int i = 0; i < SEARCH_ROWS; i++) {
    int idx = s->firstO + i;
    if (idx >= s->sn) break;
    int y = SEARCH_Y0 + i * SEARCH_RH;
    const OnlineSong& sg = s->songs[idx];
    txtDraw(c, 8, y + 17, txtEllipsize(c, sg.name, 184, TF_SMALL).c_str(), TF_SMALL);
    String sub;
    if (s->searchKind == SK_ALBUM) sub = String("专辑") + (sg.artist.length() ? " · " + sg.artist : "");
    else if (s->searchKind == SK_ARTIST) sub = "歌手";
    else {
      sub = sg.artist;
      if (sg.album.length()) sub += " · " + sg.album;
      if (sg.durationMs > 0) sub += " " + fmtTime(sg.durationMs / 1000);
    }
    txtDraw(c, 8, y + 33, txtEllipsize(c, sub, 184, TF_SMALL).c_str(), TF_SMALL);
    uiDivider(c, y + SEARCH_RH - 2);
  }
  uiScrollBar(c, SEARCH_Y0, SEARCH_ROWS * SEARCH_RH, s->sn, SEARCH_ROWS, s->firstO);
}

static void drawBrowse(Canvas& c, MusicState* s) {
  txtDraw(c, 8, 32, "<", TF_BODY);
  String hdr = txtEllipsize(c, s->browseTitle, 160, TF_SMALL);
  txtDraw(c, 30, 32, hdr.c_str(), TF_SMALL);
  c.drawLine(0, 40, SCR_W - 1, 40, 1);
  if (s->bn == 0) {
    txtCenter(c, SCR_W / 2, 100, "暂无曲目", TF_BODY);
    return;
  }
  if (s->firstB > s->bn - LIST_ROWS) s->firstB = s->bn > LIST_ROWS ? s->bn - LIST_ROWS : 0;
  for (int i = 0; i < LIST_ROWS; i++) {
    int idx = s->firstB + i;
    if (idx >= s->bn) break;
    int y = LIST_Y0 + i * LIST_RH;
    const OnlineSong& sg = s->browseSongs[idx];
    String sub = sg.artist + "  " + fmtTime(sg.durationMs / 1000);
    drawSongRow(c, y, LIST_RH, sg.name, sub, false, 0);
  }
  uiScrollBar(c, LIST_Y0, LIST_ROWS * LIST_RH, s->bn, LIST_ROWS, s->firstB);
}

static void drawLyrics(Canvas& c, MusicState* s) {
  txtDraw(c, 8, 32, "<", TF_BODY);
  String hdr = txtEllipsize(c, s->lyricsTitle, 160, TF_SMALL);
  txtDraw(c, 30, 32, hdr.c_str(), TF_SMALL);
  c.drawLine(0, 40, SCR_W - 1, 40, 1);
  if (s->lyrics.length() == 0) {
    txtCenter(c, SCR_W / 2, 100, "暂无歌词", TF_BODY);
    return;
  }
  if (!s->lyricsWrapped) {
    s->lyricsView.wrap(c, s->lyrics, 190, TF_SMALL);
    s->lyricsWrapped = true;
  }
  s->lyricsView.draw(c, 4, 42, 196, 156, 15, TF_SMALL);
}

static void drawPlayer(Canvas& c, MusicState* s) {
  MusicInfo info;
  musicGetInfo(info);

  txtDraw(c, 8, 32, "<", TF_BODY);
  txtRight(c, 160, 32, info.stream ? sourceName(s->curSong.source) : "本地", TF_SMALL);
  if (s->hasCurSong && s->curSong.album.length())
    txtRight(c, 196, 32, "词", TF_SMALL);
  c.drawLine(0, 40, SCR_W - 1, 40, 1);

  String title = info.stream ? String(info.title) : (info.path[0] ? prettyName(String(info.path)) : String("未播放"));
  drawScrollText(c, title, 6, 60, 188, TF_BODY, s->marqueeTick);

  char st[48];
  if (info.state == MUSIC_ERROR) snprintf(st, sizeof(st), "无法播放(网络/版权)");
  else if (info.state == MUSIC_PAUSED) snprintf(st, sizeof(st), "已暂停");
  else if (info.state == MUSIC_PLAYING) {
    if (info.kbps) snprintf(st, sizeof(st), "%u kbps  %u Hz  音量%u%%", (unsigned)info.kbps,
                            (unsigned)info.rate, (unsigned)info.volume);
    else snprintf(st, sizeof(st), "缓冲中...  音量%u%%", (unsigned)info.volume);
  } else snprintf(st, sizeof(st), "已停止");
  txtDraw(c, 6, 76, txtEllipsize(c, String(st), 188, TF_SMALL).c_str(), TF_SMALL);

  const int px = 6, py = 82, pw = 188, ph = 7;
  c.drawRect(px, py, pw, ph, 1);
  uint32_t total = info.totalMs, elapsed = info.elapsedMs;
  if (total > 0) {
    if (elapsed > total) elapsed = total;
    int fill = (int)((uint64_t)(pw - 4) * elapsed / total);
    if (fill > 0) c.fillRect(px + 2, py + 2, fill, ph - 4, 1);
  }
  txtDraw(c, px, 102, fmtTime(elapsed / 1000).c_str(), TF_SMALL);
  txtRight(c, px + pw, 102, (total > 0 ? fmtTime(total / 1000) : String("--:--")).c_str(), TF_SMALL);

  bool playing = (info.state == MUSIC_PLAYING);
  c.drawRoundRect(8, 108, 50, 36, UI_RADIUS, 1);  uiIcon(c, IC_PREV, 33, 126, 1);
  c.fillRoundRect(70, 106, 60, 40, UI_RADIUS, 1); uiIcon(c, playing ? IC_PAUSE : IC_PLAY, 100, 126, 0);
  c.drawRoundRect(142, 108, 50, 36, UI_RADIUS, 1); uiIcon(c, IC_NEXT, 167, 126, 1);

  // 功能行 1：音量- / 音量+ / 模式 / 收藏
  for (int i = 0; i < 4; i++) uiOutlined(c, ROW4_X[i], 150, ROW4_W, 22);
  txtCenter(c, ROW4_X[0] + 22, 166, "−", TF_BODY);
  txtCenter(c, ROW4_X[1] + 22, 166, "+", TF_BODY);
  txtCenter(c, ROW4_X[2] + 22, 166, playModeLabel(s->mode), TF_SMALL);
  bool fav = info.stream ? (s->hasCurSong && isOnlineFav(s, s->curSong))
                         : (info.path[0] && isFavTrack(s, String(info.path)));
  if (fav) c.fillRect(ROW4_X[3], 150, ROW4_W, 22, 1);
  uiIconScaled(c, IC_HEART, ROW4_X[3] + 16, 153, 12, fav ? 0 : 1);

  // 功能行 2：下载 / 歌词 / 专辑 / 歌手（每键 >=40x20）
  const char* acts[4] = {"下载", "歌词", "专辑", "歌手"};
  for (int i = 0; i < 4; i++) {
    uiOutlined(c, ROW4_X[i], 176, ROW4_W, 22);
    txtCenter(c, ROW4_X[i] + 22, 192, acts[i], TF_SMALL);
  }
}

static void musicDraw(void* p, Canvas& c) {
  MusicState* s = (MusicState*)p;
  c.fillScreen(0);
  if (s->kb.isOpen()) { s->kb.draw(c); return; }
  MusicDlInfo dl;
  musicGetDownloadInfo(dl);
  if (s->view == MV_PLAYER) { drawPlayer(c, s); return; }
  if (s->view == MV_BROWSE) { drawBrowse(c, s); return; }
  if (s->view == MV_LYRICS) { drawLyrics(c, s); return; }
  if (s->view == MV_SEARCH) { drawSearch(c, s); return; }
  // 歌单详情页自带返回栏，不能再叠画标签栏（否则返回按钮与"本地/歌单/在线"重叠）
  if (!(s->view == MV_PLAYLIST && s->openPl >= 0)) {
    drawTabs(c, s->view, dl.state == DL_RUNNING);
  }
  if (s->view == MV_LOCAL) drawLocal(c, s);
  else if (s->view == MV_PLAYLIST) drawPlaylist(c, s);
  else drawOnline(c, s);
  if (s->notice.length()) {
    txtCenter(c, SCR_W / 2, 197, txtEllipsize(c, s->notice, 190, TF_SMALL).c_str(), TF_SMALL);
  }
}

// ------------------------- 搜索 / 浏览 / 歌词动作 -------------------------
static void doSearch(MusicState* s) {
  if (!netConnected()) { s->oerr = "未连接 WiFi"; s->ophase = OP_ERROR; return; }
  recordHistory(SEARCH_HIST, s->keyword, MAX_HIST);
  s->searchHistCount = loadLines(SEARCH_HIST, s->searchHist, MAX_HIST);
  s->page = 1;
  s->firstO = 0;
  s->oerr = "";
  s->view = MV_SEARCH;     // 独立结果页，顶部不再堆叠搜索控件
  s->ophase = OP_SEARCHING;
}

static void doSearchPage(MusicState* s, int page) {
  if (!netConnected()) { s->oerr = "未连接 WiFi"; s->ophase = OP_ERROR; return; }
  if (page < 1) page = 1;
  if (s->totalResults > 0) {
    int maxPage = (s->totalResults + PAGE_SIZE - 1) / PAGE_SIZE;
    if (page > maxPage) page = maxPage;
  }
  s->page = page;
  s->firstO = 0;
  s->oerr = "";
  s->ophase = OP_SEARCHING;
}

static void loadLyricsFor(MusicState* s) {
  if (!netConnected() || !s->hasCurSong) return;
  s->lyrics = "";
  String lrc;
  if (onlineLyrics(s->curSong, lrc)) {
    // 去掉 [mm:ss.xx] 时间标签，保留纯文本多行歌词（支持中/俄/日/英）
    String clean;
    int p = 0;
    while (p < (int)lrc.length()) {
      int nl = lrc.indexOf('\n', p);
      if (nl < 0) nl = (int)lrc.length();
      String line = lrc.substring(p, nl);
      p = nl + 1;
      while (line.length() && line[0] == '[') {
        int close = line.indexOf(']');
        if (close < 0) break;
        line = line.substring(close + 1);
      }
      line.trim();
      if (line.length()) { clean += line; clean += '\n'; }
    }
    s->lyrics = clean;
  }
  s->lyricsTitle = s->curSong.name;
  s->lyricsView.reset();
  s->lyricsWrapped = false;
  s->lyricsBack = MV_PLAYER;
  s->view = MV_LYRICS;
}

static void loadBrowse(MusicState* s, bool album) {
  if (!s->hasCurSong || !netConnected()) { s->notice = "需要联网"; return; }
  const OnlineSong& sg = s->curSong;
  String id = album ? sg.albumId : sg.artistId;
  if (!album && sg.source == SRC_NETEASE) id = sg.artist;  // 网易云按歌手名搜
  if (id.length() == 0) { s->notice = album ? "无专辑信息" : "无歌手信息"; return; }
  s->bn = album ? onlineAlbumTracks(sg.source, id, s->browseSongs, MAX_BROWSE)
                : onlineArtistTracks(sg.source, id, s->browseSongs, MAX_BROWSE);
  s->browseTitle = album ? sg.album : sg.artist;
  s->firstB = 0;
  s->browseBack = (s->view == MV_SEARCH) ? MV_SEARCH : MV_PLAYER;
  s->view = MV_BROWSE;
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
      s->notice = "下载失败（音源不可下载）";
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
  // 仅真正播放时才需要滚动字幕；且节流到每 3 个 tick（750ms）动一格。
  // 绝不能对静态视图（如 MV_ONLINE）无条件 changed=true：局刷 0.3s 会占满主循环，
  // 导致 touch.poll() 被饿死，表现为"切到在线页/点切换音源就卡住"。
  if (info.state == MUSIC_PLAYING) {
    s->marqueeTick++;
    if ((s->marqueeTick % 3) == 0) changed = true;
  }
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

static void openKeyboard(MusicState* s, bool hist) {
  s->kbSearchHist = hist;
  if (hist && s->searchHistCount > 0) s->kb.open("搜索历史", s->searchHist[0].c_str(), 60, false);
  else s->kb.open("搜索歌曲", s->keyword.c_str(), 60, false);
}

static bool musicEvent(void* p, const Event& e) {
  MusicState* s = (MusicState*)p;

  if (s->kb.isOpen()) {
    int r = s->kb.handleEvent(e);
    if (r == 2) {
      String v = String(s->kb.text());
      v.trim();
      s->kb.close();
      s->notice = "";
      if (v.length()) {
        s->keyword = v;
        doSearch(s);
      }
      return true;
    }
    if (r < 0) { s->kb.close(); return true; }
    return r != 0;
  }

  if (e.type == Event::BACK) {
    if (s->notice.length()) { s->notice = ""; return true; }
    if (s->view == MV_LYRICS) { s->view = s->lyricsBack; return true; }
    if (s->view == MV_BROWSE) { s->view = s->browseBack; return true; }
    if (s->view == MV_PLAYER) { s->view = s->backView; return true; }
    if (s->view == MV_SEARCH) { s->view = MV_ONLINE; return true; }
    if (s->view == MV_PLAYLIST && s->openPl >= 0) { s->openPl = -1; return true; }
    return false;
  }

  if (e.type == Event::TICK) {
    bool changed = pollDownloadChanged(s);
    if (pollPlaybackTick(s)) changed = true;
    if ((s->view == MV_ONLINE || s->view == MV_SEARCH) && s->ophase == OP_SEARCHING) {
      int total = 0;
      int got = onlineSearchKind(s->keyword, s->source, s->searchKind, s->page,
                                 s->songs, MAX_ONLINE, &total);
      s->sn = got;
      s->totalResults = total;
      s->firstO = 0;
      s->oerr = "";
      if (got > 0) {
        s->ophase = OP_READY;
      } else if (onlineLastFailed()) {
        s->ophase = OP_ERROR;
        s->oerr = "连接音源失败";
      } else if (s->source == SRC_SPOTIFY && !spotifyTokenGet().length()) {
        s->ophase = OP_READY;
        s->oerr = "需 /.act.data/spotify.txt";
      } else {
        s->ophase = OP_READY;
        if (total > 0) s->oerr = "本页无结果";
      }
      changed = true;
    }
    return changed;
  }

  // ---- 播放页 ----
  if (s->view == MV_PLAYER) {
    if (e.type == Event::KEY || e.type == Event::KEY2) {
      uint8_t v = musicGetVolume();
      if (e.type == Event::KEY) musicSetVolume(v > 5 ? v - 5 : 0);
      else                      musicSetVolume(v < 95 ? v + 5 : 100);
      s->lastVol = 255;
      return true;
    }
    if (e.type == Event::CONFIRM) { musicTogglePause(); s->lastState = 255; return true; }
    if (e.type != Event::TAP) return false;

    if (e.y < 40) {
      if (e.x < 40) { s->view = s->backView; return true; }
      if (e.x >= 160) { loadLyricsFor(s); return true; }   // 顶部「词」
      return false;
    }
    if (e.y >= 104 && e.y <= 148) {
      if (e.x >= 66 && e.x < 134) { musicTogglePause(); s->lastState = 255; return true; }
      stepTrack(s, e.x < 66 ? -1 : 1, false);
      return true;
    }
    if (e.y >= 148 && e.y < 174) {
      if (e.x < ROW4_MID[0]) { uint8_t v = musicGetVolume(); musicSetVolume(v > 5 ? v - 5 : 0); s->lastVol = 255; return true; }
      if (e.x < ROW4_MID[1]) { uint8_t v = musicGetVolume(); musicSetVolume(v < 95 ? v + 5 : 100); s->lastVol = 255; return true; }
      if (e.x < ROW4_MID[2]) { s->mode = (PlayMode)(((uint8_t)s->mode + 1) % 4); return true; }
      MusicInfo info; musicGetInfo(info);
      if (info.stream) { if (s->hasCurSong) toggleFavoriteOnline(s, s->curSong); }
      else if (info.path[0]) toggleFavoriteLocal(s, String(info.path));
      return true;
    }
    if (e.y >= 174 && e.y <= 199) {
      MusicInfo info; musicGetInfo(info);
      if (e.x < ROW4_MID[0]) {
        if (s->hasCurSong) startDownloadSong(s, s->curSong);
        else s->notice = "本地歌曲无需下载";
      } else if (e.x < ROW4_MID[1]) {
        loadLyricsFor(s);
      } else if (e.x < ROW4_MID[2]) {
        loadBrowse(s, true);
      } else {
        loadBrowse(s, false);
      }
      return true;
    }
    return false;
  }

  // ---- 歌词页 ----
  if (s->view == MV_LYRICS) {
    if (e.type == Event::SWIPE) {
      s->lyricsView.scrollBy(e.dy < 0 ? 4 : -4);
      return true;
    }
    if (e.type == Event::KEY)  { s->lyricsView.scrollBy(-5); return true; }
    if (e.type == Event::KEY2) { s->lyricsView.scrollBy(5);  return true; }
    if (e.type == Event::TAP) {
      if (e.y < 40 && e.x < 40) { s->view = s->lyricsBack; return true; }
      s->lyricsView.scrollBy(e.y > 110 ? 5 : -5);
      return true;
    }
    return false;
  }

  // ---- 专辑/歌手浏览页 ----
  if (s->view == MV_BROWSE) {
    int maxFirst = s->bn > LIST_ROWS ? s->bn - LIST_ROWS : 0;
    if (e.type == Event::SWIPE) {
      s->firstB = constrain(s->firstB + (e.dy < 0 ? LIST_ROWS : -LIST_ROWS), 0, maxFirst);
      return true;
    }
    if (e.type == Event::KEY)  { s->firstB = constrain(s->firstB - LIST_ROWS, 0, maxFirst); return true; }
    if (e.type == Event::KEY2) { s->firstB = constrain(s->firstB + LIST_ROWS, 0, maxFirst); return true; }
    if (e.type == Event::TAP) {
      if (e.y < 40 && e.x < 40) { s->view = s->browseBack; return true; }
      if (e.y < LIST_Y0 || e.y >= LIST_Y0 + LIST_ROWS * LIST_RH) return false;
      int idx = s->firstB + (e.y - LIST_Y0) / LIST_RH;
      if (idx >= 0 && idx < s->bn) playFromBrowse(s, idx);
      return true;
    }
    return false;
  }

  // ---- 顶部标签（歌单/浏览/搜索详情页自带返回栏，不参与标签命中）----
  if (e.type == Event::TAP && e.y >= 14 && e.y <= 40 &&
      s->view != MV_BROWSE && !(s->view == MV_PLAYLIST && s->openPl >= 0)) {
    s->notice = "";
    MView target = (e.x < 66) ? MV_LOCAL : (e.x < 132 ? MV_PLAYLIST : MV_ONLINE);
    if (s->view != target) {
      s->view = target;
      if (target == MV_PLAYLIST) refreshPlaylists(s);
      return true;
    }
    return false;
  }

  // ---- 在线首页 ----
  if (s->view == MV_ONLINE) {
    auto onlineButtonHit = [&](int16_t x, int16_t y) -> bool {
      if (y >= 42 && y <= 66) {
        if (x < 70) {
          s->source = (uint8_t)((s->source + 1) % SRC_COUNT);
          s->sn = 0; s->totalResults = 0; s->page = 1; s->oerr = ""; s->ophase = OP_READY;
          if (s->source == SRC_SPOTIFY && !spotifyTokenGet().length())
            s->notice = "需 /.act.data/spotify.txt";
          return true;
        }
        openKeyboard(s, false);
        return true;
      }
      if (y >= 68 && y <= 88) {
        if (x < ROW4_MID[0]) { s->searchKind = SK_SONG; openKeyboard(s, false); return true; }
        if (x < ROW4_MID[1]) { s->searchKind = SK_ALBUM; openKeyboard(s, false); return true; }
        if (x < ROW4_MID[2]) { s->searchKind = SK_ARTIST; openKeyboard(s, false); return true; }
        openKeyboard(s, true);   // 历史
        return true;
      }
      return false;
    };
    if (e.type == Event::TAP && onlineButtonHit(e.x, e.y)) return true;
    if (e.type == Event::SWIPE) {
      if (e.y >= 42 && e.y <= 88 && abs(e.dx) <= 28 && abs(e.dy) <= 28 &&
          onlineButtonHit(e.x, e.y)) return true;
      if (abs(e.dx) > abs(e.dy)) {
        s->source = (uint8_t)((s->source + (e.dx < 0 ? 1 : SRC_COUNT - 1)) % SRC_COUNT);
        s->sn = 0; s->totalResults = 0; s->page = 1; s->oerr = ""; s->ophase = OP_READY;
        return true;
      }
      return true;
    }
    return false;
  }

  // ---- 独立搜索结果页 ----
  if (s->view == MV_SEARCH) {
    if (e.type == Event::BACK) { s->view = MV_ONLINE; return true; }
    if (e.type == Event::TAP) {
      if (e.y < 38) {
        if (e.x < 44) { s->view = MV_ONLINE; return true; }
        openKeyboard(s, false);   // 重新输入关键词
        return true;
      }
      if (e.y >= 40 && e.y <= 62) {
        if (e.x < ROW4_MID[0]) { doSearchPage(s, s->page - 1); return true; }
        if (e.x < ROW4_MID[1]) { s->page = 1; doSearchPage(s, 1); return true; }
        if (e.x < ROW4_MID[2]) { doSearchPage(s, s->page + 1); return true; }
        // 切换搜索类别（单曲/专辑/歌手）并重新检索
        s->searchKind = (uint8_t)((s->searchKind + 1) % 3);
        doSearchPage(s, 1);
        return true;
      }
      if (s->ophase == OP_READY && s->sn > 0 &&
          e.y >= SEARCH_Y0 && e.y < SEARCH_Y0 + SEARCH_ROWS * SEARCH_RH) {
        int idx = s->firstO + (e.y - SEARCH_Y0) / SEARCH_RH;
        if (idx >= 0 && idx < s->sn) {
          OnlineSong pick = s->songs[idx];
          if (s->searchKind == SK_SONG) {
            s->backView = MV_SEARCH;
            playOnlineSong(s, pick);
          } else {
            s->curSong = pick;
            s->hasCurSong = true;
            loadBrowse(s, s->searchKind == SK_ALBUM);
          }
        }
        return true;
      }
      return false;
    }
    if (e.type == Event::SWIPE) {
      if (abs(e.dx) > abs(e.dy)) { doSearchPage(s, s->page + (e.dx < 0 ? 1 : -1)); return true; }
      int maxFirst = s->sn > SEARCH_ROWS ? s->sn - SEARCH_ROWS : 0;
      s->firstO = constrain(s->firstO + (e.dy < 0 ? SEARCH_ROWS : -SEARCH_ROWS), 0, maxFirst);
      return true;
    }
    if (e.type == Event::KEY)  { doSearchPage(s, s->page - 1); return true; }
    if (e.type == Event::KEY2) { doSearchPage(s, s->page + 1); return true; }
    return false;
  }

  int total = 0, rows = LIST_ROWS;
  int* firstPtr = &s->firstL;
  if (s->view == MV_LOCAL) { total = s->n; firstPtr = &s->firstL; }
  else if (s->view == MV_PLAYLIST) {
    if (s->openPl < 0) { total = s->plCount; firstPtr = &s->firstPl; }
    else { total = s->plTrackCount; firstPtr = &s->firstPlTrack; }
  }
  int maxFirst = total > rows ? total - rows : 0;

  if (e.type == Event::SWIPE) {
    if (abs(e.dx) > abs(e.dy)) {
      int cur = (s->view == MV_LOCAL) ? 0 : 1;
      s->view = (MView)((cur + (e.dx < 0 ? 1 : 2)) % 3);
      if (s->view == MV_PLAYLIST) refreshPlaylists(s);
      return true;
    }
    *firstPtr = constrain(*firstPtr + (e.dy < 0 ? rows : -rows), 0, maxFirst);
    return true;
  }
  if (e.type == Event::KEY)  { *firstPtr = constrain(*firstPtr - rows, 0, maxFirst); return true; }
  if (e.type == Event::KEY2) { *firstPtr = constrain(*firstPtr + rows, 0, maxFirst); return true; }
  if (e.type != Event::TAP) return false;

  // ---- 歌单页 ----
  if (s->view == MV_PLAYLIST) {
    if (s->openPl < 0) {
      if (e.y < LIST_Y0 || e.y >= LIST_Y0 + LIST_ROWS * LIST_RH) return false;
      int idx = s->firstPl + (e.y - LIST_Y0) / LIST_RH;
      if (idx >= 0 && idx < s->plCount) openPlaylistDetail(s, idx);
      return true;
    }
    if (e.y < 40 && e.x < 40) { s->openPl = -1; return true; }
    if (e.y < LIST_Y0 || e.y >= LIST_Y0 + LIST_ROWS * LIST_RH) return false;
    int idx = s->firstPlTrack + (e.y - LIST_Y0) / LIST_RH;
    if (idx >= 0 && idx < s->plTrackCount) playFromPlaylist(s, s->openPl, idx);
    return true;
  }

  // ---- 本地列表 ----
  if (e.y < LIST_Y0 || e.y >= LIST_Y0 + LIST_ROWS * LIST_RH) return false;
  int idx = s->firstL + (e.y - LIST_Y0) / LIST_RH;
  if (idx >= 0 && idx < s->n) playLocal(s, idx);
  return true;
}

const App musicApp = {
  "music", musicCreate, musicDestroy, nullptr, nullptr,
  musicDraw, musicEvent, 250, musicOnIntent, nullptr
};

// ======================== Spotify Bearer Token 设置 ========================
struct SpState {
  SoftKeyboard kb;
  String err;
};
static void* spCreate() {
  SpState* s = new SpState();
  s->kb.open("Spotify Token", spotifyTokenGet().c_str(), 220, false);
  return s;
}
static void spDestroy(void* p) { delete (SpState*)p; }
static void spDraw(void* p, Canvas& c) {
  SpState* s = (SpState*)p;
  c.fillScreen(0);
  if (s->err.length()) {
    txtCenter(c, SCR_W / 2, 100, s->err.c_str(), TF_SMALL);
    uiFooterHint(c, "双击 BOOT 返回");
    return;
  }
  s->kb.draw(c);
}
static bool spEvent(void* p, const Event& e) {
  SpState* s = (SpState*)p;
  if (s->err.length()) {          // 保存失败态：任意 BOOT 双击退出（显式失败，不谎报成功）
    if (e.type == Event::BACK) { mgr.finish(IntentResult(0, false, s->err)); return true; }
    return false;
  }
  int r = s->kb.handleEvent(e);
  if (r == 2) {
    String v = String(s->kb.text());
    v.trim();
    bool ok = spotifyTokenSet(v);   // A1：真保存并检查结果，不再静默丢弃
    if (!ok) {
      s->kb.close();
      s->err = "保存失败（SD 未就绪）";
      return true;
    }
    mgr.finish(IntentResult(0, true, "已保存 Spotify Token"));
    return true;
  }
  if (r < 0) { mgr.finish(IntentResult(0, false)); return true; }
  return r != 0;
}
const App spotifyCfgApp = {
  "spotify", spCreate, spDestroy, nullptr, nullptr,
  spDraw, spEvent, 0
};
