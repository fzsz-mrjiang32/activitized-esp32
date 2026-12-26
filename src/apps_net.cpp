#include "apps.h"
#include "ui.h"
#include "config.h"
#include "net.h"
#include "store.h"
#include "keyboard.h"
#include <time.h>
#include <stdio.h>

// ================================ WiFi ================================
enum WState : uint8_t { WS_SCAN, WS_LIST, WS_KEY, WS_SSID, WS_CONNECT, WS_RESULT };

struct WifiState {
  WState st = WS_SCAN;
  NetScanItem items[12];
  int n = 0;
  int first = 0;
  String ssid, pass;
  String notice, notice2;
  SoftKeyboard kb;
};

static const int WL_Y0 = 40, WL_RH = 22, WL_ROWS = 6;

static void* wifiCreate() {
  WifiState* s = new WifiState();
  s->st = WS_SCAN;
  return s;
}

static void wifiDestroy(void* p) { delete (WifiState*)p; }

static void wifiDrawList(WifiState* s, Canvas& c) {
  int total = s->n + 1;   // 最后一项：手动输入 SSID
  if (s->first > total - WL_ROWS) s->first = total > WL_ROWS ? total - WL_ROWS : 0;
  if (s->first < 0) s->first = 0;

  for (int i = 0; i < WL_ROWS; i++) {
    int idx = s->first + i;
    if (idx >= total) break;
    int y = WL_Y0 + i * WL_RH;
    if (idx == s->n) {
      uiText(c, 10, y + 15, "+ Manual SSID", &FreeSans9pt7b);
      c.drawLine(8, y + WL_RH - 2, 192, y + WL_RH - 2, 1);
      continue;
    }
    const NetScanItem& it = s->items[idx];
    String shown = uiEllipsize(c, it.ssid, 132, &FreeSans9pt7b);
    uiText(c, 10, y + 15, shown.c_str(), &FreeSans9pt7b);

    // 信号格 4 格
    int lv = it.rssi > -60 ? 4 : it.rssi > -70 ? 3 : it.rssi > -80 ? 2 : 1;
    for (int b = 0; b < 4; b++) {
      int bh = 3 + b * 3;
      int bx = 148 + b * 4, by = y + 16 - bh;
      if (b < lv) c.fillRect(bx, by, 2, bh, 1);
      else c.drawRect(bx, by, 2, bh, 1);
    }
    // 加密标记（小锁）
    if (it.enc) {
      c.fillRect(176, y + 8, 8, 6, 1);
      c.drawRect(178, y + 4, 4, 4, 1);
      c.drawLine(179, y + 5, 179, y + 7, 1);
      c.drawLine(181, y + 5, 181, y + 7, 1);
    }
    // 已保存标记
    String ss, sp;
    if (netGetSaved(ss, sp) && ss == it.ssid) {
      c.fillCircle(188, y + 10, 2, 1);
    }
    c.drawLine(8, y + WL_RH - 2, 192, y + WL_RH - 2, 1);
  }
  if (s->n == 0) {
    uiCenter(c, SCR_W / 2, 62, "No networks found", &FreeSans9pt7b);
  }
  // 滚动指示
  if (total > WL_ROWS) {
    c.drawRect(195, WL_Y0, 3, WL_ROWS * WL_RH, 1);
    int th = WL_ROWS * WL_RH * WL_ROWS / total;
    if (th < 8) th = 8;
    int maxFirst = total - WL_ROWS;
    int ty = WL_Y0 + (WL_ROWS * WL_RH - th) * s->first / (maxFirst > 0 ? maxFirst : 1);
    c.fillRect(195, ty, 3, th, 1);
  }
  uiCenter(c, SCR_W / 2, 190, "BOOT/PWR scroll  2xBOOT back", nullptr, 1);
}

static void wifiDraw(void* p, Canvas& c) {
  WifiState* s = (WifiState*)p;
  c.fillScreen(0);

  if (s->st == WS_KEY || s->st == WS_SSID) {
    s->kb.draw(c);
    return;
  }

  String title = "WiFi";
  if (netConnected()) title += " " + netIP();
  uiTitle(c, uiEllipsize(c, title, 188, &FreeSans9pt7b).c_str());

  if (s->st == WS_SCAN) {
    uiCenter(c, SCR_W / 2, 100, "Scanning networks...", &FreeSans9pt7b);
    uiCenter(c, SCR_W / 2, 122, "please wait", nullptr, 1);
    return;
  }
  if (s->st == WS_CONNECT) {
    uiCenter(c, SCR_W / 2, 88, "Connecting...", &FreeSans12pt7b);
    String ss = s->ssid;
    uiCenter(c, SCR_W / 2, 112, uiEllipsize(c, ss, 180, &FreeSans9pt7b).c_str(), &FreeSans9pt7b);
    uiCenter(c, SCR_W / 2, 136, "this can take ~10s", nullptr, 1);
    return;
  }
  if (s->st == WS_RESULT) {
    uiCenter(c, SCR_W / 2, 84, s->notice.c_str(), &FreeSans12pt7b);
    if (netConnected()) {
      String ip = "IP: " + netIP();
      uiCenter(c, SCR_W / 2, 112, ip.c_str(), &FreeSans9pt7b);
      char r[24];
      snprintf(r, sizeof(r), "RSSI: %d dBm", netRSSI());
      uiCenter(c, SCR_W / 2, 132, r, &FreeSans9pt7b);
      uiCenter(c, SCR_W / 2, 152, "time will sync automatically", nullptr, 1);
    } else if (s->notice2.length()) {
      uiCenter(c, SCR_W / 2, 108, s->notice2.c_str(), &FreeSans9pt7b);
    }
    uiCenter(c, SCR_W / 2, 180, "tap to continue", nullptr, 1);
    return;
  }
  wifiDrawList(s, c);
}

static bool wifiStartConnect(WifiState* s, const String& ssid, const String& pass) {
  s->ssid = ssid;
  s->pass = pass;
  if (!netBeginConnect(ssid, pass)) {
    s->st = WS_RESULT;
    s->notice = "Invalid SSID";
    s->notice2 = "";
    return true;
  }
  s->st = WS_CONNECT;
  return true;
}

static bool wifiEvent(void* p, const Event& e) {
  WifiState* s = (WifiState*)p;

  if (e.type == Event::BACK) {
    if (s->st == WS_KEY || s->st == WS_SSID) {
      s->kb.close();
      s->st = WS_LIST;
      return true;
    }
    return false;
  }

  if (s->st == WS_KEY || s->st == WS_SSID) {
    int r = 0;
    if (e.type == Event::TAP)        r = s->kb.handleTap(e.x, e.y);
    else if (e.type == Event::SWIPE) r = s->kb.handleSwipe(e.dx, e.dy);
    else if (e.type == Event::KEY)   r = s->kb.handleConfirm();     // BOOT 单击
    else if (e.type == Event::KEY2)  r = s->kb.handleBackspace();   // PWR 短按
    else return false;
    if (r == 2) {
      String val = String(s->kb.text());
      s->kb.close();
      if (s->st == WS_SSID) {
        if (val.length() == 0) { s->st = WS_LIST; return true; }
        s->ssid = val;
        s->pass = "";              // 手动输入的 SSID 不能沿用上一次的密码
        s->st = WS_KEY;
        String t = "PASS: " + val;
        s->kb.open(t.c_str(), "", 40, true);
        return true;
      }
      // 密码确认
      s->pass = val;
      return wifiStartConnect(s, s->ssid, s->pass);
    }
    return r == 1;
  }

  if (e.type == Event::TICK) {
    if (s->st == WS_SCAN) {
      s->n = netScan(s->items, 12);
      // 按信号强度排序（简单冒泡）
      for (int i = 1; i < s->n; i++) {
        NetScanItem k = s->items[i];
        int j = i - 1;
        while (j >= 0 && s->items[j].rssi < k.rssi) { s->items[j + 1] = s->items[j]; j--; }
        s->items[j + 1] = k;
      }
      s->first = 0;
      s->st = WS_LIST;
      return true;
    }
    if (s->st == WS_CONNECT) {
      if (!netConnecting()) {
        int res = netConnectResult();
        if (res == 2) {
          s->notice = "Connected!";
          s->notice2 = "";
        } else {
          s->notice = "Connect failed";
          s->notice2 = "check password / signal";
        }
        s->st = WS_RESULT;
        return true;
      }
      return false;
    }
    return false;
  }

  if (s->st == WS_RESULT) {
    if (e.type == Event::TAP) {
      s->st = WS_LIST;
      return true;
    }
    return false;
  }

  if (s->st == WS_SCAN) {
    return false;
  }

  // LIST
  if (e.type == Event::SWIPE) {
    int step = e.dy < 0 ? 2 : -2;
    int total = s->n + 1;
    int maxFirst = total > WL_ROWS ? total - WL_ROWS : 0;
    s->first = constrain(s->first + step, 0, maxFirst);
    return true;
  }
  if (e.type == Event::KEY || e.type == Event::KEY2) {
    int step = (e.type == Event::KEY) ? 2 : -2;
    int total = s->n + 1;
    int maxFirst = total > WL_ROWS ? total - WL_ROWS : 0;
    s->first = constrain(s->first + step, 0, maxFirst);
    return true;
  }
  if (e.type == Event::TAP) {
    if (e.y < WL_Y0) return false;
    int row = (e.y - WL_Y0) / WL_RH;
    if (row >= WL_ROWS) return false;
    int idx = s->first + row;
    int total = s->n + 1;
    if (idx < 0 || idx >= total) return false;
    if (idx == s->n) {
      s->st = WS_SSID;
      s->kb.open("NETWORK NAME", "", 32, false);
      return true;
    }
    const NetScanItem& it = s->items[idx];
    String savedS, savedP;
    if (netGetSaved(savedS, savedP) && savedS == it.ssid) {
      return wifiStartConnect(s, it.ssid, savedP);
    }
    s->ssid = it.ssid;
    s->pass = "";
    s->st = WS_KEY;
    String t = "PASS: " + it.ssid;
    s->kb.open(t.c_str(), "", 40, true);
    return true;
  }
  return false;
}

const App wifiApp = {
  "wifi", wifiCreate, wifiDestroy, nullptr, nullptr,
  wifiDraw, wifiEvent, 200
};

// ================================ Sync ================================
enum SyncState : uint8_t { SY_IDLE, SY_WORKING, SY_DONE };

struct SyncSt {
  SyncState st = SY_IDLE;
  bool ok = false;
  int lastMin = -1;
};

static void* syncCreate() { return new SyncSt(); }
static void syncDestroy(void* p) { delete (SyncSt*)p; }

static void syncDraw(void* p, Canvas& c) {
  SyncSt* s = (SyncSt*)p;
  c.fillScreen(0);
  uiTitle(c, "Time Sync");

  if (netConnected()) {
    String l1 = "WiFi: connected";
    String l2 = netIP();
    uiCenter(c, SCR_W / 2, 50, l1.c_str(), nullptr, 1);
    uiCenter(c, SCR_W / 2, 62, l2.c_str(), &FreeSans9pt7b);
  } else {
    uiCenter(c, SCR_W / 2, 54, "WiFi offline", &FreeSans9pt7b);
    uiCenter(c, SCR_W / 2, 68, "connect in WiFi app first", nullptr, 1);
  }

  time_t now = time(nullptr);
  struct tm lt;
  localtime_r(&now, &lt);
  char hm[12], date[32];
  snprintf(hm, sizeof(hm), "%02d:%02d", lt.tm_hour, lt.tm_min);
  snprintf(date, sizeof(date), "%04d-%02d-%02d", lt.tm_year + 1900, lt.tm_mon + 1, lt.tm_mday);
  uiCenter(c, SCR_W / 2, 112, hm, &FreeSansBold24pt7b);
  uiCenter(c, SCR_W / 2, 132, date, &FreeSans9pt7b);

  if (s->st == SY_WORKING) {
    uiCenter(c, SCR_W / 2, 150, "Syncing NTP...", &FreeSans9pt7b);
  } else if (s->st == SY_DONE) {
    uiCenter(c, SCR_W / 2, 150, s->ok ? "Synced OK! RTC updated" : "Sync failed",
             &FreeSans9pt7b);
  } else {
    uiCenter(c, SCR_W / 2, 150, netSynced() ? "Auto NTP synced" : "Tap SYNC NOW",
             &FreeSans9pt7b);
  }
  uiButton(c, 36, 164, 128, 26, "SYNC NOW", true);
  uiCenter(c, SCR_W / 2, 190, "2xBOOT: back", nullptr, 1);
}

static bool syncEvent(void* p, const Event& e) {
  SyncSt* s = (SyncSt*)p;
  if (e.type == Event::KEY) {      // BOOT 单击 = SYNC NOW
    if (s->st == SY_WORKING) return false;
    if (!netConnected()) { s->st = SY_DONE; s->ok = false; return true; }
    s->st = SY_WORKING;
    return true;
  }
  if (e.type == Event::TAP) {
    if (s->st == SY_WORKING) return false;
    if (e.y >= 158) {
      if (!netConnected()) {
        s->st = SY_DONE; s->ok = false;
        return true;
      }
      s->st = SY_WORKING;
      return true;   // 先画 Syncing... 再在 TICK 里阻塞对时
    }
    return false;
  }
  if (e.type == Event::TICK) {
    if (s->st == SY_WORKING) {
      s->ok = netSyncTime(8000);
      s->st = SY_DONE;
      s->lastMin = -1;
      return true;
    }
    int m = (int)(time(nullptr) / 60);
    if (m == s->lastMin) return false;
    s->lastMin = m;
    return true;
  }
  return false;
}

const App syncApp = {
  "sync", syncCreate, syncDestroy, nullptr, nullptr,
  syncDraw, syncEvent, 300
};

// ============================== Settings ==============================
struct SetState {
  String msg;
  int sel = 0;
};

static void* setCreate() { return new SetState(); }
static void setDestroy(void* p) { delete (SetState*)p; }

static const char* kSetItems[6] = {"WiFi", "Sync time", "Change PIN", "Touch Cal", "About", "Power off"};
static const int ST_Y0 = 40, ST_RH = 24, ST_H = 21;

static void setDraw(void* p, Canvas& c) {
  SetState* s = (SetState*)p;
  c.fillScreen(0);
  uiTitle(c, "Settings");
  for (int i = 0; i < 6; i++) {
    int y = ST_Y0 + i * ST_RH;
    bool sel = (i == s->sel);
    if (sel) c.fillRoundRect(10, y, 180, ST_H, 4, 1);
    else     c.drawRoundRect(10, y, 180, ST_H, 4, 1);
    c.setTextColor(sel ? 0 : 1);
    c.setFont(&FreeSans9pt7b);
    c.setCursor(20, y + 15);
    c.print(kSetItems[i]);
    c.setTextColor(1);
    // 右侧箭头
    c.drawLine(176, y + 7, 180, y + 10, sel ? 0 : 1);
    c.drawLine(180, y + 10, 176, y + 13, sel ? 0 : 1);
  }
  if (s->msg.length()) {
    uiCenter(c, SCR_W / 2, 187, s->msg.c_str(), nullptr, 1);
  } else {
    uiCenter(c, SCR_W / 2, 187, "BOOT: open  PWR: next", nullptr, 1);
  }
}

static void setActivate(SetState* s, int idx) {
  switch (idx) {
    case 0: mgr.push(&wifiApp); break;
    case 1: mgr.push(&syncApp); break;
    case 2:
      authPinClear();
      s->msg = "PIN cleared";
      break;
    case 3: mgr.push(&touchCalApp); break;
    case 4: mgr.push(&aboutApp); break;
    case 5: g_powerOffReq = true; break;
  }
}

static bool setEvent(void* p, const Event& e) {
  SetState* s = (SetState*)p;
  if (e.type == Event::KEY) {          // BOOT 单击：打开当前高亮项
    s->msg = "";
    setActivate(s, s->sel);
    return true;
  }
  if (e.type == Event::KEY2) {         // PWR 短按：下一项
    s->sel = (s->sel + 1) % 6;
    return true;
  }
  if (e.type != Event::TAP) return false;
  if (e.y < ST_Y0 || e.y >= ST_Y0 + 6 * ST_RH) return false;
  int idx = (e.y - ST_Y0) / ST_RH;
  if (e.y - (ST_Y0 + idx * ST_RH) >= ST_H) return false;
  s->sel = idx;
  s->msg = "";
  setActivate(s, idx);
  return true;
}

const App settingsApp = {
  "settings", setCreate, setDestroy, nullptr, nullptr,
  setDraw, setEvent, 0
};
