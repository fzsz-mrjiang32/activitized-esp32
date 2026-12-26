#pragma once
#include <stdint.h>

// Tabler Icons (MIT, https://tabler.io/icons) 生成的 40x40 1-bit 点阵图标
#define ICON_PX 40
#define ICON_STRIDE ((ICON_PX + 7) / 8)
#define ICON_BYTES (ICON_PX * ICON_STRIDE)

// 顺序必须与 ui.h 的 IC_* 枚举一致（由 /tmp/gen_icons.py 生成 icons_data.cpp）
extern const uint8_t kIconData[][ICON_BYTES];
