#pragma once
#include <Arduino.h>

struct OnlineSong {
  int64_t id = 0;
  String name;
  String artist;
  uint32_t durationMs = 0;
};

// 网易云音乐公开搜索接口（无需登录）。阻塞，需先连上 WiFi。返回歌曲数。
int onlineSearch(const String& keyword, OnlineSong* out, int max);

// 外链播放地址（HTTP 302 到 CDN；不支持版权的歌曲会跳到 /404）
String onlineStreamUrl(int64_t id);

// URL 编码（UTF-8）
String urlEncode(const String& s);
