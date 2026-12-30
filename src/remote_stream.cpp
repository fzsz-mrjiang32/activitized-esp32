#include "remote_stream.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vector>

// ============================================================================
// ADB over TCP：直连设备 5555 端口的 24 字节小端二进制协议。
//   CNXN / AUTH / OPEN / OKAY / WRTE / CLSE / SYNC
// 注意：这是与「设备 adbd」直接通信的协议，不是 host 侧 adb server(5037) 的
//       4 位十六进制文本协议；旧实现用错协议导致永远连不上设备。
// ============================================================================

static const uint32_t A_CNXN = 0x4e584e43;  // "CNXN"
static const uint32_t A_AUTH = 0x48545541;  // "AUTH"
static const uint32_t A_OPEN = 0x4e45504f;  // "OPEN"
static const uint32_t A_OKAY = 0x59414b4f;  // "OKAY"
static const uint32_t A_CLSE = 0x45534c43;  // "CLSE"
static const uint32_t A_WRTE = 0x45545257;  // "WRTE"

static const uint32_t ADB_VERSION = 0x01000000;
static const uint32_t ADB_MAXDATA = 1048576;
static const uint32_t ADB_MAGIC_XOR = 0xFFFFFFFFu;

static void putLE32(uint8_t* p, uint32_t v) {
  p[0] = (uint8_t)v;
  p[1] = (uint8_t)(v >> 8);
  p[2] = (uint8_t)(v >> 16);
  p[3] = (uint8_t)(v >> 24);
}
static uint32_t getLE32(const uint8_t* p) {
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
         ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static uint32_t adbCrc32(const uint8_t* data, size_t len) {
  uint32_t c = 0xFFFFFFFFu;
  for (size_t i = 0; i < len; i++) {
    c ^= data[i];
    for (int k = 0; k < 8; k++)
      c = (c >> 1) ^ (0xEDB88320u & (uint32_t)-(int32_t)(c & 1));
  }
  return c ^ 0xFFFFFFFFu;
}

// Android 11+ 无线调试配对：TLS 1.3 双向 RSA-2048 证书 + TLS exporter +
// SPAKE2(Edwards25519) + HKDF-SHA256 + AES-128-GCM（AOSP adb/pairing_connection）。
// Arduino-ESP32 框架未提供 SPAKE2 / TLS exporter / 客户端证书双向认证能力，
// 因此这里明确返回限制说明，不伪装配对成功。
bool adbPairWifi(const char* host, uint16_t pairPort, const char* code, String& err) {
  (void)host; (void)pairPort; (void)code;
  err = "Android 11+ 配对需 TLS1.3+SPAKE2，ESP32 暂不支持；请先用电脑 adb pair 配对并开启 adb tcpip 5555，再直连";
  return false;
}

void RemoteStream::resetRx() {
  _hdrGot = 0;
  _payNeed = 0;
  _payGot = 0;
  _inCmd = 0;
  _inArg0 = 0;
  _inArg1 = 0;
  _pay = "";
}

bool RemoteStream::readExact(uint8_t* buf, size_t len, int timeoutMs) {
  uint32_t t0 = millis();
  size_t got = 0;
  while (got < len) {
    int av = _sock.available();
    if (av > 0) {
      size_t want = len - got;
      if ((size_t)av < want) want = (size_t)av;
      int n = _sock.read(buf + got, want);
      if (n <= 0) return false;
      got += (size_t)n;
    } else if (!_sock.connected()) {
      return false;
    } else if ((int32_t)(millis() - t0) >= timeoutMs) {
      return false;
    } else {
      delay(2);
    }
  }
  return true;
}

bool RemoteStream::adbPacket(uint32_t cmd, uint32_t arg0, uint32_t arg1,
                             const uint8_t* payload, size_t len, int timeoutMs) {
  if (len > ADB_MAXDATA) len = ADB_MAXDATA;
  uint8_t hdr[24];
  putLE32(hdr + 0, cmd);
  putLE32(hdr + 4, arg0);
  putLE32(hdr + 8, arg1);
  putLE32(hdr + 12, (uint32_t)len);
  putLE32(hdr + 16, adbCrc32(payload ? payload : (const uint8_t*)"", len));
  putLE32(hdr + 20, cmd ^ ADB_MAGIC_XOR);

  uint32_t t0 = millis();
  size_t off = 0;
  while (off < sizeof(hdr)) {
    size_t n = _sock.write(hdr + off, sizeof(hdr) - off);
    if (n > 0) { off += n; continue; }
    if (!_sock.connected() || (int32_t)(millis() - t0) > timeoutMs) return false;
    delay(1);
  }
  off = 0;
  while (off < len) {
    size_t n = _sock.write(payload + off, len - off);
    if (n > 0) { off += n; continue; }
    if (!_sock.connected() || (int32_t)(millis() - t0) > timeoutMs) return false;
    delay(1);
  }
  return true;
}

bool RemoteStream::adbRecv(uint32_t& cmd, uint32_t& arg0, uint32_t& arg1,
                           String& payload, int timeoutMs) {
  uint8_t hdr[24];
  if (!readExact(hdr, sizeof(hdr), timeoutMs)) return false;
  cmd = getLE32(hdr + 0);
  arg0 = getLE32(hdr + 4);
  arg1 = getLE32(hdr + 8);
  uint32_t len = getLE32(hdr + 12);
  uint32_t magic = getLE32(hdr + 20);
  if (magic != (cmd ^ ADB_MAGIC_XOR) || len > 65536) {
    _err = "ADB 数据包损坏";
    return false;
  }
  payload = "";
  uint32_t got = 0;
  uint8_t buf[256];
  while (got < len) {
    size_t want = len - got;
    if (want > sizeof(buf)) want = sizeof(buf);
    if (!readExact(buf, want, timeoutMs)) return false;
    payload.concat((const char*)buf, (unsigned int)want);
    got += (uint32_t)want;
  }
  return true;
}

bool RemoteStream::adbHandshake(int timeoutMs) {
  const char* banner = "host:1.0.0";
  if (!adbPacket(A_CNXN, ADB_VERSION, ADB_MAXDATA,
                 (const uint8_t*)banner, strlen(banner) + 1, timeoutMs)) {
    _err = "ADB CNXN 发送失败";
    return false;
  }
  uint32_t t0 = millis();
  while ((int32_t)(millis() - t0) < timeoutMs) {
    int remain = timeoutMs - (int)(millis() - t0);
    if (remain <= 0) break;
    uint32_t cmd, arg0, arg1;
    String pay;
    if (!adbRecv(cmd, arg0, arg1, pay, remain)) {
      _err = "ADB 无响应（请确认设备已开启无线调试并处于已授权状态）";
      return false;
    }
    if (cmd == A_CNXN) return true;
    if (cmd == A_AUTH) {
      _err = arg0 == 1 ? "设备未授权本机，请在手机上确认允许调试"
                       : "ADB 认证失败，请重新配对/授权";
      return false;
    }
  }
  _err = "ADB 握手超时";
  return false;
}

bool RemoteStream::adbOpen(const char* service, int timeoutMs) {
  _localId = 1;
  _remoteId = 0;
  size_t n = strlen(service) + 1;
  std::vector<uint8_t> pay(n);
  memcpy(pay.data(), service, n);   // service 以 NUL 结尾（如 "shell:\0"）
  if (!adbPacket(A_OPEN, _localId, 0, pay.data(), pay.size(), timeoutMs)) {
    _err = "ADB OPEN 发送失败";
    return false;
  }
  uint32_t t0 = millis();
  while ((int32_t)(millis() - t0) < timeoutMs) {
    int remain = timeoutMs - (int)(millis() - t0);
    if (remain <= 0) break;
    uint32_t cmd, arg0, arg1;
    String resp;
    if (!adbRecv(cmd, arg0, arg1, resp, remain)) {
      _err = "ADB 服务无响应";
      return false;
    }
    if (cmd == A_OKAY && arg0 == _localId) {
      _remoteId = arg1;
      return true;
    }
    if (cmd == A_CLSE) {
      _err = "ADB 服务被拒绝（请确认已在设备上授权）";
      return false;
    }
  }
  _err = "ADB 打开服务超时";
  return false;
}

// sync: 协议封装在 ADB WRTE 载荷内：8 字节头（4 字节命令 + 4 字节小端长度）+ 数据
bool RemoteStream::adbPush(const char* localPath, const char* remotePath, int timeoutMs) {
  if (!localPath || !remotePath) { _err = "推送路径为空"; return false; }
  FILE* fp = fopen(localPath, "rb");
  if (!fp) { _err = "无法打开源文件"; return false; }
  if (!adbOpen("sync:", timeoutMs)) { fclose(fp); return false; }

  auto syncReq = [&](const char* tag, const uint8_t* data, size_t len) -> bool {
    std::vector<uint8_t> pkt(8 + len);
    memcpy(pkt.data(), tag, 4);
    putLE32(pkt.data() + 4, (uint32_t)len);
    if (len) memcpy(pkt.data() + 8, data, len);
    return adbPacket(A_WRTE, _localId, _remoteId, pkt.data(), pkt.size(), timeoutMs);
  };
  auto syncResp = [&](char tag[4], uint32_t& len, String& body) -> bool {
    uint32_t t0 = millis();
    while ((int32_t)(millis() - t0) < timeoutMs) {
      int remain = timeoutMs - (int)(millis() - t0);
      uint32_t cmd, a0, a1;
      String pay;
      if (!adbRecv(cmd, a0, a1, pay, remain)) return false;
      if (cmd == A_CLSE) return false;
      if (cmd != A_WRTE || pay.length() < 8) continue;
      memcpy(tag, pay.c_str(), 4);
      len = getLE32((const uint8_t*)pay.c_str() + 4);
      if (len > 65536) return false;
      body = pay.substring(8, 8 + (int)len);
      return true;
    }
    return false;
  };

  // 1) STAT 目标路径
  size_t rpLen = strlen(remotePath);
  if (!syncReq("STAT", (const uint8_t*)remotePath, rpLen)) { fclose(fp); return false; }
  char tag[4] = {0}; uint32_t rlen = 0; String body;
  if (!syncResp(tag, rlen, body) || memcmp(tag, "STAT", 4) != 0) {
    _err = "sync STAT 失败（目标目录不存在？）"; fclose(fp); return false;
  }

  // 2) SEND: path + '\0' + 4 字节 ASCII 八进制权限 "0664"
  std::vector<uint8_t> sendArg(rpLen + 1 + 4);
  memcpy(sendArg.data(), remotePath, rpLen);
  sendArg[rpLen] = 0;
  memcpy(sendArg.data() + rpLen + 1, "0664", 4);
  if (!syncReq("SEND", sendArg.data(), sendArg.size())) { fclose(fp); return false; }

  // 3) DATA 分块
  uint8_t chunk[1024];
  bool ok = true;
  size_t n;
  while ((n = fread(chunk, 1, sizeof(chunk), fp)) > 0) {
    if (!syncReq("DATA", chunk, n)) { ok = false; break; }
    if (!syncResp(tag, rlen, body) || memcmp(tag, "OKAY", 4) != 0) { ok = false; break; }
  }
  fclose(fp);
  if (!ok) { _err = "sync DATA 传输失败"; return false; }

  // 4) DONE + 等待 OKAY
  uint8_t mtime[4] = {0};
  if (!syncReq("DONE", mtime, 4)) { _err = "sync DONE 发送失败"; return false; }
  if (!syncResp(tag, rlen, body) || memcmp(tag, "OKAY", 4) != 0 ||
      body.length() < 4 || memcmp(body.c_str(), "OKAY", 4) != 0) {
    _err = "sync 推送被拒绝";
    return false;
  }
  adbPacket(A_CLSE, _localId, _remoteId, nullptr, 0, 500);
  return true;
}

bool RemoteStream::connectAdb(const char* host, uint16_t port, AdbService svc,
                              const char* pushLocal, const char* pushRemote,
                              int timeoutMs) {
  disconnect();
  _err = "";
  _rx = 0;
  _kind = RK_ADB;
  _svc = svc;
  resetRx();
  _sock.setTimeout(timeoutMs);
  if (!_sock.connect(host, port, timeoutMs)) { _err = "TCP 连接失败"; return false; }
  _sock.setNoDelay(true);
  if (!adbHandshake(timeoutMs)) { disconnect(); return false; }

  switch (svc) {
    case AS_SHELL:
      if (!adbOpen("shell:", timeoutMs)) { disconnect(); return false; }
      break;
    case AS_REBOOT_BL:
      if (!adbOpen("reboot:bootloader", timeoutMs)) { disconnect(); return false; }
      disconnect();  // 设备重启进入 fastboot，连接会断开
      return true;
    case AS_REBOOT:
      if (!adbOpen("reboot:", timeoutMs)) { disconnect(); return false; }
      disconnect();
      return true;
    case AS_PUSH:
      if (!adbPush(pushLocal, pushRemote, timeoutMs)) { disconnect(); return false; }
      disconnect();
      return true;
    default:
      _err = "未知 ADB 服务"; disconnect(); return false;
  }
  _ok = true;
  return true;
}

bool RemoteStream::connect(RemoteKind kind, const char* host, uint16_t port, int timeoutMs) {
  disconnect();
  _err = "";
  _rx = 0;
  _kind = kind;
  resetRx();
  _sock.setTimeout(timeoutMs);
  if (!_sock.connect(host, port, timeoutMs)) { _err = "TCP 连接失败"; return false; }
  _sock.setNoDelay(true);
  if (kind == RK_ADB) {
    if (!adbHandshake(timeoutMs)) { disconnect(); return false; }
    if (!adbOpen("shell:", timeoutMs)) { disconnect(); return false; }
  }
  _ok = true;
  return true;
}

bool RemoteStream::adbDispatch(uint32_t cmd, uint32_t arg0, uint32_t arg1,
                               const uint8_t* payload, size_t len) {
  if (cmd == A_WRTE && arg0 == _remoteId && arg1 == _localId) {
    if (len > 0 && _feed) {
      _rx += (uint32_t)len;
      _feed(_feedCtx, payload, len);
    }
    adbPacket(A_OKAY, _localId, _remoteId, nullptr, 0, 200);
    return len > 0;
  }
  if (cmd == A_CLSE && (arg0 == _remoteId || arg1 == _localId)) {
    _ok = false;
    _err = "设备已关闭连接";
  }
  return false;
}

void RemoteStream::poll() {
  if (!_sock.connected() || !_ok) return;
  uint32_t t0 = millis();
  while ((int32_t)(millis() - t0) < 12) {   // 单次最多 12ms，避免饿死触摸轮询
    int av = _sock.available();
    if (av <= 0) break;
    if (_hdrGot < 24) {
      int want = av;
      if (want > 24 - _hdrGot) want = 24 - _hdrGot;
      int n = _sock.read(_hdr + _hdrGot, (size_t)want);
      if (n <= 0) break;
      _hdrGot += n;
      if (_hdrGot < 24) break;
      _inCmd = getLE32(_hdr + 0);
      _inArg0 = getLE32(_hdr + 4);
      _inArg1 = getLE32(_hdr + 8);
      _payNeed = getLE32(_hdr + 12);
      uint32_t magic = getLE32(_hdr + 20);
      if (magic != (_inCmd ^ ADB_MAGIC_XOR) || _payNeed > 65536) {
        _err = "ADB 数据包异常";
        _ok = false;
        resetRx();
        return;
      }
      _payGot = 0;
      _pay = "";
    }
    if (_payGot < _payNeed) {
      int want = av;
      if (want > (int)(_payNeed - _payGot)) want = (int)(_payNeed - _payGot);
      if (want <= 0) break;
      uint8_t buf[512];
      int n = _sock.read(buf, (size_t)want);
      if (n <= 0) break;
      _pay.concat((const char*)buf, (unsigned int)n);
      _payGot += (uint32_t)n;
      if (_payGot < _payNeed) break;
    }
    uint32_t cmd = _inCmd, a0 = _inArg0, a1 = _inArg1;
    String pay = _pay;
    resetRx();
    adbDispatch(cmd, a0, a1, (const uint8_t*)pay.c_str(), (size_t)pay.length());
    if (!_ok) return;
  }
}

bool RemoteStream::sendLine(const char* line) {
  if (!connected()) return false;
  String s = line;
  s += '\n';
  return adbPacket(A_WRTE, _localId, _remoteId,
                   (const uint8_t*)s.c_str(), (size_t)s.length(), 1000);
}

void RemoteStream::disconnect() {
  if (_ok && _sock.connected()) {
    adbPacket(A_CLSE, _localId, _remoteId, nullptr, 0, 200);
  }
  _sock.stop();
  _ok = false;
  resetRx();
}
