#include "apps.h"
#include "ui.h"
#include "registry.h"
#include "config.h"

// 极简 3x3 分页 Launcher：数据完全来自 AppRegistry（内置 + 外部模块统一入口）。
static const int COLS = 3, ROWS = 3;
static const int PER_PAGE = COLS * ROWS;                          // 9
static const int GRID_X = 4, GRID_Y = 17;
static const int CELL_W = 64, CELL_H = 56;
static const int ICON_CY_OFF = 19;
static const int LABEL_BASE = 52;

static int s_page = 0;

static int pageCount() {
  int n = AppRegistry::launcherCount();
  return (n + PER_PAGE - 1) / PER_PAGE;
}

static void launcherSetPage(int p) {
  int pc = pageCount();
  if (pc <= 0) { s_page = 0; return; }
  while (p < 0) p += pc;
  s_page = p % pc;
}

static void launcherDraw(void*, Canvas& c) {
  c.fillScreen(0);
  int total = AppRegistry::launcherCount();
  int base = s_page * PER_PAGE;
  for (int k = 0; k < PER_PAGE; k++) {
    int idx = base + k;
    if (idx >= total) break;
    const AppDescriptor& it = AppRegistry::launcherAt(idx);
    if (!it.app) continue;
    int col = k % COLS, row = k / COLS;
    int cx = GRID_X + col * CELL_W + CELL_W / 2;
    int cy = GRID_Y + row * CELL_H;
    uiIcon(c, it.icon, cx, cy + ICON_CY_OFF);
    txtCenter(c, cx, cy + LABEL_BASE, it.label, TF_SMALL);
  }
  // 页码：激活页为短胶囊，其余为圆点
  int pc = pageCount();
  int midX = SCR_W / 2;
  int y = 194;
  for (int i = 0; i < pc; i++) {
    int dx = midX + (i * 14) - ((pc - 1) * 7);
    if (i == s_page) c.fillRoundRect(dx - 5, y - 2, 10, 4, 2, 1);
    else             c.drawCircle(dx, y, 2, 1);
  }
}

static bool launcherEvent(void*, const Event& e) {
  if (e.type == Event::SWIPE) {
    if (abs(e.dx) < abs(e.dy)) return false;
    launcherSetPage(s_page + (e.dx < 0 ? 1 : -1));
    return true;
  }
  if (e.type == Event::KEY || e.type == Event::KEY2) {
    // 常规翻页：BOOT 向上（上一页），PWR 向下（下一页）
    launcherSetPage(s_page + (e.type == Event::KEY ? -1 : 1));
    return true;
  }
  if (e.type != Event::TAP) return false;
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
  if (idx >= AppRegistry::launcherCount()) return false;
  const AppDescriptor& d = AppRegistry::launcherAt(idx);
  if (!d.app) return false;
  mgr.startActivity(Intent(IA_OPEN, d.name));
  return true;
}

const App launcherApp = {
  "launcher", nullptr, nullptr, nullptr, nullptr,
  launcherDraw, launcherEvent, 0
};
