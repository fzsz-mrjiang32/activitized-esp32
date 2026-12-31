#pragma once
#include <Arduino.h>

// OpenAI 兼容 Chat Completions API（DeepSeek / OpenAI / 兼容中转等，强制 HTTPS）
struct AiConfig {
  String url;
  String key;
  String model;
};
AiConfig aiConfigGet();
bool aiConfigSet(const AiConfig& cfg);   // 持久化到 /.act.data/ai.txt，失败返回 false

// 阻塞请求一次问答（主循环 TICK 调用）；成功返回 true
bool aiAsk(const String& prompt, String& reply, String& err);
