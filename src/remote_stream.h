#pragma once
#include <Arduino.h>
#include <WiFi.h>
#include <stdint.h>

// 远程明文 TCP 会话：NC（原始 TCP）与 ADB over TCP（5555，shell: 服务）
// 输出经 ssh::Terminal 统一解析控制序列，便于复用终端视图。
// 枚举值用 RK_ 前缀，避免与 apps_remote.cpp 的 RemoteMode(RM_*) 冲突。
enum RemoteKind : uint8_t { RK_NC = 0, RK_ADB = 1 };

class RemoteStream {
 public:
  bool connect(RemoteKind kind, const char* host, uint16_t port, int timeoutMs = 8000);
  void poll();                     // 非阻塞读取到终端（由 apps_remote 注入）
  bool sendLine(const char* line);
  void disconnect();
  bool connected() { return _sock.connected() && _ok; }
  const String& error() const { return _err; }

  void setOutput(void* ctx, void (*feed)(void*, const uint8_t*, size_t)) {
    _feedCtx = ctx; _feed = feed;
  }
  int rxBytes() const { return (int)_rx; }

 private:
  WiFiClient _sock;
  RemoteKind _kind = RK_NC;
  bool _ok = false;
  String _err;
  uint32_t _rx = 0;
  void* _feedCtx = nullptr;
  void (*_feed)(void*, const uint8_t*, size_t) = nullptr;

  bool adbCommand(const char* cmd, int timeoutMs);
};
