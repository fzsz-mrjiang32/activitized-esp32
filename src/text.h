#pragma once
#include <Arduino.h>
#include "canvas.h"
#include <vector>

// 统一文字样式：小字用 6x8 ASCII + 12px 汉字；正文用 FreeSans9pt + 16px 汉字
enum TextFont : uint8_t {
  TF_SMALL = 0,   // 6x8 + 汉字12
  TF_BODY,        // FreeSans9pt + 汉字16
  TF_MID,         // FreeSans12pt + 汉字16
  TF_BOLD,        // FreeSansBold12pt + 汉字16
  TF_LARGE,       // FreeSansBold18pt + 汉字16
  TF_HUGE         // FreeSansBold24pt + 汉字16
};

// 所有函数 baseline 为文字基线（小字即底部 y）
int16_t txtWidth(Canvas& c, const char* s, TextFont f = TF_BODY);
int16_t txtHeight(TextFont f);
void    txtDraw(Canvas& c, int16_t x, int16_t baseline, const char* s,
                TextFont f = TF_BODY, uint8_t color = 1);
void    txtCenter(Canvas& c, int16_t cx, int16_t baseline, const char* s,
                  TextFont f = TF_BODY, uint8_t color = 1);
void    txtRight(Canvas& c, int16_t rightX, int16_t baseline, const char* s,
                 TextFont f = TF_BODY, uint8_t color = 1);
String  txtEllipsize(Canvas& c, const String& s, int16_t maxW, TextFont f = TF_BODY);
// 自动换行（UTF-8，优先在空格处断行）
void    txtWrap(Canvas& c, const String& text, int16_t maxW, TextFont f,
                std::vector<String>& lines);
// 截掉尾部以适配像素宽度（不改变开头，用于表达式滚动）
String  txtTailFit(Canvas& c, const String& s, int16_t maxW, TextFont f = TF_BODY);
// 单个 UTF-8 字符的显示宽度
int16_t txtCharWidth(Canvas& c, uint32_t cp, TextFont f);
