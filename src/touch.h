#pragma once
#include <Wire.h>
#include "config.h"

// FT6336 触摸：上报“点击”和“滑动”两种手势。
// 点击在松手时上报（用最后一次稳定采样点），滑动在松手时带总位移上报。
struct TouchEvent {
  enum Type : uint8_t { NONE, TAP, SWIPE, LONG } type = NONE;
  int16_t x = 0, y = 0;    // TAP: 最终位置；SWIPE: 起点
  int16_t dx = 0, dy = 0;  // SWIPE: 位移（向上滑 dy<0）
  int16_t rawX = 0, rawY = 0;  // 芯片原始坐标（校准前）
};

class Touch {
 public:
  bool begin();
  // 每 10ms 轮询一次；产生 TAP / SWIPE 时返回 true
  bool poll(TouchEvent& ev);

 private:
  bool _down = false;
  bool _moved = false;
  int16_t _sx = 0, _sy = 0;   // 按下起点（校准后）
  int16_t _lx = 0, _ly = 0;   // 平滑后的当前位置
  int16_t _lrx = 0, _lry = 0; // 最后一次原始坐标
  uint32_t _downMs = 0;
  uint32_t _lastEventMs = 0;
  bool readPoint(bool& down, int16_t& rx, int16_t& ry);
};

// ---- 触摸校准（3 点仿射变换，存 NVS）----
// 默认恒等（x=rawX, y=rawY）。设置 → Touch Cal 会依次点 3 个十字，
// 自动解出 raw → 屏幕 的 2x3 仿射矩阵（可同时修正偏移/缩放/镜像/旋转）。
void touchCalApply(int16_t rx, int16_t ry, int16_t& x, int16_t& y);
// 用 3 对（raw → screen）点计算并保存；退化时返回 false
bool touchCalComputeAndSave(const int16_t rawX[3], const int16_t rawY[3],
                            const int16_t scrX[3], const int16_t scrY[3]);
void touchCalReset();
bool touchCalValid();
