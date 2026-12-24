#pragma once
#include <stdint.h>
#include <stddef.h>

// Base32 解码（Google Authenticator 二维码里那串字母数字），成功返回字节数
int base32Decode(const char* s, uint8_t* out, size_t outMax);

// RFC 6238 TOTP，密钥是已解码的原始字节
uint32_t totpGenerate(const uint8_t* key, size_t keyLen,
                      uint64_t counter, uint8_t digits = 6);
