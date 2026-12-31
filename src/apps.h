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
extern const App vpnApp;
extern const App elfRunnerApp;
extern const App appMgrApp;

// VPN 本地代理轮询（由主循环非阻塞调用）
void vpnProxyPoll();

// 跨 Activity 通信全部通过 intent.h 的 Intent / IntentResult 与 mgr.startActivity/finish，
// 本文件不再声明任何跨 App 全局状态通道。
