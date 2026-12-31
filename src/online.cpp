#include "online.h"
#include "cnfont.h"
#include "httpcache.h"
#include "store.h"
#include <WiFi.h>
#include <ctype.h>
#include <stdio.h>

String urlEncode(const String& s) {
  static const char* hex = "0123456789ABCDEF";
  String out;
  out.reserve(s.length() * 3);
  for (int i = 0; i < (int)s.length(); i++) {
    uint8_t c = (uint8_t)s[i];
    if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
        c == '-' || c == '_' || c == '.' || c == '~') {
      out += (char)c;
    } else if (c == ' ') {
      out += '%'; out += '2'; out += '0';
    } else {
      out += '%'; out += hex[c >> 4]; out += hex[c & 0x0F];
    }
  }
  return out;
}

const char* sourceName(uint8_t src) {
  switch (src) {
    case SRC_NETEASE: return "网易云";
    case SRC_DEEZER:  return "Deezer";
    case SRC_SPOTIFY: return "Spotify";
    default:          return "?";
  }
}

// Spotify Bearer Token 从 SD 卡 /.act.data/spotify.txt 读取（读侧零改动即闭环）
String spotifyTokenGet() {
  String t;
  if (!sdReady() || !sdReadText(actPath("spotify.txt"), t, 1024)) return "";
  t.trim();
  return t;
}

// Spotify Bearer Token 持久化：写同路径 SD 文件（A1：原为空实现静默丢数据）
bool spotifyTokenSet(const String& token) {
  if (!sdReady()) return false;
  return sdWriteText(actPath("spotify.txt"), token);
}

// ------------------------- 轻量 JSON 解析（范围式） -------------------------
static void skipWs(const String& s, int& p, int end) {
  while (p < end && (s[p] == ' ' || s[p] == '\t' || s[p] == '\r' || s[p] == '\n')) p++;
}

static int hexVal(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

// 解析 s[p..end) 处的 JSON 字符串（不跳过前导空白）；成功时 p 停在结束引号后
static bool parseStr(const String& s, int& p, int end, String& out) {
  if (p >= end || s[p] != '"') return false;
  p++;
  out = "";
  while (p < end) {
    char c = s[p++];
    if (c == '"') return true;
    if (c == '\\') {
      if (p >= end) break;
      char e = s[p++];
      switch (e) {
        case '"': out += '"'; break;
        case '\\': out += '\\'; break;
        case '/': out += '/'; break;
        case 'b': out += '\b'; break;
        case 'f': out += '\f'; break;
        case 'n': out += '\n'; break;
        case 'r': out += '\r'; break;
        case 't': out += '\t'; break;
        case 'u': {
          uint32_t cp = 0;
          bool ok = (p + 4 <= end);
          for (int i = 0; i < 4 && ok; i++) {
            int h = hexVal(s[p + i]);
            if (h < 0) { ok = false; break; }
            cp = (cp << 4) | (uint32_t)h;
          }
          if (ok) {
            p += 4;
            if (cp >= 0xD800 && cp <= 0xDBFF && p + 6 <= end && s[p] == '\\' && s[p + 1] == 'u') {
              uint32_t lo = 0;
              bool ok2 = true;
              for (int i = 0; i < 4; i++) {
                int h = hexVal(s[p + 2 + i]);
                if (h < 0) { ok2 = false; break; }
                lo = (lo << 4) | (uint32_t)h;
              }
              if (ok2 && lo >= 0xDC00 && lo <= 0xDFFF) {
                p += 6;
                cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
              }
            }
            char enc[5];
            utf8Encode(cp, enc);
            out += enc;
          }
          break;
        }
        default: out += e; break;
      }
    } else {
      out += c;
    }
  }
  return false;
}

static void skipValue(const String& s, int& p, int end) {
  skipWs(s, p, end);
  if (p >= end) return;
  char ch = s[p];
  if (ch == '"') { String d; parseStr(s, p, end, d); return; }
  if (ch == '{' || ch == '[') {
    int depth = 0;
    while (p < end) {
      char c = s[p];
      if (c == '"') { String d; if (!parseStr(s, p, end, d)) return; continue; }
      if (c == '{' || c == '[') depth++;
      else if (c == '}' || c == ']') {
        depth--;
        if (depth <= 0) { p++; return; }
      }
      p++;
    }
    return;
  }
  while (p < end) {
    char c = s[p];
    if (c == ',' || c == '}' || c == ']' || c == ' ' || c == '\r' || c == '\n' || c == '\t') break;
    p++;
  }
}

static double parseNumber(const String& s, int p, int end) {
  skipWs(s, p, end);
  int start = p;
  if (p < end && (s[p] == '-' || s[p] == '+')) p++;
  while (p < end && (isdigit((unsigned char)s[p]) || s[p] == '.' || s[p] == 'e' || s[p] == 'E' ||
                     ((s[p] == '+' || s[p] == '-') && p > start && (s[p-1] == 'e' || s[p-1] == 'E')))) p++;
  return s.substring(start, p).toDouble();
}

// 在对象范围 [objStart, objEnd) 内查找顶层 key，返回其值范围
static bool jsonGet(const String& s, int objStart, int objEnd, const char* key,
                    int& valStart, int& valEnd) {
  int p = objStart;
  skipWs(s, p, objEnd);
  if (p >= objEnd || s[p] != '{') return false;
  p++;
  while (p < objEnd) {
    skipWs(s, p, objEnd);
    if (p >= objEnd || s[p] == '}') return false;
    String k;
    if (!parseStr(s, p, objEnd, k)) return false;
    skipWs(s, p, objEnd);
    if (p < objEnd && s[p] == ':') p++;
    skipWs(s, p, objEnd);
    int vs = p, ve = p;
    if (p < objEnd && (s[p] == '{' || s[p] == '[')) {
      skipValue(s, p, objEnd);
      ve = p;
    } else if (p < objEnd && s[p] == '"') {
      String d;
      parseStr(s, p, objEnd, d);
      ve = p;
    } else {
      while (p < objEnd && s[p] != ',' && s[p] != '}' && s[p] != ' ' &&
             s[p] != '\r' && s[p] != '\n' && s[p] != '\t') p++;
      ve = p;
    }
    if (k == key) { valStart = vs; valEnd = ve; return true; }
    skipWs(s, p, objEnd);
    if (p < objEnd && s[p] == ',') p++;
  }
  return false;
}

static String jsonStr(const String& s, int vs, int ve) {
  String d;
  int p = vs;
  parseStr(s, p, ve, d);
  return d;
}

// 取数组 [arrStart, arrEnd) 的第 idx 个顶层元素的范围
static bool jsonArrItem(const String& s, int arrStart, int arrEnd, int idx,
                        int& vs, int& ve) {
  int p = arrStart;
  skipWs(s, p, arrEnd);
  if (p >= arrEnd || s[p] != '[') return false;
  p++;
  int i = 0;
  while (p < arrEnd) {
    skipWs(s, p, arrEnd);
    if (p >= arrEnd || s[p] == ']') return false;
    if (s[p] == ',') { p++; continue; }
    vs = p;
    if (s[p] == '{' || s[p] == '[') skipValue(s, p, arrEnd);
    else if (s[p] == '"') { String d; parseStr(s, p, arrEnd, d); }
    else {
      while (p < arrEnd && s[p] != ',' && s[p] != ']' && s[p] != '}' &&
             s[p] != ' ' && s[p] != '\r' && s[p] != '\n') p++;
    }
    ve = p;
    if (i == idx) return true;
    i++;
    skipWs(s, p, arrEnd);
    if (p < arrEnd && s[p] == ',') p++;
  }
  return false;
}

// 从 artists 数组中取第一个 name
static String jsonFirstArtistName(const String& s, int vs, int ve) {
  int is, ie;
  if (!jsonArrItem(s, vs, ve, 0, is, ie)) return "";
  int ns, ne;
  if (!jsonGet(s, is, ie, "name", ns, ne)) return "";
  return jsonStr(s, ns, ne);
}

// ------------------------- 统一请求 -------------------------
static bool s_lastApiFailed = false;
bool onlineLastFailed() { return s_lastApiFailed; }

static bool apiGet(const String& url, const String& headers, String& out, int* codeOut = nullptr) {
  s_lastApiFailed = false;
  if (WiFi.status() != WL_CONNECTED) {
    s_lastApiFailed = true;
    if (codeOut) *codeOut = 0;
    return false;
  }
  int code = 0;
  bool ok = httpGetCached(url, headers, 5UL * 60UL * 1000UL, out, false, &code);
  if (codeOut) *codeOut = code;
  if (!ok) {
    s_lastApiFailed = true;
    Serial.printf("[online] GET %s -> %d\n", url.c_str(), code);
  }
  return ok;
}

// ------------------------- 各音源解析 -------------------------
static const int kPageSize = 10;

static int searchNetease(const String& keyword, int page, OnlineSong* out, int max, int* totalOut) {
  int offset = (page - 1) * kPageSize;
  String url = String("https://music.163.com/api/search/get/web?csrf_token=&s=") +
               urlEncode(keyword) + "&type=1&offset=" + String(offset) +
               "&total=true&limit=" + String(max > 0 ? max : kPageSize);
  String headers = "User-Agent: Mozilla/5.0\nReferer: https://music.163.com/\n";
  String body;
  if (!apiGet(url, headers, body)) return 0;
  // 网易云 /api/search/get/web 返回 {"result":{"songs":[...],"songCount":N},"code":200}
  // 必须在 result 子对象内查找；早先在顶层找 songs 导致永远 0 条（"搜不到东西"）。
  // 若将来接口返回扁平结构，也保留顶层兜底。
  int res = 0, ree = body.length();
  int rs = 0, re = body.length();
  if (jsonGet(body, 0, body.length(), "result", res, ree)) {
    if (totalOut) {
      int ts, te;
      if (jsonGet(body, res, ree, "songCount", ts, te))
        *totalOut = (int)parseNumber(body, ts, te);
    }
    if (!jsonGet(body, res, ree, "songs", rs, re)) return 0;
  } else {
    if (totalOut) {
      int ts, te;
      if (jsonGet(body, 0, body.length(), "songCount", ts, te))
        *totalOut = (int)parseNumber(body, ts, te);
    }
    if (!jsonGet(body, 0, body.length(), "songs", rs, re)) return 0;
  }
  int n = 0;
  for (int i = 0; i < max; i++) {
    int os, oe;
    if (!jsonArrItem(body, rs, re, i, os, oe)) break;
    OnlineSong s;
    s.source = SRC_NETEASE;
    int vs, ve;
    if (jsonGet(body, os, oe, "id", vs, ve)) s.id = (int64_t)parseNumber(body, vs, ve);
    if (jsonGet(body, os, oe, "name", vs, ve)) s.name = jsonStr(body, vs, ve);
    if (jsonGet(body, os, oe, "duration", vs, ve)) s.durationMs = (uint32_t)parseNumber(body, vs, ve);
    if (jsonGet(body, os, oe, "artists", vs, ve)) s.artist = jsonFirstArtistName(body, vs, ve);
    if (jsonGet(body, os, oe, "album", vs, ve)) {
      int as, ae, be = ve;
      if (jsonGet(body, vs, be, "name", as, ae)) s.album = jsonStr(body, as, ae);
      if (jsonGet(body, vs, be, "id", as, ae)) s.albumId = String((int64_t)parseNumber(body, as, ae));
    }
    if (s.id > 0) {
      char u[96];
      snprintf(u, sizeof(u), "https://music.163.com/song/media/outer/url?id=%lld.mp3", (long long)s.id);
      s.streamUrl = u;
      out[n++] = s;
    }
  }
  return n;
}

static int parseDeezerList(const String& body, const char* arrayKey, int keyStart, int keyEnd,
                           OnlineSong* out, int max, int* totalOut) {
  if (totalOut) {
    int ts, te;
    if (jsonGet(body, keyStart, keyEnd, "total", ts, te))
      *totalOut = (int)parseNumber(body, ts, te);
  }
  int rs, re;
  if (!jsonGet(body, keyStart, keyEnd, arrayKey, rs, re)) return 0;
  int n = 0;
  for (int i = 0; i < max; i++) {
    int os, oe;
    if (!jsonArrItem(body, rs, re, i, os, oe)) break;
    OnlineSong s;
    s.source = SRC_DEEZER;
    int vs, ve;
    if (jsonGet(body, os, oe, "id", vs, ve)) s.id = (int64_t)parseNumber(body, vs, ve);
    if (jsonGet(body, os, oe, "title", vs, ve)) s.name = jsonStr(body, vs, ve);
    if (jsonGet(body, os, oe, "duration", vs, ve)) s.durationMs = (uint32_t)parseNumber(body, vs, ve) * 1000UL;
    if (jsonGet(body, os, oe, "preview", vs, ve)) s.streamUrl = jsonStr(body, vs, ve);
    if (jsonGet(body, os, oe, "artist", vs, ve)) {
      int as, ae;
      if (jsonGet(body, vs, ve, "name", as, ae)) s.artist = jsonStr(body, as, ae);
      if (jsonGet(body, vs, ve, "id", as, ae)) s.artistId = String((int64_t)parseNumber(body, as, ae));
    }
    if (jsonGet(body, os, oe, "album", vs, ve)) {
      int as, ae;
      if (jsonGet(body, vs, ve, "title", as, ae)) s.album = jsonStr(body, as, ae);
      if (jsonGet(body, vs, ve, "id", as, ae)) s.albumId = String((int64_t)parseNumber(body, as, ae));
    }
    if (s.id > 0 && s.name.length()) out[n++] = s;
  }
  return n;
}

static int searchDeezer(const String& keyword, int page, OnlineSong* out, int max, int* totalOut) {
  int idx = (page - 1) * kPageSize;
  String url = String("https://api.deezer.com/search?q=") + urlEncode(keyword) +
               "&index=" + String(idx) + "&limit=" + String(max > 0 ? max : kPageSize);
  String body;
  if (!apiGet(url, "", body)) return 0;
  return parseDeezerList(body, "data", 0, body.length(), out, max, totalOut);
}

static int parseSpotifyList(const String& body, const char* arrayKey, int keyStart, int keyEnd,
                            OnlineSong* out, int max, int* totalOut) {
  if (totalOut) {
    int ts, te;
    if (jsonGet(body, keyStart, keyEnd, "total", ts, te))
      *totalOut = (int)parseNumber(body, ts, te);
  }
  int rs, re;
  if (!jsonGet(body, keyStart, keyEnd, arrayKey, rs, re)) return 0;
  int n = 0;
  for (int i = 0; i < max; i++) {
    int os, oe;
    if (!jsonArrItem(body, rs, re, i, os, oe)) break;
    OnlineSong s;
    s.source = SRC_SPOTIFY;
    int vs, ve;
    if (jsonGet(body, os, oe, "id", vs, ve)) s.id = 0;  // Spotify id 为字符串，保留 0 用于收藏去重时靠 name
    if (jsonGet(body, os, oe, "name", vs, ve)) s.name = jsonStr(body, vs, ve);
    if (jsonGet(body, os, oe, "duration_ms", vs, ve)) s.durationMs = (uint32_t)parseNumber(body, vs, ve);
    if (jsonGet(body, os, oe, "preview_url", vs, ve)) s.streamUrl = jsonStr(body, vs, ve);
    if (jsonGet(body, os, oe, "artists", vs, ve)) s.artist = jsonFirstArtistName(body, vs, ve);
    if (jsonGet(body, os, oe, "album", vs, ve)) {
      int as, ae;
      if (jsonGet(body, vs, ve, "name", as, ae)) s.album = jsonStr(body, as, ae);
      if (jsonGet(body, vs, ve, "id", as, ae)) s.albumId = jsonStr(body, as, ae);
    }
    if (s.name.length()) out[n++] = s;
  }
  return n;
}

static int searchSpotify(const String& keyword, int page, OnlineSong* out, int max, int* totalOut) {
  String token = spotifyTokenGet();
  if (!token.length()) return 0;
  int offset = (page - 1) * kPageSize;
  String url = String("https://api.spotify.com/v1/search?q=") + urlEncode(keyword) +
               "&type=track&limit=" + String(max > 0 ? max : kPageSize) +
               "&offset=" + String(offset);
  String headers = "Authorization: Bearer " + token + "\n";
  String body;
  if (!apiGet(url, headers, body)) return 0;
  int ts, te;
  if (jsonGet(body, 0, body.length(), "tracks", ts, te))
    return parseSpotifyList(body, "items", ts, te, out, max, totalOut);
  return 0;
}

int onlineSearch(const String& keyword, uint8_t source, int page,
                 OnlineSong* out, int max, int* totalOut) {
  if (totalOut) *totalOut = 0;
  if (!out || max <= 0 || keyword.length() == 0 || page < 1) return 0;
  if (source == SRC_DEEZER)  return searchDeezer(keyword, page, out, max, totalOut);
  if (source == SRC_SPOTIFY) return searchSpotify(keyword, page, out, max, totalOut);
  return searchNetease(keyword, page, out, max, totalOut);
}

// 专辑 / 歌手搜索：结果复用 OnlineSong 结构（name=名称，albumId/artistId=ID），
// 点按后由 apps_music 调 onlineAlbumTracks / onlineArtistTracks 展开曲目。
int onlineSearchKind(const String& keyword, uint8_t source, uint8_t kind, int page,
                     OnlineSong* out, int max, int* totalOut) {
  if (totalOut) *totalOut = 0;
  s_lastApiFailed = false;
  if (!out || max <= 0 || keyword.length() == 0 || page < 1) return 0;
  if (kind == SK_SONG || kind > SK_ARTIST) {
    return onlineSearch(keyword, source, page, out, max, totalOut);
  }
  bool isAlbum = (kind == SK_ALBUM);
  int idx = (page - 1) * kPageSize;
  String url, headers;
  if (source == SRC_DEEZER) {
    // Deezer 免鉴权：search/album 与 search/artist
    url = String("https://api.deezer.com/search/") + (isAlbum ? "album" : "artist") +
          "?q=" + urlEncode(keyword) + "&index=" + String(idx) +
          "&limit=" + String(max > 0 ? max : kPageSize);
  } else if (source == SRC_SPOTIFY) {
    String token = spotifyTokenGet();
    if (!token.length()) return 0;
    url = String("https://api.spotify.com/v1/search?q=") + urlEncode(keyword) +
          "&type=" + (isAlbum ? "album" : "artist") +
          "&limit=" + String(max > 0 ? max : kPageSize) + "&offset=" + String(idx);
    headers = "Authorization: Bearer " + token + "\n";
  } else {
    // 网易云：type=10 专辑 / type=100 歌手
    url = String("https://music.163.com/api/search/get?type=") + (isAlbum ? "10" : "100") +
          "&offset=" + String(idx) + "&limit=" + String(max > 0 ? max : kPageSize) +
          "&s=" + urlEncode(keyword);
    headers = "User-Agent: Mozilla/5.0\nReferer: https://music.163.com/\n";
  }
  String body;
  if (!apiGet(url, headers, body)) return 0;

  int rs = 0, re = body.length();
  if (source == SRC_DEEZER) {
    if (!jsonGet(body, 0, body.length(), "data", rs, re)) return 0;
    if (totalOut) { int ts, te; if (jsonGet(body, 0, body.length(), "total", ts, te)) *totalOut = (int)parseNumber(body, ts, te); }
  } else if (source == SRC_SPOTIFY) {
    const char* key = isAlbum ? "albums" : "artists";
    int ts, te;
    if (!jsonGet(body, 0, body.length(), key, ts, te)) return 0;
    if (totalOut) { int tts, tte; if (jsonGet(body, ts, te, "total", tts, tte)) *totalOut = (int)parseNumber(body, tts, tte); }
    if (!jsonGet(body, ts, te, "items", rs, re)) return 0;
  } else {
    int res, ree;
    if (!jsonGet(body, 0, body.length(), "result", res, ree)) return 0;
    const char* key = isAlbum ? "albums" : "artists";
    int ts, te;
    if (!jsonGet(body, res, ree, key, ts, te)) return 0;
    if (totalOut) { int tts, tte; if (jsonGet(body, res, ree, isAlbum ? "albumCount" : "artistCount", tts, tte)) *totalOut = (int)parseNumber(body, tts, tte); }
    rs = ts; re = te;
  }
  int n = 0;
  for (int i = 0; i < max; i++) {
    int os, oe;
    if (!jsonArrItem(body, rs, re, i, os, oe)) break;
    OnlineSong s;
    s.source = source;
    int vs, ve;
    if (isAlbum) {
      if (jsonGet(body, os, oe, "id", vs, ve)) {
        if (source == SRC_NETEASE) s.albumId = String((int64_t)parseNumber(body, vs, ve));
        else s.albumId = jsonStr(body, vs, ve);
      }
      if (jsonGet(body, os, oe, "title", vs, ve)) s.name = jsonStr(body, vs, ve);
      else if (jsonGet(body, os, oe, "name", vs, ve)) s.name = jsonStr(body, vs, ve);
      if (jsonGet(body, os, oe, "artist", vs, ve)) {
        int as, ae;
        if (jsonGet(body, vs, ve, "name", as, ae)) s.artist = jsonStr(body, as, ae);
        else s.artist = jsonStr(body, vs, ve);
      }
      if (s.name.length() && s.albumId.length()) out[n++] = s;
    } else {
      if (jsonGet(body, os, oe, "id", vs, ve)) {
        if (source == SRC_NETEASE) s.artistId = String((int64_t)parseNumber(body, vs, ve));
        else s.artistId = jsonStr(body, vs, ve);
      }
      if (jsonGet(body, os, oe, "name", vs, ve)) s.name = jsonStr(body, vs, ve);
      s.artist = "歌手";
      if (s.name.length() && s.artistId.length()) out[n++] = s;
    }
  }
  return n;
}

// 网易云：先查 player/url API 拿到真实 CDN 直链，避免 302 到版权提示页导致下载失败
static String neteaseResolve(int64_t id) {
  char buf[128];
  snprintf(buf, sizeof(buf),
           "https://music.163.com/api/song/enhance/player/url?ids=[%lld]&br=128000",
           (long long)id);
  String headers = "User-Agent: Mozilla/5.0\nReferer: https://music.163.com/\n";
  String body;
  if (!apiGet(buf, headers, body)) return "";
  int ds, de;
  if (!jsonGet(body, 0, body.length(), "data", ds, de)) return "";
  int os, oe;
  if (!jsonArrItem(body, ds, de, 0, os, oe)) return "";
  int us, ue;
  if (!jsonGet(body, os, oe, "url", us, ue)) return "";
  String u = jsonStr(body, us, ue);
  if (!u.startsWith("https://")) return "";
  return u;
}

String onlineResolveStream(OnlineSong& song) {
  if (song.streamUrl.startsWith("https://")) return song.streamUrl;
  if (song.source == SRC_NETEASE && song.id > 0) {
    String u = neteaseResolve(song.id);
    if (u.length()) { song.streamUrl = u; return u; }
    // API 无版权直链时退回 outer 302（AudioSrc 会跟随重定向并校验音频类型）
    char buf[96];
    snprintf(buf, sizeof(buf), "https://music.163.com/song/media/outer/url?id=%lld.mp3",
             (long long)song.id);
    return String(buf);
  }
  return "";
}

int onlineAlbumTracks(uint8_t source, const String& albumId, OnlineSong* out, int max) {
  if (!out || max <= 0 || albumId.length() == 0) return 0;
  String body;
  if (source == SRC_DEEZER) {
    String url = "https://api.deezer.com/album/" + albumId + "/tracks?limit=" + String(max);
    if (!apiGet(url, "", body)) return 0;
    int n = 0;
    int rs, re;
    if (!jsonGet(body, 0, body.length(), "data", rs, re)) return 0;
    for (int i = 0; i < max; i++) {
      int os, oe;
      if (!jsonArrItem(body, rs, re, i, os, oe)) break;
      OnlineSong s;
      s.source = SRC_DEEZER;
      int vs, ve;
      if (jsonGet(body, os, oe, "id", vs, ve)) s.id = (int64_t)parseNumber(body, vs, ve);
      if (jsonGet(body, os, oe, "title", vs, ve)) s.name = jsonStr(body, vs, ve);
      if (jsonGet(body, os, oe, "duration", vs, ve)) s.durationMs = (uint32_t)parseNumber(body, vs, ve) * 1000UL;
      if (jsonGet(body, os, oe, "preview", vs, ve)) s.streamUrl = jsonStr(body, vs, ve);
      if (jsonGet(body, os, oe, "artist", vs, ve)) {
        int as, ae;
        if (jsonGet(body, vs, ve, "name", as, ae)) s.artist = jsonStr(body, as, ae);
        if (jsonGet(body, vs, ve, "id", as, ae)) s.artistId = String((int64_t)parseNumber(body, as, ae));
      }
      s.albumId = albumId;
      if (s.id > 0 && s.name.length()) out[n++] = s;
    }
    return n;
  }
  if (source == SRC_NETEASE) {
    String url = "https://music.163.com/api/album/" + albumId;
    String headers = "User-Agent: Mozilla/5.0\nReferer: https://music.163.com/\n";
    if (!apiGet(url, headers, body)) return 0;
    int als, ale;
    if (!jsonGet(body, 0, body.length(), "album", als, ale)) return 0;
    int rs, re;
    if (!jsonGet(body, als, ale, "songs", rs, re)) return 0;
    int n = 0;
    for (int i = 0; i < max; i++) {
      int os, oe;
      if (!jsonArrItem(body, rs, re, i, os, oe)) break;
      OnlineSong s;
      s.source = SRC_NETEASE;
      s.albumId = albumId;
      int vs, ve;
      if (jsonGet(body, os, oe, "id", vs, ve)) s.id = (int64_t)parseNumber(body, vs, ve);
      if (jsonGet(body, os, oe, "name", vs, ve)) s.name = jsonStr(body, vs, ve);
      if (jsonGet(body, os, oe, "duration", vs, ve)) s.durationMs = (uint32_t)parseNumber(body, vs, ve);
      if (jsonGet(body, os, oe, "artists", vs, ve)) s.artist = jsonFirstArtistName(body, vs, ve);
      if (s.id > 0) {
        char u[96];
        snprintf(u, sizeof(u), "https://music.163.com/song/media/outer/url?id=%lld.mp3", (long long)s.id);
        s.streamUrl = u;
        out[n++] = s;
      }
    }
    return n;
  }
  if (source == SRC_SPOTIFY) {
    String token = spotifyTokenGet();
    if (!token.length()) return 0;
    String url = "https://api.spotify.com/v1/albums/" + albumId + "/tracks?limit=" + String(max);
    String headers = "Authorization: Bearer " + token + "\n";
    if (!apiGet(url, headers, body)) return 0;
    return parseSpotifyList(body, "items", 0, body.length(), out, max, nullptr);
  }
  return 0;
}

int onlineArtistTracks(uint8_t source, const String& artistId, OnlineSong* out, int max) {
  if (!out || max <= 0 || artistId.length() == 0) return 0;
  String body;
  if (source == SRC_DEEZER) {
    String url = "https://api.deezer.com/artist/" + artistId + "/top?limit=" + String(max);
    if (!apiGet(url, "", body)) return 0;
    return parseDeezerList(body, "data", 0, body.length(), out, max, nullptr);
  }
  if (source == SRC_SPOTIFY) {
    String token = spotifyTokenGet();
    if (!token.length()) return 0;
    String url = "https://api.spotify.com/v1/artists/" + artistId + "/top-tracks?market=US";
    String headers = "Authorization: Bearer " + token + "\n";
    if (!apiGet(url, headers, body)) return 0;
    return parseSpotifyList(body, "tracks", 0, body.length(), out, max, nullptr);
  }
  if (source == SRC_NETEASE) {
    // artistId 此时存的是歌手名：搜索该歌手并取前若干首
    return searchNetease(artistId, 1, out, max, nullptr);
  }
  return 0;
}

// ------------------------- 歌词 -------------------------
static bool lyricsFromLrclib(const OnlineSong& song, String& out) {
  String url = "https://lrclib.net/api/get?artist_name=" + urlEncode(song.artist) +
               "&track_name=" + urlEncode(song.name);
  if (song.durationMs > 0) url += "&duration=" + String(song.durationMs / 1000UL);
  String body;
  if (!apiGet(url, "", body)) return false;
  int vs, ve;
  if (jsonGet(body, 0, body.length(), "syncedLyrics", vs, ve)) {
    out = jsonStr(body, vs, ve);
  } else if (jsonGet(body, 0, body.length(), "plainLyrics", vs, ve)) {
    out = jsonStr(body, vs, ve);
  } else return false;
  return out.length() > 0;
}

static bool lyricsFromNetease(int64_t id, String& out) {
  char url[128];
  snprintf(url, sizeof(url), "https://music.163.com/api/song/lyric?id=%lld&lv=1&kv=1&tv=-1",
           (long long)id);
  String headers = "User-Agent: Mozilla/5.0\nReferer: https://music.163.com/\n";
  String body;
  if (!apiGet(url, headers, body)) return false;
  int ls, le;
  if (!jsonGet(body, 0, body.length(), "lrc", ls, le)) return false;
  int ts, te;
  if (!jsonGet(body, ls, le, "lyric", ts, te)) return false;
  out = jsonStr(body, ts, te);
  return out.length() > 0;
}

bool onlineLyrics(const OnlineSong& song, String& out) {
  out = "";
  // LRCLIB 覆盖多语言（俄文/日文/中文/英文），且开放免鉴权；网易云 lrc 兜底
  if (lyricsFromLrclib(song, out)) return true;
  if (song.source == SRC_NETEASE && song.id > 0) return lyricsFromNetease(song.id, out);
  return false;
}
