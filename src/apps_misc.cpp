#include "apps.h"
#include "ui.h"
#include "config.h"
#include "power.h"
#include "net.h"
#include "store.h"
#include "keyboard.h"
#include <time.h>
#include <stdio.h>
#include <stdlib.h>

// ============================== 时钟 ==============================
struct ClockState { int lastMin = -1; };

static void* clockCreate() { return new ClockState(); }
static void  clockDestroy(void* s) { delete (ClockState*)s; }

static void clockDraw(void*, Canvas& c) {
  time_t now = time(nullptr);
  struct tm t;
  localtime_r(&now, &t);

  char hm[12], date[48];
  snprintf(hm, sizeof(hm), "%02d:%02d", t.tm_hour, t.tm_min);
  static const char* wd[] = {"周日", "周一", "周二", "周三", "周四", "周五", "周六"};
  snprintf(date, sizeof(date), "%04d年%02d月%02d日  %s",
           t.tm_year + 1900, t.tm_mon + 1, t.tm_mday, wd[t.tm_wday % 7]);

  c.fillScreen(0);
  // 极简大时间 + 日期 + 状态摘要
  txtCenter(c, SCR_W / 2, 100, hm, TF_HUGE);
  String ds = txtEllipsize(c, String(date), 184, TF_BODY);
  txtCenter(c, SCR_W / 2, 134, ds.c_str(), TF_BODY);

  char st[40];
  snprintf(st, sizeof(st), "电量 %u%%   %s", (unsigned)powerBatteryPercent(),
           powerCharging() ? "充电中" : (netConnected() ? "WiFi 已连接" : "离线"));
  txtCenter(c, SCR_W / 2, 176, st, TF_SMALL);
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

// ============================== 秒表 ==============================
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
  txtCenter(c, SCR_W / 2, 86, buf, TF_HUGE);

  // 两个描边按钮（避免大面积黑色填充造成残影）
  c.drawRoundRect(12, 106, 84, 38, UI_RADIUS, 1);
  txtCenter(c, 54, 130, s->running ? "暂停" : "开始", TF_MID);
  c.drawRoundRect(104, 106, 84, 38, UI_RADIUS, 1);
  txtCenter(c, 146, 130, "重置", TF_BODY);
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
  if (e.type == Event::KEY) return swToggle(s);
  if (e.type == Event::TAP) {
    if (e.y >= 104 && e.y <= 146) {
      if (e.x >= 10 && e.x < 100) return swToggle(s);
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

// ============================== 电量 ==============================
struct BattState { uint8_t pct = 0; uint16_t mv = 0; bool chg = false; };

static void battRefresh(BattState* s) {
  s->mv = powerBatteryMilliVolts();
  s->pct = powerBatteryPercent();
  s->chg = powerCharging();
}

static void battDraw(void* p, Canvas& c) {
  BattState* s = (BattState*)p;
  c.fillScreen(0);

  char big[8], vt[24];
  snprintf(big, sizeof(big), "%u%%", (unsigned)s->pct);
  snprintf(vt, sizeof(vt), "%u.%02u V    %u mV", (unsigned)(s->mv / 1000),
           (unsigned)((s->mv % 1000) / 10), (unsigned)s->mv);
  txtCenter(c, SCR_W / 2, 62, big, TF_HUGE);
  txtCenter(c, SCR_W / 2, 86, vt, TF_BODY);

  // 大电池
  int x = 30, y = 98, w = 130, h = 38;
  c.drawRoundRect(x, y, w, h, UI_RADIUS, 1);
  c.fillRoundRect(x + 2, y + 2, w - 4, h - 4, 3, 0);
  c.drawRoundRect(x + 2, y + 2, w - 4, h - 4, UI_RADIUS, 1);
  c.fillRect(x + w, y + 11, 5, h - 22, 1);
  int inner = w - 10;
  int fill = inner * (int)s->pct / 100;
  if (fill > 0) c.fillRoundRect(x + 5, y + 5, fill, h - 10, 3, 1);

  if (s->chg) {
    // 充电闪电（网络图标包）
    uiIconScaled(c, IC_BOLT, x + w / 2 - 10, y + 8, 20, (fill > inner / 2) ? 0 : 1);
    txtCenter(c, SCR_W / 2, 158, "充电中", TF_BODY);
  } else {
    txtCenter(c, SCR_W / 2, 158, "使用电池", TF_BODY);
  }
}

static void* battCreate() {
  BattState* s = new BattState();
  battRefresh(s);
  return s;
}
static void battDestroy(void* p) { delete (BattState*)p; }

static bool battEvent(void* p, const Event& e) {
  BattState* s = (BattState*)p;
  if (e.type == Event::TAP || e.type == Event::KEY) {
    battRefresh(s);
    return true;
  }
  if (e.type == Event::TICK) {
    BattState n;
    battRefresh(&n);
    if (n.pct == s->pct && n.chg == s->chg && abs((int)n.mv - (int)s->mv) < 10) return false;
    *s = n;
    return true;
  }
  return false;
}

const App batteryApp = {
  "battery", battCreate, battDestroy, nullptr, nullptr,
  battDraw, battEvent, 1000
};

// =============================== 关机 / 定时关机 ===============================
struct PowerState { uint32_t lastRem = 0xFFFFFFFFu; };
static void* powerCreate() { return new PowerState(); }
static void  powerDestroy(void* p) { delete (PowerState*)p; }

static void powerDraw(void*, Canvas& c) {
  c.fillScreen(0);
  c.drawRoundRect(38, 80, 124, 44, UI_RADIUS, 1);
  txtCenter(c, SCR_W / 2, 107, "立即关机", TF_BODY);
  // 定时关机快捷选项（30 分钟 / 1 小时 / 2 小时）
  const int16_t xs[3] = {8, 70, 132};
  const uint32_t ms[3] = {30u, 60u, 120u};
  const char* labels[3] = {"30分", "1小时", "2小时"};
  uint32_t cur = powerShutdownMinutes();
  for (int i = 0; i < 3; i++) {
    bool on = (cur == ms[i]);
    if (on) c.fillRoundRect(xs[i], 140, 60, 34, UI_RADIUS, 1);
    else    c.drawRoundRect(xs[i], 140, 60, 34, UI_RADIUS, 1);
    txtCenter(c, xs[i] + 30, 162, labels[i], TF_SMALL, on ? 0 : 1);
  }
  if (cur > 0) {
    uint32_t rem = powerShutdownRemainingMs() / 60000UL;
    char buf[32];
    snprintf(buf, sizeof(buf), "定时关机 剩余 %lu 分", (unsigned long)(rem + 1));
    txtCenter(c, SCR_W / 2, 194, buf, TF_SMALL);
  }
}

static bool powerEvent(void* p, const Event& e) {
  PowerState* s = (PowerState*)p;
  if (e.type == Event::TICK) {
    uint32_t rem = powerShutdownRemainingMs() / 60000UL;
    if (rem == s->lastRem) return false;
    s->lastRem = rem;
    return true;
  }
  if (e.type == Event::TAP) {
    if (e.y >= 76 && e.y <= 128) { g_powerOffReq = true; return true; }
    if (e.y >= 136 && e.y <= 178) {
      uint32_t mins = (e.x < 70) ? 30u : ((e.x < 132) ? 60u : 120u);
      powerSetShutdownMinutes(powerShutdownMinutes() == mins ? 0 : mins);
      s->lastRem = 0xFFFFFFFFu;
      return true;
    }
  }
  return false;
}

const App powerApp = {
  "power", powerCreate, powerDestroy, nullptr, nullptr,
  powerDraw, powerEvent, 15000
};

// =============================== 关于 ===============================
struct AboutState {
  ScrollView view;
  String text;
  bool wrapped = false;
};

static void aboutDestroy(void* p) { delete (AboutState*)p; }

static void* aboutCreate() {
  AboutState* s = new AboutState();
  time_t now = time(nullptr);
  struct tm t;
  localtime_r(&now, &t);
  char ts[64];
  snprintf(ts, sizeof(ts), "%04d-%02d-%02d %02d:%02d",
           t.tm_year + 1900, t.tm_mon + 1, t.tm_mday, t.tm_hour, t.tm_min);
  String txt;
  txt.reserve(1200);
  txt += "Activitized ePaper\n";
  txt += "ESP32-S3 200x200 墨水屏\n\n";
  txt += String("时间: ") + ts + "\n";
  txt += String("内存: ") + String((unsigned)(ESP.getFreeHeap() / 1024)) + " KB\n";
  txt += String("PSRAM: ") + String((unsigned)(ESP.getPsramSize() / 1024)) + " KB\n";
  txt += String("Flash: ") + String((unsigned)(ESP.getFlashChipSize() / 1024)) + " KB\n";
  if (sdReady()) txt += String("SD: ") + String((unsigned long)sdSizeMB()) + " MB\n";
  else txt += "SD: " + String(sdStatusText()) + "\n";
  if (netConnected()) txt += String("WiFi: ") + netIP() + "\n";
  else txt += "WiFi: 未连接\n";
  txt += String("TOTP 令牌: ") + String(totpCount()) + "\n";
  txt += String("电量: ") + String((unsigned)powerBatteryPercent()) + "%\n\n";

  txt += "SD 卡文件（根目录）\n";
  txt += "totp.txt: 令牌，每行 Issuer:Secret 或 otpauth://...\n";
  txt += "notes.txt: 笔记\n";
  txt += "readme.txt: 阅读器文本\n";
  txt += "music/: 本地音乐与缓存\n";
  txt += "icons.bin: 网络图标包缓存（8400B）\n";
  txt += "screensaver.bin: 屏保位图（200x200 1-bit，5000 字节）\n";
  txt += "id_ed25519: 远程 SSH 私钥（远程里选择）\n";
  txt += "注意: SD 卡需为 FAT32（不支持 exFAT/NTFS）\n\n";

  txt += "操作说明\n";
  txt += "触摸: 点击/滑动\n";
  txt += "BOOT 单击: 上一控件/向上翻页（输入模式: 字符种类）\n";
  txt += "BOOT 双击: 返回（输入模式: 关闭键盘）\n";
  txt += "BOOT 长按: 输入模式下提交\n";
  txt += "PWR 单击: 下一控件/向下翻页（输入模式: 编辑菜单）\n";
  txt += "PWR 双击: 确定（输入模式: 中文候选翻页）\n";
  txt += "PWR 长按 1.5s: 关机\n";
  txt += "网络: 全部 HTTPS，带全局缓存；图标取自网络\n";
  txt += "GitHub / 邮件: 见设置\n";
  txt += "远程: SSH / ADB / NC；SSH 可选 SD 私钥\n";
  txt += "AI: OpenAI 兼容 API（DeepSeek 等，见设置）\n";
  txt += "定时关机: 电源页选择 30分/1小时/2小时\n";
  txt += "屏保: 无操作 60s 自动进入，触摸/按键唤醒\n";
  txt += "输入法: 4x3 网格，支持中文拼音与语音输入\n";
  s->text = txt;
  return s;
}

static void aboutDraw(void* p, Canvas& c) {
  AboutState* s = (AboutState*)p;
  c.fillScreen(0);
  if (!s->wrapped) {
    s->view.wrap(c, s->text, 182, TF_SMALL);
    s->wrapped = true;
  }
  s->view.draw(c, 8, 16, 192, 182, 15, TF_SMALL);
}

static bool aboutEvent(void* p, const Event& e) {
  AboutState* s = (AboutState*)p;
  if (e.type == Event::SWIPE) {
    s->view.scrollBy(e.dy < 0 ? 4 : -4);
    return true;
  }
  if (e.type == Event::TAP) {
    if (e.y > 128) s->view.scrollBy(5); else s->view.scrollBy(-5);
    return true;
  }
  if (e.type == Event::KEY)  { s->view.scrollBy(-5); return true; }   // BOOT 向上
  if (e.type == Event::KEY2) { s->view.scrollBy(5);  return true; }   // PWR 向下
  return false;
}

const App aboutApp = {
  "about", aboutCreate, aboutDestroy, nullptr, nullptr,
  aboutDraw, aboutEvent, 0
};
