#include "apps.h"
#include "ui.h"
#include "module.h"
#include "module_elf.h"
#include <stdio.h>
#include <string.h>

// 内置一次性 ELF 确认/运行页（launcher=false，只通过 Intent 或设置项进入）。
// 状态全部保存在 Activity 实例内，不引入跨 App 全局变量，也不自动执行模块。

namespace {

enum ElfRunPage : uint8_t { ELP_LIST = 0, ELP_DETAIL = 1, ELP_RESULT = 2 };

struct ElfRunnerState {
  ElfRunPage page = ELP_LIST;
  String path;              // 应用层路径 /.act.data/modules/<name>
  uint32_t file_size = 0;
  bool verified = false;
  bool confirm_armed = false;
  bool from_list = false;
  String runArg;
  int list_sel = 0;
  int list_top = 0;
  String verify_text;
  ElfModuleRunSummary summary;
};

static bool isElfName(const String& n) {
  String low = n;
  low.toLowerCase();
  return low.endsWith(".elf");
}

static String baseNameOf(const String& path) {
  int slash = path.lastIndexOf('/');
  return slash >= 0 ? path.substring(slash + 1) : path;
}

static int collectElfIndices(int* out, int cap) {
  int n = 0;
  int total = modulesCount();
  for (int i = 0; i < total && n < cap; ++i) {
    const ActModuleInfo& m = modulesAt(i);
    if (m.format == ACT_MODULE_FORMAT_ELF) out[n++] = i;
  }
  return n;
}

static void openDetail(ElfRunnerState* s, const String& path, bool from_list) {
  s->page = ELP_DETAIL;
  s->path = path;
  s->from_list = from_list;
  s->confirm_armed = false;
  s->summary = ElfModuleRunSummary();
  s->file_size = 0;
  String msg;
  s->verified = elfModuleInspectFile(path.c_str(), &s->file_size, msg);
  s->verify_text = msg;
  ActPkgMeta m;
  uint8_t icon[ACT_ICON_BYTES];
  uint32_t flags = 0;
  ActMetaErr merr = ACT_META_ERR_OK;
  if (appPkgReadEmbedded(path.c_str(), m, icon, flags, merr) == ACT_META_INVALID) {
    s->verify_text += "；内嵌元数据无效，按未封装 ELF 处理";
  }
}

static void elfRunnerOnIntent(void* p, const Intent& intent) {
  ElfRunnerState* s = static_cast<ElfRunnerState*>(p);
  s->runArg = intent.extra;
  if (intent.data.length() > 0 && isElfName(intent.data)) {
    openDetail(s, intent.data, false);
  } else {
    // 进入列表只刷新只读扫描结果，绝不执行
    modulesScan();
    s->page = ELP_LIST;
    s->list_sel = 0;
    s->list_top = 0;
    s->confirm_armed = false;
  }
}

static void* elfRunnerCreate() {
  ElfRunnerState* s = new ElfRunnerState();
  s->page = ELP_LIST;
  return s;
}

static void elfRunnerDestroy(void* p) {
  delete static_cast<ElfRunnerState*>(p);
}

static void drawList(ElfRunnerState* s, Canvas& c) {
  uiPageHeader(c, "原生模块");
  int idxs[ACT_MODULE_MAX];
  int n = collectElfIndices(idxs, ACT_MODULE_MAX);
  const int rows = 5;
  const int y0 = 36;
  const int rh = 23;

  if (n == 0) {
    txtCenter(c, SCR_W / 2, 78, "暂无 .elf 模块", TF_BODY);
    String dir = txtEllipsize(c, String(ACT_MODULE_DIR), 190, TF_SMALL);
    txtCenter(c, SCR_W / 2, 102, dir.c_str(), TF_SMALL);
    txtCenter(c, SCR_W / 2, 122, "仅校验展示，确认后才运行", TF_SMALL);
  } else {
    if (s->list_sel >= n) s->list_sel = n - 1;
    if (s->list_sel < 0) s->list_sel = 0;
    if (s->list_sel < s->list_top) s->list_top = s->list_sel;
    if (s->list_sel >= s->list_top + rows) s->list_top = s->list_sel - rows + 1;
    for (int r = 0; r < rows; ++r) {
      int k = s->list_top + r;
      if (k >= n) break;
      const ActModuleInfo& m = modulesAt(idxs[k]);
      int y = y0 + r * rh;
      uiOutlined(c, 6, y, 188, 21, k == s->list_sel);
      String line = txtEllipsize(c, baseNameOf(String(m.path)), 150, TF_SMALL);
      txtDraw(c, 10, y + 15, line.c_str(), TF_SMALL);
      txtRight(c, 190, y + 15, m.verified ? "可运行" : "未通过", TF_SMALL);
    }
    uiScrollBar(c, y0, rows * rh, n, rows, s->list_top);
  }
  uiFooterHint(c, "BOOT上移 · PWR下移 · PWR×2打开");
}

static void drawDetail(ElfRunnerState* s, Canvas& c) {
  uiPageHeader(c, "原生模块详情");
  String fn = txtEllipsize(c, baseNameOf(s->path), 188, TF_MID);
  txtDraw(c, 6, 38, fn.c_str(), TF_MID);

  char szbuf[40];
  snprintf(szbuf, sizeof(szbuf), "大小 %lu B", (unsigned long)s->file_size);
  txtDraw(c, 6, 56, szbuf, TF_SMALL);
  txtRight(c, 194, 56, "一次性运行", TF_SMALL);

  String st = txtEllipsize(c, s->verify_text, 188, TF_SMALL);
  txtDraw(c, 6, 74, st.c_str(), TF_SMALL);
  txtDraw(c, 6, 92, "未签名代码，仅限受信来源", TF_SMALL);
  txtDraw(c, 6, 110, "执行后立即卸载，不驻留", TF_SMALL);

  if (s->confirm_armed) {
    txtDraw(c, 6, 132, "再确认一次才会执行！", TF_MID);
  } else if (!s->verified) {
    txtDraw(c, 6, 132, "校验未通过，已禁止运行", TF_SMALL);
  } else {
    txtDraw(c, 6, 132, "点击下方按钮开始确认", TF_SMALL);
  }

  uiOutlined(c, 8, 154, 184, 28, s->confirm_armed);
  txtCenter(c, SCR_W / 2, 173,
            s->confirm_armed ? "再次点击确认执行" : "运行 ELF", TF_BODY);
  uiFooterHint(c, "PWR×2确认 · 双击返回");
}

static void drawResult(ElfRunnerState* s, Canvas& c) {
  uiPageHeader(c, "运行结果");
  const ElfModuleRunSummary& r = s->summary;
  txtDraw(c, 6, 38, r.ok ? "执行成功" : "未执行/失败", TF_MID);
  char line[64];
  snprintf(line, sizeof(line), "返回码 %ld  耗时 %lums",
           (long)r.exit_code, (unsigned long)r.duration_ms);
  txtDraw(c, 6, 56, line, TF_SMALL);
  String msg = txtEllipsize(c, r.message, 188, TF_SMALL);
  txtDraw(c, 6, 74, msg.c_str(), TF_SMALL);
  txtDraw(c, 6, 92, txtEllipsize(c, r.err_name, 188, TF_SMALL).c_str(), TF_SMALL);
  String log1 = txtEllipsize(c, r.log_text, 188, TF_SMALL);
  txtDraw(c, 6, 114, "日志：", TF_SMALL);
  txtDraw(c, 38, 114, log1.c_str(), TF_SMALL);
  if (r.log_truncated) txtDraw(c, 6, 132, "（日志已达 512B 上限被截断）", TF_SMALL);
  uiFooterHint(c, "双击 BOOT 返回并回传结果");
}

static void elfRunnerDraw(void* p, Canvas& c) {
  ElfRunnerState* s = static_cast<ElfRunnerState*>(p);
  c.fillScreen(0);
  if (s->page == ELP_LIST) drawList(s, c);
  else if (s->page == ELP_DETAIL) drawDetail(s, c);
  else drawResult(s, c);
}

static void doConfirmAction(ElfRunnerState* s) {
  if (s->page == ELP_LIST) {
    int idxs[ACT_MODULE_MAX];
    int n = collectElfIndices(idxs, ACT_MODULE_MAX);
    if (n == 0) return;
    int k = constrain(s->list_sel, 0, n - 1);
    openDetail(s, String(modulesAt(idxs[k]).path), true);
    return;
  }
  if (s->page != ELP_DETAIL) return;
  if (!s->verified) {
    s->confirm_armed = false;
    return;
  }
  if (!s->confirm_armed) {
    s->confirm_armed = true;
    return;
  }
  s->confirm_armed = false;
  s->summary = ElfModuleRunSummary();
  elfModuleRunFile(s->path.c_str(), s->runArg.length() ? s->runArg.c_str() : nullptr, (uint32_t)s->runArg.length(), s->summary);
  s->page = ELP_RESULT;
}

static void finishExecuted(ElfRunnerState* s) {
  String data = s->summary.message;
  if (data.length() == 0) data = "已执行（无摘要）";
  mgr.finish(IntentResult(0, s->summary.ok, data));
}

static bool elfRunnerEvent(void* p, const Event& e) {
  ElfRunnerState* s = static_cast<ElfRunnerState*>(p);
  if (e.type == Event::BACK) {
    if (s->page == ELP_LIST) return false;
    if (s->page == ELP_DETAIL) {
      s->confirm_armed = false;
      if (s->from_list) {
        s->page = ELP_LIST;
        return true;
      }
      return false;
    }
    finishExecuted(s);
    return true;
  }

  if (s->page == ELP_LIST) {
    int idxs[ACT_MODULE_MAX];
    int n = collectElfIndices(idxs, ACT_MODULE_MAX);
    if (e.type == Event::KEY && n > 0) {
      s->list_sel = (s->list_sel + n - 1) % n;
      return true;
    }
    if (e.type == Event::KEY2 && n > 0) {
      s->list_sel = (s->list_sel + 1) % n;
      return true;
    }
    if (e.type == Event::CONFIRM && n > 0) {
      doConfirmAction(s);
      return true;
    }
    if (e.type == Event::TAP && n > 0 && e.y >= 36 && e.y < 36 + 5 * 23) {
      int row = (e.y - 36) / 23;
      int k = s->list_top + row;
      if (k >= 0 && k < n) {
        s->list_sel = k;
        openDetail(s, String(modulesAt(idxs[k]).path), true);
      }
      return true;
    }
    return false;
  }

  if (s->page == ELP_DETAIL) {
    if (e.type == Event::CONFIRM) {
      doConfirmAction(s);
      return true;
    }
    if (e.type == Event::TAP && e.y >= 150 && e.y < 188) {
      doConfirmAction(s);
      return true;
    }
    return false;
  }

  // 结果页：点按或确认键也可返回并回传摘要
  if (e.type == Event::TAP || e.type == Event::CONFIRM) {
    finishExecuted(s);
    return true;
  }
  return false;
}

}  // namespace

const App elfRunnerApp = {
  "elfrun", elfRunnerCreate, elfRunnerDestroy, nullptr, nullptr,
  elfRunnerDraw, elfRunnerEvent, 0, elfRunnerOnIntent, nullptr
};
