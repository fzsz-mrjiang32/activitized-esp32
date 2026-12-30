#pragma once
#include <Arduino.h>
#include <stdint.h>
#include <string>
#include <vector>

// 从 SD 卡加载未加密的 OpenSSH Ed25519 或 RSA PEM 私钥，
// 通过 ESP32 PSA Crypto（mbedTLS 4）完成 SSH publickey 签名。
struct SshKey {
  enum Type : uint8_t { NONE, ED25519, RSA } type = NONE;
  std::vector<uint8_t> der;      // RSA: PKCS#1 / PKCS#8 DER；Ed25519: 32 字节 seed
  std::string path;
  void clear() { type = NONE; der.clear(); path.clear(); }
};

bool sshKeyLoadFile(const String& path, SshKey& out);
bool sshKeyPublic(const SshKey& key, std::string& algOut, std::vector<uint8_t>& pubBlobOut);
bool sshKeySign(const SshKey& key, const uint8_t* data, size_t len,
                std::vector<uint8_t>& sigOut);
