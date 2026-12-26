#include "apps.h"
#include "ui.h"
#include "config.h"
#include "power.h"
#include "net.h"
#include "store.h"
#include <time.h>
#include <stdio.h>
#include <stdlib.h>

// ============================== Clock ==============================
struct ClockState { int lastMin = -1; };

static void* clockCreate() { return new ClockState(); }
static void  clockDestroy(void* s) { delete (ClockState*)s; }

static void clockDraw(void*, Canvas& c) {
  time_t now = time(nullptr);
  struct tm t;
  localtime_r(&now, &t);

  char hm[12], date[32];
  snprintf(hm, sizeof(hm), "%02d:%02d", t.tm_hour, t.tm_min);
  static const char* wd[] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
  snprintf(date, sizeof(date), "%s  %04d-%02d-%02d",
           wd[t.tm_wday % 7], t.tm_year + 1900, t.tm_mon + 1, t.tm_mday);

  c.fillScreen(0);
  uiTitle(c, "Clock");
  uiCenter(c, SCR_W / 2, 118, hm, &FreeSansBold24pt7b);
  uiCenter(c, SCR_W / 2, 156, date, &FreeSans9pt7b);
  c.drawLine(48, 172, 152, 172, 1);
}

static bool clockEvent(void* s, const Event& e) {
  ClockState* st = (ClockState*)s;
  if (e.type == Event::TICK) {
    int m = (int)(time(nullptr) / 60);
    if (m == st->lastMin) return false;
    st->lastMin = m;
    return true;
  }
  if (e.type == Event::TAP || e.type == Event::KEY) { st->lastMin = -1; return true; }
  return false;
}

const App clockApp = {
  "clock", clockCreate, clockDestroy, nullptr, nullptr,
  clockDraw, clockEvent, 250
};

// ============================ Stopwatch ============================
struct SwState {
  bool running = false;
  uint32_t startMs = 0;
  uint32_t accumMs = 0;
  int32_t lastSec = -1;
};

static uint32_t swElapsed(const SwState* s, uint32_t now) {
  return s->accumMs + (s->running ? (now - s->startMs) : 0);
}

static void swDraw(void* p, Canvas& c) {
  SwState* s = (SwState*)p;
  uint32_t e = swElapsed(s, millis());
  uint32_t sec = e / 1000;
  char buf[24];
  snprintf(buf, sizeof(buf), "%02lu:%02lu",
           (unsigned long)(sec / 60), (unsigned long)(sec % 60));
  c.fillScreen(0);
  uiTitle(c, "Stopwatch");
  uiCenter(c, SCR_W / 2, 96, buf, &FreeSansBold24pt7b);
  uiButton(c, 12, 122, 84, 36, s->running ? "STOP" : "START", s->running);
  uiButton(c, 104, 122, 84, 36, "RESET", false);
  uiCenter(c, SCR_W / 2, 183, "BOOT: start/stop  2xBOOT: back", nullptr, 1);
}

static void* swCreate() { return new SwState(); }
static void  swDestroy(void* p) { delete (SwState*)p; }

static bool swToggle(SwState* s) {
  if (s->running) {
    s->accumMs = swElapsed(s, millis());
    s->running = false;
    s->lastSec = -1;
  } else {
    s->startMs = millis();
    s->running = true;
  }
  return true;
}

static bool swEvent(void* p, const Event& e) {
  SwState* s = (SwState*)p;
  if (e.type == Event::KEY) return swToggle(s);   // BOOT 单击 = 开始/暂停
  if (e.type == Event::TAP) {
    if (e.y >= 118 && e.y <= 162) {
      if (e.x >= 8 && e.x < 100) {
        return swToggle(s);
      }
      if (e.x >= 100 && e.x < 192) {
        s->running = false;
        s->accumMs = 0;
        s->lastSec = -1;
        return true;
      }
    }
    return false;
  }
  if (e.type == Event::TICK && s->running) {
    int32_t sec = (int32_t)(swElapsed(s, millis()) / 1000);
    if (sec == s->lastSec) return false;
    s->lastSec = sec;
    return true;
  }
  return false;
}

const App stopwatchApp = {
  "stopwatch", swCreate, swDestroy, nullptr, nullptr,
  swDraw, swEvent, 100
};

// ============================== Battery ==============================
struct BattState { uint8_t pct = 0; uint16_t mv = 0; bool dirty = true; };

static void battDraw(void* p, Canvas& c) {
  BattState* s = (BattState*)p;
  c.fillScreen(0);
  uiTitle(c, "Battery");
  char big[8], vt[16];
  snprintf(big, sizeof(big), "%u%%", (unsigned)s->pct);
  snprintf(vt, sizeof(vt), "%u.%02u V", (unsigned)(s->mv / 1000), (unsigned)((s->mv % 1000) / 10));
  uiCenter(c, SCR_W / 2, 88, big, &FreeSansBold24pt7b);

  // 大电池图标
  int x = 34, y = 102, w = 118, h = 40;
  c.drawRect(x, y, w, h, 1);
  c.drawRect(x + 2, y + 2, w - 4, h - 4, 1);
  c.fillRect(x + w, y + 10, 5, h - 20, 1);
  int inner = w - 8;
  int fill = inner * s->pct / 100;
  if (fill > 0) c.fillRect(x + 4, y + 4, fill, h - 8, 1);

  uiCenter(c, SCR_W / 2, 166, vt, &FreeSans9pt7b);

  // 估算续航仅供娱乐/参考
  char info[40];
  snprintf(info, sizeof(info), "4.2V=100%%  3.3V=0%%");
  uiCenter(c, SCR_W / 2, 184, info, nullptr, 1);
}

static void* battCreate() {
  BattState* s = new BattState();
  s->mv = powerBatteryMilliVolts();
  s->pct = powerBatteryPercent();
  return s;
}
static void battDestroy(void* p) { delete (BattState*)p; }

static bool battEvent(void* p, const Event& e) {
  BattState* s = (BattState*)p;
  if (e.type == Event::TAP || e.type == Event::KEY) {
    s->mv = powerBatteryMilliVolts();
    s->pct = powerBatteryPercent();
    return true;
  }
  if (e.type == Event::TICK) {
    uint8_t pct = powerBatteryPercent();
    uint16_t mv = powerBatteryMilliVolts();
    if (pct == s->pct && abs((int)mv - (int)s->mv) < 10) return false;
    s->pct = pct; s->mv = mv;
    return true;
  }
  return false;
}

const App batteryApp = {
  "battery", battCreate, battDestroy, nullptr, nullptr,
  battDraw, battEvent, 2000
};

// =============================== Power ===============================
static void powerDraw(void*, Canvas& c) {
  c.fillScreen(0);
  uiTitle(c, "Power");
  uiCenter(c, SCR_W / 2, 62, "Hold PWR key 1.5s", &FreeSans9pt7b);
  uiCenter(c, SCR_W / 2, 80, "to shut down", &FreeSans9pt7b);
  uiButton(c, 34, 104, 132, 40, "POWER OFF", true);
  uiCenter(c, SCR_W / 2, 166, "or tap the button above", nullptr, 1);
}

static bool powerEvent(void*, const Event& e) {
  if (e.type == Event::TAP) {
    g_powerOffReq = true;
    return false;
  }
  return false;
}

const App powerApp = {
  "power", nullptr, nullptr, nullptr, nullptr,
  powerDraw, powerEvent, 0
};

// =============================== About ===============================
struct AboutState {
  ScrollView view;
};

static String& aboutTextRef() {
  static String t;
  return t;
}

static void aboutDestroy(void* p) { delete (AboutState*)p; }

static void aboutDraw(void* p, Canvas& c) {
  AboutState* s = (AboutState*)p;
  if (s->view.lineCount() == 0) {
    s->view.wrap(c, aboutTextRef(), 180, &FreeSans9pt7b);
  }
  c.fillScreen(0);
  uiTitle(c, "About");
  s->view.draw(c, 8, 40, 184, 152, 14, &FreeSans9pt7b);
}

static bool aboutEvent(void* p, const Event& e) {
  AboutState* s = (AboutState*)p;
  if (e.type == Event::SWIPE) {
    s->view.scrollBy(e.dy < 0 ? 3 : -3);
    return true;
  }
  if (e.type == Event::TAP) {
    if (e.y > 128) s->view.scrollBy(4); else s->view.scrollBy(-4);
    return true;
  }
  if (e.type == Event::KEY)  { s->view.scrollBy(4);  return true; }   // BOOT 单击：下翻
  if (e.type == Event::KEY2) { s->view.scrollBy(-4); return true; }   // PWR 短按：上翻
  return false;
}

// 上面的 aboutCreate 先用占位；这里重新实现更直接的版本
static void* aboutCreateReal() {
  AboutState* s = new AboutState();
  time_t now = time(nullptr);
  struct tm t;
  localtime_r(&now, &t);
  char ts[32];
  snprintf(ts, sizeof(ts), "%04d-%02d-%02d %02d:%02d",
           t.tm_year + 1900, t.tm_mon + 1, t.tm_mday, t.tm_hour, t.tm_min);
  String& txt = aboutTextRef();
  txt = "";
  txt.reserve(700);
  txt += "Activitized ePaper\n";
  txt += "ESP32-S3 200x200 e-ink\n\n";
  txt += "Time: "; txt += ts; txt += "\n";
  txt += "Heap: "; txt += String((unsigned)(ESP.getFreeHeap() / 1024)); txt += " KB\n";
  txt += "PSRAM: "; txt += String((unsigned)(ESP.getPsramSize() / 1024)); txt += " KB\n";
  txt += "Flash: "; txt += String((unsigned)(ESP.getFlashChipSize() / 1024)); txt += " KB\n";
  if (sdReady()) { txt += "SD: "; txt += String((unsigned long)sdSizeMB()); txt += " MB\n"; }
  else txt += "SD: not mounted\n";
  if (netConnected()) { txt += "WiFi: "; txt += netIP(); txt += "\n"; }
  else txt += "WiFi: offline\n";
  txt += "TOTP tokens: "; txt += String(totpCount()); txt += "\n";
  txt += "__\n";
  txt += "SD files:\n";
  txt += "/totp.txt  tokens\n";
  txt += "  Issuer:BASE32SECRET\n";
  txt += "  or otpauth://totp/...\n";
  txt += "/notes.txt  Notes text\n";
  txt += "/readme.txt  Reader text\n";
  txt += "*.mp3  Music player\n\n";
  txt += "Controls:\n";
  txt += "- Tap: select / next\n";
  txt += "- Swipe up/down: scroll\n";
  txt += "- BOOT click: next / confirm\n";
  txt += "- BOOT double: back\n";
  txt += "- PWR short: prev / mode\n";
  txt += "- Hold PWR: power off\n";
  return s;
}

const App aboutApp = {
  "about", aboutCreateReal, aboutDestroy, nullptr, nullptr,
  aboutDraw, aboutEvent, 0
};
