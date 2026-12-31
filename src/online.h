#pragma once
#include <Arduino.h>

// 在线音源：免费开放接口优先；Spotify 需用户 OAuth Token（仅元数据 + 可能的试听片段）
enum MusicSource : uint8_t {
  SRC_NETEASE = 0,   // 网易云：免费歌曲完整 MP3
  SRC_DEEZER  = 1,   // Deezer：免鉴权 HTTPS 30s MP3 预览 + 专辑/歌手
  SRC_SPOTIFY = 2,   // Spotify Web API：Bearer Token，元数据 + preview_url
  SRC_COUNT
};
const char* sourceName(uint8_t src);

struct OnlineSong {
  int64_t  id = 0;
  String   name;
  String   artist;
  String   album;
  String   streamUrl;      // 可直接播放/下载的 HTTPS 音频直链（空=无可用音源）
  String   albumId;
  String   artistId;
  uint32_t durationMs = 0;
  uint8_t  source = SRC_NETEASE;
};

// 搜索类别：单曲 / 专辑 / 歌手
enum SearchKind : uint8_t { SK_SONG = 0, SK_ALBUM = 1, SK_ARTIST = 2 };

// 搜索（分页：page 从 1 开始，limit 固定 10）。返回本页条数，totalOut 为总命中数。
int  onlineSearch(const String& keyword, uint8_t source, int page,
                  OnlineSong* out, int max, int* totalOut = nullptr);
// 按类别搜索（专辑/歌手结果填入 albumId/artistId，点击后用 onlineAlbumTracks/onlineArtistTracks 展开）
int  onlineSearchKind(const String& keyword, uint8_t source, uint8_t kind, int page,
                      OnlineSong* out, int max, int* totalOut = nullptr);
// 最近一次搜索是否因网络/HTTP 失败（用于区分"连接失败"与"真的无结果"）
bool onlineLastFailed();

// 根据歌曲信息解析可播放直链；无法播放时返回空串
String onlineResolveStream(OnlineSong& song);

// 专辑 / 歌手热门曲目（Deezer / 网易云可用）
int  onlineAlbumTracks(uint8_t source, const String& albumId, OnlineSong* out, int max);
int  onlineArtistTracks(uint8_t source, const String& artistId, OnlineSong* out, int max);

// 歌词（LRCLIB 优先，网易云 lrc 兜底）；返回纯文本歌词（含时间轴由调用方选择剥离）
bool onlineLyrics(const OnlineSong& song, String& out);

// Spotify Bearer Token（SD 卡 /.act.data/spotify.txt 读写，保存失败返回 false）
String spotifyTokenGet();
bool   spotifyTokenSet(const String& token);

// URL 编码（UTF-8）
String urlEncode(const String& s);
