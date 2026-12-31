#include "apps.h"
#include "ui.h"
#include "component.h"
#include "text.h"
#include "keyboard.h"
#include "module.h"
#include "module_elf.h"
#include "store_proto.h"
#include "store_net.h"
#include <Arduino.h>
#include <Preferences.h>
#include <new>
#include <string.h>

// 「应用」管理器 Activity（label 应用，slot 20，external=false）：
// 已安装列表走独立 32 槽 appPkgsScan（不受 16 槽 .bin 混扫挤占），商店下载统一在 TICK 执行。
// 所有跨 Activity 数据通过 Intent / IntentResult（IR_PICK_ELF / IR_RUN_ELF），无跨 App 全局通道。

namespace {

enum AmView : uint8_t {
  AM_VIEW_LIST = 0,
  AM_VIEW_DETAIL = 1,
  AM_VIEW_STORE_DETAIL = 2,
  AM_VIEW_STORE_SETTINGS = 3
};

// 固定坐标常量与编译期边界/触控尺寸/不重叠断言
constexpr int AM_TAB_Y = 16, AM_TAB_H = 24;
constexpr int AM_ROW_X = 4, AM_ROW_W = 188, AM_ROW_H = 22, AM_ROW_Y0 = 44, AM_ROW_STEP = 24, AM_ROW_N = 5;
constexpr int AM_IMP_X = 4, AM_IMP_Y = 168, AM_IMP_W = 60, AM_IMP_H = 22;
constexpr int AM_ALL_X = 68, AM_ALL_W = 64;
constexpr int AM_REF_X = 136, AM_REF_W = 60;
constexpr int AM_SRC_X = 4, AM_SRC_Y = 58, AM_SRC_W = 120, AM_SRC_H = 20;
constexpr int AM_SET_SRC_X = 128, AM_SET_SRC_W = 68;
constexpr int AM_ST_ROW_Y0 = 84, AM_ST_ROW_H = 20, AM_ST_ROW_STEP = 22, AM_ST_ROW_N = 4;
constexpr int AM_ST_B1_X = 4, AM_ST_B2_X = 68, AM_ST_B3_X = 136, AM_ST_B_Y = 176, AM_ST_B_H = 22;
constexpr int AM_RUN_X = 6, AM_RUN_Y = 146, AM_RUN_W = 60, AM_RUN_H = 22;
constexpr int AM_UN_X = 72, AM_UN_W = 60;
constexpr int AM_UPD_X = 138, AM_UPD_W = 56;
constexpr int AM_BACK_X = 6, AM_BACK_Y = 174, AM_BACK_W = 188, AM_BACK_H = 22;
constexpr int AM_DL_X = 6, AM_DL_Y = 150, AM_DL_W = 92, AM_DL_H = 24;
constexpr int AM_SBACK_X = 102, AM_SBACK_W = 92;
constexpr int AM_CFG_Y0 = 44, AM_CFG_STEP = 28, AM_CFG_H = 22;
constexpr int AM_CFG_SAVE_X = 6, AM_CFG_SAVE_Y = 160, AM_CFG_SAVE_W = 92, AM_CFG_SAVE_H = 24;

COMPONENT_ASSERT_TOUCHABLE(AM_IMP_W, AM_IMP_H);
COMPONENT_ASSERT_TOUCHABLE(AM_ALL_W, AM_IMP_H);
COMPONENT_ASSERT_TOUCHABLE(AM_REF_W, AM_IMP_H);
COMPONENT_ASSERT_TOUCHABLE(AM_SRC_W, AM_SRC_H);
COMPONENT_ASSERT_TOUCHABLE(AM_SET_SRC_W, AM_SRC_H);
COMPONENT_ASSERT_TOUCHABLE(AM_ROW_W, AM_ROW_H);
COMPONENT_ASSERT_TOUCHABLE(AM_ROW_W, AM_ST_ROW_H);
COMPONENT_ASSERT_TOUCHABLE(60, AM_ST_B_H);
COMPONENT_ASSERT_TOUCHABLE(60, AM_ST_B_H);
COMPONENT_ASSERT_TOUCHABLE(64, AM_ST_B_H);
COMPONENT_ASSERT_TOUCHABLE(AM_RUN_W, AM_RUN_H);
COMPONENT_ASSERT_TOUCHABLE(AM_UN_W, AM_RUN_H);
COMPONENT_ASSERT_TOUCHABLE(AM_UPD_W, AM_RUN_H);
COMPONENT_ASSERT_TOUCHABLE(AM_BACK_W, AM_BACK_H);
COMPONENT_ASSERT_TOUCHABLE(AM_DL_W, AM_DL_H);
COMPONENT_ASSERT_TOUCHABLE(AM_SBACK_W, AM_DL_H);
COMPONENT_ASSERT_TOUCHABLE(AM_CFG_SAVE_W, AM_CFG_SAVE_H);

static_assert(AM_ROW_X >= 0 && AM_ROW_Y0 + 4 * AM_ROW_STEP + AM_ROW_H <= 164 &&
              AM_ROW_Y0 + 4 * AM_ROW_STEP + AM_ROW_H < AM_IMP_Y, "installed rows above bottom buttons");
static_assert(AM_IMP_X + AM_IMP_W <= AM_ALL_X && AM_ALL_X + AM_ALL_W <= AM_REF_X &&
              AM_REF_X + AM_REF_W <= 200, "installed bottom buttons non-overlap in screen");
static_assert(AM_SRC_X + AM_SRC_W <= AM_SET_SRC_X && AM_SET_SRC_X + AM_SET_SRC_W <= 200,
              "store toolbar buttons non-overlap");
static_assert(AM_ST_ROW_Y0 + 3 * AM_ST_ROW_STEP + AM_ST_ROW_H <= AM_ST_B_Y,
              "store rows above store bottom buttons");
static_assert(AM_ST_B1_X + 60 <= AM_ST_B2_X && AM_ST_B2_X + 64 <= AM_ST_B3_X && AM_ST_B3_X + 60 <= 200 &&
              AM_ST_B_Y + AM_ST_B_H <= 200, "store bottom buttons bounds");
static_assert(AM_RUN_X + AM_RUN_W <= AM_UN_X && AM_UN_X + AM_UN_W <= AM_UPD_X &&
              AM_UPD_X + AM_UPD_W <= 200 && AM_RUN_Y + AM_RUN_H <= AM_BACK_Y &&
              AM_BACK_Y + AM_BACK_H <= 200, "detail buttons non-overlap and in bounds");
static_assert(AM_DL_X + AM_DL_W <= AM_SBACK_X && AM_SBACK_X + AM_SBACK_W <= 200 &&
              AM_DL_Y + AM_DL_H <= 200, "store detail buttons bounds");
static_assert(AM_CFG_Y0 + 3 * AM_CFG_STEP + AM_CFG_H < AM_CFG_SAVE_Y &&
              AM_CFG_SAVE_Y + AM_CFG_SAVE_H <= 200, "cfg rows above save buttons");

struct AppMgrState {
  uint8_t tab = 0;              // 0=已安装, 1=应用市场
  uint8_t view = AM_VIEW_LIST;
  uint8_t storeReturnView = AM_VIEW_LIST;
  int listSel = 0, listTop = 0;
  int storeSel = 0, storeTop = 0;
  bool confirmUninstall = false;
  bool confirmInstall = false;
  bool pendingIndexFetch = false;
  bool pendingInstall = false;
  int pendingStoreIdx = -1;
  AppPkgEntry* pkgs = nullptr;
  int pkgCount = 0;
  StoreItemMeta* storeItems = nullptr;
  uint16_t storeCount = 0;
  char selectedFile[65] = {0};
  String notice;
  String storeCfgOwner, storeCfgRepo, storeCfgRef, storeCfgProxy;
  bool storeMenuOpen = false;
  int storeMenuSel = 0;
  int kbCfgField = -1;
  SoftKeyboard kb;
  // 详情页内嵌元数据补充信息（进入详情时单次读取，不放大列表内存）
  char dAuthor[65] = {0};
  char dDesc[129] = {0};
  char dAbiText[24] = {0};
};

void copyField(char* dst, size_t cap, const char* src) {
  if (!dst || cap == 0) return;
  size_t i = 0;
  if (src) while (src[i] && i + 1u < cap) { dst[i] = src[i]; ++i; }
  dst[i] = '\0';
}

void refreshPkgs(AppMgrState* s) {
  if (!s || !s->pkgs) return;
  s->pkgCount = appPkgsScan(s->pkgs, APP_PKG_MAX);
  int found = -1;
  if (s->selectedFile[0]) {
    for (int i = 0; i < s->pkgCount; ++i) {
      if (strcmp(s->pkgs[i].fileName, s->selectedFile) == 0) { found = i; break; }
    }
  }
  if (found >= 0) {
    s->listSel = found;
  } else if (s->listSel >= s->pkgCount) {
    s->listSel = s->pkgCount > 0 ? s->pkgCount - 1 : 0;
  }
  if (s->listSel < 0) s->listSel = 0;
  if (s->listSel < s->listTop) s->listTop = s->listSel;
  if (s->listSel >= s->listTop + AM_ROW_N) s->listTop = s->listSel - AM_ROW_N + 1;
  if (s->listTop < 0) s->listTop = 0;
}

AppPkgEntry* currentEntry(AppMgrState* s) {
  if (!s || !s->pkgs || s->pkgCount <= 0) return nullptr;
  for (int i = 0; i < s->pkgCount; ++i) {
    if (s->selectedFile[0] && strcmp(s->pkgs[i].fileName, s->selectedFile) == 0) return &s->pkgs[i];
  }
  if (s->listSel < 0 || s->listSel >= s->pkgCount) return nullptr;
  return &s->pkgs[s->listSel];
}

void loadStoreCfg(AppMgrState* s) {
  Preferences p;
  if (p.begin("store", true)) {
    s->storeCfgOwner = p.getString("owner", STORE_GH_DEFAULT_OWNER);
    s->storeCfgRepo = p.getString("repo", STORE_GH_DEFAULT_REPO);
    s->storeCfgRef = p.getString("ref", STORE_GH_DEFAULT_REF);
    s->storeCfgProxy = p.getString("proxy", STORE_PROXY_DEFAULT);
    p.end();
  } else {
    s->storeCfgOwner = STORE_GH_DEFAULT_OWNER;
    s->storeCfgRepo = STORE_GH_DEFAULT_REPO;
    s->storeCfgRef = STORE_GH_DEFAULT_REF;
    s->storeCfgProxy = STORE_PROXY_DEFAULT;
  }
}

bool saveStoreCfg(AppMgrState* s) {
  // 保存前先验证 owner/repo/ref 与最终索引 URL 合法性
  char rawIdx[STORE_URL_MAX], finalIdx[STORE_URL_MAX];
  if (!storeBuildRawIndexUrl(s->storeCfgOwner.c_str(), s->storeCfgRepo.c_str(),
                             s->storeCfgRef.c_str(), rawIdx, sizeof(rawIdx)) ||
      !storeBuildUrl(s->storeCfgProxy.c_str(), rawIdx, finalIdx, sizeof(finalIdx))) {
    s->notice = "代理前缀须为 https://域名/，且不含 raw.githubusercontent.com 或 /store/";
    return false;
  }
  if (!storeValidateOwnerRepoRef(s->storeCfgOwner.c_str(), s->storeCfgRepo.c_str(), s->storeCfgRef.c_str())) {
    s->notice = "owner/repo/ref 含非法字符";
    return false;
  }
  Preferences w;
  if (!w.begin("store", false)) {
    s->notice = "商店配置 NVS 写入失败";
    return false;
  }
  w.putString("owner", s->storeCfgOwner);
  w.putString("repo", s->storeCfgRepo);
  w.putString("ref", s->storeCfgRef);
  w.putString("proxy", s->storeCfgProxy);
  w.end();
  return true;
}

void requestIndexRefresh(AppMgrState* s) {
  s->storeCount = 0;
  if (s->storeItems) memset(s->storeItems, 0, sizeof(StoreItemMeta) * STORE_INDEX_MAX_ITEMS);
  s->storeSel = 0;
  s->storeTop = 0;
  s->pendingIndexFetch = true;
  s->notice = "正在拉取商店索引...";
}

bool buildIndexFinalUrl(AppMgrState* s, char* out, size_t cap) {
  char raw[STORE_URL_MAX];
  if (!storeBuildRawIndexUrl(s->storeCfgOwner.c_str(), s->storeCfgRepo.c_str(),
                             s->storeCfgRef.c_str(), raw, sizeof(raw))) return false;
  return storeBuildUrl(s->storeCfgProxy.c_str(), raw, out, cap);
}

bool buildPkgFinalUrl(AppMgrState* s, const char* pkgId, char* out, size_t cap) {
  char raw[STORE_URL_MAX];
  if (!storeBuildRawPkgUrl(s->storeCfgOwner.c_str(), s->storeCfgRepo.c_str(),
                           s->storeCfgRef.c_str(), pkgId, raw, sizeof(raw))) return false;
  return storeBuildUrl(s->storeCfgProxy.c_str(), raw, out, cap);
}

// 仅由 TICK 事件调用：不在 draw 中拉网络或写磁盘事务。
void runPendingTasks(AppMgrState* s) {
  if (s->pendingIndexFetch) {
    s->pendingIndexFetch = false;
    char url[STORE_URL_MAX];
    if (!buildIndexFinalUrl(s, url, sizeof(url))) {
      s->notice = "商店源配置无效，请检查代理前缀与仓库参数";
      return;
    }
    char detail[128];
    uint16_t cnt = 0;
    StoreErr se = storeFetchIndexHttps(url, s->storeItems, STORE_INDEX_MAX_ITEMS, cnt, detail, sizeof(detail));
    if (se == STORE_OK) {
      s->storeCount = cnt;
      s->notice = String("商店索引已更新：") + String((int)cnt) + " 个应用";
    } else {
      s->storeCount = 0;
      s->notice = String("商店拉取失败：") + String(detail[0] ? detail : storeErrText(se));
    }
    return;
  }

  if (s->pendingInstall) {
    s->pendingInstall = false;
    int idx = s->pendingStoreIdx;
    s->pendingStoreIdx = -1;
    if (idx < 0 || idx >= s->storeCount || !s->storeItems) {
      s->notice = "下载条目已失效，请刷新商店后重试";
      return;
    }
    const StoreItemMeta& item = s->storeItems[idx];
    char url[STORE_URL_MAX];
    if (!buildPkgFinalUrl(s, item.id, url, sizeof(url))) {
      s->notice = "下载 URL 构造失败（非 HTTPS）";
      return;
    }
    PkgFs fs = makeSdPkgFs();
    StoreDownloader dl = makeHttpsStoreDownloader();
    StoreInspectHooks hooks;
    hooks.ctx = nullptr;
    hooks.elfPrecheck = sdHookElfPrecheck;
    hooks.readMeta = sdHookReadMeta;
    StoreInstallReport report;
    bool ok = storeInstallItem(item, url, fs, dl, hooks, report);
    if (ok) {
      modulesScan();
      refreshPkgs(s);
      s->notice = String("安装完成：") + report.message;
    } else {
      s->notice = String("安装失败：") + String(report.message[0] ? report.message : storeErrText(report.err));
    }
  }
}

// ---------------- 纯绘制函数（无网络/无事务写/无执行） ----------------

const char* pkgTagText(uint8_t stateTag, uint8_t verified) {
  if (!verified) return "预检失败";
  switch (stateTag) {
    case APP_PKG_TAG_READY: return "可运行";
    case APP_PKG_TAG_UNPACKED: return "未封装";
    case APP_PKG_TAG_PARTIAL_META: return "元数据不全";
    case APP_PKG_TAG_BAD_META: return "元数据坏";
    default: return "预检失败";
  }
}

void drawButton(Canvas& c, int x, int y, int w, int h, const String& label, bool active = false) {
  uiOutlined(c, x, y, w, h, active);
  String t = txtEllipsize(c, label, w - 6, TF_SMALL);
  txtCenter(c, x + w / 2, y + 15, t.c_str(), TF_SMALL);
}

void drawListPage(AppMgrState* s, Canvas& c) {
  uiPageHeader(c, "应用");
  static const char* names[2] = {"已安装", "市场"};
  uiTabs(c, names, 2, s->tab);

  if (s->tab == 0) {
    if (s->pkgCount <= 0) {
      txtCenter(c, 100, 88, "模块目录暂无 .elf 应用", TF_SMALL);
      txtCenter(c, 100, 110, "点下方导入从 SD 安装标准包", TF_SMALL);
    } else {
      for (int r = 0; r < AM_ROW_N; ++r) {
        int k = s->listTop + r;
        if (k >= s->pkgCount) break;
        int y = AM_ROW_Y0 + r * AM_ROW_STEP;
        AppPkgEntry& e = s->pkgs[k];
        bool sel = (k == s->listSel);
        uiOutlined(c, AM_ROW_X, y, AM_ROW_W, AM_ROW_H, sel);
        String title = e.name[0] ? String(e.name) : String(e.fileName);
        String line = txtEllipsize(c, title, 102, TF_SMALL);
        txtDraw(c, 8, y + 15, line.c_str(), TF_SMALL);
        String tag = pkgTagText(e.stateTag, e.verified);
        txtRight(c, 188, y + 15, tag.c_str(), TF_SMALL);
      }
      uiScrollBar(c, AM_ROW_Y0, 5 * AM_ROW_STEP, s->pkgCount, AM_ROW_N, s->listTop);
    }
    drawButton(c, AM_IMP_X, AM_IMP_Y, AM_IMP_W, AM_IMP_H, "导入");
    drawButton(c, AM_ALL_X, AM_IMP_Y, AM_ALL_W, AM_IMP_H, "全部ELF");
    drawButton(c, AM_REF_X, AM_IMP_Y, AM_REF_W, AM_IMP_H, "刷新");
  } else {
    String srcLabel = (s->storeCfgProxy.length() == 0) ? "源: GitHub 直连" : "源: gitproxy 代理";
    drawButton(c, AM_SRC_X, AM_SRC_Y, AM_SRC_W, AM_SRC_H, srcLabel);
    drawButton(c, AM_SET_SRC_X, AM_SRC_Y, AM_SET_SRC_W, AM_SRC_H, "源设置");

    if (s->storeCount == 0) {
      txtCenter(c, 100, 116, "市场列表为空或尚未拉取", TF_SMALL);
    } else {
      for (int r = 0; r < AM_ST_ROW_N; ++r) {
        int k = s->storeTop + r;
        if (k >= s->storeCount) break;
        int y = AM_ST_ROW_Y0 + r * AM_ST_ROW_STEP;
        StoreItemMeta& m = s->storeItems[k];
        uiOutlined(c, AM_ROW_X, y, AM_ROW_W, AM_ST_ROW_H, k == s->storeSel);
        String line = txtEllipsize(c, String(m.name) + " " + m.version, 118, TF_SMALL);
        txtDraw(c, 8, y + 14, line.c_str(), TF_SMALL);
        String mark = "未装";
        for (int j = 0; j < s->pkgCount; ++j) {
          if (strcmp(s->pkgs[j].id, m.id) == 0) {
            mark = (strcmp(s->pkgs[j].version, m.version) == 0) ? "已装" : "可更新";
            break;
          }
        }
        txtRight(c, 188, y + 14, mark.c_str(), TF_SMALL);
      }
      uiScrollBar(c, AM_ST_ROW_Y0, 4 * AM_ST_ROW_STEP, s->storeCount, AM_ST_ROW_N, s->storeTop);
    }
    drawButton(c, AM_ST_B1_X, AM_ST_B_Y, 60, AM_ST_B_H, "详情");
    drawButton(c, AM_ST_B2_X, AM_ST_B_Y, 64, AM_ST_B_H, "刷新商店");
    drawButton(c, AM_ST_B3_X, AM_ST_B_Y, 60, AM_ST_B_H, "代理源");
  }
}

void drawDetailPage(AppMgrState* s, Canvas& c) {
  uiPageHeader(c, "应用详情");
  AppPkgEntry* e = currentEntry(s);
  if (!e) {
    txtCenter(c, 100, 90, "未选中应用", TF_SMALL);
    drawButton(c, AM_BACK_X, AM_BACK_Y, AM_BACK_W, AM_BACK_H, "返回");
    return;
  }
  c.fillRect(8, 34, 40, 40, 0);
  if (e->hasIcon) c.drawBitmap(8, 34, e->icon, 40, 40, 1);
  else uiIcon(c, IC_BOLT, 28, 54, 1);

  String title = txtEllipsize(c, e->name, 140, TF_MID);
  txtDraw(c, 54, 48, title.c_str(), TF_MID);
  String ver = String(e->version) + "  " + (e->fileSize ? String((unsigned long)(e->fileSize / 1024u)) : String("0")) + "KB";
  txtDraw(c, 54, 68, txtEllipsize(c, ver, 140, TF_SMALL).c_str(), TF_SMALL);

  txtDraw(c, 8, 92, txtEllipsize(c, String(pkgTagText(e->stateTag, e->verified)), 184, TF_SMALL).c_str(), TF_SMALL);
  txtDraw(c, 8, 104, txtEllipsize(c, String("作者: ") + (s->dAuthor[0] ? s->dAuthor : "-"), 184, TF_SMALL).c_str(), TF_SMALL);
  txtDraw(c, 8, 116, txtEllipsize(c, String("描述: ") + (s->dDesc[0] ? s->dDesc : "-"), 184, TF_SMALL).c_str(), TF_SMALL);
  String idAbi = String("ID: ") + (e->id[0] ? e->id : "-") + (s->dAbiText[0] ? String(" · ") + s->dAbiText : String(""));
  txtDraw(c, 8, 128, txtEllipsize(c, idAbi, 184, TF_SMALL).c_str(), TF_SMALL);
  String bottom = s->notice.length() ? s->notice : (String("文件: ") + e->fileName);
  txtDraw(c, 8, 140, txtEllipsize(c, bottom, 184, TF_SMALL).c_str(), TF_SMALL);

  drawButton(c, AM_RUN_X, AM_RUN_Y, AM_RUN_W, AM_RUN_H, "运行", false);
  drawButton(c, AM_UN_X, AM_RUN_Y, AM_UN_W, AM_RUN_H, s->confirmUninstall ? "再确认卸载" : "卸载", s->confirmUninstall);
  drawButton(c, AM_UPD_X, AM_RUN_Y, AM_UPD_W, AM_RUN_H, "更新");
  drawButton(c, AM_BACK_X, AM_BACK_Y, AM_BACK_W, AM_BACK_H, "返回列表");
}

void drawStoreDetailPage(AppMgrState* s, Canvas& c) {
  uiPageHeader(c, "市场详情");
  if (s->storeSel < 0 || s->storeSel >= s->storeCount) {
    txtCenter(c, 100, 90, "条目不存在", TF_SMALL);
    drawButton(c, AM_SBACK_X, AM_DL_Y, AM_SBACK_W, AM_DL_H, "返回");
    return;
  }
  const StoreItemMeta& m = s->storeItems[s->storeSel];
  txtDraw(c, 6, 48, txtEllipsize(c, String(m.name) + " " + m.version, 188, TF_MID).c_str(), TF_MID);
  txtDraw(c, 6, 68, txtEllipsize(c, String("ID: ") + m.id, 188, TF_SMALL).c_str(), TF_SMALL);
  txtDraw(c, 6, 86, txtEllipsize(c, String("大小 ") + String((unsigned long)m.size) + " B", 188, TF_SMALL).c_str(), TF_SMALL);
  txtDraw(c, 6, 104, txtEllipsize(c, String("SHA256: ") + String(m.sha256Hex).substring(0, 16), 188, TF_SMALL).c_str(), TF_SMALL);
  txtDraw(c, 6, 122, txtEllipsize(c, m.description, 188, TF_SMALL).c_str(), TF_SMALL);
  txtDraw(c, 6, 140, txtEllipsize(c, s->notice.length() ? s->notice : String("校验 size/SHA256/meta 后入库"), 188, TF_SMALL).c_str(), TF_SMALL);
  drawButton(c, AM_DL_X, AM_DL_Y, AM_DL_W, AM_DL_H, s->confirmInstall ? "再确认安装" : "下载安装", s->confirmInstall);
  drawButton(c, AM_SBACK_X, AM_DL_Y, AM_SBACK_W, AM_DL_H, "返回");
}

void drawSettingsPage(AppMgrState* s, Canvas& c) {
  uiPageHeader(c, "商店源设置");
  String vals[4] = {s->storeCfgProxy, s->storeCfgOwner, s->storeCfgRepo, s->storeCfgRef};
  const char* titles[4] = {"代理前缀(空=直连)", "owner", "repo", "ref(分支或SHA)"};
  for (int i = 0; i < 4; ++i) {
    int y = AM_CFG_Y0 + i * AM_CFG_STEP;
    uiOutlined(c, 4, y, 188, AM_CFG_H, false);
    txtDraw(c, 8, y + 15, titles[i], TF_SMALL);
    txtRight(c, 188, y + 15, txtEllipsize(c, vals[i], 92, TF_SMALL).c_str(), TF_SMALL);
  }
  drawButton(c, AM_CFG_SAVE_X, AM_CFG_SAVE_Y, AM_CFG_SAVE_W, AM_CFG_SAVE_H, "保存并刷新");
  drawButton(c, AM_SBACK_X, AM_CFG_SAVE_Y, AM_SBACK_W, AM_CFG_SAVE_H, "取消");
}

void drawMenuOverlay(AppMgrState* s, Canvas& c) {
  static const char* labels[4] = {
      "直连 GitHub", "gh-proxy（默认代理）", "ghproxy.net（备用）", "自定义参数与源设置…"};
  uiActionList(c, labels, 4, s->storeMenuSel, 40, 24);
}

void appMgrDraw(void* p, Canvas& c) {
  AppMgrState* s = static_cast<AppMgrState*>(p);
  c.fillScreen(0);
  if (!s) return;
  if (s->kb.isOpen()) {
    s->kb.draw(c);
    return;
  }
  if (s->view == AM_VIEW_DETAIL) drawDetailPage(s, c);
  else if (s->view == AM_VIEW_STORE_DETAIL) drawStoreDetailPage(s, c);
  else if (s->view == AM_VIEW_STORE_SETTINGS) drawSettingsPage(s, c);
  else drawListPage(s, c);
  if (s->storeMenuOpen) drawMenuOverlay(s, c);
}

// ---------------- 事件与 Intent 通信 ----------------

void openAppDetail(AppMgrState* s, int idx) {
  if (!s->pkgs || idx < 0 || idx >= s->pkgCount) return;
  s->listSel = idx;
  copyField(s->selectedFile, sizeof(s->selectedFile), s->pkgs[idx].fileName);
  // 单次读取内嵌元数据补充 author/description/abi 展示；失败时保留基础信息与原因
  s->dAuthor[0] = '\0';
  s->dDesc[0] = '\0';
  s->dAbiText[0] = '\0';
  AppPkgEntry* entry = &s->pkgs[idx];
  ActPkgMeta dm;
  uint8_t dIcon[ACT_ICON_BYTES];
  uint32_t dFlags = 0;
  ActMetaErr dErr = ACT_META_ERR_OK;
  ActMetaStatus dSt = appPkgReadEmbedded(entry->appPath, dm, dIcon, dFlags, dErr);
  if (dSt == ACT_META_OK) {
    copyField(s->dAuthor, sizeof(s->dAuthor), dm.author[0] ? dm.author : "-");
    copyField(s->dDesc, sizeof(s->dDesc), dm.description[0] ? dm.description : "-");
    snprintf(s->dAbiText, sizeof(s->dAbiText), "ABI %d 兼容", (int)ACT_MODULE_API_VERSION);
  } else if (dSt == ACT_META_INVALID && dErr == ACT_META_ERR_ABI) {
    snprintf(s->dAbiText, sizeof(s->dAbiText), "ABI 不兼容");
    copyField(s->dDesc, sizeof(s->dDesc), "内嵌元数据读取失败");
  } else {
    copyField(s->dDesc, sizeof(s->dDesc), actMetaErrText(dErr));
  }
  s->view = AM_VIEW_DETAIL;
  s->confirmUninstall = false;
}

void openStoreDetail(AppMgrState* s, int idx, uint8_t returnView) {
  if (!s->storeItems || idx < 0 || idx >= s->storeCount) return;
  s->storeSel = idx;
  s->storeReturnView = returnView;
  s->view = AM_VIEW_STORE_DETAIL;
  s->confirmInstall = false;
  s->notice = "";
}

void applyProxyPreset(AppMgrState* s, const String& proxy) {
  String oldProxy = s->storeCfgProxy;
  s->storeCfgProxy = proxy;
  if (!saveStoreCfg(s)) {
    s->storeCfgProxy = oldProxy;
    return;
  }
  s->storeMenuOpen = false;
  s->tab = 1;
  requestIndexRefresh(s);
}

void applyMenuChoice(AppMgrState* s, int sel) {
  if (sel == 0) applyProxyPreset(s, String(""));
  else if (sel == 1) applyProxyPreset(s, String(STORE_PROXY_DEFAULT));
  else if (sel == 2) applyProxyPreset(s, String(STORE_PROXY_BACKUP));
  else {
    s->storeMenuOpen = false;
    s->view = AM_VIEW_STORE_SETTINGS;
  }
}

void openCfgKeyboard(AppMgrState* s, int field) {
  s->kbCfgField = field;
  if (field == 0) s->kb.open("代理前缀(空直连)", s->storeCfgProxy.c_str(), 120, false);
  else if (field == 1) s->kb.open("owner", s->storeCfgOwner.c_str(), 64, false);
  else if (field == 2) s->kb.open("repo", s->storeCfgRepo.c_str(), 64, false);
  else s->kb.open("分支或commit SHA", s->storeCfgRef.c_str(), 64, false);
}

void appMgrOnIntent(void* p, const Intent& intent) {
  AppMgrState* s = static_cast<AppMgrState*>(p);
  if (!s) return;
  if (s->kb.isOpen()) s->kb.close();
  s->storeMenuOpen = false;
  s->confirmInstall = false;
  s->confirmUninstall = false;
  refreshPkgs(s);

  if (intent.data.length() > 0 && intent.data.startsWith("/") &&
      storeIsSafeAppPath(intent.data.c_str(), true)) {
    String fn = intent.data;
    int slash = fn.lastIndexOf('/');
    if (slash >= 0) fn = fn.substring(slash + 1);
    for (int i = 0; i < s->pkgCount; ++i) {
      if (fn == s->pkgs[i].fileName) {
        s->tab = 0;
        openAppDetail(s, i);
        return;
      }
    }
    s->notice = "文件不在模块目录列表中，可先点「导入」安装";
  }
  s->tab = 0;
  s->view = AM_VIEW_LIST;
}

void appMgrOnResult(void* p, const IntentResult& r) {
  AppMgrState* s = static_cast<AppMgrState*>(p);
  if (!s) return;
  if (r.requestCode == IR_PICK_ELF) {
    if (!r.ok) {
      s->notice = "已取消导入";
      refreshPkgs(s);
      return;
    }
    if (!storeIsSafeAppPath(r.data.c_str(), true)) {
      s->notice = "所选文件路径不是有效的 .elf 路径";
      return;
    }
    PkgFs fs = makeSdPkgFs();
    StoreInspectHooks hooks;
    hooks.ctx = nullptr;
    hooks.elfPrecheck = sdHookElfPrecheck;
    hooks.readMeta = sdHookReadMeta;
    StoreInstallReport report;
    bool ok = storeImportLocal(r.data.c_str(), fs, hooks, report);
    if (ok) {
      modulesScan();
      refreshPkgs(s);
      s->notice = String("导入完成：") + report.message;
    } else {
      s->notice = String("导入失败：") + String(report.message[0] ? report.message : storeErrText(report.err));
    }
    return;
  }

  if (r.requestCode == IR_RUN_ELF) {
    if (r.data.length() > 0) s->notice = r.ok ? ("上次运行: " + r.data) : ("上次运行失败: " + r.data);
    else s->notice = "未运行/已取消";
    refreshPkgs(s);
    return;
  }
}

bool appMgrEvent(void* p, const Event& e) {
  AppMgrState* s = static_cast<AppMgrState*>(p);
  if (!s) return false;
  if (e.type == Event::TICK) {
    if (s->pendingIndexFetch || s->pendingInstall) {
      runPendingTasks(s);
      return true;
    }
    return false;
  }

  if (s->kb.isOpen()) {
    int r = s->kb.handleEvent(e);
    if (r == 2) {
      String val = String(s->kb.text());
      s->kb.close();
      if (s->kbCfgField == 0) s->storeCfgProxy = val;
      else if (s->kbCfgField == 1) s->storeCfgOwner = val;
      else if (s->kbCfgField == 2) s->storeCfgRepo = val;
      else if (s->kbCfgField == 3) s->storeCfgRef = val;
      s->kbCfgField = -1;
      return true;
    }
    if (r < 0) { s->kb.close(); s->kbCfgField = -1; return true; }
    return r == 1;
  }

  if (s->storeMenuOpen) {
    if (e.type == Event::BACK) { s->storeMenuOpen = false; return true; }
    if (e.type == Event::KEY) { s->storeMenuSel = (s->storeMenuSel + 3) % 4; return true; }
    if (e.type == Event::KEY2) { s->storeMenuSel = (s->storeMenuSel + 1) % 4; return true; }
    if (e.type == Event::CONFIRM) { applyMenuChoice(s, s->storeMenuSel); return true; }
    if (e.type == Event::TAP && e.y >= 40 && e.y < 136) {
      int item = (e.y - 40) / 24;
      if (item >= 0 && item < 4) { s->storeMenuSel = item; applyMenuChoice(s, item); }
      return true;
    }
    return true;
  }

  if (s->view == AM_VIEW_LIST && e.type == Event::TAP && e.y >= AM_TAB_Y && e.y < 40 && e.x < 132) {
    s->tab = (e.x < 66) ? 0u : 1u;
    s->confirmInstall = false;
    s->confirmUninstall = false;
    s->notice = "";
    if (s->tab == 1 && s->storeCount == 0) requestIndexRefresh(s);
    return true;
  }

  if (s->view == AM_VIEW_LIST) {
    if (s->tab == 0) {
      if (e.type == Event::KEY) {
        if (s->pkgCount > 0) s->listSel = (s->listSel + s->pkgCount - 1) % s->pkgCount;
        if (s->listSel >= s->listTop + AM_ROW_N) s->listTop = s->listSel - AM_ROW_N + 1;
        if (s->listSel < s->listTop) s->listTop = s->listSel;
        return true;
      }
      if (e.type == Event::KEY2) {
        if (s->pkgCount > 0) s->listSel = (s->listSel + 1) % s->pkgCount;
        if (s->listSel < s->listTop) s->listTop = s->listSel;
        if (s->listSel >= s->listTop + AM_ROW_N) s->listTop = s->listSel - AM_ROW_N + 1;
        return true;
      }
      if (e.type == Event::CONFIRM) { openAppDetail(s, s->listSel); return true; }
      if (e.type == Event::TAP) {
        if (e.y >= AM_ROW_Y0 && e.y < AM_ROW_Y0 + AM_ROW_N * AM_ROW_STEP) {
          int k = s->listTop + (e.y - AM_ROW_Y0) / AM_ROW_STEP;
          if (k >= 0 && k < s->pkgCount) {
            if (s->selectedFile[0] && strcmp(s->selectedFile, s->pkgs[k].fileName) == 0 && s->listSel == k) {
              openAppDetail(s, k);
            } else {
              s->listSel = k;
              copyField(s->selectedFile, sizeof(s->selectedFile), s->pkgs[k].fileName);
            }
          }
          return true;
        }
        if (e.y >= AM_IMP_Y && e.y < AM_IMP_Y + AM_IMP_H) {
          if (e.x >= AM_IMP_X && e.x < AM_IMP_X + AM_IMP_W) {
            bool okStart = mgr.startActivity(Intent(IA_PICK_FILE, "files", String(), ".elf"), IR_PICK_ELF);
            if (!okStart) s->notice = "无法打开文件选择（页面栈已满或未注册）";
            return true;
          }
          if (e.x >= AM_ALL_X && e.x < AM_ALL_X + AM_ALL_W) {
            bool okAll = mgr.startActivity(Intent(IA_OPEN, "elfrun"), IR_NONE);
            if (!okAll) s->notice = "无法打开 ELF 列表页";
            return true;
          }
          if (e.x >= AM_REF_X && e.x < AM_REF_X + AM_REF_W) {
            appPkgRecoverTxns();
            modulesScan();
            refreshPkgs(s);
            s->notice = String("已刷新，共 ") + String(s->pkgCount) + " 个 ELF";
            return true;
          }
        }
      }
      if (e.type == Event::BACK) return false;
      return false;
    }

    // 市场标签页（BOOT 上移 / PWR 下移）
    if (e.type == Event::KEY) {
      if (s->storeCount > 0) s->storeSel = (s->storeSel + s->storeCount - 1) % s->storeCount;
      if (s->storeSel < s->storeTop) s->storeTop = s->storeSel;
      if (s->storeSel >= s->storeTop + AM_ST_ROW_N) s->storeTop = s->storeSel - AM_ST_ROW_N + 1;
      return true;
    }
    if (e.type == Event::KEY2) {
      if (s->storeCount > 0) s->storeSel = (s->storeSel + 1) % s->storeCount;
      if (s->storeSel < s->storeTop) s->storeTop = s->storeSel;
      if (s->storeSel >= s->storeTop + AM_ST_ROW_N) s->storeTop = s->storeSel - AM_ST_ROW_N + 1;
      return true;
    }
    if (e.type == Event::CONFIRM) {
      if (s->storeCount > 0) openStoreDetail(s, s->storeSel, AM_VIEW_LIST);
      else s->pendingIndexFetch = true;
      return true;
    }
    if (e.type == Event::TAP) {
      if (e.y >= AM_SRC_Y && e.y < AM_SRC_Y + AM_SRC_H) {
        if (e.x >= AM_SRC_X && e.x < AM_SRC_X + AM_SRC_W) {
          applyProxyPreset(s, s->storeCfgProxy.length() ? String("") : String(STORE_PROXY_DEFAULT));
        } else if (e.x >= AM_SET_SRC_X && e.x < AM_SET_SRC_X + AM_SET_SRC_W) {
          s->storeMenuSel = 0;
          s->storeMenuOpen = true;
        }
        return true;
      }
      if (e.y >= AM_ST_ROW_Y0 && e.y < AM_ST_ROW_Y0 + AM_ST_ROW_N * AM_ST_ROW_STEP) {
        int k = s->storeTop + (e.y - AM_ST_ROW_Y0) / AM_ST_ROW_STEP;
        if (k >= 0 && k < s->storeCount) {
          if (s->storeSel == k) openStoreDetail(s, k, AM_VIEW_LIST);
          else s->storeSel = k;
        }
        return true;
      }
      if (e.y >= AM_ST_B_Y && e.y < AM_ST_B_Y + AM_ST_B_H) {
        if (e.x >= AM_ST_B1_X && e.x < AM_ST_B1_X + 60) {
          if (s->storeCount > 0) openStoreDetail(s, s->storeSel, AM_VIEW_LIST);
          else s->pendingIndexFetch = true;
        } else if (e.x >= AM_ST_B2_X && e.x < AM_ST_B2_X + 64) {
          requestIndexRefresh(s);
        } else if (e.x >= AM_ST_B3_X && e.x < AM_ST_B3_X + 60) {
          s->storeMenuOpen = true;
        }
        return true;
      }
    }
    if (e.type == Event::BACK) return false;
    return false;
  }

  if (s->view == AM_VIEW_DETAIL) {
    AppPkgEntry* entry = currentEntry(s);
    if (e.type == Event::BACK) { s->view = AM_VIEW_LIST; s->confirmUninstall = false; return true; }
    if (e.type == Event::TAP || e.type == Event::CONFIRM) {
      int bx = e.type == Event::TAP ? e.x : -1;
      int by = e.type == Event::TAP ? e.y : -1;
      bool hitRun = (e.type == Event::CONFIRM) ||
                    (bx >= AM_RUN_X && bx < AM_RUN_X + AM_RUN_W && by >= AM_RUN_Y && by < AM_RUN_Y + AM_RUN_H);
      bool hitUn = (bx >= AM_UN_X && bx < AM_UN_X + AM_UN_W && by >= AM_RUN_Y && by < AM_RUN_Y + AM_RUN_H);
      bool hitUpd = (bx >= AM_UPD_X && bx < AM_UPD_X + AM_UPD_W && by >= AM_RUN_Y && by < AM_RUN_Y + AM_RUN_H);
      bool hitBack = (bx >= AM_BACK_X && bx < AM_BACK_X + AM_BACK_W && by >= AM_BACK_Y && by < AM_BACK_Y + AM_BACK_H);

      if (hitBack) { s->view = AM_VIEW_LIST; s->confirmUninstall = false; return true; }
      if (hitRun) {
        if (!entry || !entry->verified) {
          s->notice = "ELF 预检未通过，不可运行";
          return true;
        }
        String pkgPath = String(entry->appPath);
        bool okStart = mgr.startActivity(Intent(IA_OPEN, "elfrun", pkgPath, String(entry->id)), IR_RUN_ELF);
        if (!okStart) {
          s->notice = "无法打开运行页（页面栈已满或未注册）";
          return true;
        }
        return true;
      }
      if (hitUn && entry) {
        if (!s->confirmUninstall) {
          s->confirmUninstall = true;
          s->notice = "再次点击「再确认卸载」删除该模块";
          return true;
        }
        PkgFs fs = makeSdPkgFs();
        StoreInstallReport rep;
        bool okU = storeUninstallPackage(entry->fileName, fs, rep);
        s->confirmUninstall = false;
        if (okU) {
          modulesScan();
          s->selectedFile[0] = '\0';
          refreshPkgs(s);
          s->view = AM_VIEW_LIST;
          s->notice = "已卸载（不影响来源原始文件）";
        } else {
          s->notice = String("卸载失败：") + rep.message;
        }
        return true;
      }
      if (hitUpd && entry) {
        for (int i = 0; i < s->storeCount; ++i) {
          if (strcmp(s->storeItems[i].id, entry->id) == 0) {
            openStoreDetail(s, i, AM_VIEW_DETAIL);
            return true;
          }
        }
        s->notice = "索引中未找到同 ID 包，请到市场标签拉取商店索引";
        return true;
      }
    }
    return false;
  }

  if (s->view == AM_VIEW_STORE_DETAIL) {
    if (e.type == Event::BACK) { s->view = s->storeReturnView; s->confirmInstall = false; return true; }
    if (e.type == Event::TAP || e.type == Event::CONFIRM) {
      bool hitDl = (e.type == Event::CONFIRM) ||
                   (e.x >= AM_DL_X && e.x < AM_DL_X + AM_DL_W && e.y >= AM_DL_Y && e.y < AM_DL_Y + AM_DL_H);
      bool hitBack = (e.x >= AM_SBACK_X && e.x < AM_SBACK_X + AM_SBACK_W && e.y >= AM_DL_Y && e.y < AM_DL_Y + AM_DL_H);
      if (hitBack) { s->view = s->storeReturnView; s->confirmInstall = false; return true; }
      if (hitDl) {
        if (s->storeSel < 0 || s->storeSel >= s->storeCount) return true;
        if (!s->confirmInstall) {
          s->confirmInstall = true;
          s->notice = "再次点击「再确认安装」开始 HTTPS 下载";
          return true;
        }
        s->confirmInstall = false;
        s->pendingInstall = true;
        s->pendingStoreIdx = s->storeSel;
        s->notice = "下载中，正在执行完整性校验与事务提交...";
        return true;
      }
    }
    return false;
  }

  // AM_VIEW_STORE_SETTINGS
  if (e.type == Event::BACK) { s->view = AM_VIEW_LIST; return true; }
  if (e.type == Event::TAP) {
    if (e.y >= AM_CFG_Y0 && e.y < AM_CFG_Y0 + 4 * AM_CFG_STEP && e.x >= 4 && e.x < 192) {
      int f = (e.y - AM_CFG_Y0) / AM_CFG_STEP;
      if (f >= 0 && f < 4) openCfgKeyboard(s, f);
      return true;
    }
    if (e.y >= AM_CFG_SAVE_Y && e.y < AM_CFG_SAVE_Y + AM_CFG_SAVE_H) {
      if (e.x >= AM_CFG_SAVE_X && e.x < AM_CFG_SAVE_X + AM_CFG_SAVE_W) {
        if (saveStoreCfg(s)) {
          s->view = AM_VIEW_LIST;
          s->tab = 1;
          requestIndexRefresh(s);
        }
        return true;
      }
      if (e.x >= AM_SBACK_X && e.x < AM_SBACK_X + AM_SBACK_W) {
        s->view = AM_VIEW_LIST;
        loadStoreCfg(s);
        return true;
      }
    }
  }
  return false;
}

void* appMgrCreate() {
  AppMgrState* s = new (std::nothrow) AppMgrState();
  if (!s) return nullptr;
  s->pkgs = new (std::nothrow) AppPkgEntry[APP_PKG_MAX];
  s->storeItems = new (std::nothrow) StoreItemMeta[STORE_INDEX_MAX_ITEMS];
  if (!s->pkgs || !s->storeItems) {
    delete[] s->pkgs;
    delete[] s->storeItems;
    delete s;
    return nullptr;
  }
  memset(s->pkgs, 0, sizeof(AppPkgEntry) * APP_PKG_MAX);
  memset(s->storeItems, 0, sizeof(StoreItemMeta) * STORE_INDEX_MAX_ITEMS);
  loadStoreCfg(s);
  appPkgRecoverTxns();
  refreshPkgs(s);
  return s;
}

void appMgrDestroy(void* p) {
  AppMgrState* s = static_cast<AppMgrState*>(p);
  if (!s) return;
  delete[] s->pkgs;
  delete[] s->storeItems;
  delete s;
}

}  // namespace

const App appMgrApp = {
  "appmgr", appMgrCreate, appMgrDestroy, nullptr, nullptr,
  appMgrDraw, appMgrEvent, 100, appMgrOnIntent, appMgrOnResult
};
