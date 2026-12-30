#pragma once
#include "app.h"

extern const App launcherApp;
extern const App authApp;
extern const App clockApp;
extern const App filesApp;
extern const App musicApp;
extern const App weatherApp;
extern const App wifiApp;
extern const App syncApp;
extern const App readerApp;
extern const App notesApp;
extern const App calcApp;
extern const App stopwatchApp;
extern const App batteryApp;
extern const App settingsApp;
extern const App aboutApp;
extern const App powerApp;
extern const App touchCalApp;
extern const App githubApp;
extern const App mailApp;
extern const App remoteApp;
extern const App aiApp;
extern const App aiCfgApp;
extern const App asrCfgApp;
extern const App spotifyCfgApp;

// 文件管理作为 SSH 私钥选择 Activity 时的全局通道
extern bool   g_selectSshKeyMode;
extern String g_selectedSshKeyPath;
extern bool   g_sshKeyResultValid;   // 文件管理已给出明确选择结果（含"不使用密钥"/取消）
