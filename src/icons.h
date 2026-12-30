#pragma once
#include <stdint.h>

// Tabler Icons (MIT, https://tabler.io/icons) 生成的 40x40 1-bit 点阵图标
#define ICON_PX 40
#define ICON_STRIDE ((ICON_PX + 7) / 8)
#define ICON_BYTES (ICON_PX * ICON_STRIDE)

// 内置兜底图标（由 tools/gen_icons.py 从网络 SVG 光栅化生成），顺序与 ui.h 的 IC_* 一致
extern const uint8_t kIconData[][ICON_BYTES];

// 运行时图标包（IC_COUNT * ICON_BYTES 字节）：
// 启动时优先从 HTTPS 下载或 SD 卡 /icons.bin 载入，失败则用 kIconData 兜底。
// 返回指向连续图标数据的指针（第 kind 个图标位于 p + kind * ICON_BYTES）。
const uint8_t* iconsPack();
bool          iconsLoadedFromNetwork();
void          iconsInit();
bool          iconsRefresh();   // 联网后惰性拉取网络图标包，true=已更新需重绘
