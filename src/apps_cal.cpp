#include "apps.h"
#include "ui.h"
#include "config.h"
#include "touch.h"
#include <stdio.h>

// 触摸校准：依次点 3 个十字，记录原始坐标并解仿射矩阵存 NVS。
// 可修正偏移 / 缩放 / 镜像 / 旋转（XY 交换）。
struct CalState {
  int step = 0;          // 0..2 采点，3 完成
  int16_t rawX[3] = {0, 0, 0};
  int16_t rawY[3] = {0, 0, 0};
  bool failed = false;
  bool saved = false;
};

static const int16_t kTgtX[3] = {30, 170, 30};
static const int16_t kTgtY[3] = {52, 52, 156};

static void* calCreate() { return new CalState(); }
static void  calDestroy(void* p) { delete (CalState*)p; }

static void calDraw(void* p, Canvas& c) {
  CalState* s = (CalState*)p;
  c.fillScreen(0);
  uiTitle(c, "Touch Cal");

  if (s->step < 3) {
    uiCenter(c, SCR_W / 2, 40, "Tap the cross", &FreeSans9pt7b);
    char buf[16];
    snprintf(buf, sizeof(buf), "%d / 3", s->step + 1);
    uiCenter(c, SCR_W / 2, 174, buf, &FreeSans9pt7b);
    int x = kTgtX[s->step], y = kTgtY[s->step];
    c.drawLine(x - 12, y, x + 12, y, 2);
    c.drawLine(x, y - 12, x, y + 12, 2);
    c.drawCircle(x, y, 10, 1);
    c.fillCircle(x, y, 2, 1);
    if (s->failed) {
      uiCenter(c, SCR_W / 2, 150, "Bad points, try again", &FreeSans9pt7b);
    } else {
      uiCenter(c, SCR_W / 2, 150, "aim carefully, tap once", nullptr, 1);
    }
  } else {
    uiCenter(c, SCR_W / 2, 82, "Calibrated!", &FreeSans12pt7b);
    uiCenter(c, SCR_W / 2, 108, s->saved ? "Matrix saved to NVS" : "Save failed",
             &FreeSans9pt7b);
    uiCenter(c, SCR_W / 2, 140, "Tap anywhere to finish", &FreeSans9pt7b);
  }
}

static bool calEvent(void* p, const Event& e) {
  CalState* s = (CalState*)p;
  if (e.type == Event::KEY && s->step >= 3) {
    mgr.pop();
    return true;
  }
  if (e.type != Event::TAP && e.type != Event::SWIPE) return false;

  if (s->step >= 3) {
    mgr.pop();
    return true;
  }

  s->rawX[s->step] = e.rawX;
  s->rawY[s->step] = e.rawY;
  s->step++;
  s->failed = false;
  if (s->step == 3) {
    s->saved = touchCalComputeAndSave(s->rawX, s->rawY, kTgtX, kTgtY);
    if (!s->saved) {
      s->step = 0;
      s->failed = true;
    }
  }
  return true;
}

const App touchCalApp = {
  "touchcal", calCreate, calDestroy, nullptr, nullptr,
  calDraw, calEvent, 0
};
