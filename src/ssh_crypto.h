#pragma once
// 极简 SSH 客户端用的密码学原语（无第三方依赖）：
//   - SHA-256 / HMAC-SHA256（RFC 4231）
//   - AES-128-CTR（FIPS-197）
//   - X25519（RFC 7748，TweetNaCl 风格 16x16-bit 域运算）
// 全部纯 C++，不依赖 Arduino / mbedTLS，便于在主机端做单元测试。
#include <stdint.h>
#include <stddef.h>

namespace ssh {

class Sha256 {
 public:
  Sha256();
  void update(const uint8_t* data, size_t len);
  void finish(uint8_t out[32]);

 private:
  uint32_t _h[8];
  uint64_t _bits;
  uint8_t _buf[64];
  size_t _n;
  void compress(const uint8_t* p);
};

void sha256(const uint8_t* data, size_t len, uint8_t out[32]);
void hmacSha256(const uint8_t* key, size_t klen, const uint8_t* data, size_t dlen,
                uint8_t out[32]);

class Aes128 {
 public:
  void setKey(const uint8_t key[16]);
  void encryptBlock(const uint8_t in[16], uint8_t out[16]) const;

 private:
  uint32_t _rk[44];
};

class Aes128Ctr {
 public:
  void init(const uint8_t key[16], const uint8_t iv[16]);
  void process(uint8_t* data, size_t len);

 private:
  Aes128 _aes;
  uint8_t _ctr[16];
  uint8_t _ks[16];
  size_t _used;
};

// X25519(scalar, u) -> out；scalar 会在内部按 RFC 7748 钳位
void x25519(uint8_t out[32], const uint8_t scalar[32], const uint8_t point[32]);
void x25519Base(uint8_t out[32], const uint8_t scalar[32]);

bool ctEqual(const uint8_t* a, const uint8_t* b, size_t n);
void secureZero(void* p, size_t n);

}  // namespace ssh
