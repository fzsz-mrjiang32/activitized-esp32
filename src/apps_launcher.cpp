#include "apps.h"
#include "ui.h"
#include "config.h"

// 2x2 分页 Launcher：每页 4 个应用，图标 64px，左右/上下留边。
// 左右滑动或 BOOT 单击 / PWR 短按翻页；底部圆点指示页码。
struct LauncherItem {
  const App* app;
  uint8_t icon;
  const char* label;
};

static const LauncherItem kItems[] = {
  {&authApp,      IC_AUTH,      "AUTH"},
  {&clockApp,     IC_CLOCK,     "CLOCK"},
  {&filesApp,     IC_FILES,     "FILES"},
  {&musicApp,     IC_MUSIC,     "MUSIC"},
  {&wifiApp,      IC_WIFI,      "WIFI"},
  {&syncApp,      IC_SYNC,      "SYNC"},
  {&readerApp,    IC_READER,    "READER"},
  {&notesApp,     IC_NOTES,     "NOTES"},
  {&calcApp,      IC_CALC,      "CALC"},
  {&stopwatchApp, IC_STOPWATCH, "TIMER"},
  {&batteryApp,   IC_BATTERY,   "BATT"},
  {&settingsApp,  IC_SETTINGS,  "SETUP"},
  {&aboutApp,     IC_ABOUT,     "ABOUT"},
  {&powerApp,     IC_POWER,     "POWER"},
};
static const int kItemCount = (int)(sizeof(kItems) / sizeof(kItems[0]));
static const int PER_PAGE = 4;
static const int PAGE_COUNT = (kItemCount + PER_PAGE - 1) / PER_PAGE;   // 4

static const int MX = 4, MY = 22, GAP = 8;
static const int CELL_W = 92, CELL_H = 80;
static const int ICON_R = 32;   // 64px 直径

static int s_page = 0;

static void launcherDraw(void*, Canvas& c) {
  c.fillScreen(0);
  int base = s_page * PER_PAGE;
  for (int k = 0; k < PER_PAGE; k++) {
    int idx = base + k;
    if (idx >= kItemCount) break;
    const LauncherItem& it = kItems[idx];
    int col = k % 2, row = k / 2;
    int x = MX + col * (CELL_W + GAP);
    int y = MY + row * (CELL_H + GAP);
    int cx = x + CELL_W / 2;
    uiIcon(c, it.icon, cx, y + 32, ICON_R);
    uiCenter(c, cx, y + 76, it.label, &FreeSans9pt7b);
  }
  // 页码圆点
  int dotY = 196;
  int startX = SCR_W / 2 - (PAGE_COUNT - 1) * 6;
  for (int i = 0; i < PAGE_COUNT; i++) {
    int dx = startX + i * 12;
    if (i == s_page) c.fillCircle(dx, dotY, 2, 1);
    else             c.drawCircle(dx, dotY, 2, 1);
  }
}

static void launcherSetPage(int p) {
  if (PAGE_COUNT <= 0) return;
  while (p < 0) p += PAGE_COUNT;
  s_page = p % PAGE_COUNT;
}

static bool launcherEvent(void*, const Event& e) {
  if (e.type == Event::SWIPE) {
    int p = s_page;
    if (abs(e.dx) < abs(e.dy)) return false;
    if (e.dx < 0) p++;
    else if (e.dx > 0) p--;
    else return false;
    launcherSetPage(p);
    return true;
  }
  if (e.type == Event::KEY || e.type == Event::KEY2) {
    // BOOT 单击下一页，PWR 短按上一页
    launcherSetPage(s_page + (e.type == Event::KEY ? 1 : -1));
    return true;
  }
  if (e.type != Event::TAP) return false;
  // 底部页码区：左半上一页，右半下一页
  if (e.y >= 192) {
    if (e.x < SCR_W / 2) launcherSetPage(s_page - 1);
    else                 launcherSetPage(s_page + 1);
    return true;
  }
  int col = (e.x - MX) / (CELL_W + GAP);
  int row = (e.y - MY) / (CELL_H + GAP);
  if (col < 0 || col >= 2 || row < 0 || row >= 2) return false;
  int cx = MX + col * (CELL_W + GAP);
  int cy = MY + row * (CELL_H + GAP);
  if (e.x < cx || e.y < cy || e.x >= cx + CELL_W || e.y >= cy + CELL_H) return false;   // 点在缝隙里
  int idx = s_page * PER_PAGE + row * 2 + col;
  if (idx < 0 || idx >= kItemCount) return false;
  mgr.push(kItems[idx].app);
  return true;
}

const App launcherApp = {
  "launcher", nullptr, nullptr, nullptr, nullptr,
  launcherDraw, launcherEvent, 0
};
