#pragma once
#include <Arduino.h>
#include <WiFi.h>
#include <stdint.h>

// 远程明文 TCP 会话：NC（原始 TCP）与 ADB over TCP（直连设备 5555，标准二进制协议）
// 输出经 ssh::Terminal 统一解析控制序列，便于复用终端视图。
// 枚举值用 RK_ 前缀，避免与 apps_remote.cpp 的 RemoteMode(RM_*) 冲突。
enum RemoteKind : uint8_t { RK_NC = 0, RK_ADB = 1 };

// ADB 打开的服务类型
enum AdbService : uint8_t {
  AS_SHELL = 0,        // shell: 交互式 shell
  AS_REBOOT_BL = 1,    // reboot:bootloader（进 fastboot）
  AS_REBOOT = 2,       // reboot:
  AS_PUSH = 3,         // sync: 推送文件
};

// 尝试 Android 11+ 无线调试配对（TLS-PSK + 6 位配对码）
bool adbPairWifi(const char* host, uint16_t pairPort, const char* code, String& err);

class RemoteStream {
 public:
  // kind=RK_ADB 时默认打开 shell: 服务
  bool connect(RemoteKind kind, const char* host, uint16_t port, int timeoutMs = 8000);
  // 指定 ADB 服务连接；pushLocal 为 SD 卡源文件路径，pushRemote 为设备目标路径
  bool connectAdb(const char* host, uint16_t port, AdbService svc,
                  const char* pushLocal = nullptr, const char* pushRemote = nullptr,
                  int timeoutMs = 10000);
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
  AdbService _svc = AS_SHELL;
  uint32_t _localId = 1, _remoteId = 0;
  bool _ok = false;
  String _err;
  uint32_t _rx = 0;
  void* _feedCtx = nullptr;
  void (*_feed)(void*, const uint8_t*, size_t) = nullptr;

  bool readExact(uint8_t* buf, size_t len, int timeoutMs);
  bool adbPacket(uint32_t cmd, uint32_t arg0, uint32_t arg1,
                 const uint8_t* payload, size_t len, int timeoutMs);
  bool adbRecv(uint32_t& cmd, uint32_t& arg0, uint32_t& arg1,
               String& payload, int timeoutMs);
  bool adbDispatch(uint32_t cmd, uint32_t arg0, uint32_t arg1,
                   const uint8_t* payload, size_t len);
  bool adbHandshake(int timeoutMs);
  bool adbOpen(const char* service, int timeoutMs);
  bool adbPush(const char* localPath, const char* remotePath, int timeoutMs);

  // poll() 非阻塞收包状态机（避免 TCP 拆包/粘包丢帧）
  uint8_t  _hdr[24] = {0};
  int      _hdrGot = 0;
  uint32_t _payNeed = 0, _payGot = 0;
  uint32_t _inCmd = 0, _inArg0 = 0, _inArg1 = 0;
  String   _pay;
  void     resetRx();
};
