#pragma once
#include <Arduino.h>
#include "canvas.h"
#include <vector>

// 统一文字样式（点阵字体）：小字 Noto Sans 13px + 12px 汉字；正文 Noto Sans 17px + 16px 汉字
enum TextFont : uint8_t {
  TF_SMALL = 0,   // Noto Sans 13px + 汉字12
  TF_BODY,        // Noto Sans 17px + 汉字16
  TF_MID,         // Noto Sans Bold 17px + 汉字16（强调）
  TF_BOLD,        // 同 TF_MID
  TF_LARGE,       // Noto Sans Bold 25px + 汉字16
  TF_HUGE         // JetBrains Mono Bold 40px（时间/大数字）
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
