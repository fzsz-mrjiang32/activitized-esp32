#include "app.h"
#include <Arduino.h>

void AppManager::push(const App* a) {
  if (_n >= 6) return;
  if (_n > 0 && _s[_n - 1].app->pause) _s[_n - 1].app->pause(_s[_n - 1].st);
  void* st = a->create ? a->create() : nullptr;
  _s[_n++] = {a, st};
  if (a->resume) a->resume(st);
  _lastTick = millis();
}

bool AppManager::pop() {
  if (_n <= 1) return false;               // 不把 Launcher 弹掉
  Entry e = _s[--_n];
  if (e.app->pause)   e.app->pause(e.st);
  if (e.app->destroy) e.app->destroy(e.st);
  if (_s[_n - 1].app->resume) _s[_n - 1].app->resume(_s[_n - 1].st);
  _lastTick = millis();
  return true;
}

bool AppManager::dispatch(const Event& e) {
  if (_n == 0) return false;
  Entry& t = _s[_n - 1];
  if (e.type == Event::BACK) {
    // 先给 App 机会消费 BACK（例如关闭软键盘 / 退出子页面）；
    // App 不处理再按默认行为返回上一级。
    if (t.app->event && t.app->event(t.st, e)) return true;
    return pop();
  }
  return t.app->event ? t.app->event(t.st, e) : false;
}

bool AppManager::tick(uint32_t now) {
  _now = now;
  if (_n == 0) return false;
  Entry& t = _s[_n - 1];
  uint16_t ms = t.app->tickMs;
  if (ms == 0 || now - _lastTick < ms) return false;
  _lastTick = now;
  Event e{Event::TICK, 0, 0};
  return t.app->event ? t.app->event(t.st, e) : false;
}

void AppManager::draw(Canvas& c) {
  if (_n == 0) return;
  _s[_n - 1].app->draw(_s[_n - 1].st, c);
}
