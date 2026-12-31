#pragma once
#include <Arduino.h>

// 语音输入：ES8311 麦克风录音 -> OpenAI/Whisper 兼容 /audio/transcriptions（HTTPS）
struct AsrConfig {
  String url;
  String key;
  String model;
};
AsrConfig asrConfigGet();
bool asrConfigSet(const AsrConfig& cfg);   // 持久化到 /.act.data/asr.txt，失败返回 false

// 录音（阻塞约 maxMs），随后在下一次 tick 上传到 ASR；返回是否开始成功
bool voiceBeginRecord(uint32_t maxMs = 4000);
// 非阻塞状态：0=进行中，1=识别完成（text 有效），-1=失败（err 有效）
int  voiceTick(String& text, String& err);
void voiceCancel();
const char* voiceStatus();
