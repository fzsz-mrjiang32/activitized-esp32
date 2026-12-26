#pragma once
#include <stdint.h>
#include "canvas.h"

// 自动生成的 GB2312 点阵字库 + 拼音候选表（见 cnfont_data.cpp / pinyin_data.cpp）
extern const uint16_t kCnCount;
extern const uint16_t kCnCodes[];
extern const uint8_t kCnGlyph16[];
extern const uint8_t kCnGlyph12[];

extern const uint16_t kPyGroupCount;
extern const char kPySyllables[];   // 每 8 字节一个音节（NUL 补齐）
extern const uint16_t kPyOff[];
extern const uint16_t kPyCnt[];
extern const uint16_t kPyChars[];   // 指向 kCnCodes 的下标

// 查找 Unicode 码点在字库中的下标，找不到返回 -1
int16_t cnFindGlyph(uint32_t cp);
// 绘制字形：small=false 用 16x16，true 用 12x12；x 为左边界，y 为顶部
void cnDrawGlyph(Canvas& c, int16_t idx, int16_t x, int16_t y, uint8_t color, bool small);

// 拼音音节查找：返回组号，找不到返回 0xFFFF
uint16_t pyFindGroup(const char* syl);
// 返回候选数量；cp 为候选字 Unicode 码点
int pyCandidateCount(uint16_t grp);
uint32_t pyCandidateCp(uint16_t grp, int i);
// 取候选字符的 UTF-8（out 至少 5 字节）
void pyCandidateUtf8(uint16_t grp, int i, char* out);

// UTF-8 解码：返回消耗字节数（0 表示结束）；失败返回 1 并把 cp 设为 '?'
int utf8Next(const char* s, uint32_t& cp);
// UTF-8 编码：返回写入字节数
int utf8Encode(uint32_t cp, char* out);
// 字符串的 UTF-8 字符数
int utf8Len(const char* s);
// 删除最后一个 UTF-8 字符（按字节截断）
void utf8PopByte(char* s, int& len);
