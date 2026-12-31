#include "registry.h"
#include "apps.h"
#include "ui.h"
#include <string.h>

static AppDescriptor s_apps[AppRegistry::kMax];
static int s_count = 0;

void AppRegistry::add(const AppDescriptor& d) {
  if (!d.name || !d.app) return;
  for (int i = 0; i < s_count; i++) {
    if (strcmp(s_apps[i].name, d.name) == 0) { s_apps[i] = d; return; }  // 同名覆盖
  }
  if (s_count >= kMax) return;
  s_apps[s_count++] = d;
}

const App* AppRegistry::find(const char* name) {
  const AppDescriptor* d = descriptor(name);
  return d ? d->app : nullptr;
}

const AppDescriptor* AppRegistry::descriptor(const char* name) {
  if (!name) return nullptr;
  for (int i = 0; i < s_count; i++) {
    if (strcmp(s_apps[i].name, name) == 0) return &s_apps[i];
  }
  return nullptr;
}

int AppRegistry::count() { return s_count; }

int AppRegistry::launcherCount() {
  int n = 0;
  for (int i = 0; i < s_count; i++) if (s_apps[i].launcher) n++;
  return n;
}

const AppDescriptor& AppRegistry::launcherAt(int i) {
  static const AppDescriptor kEmpty = {"", "", nullptr, 0, 0, false, false};
  if (i < 0) return kEmpty;
  // 按 slot 升序取第 i 个（容量 <=32，线性排名即可，无需改动注册表数组）
  for (int k = 0; k < s_count; k++) {
    if (!s_apps[k].launcher) continue;
    int rank = 0;
    for (int j = 0; j < s_count; j++) {
      if (!s_apps[j].launcher) continue;
      if (s_apps[j].slot < s_apps[k].slot ||
          (s_apps[j].slot == s_apps[k].slot && j < k)) rank++;
    }
    if (rank == i) return s_apps[k];
  }
  return kEmpty;
}

void AppRegistry::init() {
  s_count = 0;
  // 内置 Activity：slot 0..19 按原 Launcher 顺序
  add({"launcher",  "主页",     &launcherApp,  IC_SYNC,      0,  false, false});
  add({"auth",      "令牌",     &authApp,      IC_AUTH,      0,  true,  false});
  add({"clock",     "时钟",     &clockApp,     IC_CLOCK,     1,  true,  false});
  add({"weather",   "天气",     &weatherApp,   IC_WEATHER,   2,  true,  false});
  add({"music",     "音乐",     &musicApp,     IC_MUSIC,     3,  true,  false});
  add({"files",     "文件",     &filesApp,     IC_FILES,     4,  true,  false});
  add({"notes",     "笔记",     &notesApp,     IC_NOTES,     5,  true,  false});
  add({"reader",    "阅读",     &readerApp,    IC_READER,    6,  true,  false});
  // calc/stopwatch 已 ELF 化外置（store/packages/calc|stopwatch.elf），slot 7/8 保留空洞不重排
  add({"battery",   "电量",     &batteryApp,   IC_BATTERY,   9,  true,  false});
  add({"wifi",      "网络",     &wifiApp,      IC_WIFI,      10, true,  false});
  add({"sync",      "对时",     &syncApp,      IC_SYNC,      11, true,  false});
  add({"settings",  "设置",     &settingsApp,  IC_SETTINGS,  12, true,  false});
  add({"about",     "关于",     &aboutApp,     IC_ABOUT,     13, true,  false});
  add({"power",     "电源",     &powerApp,     IC_POWER,     14, true,  false});
  add({"github",    "GitHub",   &githubApp,    IC_GITHUB,    15, true,  false});
  add({"mail",      "邮件",     &mailApp,      IC_MAIL,      16, true,  false});
  add({"remote",    "远程",     &remoteApp,    IC_REMOTE,    17, true,  false});
  add({"ai",        "AI",       &aiApp,        IC_AI,        18, true,  false});
  add({"vpn",       "VPN",      &vpnApp,       IC_SYNC,      19, true,  false});
  // 外置应用管理器：内置宿主 Activity，slot 20 排在原 20 个桌面图标之后
  add({"appmgr",    "应用",     &appMgrApp,    IC_FOLDER,    20, true,  false});
  // 仅通过 Intent 启动的子 Activity
  add({"touchcal",  "触摸校准", &touchCalApp,  IC_SETTINGS,  20, false, false});
  add({"spotify",   "Spotify",  &spotifyCfgApp,IC_MUSIC,     21, false, false});
  add({"aicfg",     "AI 设置",  &aiCfgApp,     IC_AI,        22, false, false});
  add({"asrcfg",    "语音设置", &asrCfgApp,    IC_VOICE,     23, false, false});
  // 原生 ELF 一次性确认运行页：不进 Launcher，不注册外部模块
  add({"elfrun",    "原生模块", &elfRunnerApp, IC_BOLT,      24, false, false});
  // 驻留 ELF App 宿主 Activity：仅经 launcher 外置条目 Intent 进入（launcher=false）
  add({"elfapp",    "外置应用", &elfAppApp,    IC_BOLT,      25, false, false});
}
