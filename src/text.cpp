#include "text.h"
#include "cnfont.h"
#include <Fonts/FreeSans9pt7b.h>
#include <Fonts/FreeSans12pt7b.h>
#include <Fonts/FreeSansBold12pt7b.h>
#include <Fonts/FreeSansBold18pt7b.h>
#include <Fonts/FreeSansBold24pt7b.h>

static const GFXfont* fontFor(TextFont f) {
  switch (f) {
    case TF_BODY:  return &FreeSans9pt7b;
    case TF_MID:   return &FreeSans12pt7b;
    case TF_BOLD:  return &FreeSansBold12pt7b;
    case TF_LARGE: return &FreeSansBold18pt7b;
    case TF_HUGE:  return &FreeSansBold24pt7b;
    default:       return nullptr;
  }
}

static bool isSmall(TextFont f) { return f == TF_SMALL; }
static int16_t cjkW(TextFont f) { return isSmall(f) ? 12 : 16; }

int16_t txtHeight(TextFont f) {
  switch (f) {
    case TF_SMALL: return 12;
    case TF_BODY:  return 16;
    case TF_MID:   return 17;
    case TF_BOLD:  return 17;
    case TF_LARGE: return 24;
    case TF_HUGE:  return 30;
  }
  return 16;
}

static void setupAscii(Canvas& c, TextFont f, uint8_t color) {
  c.setTextColor(color);
  if (isSmall(f)) {
    c.setFont((const GFXfont*)nullptr);
    c.setTextSize(1);
  } else {
    c.setFont(fontFor(f));
    c.setTextSize(1);
  }
}

// 测量一段 ASCII 文本的 advance 宽度
static int16_t asciiAdvance(Canvas& c, const char* run, TextFont f) {
  if (!run || !run[0]) return 0;
  setupAscii(c, f, 1);
  c.setCursor(0, 100);
  c.print(run);
  int16_t x = c.getCursorX();
  return x > 0 ? x : 0;
}

int16_t txtCharWidth(Canvas& c, uint32_t cp, TextFont f) {
  if (cp < 0x80) {
    char one[2] = {(char)cp, 0};
    return asciiAdvance(c, one, f);
  }
  if (cnFindGlyph(cp) >= 0) return cjkW(f);
  return asciiAdvance(c, "?", f);
}

int16_t txtWidth(Canvas& c, const char* s, TextFont f) {
  if (!s) return 0;
  int16_t w = 0;
  char run[48];
  int rl = 0;
  auto flush = [&]() {
    if (rl > 0) {
      run[rl] = 0;
      w += asciiAdvance(c, run, f);
      rl = 0;
    }
  };
  while (*s) {
    uint32_t cp;
    int k = utf8Next(s, cp);
    if (k <= 0) break;
    if (cp < 0x80) {
      if (rl >= (int)sizeof(run) - 1) flush();
      run[rl++] = (char)cp;
    } else {
      flush();
      int16_t idx = cnFindGlyph(cp);
      if (idx >= 0) w += cjkW(f);
      else w += asciiAdvance(c, "?", f);
    }
    s += k;
  }
  flush();
  return w;
}

void txtDraw(Canvas& c, int16_t x, int16_t baseline, const char* s, TextFont f, uint8_t color) {
  if (!s) return;
  int16_t cx = x;
  char run[48];
  int rl = 0;
  auto flush = [&]() {
    if (rl > 0) {
      run[rl] = 0;
      setupAscii(c, f, color);
      if (isSmall(f)) c.setCursor(cx, baseline - 7);
      else            c.setCursor(cx, baseline);
      c.print(run);
      cx = c.getCursorX();
      rl = 0;
    }
  };
  while (*s) {
    uint32_t cp;
    int k = utf8Next(s, cp);
    if (k <= 0) break;
    if (cp < 0x80) {
      if (rl >= (int)sizeof(run) - 1) flush();
      run[rl++] = (char)cp;
    } else {
      flush();
      int16_t idx = cnFindGlyph(cp);
      if (idx >= 0) {
        bool sm = isSmall(f);
        int16_t top = baseline - (sm ? 11 : 15);
        cnDrawGlyph(c, idx, cx, top, color, sm);
        cx += sm ? 12 : 16;
      } else {
        setupAscii(c, f, color);
        if (isSmall(f)) c.setCursor(cx, baseline - 7);
        else            c.setCursor(cx, baseline);
        c.print('?');
        cx = c.getCursorX();
      }
    }
    s += k;
  }
  flush();
  setupAscii(c, f, 1);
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
  // 从尾部逐步保留
  String t = s;
  while (t.length() > 0) {
    int i = 0;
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
  int lastSpace = -1;   // cur 中最后一个空格的下标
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
      // 优先在最近的空格处断行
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
