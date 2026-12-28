#include "apps.h"
#include "ui.h"
#include "config.h"

// 极简 3x3 分页 Launcher：白底 + 40px 线性图标 + 中文标签 + 底部页码胶囊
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
  {&githubApp,    IC_GITHUB,    "GitHub"},
  {&mailApp,      IC_MAIL,      "邮件"},
  {&bleApp,       IC_BLUETOOTH, "蓝牙"},
  {&sshApp,       IC_SSH,       "SSH"},
};
static const int kItemCount = (int)(sizeof(kItems) / sizeof(kItems[0]));
static const int COLS = 3, ROWS = 3;
static const int PER_PAGE = COLS * ROWS;                          // 9
static const int PAGE_COUNT = (kItemCount + PER_PAGE - 1) / PER_PAGE;  // 19 项 = 3 页

// 网格几何
static const int GRID_X = 4, GRID_Y = 17;
static const int CELL_W = 64, CELL_H = 56;
static const int ICON_CY_OFF = 19;    // 图标中心相对单元格顶部的偏移
static const int LABEL_BASE = 52;     // 标签基线相对单元格顶部的偏移

static int s_page = 0;

static void launcherDraw(void*, Canvas& c) {
  c.fillScreen(0);
  int base = s_page * PER_PAGE;
  for (int k = 0; k < PER_PAGE; k++) {
    int idx = base + k;
    if (idx >= kItemCount) break;
    const LauncherItem& it = kItems[idx];
    int col = k % COLS, row = k / COLS;
    int cx = GRID_X + col * CELL_W + CELL_W / 2;
    int cy = GRID_Y + row * CELL_H;
    uiIcon(c, it.icon, cx, cy + ICON_CY_OFF);
    txtCenter(c, cx, cy + LABEL_BASE, it.label, TF_SMALL);
  }
  // 页码：激活页为短胶囊，其余为圆点
  int midX = SCR_W / 2;
  int y = 194;
  for (int i = 0; i < PAGE_COUNT; i++) {
    int dx = midX + (i * 14) - ((PAGE_COUNT - 1) * 7);
    if (i == s_page) c.fillRoundRect(dx - 5, y - 2, 10, 4, 2, 1);
    else             c.drawCircle(dx, y, 2, 1);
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
    // 常规翻页：BOOT 向上（上一页），PWR 向下（下一页）
    launcherSetPage(s_page + (e.type == Event::KEY ? -1 : 1));
    return true;
  }
  if (e.type != Event::TAP) return false;
  // 底部页码区：左半上一页 / 右半下一页
  if (e.y >= 190) {
    if (e.x < SCR_W / 2) launcherSetPage(s_page - 1);
    else                 launcherSetPage(s_page + 1);
    return true;
  }
  if (e.y < GRID_Y || e.y >= GRID_Y + ROWS * CELL_H) return false;
  int col = (e.x - GRID_X) / CELL_W;
  int row = (e.y - GRID_Y) / CELL_H;
  if (col < 0 || col >= COLS || row < 0 || row >= ROWS) return false;
  int idx = s_page * PER_PAGE + row * COLS + col;
  if (idx >= kItemCount) return false;
  mgr.push(kItems[idx].app);
  return true;
}

const App launcherApp = {
  "launcher", nullptr, nullptr, nullptr, nullptr,
  launcherDraw, launcherEvent, 0
};
