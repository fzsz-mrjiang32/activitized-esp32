#pragma once
// 极简 SSH-2 客户端（纯 C++，无第三方依赖）
// 支持：curve25519-sha256 密钥交换、ssh-ed25519 / rsa-sha2 主机密钥（不校验签名，
//       仅计算指纹）、aes128-ctr + hmac-sha2-256、password 认证、pty-req + shell。
// 传输层通过 Transport 回调注入（ESP32 用 WiFiClient，主机测试用 POSIX socket）。
#include <stdint.h>
#include <stddef.h>
#include <string>
#include <vector>
#include <deque>
#include <chrono>
#include "ssh_crypto.h"
#include "ssh_term.h"

namespace ssh {

struct Transport {
  void* ctx = nullptr;
  // 建立 TCP 连接（阻塞，带超时），成功返回 true
  bool (*open)(void* ctx, const char* host, uint16_t port, int timeoutMs) = nullptr;
  // 读：>0 = 读到字节数；0 = 超时/暂无数据；<0 = 连接关闭或出错
  int  (*read)(void* ctx, uint8_t* buf, size_t len, int timeoutMs) = nullptr;
  // 写全部数据（阻塞），成功返回 true
  bool (*write)(void* ctx, const uint8_t* buf, size_t len) = nullptr;
  void (*close)(void* ctx) = nullptr;
  bool (*alive)(void* ctx) = nullptr;
};

typedef void (*RngFn)(void* ctx, uint8_t* out, size_t len);

// 公钥认证回调：给定待签数据，输出算法名、SSH 公钥 blob 和签名 blob
struct KeyAuth {
  bool (*pub)(void* ctx, std::string& algOut, std::vector<uint8_t>& pubBlobOut) = nullptr;
  bool (*sign)(void* ctx, const uint8_t* data, size_t len,
               std::vector<uint8_t>& sigOut) = nullptr;
  void* ctx = nullptr;
};

class Client {
 public:
  // 绑定传输层与随机源（随机源用于 KEX cookie/临时密钥/填充字节）
  void setup(const Transport& tr, RngFn rng, void* rngCtx);
  // 阻塞完成 TCP + 版本交换 + KEX + 认证 + 打开 shell 通道；失败时返回 false 并设置 error()
  bool connect(const char* host, uint16_t port, const char* user, const char* pass,
               int timeoutMs = 12000);
  // 使用 SD 卡私钥进行 publickey 认证（密码可留空）
  bool connectWithKey(const char* host, uint16_t port, const char* user,
                      const KeyAuth& keyAuth, int timeoutMs = 12000);
  // 非阻塞读取服务器数据并写入终端缓冲（主循环 TICK 调用）
  void poll();
  bool sendData(const uint8_t* data, size_t len);
  bool sendLine(const char* line);   // 发送文本 + '\r'
  void sendCtrlC();
  void sendKeepAlive();
  void disconnect();

  bool connected() const { return _state == ST_READY && !_closed; }
  const std::string& error() const { return _err; }
  const std::string& hostKeyFingerprint() const { return _fingerprint; }  // sha256(hostkey) hex
  Terminal& terminal() { return _term; }
  uint32_t rxBytes() const { return _rxTotal; }

 private:
  enum State : uint8_t { ST_IDLE, ST_READY, ST_DEAD };

  Transport _tr;
  RngFn _rng = nullptr;
  void* _rngCtx = nullptr;
  State _state = ST_IDLE;
  bool _closed = true;
  std::string _err;
  std::string _fingerprint;
  std::string _vC, _vS;
  std::vector<uint8_t> _iC, _iS;

  uint32_t _seqOut = 0, _seqIn = 0;
  bool _outEnc = false, _inEnc = false, _outMac = false, _inMac = false;
  Aes128Ctr _encCtr, _decCtr;
  uint8_t _outMacKey[32] = {0}, _inMacKey[32] = {0};

  // 收包状态机（按字节流渐进解析，支持 poll 非阻塞）
  std::vector<uint8_t> _inRaw;
  size_t _rawOff = 0;
  uint8_t _hdr[4] = {0};
  int _hdrN = 0;
  uint32_t _pktLen = 0;
  std::vector<uint8_t> _pkt;
  size_t _pktGot = 0;
  uint8_t _mac[32] = {0};
  int _macGot = 0;
  std::deque<std::vector<uint8_t>> _inbox;

  // 通道
  uint32_t _serverChan = 0;
  uint32_t _serverMaxPkt = 16384;
  uint32_t _winConsumed = 0;
  bool _eof = false;

  Terminal _term;
  uint32_t _rxTotal = 0;

  bool connectAuth(const char* host, uint16_t port, const char* user, const char* pass,
                   const KeyAuth& keyAuth, int timeoutMs);
  void resetState();
  void fail(const std::string& msg);
  void rngFill(uint8_t* out, size_t n);
  void appendRaw(const uint8_t* data, size_t n);
  void compactRaw();
  void processRx();
  bool readMore(int timeoutMs);
  bool readRawByte(uint8_t& b, int timeoutMs, const std::chrono::steady_clock::time_point& deadline);
  bool readVersionLine(std::string& line, int timeoutMs);
  bool waitFor(const uint8_t* types, size_t nt, std::vector<uint8_t>& out, int timeoutMs);
  bool sendPacket(const std::vector<uint8_t>& payload);
  bool sendSimple(uint8_t type);
  void handleAsync(const std::vector<uint8_t>& payload);
  bool sendWindowAdjust(uint32_t add);
  bool parseKexInit(const std::vector<uint8_t>& payload, std::string& kexOut);
};

}  // namespace ssh
