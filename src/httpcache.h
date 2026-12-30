#pragma once
#include <Arduino.h>

// 全局 HTTPS 请求缓存（RAM，TTL）。
// 约定：
//   - 只允许 https:// 开头的 URL，任何 http:// 请求会被拒绝。
//   - 成功的 200 响应体（<= 24KB）按 URL 缓存，TTL 内直接返回，避免重复握手与流量。
//   - headers 为多行 "Key: Value\n"（可空）。
//   - 重定向只允许跳到 https://，最多 3 跳。
bool httpGetCached(const String& url, const String& headers, uint32_t ttlMs,
                   String& out, bool force = false, int* statusOut = nullptr);

// 不使用缓存的 HTTPS GET（音频等流式场景仍由调用方自行处理）
bool httpsGetRaw(const String& url, const String& headers, String& out,
                 int* statusOut = nullptr, uint32_t timeoutMs = 10000);

// HTTPS POST（JSON / multipart，用于 AI、语音识别等 API；不缓存，响应体 <=32KB）
bool httpsPostRaw(const String& url, const String& headers, const uint8_t* body, size_t bodyLen,
                  String& out, int* statusOut = nullptr, uint32_t timeoutMs = 20000);

void httpCacheClear();
int  httpCacheCount();
uint32_t httpCacheHits();
