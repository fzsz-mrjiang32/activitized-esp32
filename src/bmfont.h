#pragma once
#include <stdint.h>
#include "canvas.h"

// 1-bit 点阵字体（由 tools/gen_bmfont.py 生成 bmfont_data.cpp）
// bits: 每个字形占 px * stride 字节，逐行存储，MSB 为最左像素，1=墨
struct BmFont {
  uint8_t px;        // 字形格高度（行数）
  uint8_t ascent;    // 基线距离格顶的行数
  uint8_t first;     // 首个 ASCII 码
  uint8_t count;     // 字形数量
  uint8_t stride;    // 每行字节数
  const uint8_t* adv;    // [count] 每个字形的推进宽度（像素）
  const uint8_t* bits;   // [count * px * stride]
};

extern const BmFont kFont12;    // Noto Sans CJK SC Light 13px
extern const BmFont kFont16;    // Noto Sans CJK SC Light 17px
extern const BmFont kFont16b;   // Noto Sans CJK SC DemiLight 17px
extern const BmFont kFont24b;   // Noto Sans CJK SC DemiLight 25px
extern const BmFont kFont40;    // JetBrains Mono Light 40px（大号数字/时钟）
