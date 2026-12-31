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
static const int16_t kTgtY[3] = {64, 64, 164};

static void* calCreate() { return new CalState(); }
static void  calDestroy(void* p) { delete (CalState*)p; }

static void calDraw(void* p, Canvas& c) {
  CalState* s = (CalState*)p;
  c.fillScreen(0);
  txtCenter(c, SCR_W / 2, 36, "触摸校准", TF_BODY);

  if (s->step < 3) {
    txtCenter(c, SCR_W / 2, 162, "准确点击十字中心", TF_SMALL);
    char buf[16];
    snprintf(buf, sizeof(buf), "%d / 3", s->step + 1);
    txtCenter(c, SCR_W / 2, 188, buf, TF_SMALL);
    int x = kTgtX[s->step], y = kTgtY[s->step];
    c.fillRect(x - 12, y - 1, 25, 2, 1);
    c.fillRect(x - 1, y - 12, 2, 25, 1);
    c.drawCircle(x, y, 10, 1);
    c.fillCircle(x, y, 2, 1);
    if (s->failed) {
      txtCenter(c, SCR_W / 2, 142, "点位无效，请重试", TF_SMALL);
    }
  } else {
    txtCenter(c, SCR_W / 2, 82, "校准完成", TF_MID);
    txtCenter(c, SCR_W / 2, 110, s->saved ? "已保存到 NVS" : "保存失败", TF_SMALL);
    txtCenter(c, SCR_W / 2, 146, "点击任意处完成", TF_SMALL);
  }
}

static bool calEvent(void* p, const Event& e) {
  CalState* s = (CalState*)p;
  if (e.type == Event::KEY && s->step >= 3) {
    mgr.finish(IntentResult());   // M2：走标准 finish 契约，不再绕过 onResult
    return true;
  }
  if (e.type != Event::TAP && e.type != Event::SWIPE) return false;

  if (s->step >= 3) {
    mgr.finish(IntentResult());   // M2：走标准 finish 契约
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
