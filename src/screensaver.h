#pragma once
#include <stdint.h>
#include "canvas.h"

// 屏幕保护：空闲超时后显示 200x200 1-bit 图片。
// 优先从 SD 卡根目录 /screensaver.bin（5000 字节，每行 25 字节 MSB 在左，1=黑）加载，
// 没有则使用内置图（src/screensaver_data.cpp）。
void screensaverRender(Canvas& c);
bool screensaverUsingSD();
void screensaverReload();          // SD 卡重新插入/替换图片后调用
