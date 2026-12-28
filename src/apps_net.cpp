#include "apps.h"
#include "ui.h"
#include "config.h"
#include "net.h"
#include "store.h"
#include "keyboard.h"
#include "component.h"
#include "httpcache.h"
#include "screensaver.h"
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

static const int WL_Y0 = 33, WL_RH = 24, WL_ROWS = 6;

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

  // 顶部状态行（点这里重新扫描）
  String top = netConnected() ? (String("已连接 ") + netIP()) : String("未连接");
  top = txtEllipsize(c, top, 156, TF_SMALL);
  txtDraw(c, 6, 27, top.c_str(), TF_SMALL);
  txtRight(c, 194, 27, "扫描", TF_SMALL);
  c.drawLine(0, 30, SCR_W - 1, 30, 1);

  for (int i = 0; i < WL_ROWS; i++) {
    int idx = s->first + i;
    if (idx >= total) break;
    int y = WL_Y0 + i * WL_RH;
    if (idx == s->n) {
      txtDraw(c, 10, y + 17, "+ 手动输入网络", TF_BODY);
      c.drawLine(8, y + WL_RH - 2, 192, y + WL_RH - 2, 1);
      continue;
    }
    const NetScanItem& it = s->items[idx];
    int16_t nameW = it.enc ? 108 : 124;
    String shown = txtEllipsize(c, it.ssid, nameW, TF_BODY);
    txtDraw(c, 10, y + 17, shown.c_str(), TF_BODY);

    // 信号格 4 格
    int lv = it.rssi > -55 ? 4 : it.rssi > -67 ? 3 : it.rssi > -78 ? 2 : 1;
    for (int b = 0; b < 4; b++) {
      int bh = 4 + b * 2;
      int bx = 142 + b * 4, by = y + 20 - bh;
      if (b < lv) c.fillRect(bx, by, 3, bh, 1);
      else        c.drawRect(bx, by, 3, bh, 1);
    }
    // 加密标记（小锁）
    if (it.enc) {
      c.fillRect(176, y + 10, 8, 6, 1);
      c.drawRect(178, y + 5, 4, 5, 1);
    }
    // 已保存标记
    String ss, sp;
    if (netGetSaved(ss, sp) && ss == it.ssid) {
      c.fillCircle(189, y + 12, 2, 1);
    }
    c.drawLine(8, y + WL_RH - 2, 192, y + WL_RH - 2, 1);
  }
  if (s->n == 0) {
    txtCenter(c, SCR_W / 2, 104, "未找到网络", TF_BODY);
    txtCenter(c, SCR_W / 2, 128, "点顶部「扫描」重试", TF_SMALL);
  }
  // 滚动指示
  if (total > WL_ROWS) {
    c.drawRect(196, WL_Y0, 3, WL_ROWS * WL_RH, 1);
    int th = WL_ROWS * WL_RH * WL_ROWS / total;
    if (th < 8) th = 8;
    int maxFirst = total - WL_ROWS;
    int ty = WL_Y0 + (WL_ROWS * WL_RH - th) * s->first / (maxFirst > 0 ? maxFirst : 1);
    c.fillRect(196, ty, 3, th, 1);
  }
  txtCenter(c, SCR_W / 2, 193, "点按连接 · 顶部重扫 · 按键翻页", TF_SMALL);
}

static void wifiDraw(void* p, Canvas& c) {
  WifiState* s = (WifiState*)p;
  c.fillScreen(0);

  if (s->st == WS_KEY || s->st == WS_SSID) {
    s->kb.draw(c);
    return;
  }

  if (s->st == WS_SCAN) {
    txtCenter(c, SCR_W / 2, 90, "正在扫描网络...", TF_BODY);
    txtCenter(c, SCR_W / 2, 114, "请稍候（约 2-3 秒）", TF_SMALL);
    return;
  }
  if (s->st == WS_CONNECT) {
    txtCenter(c, SCR_W / 2, 80, "正在连接...", TF_MID);
    String ss = txtEllipsize(c, s->ssid, 180, TF_BODY);
    txtCenter(c, SCR_W / 2, 108, ss.c_str(), TF_BODY);
    txtCenter(c, SCR_W / 2, 132, "大约需要 10 秒", TF_SMALL);
    return;
  }
  if (s->st == WS_RESULT) {
    txtCenter(c, SCR_W / 2, 78, s->notice.c_str(), TF_MID);
    if (netConnected()) {
      String ip = "IP  " + netIP();
      txtCenter(c, SCR_W / 2, 108, ip.c_str(), TF_BODY);
      char r[32];
      snprintf(r, sizeof(r), "信号 %d dBm", netRSSI());
      txtCenter(c, SCR_W / 2, 130, r, TF_SMALL);
      txtCenter(c, SCR_W / 2, 150, "时间将自动同步", TF_SMALL);
    } else if (s->notice2.length()) {
      txtCenter(c, SCR_W / 2, 108, s->notice2.c_str(), TF_SMALL);
    }
    txtCenter(c, SCR_W / 2, 180, netConnected() ? "点按返回列表" : "点按重新扫描", TF_SMALL);
    return;
  }
  wifiDrawList(s, c);
}

static bool wifiStartConnect(WifiState* s, const String& ssid, const String& pass) {
  s->ssid = ssid;
  s->pass = pass;
  if (!netBeginConnect(ssid, pass)) {
    s->st = WS_RESULT;
    s->notice = "名称无效";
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
    int r = s->kb.handleEvent(e);
    if (r == 2) {
      String val = String(s->kb.text());
      s->kb.close();
      if (s->st == WS_SSID) {
        if (val.length() == 0) { s->st = WS_LIST; return true; }
        s->ssid = val;
        s->pass = "";              // 手动输入的 SSID 不能沿用上一次的密码
        s->st = WS_KEY;
        s->kb.open("密码", "", 40, true);
        return true;
      }
      // 密码确认
      s->pass = val;
      return wifiStartConnect(s, s->ssid, s->pass);
    }
    if (r < 0) { s->kb.close(); s->st = WS_LIST; return true; }
    return r != 0;
  }

  if (e.type == Event::TICK) {
    if (s->st == WS_SCAN) {
      s->n = netScan(s->items, 12);
      if (s->n < 0) s->n = 0;
      Serial.printf("[wifi] ui scan result n=%d\n", s->n);
      // 按信号强度排序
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
          s->notice = "连接成功";
          s->notice2 = "";
        } else {
          s->notice = "连接失败";
          s->notice2 = "请检查密码或信号";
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
      s->st = netConnected() ? WS_LIST : WS_SCAN;   // 失败后直接重扫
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
    // 列表模式：BOOT 向上翻，PWR 向下翻；没扫到网络时按任意键重新扫描
    if (s->n == 0) { s->st = WS_SCAN; return true; }
    int step = (e.type == Event::KEY) ? -2 : 2;
    int total = s->n + 1;
    int maxFirst = total > WL_ROWS ? total - WL_ROWS : 0;
    s->first = constrain(s->first + step, 0, maxFirst);
    return true;
  }
  if (e.type == Event::TAP) {
    // 顶部状态行（含右侧「扫描」）= 重新扫描
    if (e.y >= 15 && e.y < WL_Y0) { s->st = WS_SCAN; return true; }
    if (e.y < WL_Y0) return false;
    if (s->n == 0 && e.y >= WL_Y0 + WL_RH) { s->st = WS_SCAN; return true; }
    int row = (e.y - WL_Y0) / WL_RH;
    if (row >= WL_ROWS) return false;
    int idx = s->first + row;
    int total = s->n + 1;
    if (idx < 0 || idx >= total) return false;
    if (idx == s->n) {
      s->st = WS_SSID;
      s->kb.open("网络名称", "", 32, false);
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
    s->kb.open("密码", "", 40, true);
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

  if (netConnected()) {
    txtCenter(c, SCR_W / 2, 28, "WiFi 已连接", TF_SMALL);
    String ip = netIP();
    txtCenter(c, SCR_W / 2, 46, ip.c_str(), TF_BODY);
  } else {
    txtCenter(c, SCR_W / 2, 34, "WiFi 未连接", TF_BODY);
    txtCenter(c, SCR_W / 2, 54, "请先在 WiFi 应用中连接", TF_SMALL);
  }

  time_t now = time(nullptr);
  struct tm lt;
  localtime_r(&now, &lt);
  char hm[12], date[40];
  snprintf(hm, sizeof(hm), "%02d:%02d", lt.tm_hour, lt.tm_min);
  snprintf(date, sizeof(date), "%04d-%02d-%02d", lt.tm_year + 1900, lt.tm_mon + 1, lt.tm_mday);
  txtCenter(c, SCR_W / 2, 106, hm, TF_HUGE);
  txtCenter(c, SCR_W / 2, 128, date, TF_BODY);

  if (s->st == SY_WORKING) {
    txtCenter(c, SCR_W / 2, 150, "正在同步 NTP...", TF_SMALL);
  } else if (s->st == SY_DONE) {
    txtCenter(c, SCR_W / 2, 150, s->ok ? "同步成功，已更新 RTC" : "同步失败", TF_SMALL);
  } else {
    txtCenter(c, SCR_W / 2, 150, netSynced() ? "已自动 NTP 对时" : "点按下方按钮同步", TF_SMALL);
  }
  c.drawRoundRect(40, 160, 120, 26, 6, 1);
  txtCenter(c, SCR_W / 2, 178, "立即同步", TF_BODY);
  txtCenter(c, SCR_W / 2, 196, "BOOT 也可同步", TF_SMALL);
}

static bool syncEvent(void* p, const Event& e) {
  SyncSt* s = (SyncSt*)p;
  if (e.type == Event::KEY) {      // BOOT 单击 = 立即同步
    if (s->st == SY_WORKING) return false;
    if (!netConnected()) { s->st = SY_DONE; s->ok = false; return true; }
    s->st = SY_WORKING;
    return true;
  }
  if (e.type == Event::TAP) {
    if (s->st == SY_WORKING) return false;
    if (e.y >= 154) {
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
// 声明式组件数组 + ComponentPanel 统一渲染/焦点分发。
// 布局可滚动（10 项，可见 8 行），BOOT=上一项，PWR=下一项，PWR 双击=确定。
static const int kSetCount = 10;
static const char* kSetItems[kSetCount] = {
  "WiFi 设置", "时间同步", "清除 PIN", "触摸校准", "SD 卡状态",
  "格式化 SD 卡", "清除网络缓存", "深度睡眠", "关于", "关机"
};
static const int ST_Y0 = 17, ST_RH = 22, ST_H = 20, ST_W = 186, ST_X = 4, ST_VIS = 8;
COMPONENT_ASSERT_TOUCHABLE(ST_W, ST_H);

struct SetState {
  String msg;
  int sel = 0;
  int first = 0;
  int confirm = -1;
  Button* btns[ST_VIS] = {nullptr};
  ComponentPanel panel;
};

static void setSync(SetState* s);

static void setDestroy(void* p) {
  SetState* s = (SetState*)p;
  for (int i = 0; i < ST_VIS; i++) delete s->btns[i];
  delete s;
}

static void setActivate(SetState* s, int idx);

static void* setCreate() {
  SetState* s = new SetState();
  for (int i = 0; i < ST_VIS; i++) {
    CBox b(ST_X, ST_Y0 + i * ST_RH, ST_W, ST_H);
    s->btns[i] = new Button(b, "", nullptr, (uint8_t)i, true, TF_SMALL, Button::ALIGN_LEFT);
    s->panel.add(s->btns[i]);
  }
  setSync(s);
  s->panel.focus(0);
  return s;
}

// 让焦点项始终落在可见窗口内
static void setEnsureVisible(SetState* s) {
  if (s->sel < 0) s->sel = 0;
  if (s->sel >= kSetCount) s->sel = kSetCount - 1;
  if (s->sel < s->first) s->first = s->sel;
  if (s->sel >= s->first + ST_VIS) s->first = s->sel - ST_VIS + 1;
  if (s->first < 0) s->first = 0;
  if (s->first > kSetCount - ST_VIS) s->first = kSetCount - ST_VIS;
}

// 同步可见按钮的标签/回调与焦点
static void setSync(SetState* s) {
  for (int i = 0; i < ST_VIS; i++) {
    int idx = s->first + i;
    if (!s->btns[i]) continue;
    if (idx < kSetCount) {
      s->btns[i]->setLabel(kSetItems[idx]);
      s->btns[i]->setCallback([s, idx]() { setActivate(s, idx); });
    } else {
      s->btns[i]->setLabel("");
      s->btns[i]->setCallback(nullptr);
    }
  }
  int fi = s->sel - s->first;
  if (fi >= 0 && fi < ST_VIS) s->panel.focus(fi);
}

static void setDraw(void* p, Canvas& c) {
  SetState* s = (SetState*)p;
  c.fillScreen(0);
  setSync(s);
  s->panel.draw(c);

  // 滚动箭头：顶部/底部还有内容时显示
  if (s->first > 0) {
    int ax = 194, ay = ST_Y0 + 8;
    c.drawLine(ax, ay + 4, ax + 3, ay, 1);
    c.drawLine(ax + 3, ay, ax + 6, ay + 4, 1);
  }
  if (s->first + ST_VIS < kSetCount) {
    int ax = 194, ay = ST_Y0 + ST_VIS * ST_RH - 10;
    c.drawLine(ax, ay, ax + 3, ay + 4, 1);
    c.drawLine(ax + 3, ay + 4, ax + 6, ay, 1);
  }
  // 当前选中项序号（第 x/10 项）
  char pos[16];
  snprintf(pos, sizeof(pos), "%d/%d", s->sel + 1, kSetCount);
  txtRight(c, 198, 12, pos, TF_SMALL);

  if (s->msg.length()) {
    String m = txtEllipsize(c, s->msg, 192, TF_SMALL);
    txtCenter(c, SCR_W / 2, 197, m.c_str(), TF_SMALL);
  } else {
    txtCenter(c, SCR_W / 2, 197, "BOOT上移 PWR下移 双击确定", TF_SMALL);
  }
}

static void setActivate(SetState* s, int idx) {
  if (idx < 0 || idx >= kSetCount) return;
  int prevConfirm = s->confirm;
  s->sel = idx;
  setEnsureVisible(s);
  s->confirm = -1;
  switch (idx) {
    case 0:
      s->msg = "";
      mgr.push(&wifiApp);
      break;
    case 1:
      s->msg = "";
      mgr.push(&syncApp);
      break;
    case 2:
      authPinClear();
      s->msg = "已清除 PIN";
      break;
    case 3:
      s->msg = "";
      mgr.push(&touchCalApp);
      break;
    case 4: {
      bool r = sdReady() ? true : sdRemount();
      if (r) {
        char b[48];
        snprintf(b, sizeof(b), "SD 已挂载 %lu MB", (unsigned long)sdSizeMB());
        s->msg = b;
      } else {
        s->msg = "SD 挂载失败（需 FAT32）";
      }
      break;
    }
    case 5:
      if (prevConfirm != 5) {
        s->confirm = 5;
        s->msg = "再按一次确认格式化（清空卡）";
      } else {
        bool ok = sdFormat();
        s->msg = ok ? "格式化完成，已挂载" : "格式化失败";
        totpLoadFromSD();
      }
      break;
    case 6:
      httpCacheClear();
      screensaverReload();
      s->msg = "网络缓存已清除";
      break;
    case 7:
      if (prevConfirm != 7) {
        s->confirm = 7;
        s->msg = "再按一次进入深度睡眠（PWR唤醒）";
      } else {
        g_deepSleepReq = true;
        s->msg = "正在进入深度睡眠...";
      }
      break;
    case 8:
      s->msg = "";
      mgr.push(&aboutApp);
      break;
    case 9:
      if (prevConfirm != 9) {
        s->confirm = 9;
        s->msg = "再按一次确认关机";
      } else {
        g_powerOffReq = true;
        s->msg = "正在关机...";
      }
      break;
  }
  setSync(s);
}

static bool setEvent(void* p, const Event& e) {
  SetState* s = (SetState*)p;
  // 焦点切换：BOOT 上一项 / PWR 下一项（到边界自动滚动）
  if (e.type == Event::KEY) {
    s->sel = (s->sel + kSetCount - 1) % kSetCount;
    s->confirm = -1;
    setEnsureVisible(s);
    setSync(s);
    return true;
  }
  if (e.type == Event::KEY2) {
    s->sel = (s->sel + 1) % kSetCount;
    s->confirm = -1;
    setEnsureVisible(s);
    setSync(s);
    return true;
  }
  if (e.type == Event::SWIPE) {
    int step = e.dy < 0 ? 2 : -2;
    s->sel = constrain(s->sel + step, 0, kSetCount - 1);
    s->confirm = -1;
    setEnsureVisible(s);
    setSync(s);
    return true;
  }
  // 触摸 / PWR 双击交给 ComponentPanel 统一分发
  if (e.type == Event::TAP || e.type == Event::CONFIRM) {
    bool r = s->panel.handle(e);
    setSync(s);
    return r;
  }
  return false;
}

const App settingsApp = {
  "settings", setCreate, setDestroy, nullptr, nullptr,
  setDraw, setEvent, 0
};
