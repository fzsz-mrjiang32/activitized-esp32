#pragma once
#include <Arduino.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>

// VLESS over WebSocket (443:ws) 节点与隧道
struct VlessNode {
  String name;
  String uuid;
  String host;
  uint16_t port = 443;
  String path = "/";
  String sni;      // TLS SNI / WS Host（留空则用 host）
  bool tls = true;
};

// 解析 v2rayN 导出的节点文件：支持 vless:// 分享链接（每行一条）与
// v2rayN 导出的 JSON 配置（outbounds 中 protocol=vless 的节点）。
int vlessParse(const String& text, VlessNode* out, int max);
String vlessUrlDecode(const String& s);

// 单个 VLESS 隧道会话：与节点建立 TLS+WS 后，可 dial 任意目标 TCP 主机。
class VlessClient {
 public:
  bool dial(const VlessNode& node, const char* targetHost, uint16_t targetPort,
            int timeoutMs = 10000);
  bool connected();
  int  read(uint8_t* buf, size_t len, int timeoutMs);
  bool write(const uint8_t* buf, size_t len);
  void close();
  const String& error() const { return _err; }

 private:
  WiFiClientSecure _tls;
  WiFiClient       _plain;
  Client*          _sock = nullptr;
  String           _err;
  String           _rxBuf;      // 已解出的载荷缓冲（含 VLESS 响应头之后的数据）
  bool             _hdrPending = true;

  bool readRaw(uint8_t* buf, size_t len, int timeoutMs);
  bool wsHandshake(const VlessNode& node, int timeoutMs);
  bool wsSend(const uint8_t* data, size_t len, int timeoutMs);
  bool wsRecv(String& out, int timeoutMs);
};
