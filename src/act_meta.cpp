#include "act_meta.h"
#include <string.h>

namespace {

const uint32_t kFnvOffset = 2166136261u;
const uint32_t kFnvPrime = 16777619u;

size_t boundedLen(const char* s, size_t cap) {
  size_t n = 0;
  if (!s) return 0;
  while (n < cap && s[n]) ++n;
  return n;
}

bool litEq(const char* a, const char* b) {
  if (!a || !b) return false;
  size_t i = 0;
  while (a[i] && b[i]) {
    if (a[i] != b[i]) return false;
    ++i;
  }
  return a[i] == b[i];
}

bool bytesEqLit(const uint8_t* p, size_t n, const char* lit) {
  size_t ln = 0;
  while (lit[ln]) ++ln;
  if (n != ln) return false;
  for (size_t i = 0; i < n; ++i) {
    if (p[i] != (uint8_t)lit[i]) return false;
  }
  return true;
}

uint16_t rd16le(const uint8_t* p) {
  return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

uint32_t rd32le(const uint8_t* p) {
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
         ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

void setJErr(actjson::Parser& p, uint16_t e) {
  if (p.err == ACT_META_ERR_OK) p.err = e;
}

bool isWs(uint8_t c) {
  return c == 0x20 || c == 0x09 || c == 0x0A || c == 0x0D;
}

void skipWs(const uint8_t* d, size_t n, size_t& pos) {
  while (pos < n && isWs(d[pos])) ++pos;
}

int hexVal(uint8_t c) {
  if (c >= '0' && c <= '9') return (int)(c - '0');
  if (c >= 'a' && c <= 'f') return (int)(c - 'a') + 10;
  if (c >= 'A' && c <= 'F') return (int)(c - 'A') + 10;
  return -1;
}

bool readHex4(const uint8_t* d, size_t n, size_t& pos, uint32_t& v) {
  if (pos > n || n - pos < 4) return false;
  v = 0;
  for (int i = 0; i < 4; ++i) {
    int h = hexVal(d[pos + i]);
    if (h < 0) return false;
    v = (v << 4) | (uint32_t)h;
  }
  pos += 4;
  return true;
}

void hashByte(uint32_t& hash, uint8_t b, uint16_t& decLen) {
  hash = (hash ^ (uint32_t)b) * kFnvPrime;
  if (decLen < 65535u) decLen = (uint16_t)(decLen + 1u);
}

void emitUtf8(uint32_t cp, uint8_t out[4], int& outN) {
  outN = 0;
  if (cp <= 0x7Fu) {
    out[outN++] = (uint8_t)cp;
  } else if (cp <= 0x7FFu) {
    out[outN++] = (uint8_t)(0xC0u | (cp >> 6));
    out[outN++] = (uint8_t)(0x80u | (cp & 0x3Fu));
  } else if (cp <= 0xFFFFu) {
    out[outN++] = (uint8_t)(0xE0u | (cp >> 12));
    out[outN++] = (uint8_t)(0x80u | ((cp >> 6) & 0x3Fu));
    out[outN++] = (uint8_t)(0x80u | (cp & 0x3Fu));
  } else {
    out[outN++] = (uint8_t)(0xF0u | (cp >> 18));
    out[outN++] = (uint8_t)(0x80u | ((cp >> 12) & 0x3Fu));
    out[outN++] = (uint8_t)(0x80u | ((cp >> 6) & 0x3Fu));
    out[outN++] = (uint8_t)(0x80u | (cp & 0x3Fu));
  }
}

// 校验带引号 JSON 字符串，pos 从 '"' 起前进到闭引号之后。
bool validateString(actjson::Parser& p, size_t& pos, uint32_t& hash, uint16_t& decLen) {
  const uint8_t* d = p.in.p;
  size_t n = p.in.n;
  if (pos >= n || d[pos] != '"') {
    setJErr(p, ACT_META_ERR_JSON_SYNTAX);
    return false;
  }
  ++pos;
  hash = kFnvOffset;
  decLen = 0;
  while (pos < n) {
    uint8_t c = d[pos];
    if (c == '"') {
      ++pos;
      return true;
    }
    if (c < 0x20u) {
      setJErr(p, ACT_META_ERR_JSON_SYNTAX);
      return false;
    }
    if (c == '\\') {
      ++pos;
      if (pos >= n) {
        setJErr(p, ACT_META_ERR_JSON_SYNTAX);
        return false;
      }
      uint8_t esc = d[pos++];
      uint8_t b = 0;
      switch (esc) {
        case '"': b = '"'; hashByte(hash, b, decLen); break;
        case '\\': b = '\\'; hashByte(hash, b, decLen); break;
        case '/': b = '/'; hashByte(hash, b, decLen); break;
        case 'b': b = 0x08; hashByte(hash, b, decLen); break;
        case 'f': b = 0x0C; hashByte(hash, b, decLen); break;
        case 'n': b = 0x0A; hashByte(hash, b, decLen); break;
        case 'r': b = 0x0D; hashByte(hash, b, decLen); break;
        case 't': b = 0x09; hashByte(hash, b, decLen); break;
        case 'u': {
          uint32_t u = 0;
          if (!readHex4(d, n, pos, u)) {
            setJErr(p, ACT_META_ERR_JSON_SYNTAX);
            return false;
          }
          uint32_t cp = u;
          if (u >= 0xD800u && u <= 0xDBFFu) {
            if (pos + 2 > n || d[pos] != '\\' || d[pos + 1] != 'u') {
              setJErr(p, ACT_META_ERR_UTF8);
              return false;
            }
            pos += 2;
            uint32_t lo = 0;
            if (!readHex4(d, n, pos, lo) || lo < 0xDC00u || lo > 0xDFFFu) {
              setJErr(p, ACT_META_ERR_UTF8);
              return false;
            }
            cp = 0x10000u + ((u - 0xD800u) << 10) + (lo - 0xDC00u);
          } else if (u >= 0xDC00u && u <= 0xDFFFu) {
            setJErr(p, ACT_META_ERR_UTF8);
            return false;
          }
          uint8_t u8[4];
          int u8n = 0;
          emitUtf8(cp, u8, u8n);
          for (int k = 0; k < u8n; ++k) hashByte(hash, u8[k], decLen);
          break;
        }
        default:
          setJErr(p, ACT_META_ERR_JSON_SYNTAX);
          return false;
      }
      continue;
    }
    if (c < 0x80u) {
      hashByte(hash, c, decLen);
      ++pos;
      continue;
    }
    int L = 0;
    if (c >= 0xC2u && c <= 0xDFu) L = 2;
    else if (c >= 0xE0u && c <= 0xEFu) L = 3;
    else if (c >= 0xF0u && c <= 0xF4u) L = 4;
    else {
      setJErr(p, ACT_META_ERR_UTF8);
      return false;
    }
    if (pos > n || (size_t)L > n - pos) {
      setJErr(p, ACT_META_ERR_UTF8);
      return false;
    }
    uint8_t b1 = d[pos + 1];
    if (b1 < 0x80u || b1 > 0xBFu) {
      setJErr(p, ACT_META_ERR_UTF8);
      return false;
    }
    if (c == 0xE0u && b1 < 0xA0u) {
      setJErr(p, ACT_META_ERR_UTF8);
      return false;
    }
    if (c == 0xEDu && b1 > 0x9Fu) {
      setJErr(p, ACT_META_ERR_UTF8);
      return false;
    }
    if (c == 0xF0u && b1 < 0x90u) {
      setJErr(p, ACT_META_ERR_UTF8);
      return false;
    }
    if (c == 0xF4u && b1 > 0x8Fu) {
      setJErr(p, ACT_META_ERR_UTF8);
      return false;
    }
    for (int k = 1; k < L; ++k) {
      uint8_t ck = d[pos + (size_t)k];
      if (ck < 0x80u || ck > 0xBFu) {
        setJErr(p, ACT_META_ERR_UTF8);
        return false;
      }
    }
    for (int k = 0; k < L; ++k) hashByte(hash, d[pos + (size_t)k], decLen);
    pos += (size_t)L;
  }
  setJErr(p, ACT_META_ERR_JSON_SYNTAX);
  return false;
}

// 已校验字符串的解码迭代器：逐个产出解码后的 UTF-8 字节。
struct RawDec {
  const uint8_t* s;
  size_t n;
  size_t i;
  uint8_t pend[4];
  uint8_t pi;
  uint8_t pn;
};

bool decNextByte(RawDec& r, uint8_t& out) {
  if (r.pi < r.pn) {
    out = r.pend[r.pi++];
    return true;
  }
  if (r.i >= r.n) return false;
  uint8_t c = r.s[r.i++];
  if (c != '\\') {
    out = c;
    return true;
  }
  if (r.i >= r.n) return false;
  uint8_t esc = r.s[r.i++];
  switch (esc) {
    case '"': out = '"'; return true;
    case '\\': out = '\\'; return true;
    case '/': out = '/'; return true;
    case 'b': out = 0x08; return true;
    case 'f': out = 0x0C; return true;
    case 'n': out = 0x0A; return true;
    case 'r': out = 0x0D; return true;
    case 't': out = 0x09; return true;
    case 'u': {
      uint32_t u = 0;
      for (int k = 0; k < 4 && r.i < r.n; ++k) u = (u << 4) | (uint32_t)hexVal(r.s[r.i++]);
      uint32_t cp = u;
      if (u >= 0xD800u && u <= 0xDBFFu && r.i + 6 <= r.n) {
        size_t p2 = r.i + 2;
        uint32_t lo = 0;
        for (int k = 0; k < 4; ++k) lo = (lo << 4) | (uint32_t)hexVal(r.s[p2 + (size_t)k]);
        if (lo >= 0xDC00u && lo <= 0xDFFFu) {
          r.i += 6;
          cp = 0x10000u + ((u - 0xD800u) << 10) + (lo - 0xDC00u);
        }
      }
      int cnt = 0;
      emitUtf8(cp, r.pend, cnt);
      r.pn = (uint8_t)cnt;
      r.pi = 1;
      out = r.pend[0];
      return true;
    }
    default:
      return false;
  }
}

bool rawSlicesEq(const uint8_t* a, size_t an, const uint8_t* b, size_t bn) {
  RawDec ra{a, an, 0, {0, 0, 0, 0}, 0, 0};
  RawDec rb{b, bn, 0, {0, 0, 0, 0}, 0, 0};
  for (;;) {
    uint8_t x = 0, y = 0;
    bool hx = decNextByte(ra, x);
    bool hy = decNextByte(rb, y);
    if (hx != hy) return false;
    if (!hx) return true;
    if (x != y) return false;
  }
}

// 跳过非字符串简单 token 或数字的结束位置（语法已在 init 校验）。
bool skipNumberLike(const uint8_t* d, size_t n, size_t& pos) {
  while (pos < n) {
    uint8_t c = d[pos];
    if (isWs(c) || c == ',' || c == '}' || c == ']') break;
    ++pos;
  }
  return true;
}

bool skipRawString(const uint8_t* d, size_t n, size_t& pos) {
  if (pos >= n || d[pos] != '"') return false;
  ++pos;
  while (pos < n) {
    uint8_t c = d[pos++];
    if (c == '"') return true;
    if (c == '\\') {
      if (pos >= n) return false;
      ++pos;
    }
  }
  return false;
}

bool skipRec(const uint8_t* d, size_t n, size_t& pos, uint8_t depth) {
  if (depth > ACT_JSON_MAX_DEPTH) return false;
  skipWs(d, n, pos);
  if (pos >= n) return false;
  uint8_t c = d[pos];
  if (c == '"') return skipRawString(d, n, pos);
  if (c == '{') {
    ++pos;
    skipWs(d, n, pos);
    if (pos < n && d[pos] == '}') { ++pos; return true; }
    for (;;) {
      skipWs(d, n, pos);
      if (!skipRawString(d, n, pos)) return false;
      skipWs(d, n, pos);
      if (pos >= n || d[pos] != ':') return false;
      ++pos;
      if (!skipRec(d, n, pos, (uint8_t)(depth + 1u))) return false;
      skipWs(d, n, pos);
      if (pos < n && d[pos] == ',') { ++pos; continue; }
      if (pos < n && d[pos] == '}') { ++pos; return true; }
      return false;
    }
  }
  if (c == '[') {
    ++pos;
    skipWs(d, n, pos);
    if (pos < n && d[pos] == ']') { ++pos; return true; }
    for (;;) {
      if (!skipRec(d, n, pos, (uint8_t)(depth + 1u))) return false;
      skipWs(d, n, pos);
      if (pos < n && d[pos] == ',') { ++pos; continue; }
      if (pos < n && d[pos] == ']') { ++pos; return true; }
      return false;
    }
  }
  size_t start = pos;
  skipNumberLike(d, n, pos);
  return pos > start;
}

bool parseVal(actjson::Parser& p, size_t& pos, uint8_t depth) {
  if (depth > ACT_JSON_MAX_DEPTH) {
    setJErr(p, ACT_META_ERR_JSON_DEPTH);
    return false;
  }
  const uint8_t* d = p.in.p;
  size_t n = p.in.n;
  skipWs(d, n, pos);
  if (pos >= n) {
    setJErr(p, ACT_META_ERR_JSON_SYNTAX);
    return false;
  }
  uint8_t c = d[pos];
  if (c == '"') {
    uint32_t h = 0;
    uint16_t dl = 0;
    return validateString(p, pos, h, dl);
  }
  if (c == '{') {
    if (depth >= ACT_JSON_MAX_DEPTH) {
      setJErr(p, ACT_META_ERR_JSON_DEPTH);
      return false;
    }
    uint16_t base = p.keyCount;
    p.stackBase[depth - 1] = base;
    ++pos;
    skipWs(d, n, pos);
    if (pos < n && d[pos] == '}') {
      ++pos;
      p.keyCount = base;
      return true;
    }
    for (;;) {
      skipWs(d, n, pos);
      size_t kStart = pos;
      if (kStart >= n || d[kStart] != '"') {
        setJErr(p, ACT_META_ERR_JSON_SYNTAX);
        return false;
      }
      uint32_t kh = 0;
      uint16_t kdl = 0;
      if (!validateString(p, pos, kh, kdl)) return false;
      size_t rawStart = kStart + 1u;
      size_t rawEnd = pos - 1u;
      uint32_t rawLen = (uint32_t)(rawEnd - rawStart);
      // kh 是解码后字节流的哈希；哈希相同再对原始片段做逐字节解码精确比对。
      for (uint16_t i = base; i < p.keyCount; ++i) {
        const actjson::KeyRef& kr = p.seen[i];
        if (kr.hash == kh &&
            rawSlicesEq(d + rawStart, rawLen, d + kr.off, kr.rawLen)) {
          setJErr(p, ACT_META_ERR_JSON_DUP_KEY);
          return false;
        }
      }
      if (p.keyCount >= ACT_JSON_MAX_ACTIVE_KEYS) {
        setJErr(p, ACT_META_ERR_JSON_DEPTH);
        return false;
      }
      p.seen[p.keyCount].off = (uint32_t)rawStart;
      p.seen[p.keyCount].rawLen = rawLen;
      p.seen[p.keyCount].hash = kh;
      ++p.keyCount;
      skipWs(d, n, pos);
      if (pos >= n || d[pos] != ':') {
        setJErr(p, ACT_META_ERR_JSON_SYNTAX);
        return false;
      }
      ++pos;
      if (!parseVal(p, pos, (uint8_t)(depth + 1u))) return false;
      skipWs(d, n, pos);
      if (pos < n && d[pos] == ',') { ++pos; continue; }
      if (pos < n && d[pos] == '}') {
        ++pos;
        p.keyCount = base;
        return true;
      }
      setJErr(p, ACT_META_ERR_JSON_SYNTAX);
      return false;
    }
  }
  if (c == '[') {
    ++pos;
    skipWs(d, n, pos);
    if (pos < n && d[pos] == ']') { ++pos; return true; }
    for (;;) {
      if (!parseVal(p, pos, (uint8_t)(depth + 1u))) return false;
      skipWs(d, n, pos);
      if (pos < n && d[pos] == ',') { ++pos; continue; }
      if (pos < n && d[pos] == ']') { ++pos; return true; }
      setJErr(p, ACT_META_ERR_JSON_SYNTAX);
      return false;
    }
  }
  if (c == 't') {
    if (n - pos < 4 || d[pos + 1] != 'r' || d[pos + 2] != 'u' || d[pos + 3] != 'e') goto bad_syntax;
    pos += 4;
    return true;
  }
  if (c == 'f') {
    if (n - pos < 5 || d[pos + 1] != 'a' || d[pos + 2] != 'l' || d[pos + 3] != 's' || d[pos + 4] != 'e') goto bad_syntax;
    pos += 5;
    return true;
  }
  if (c == 'n') {
    if (n - pos < 4 || d[pos + 1] != 'u' || d[pos + 2] != 'l' || d[pos + 3] != 'l') goto bad_syntax;
    pos += 4;
    return true;
  }
  if (c == '-' || (c >= '0' && c <= '9')) {
    if (d[pos] == '-') {
      ++pos;
      if (pos >= n) goto bad_syntax;
    }
    if (d[pos] == '0') {
      ++pos;
      if (pos < n && d[pos] >= '0' && d[pos] <= '9') goto bad_syntax;
    } else if (d[pos] >= '1' && d[pos] <= '9') {
      while (pos < n && d[pos] >= '0' && d[pos] <= '9') ++pos;
    } else {
      goto bad_syntax;
    }
    if (pos < n && d[pos] == '.') {
      ++pos;
      if (pos >= n || d[pos] < '0' || d[pos] > '9') goto bad_syntax;
      while (pos < n && d[pos] >= '0' && d[pos] <= '9') ++pos;
    }
    if (pos < n && (d[pos] == 'e' || d[pos] == 'E')) {
      ++pos;
      if (pos < n && (d[pos] == '+' || d[pos] == '-')) ++pos;
      if (pos >= n || d[pos] < '0' || d[pos] > '9') goto bad_syntax;
      while (pos < n && d[pos] >= '0' && d[pos] <= '9') ++pos;
    }
    return true;
  }
bad_syntax:
  setJErr(p, ACT_META_ERR_JSON_SYNTAX);
  return false;
}

bool parseStrictInt(const uint8_t* d, size_t n, size_t& pos, int64_t& out) {
  size_t cur = pos;
  skipWs(d, n, cur);
  if (cur >= n) return false;
  size_t p2 = cur;
  bool neg = false;
  if (d[p2] == '-') { neg = true; ++p2; }
  if (p2 >= n) return false;
  if (d[p2] == '0') {
    ++p2;
    if (p2 < n && d[p2] >= '0' && d[p2] <= '9') return false;
  } else if (d[p2] >= '1' && d[p2] <= '9') {
    while (p2 < n && d[p2] >= '0' && d[p2] <= '9') ++p2;
  } else {
    return false;
  }
  size_t digitEnd = p2;
  size_t after = p2;
  skipWs(d, n, after);
  if (after < n && d[after] != ',' && d[after] != '}' && d[after] != ']') return false;

  // 纯比较做溢出保护，避免 64 位除法在 Xtensa 生成额外指令。
  size_t i = cur + (neg ? 1u : 0u);
  uint64_t acc = 0;
  while (i < digitEnd) {
    uint32_t digit = (uint32_t)(d[i] - '0');
    if (acc > 922337203685477580ULL ||
        (acc == 922337203685477580ULL && digit > (neg ? 8u : 7u))) {
      return false;
    }
    uint32_t lo = (uint32_t)acc;
    uint32_t hi = (uint32_t)(acc >> 32);
    uint32_t a3 = lo << 3;
    uint32_t b1 = lo << 1;
    uint32_t sum1 = a3 + b1;
    bool carry1 = sum1 < a3;
    uint32_t sum2 = sum1 + digit;
    bool carry2 = sum2 < sum1;
    uint32_t newLo = sum2;
    uint32_t newHi = hi * 10u + (uint32_t)((carry1 || carry2) ? 1u : 0u);
    acc = ((uint64_t)newHi << 32) | (uint64_t)newLo;
    ++i;
  }
  if (neg) {
    if (acc == 9223372036854775808ULL) out = (-9223372036854775807LL - 1LL);
    else out = -(int64_t)acc;
  } else {
    out = (int64_t)acc;
  }
  pos = after;
  return true;
}

struct SecInfo {
  uint32_t name, type, flags, addr, off, size;
};

bool readFull(const ActByteReader& r, uint32_t off, uint8_t* dst, uint32_t len) {
  if (off > r.size || len > r.size - off) return false;
  if (len == 0) return true;
  if (!r.readAt || !dst) return false;
  return r.readAt(r.ctx, off, dst, len);
}

bool readSec(const ActByteReader& r, uint32_t shoff, uint16_t idx, SecInfo& s) {
  uint8_t b[40];
  uint32_t delta = (uint32_t)idx * 40u;
  uint32_t off = shoff + delta;
  if (off < shoff) return false;
  if (!readFull(r, off, b, 40)) return false;
  s.name = rd32le(b + 0);
  s.type = rd32le(b + 4);
  s.flags = rd32le(b + 8);
  s.addr = rd32le(b + 12);
  s.off = rd32le(b + 16);
  s.size = rd32le(b + 20);
  return true;
}

bool secNameEq(const ActByteReader& r, uint32_t strOff, uint32_t strSize,
               uint32_t shName, bool& isMeta, bool& isIcon) {
  isMeta = false;
  isIcon = false;
  if (shName >= strSize) return false;
  uint8_t buf[32];
  uint32_t done = 0;
  uint8_t head[10] = {0};
  bool found = false;
  while (done < strSize - shName) {
    uint32_t rem = strSize - shName - done;
    uint32_t want = rem < 32u ? rem : 32u;
    if (!readFull(r, strOff + shName + done, buf, want)) return false;
    for (uint32_t k = 0; k < want; ++k) {
      uint8_t ch = buf[k];
      if (done + k < 10u) head[done + k] = ch;
      if (ch == 0) {
        found = true;
        break;
      }
    }
    if (found) break;
    done += want;
  }
  if (!found) return false;
  isMeta = head[0] == '.' && head[9] == 0 && bytesEqLit(head, 9, ".act.meta");
  isIcon = head[0] == '.' && head[9] == 0 && bytesEqLit(head, 9, ".act.icon");
  return true;
}

bool checkTargetSec(const ActByteReader& r, const SecInfo& s, bool isMeta,
                    const uint32_t* loadOff, const uint32_t* loadSz, uint32_t loadN,
                    ActMetaErr& err) {
  if (s.type != 1u) { err = ACT_META_ERR_SECTION_TYPE; return false; }
  if (s.flags & 0x2u) { err = ACT_META_ERR_SECTION_ALLOC; return false; }
  if (s.addr != 0u) { err = ACT_META_ERR_SECTION_ADDR; return false; }
  if (s.off > r.size || s.size > r.size - s.off) {
    err = ACT_META_ERR_SECTION_BOUNDS;
    return false;
  }
  for (uint32_t i = 0; i < loadN; ++i) {
    uint32_t so = s.off, ss = s.size, lo = loadOff[i], ls = loadSz[i];
    if (so + ss > lo && lo + ls > so) {
      err = ACT_META_ERR_SECTION_IN_LOAD;
      return false;
    }
  }
  if (isMeta) {
    if (s.size < 2u || s.size > ACT_META_MAX_BYTES) {
      err = ACT_META_ERR_SECTION_SIZE;
      return false;
    }
  } else if (s.size != ACT_ICON_BYTES) {
    err = ACT_META_ERR_SECTION_SIZE;
    return false;
  }
  return true;
}

bool noBadCtrl(const char* s, size_t n, bool allowLf) {
  for (size_t i = 0; i < n; ++i) {
    uint8_t c = (uint8_t)s[i];
    if (c == 0x7F || (c < 0x20u && !(allowLf && c == 0x0A))) return false;
  }
  return true;
}

bool readFieldStr(actjson::Parser& p, size_t valuePos, char* dst, size_t cap,
                  ActMetaErr badType, ActMetaErr badField, ActMetaErr& err) {
  size_t pos = valuePos;
  size_t outLen = 0;
  bool isStr = false;
  bool ok = actjson::readString(p, pos, dst, cap, outLen, &isStr);
  if (!isStr) { err = badType; return false; }
  if (!ok) { err = badField; return false; }
  for (size_t i = 0; i < outLen; ++i) {
    if (dst[i] == '\0') { err = badField; return false; }
  }
  return true;
}

bool parseMetaJson(const uint8_t* data, size_t len, ActPkgMeta& out, ActMetaErr& err) {
  actjson::Parser p;
  if (!actjson::init(p, data, len)) {
    err = (ActMetaErr)p.err;
    if (err == ACT_META_ERR_OK) err = ACT_META_ERR_JSON_SYNTAX;
    return false;
  }
  ActPkgMeta tmp;
  memset(&tmp, 0, sizeof(tmp));
  uint32_t reqMask = 0;
  for (;;) {
    bool has = false;
    actjson::Slice key;
    size_t valuePos = 0;
    if (!actjson::nextMember(p, has, key, valuePos)) {
      err = ACT_META_ERR_JSON_SYNTAX;
      return false;
    }
    if (!has) break;
    if (actjson::keyEquals(p, key, "format_version")) {
      int64_t v = 0;
      size_t pos = valuePos;
      if (!actjson::readInt(p, pos, v)) { err = ACT_META_ERR_FIELD_TYPE; return false; }
      if (v != 1) { err = ACT_META_ERR_FORMAT_VERSION; return false; }
      reqMask |= 1u;
    } else if (actjson::keyEquals(p, key, "id")) {
      if (!readFieldStr(p, valuePos, tmp.id, sizeof(tmp.id), ACT_META_ERR_FIELD_TYPE, ACT_META_ERR_ID, err)) return false;
      if (!actMetaIdValid(tmp.id)) { err = ACT_META_ERR_ID; return false; }
      reqMask |= 2u;
    } else if (actjson::keyEquals(p, key, "name")) {
      if (!readFieldStr(p, valuePos, tmp.name, sizeof(tmp.name), ACT_META_ERR_FIELD_TYPE, ACT_META_ERR_NAME, err)) return false;
      size_t nl = boundedLen(tmp.name, sizeof(tmp.name));
      if (nl < 1 || nl > ACT_NAME_MAX || !noBadCtrl(tmp.name, nl, false)) { err = ACT_META_ERR_NAME; return false; }
      reqMask |= 4u;
    } else if (actjson::keyEquals(p, key, "version")) {
      if (!readFieldStr(p, valuePos, tmp.version, sizeof(tmp.version), ACT_META_ERR_FIELD_TYPE, ACT_META_ERR_VERSION, err)) return false;
      if (!actMetaVersionValid(tmp.version)) { err = ACT_META_ERR_VERSION; return false; }
      reqMask |= 8u;
    } else if (actjson::keyEquals(p, key, "author")) {
      if (!readFieldStr(p, valuePos, tmp.author, sizeof(tmp.author), ACT_META_ERR_FIELD_TYPE, ACT_META_ERR_AUTHOR, err)) return false;
      size_t al = boundedLen(tmp.author, sizeof(tmp.author));
      if (al > ACT_AUTHOR_MAX || !noBadCtrl(tmp.author, al, false)) { err = ACT_META_ERR_AUTHOR; return false; }
    } else if (actjson::keyEquals(p, key, "description")) {
      if (!readFieldStr(p, valuePos, tmp.description, sizeof(tmp.description), ACT_META_ERR_FIELD_TYPE, ACT_META_ERR_DESCRIPTION, err)) return false;
      size_t dl = boundedLen(tmp.description, sizeof(tmp.description));
      if (dl > ACT_DESC_MAX || !noBadCtrl(tmp.description, dl, true)) { err = ACT_META_ERR_DESCRIPTION; return false; }
    } else if (actjson::keyEquals(p, key, "entry")) {
      char eb[32];
      if (!readFieldStr(p, valuePos, eb, sizeof(eb), ACT_META_ERR_FIELD_TYPE, ACT_META_ERR_ENTRY, err)) return false;
      if (!litEq(eb, "act_module_entry")) { err = ACT_META_ERR_ENTRY; return false; }
    } else if (actjson::keyEquals(p, key, "abi")) {
      int64_t v = 0;
      size_t pos = valuePos;
      if (!actjson::readInt(p, pos, v)) { err = ACT_META_ERR_FIELD_TYPE; return false; }
      /* ABI v2 起接受 1..ACT_MODULE_API_VERSION：v1 存量模块仍可安装，
       * 0 与超过当前版本的 abi 一律拒绝。 */
      if (v < 1 || v > (int64_t)ACT_MODULE_API_VERSION) { err = ACT_META_ERR_ABI; return false; }
      reqMask |= 16u;
    } else if (actjson::keyEquals(p, key, "icon")) {
      char ib[32];
      if (!readFieldStr(p, valuePos, ib, sizeof(ib), ACT_META_ERR_FIELD_TYPE, ACT_META_ERR_ICON_FIELD, err)) return false;
      if (!litEq(ib, "inline:.act.icon")) { err = ACT_META_ERR_ICON_FIELD; return false; }
    } else {
      size_t vp = valuePos;
      if (!actjson::skipValue(p, vp)) {
        err = ACT_META_ERR_JSON_SYNTAX;
        return false;
      }
    }
  }
  if (!actjson::nextTopObjectEnd(p)) {
    err = ACT_META_ERR_JSON_TRAILING;
    return false;
  }
  if ((reqMask & 31u) != 31u) {
    err = ACT_META_ERR_FIELD_MISSING;
    return false;
  }
  memcpy(&out, &tmp, sizeof(tmp));
  err = ACT_META_ERR_OK;
  return true;
}

struct MemReaderCtx {
  const uint8_t* p;
  uint32_t n;
};

bool memReadAt(void* ctx, uint32_t off, uint8_t* dst, uint32_t len) {
  MemReaderCtx* m = static_cast<MemReaderCtx*>(ctx);
  if (!m || off > m->n || len > m->n - off) return false;
  if (len > 0) memcpy(dst, m->p + off, len);
  return true;
}

}  // namespace

namespace actjson {

bool init(Parser& p, const uint8_t* data, size_t len) {
  memset(&p, 0, sizeof(p));
  p.in.p = data;
  p.in.n = (uint32_t)len;
  p.err = ACT_META_ERR_OK;
  if (!data || len == 0 || len > 0xFFFFFFFFu) {
    p.err = ACT_META_ERR_ARG;
    return false;
  }
  if (len >= 3 && data[0] == 0xEF && data[1] == 0xBB && data[2] == 0xBF) {
    p.err = ACT_META_ERR_BOM;
    return false;
  }
  for (size_t i = 0; i < len; ++i) {
    if (data[i] == 0) {
      p.err = ACT_META_ERR_NUL;
      return false;
    }
  }
  size_t pos = 0;
  skipWs(data, len, pos);
  if (pos >= len || data[pos] != '{') {
    p.err = ACT_META_ERR_JSON_SYNTAX;
    return false;
  }
  p.rootPos = pos;
  if (!parseVal(p, pos, 1u)) {
    if (p.err == ACT_META_ERR_OK) p.err = ACT_META_ERR_JSON_SYNTAX;
    return false;
  }
  size_t end = pos;
  skipWs(data, len, end);
  if (end != len) {
    p.err = ACT_META_ERR_JSON_TRAILING;
    return false;
  }
  p.keyCount = 0;
  p.objPos = p.rootPos + 1u;
  p.err = ACT_META_ERR_OK;
  return true;
}

bool nextTopObjectEnd(Parser& p) {
  if (!p.in.p || p.err != ACT_META_ERR_OK) return false;
  size_t end = p.objPos;
  skipWs(p.in.p, p.in.n, end);
  // objPos 在全部成员消费后应停在结束大括号之前或之后。
  if (end < p.in.n && p.in.p[end] == '}') ++end;
  skipWs(p.in.p, p.in.n, end);
  if (end != p.in.n) {
    // 顶层还有未消费的成员也视为调用方未读完整；语法与尾垃圾在 init 已校验。
    return true;
  }
  return true;
}

bool nextMemberAt(Parser& p, size_t& pos, bool& hasMember,
                  Slice& keyOut, size_t& valuePosOut) {
  hasMember = false;
  keyOut.p = nullptr;
  keyOut.n = 0;
  valuePosOut = 0;
  if (!p.in.p || p.err != ACT_META_ERR_OK) return false;
  const uint8_t* d = p.in.p;
  size_t n = p.in.n;
  skipWs(d, n, pos);
  if (pos >= n) return false;
  if (d[pos] == '}') {
    ++pos;
    return true;
  }
  if (d[pos] == ',') {
    ++pos;
    skipWs(d, n, pos);
  }
  if (pos >= n || d[pos] != '"') return false;
  ++pos;
  size_t start = pos;
  while (pos < n && d[pos] != '"') {
    if (d[pos] == '\\') {
      ++pos;
      if (pos >= n) return false;
    }
    ++pos;
  }
  if (pos >= n) return false;
  keyOut.p = d + start;
  keyOut.n = (uint32_t)(pos - start);
  ++pos;
  skipWs(d, n, pos);
  if (pos >= n || d[pos] != ':') return false;
  ++pos;
  skipWs(d, n, pos);
  valuePosOut = pos;
  size_t vend = pos;
  if (!skipValue(p, vend)) return false;
  pos = vend;
  hasMember = true;
  return true;
}

bool nextMember(Parser& p, bool& hasMember, Slice& keyOut, size_t& valuePosOut) {
  return nextMemberAt(p, p.objPos, hasMember, keyOut, valuePosOut);
}

bool beginObject(Parser& p, size_t& pos) {
  if (!p.in.p || p.err != ACT_META_ERR_OK) return false;
  skipWs(p.in.p, p.in.n, pos);
  if (pos >= p.in.n || p.in.p[pos] != '{') return false;
  ++pos;
  return true;
}

bool beginArray(Parser& p, size_t& pos) {
  if (!p.in.p || p.err != ACT_META_ERR_OK) return false;
  skipWs(p.in.p, p.in.n, pos);
  if (pos >= p.in.n || p.in.p[pos] != '[') return false;
  ++pos;
  return true;
}

bool nextArrayItem(Parser& p, size_t& pos, bool& hasItem, size_t& valuePosOut) {
  hasItem = false;
  valuePosOut = 0;
  if (!p.in.p || p.err != ACT_META_ERR_OK) return false;
  const uint8_t* d = p.in.p;
  size_t n = p.in.n;
  skipWs(d, n, pos);
  if (pos >= n) return false;
  if (d[pos] == ']') { ++pos; return true; }
  if (d[pos] == ',') {
    ++pos;
    skipWs(d, n, pos);
  }
  valuePosOut = pos;
  size_t vend = pos;
  if (!skipValue(p, vend)) return false;
  pos = vend;
  hasItem = true;
  return true;
}

bool keyEquals(Parser& p, const Slice& rawKey, const char* literal) {
  (void)p;
  if (!rawKey.p || !literal) return false;
  RawDec rd{rawKey.p, rawKey.n, 0, {0, 0, 0, 0}, 0, 0};
  size_t i = 0;
  for (;;) {
    uint8_t b = 0;
    bool hb = decNextByte(rd, b);
    uint8_t lc = (uint8_t)literal[i];
    if (!hb) return lc == 0;
    if (lc == 0 || b != lc) return false;
    ++i;
  }
}

bool readString(Parser& p, size_t& pos, char* out, size_t cap, size_t& outLen, bool* isString) {
  outLen = 0;
  if (isString) *isString = false;
  if (out && cap > 0) out[0] = '\0';
  if (!p.in.p || !out || cap == 0) return false;
  size_t cur = pos;
  skipWs(p.in.p, p.in.n, cur);
  if (cur >= p.in.n || p.in.p[cur] != '"') return false;
  if (isString) *isString = true;
  ++cur;
  size_t start = cur;
  while (cur < p.in.n && p.in.p[cur] != '"') {
    if (p.in.p[cur] == '\\') ++cur;
    ++cur;
  }
  if (cur >= p.in.n) return false;
  RawDec rd{p.in.p + start, cur - start, 0, {0, 0, 0, 0}, 0, 0};
  size_t total = 0;
  uint8_t b = 0;
  while (decNextByte(rd, b)) {
    if (total + 1u < cap) out[total] = (char)b;
    ++total;
  }
  size_t written = total < cap - 1u ? total : cap - 1u;
  out[written] = '\0';
  outLen = total;
  pos = cur + 1u;
  return total + 1u <= cap;
}

bool readInt(Parser& p, size_t& pos, int64_t& out) {
  if (!p.in.p) return false;
  size_t cur = pos;
  bool ok = parseStrictInt(p.in.p, p.in.n, cur, out);
  if (ok) pos = cur;
  return ok;
}

bool skipValue(Parser& p, size_t& pos) {
  if (!p.in.p || p.err != ACT_META_ERR_OK) return false;
  size_t cur = pos;
  bool ok = skipRec(p.in.p, p.in.n, cur, 1u);
  if (ok) {
    skipWs(p.in.p, p.in.n, cur);
    pos = cur;
  }
  return ok;
}

}  // namespace actjson

bool actMetaIdValid(const char* id) {
  if (!id) return false;
  size_t n = 0;
  while (id[n]) ++n;
  if (n < 2 || n > ACT_ID_MAX) return false;
  for (size_t i = 0; i < n; ++i) {
    char c = id[i];
    if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_')) return false;
  }
  return true;
}

bool actMetaVersionValid(const char* version) {
  if (!version) return false;
  size_t n = 0;
  while (version[n]) ++n;
  if (n < 1 || n > ACT_VERSION_MAX) return false;
  for (size_t i = 0; i < n; ++i) {
    char c = version[i];
    if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
          (c >= '0' && c <= '9') || c == '.' || c == '+' || c == '-')) return false;
  }
  return true;
}

const char* actMetaErrText(ActMetaErr e) {
  switch (e) {
    case ACT_META_ERR_OK: return "";
    case ACT_META_ERR_SECTION_BOUNDS:
    case ACT_META_ERR_ELF_HDR:
    case ACT_META_ERR_MACHINE:
    case ACT_META_ERR_PHDR_BOUNDS: return "ELF 头或节表不合法";
    case ACT_META_ERR_SHSTR: return "节名字符串表不合法";
    case ACT_META_ERR_DUP_SECTION: return "内嵌节重复";
    case ACT_META_ERR_SECTION_TYPE:
    case ACT_META_ERR_SECTION_ALLOC:
    case ACT_META_ERR_SECTION_ADDR:
    case ACT_META_ERR_SECTION_IN_LOAD:
    case ACT_META_ERR_SECTION_SIZE: return "内嵌节属性或大小不符";
    case ACT_META_ERR_BOM:
    case ACT_META_ERR_NUL:
    case ACT_META_ERR_UTF8: return "元数据编码不合法";
    case ACT_META_ERR_JSON_SYNTAX:
    case ACT_META_ERR_JSON_DEPTH:
    case ACT_META_ERR_JSON_DUP_KEY:
    case ACT_META_ERR_JSON_TRAILING: return "元数据 JSON 不合法";
    case ACT_META_ERR_ABI: return "模块 ABI 不兼容";
    case ACT_META_ERR_ENTRY: return "入口符号不符";
    case ACT_META_ERR_ICON_FIELD: return "图标字段不支持";
    case ACT_META_ERR_ID: return "包 id 不合法";
    case ACT_META_ERR_NAME: return "名称不合法";
    case ACT_META_ERR_VERSION: return "版本号不合法";
    case ACT_META_ERR_AUTHOR: return "作者字段不合法";
    case ACT_META_ERR_DESCRIPTION: return "描述字段不合法";
    default: return "元数据字段缺失或类型错误";
  }
}

ActMetaStatus actMetaParseReader(const ActByteReader& r,
                                 ActPkgMeta& outMeta, uint8_t iconOut[ACT_ICON_BYTES],
                                 uint32_t& flagsOut, ActMetaErr& err) {
  memset(&outMeta, 0, sizeof(outMeta));
  if (iconOut) memset(iconOut, 0, ACT_ICON_BYTES);
  flagsOut = 0;
  err = ACT_META_ERR_OK;
  if (!iconOut || !r.readAt || r.size < 52u) {
    err = r.size < 52u ? ACT_META_ERR_ELF_HDR : ACT_META_ERR_ARG;
    return ACT_META_INVALID;
  }
  uint8_t eh[52];
  if (!readFull(r, 0, eh, 52)) { err = ACT_META_ERR_ELF_HDR; return ACT_META_INVALID; }
  if (eh[0] != 0x7F || eh[1] != 'E' || eh[2] != 'L' || eh[3] != 'F' ||
      eh[4] != 1u || eh[5] != 1u || rd32le(eh + 20) != 1u) {
    err = ACT_META_ERR_ELF_HDR;
    return ACT_META_INVALID;
  }
  if (rd16le(eh + 18) != 94u) {
    err = ACT_META_ERR_MACHINE;
    return ACT_META_INVALID;
  }
  uint32_t phoff = rd32le(eh + 28);
  uint32_t shoff = rd32le(eh + 32);
  uint16_t phentsize = rd16le(eh + 42);
  uint16_t phnum = rd16le(eh + 44);
  uint16_t shentsize = rd16le(eh + 46);
  uint16_t shnum = rd16le(eh + 48);
  uint16_t shstrndx = rd16le(eh + 50);
  if (shnum == 0 || shnum > ACT_SHNUM_MAX || shentsize != 40 || shstrndx >= shnum ||
      shoff > r.size || (uint32_t)shnum * 40u > r.size - shoff) {
    err = ACT_META_ERR_SECTION_BOUNDS;
    return ACT_META_INVALID;
  }
  uint32_t loadOff[64];
  uint32_t loadSz[64];
  uint32_t loadN = 0;
  if (phnum > 0) {
    if (phentsize != 32 || phnum > 64 || phoff > r.size ||
        (uint32_t)phnum * 32u > r.size - phoff) {
      err = ACT_META_ERR_PHDR_BOUNDS;
      return ACT_META_INVALID;
    }
    for (uint32_t i = 0; i < phnum; ++i) {
      uint8_t ph[32];
      if (!readFull(r, phoff + i * 32u, ph, 32)) {
        err = ACT_META_ERR_PHDR_BOUNDS;
        return ACT_META_INVALID;
      }
      if (rd32le(ph + 0) == 1u) {
        uint32_t po = rd32le(ph + 4);
        uint32_t pf = rd32le(ph + 16);
        // PT_LOAD 文件区间越界或超出重叠检查容量：视为损坏数据，
        // 拒绝解析而不是静默跳过（否则该段会绕过内嵌节重叠检查）。
        if (pf > 0 && (po > r.size || pf > r.size - po || loadN >= 64u)) {
          err = ACT_META_ERR_PHDR_BOUNDS;
          return ACT_META_INVALID;
        }
        if (pf > 0) {
          loadOff[loadN] = po;
          loadSz[loadN] = pf;
          ++loadN;
        }
      }
    }
  }
  SecInfo strSec;
  if (shstrndx == 0 || !readSec(r, shoff, shstrndx, strSec) ||
      strSec.size == 0 || strSec.off > r.size || strSec.size > r.size - strSec.off) {
    err = ACT_META_ERR_SHSTR;
    return ACT_META_INVALID;
  }
  uint8_t lastByte = 0;
  if (!readFull(r, strSec.off + strSec.size - 1u, &lastByte, 1) || lastByte != 0) {
    err = ACT_META_ERR_SHSTR;
    return ACT_META_INVALID;
  }

  SecInfo metaSec, iconSec;
  memset(&metaSec, 0, sizeof(metaSec));
  memset(&iconSec, 0, sizeof(iconSec));
  uint32_t metaCount = 0, iconCount = 0;
  for (uint32_t i = 0; i < shnum; ++i) {
    SecInfo s;
    if (!readSec(r, shoff, (uint16_t)i, s)) {
      err = ACT_META_ERR_SECTION_BOUNDS;
      return ACT_META_INVALID;
    }
    bool im = false, ii = false;
    if (!secNameEq(r, strSec.off, strSec.size, s.name, im, ii)) {
      err = ACT_META_ERR_SHSTR;
      return ACT_META_INVALID;
    }
    if (im) { metaSec = s; ++metaCount; }
    if (ii) { iconSec = s; ++iconCount; }
  }
  if (metaCount > 1 || iconCount > 1) {
    err = ACT_META_ERR_DUP_SECTION;
    return ACT_META_INVALID;
  }
  if (metaCount == 0 && iconCount == 0) return ACT_META_NO_EMBED;

  if (metaCount > 0 && !checkTargetSec(r, metaSec, true, loadOff, loadSz, loadN, err)) {
    return ACT_META_INVALID;
  }
  if (iconCount > 0 && !checkTargetSec(r, iconSec, false, loadOff, loadSz, loadN, err)) {
    return ACT_META_INVALID;
  }

  ActPkgMeta tmpMeta;
  memset(&tmpMeta, 0, sizeof(tmpMeta));
  uint8_t tmpIcon[ACT_ICON_BYTES];
  memset(tmpIcon, 0, sizeof(tmpIcon));
  if (metaCount > 0) {
    uint8_t metaBuf[ACT_META_MAX_BYTES];
    if (!readFull(r, metaSec.off, metaBuf, metaSec.size) ||
        !parseMetaJson(metaBuf, metaSec.size, tmpMeta, err)) {
      if (err == ACT_META_ERR_OK) err = ACT_META_ERR_JSON_SYNTAX;
      return ACT_META_INVALID;
    }
  }
  if (iconCount > 0) {
    if (!readFull(r, iconSec.off, tmpIcon, ACT_ICON_BYTES)) {
      err = ACT_META_ERR_SECTION_BOUNDS;
      return ACT_META_INVALID;
    }
  }
  if (metaCount > 0) {
    memcpy(&outMeta, &tmpMeta, sizeof(outMeta));
    flagsOut |= ACT_META_FLAG_HAS_META;
  }
  if (iconCount > 0) {
    memcpy(iconOut, tmpIcon, ACT_ICON_BYTES);
    flagsOut |= ACT_META_FLAG_HAS_ICON;
  }
  err = ACT_META_ERR_OK;
  if (metaCount > 0 && iconCount > 0) return ACT_META_OK;
  if (metaCount > 0) return ACT_META_META_ONLY;
  return ACT_META_ICON_ONLY;
}

ActMetaStatus actMetaParse(const uint8_t* buf, size_t len,
                           ActPkgMeta& outMeta, uint8_t iconOut[ACT_ICON_BYTES],
                           uint32_t& flagsOut, ActMetaErr& err) {
  MemReaderCtx ctx{buf, (uint32_t)len};
  ActByteReader r{&ctx, (uint32_t)len, memReadAt};
  if (!buf || len > 0xFFFFFFFFu) {
    memset(&outMeta, 0, sizeof(outMeta));
    if (iconOut) memset(iconOut, 0, ACT_ICON_BYTES);
    flagsOut = 0;
    err = ACT_META_ERR_ARG;
    return ACT_META_INVALID;
  }
  return actMetaParseReader(r, outMeta, iconOut, flagsOut, err);
}
