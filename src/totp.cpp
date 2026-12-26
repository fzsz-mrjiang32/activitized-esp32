#include "totp.h"
#include <string.h>
#include <psa/crypto.h>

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

  // mbedTLS 4 removed the legacy mbedtls_md_hmac_* API; use PSA Crypto instead.
  uint8_t mac[20];
  size_t macLen = 0;
  psa_crypto_init();
  psa_key_attributes_t attr = PSA_KEY_ATTRIBUTES_INIT;
  psa_set_key_type(&attr, PSA_KEY_TYPE_HMAC);
  psa_set_key_bits(&attr, keyLen * 8);
  psa_set_key_usage_flags(&attr, PSA_KEY_USAGE_SIGN_MESSAGE);
  psa_set_key_algorithm(&attr, PSA_ALG_HMAC(PSA_ALG_SHA_1));
  psa_key_id_t keyId = 0;
  if (psa_import_key(&attr, key, keyLen, &keyId) != PSA_SUCCESS) return 0;
  psa_status_t st = psa_mac_compute(keyId, PSA_ALG_HMAC(PSA_ALG_SHA_1),
                                    msg, sizeof(msg), mac, sizeof(mac), &macLen);
  psa_destroy_key(keyId);
  if (st != PSA_SUCCESS || macLen != sizeof(mac)) return 0;

  int off = mac[19] & 0x0F;              // 动态截断
  uint32_t bin = ((uint32_t)(mac[off] & 0x7F) << 24) |
                 ((uint32_t)mac[off + 1] << 16) |
                 ((uint32_t)mac[off + 2] << 8)  |
                  (uint32_t)mac[off + 3];
  uint32_t mod = 1;
  while (digits--) mod *= 10;
  return bin % mod;
}
