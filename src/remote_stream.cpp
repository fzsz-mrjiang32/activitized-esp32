#include "remote_stream.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// ADB 协议：4 位 ASCII 十六进制长度 + 载荷；应答 "OKAY" 或 "FAIL"
static bool adbWrite(WiFiClient& sock, const char* cmd) {
  char hdr[16];
  snprintf(hdr, sizeof(hdr), "%04x", (unsigned)strlen(cmd));
  if (sock.write(hdr, 4) != 4) return false;
  if (sock.write((const uint8_t*)cmd, strlen(cmd)) != (size_t)strlen(cmd)) return false;
  return true;
}

static bool adbExpectOkay(WiFiClient& sock, int timeoutMs, String& payload) {
  uint8_t resp[4];
  uint32_t t0 = millis();
  int got = 0;
  while (got < 4 && (int32_t)(millis() - t0) < timeoutMs) {
    int av = sock.available();
    if (av > 0) {
      int n = sock.read(resp + got, 4 - got);
      if (n > 0) got += n;
      else return false;
    } else if (!sock.connected()) return false;
    else delay(2);
  }
  if (got < 4 || memcmp(resp, "OKAY", 4) != 0) return false;
  char lh[5] = {0};
  got = 0;
  while (got < 4 && (int32_t)(millis() - t0) < timeoutMs) {
    int av = sock.available();
    if (av > 0) {
      int n = sock.read((uint8_t*)lh + got, 4 - got);
      if (n > 0) got += n;
      else return false;
    } else if (!sock.connected()) return false;
    else delay(2);
  }
  if (got < 4) return false;
  unsigned len = (unsigned)strtoul(lh, nullptr, 16);
  payload = "";
  while (payload.length() < len && (int32_t)(millis() - t0) < timeoutMs) {
    int av = sock.available();
    if (av > 0) {
      int ch = sock.read();
      if (ch < 0) return false;
      payload += (char)ch;
    } else if (!sock.connected()) break;
    else delay(2);
  }
  return payload.length() == len;
}

bool RemoteStream::adbCommand(const char* cmd, int timeoutMs) {
  if (!adbWrite(_sock, cmd)) { _err = "ADB 请求发送失败"; return false; }
  String resp;
  if (!adbExpectOkay(_sock, timeoutMs, resp)) { _err = "ADB 握手失败（设备未授权？）"; return false; }
  return true;
}

bool RemoteStream::connect(RemoteKind kind, const char* host, uint16_t port, int timeoutMs) {
  disconnect();
  _err = "";
  _rx = 0;
  _kind = kind;
  _sock.setTimeout(timeoutMs);
  if (!_sock.connect(host, port, timeoutMs)) {
    _err = "TCP 连接失败";
    return false;
  }
  _sock.setNoDelay(true);
  if (kind == RK_ADB) {
    // 版本协商 + 选择设备 + 打开 shell
    if (!adbCommand("host:version", timeoutMs)) { disconnect(); return false; }
    if (!adbCommand("host:transport-any", timeoutMs)) { disconnect(); return false; }
    if (!adbCommand("shell:", timeoutMs)) { disconnect(); return false; }
  }
  _ok = true;
  return true;
}

void RemoteStream::poll() {
  if (!connected() || !_feed) return;
  uint8_t buf[256];
  int total = 0;
  while (total < (int)sizeof(buf)) {
    int av = _sock.available();
    if (av <= 0) break;
    int n = _sock.read(buf + total, sizeof(buf) - total);
    if (n <= 0) break;
    total += n;
  }
  if (total > 0) {
    _rx += (uint32_t)total;
    _feed(_feedCtx, buf, (size_t)total);
  }
}

bool RemoteStream::sendLine(const char* line) {
  if (!connected()) return false;
  size_t n = strlen(line);
  if (_sock.write((const uint8_t*)line, n) != n) return false;
  const char nl = '\n';
  if (_sock.write((const uint8_t*)&nl, 1) != 1) return false;
  return true;
}

void RemoteStream::disconnect() {
  _sock.stop();
  _ok = false;
}
