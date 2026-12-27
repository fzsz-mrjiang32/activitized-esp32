#include "text.h"
#include "cnfont.h"
#include "bmfont.h"

// 字体方案：
//   小字  = Noto Sans Light 13px 点阵 + 12x12 汉字
//   正文  = Noto Sans Light 17px 点阵 + 16x16 汉字
//   强调  = Noto Sans DemiLight 17px 点阵 + 16x16 汉字
//   大号  = Noto Sans DemiLight 25px 点阵 + 16x16 汉字
//   超大  = JetBrains Mono Light 40px（数字/时间，等宽不跳动）
// 所有点阵字都直接写像素，不依赖 Adafruit GFX 字体，测量时不会误画内容。

struct Face {
  const BmFont* bm;
  uint8_t cjkW;
  bool cjkSmall;
  uint8_t lineH;
};

static Face faceOf(TextFont f) {
  switch (f) {
    case TF_SMALL: return {&kFont12, 12, true, 13};
    case TF_BODY:  return {&kFont16, 16, false, 17};
    case TF_MID:
    case TF_BOLD:  return {&kFont16b, 16, false, 17};
    case TF_LARGE: return {&kFont24b, 16, false, 26};
    default:       return {&kFont40, 16, false, 43};
  }
}

static const uint8_t* bmGlyph(const BmFont& f, uint8_t ch, uint8_t& adv) {
  adv = 0;
  if (ch < f.first || ch >= (int)f.first + (int)f.count) return nullptr;
  int idx = ch - f.first;
  adv = f.adv[idx];
  return f.bits + (uint32_t)idx * f.px * f.stride;
}

static void drawGlyph(Canvas& c, const BmFont& bm, const uint8_t* p,
                      int16_t x, int16_t top, uint8_t adv, uint8_t color) {
  for (int ry = 0; ry < bm.px; ry++) {
    const uint8_t* row = p + (uint32_t)ry * bm.stride;
    for (int rx = 0; rx < adv; rx++) {
      if (row[rx >> 3] & (0x80 >> (rx & 7))) c.drawPixel(x + rx, top + ry, color);
    }
  }
}

int16_t txtHeight(TextFont f) { return faceOf(f).lineH; }

int16_t txtCharWidth(Canvas&, uint32_t cp, TextFont f) {
  Face fc = faceOf(f);
  uint8_t adv = 0;
  if (cp < 0x80) {
    bmGlyph(*fc.bm, (uint8_t)cp, adv);
    return adv;
  }
  if (cnFindGlyph(cp) >= 0) return fc.cjkW;
  bmGlyph(*fc.bm, '?', adv);
  return adv;
}

int16_t txtWidth(Canvas& c, const char* s, TextFont f) {
  if (!s) return 0;
  int16_t w = 0;
  while (*s) {
    uint32_t cp;
    int k = utf8Next(s, cp);
    if (k <= 0) break;
    w += txtCharWidth(c, cp, f);
    s += k;
  }
  return w;
}

void txtDraw(Canvas& c, int16_t x, int16_t baseline, const char* s, TextFont f, uint8_t color) {
  if (!s) return;
  Face fc = faceOf(f);
  const BmFont& bm = *fc.bm;
  int16_t cx = x;
  int16_t top = baseline - (int16_t)bm.ascent;
  while (*s) {
    uint32_t cp;
    int k = utf8Next(s, cp);
    if (k <= 0) break;
    if (cp < 0x80) {
      uint8_t adv = 0;
      const uint8_t* p = bmGlyph(bm, (uint8_t)cp, adv);
      if (!p && cp != ' ') p = bmGlyph(bm, '?', adv);
      if (p) drawGlyph(c, bm, p, cx, top, adv, color);
      cx += adv;
    } else {
      int16_t idx = cnFindGlyph(cp);
      if (idx >= 0) {
        int16_t ctop = baseline - (fc.cjkSmall ? 11 : 15);
        cnDrawGlyph(c, idx, cx, ctop, color, fc.cjkSmall);
        cx += fc.cjkW;
      } else {
        uint8_t adv = 0;
        const uint8_t* p = bmGlyph(bm, '?', adv);
        if (p) drawGlyph(c, bm, p, cx, top, adv, color);
        cx += adv;
      }
    }
    s += k;
  }
}

void txtCenter(Canvas& c, int16_t cx, int16_t baseline, const char* s, TextFont f, uint8_t color) {
  int16_t w = txtWidth(c, s, f);
  txtDraw(c, cx - w / 2, baseline, s, f, color);
}

void txtRight(Canvas& c, int16_t rightX, int16_t baseline, const char* s, TextFont f, uint8_t color) {
  int16_t w = txtWidth(c, s, f);
  txtDraw(c, rightX - w, baseline, s, f, color);
}

String txtEllipsize(Canvas& c, const String& s, int16_t maxW, TextFont f) {
  if (maxW <= 0) return String("");
  if (txtWidth(c, s.c_str(), f) <= maxW) return s;
  String t = s;
  while (t.length() > 0) {
    int i = (int)t.length() - 1;
    while (i > 0 && (((uint8_t)t[i]) & 0xC0) == 0x80) i--;
    t.remove(i);
    if (txtWidth(c, (t + "..").c_str(), f) <= maxW) return t + "..";
  }
  return String("..");
}

String txtTailFit(Canvas& c, const String& s, int16_t maxW, TextFont f) {
  if (txtWidth(c, s.c_str(), f) <= maxW) return s;
  String t = s;
  while (t.length() > 0) {
    uint32_t cp;
    int k = utf8Next(t.c_str(), cp);
    if (k <= 0) break;
    t.remove(0, k);
    if (txtWidth(c, (".." + t).c_str(), f) <= maxW) return ".." + t;
  }
  return String("..");
}

void txtWrap(Canvas& c, const String& text, int16_t maxW, TextFont f,
             std::vector<String>& lines) {
  lines.clear();
  String cur;
  int16_t curW = 0;
  int lastSpace = -1;
  int n = (int)text.length();
  int pos = 0;
  while (pos < n) {
    uint32_t cp;
    int k = utf8Next(text.c_str() + pos, cp);
    if (k <= 0) break;
    if (cp == '\r') { pos += k; continue; }
    if (cp == '\n') {
      lines.push_back(cur);
      cur = "";
      curW = 0;
      lastSpace = -1;
      pos += k;
      continue;
    }
    int16_t cw = txtCharWidth(c, cp, f);
    if (cur.length() > 0 && curW + cw > maxW) {
      if (lastSpace > 0 && cp != ' ') {
        String head = cur.substring(0, lastSpace);
        String tail = cur.substring(lastSpace + 1);
        lines.push_back(head);
        cur = tail;
        curW = txtWidth(c, cur.c_str(), f);
        lastSpace = -1;
      } else {
        lines.push_back(cur);
        cur = "";
        curW = 0;
        lastSpace = -1;
      }
    }
    char enc[5];
    utf8Encode(cp, enc);
    cur += enc;
    curW += cw;
    if (cp == ' ') lastSpace = (int)cur.length() - 1;
    pos += k;
  }
  if (cur.length() > 0 || lines.empty()) lines.push_back(cur);
}
