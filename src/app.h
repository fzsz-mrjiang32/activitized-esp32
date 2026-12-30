#pragma once
#include <stdint.h>
#include "canvas.h"
#include "intent.h"

struct Event {
  // TAP 触摸单击；SWIPE 触摸滑动；LONG_TAP 触摸长按（唤出操作列表）；TICK 定时；
  // BACK BOOT 双击（返回）；KEY BOOT 单击；KEY_LONG BOOT 长按（输入模式下提交）；
  // KEY2 PWR 单击；CONFIRM PWR 双击（控件模式下确定）。
  // PWR 长按仍由 main 直接处理为关机。
  enum Type : uint8_t { TAP, TICK, BACK, SWIPE, KEY, KEY2, KEY_LONG, CONFIRM, LONG_TAP } type;
  int16_t x = 0;
  int16_t y = 0;
  int16_t dx = 0;   // SWIPE：手指总位移（屏幕坐标，向上滑 dy<0）
  int16_t dy = 0;
  int16_t rawX = 0; // 触摸芯片原始坐标（校准前，供校准页面使用）
  int16_t rawY = 0;
};

// 一个 App（Activity）就是一组生命周期回调 + 一个由 create 分配的状态块。
// draw 只负责往 canvas 里画，不用管刷新；main 做 diff + 局刷。
// 跨 Activity 通信一律通过 Intent / IntentResult，不再使用跨 App 全局变量。
struct App {
  const char* name;
  void* (*create)();
  void  (*destroy)(void*);
  void  (*resume)(void*);
  void  (*pause)(void*);
  void  (*draw)(void*, Canvas&);
  bool  (*event)(void*, const Event&);     // 返回 true 表示画面可能要变；BACK 返回 true 表示已消费
  uint16_t tickMs;                          // 0 = 不需要定时
  void  (*onIntent)(void*, const Intent&) = nullptr;        // 被 startActivity 启动时收到
  void  (*onResult)(void*, const IntentResult&) = nullptr;  // 子 Activity finish 后收到
};

// Activity 栈，深度最多 6。栈底永远是 Launcher。
class AppManager {
 public:
  void push(const App* a);
  bool pop();                             // 真正弹出了返回 true（栈底不弹）
  bool startActivity(const Intent& intent, int32_t requestCode = 0);
  bool finish(const IntentResult& result = IntentResult());
  bool dispatch(const Event& e);          // 事件是否可能改变了画面
  bool tick(uint32_t now);
  void draw(Canvas& c);
  const App* top() const { return _n ? _s[_n - 1].app : nullptr; }
  int  depth() const { return _n; }
  const Intent& topIntent() const { return _s[_n > 0 ? _n - 1 : 0].intent; }

 private:
  struct Entry {
    const App* app;
    void* st;
    Intent intent;
    int32_t requestCode = 0;
  };
  Entry    _s[8];
  int      _n = 0;
  uint32_t _lastTick = 0;
  uint32_t _now = 0;
};

extern AppManager mgr;   // 定义在 main.cpp
extern volatile bool g_powerOffReq;   // 任何 App 置位后由 main 执行关机
extern volatile bool g_deepSleepReq;  // 任何 App 置位后由 main 进入深睡（保持电池锁存）
void systemDeepSleep();               // 进入深睡（PWR 短按 EXT1 唤醒）
