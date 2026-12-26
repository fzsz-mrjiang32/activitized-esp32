#include "apps.h"
#include "ui.h"
#include "config.h"

// 2x2 分页 Launcher：每页 4 个应用。黑色圆角 64px 图标块 + 下方标签 + 底部页码点。
struct LauncherItem {
  const App* app;
  uint8_t icon;
  const char* label;
};

static const LauncherItem kItems[] = {
  {&authApp,      IC_AUTH,      "令牌"},
  {&clockApp,     IC_CLOCK,     "时钟"},
  {&weatherApp,   IC_WEATHER,   "天气"},
  {&musicApp,     IC_MUSIC,     "音乐"},
  {&filesApp,     IC_FILES,     "文件"},
  {&notesApp,     IC_NOTES,     "笔记"},
  {&readerApp,    IC_READER,    "阅读"},
  {&calcApp,      IC_CALC,      "计算器"},
  {&stopwatchApp, IC_STOPWATCH, "秒表"},
  {&batteryApp,   IC_BATTERY,   "电量"},
  {&wifiApp,      IC_WIFI,      "网络"},
  {&syncApp,      IC_SYNC,      "对时"},
  {&settingsApp,  IC_SETTINGS,  "设置"},
  {&aboutApp,     IC_ABOUT,     "关于"},
  {&powerApp,     IC_POWER,     "电源"},
};
static const int kItemCount = (int)(sizeof(kItems) / sizeof(kItems[0]));
static const int PER_PAGE = 4;
static const int PAGE_COUNT = (kItemCount + PER_PAGE - 1) / PER_PAGE;   // 4

static const int MX = 6, MY = 17, CELL_W = 92, CELL_H = 82, GAP = 4;
static const int TILE = 64;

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
    int tx = x + (CELL_W - TILE) / 2;
    int ty = y + 2;
    c.fillRoundRect(tx, ty, TILE, TILE, 10, 1);
    uiIcon(c, it.icon, tx + TILE / 2, ty + TILE / 2, 22, 0);
    txtCenter(c, x + CELL_W / 2, y + 80, it.label, TF_SMALL, 1);
  }
  // 页码圆点
  int dotY = 194;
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
    if (abs(e.dx) < abs(e.dy)) return false;
    int p = s_page + (e.dx < 0 ? 1 : -1);
    launcherSetPage(p);
    return true;
  }
  if (e.type == Event::KEY || e.type == Event::KEY2) {
    launcherSetPage(s_page + (e.type == Event::KEY ? 1 : -1));
    return true;
  }
  if (e.type != Event::TAP) return false;
  if (e.y >= 187) {
    if (e.x < SCR_W / 2) launcherSetPage(s_page - 1);
    else                 launcherSetPage(s_page + 1);
    return true;
  }
  if (e.y < MY) return false;
  int col = (e.x - MX) / (CELL_W + GAP);
  int row = (e.y - MY) / (CELL_H + GAP);
  if (col < 0 || col >= 2 || row < 0 || row >= 2) return false;
  int cx = MX + col * (CELL_W + GAP);
  int cy = MY + row * (CELL_H + GAP);
  if (e.x >= cx + CELL_W || e.y >= cy + CELL_H) return false;
  int idx = s_page * PER_PAGE + row * 2 + col;
  if (idx < 0 || idx >= kItemCount) return false;
  mgr.push(kItems[idx].app);
  return true;
}

const App launcherApp = {
  "launcher", nullptr, nullptr, nullptr, nullptr,
  launcherDraw, launcherEvent, 0
};
