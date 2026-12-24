#pragma once
#include <stdint.h>
#include "canvas.h"

struct Event {
  enum Type : uint8_t { TAP, TICK, BACK } type;
  int16_t x = 0;
  int16_t y = 0;
};

// 一个 App 就是一组函数指针 + 一个状态块（状态块由 create 分配）。
// draw 只负责往 canvas 里画，不用管刷新；flush 那层会做 diff。
struct App {
  const char* name;
  void* (*create)();
  void  (*destroy)(void*);
  void  (*resume)(void*);
  void  (*pause)(void*);
  void  (*draw)(void*, Canvas&);
  bool  (*event)(void*, const Event&);   // 返回 true 表示画面可能要变
  uint16_t tickMs;                        // 0 = 不需要定时
};

// Activity 栈，深度最多 4。栈底永远是 Launcher。
class AppManager {
 public:
  void push(const App* a);
  void pop();
  void dispatch(const Event& e);
  bool tick(uint32_t now);
  void draw(Canvas& c);
  int  depth() const { return _n; }

 private:
  struct Entry { const App* app; void* st; };
  Entry    _s[4];
  int      _n = 0;
  uint32_t _lastTick = 0;
  uint32_t _now = 0;
};

extern AppManager mgr;   // 定义在 main.cpp
