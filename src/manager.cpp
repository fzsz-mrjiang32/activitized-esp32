#include "app.h"
#include "registry.h"
#include <Arduino.h>

void AppManager::push(const App* a) {
  if (!a || _n >= 6) return;
  if (_n > 0 && _s[_n - 1].app->pause) _s[_n - 1].app->pause(_s[_n - 1].st);
  void* st = a->create ? a->create() : nullptr;
  _s[_n++] = Entry{a, st, Intent(), 0};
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

bool AppManager::startActivity(const Intent& intent, int32_t requestCode) {
  if (!intent.valid()) return false;
  const App* a = AppRegistry::find(intent.target);
  if (!a) {
    Serial.printf("[intent] unknown target '%s'\n", intent.target);
    return false;
  }
  int before = _n;
  push(a);
  if (_n <= before) return false;          // 栈满，未启动
  Entry& t = _s[_n - 1];
  t.intent = intent;
  t.requestCode = requestCode;
  if (a->onIntent && t.st) a->onIntent(t.st, intent);
  return true;
}

bool AppManager::finish(const IntentResult& result) {
  if (_n <= 1) return false;
  int32_t rc = _s[_n - 1].requestCode;
  if (!pop()) return false;
  if (_n > 0 && _s[_n - 1].app->onResult && _s[_n - 1].st) {
    IntentResult r = result;
    r.requestCode = rc;
    _s[_n - 1].app->onResult(_s[_n - 1].st, r);
  }
  return true;
}

bool AppManager::dispatch(const Event& e) {
  if (_n == 0) return false;
  Entry& t = _s[_n - 1];
  if (e.type == Event::BACK) {
    // 先给 App 机会消费 BACK（例如关闭软键盘 / 退出子页面）；
    // App 不处理则统一走 finish() 回传取消结果，保证调用方 onResult 一定被调用。
    if (t.app->event && t.app->event(t.st, e)) return true;
    return finish(IntentResult());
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
