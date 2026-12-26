#include "cnfont.h"
#include <string.h>

int16_t cnFindGlyph(uint32_t cp) {
  if (cp > 0xFFFF) return -1;
  int lo = 0, hi = (int)kCnCount - 1;
  while (lo <= hi) {
    int mid = (lo + hi) >> 1;
    uint16_t v = kCnCodes[mid];
    if (v == cp) return (int16_t)mid;
    if (v < cp) lo = mid + 1;
    else hi = mid - 1;
  }
  return -1;
}

void cnDrawGlyph(Canvas& c, int16_t idx, int16_t x, int16_t y, uint8_t color, bool small) {
  if (idx < 0 || idx >= (int)kCnCount) return;
  if (small) {
    // 12x12：144 bit = 18 字节，逐 bit 紧凑存储（MSB 在前）
    const uint8_t* p = kCnGlyph12 + (uint32_t)idx * 18;
    for (int ry = 0; ry < 12; ry++) {
      for (int rx = 0; rx < 12; rx++) {
        uint32_t bit = (uint32_t)ry * 12 + rx;
        if (p[bit >> 3] & (0x80 >> (bit & 7))) c.drawPixel(x + rx, y + ry, color);
      }
    }
  } else {
    // 16x16：256 bit = 32 字节，每行 2 字节
    const uint8_t* p = kCnGlyph16 + (uint32_t)idx * 32;
    for (int ry = 0; ry < 16; ry++) {
      uint16_t row = ((uint16_t)p[ry * 2] << 8) | p[ry * 2 + 1];
      if (!row) continue;
      for (int rx = 0; rx < 16; rx++) {
        if (row & (0x8000 >> rx)) c.drawPixel(x + rx, y + ry, color);
      }
    }
  }
}

uint16_t pyFindGroup(const char* syl) {
  if (!syl || !syl[0]) return 0xFFFF;
  int lo = 0, hi = (int)kPyGroupCount - 1;
  while (lo <= hi) {
    int mid = (lo + hi) >> 1;
    const char* ms = kPySyllables + mid * 8;
    int r = strncmp(ms, syl, 7);
    if (r == 0) {
      // 需要精确匹配长度（strncmp 到 NUL 已包含长度语义）
      return (uint16_t)mid;
    }
    if (r < 0) lo = mid + 1;
    else hi = mid - 1;
  }
  return 0xFFFF;
}

int pyCandidateCount(uint16_t grp) {
  if (grp >= kPyGroupCount) return 0;
  return (int)kPyCnt[grp];
}

uint32_t pyCandidateCp(uint16_t grp, int i) {
  if (grp >= kPyGroupCount) return '?';
  int n = (int)kPyCnt[grp];
  if (i < 0 || i >= n) return '?';
  uint16_t idx = kPyChars[(int)kPyOff[grp] + i];
  if (idx >= kCnCount) return '?';
  return kCnCodes[idx];
}

void pyCandidateUtf8(uint16_t grp, int i, char* out) {
  utf8Encode(pyCandidateCp(grp, i), out);
}

int utf8Next(const char* s, uint32_t& cp) {
  if (!s || !s[0]) { cp = 0; return 0; }
  uint8_t c = (uint8_t)s[0];
  if (c < 0x80) { cp = c; return 1; }
  int need = 0;
  if ((c & 0xE0) == 0xC0) { cp = c & 0x1F; need = 1; }
  else if ((c & 0xF0) == 0xE0) { cp = c & 0x0F; need = 2; }
  else if ((c & 0xF8) == 0xF0) { cp = c & 0x07; need = 3; }
  else { cp = '?'; return 1; }
  for (int i = 1; i <= need; i++) {
    uint8_t b = (uint8_t)s[i];
    if ((b & 0xC0) != 0x80) { cp = '?'; return 1; }
    cp = (cp << 6) | (b & 0x3F);
  }
  return need + 1;
}

int utf8Encode(uint32_t cp, char* out) {
  if (cp < 0x80) { out[0] = (char)cp; out[1] = 0; return 1; }
  if (cp < 0x800) {
    out[0] = (char)(0xC0 | (cp >> 6));
    out[1] = (char)(0x80 | (cp & 0x3F));
    out[2] = 0;
    return 2;
  }
  if (cp < 0x10000) {
    out[0] = (char)(0xE0 | (cp >> 12));
    out[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
    out[2] = (char)(0x80 | (cp & 0x3F));
    out[3] = 0;
    return 3;
  }
  out[0] = (char)(0xF0 | (cp >> 18));
  out[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
  out[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
  out[3] = (char)(0x80 | (cp & 0x3F));
  out[4] = 0;
  return 4;
}

int utf8Len(const char* s) {
  int n = 0;
  while (s && *s) {
    uint32_t cp;
    int k = utf8Next(s, cp);
    if (k <= 0) break;
    s += k;
    n++;
  }
  return n;
}

void utf8PopByte(char* s, int& len) {
  if (!s || len <= 0) return;
  len--;
  while (len > 0 && (((uint8_t)s[len]) & 0xC0) == 0x80) len--;
  s[len] = 0;
}
