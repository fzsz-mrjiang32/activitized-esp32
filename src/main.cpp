#include <Arduino.h>
#include <time.h>
#include <sys/time.h>
#include "config.h"
#include "canvas.h"
#include "display.h"
#include "touch.h"
#include "rtc.h"
#include "app.h"
#include "apps.h"

AppManager mgr;
static EpaperDisplay display;
static Touch touch;
static Canvas canvas;

// 开机取时间：RTC 有效就用 RTC，否则用编译时间兜底并写回 RTC
static void initTime() {
  setenv("TZ", "UTC0", 1);
  tzset();
  struct tm t;
  time_t tt;
  if (rtcValid() && rtcRead(t)) {
    tt = mktime(&t);
  } else {
    strptime(__DATE__ " " __TIME__, "%b %d %Y %H:%M:%S", &t);
    tt = mktime(&t);
    rtcWrite(t);
  }
  struct timeval tv{(time_t)tt, 0};
  settimeofday(&tv, nullptr);
}

void setup() {
  Serial.begin(115200);
  display.begin();
  touch.begin();
  rtcBegin();
  initTime();

  pinMode(PIN_KEY_BOOT, INPUT_PULLUP);

  mgr.push(&launcherApp);
  mgr.draw(canvas);
  display.flush(canvas, true);   // 第一帧强制全刷
}

void loop() {
  bool changed = mgr.tick(millis());

  int16_t x, y;
  if (touch.readTap(x, y)) {
    mgr.dispatch({Event::TAP, x, y});
    changed = true;
  }

  // BOOT 键当返回（低电平按下），消抖
  static bool keyDown = false;
  bool now = digitalRead(PIN_KEY_BOOT) == LOW;
  if (now && !keyDown) { mgr.dispatch({Event::BACK, 0, 0}); changed = true; }
  keyDown = now;

  if (changed) {
    mgr.draw(canvas);
    display.flush(canvas);     // 内部做 diff：没变就不刷，小变走局刷
  }

  delay(10);
}
