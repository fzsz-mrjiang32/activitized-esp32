#pragma once
#include <Arduino.h>
#include "app.h"

// ------------------------- Activity 注册表 -------------------------
// 内置 App 与未来外部模块统一通过注册表暴露给 Intent 路由和 Launcher。
// Launcher 不再硬编码 App 指针表，只从注册表按 slot 取项。
struct AppDescriptor {
  const char* name;       // Activity 注册名（Intent.target）
  const char* label;      // Launcher 显示名
  const App* app;
  uint8_t icon;           // ui.h 的 IconKind
  uint8_t slot;           // Launcher 排序（越小越靠前）
  bool launcher;          // 是否出现在 Launcher
  bool external;          // 是否由外部模块动态注册
};

class AppRegistry {
 public:
  static const int kMax = 32;
  static void add(const AppDescriptor& d);
  static const App* find(const char* name);
  static const AppDescriptor* descriptor(const char* name);
  static int count();
  static int launcherCount();
  static const AppDescriptor& launcherAt(int i);   // 已按 slot 排序
  static void init();                              // 注册全部内置 Activity
};
