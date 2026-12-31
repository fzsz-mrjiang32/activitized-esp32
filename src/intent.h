#pragma once
#include <Arduino.h>
#include <stdint.h>

// ------------------------- 标准 Intent 契约 -------------------------
// Activity 之间唯一的通信方式。禁止再新增跨 App 的 g_xxx 全局通道。
enum IntentAction : uint8_t {
  IA_NONE = 0,
  IA_OPEN,        // 打开指定 Activity（target 必填，data 可带参数）
  IA_PLAY,        // 播放媒体（data=文件路径或 URL）
  IA_EDIT,        // 编辑文本（data=文件路径）
  IA_VIEW,        // 查看文件（data=文件路径）
  IA_PICK_FILE,   // 选择任意文件（extra=扩展名过滤）
  IA_PICK_KEY,    // 选择 SSH 私钥
  IA_PICK_PUSH,   // 选择 ADB 推送源文件
};

struct Intent {
  IntentAction action = IA_NONE;
  const char* target = nullptr;   // 目标 Activity 注册名（"files"/"music"/...）
  String data;                    // 主数据：路径 / 关键词 / URL
  String extra;                   // 附加参数：扩展名过滤 / 提示标题
  Intent() = default;
  Intent(IntentAction a, const char* t, const String& d = String(), const String& e = String())
      : action(a), target(t), data(d), extra(e) {}
  bool valid() const { return action != IA_NONE && target != nullptr; }
};

// 标准请求码：同一个 Activity 发起多个 startActivity 时用于区分回调
enum IntentRequest : int32_t {
  IR_NONE       = 0,
  IR_PICK_KEY   = 1,   // 选择 SSH 私钥
  IR_PICK_PUSH  = 2,   // 选择 ADB 推送源文件
  IR_PICK_FILE  = 3,   // 通用文件选择
  IR_PICK_ELF   = 4,   // 应用管理器选择本地 .elf 导入
  IR_RUN_ELF    = 5,   // 应用管理器请求 elfrun 确认运行
};

static_assert(IR_NONE == 0 && IR_PICK_KEY == 1 && IR_PICK_PUSH == 2 && IR_PICK_FILE == 3,
              "existing IntentRequest values");
static_assert(IR_PICK_ELF == 4 && IR_RUN_ELF == 5 &&
              IR_PICK_ELF > IR_PICK_FILE && IR_RUN_ELF > IR_PICK_ELF,
              "IntentRequest values must be unique and appended");
static_assert(IA_PICK_FILE == 5, "IntentAction values unchanged");

// Activity 结果：finish() 弹出当前 Activity 后回传给下一层的 onResult。
struct IntentResult {
  int32_t requestCode = 0;
  bool ok = false;
  String data;
  IntentResult() = default;
  IntentResult(int32_t rc, bool o, const String& d = String())
      : requestCode(rc), ok(o), data(d) {}
};
