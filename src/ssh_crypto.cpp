#include "ssh_crypto.h"
#include <string.h>

namespace ssh {

// ============================== SHA-256 ==============================
static const uint32_t kSha256K[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};

static inline uint32_t rotr(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }

static inline uint32_t loadBE32(const uint8_t* p) {
  return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

Sha256::Sha256() {
  _h[0] = 0x6a09e667; _h[1] = 0xbb67ae85; _h[2] = 0x3c6ef372; _h[3] = 0xa54ff53a;
  _h[4] = 0x510e527f; _h[5] = 0x9b05688c; _h[6] = 0x1f83d9ab; _h[7] = 0x5be0cd19;
  _bits = 0;
  _n = 0;
}

void Sha256::compress(const uint8_t* p) {
  uint32_t w[64];
  for (int i = 0; i < 16; i++) w[i] = loadBE32(p + i * 4);
  for (int i = 16; i < 64; i++) {
    uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
    uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
    w[i] = w[i - 16] + s0 + w[i - 7] + s1;
  }
  uint32_t a = _h[0], b = _h[1], c = _h[2], d = _h[3];
  uint32_t e = _h[4], f = _h[5], g = _h[6], h = _h[7];
  for (int i = 0; i < 64; i++) {
    uint32_t S1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
    uint32_t ch = (e & f) ^ ((~e) & g);
    uint32_t t1 = h + S1 + ch + kSha256K[i] + w[i];
    uint32_t S0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
    uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
    uint32_t t2 = S0 + maj;
    h = g; g = f; f = e; e = d + t1;
    d = c; c = b; b = a; a = t1 + t2;
  }
  _h[0] += a; _h[1] += b; _h[2] += c; _h[3] += d;
  _h[4] += e; _h[5] += f; _h[6] += g; _h[7] += h;
}

void Sha256::update(const uint8_t* data, size_t len) {
  _bits += (uint64_t)len * 8;
  while (len > 0) {
    size_t take = 64 - _n;
    if (take > len) take = len;
    memcpy(_buf + _n, data, take);
    _n += take;
    data += take;
    len -= take;
    if (_n == 64) {
      compress(_buf);
      _n = 0;
    }
  }
}

void Sha256::finish(uint8_t out[32]) {
  uint64_t bits = _bits;
  uint8_t pad = 0x80;
  update(&pad, 1);
  uint8_t zero = 0;
  while (_n != 56) update(&zero, 1);
  uint8_t lenb[8];
  for (int i = 0; i < 8; i++) lenb[i] = (uint8_t)(bits >> (56 - i * 8));
  // 直接写入，避免 update 再次累计长度
  memcpy(_buf + 56, lenb, 8);
  compress(_buf);
  for (int i = 0; i < 8; i++) {
    out[i * 4] = (uint8_t)(_h[i] >> 24);
    out[i * 4 + 1] = (uint8_t)(_h[i] >> 16);
    out[i * 4 + 2] = (uint8_t)(_h[i] >> 8);
    out[i * 4 + 3] = (uint8_t)(_h[i]);
  }
}

void sha256(const uint8_t* data, size_t len, uint8_t out[32]) {
  Sha256 s;
  s.update(data, len);
  s.finish(out);
}

void hmacSha256(const uint8_t* key, size_t klen, const uint8_t* data, size_t dlen,
                uint8_t out[32]) {
  uint8_t k[64];
  memset(k, 0, sizeof(k));
  if (klen > 64) {
    sha256(key, klen, k);
  } else {
    memcpy(k, key, klen);
  }
  uint8_t ipad[64], opad[64];
  for (int i = 0; i < 64; i++) {
    ipad[i] = k[i] ^ 0x36;
    opad[i] = k[i] ^ 0x5c;
  }
  uint8_t inner[32];
  Sha256 s;
  s.update(ipad, 64);
  s.update(data, dlen);
  s.finish(inner);
  Sha256 o;
  o.update(opad, 64);
  o.update(inner, 32);
  o.finish(out);
  secureZero(k, sizeof(k));
  secureZero(ipad, sizeof(ipad));
  secureZero(opad, sizeof(opad));
}

// ============================== AES-128 ==============================
static const uint8_t kSbox[256] = {
    0x63, 0x7c, 0x77, 0x7b, 0xf2, 0x6b, 0x6f, 0xc5, 0x30, 0x01, 0x67, 0x2b, 0xfe, 0xd7, 0xab, 0x76,
    0xca, 0x82, 0xc9, 0x7d, 0xfa, 0x59, 0x47, 0xf0, 0xad, 0xd4, 0xa2, 0xaf, 0x9c, 0xa4, 0x72, 0xc0,
    0xb7, 0xfd, 0x93, 0x26, 0x36, 0x3f, 0xf7, 0xcc, 0x34, 0xa5, 0xe5, 0xf1, 0x71, 0xd8, 0x31, 0x15,
    0x04, 0xc7, 0x23, 0xc3, 0x18, 0x96, 0x05, 0x9a, 0x07, 0x12, 0x80, 0xe2, 0xeb, 0x27, 0xb2, 0x75,
    0x09, 0x83, 0x2c, 0x1a, 0x1b, 0x6e, 0x5a, 0xa0, 0x52, 0x3b, 0xd6, 0xb3, 0x29, 0xe3, 0x2f, 0x84,
    0x53, 0xd1, 0x00, 0xed, 0x20, 0xfc, 0xb1, 0x5b, 0x6a, 0xcb, 0xbe, 0x39, 0x4a, 0x4c, 0x58, 0xcf,
    0xd0, 0xef, 0xaa, 0xfb, 0x43, 0x4d, 0x33, 0x85, 0x45, 0xf9, 0x02, 0x7f, 0x50, 0x3c, 0x9f, 0xa8,
    0x51, 0xa3, 0x40, 0x8f, 0x92, 0x9d, 0x38, 0xf5, 0xbc, 0xb6, 0xda, 0x21, 0x10, 0xff, 0xf3, 0xd2,
    0xcd, 0x0c, 0x13, 0xec, 0x5f, 0x97, 0x44, 0x17, 0xc4, 0xa7, 0x7e, 0x3d, 0x64, 0x5d, 0x19, 0x73,
    0x60, 0x81, 0x4f, 0xdc, 0x22, 0x2a, 0x90, 0x88, 0x46, 0xee, 0xb8, 0x14, 0xde, 0x5e, 0x0b, 0xdb,
    0xe0, 0x32, 0x3a, 0x0a, 0x49, 0x06, 0x24, 0x5c, 0xc2, 0xd3, 0xac, 0x62, 0x91, 0x95, 0xe4, 0x79,
    0xe7, 0xc8, 0x37, 0x6d, 0x8d, 0xd5, 0x4e, 0xa9, 0x6c, 0x56, 0xf4, 0xea, 0x65, 0x7a, 0xae, 0x08,
    0xba, 0x78, 0x25, 0x2e, 0x1c, 0xa6, 0xb4, 0xc6, 0xe8, 0xdd, 0x74, 0x1f, 0x4b, 0xbd, 0x8b, 0x8a,
    0x70, 0x3e, 0xb5, 0x66, 0x48, 0x03, 0xf6, 0x0e, 0x61, 0x35, 0x57, 0xb9, 0x86, 0xc1, 0x1d, 0x9e,
    0xe1, 0xf8, 0x98, 0x11, 0x69, 0xd9, 0x8e, 0x94, 0x9b, 0x1e, 0x87, 0xe9, 0xce, 0x55, 0x28, 0xdf,
    0x8c, 0xa1, 0x89, 0x0d, 0xbf, 0xe6, 0x42, 0x68, 0x41, 0x99, 0x2d, 0x0f, 0xb0, 0x54, 0xbb, 0x16};

static const uint8_t kRcon[11] = {0x00, 0x01, 0x02, 0x04, 0x08, 0x10, 0x20, 0x40, 0x80, 0x1b, 0x36};

static inline uint8_t xtime(uint8_t x) { return (uint8_t)((x << 1) ^ ((x & 0x80) ? 0x1b : 0x00)); }

void Aes128::setKey(const uint8_t key[16]) {
  for (int i = 0; i < 4; i++) {
    _rk[i] = ((uint32_t)key[i * 4] << 24) | ((uint32_t)key[i * 4 + 1] << 16) |
             ((uint32_t)key[i * 4 + 2] << 8) | (uint32_t)key[i * 4 + 3];
  }
  for (int i = 4; i < 44; i++) {
    uint32_t t = _rk[i - 1];
    if (i % 4 == 0) {
      t = (t << 8) | (t >> 24);   // RotWord
      t = ((uint32_t)kSbox[(t >> 24) & 0xff] << 24) | ((uint32_t)kSbox[(t >> 16) & 0xff] << 16) |
          ((uint32_t)kSbox[(t >> 8) & 0xff] << 8) | (uint32_t)kSbox[t & 0xff];
      t ^= (uint32_t)kRcon[i / 4] << 24;
    }
    _rk[i] = _rk[i - 4] ^ t;
  }
}

static inline uint32_t subWord(uint32_t x) {
  return ((uint32_t)kSbox[(x >> 24) & 0xff] << 24) | ((uint32_t)kSbox[(x >> 16) & 0xff] << 16) |
         ((uint32_t)kSbox[(x >> 8) & 0xff] << 8) | (uint32_t)kSbox[x & 0xff];
}

void Aes128::encryptBlock(const uint8_t in[16], uint8_t out[16]) const {
  uint8_t s[16];
  for (int i = 0; i < 16; i++) s[i] = in[i] ^ (uint8_t)(_rk[i / 4] >> (24 - (i % 4) * 8));
  for (int round = 1; round <= 10; round++) {
    // SubBytes
    for (int i = 0; i < 16; i++) s[i] = kSbox[s[i]];
    // ShiftRows（列主序：s[c*4 + r]）
    uint8_t t;
    t = s[1]; s[1] = s[5]; s[5] = s[9]; s[9] = s[13]; s[13] = t;
    t = s[2]; s[2] = s[10]; s[10] = t; t = s[6]; s[6] = s[14]; s[14] = t;
    t = s[15]; s[15] = s[11]; s[11] = s[7]; s[7] = s[3]; s[3] = t;
    // MixColumns（最后一轮跳过）
    if (round != 10) {
      for (int c = 0; c < 4; c++) {
        uint8_t a0 = s[c * 4], a1 = s[c * 4 + 1], a2 = s[c * 4 + 2], a3 = s[c * 4 + 3];
        uint8_t x = a0 ^ a1 ^ a2 ^ a3;
        s[c * 4] = a0 ^ x ^ xtime(a0 ^ a1);
        s[c * 4 + 1] = a1 ^ x ^ xtime(a1 ^ a2);
        s[c * 4 + 2] = a2 ^ x ^ xtime(a2 ^ a3);
        s[c * 4 + 3] = a3 ^ x ^ xtime(a3 ^ a0);
      }
    }
    // AddRoundKey
    for (int i = 0; i < 16; i++) s[i] ^= (uint8_t)(_rk[round * 4 + i / 4] >> (24 - (i % 4) * 8));
  }
  memcpy(out, s, 16);
}

void Aes128Ctr::init(const uint8_t key[16], const uint8_t iv[16]) {
  _aes.setKey(key);
  memcpy(_ctr, iv, 16);
  _used = 16;
}

void Aes128Ctr::process(uint8_t* data, size_t len) {
  while (len > 0) {
    if (_used == 16) {
      _aes.encryptBlock(_ctr, _ks);
      for (int i = 15; i >= 0; i--) {
        if (++_ctr[i] != 0) break;
      }
      _used = 0;
    }
    size_t take = 16 - _used;
    if (take > len) take = len;
    for (size_t i = 0; i < take; i++) data[i] ^= _ks[_used + i];
    _used += take;
    data += take;
    len -= take;
  }
}

// ============================== X25519 (TweetNaCl) ==============================
typedef int64_t gf[16];

static const gf k121665 = {0xDB41, 1};

static void car25519(gf o) {
  for (int i = 0; i < 16; i++) {
    o[i] += (1LL << 16);
    int64_t c = o[i] >> 16;
    o[(i + 1) * (i < 15)] += c - 1 + 37 * (c - 1) * (i == 15);
    o[i] -= c << 16;
  }
}

static void sel25519(gf p, gf q, int b) {
  int64_t c = ~(int64_t)(b - 1);
  for (int i = 0; i < 16; i++) {
    int64_t t = c & (p[i] ^ q[i]);
    p[i] ^= t;
    q[i] ^= t;
  }
}

static void pack25519(uint8_t* o, const gf n) {
  gf m, t;
  for (int i = 0; i < 16; i++) t[i] = n[i];
  car25519(t);
  car25519(t);
  car25519(t);
  for (int j = 0; j < 2; j++) {
    m[0] = t[0] - 0xffed;
    for (int i = 1; i < 15; i++) {
      m[i] = t[i] - 0xffff - ((m[i - 1] >> 16) & 1);
      m[i - 1] &= 0xffff;
    }
    m[15] = t[15] - 0x7fff - ((m[14] >> 16) & 1);
    int b = (int)((m[15] >> 16) & 1);
    m[14] &= 0xffff;
    sel25519(t, m, 1 - b);
  }
  for (int i = 0; i < 16; i++) {
    o[2 * i] = (uint8_t)(t[i] & 0xff);
    o[2 * i + 1] = (uint8_t)(t[i] >> 8);
  }
}

static void unpack25519(gf o, const uint8_t* n) {
  for (int i = 0; i < 16; i++) o[i] = n[2 * i] + ((int64_t)n[2 * i + 1] << 8);
  o[15] &= 0x7fff;
}

static void gfAdd(gf o, const gf a, const gf b) {
  for (int i = 0; i < 16; i++) o[i] = a[i] + b[i];
}
static void gfSub(gf o, const gf a, const gf b) {
  for (int i = 0; i < 16; i++) o[i] = a[i] - b[i];
}
static void gfMul(gf o, const gf a, const gf b) {
  int64_t t[31];
  for (int i = 0; i < 31; i++) t[i] = 0;
  for (int i = 0; i < 16; i++)
    for (int j = 0; j < 16; j++) t[i + j] += a[i] * b[j];
  for (int i = 0; i < 15; i++) t[i] += 38 * t[i + 16];
  for (int i = 0; i < 16; i++) o[i] = t[i];
  car25519(o);
  car25519(o);
}
static void gfSq(gf o, const gf a) { gfMul(o, a, a); }
static void gfInv(gf o, const gf i) {
  gf c;
  for (int a = 0; a < 16; a++) c[a] = i[a];
  for (int a = 253; a >= 0; a--) {
    gfSq(c, c);
    if (a != 2 && a != 4) gfMul(c, c, i);
  }
  for (int a = 0; a < 16; a++) o[a] = c[a];
}

void x25519(uint8_t out[32], const uint8_t scalar[32], const uint8_t point[32]) {
  uint8_t z[32];
  int64_t x[80];
  for (int i = 0; i < 32; i++) z[i] = scalar[i];
  z[31] = (uint8_t)((z[31] & 127) | 64);
  z[0] &= 248;

  unpack25519(x, point);
  gf a, b, c, d, e, f;
  for (int i = 0; i < 16; i++) {
    b[i] = x[i];
    d[i] = a[i] = c[i] = 0;
  }
  a[0] = d[0] = 1;

  for (int i = 254; i >= 0; --i) {
    int r = (z[i >> 3] >> (i & 7)) & 1;
    sel25519(a, b, r);
    sel25519(c, d, r);
    gfAdd(e, a, c);
    gfSub(a, a, c);
    gfAdd(c, b, d);
    gfSub(b, b, d);
    gfSq(d, e);
    gfSq(f, a);
    gfMul(a, c, a);
    gfMul(c, b, e);
    gfAdd(e, a, c);
    gfSub(a, a, c);
    gfSq(b, a);
    gfSub(c, d, f);
    gfMul(a, c, k121665);
    gfAdd(a, a, d);
    gfMul(c, c, a);
    gfMul(a, d, f);
    gfMul(d, b, x);
    gfSq(b, e);
    sel25519(a, b, r);
    sel25519(c, d, r);
  }
  for (int i = 0; i < 16; i++) {
    x[i + 16] = a[i];
    x[i + 32] = c[i];
    x[i + 48] = b[i];
    x[i + 64] = d[i];
  }
  gfInv(x + 32, x + 32);
  gfMul(x + 16, x + 16, x + 32);
  pack25519(out, x + 16);
  secureZero(z, sizeof(z));
}

void x25519Base(uint8_t out[32], const uint8_t scalar[32]) {
  uint8_t base[32];
  memset(base, 0, sizeof(base));
  base[0] = 9;
  x25519(out, scalar, base);
}

bool ctEqual(const uint8_t* a, const uint8_t* b, size_t n) {
  uint8_t d = 0;
  for (size_t i = 0; i < n; i++) d |= (uint8_t)(a[i] ^ b[i]);
  return d == 0;
}

void secureZero(void* p, size_t n) {
  volatile uint8_t* v = (volatile uint8_t*)p;
  while (n--) *v++ = 0;
}

}  // namespace ssh
