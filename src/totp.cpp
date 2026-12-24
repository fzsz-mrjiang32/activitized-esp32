#include "totp.h"
#include <string.h>
#include <mbedtls/md.h>

static int b32val(char c) {
  if (c >= 'A' && c <= 'Z') return c - 'A';
  if (c >= 'a' && c <= 'z') return c - 'a';
  if (c >= '2' && c <= '7') return c - '2' + 26;
  return -1;
}

int base32Decode(const char* s, uint8_t* out, size_t outMax) {
  uint32_t acc = 0;
  int bits = 0;
  size_t n = 0;
  for (const char* p = s; *p; p++) {
    if (*p == '=' || *p == ' ') continue;
    int v = b32val(*p);
    if (v < 0) continue;                 // 忽略分隔符
    acc = (acc << 5) | v;
    bits += 5;
    if (bits >= 8) {
      bits -= 8;
      if (n < outMax) out[n++] = (uint8_t)(acc >> bits);
    }
  }
  return (int)n;
}

uint32_t totpGenerate(const uint8_t* key, size_t keyLen,
                      uint64_t counter, uint8_t digits) {
  uint8_t msg[8];
  for (int i = 7; i >= 0; i--) { msg[i] = counter & 0xFF; counter >>= 8; }

  uint8_t mac[20];
  const mbedtls_md_info_t* info = mbedtls_md_info_from_type(MBEDTLS_MD_SHA1);
  mbedtls_md_context_t ctx;
  mbedtls_md_init(&ctx);
  mbedtls_md_setup(&ctx, info, 1);
  mbedtls_md_hmac_starts(&ctx, key, keyLen);
  mbedtls_md_hmac_update(&ctx, msg, 8);
  mbedtls_md_hmac_finish(&ctx, mac);
  mbedtls_md_free(&ctx);

  int off = mac[19] & 0x0F;              // 动态截断
  uint32_t bin = ((uint32_t)(mac[off] & 0x7F) << 24) |
                 ((uint32_t)mac[off + 1] << 16) |
                 ((uint32_t)mac[off + 2] << 8)  |
                  (uint32_t)mac[off + 3];
  uint32_t mod = 1;
  while (digits--) mod *= 10;
  return bin % mod;
}
