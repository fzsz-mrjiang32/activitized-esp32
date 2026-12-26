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
#include "ui.h"
#include "power.h"
#include "net.h"
#include "store.h"
#include "audio.h"
#include "bus.h"
#include <esp_sleep.h>
#include <driver/rtc_io.h>

AppManager mgr;
volatile bool g_powerOffReq = false;

static EpaperDisplay display;
static Touch touch;
static Canvas canvas;

// 开机取时间：RTC 有效就用 RTC（本地时间），否则用编译时间兜底并写回 RTC
static void initTime() {
  setenv("TZ", TZ_INFO, 1);
  tzset();
  struct tm t{};          // 清零，避免 tm_isdst 未初始化影响 mktime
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

// 关机：屏休眠、音频断电、释放电池自锁（GPIO17 低），USB 供电时深睡
static void doPowerOff() {
  Serial.println("power off...");
  musicStop();
  display.hibernate();
  digitalWrite(PIN_PA_CTRL, LOW);
  digitalWrite(PIN_AUDIO_PWR, HIGH);   // 音频电源关
  digitalWrite(PIN_LED, HIGH);         // LED 灭
  pinMode(PIN_VBAT_CTRL, OUTPUT);
  digitalWrite(PIN_VBAT_CTRL, LOW);    // 释放电池锁存：电池供电时立即断电
  // USB 供电时板子还在跑：等 PWR 松开后再深睡，防止 EXT1 低电平立即唤醒
  uint32_t t0 = millis();
  while (digitalRead(PIN_PWR_KEY) == LOW && millis() - t0 < 4000) delay(20);
  delay(100);
  rtc_gpio_hold_en((gpio_num_t)PIN_VBAT_CTRL);
  esp_sleep_enable_ext1_wakeup_io(1ULL << PIN_PWR_KEY, ESP_EXT1_WAKEUP_ANY_LOW);
  esp_deep_sleep_start();
}

void setup() {
  // ---- 电源自锁（第一件事）----
  // 上电/深睡唤醒后先解除 RTC hold，再 pinMode→HIGH 锁住电池供电。
  rtc_gpio_hold_dis((gpio_num_t)PIN_VBAT_CTRL);
  pinMode(PIN_VBAT_CTRL, OUTPUT);
  digitalWrite(PIN_VBAT_CTRL, HIGH);

  // 音频电源/功放默认关闭
  pinMode(PIN_AUDIO_PWR, OUTPUT);
  digitalWrite(PIN_AUDIO_PWR, HIGH);
  pinMode(PIN_PA_CTRL, OUTPUT);
  digitalWrite(PIN_PA_CTRL, LOW);

  // 板载 LED（GPIO3 低电平点亮）：开机常亮，进 loop 后 1Hz 闪
  pinMode(PIN_LED, OUTPUT);
  digitalWrite(PIN_LED, LOW);

  pinMode(PIN_KEY_BOOT, INPUT_PULLUP);
  pinMode(PIN_PWR_KEY, INPUT_PULLUP);
  powerInit();

  Serial.begin(115200);
  delay(300);
  Serial.println("\n=== ESP32-S3 ePaper boot ===");
  Serial.printf("vbat latch(GPIO%d)=%d, touch cal: %s, PSRAM: %s, free heap: %u\n",
                PIN_VBAT_CTRL, digitalRead(PIN_VBAT_CTRL),
                touchCalValid() ? "YES" : "no",
                psramFound() ? "OK" : "MISSING", (unsigned)ESP.getFreeHeap());

  Serial.println("init display...");
  display.begin();
  Serial.println("display ready");

  busInit();
  Serial.printf("touch: %s\n", touch.begin() ? "OK" : "FAIL");
  Serial.printf("rtc:   %s\n", rtcBegin() ? "OK" : "FAIL");
  initTime();
  Serial.println("time ready");

  Serial.printf("sd:    %s\n", sdBegin() ? "OK" : "FAIL");
  totpLoadFromSD();
  Serial.printf("totp:  %d tokens\n", totpCount());

  netBegin();
  musicInit();

  mgr.push(&launcherApp);
  mgr.draw(canvas);
  uiStatusBar(canvas);
  Serial.println("first flush...");
  display.flush(canvas, true);   // 第一帧强制全刷
  Serial.println("setup done");
}

void loop() {
  // LED：主循环活着时 1Hz 慢闪；常亮=卡在 setup
  digitalWrite(PIN_LED, ((millis() / 500) & 1) ? LOW : HIGH);

  bool changed = mgr.tick(millis());

  // 电池采样 / 充电检测 / 电量平滑（内部每 500ms 采一次）
  powerLoop();

  // 网络状态机（自动重连 / 连上后自动 NTP 对时并写 RTC）
  static uint32_t lastNetMs = 0;
  if (millis() - lastNetMs >= 100) {
    lastNetMs = millis();
    netLoop();
  }

  // 触摸：点击 / 滑动
  TouchEvent te;
  if (touch.poll(te)) {
    Event e{};
    if (te.type == TouchEvent::TAP) {
      e.type = Event::TAP;
      e.x = te.x; e.y = te.y;
    } else {
      e.type = Event::SWIPE;
      e.x = te.x; e.y = te.y;
      e.dx = te.dx; e.dy = te.dy;
    }
    e.rawX = te.rawX; e.rawY = te.rawY;
    Serial.printf("[touch] %s raw(%d,%d) -> (%d,%d) d(%d,%d)\n",
                  te.type == TouchEvent::TAP ? "TAP" : "SWIPE",
                  te.rawX, te.rawY, e.x, e.y, e.dx, e.dy);
    changed |= mgr.dispatch(e);
  }

  // ---- 两个物理按键 ----
  // BOOT：单击 = KEY（留给当前活动），双击 = BACK（返回）
  // PWR ：短按 = KEY2（留给当前活动），长按 1.5s = 关机
  // 均带 20ms 稳定滤波，避免机械抖动。
  struct BtnState {
    bool raw = false, stable = false, prev = false;
    uint32_t rawMs = 0, downMs = 0, upMs = 0;
    bool waitSecond = false, suppress = false;
    bool longFired = false, ignoreUntilRelease = false;
  };
  static BtnState boot, pwr;
  static bool btnInit = false;
  if (!btnInit) {
    btnInit = true;
    bool b = (digitalRead(PIN_KEY_BOOT) == LOW);
    boot.raw = boot.stable = boot.prev = b;
    bool q = (digitalRead(PIN_PWR_KEY) == LOW);
    pwr.raw = pwr.stable = pwr.prev = q;
    pwr.ignoreUntilRelease = q;     // 开机时仍按着 PWR：释放前不触发短按/长按
  }
  auto btnStable = [](int pin, BtnState& b, uint32_t now) {
    bool r = (digitalRead(pin) == LOW);
    if (r != b.raw) { b.raw = r; b.rawMs = now; }
    if (now - b.rawMs >= 20) b.stable = b.raw;
  };
  uint32_t nowMs = millis();

  btnStable(PIN_KEY_BOOT, boot, nowMs);
  if (boot.stable && !boot.prev) {                       // 按下沿
    if (boot.waitSecond && nowMs - boot.upMs <= 420) {   // 双击
      boot.waitSecond = false;
      boot.suppress = true;
      Event e{}; e.type = Event::BACK;
      changed |= mgr.dispatch(e);
    } else {
      boot.waitSecond = false;
      boot.downMs = nowMs;
      boot.suppress = false;
    }
  } else if (!boot.stable && boot.prev) {                // 松开沿
    if (boot.suppress) {
      boot.suppress = false;
    } else if (nowMs - boot.downMs >= 25) {
      boot.waitSecond = true;
      boot.upMs = nowMs;
    }
  }
  if (boot.waitSecond && !boot.stable && nowMs - boot.upMs > 420) {
    boot.waitSecond = false;
    Event e{}; e.type = Event::KEY;
    changed |= mgr.dispatch(e);
  }
  boot.prev = boot.stable;

  btnStable(PIN_PWR_KEY, pwr, nowMs);
  if (pwr.stable && !pwr.prev) {
    pwr.downMs = nowMs;
    pwr.longFired = false;
  }
  if (pwr.stable) {
    if (!pwr.longFired && !pwr.ignoreUntilRelease && nowMs - pwr.downMs >= PWR_LONG_MS) {
      pwr.longFired = true;
      doPowerOff();
    }
  }
  if (!pwr.stable && pwr.prev) {
    uint32_t held = nowMs - pwr.downMs;
    if (pwr.ignoreUntilRelease) {
      pwr.ignoreUntilRelease = false;
    } else if (!pwr.longFired && held >= 25) {
      Event e{}; e.type = Event::KEY2;
      changed |= mgr.dispatch(e);
    }
  }
  pwr.prev = pwr.stable;

  // 其它 App 请求关机（Power app / Settings）
  if (g_powerOffReq) {
    g_powerOffReq = false;
    doPowerOff();
  }

  // 状态栏变化（分钟、电量、WiFi）也触发重绘
  static uint32_t lastSig = 0;
  static uint32_t lastSigMs = 0;
  if (millis() - lastSigMs >= 500) {
    lastSigMs = millis();
    uint32_t sig = uiStatusSignature();
    if (sig != lastSig) {
      lastSig = sig;
      changed = true;
    }
  }

  if (changed) {
    mgr.draw(canvas);
    uiStatusBar(canvas);
    display.flush(canvas);     // 内部整帧局刷（0.3s）
  }

  delay(10);
}
