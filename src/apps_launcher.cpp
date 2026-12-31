#include "apps.h"
#include "ui.h"
#include "registry.h"
#include "config.h"
#include "module_elf.h"
#include "text.h"
#include <Arduino.h>
#include <string.h>

// 极简 3x3 分页 Launcher：内置条目完全来自 AppRegistry::launcherAt（slot 升序），
// 其后追加已安装外置 ELF App 段（数据源 appPkgsScan，仅展示 READY 条目）。
// 分页模型：total = 内置 launcherCount() + s_extCount，连续分页，不设独立页尾；
// 移除内置 calc/stopwatch 后内置 19 项（9/9/1），安装外置应用后自然回填后续页。
// 所有 startActivity 均检查返回值（审计 M1），失败提示绘制在页码行上方。
static const int COLS = 3, ROWS = 3;
static const int PER_PAGE = COLS * ROWS;                          // 9
static const int GRID_X = 4, GRID_Y = 17;
static const int CELL_W = 64, CELL_H = 56;
static const int ICON_CY_OFF = 19;
static const int LABEL_BASE = 52;

static AppPkgEntry s_ext[APP_PKG_MAX];
static int s_extCount = 0;
static int s_page = 0;
static String s_pageError;

static int builtinCount() { return AppRegistry::launcherCount(); }

// 刷新外置条目缓存：只保留 stateTag==APP_PKG_TAG_READY 的条目（必有内嵌图标）。
static void extRefresh() {
  AppPkgEntry scanned[APP_PKG_MAX];
  int n = appPkgsScan(scanned, APP_PKG_MAX);
  int kept = 0;
  for (int i = 0; i < n && kept < APP_PKG_MAX; ++i) {
    if (scanned[i].stateTag == APP_PKG_TAG_READY && scanned[i].hasIcon) {
      s_ext[kept++] = scanned[i];
    }
  }
  s_extCount = kept;
}

static int totalCount() { return builtinCount() + s_extCount; }

static int pageCount() {
  int n = totalCount();
  return (n + PER_PAGE - 1) / PER_PAGE;
}

static void launcherSetPage(int p) {
  int pc = pageCount();
  if (pc <= 0) { s_page = 0; return; }
  while (p < 0) p += pc;
  s_page = p % pc;
}

static void* launcherCreate() {
  extRefresh();
  s_pageError = "";
  launcherSetPage(0);
  return nullptr;
}

static void launcherResume(void*) {
  // 从 elfapp/appmgr 返回即重扫：卸载后条目立即消失，无需轮询 SD
  extRefresh();
  s_pageError = "";
  launcherSetPage(s_page);
}

static void launcherDraw(void*, Canvas& c) {
  c.fillScreen(0);
  int total = totalCount();
  int builtins = builtinCount();
  int base = s_page * PER_PAGE;
  for (int k = 0; k < PER_PAGE; k++) {
    int idx = base + k;
    if (idx >= total) break;
    int col = k % COLS, row = k / COLS;
    int cx = GRID_X + col * CELL_W + CELL_W / 2;
    int cy = GRID_Y + row * CELL_H;
    if (idx < builtins) {
      const AppDescriptor& it = AppRegistry::launcherAt(idx);
      if (!it.app) continue;
      uiIcon(c, it.icon, cx, cy + ICON_CY_OFF);
      txtCenter(c, cx, cy + LABEL_BASE, it.label, TF_SMALL);
    } else {
      const AppPkgEntry& it = s_ext[idx - builtins];
      c.drawBitmap(cx - 20, cy + ICON_CY_OFF - 20, it.icon, 40, 40, 1);
      String label = txtEllipsize(c, String(it.name), CELL_W - 6, TF_SMALL);
      txtCenter(c, cx, cy + LABEL_BASE, label.c_str(), TF_SMALL);
    }
  }
  // 启动失败提示（launcher 无 hint 通道，绘制在页码行上方，下次任意事件清除）
  if (s_pageError.length()) {
    String msg = txtEllipsize(c, s_pageError, 190, TF_SMALL);
    txtCenter(c, SCR_W / 2, 186, msg.c_str(), TF_SMALL);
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
  s_pageError = "";   // 下次任意事件清除提示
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
  int builtins = builtinCount();
  if (idx >= totalCount()) return false;
  if (idx < builtins) {
    const AppDescriptor& d = AppRegistry::launcherAt(idx);
    if (!d.app) return false;
    if (!mgr.startActivity(Intent(IA_OPEN, d.name))) {
      s_pageError = "无法打开「" + String(d.label) + "」";
    }
    return true;
  }
  // 外置 ELF App：启动驻留宿主 elfapp（M1：检查返回值）
  const AppPkgEntry& it = s_ext[idx - builtins];
  if (!mgr.startActivity(Intent(IA_OPEN, "elfapp", String(it.appPath)))) {
    s_pageError = "无法打开外置应用";
  }
  return true;
}

const App launcherApp = {
  "launcher", launcherCreate, nullptr, launcherResume, nullptr,
  launcherDraw, launcherEvent, 0
};
