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
#include "registry.h"
#include "module.h"
#include "ui.h"
#include "power.h"
#include "net.h"
#include "store.h"
#include "audio.h"
#include "bus.h"
#include "screensaver.h"
#include "icons.h"
#include <esp_sleep.h>
#include <driver/rtc_io.h>

AppManager mgr;
volatile bool g_powerOffReq = false;
volatile bool g_deepSleepReq = false;

static EpaperDisplay display;
static Touch touch;
static Canvas canvas;

// 屏保状态（主循环维护）
static bool s_scrActive = false;
static uint32_t s_lastActivity = 0;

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

// 关机：先全刷屏保，再屏休眠、音频断电、释放电池自锁（GPIO17 低），USB 供电时深睡
static void doPowerOff() {
  Serial.println("power off...");
  musicStop();
  screensaverRender(canvas);
  // 用完整全刷波形刷完屏保并等面板 BUSY 结束、进入深睡，之后才能断电；
  // 否则电池供电时一拉低 VBAT_CTRL 立即掉电，屏保只刷新了一半。
  display.flushFullAndSleep(canvas);
  delay(60);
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

// 深度睡眠（不休掉电池锁存）：先全刷屏保，PWR 短按（低电平）经 EXT1 唤醒，唤醒后重新走 setup
void systemDeepSleep() {
  Serial.println("[sys] enter deep sleep (PWR wake)...");
  musicStop();
  screensaverRender(canvas);
  display.flushFullAndSleep(canvas);
  delay(60);
  digitalWrite(PIN_PA_CTRL, LOW);
  digitalWrite(PIN_AUDIO_PWR, HIGH);
  digitalWrite(PIN_LED, HIGH);
  pinMode(PIN_VBAT_CTRL, OUTPUT);
  digitalWrite(PIN_VBAT_CTRL, HIGH);   // 保持电池供电锁存
  rtc_gpio_hold_en((gpio_num_t)PIN_VBAT_CTRL);
  rtc_gpio_pullup_en((gpio_num_t)PIN_PWR_KEY);
  esp_sleep_enable_ext1_wakeup_io(1ULL << PIN_PWR_KEY, ESP_EXT1_WAKEUP_ANY_LOW);
  delay(80);
  esp_deep_sleep_start();
}

void setup() {
  // 墨水屏全刷、SD 挂载重试、TLS 握手都可能超过 Arduino 默认 5s 任务看门狗，
  // 触发反复重启（表现为"开机卡住"）。本设备主循环无硬实时要求，关闭 loop WDT。
  disableLoopWDT();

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

  // 板载 LED（GPIO3 低电平点亮）：开机常亮，进 loop 后 1Hz 慢闪
  pinMode(PIN_LED, OUTPUT);
  digitalWrite(PIN_LED, LOW);

  pinMode(PIN_KEY_BOOT, INPUT_PULLUP);
  pinMode(PIN_PWR_KEY, INPUT_PULLUP);

  Serial.begin(115200);
  delay(80);
  Serial.println("\n=== ESP32-S3 ePaper boot ===");

  // 开机即完成电池/充电采样（内部含上电斜率判断）
  powerInit();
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
  iconsInit();
  musicInit();
  screensaverReload();

  // 注册全部内置 Activity，并扫描 SD 上的外部模块清单
  AppRegistry::init();
  modulesScan();
  mgr.startActivity(Intent(IA_OPEN, "launcher"));
  mgr.draw(canvas);
  uiStatusBar(canvas);
  Serial.println("first flush...");
  display.flush(canvas, true);   // 第一帧强制全刷

  s_lastActivity = millis();
  Serial.println("setup done");
}

void loop() {
  // LED：主循环活着时 1Hz 慢闪；常亮=卡在 setup
  digitalWrite(PIN_LED, ((millis() / 500) & 1) ? LOW : HIGH);

  bool changed = mgr.tick(millis());
  bool inputDirty = false;   // 用户交互/唤醒触发，必须立刻刷屏

  // 电池采样 / 充电检测 / 电量平滑（内部每 500ms 采一次）
  powerLoop();

  // 网络状态机（自动重连 / 连上后自动 NTP 对时并写 RTC）
  static uint32_t lastNetMs = 0;
  if (millis() - lastNetMs >= 100) {
    lastNetMs = millis();
    netLoop();
    // 注意：绝不在主循环里做同步 HTTPS（如 iconsRefresh），否则每 30s 会阻塞
    // 数秒造成"不定期卡顿"。网络图标包仅在设置页由用户手动点"更新图标包"时拉取。
    vpnProxyPoll();   // VPN 本地代理非阻塞转发（单次 <=10ms）
  }

  uint32_t nowMs = millis();

  auto wakeScreen = [&]() {
    if (!s_scrActive) return;
    s_scrActive = false;
    s_lastActivity = nowMs;
    changed = true;
    inputDirty = true;
    Serial.println("[ss] wake");
  };
  auto emit = [&](const Event& e) {
    if (e.type != Event::TICK) { s_lastActivity = nowMs; inputDirty = true; }
    changed |= mgr.dispatch(e);
  };

  // ---------------- 触摸：点击 / 滑动 ----------------
  TouchEvent te;
  if (touch.poll(te)) {
    if (s_scrActive) {
      wakeScreen();                 // 屏保时任意触摸只唤醒，不触发底层 App
    } else {
      Event e{};
      if (te.type == TouchEvent::TAP) {
        e.type = Event::TAP;
        e.x = te.x; e.y = te.y;
      } else if (te.type == TouchEvent::LONG) {
        e.type = Event::LONG_TAP;
        e.x = te.x; e.y = te.y;
      } else {
        e.type = Event::SWIPE;
        e.x = te.x; e.y = te.y;
        e.dx = te.dx; e.dy = te.dy;
      }
      e.rawX = te.rawX; e.rawY = te.rawY;
      Serial.printf("[touch] %s raw(%d,%d) -> (%d,%d) d(%d,%d)\n",
                    te.type == TouchEvent::TAP ? "TAP" : (te.type == TouchEvent::LONG ? "LONG" : "SWIPE"),
                    te.rawX, te.rawY, e.x, e.y, e.dx, e.dy);
      emit(e);
    }
  }

  // ---------------- 两个物理按键 ----------------
  // BOOT：单击=KEY，双击=BACK，长按=KEY_LONG
  // PWR ：单击=KEY2，双击=CONFIRM，长按 1.5s=关机
  // 均带 20ms 稳定滤波；双击窗口内延迟单发，长按优先。
  struct BtnState {
    bool raw = false, stable = false, prev = false;
    uint32_t rawMs = 0, downMs = 0, upMs = 0;
    bool waitSecond = false, secondDown = false;
    bool longFired = false, suppress = false, ignoreUntilRelease = false;
  };
  static BtnState boot, pwr;
  static bool btnInit = false;
  if (!btnInit) {
    btnInit = true;
    bool b = (digitalRead(PIN_KEY_BOOT) == LOW);
    boot.raw = boot.stable = boot.prev = b;
    boot.ignoreUntilRelease = b;
    bool q = (digitalRead(PIN_PWR_KEY) == LOW);
    pwr.raw = pwr.stable = pwr.prev = q;
    pwr.ignoreUntilRelease = q;
  }
  auto btnStable = [&](int pin, BtnState& b) {
    bool r = (digitalRead(pin) == LOW);
    if (r != b.raw) { b.raw = r; b.rawMs = nowMs; }
    if (nowMs - b.rawMs >= 20) b.stable = b.raw;
  };

  // ---- BOOT ----
  btnStable(PIN_KEY_BOOT, boot);
  bool bootPress = boot.stable && !boot.prev;
  bool bootRelease = !boot.stable && boot.prev;
  if (bootPress) {
    boot.downMs = nowMs;
    boot.longFired = false;
    boot.secondDown = false;
    boot.suppress = false;
    if (boot.ignoreUntilRelease) {
      // 开机时一直按着：释放前不触发
    } else if (s_scrActive) {
      wakeScreen();
      boot.suppress = true;       // 唤醒那一下不当作按键事件
    } else if (boot.waitSecond) {
      if (nowMs - boot.upMs <= KEY_DBL_MS) {
        boot.secondDown = true;
      } else {
        Event e{}; e.type = Event::KEY; emit(e);
      }
      boot.waitSecond = false;
    }
  }
  if (boot.stable && !boot.ignoreUntilRelease && !boot.suppress && !boot.longFired &&
      nowMs - boot.downMs >= BOOT_LONG_MS) {
    boot.longFired = true;
    boot.waitSecond = false;
    boot.secondDown = false;
    Event e{}; e.type = Event::KEY_LONG; emit(e);
  }
  if (bootRelease) {
    if (boot.ignoreUntilRelease) {
      boot.ignoreUntilRelease = false;
    } else if (boot.suppress) {
      boot.suppress = false;
    } else if (boot.longFired) {
      // 长按已处理
    } else if (boot.secondDown) {
      boot.secondDown = false;
      Event e{}; e.type = Event::BACK; emit(e);
    } else if (nowMs - boot.downMs >= 25) {
      boot.waitSecond = true;
      boot.upMs = nowMs;
    }
  }
  if (boot.waitSecond && !boot.stable && nowMs - boot.upMs > KEY_DBL_MS) {
    boot.waitSecond = false;
    Event e{}; e.type = Event::KEY; emit(e);
  }
  boot.prev = boot.stable;

  // ---- PWR ----
  btnStable(PIN_PWR_KEY, pwr);
  bool pwrPress = pwr.stable && !pwr.prev;
  bool pwrRelease = !pwr.stable && pwr.prev;
  if (pwrPress) {
    pwr.downMs = nowMs;
    pwr.longFired = false;
    pwr.secondDown = false;
    pwr.suppress = false;
    if (pwr.ignoreUntilRelease) {
      // 开机时按着 PWR：释放前不触发
    } else if (s_scrActive) {
      wakeScreen();
      pwr.suppress = true;
    } else if (pwr.waitSecond) {
      if (nowMs - pwr.upMs <= KEY_DBL_MS) {
        pwr.secondDown = true;
      } else {
        Event e{}; e.type = Event::KEY2; emit(e);
      }
      pwr.waitSecond = false;
    }
  }
  if (pwr.stable && !pwr.ignoreUntilRelease && !pwr.longFired &&
      nowMs - pwr.downMs >= PWR_LONG_MS) {
    pwr.longFired = true;
    pwr.waitSecond = false;
    pwr.secondDown = false;
    doPowerOff();                 // 长按关机不返回
  }
  if (pwrRelease) {
    if (pwr.ignoreUntilRelease) {
      pwr.ignoreUntilRelease = false;
    } else if (pwr.longFired) {
      // 已关机
    } else if (pwr.suppress) {
      pwr.suppress = false;
    } else if (pwr.secondDown) {
      pwr.secondDown = false;
      Event e{}; e.type = Event::CONFIRM; emit(e);
    } else if (nowMs - pwr.downMs >= 25) {
      pwr.waitSecond = true;
      pwr.upMs = nowMs;
    }
  }
  if (pwr.waitSecond && !pwr.stable && nowMs - pwr.upMs > KEY_DBL_MS) {
    pwr.waitSecond = false;
    Event e{}; e.type = Event::KEY2; emit(e);
  }
  pwr.prev = pwr.stable;

  // ---------------- 屏保空闲进入 ----------------
  if (!s_scrActive && s_lastActivity && nowMs - s_lastActivity >= SCREENSAVER_IDLE_MS) {
    Serial.printf("[ss] idle %lus, show screensaver (sd=%d)\n",
                  (unsigned long)((nowMs - s_lastActivity) / 1000), (int)screensaverUsingSD());
    screensaverRender(canvas);
    display.flush(canvas);
    s_scrActive = true;
    changed = false;
  }

  // ---------------- 关机 / 深睡请求 ----------------
  if (powerShutdownDue()) g_powerOffReq = true;
  if (g_powerOffReq) {
    g_powerOffReq = false;
    doPowerOff();
  }
  if (g_deepSleepReq) {
    g_deepSleepReq = false;
    systemDeepSleep();
  }

  // 状态栏变化（分钟、电量、WiFi）也触发重绘（屏保期间不刷）
  static uint32_t lastSig = 0;
  static uint32_t lastSigMs = 0;
  if (!s_scrActive && millis() - lastSigMs >= 500) {
    lastSigMs = millis();
    uint32_t sig = uiStatusSignature();
    if (sig != lastSig) {
      lastSig = sig;
      changed = true;
    }
  }

  // 刷屏节流：局刷 0.3s 会阻塞主循环，若周期性重绘（TICK）过密会饿死 touch.poll()，
  // 表现为"切到某页/点按钮就卡住"。用户交互立即刷，纯 tick 重绘限制最小间隔。
  static uint32_t lastFlushMs = 0;
  if (changed && !s_scrActive) {
    if (inputDirty || nowMs - lastFlushMs >= 400) {
      mgr.draw(canvas);
      uiStatusBar(canvas);
      display.flush(canvas);     // 内部整帧局刷（0.3s）
      lastFlushMs = millis();
      inputDirty = false;
    }
  }

  delay(10);
}
