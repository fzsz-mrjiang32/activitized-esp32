#include "voice_input.h"
#include "audio.h"
#include "httpcache.h"
#include "net.h"
#include "store.h"
#include "ai.h"
#include <stdio.h>
#include <string.h>

#define ASR_DEFAULT_URL "https://api.openai.com/v1/audio/transcriptions"
#define ASR_DEFAULT_MODEL "whisper-1"

// 语音识别免配置：优先从 /.act.data/asr.txt 读（行序 KEY/URL/MODEL 或 KEY= 等），
// 未单独配置时直接复用 AI 的 /.act.data/ai.txt 中的 API Key，放一张卡即可开箱识别。
AsrConfig asrConfigGet() {
  AsrConfig c;
  c.url = ASR_DEFAULT_URL;
  c.model = ASR_DEFAULT_MODEL;
  String txt;
  int line = 0;
  if (sdReady() && sdReadText(actPath("asr.txt"), txt, 1024)) {
    int pos = 0;
    while (pos < (int)txt.length()) {
      int nl = txt.indexOf('\n', pos);
      if (nl < 0) nl = txt.length();
      String s = txt.substring(pos, nl);
      pos = nl + 1;
      s.trim();
      if (s.length() == 0 || s.startsWith("#")) continue;
      if (s.startsWith("KEY=")) { c.key = s.substring(4); c.key.trim(); continue; }
      if (s.startsWith("URL=")) { c.url = s.substring(4); c.url.trim(); continue; }
      if (s.startsWith("MODEL=")) { c.model = s.substring(6); c.model.trim(); continue; }
      if (line == 0) c.key = s;
      else if (line == 1) c.url = s;
      else if (line == 2) c.model = s;
      line++;
    }
  }
  if (!c.key.length()) c.key = aiConfigGet().key;
  return c;
}

// A2：真持久化到 /.act.data/asr.txt（KEY=/URL=/MODEL=，与 asrConfigGet 解析兼容）
bool asrConfigSet(const AsrConfig& cfg) {
  if (!sdReady()) return false;
  String txt = "KEY=" + cfg.key + "\nURL=" + cfg.url + "\nMODEL=" + cfg.model + "\n";
  return sdWriteText(actPath("asr.txt"), txt);
}

namespace {
enum VState : uint8_t { VS_IDLE, VS_RECORDING, VS_UPLOADING };
VState    s_state = VS_IDLE;
uint8_t*  s_wav = nullptr;
size_t    s_wavLen = 0;
String    s_text;
String    s_err;
const char* s_status = "";
}

bool voiceBeginRecord(uint32_t maxMs) {
  if (s_state != VS_IDLE) return false;
  s_err = ""; s_text = "";
  if (!netConnected()) { s_err = "未连接 WiFi"; s_status = "需联网识别"; s_state = VS_IDLE; return false; }
  AsrConfig cfg = asrConfigGet();
  if (!cfg.url.startsWith("https://") || !cfg.key.length()) {
    s_err = "请在 /.act.data/ai.txt 写入 API Key";
    s_status = "需卡上凭证";
    s_state = VS_IDLE;
    return false;
  }
  s_wav = micRecordWav(s_wavLen, maxMs);
  if (!s_wav) {
    s_err = "麦克风录音失败";
    s_status = "录音失败";
    return false;
  }
  s_state = VS_UPLOADING;
  s_status = "识别中...";
  return true;
}

static String extractText(const String& body) {
  int p = body.indexOf("\"text\"");
  if (p < 0) return "";
  p = body.indexOf('"', p + 6);
  if (p < 0) return "";
  p++;
  String out;
  while (p < (int)body.length()) {
    char c = body[p++];
    if (c == '"') return out;
    if (c == '\\' && p < (int)body.length()) {
      char e = body[p++];
      if (e == 'n') out += ' ';
      else out += e;
    } else out += c;
  }
  return out;
}

int voiceTick(String& text, String& err) {
  text = ""; err = "";
  if (s_state != VS_UPLOADING || !s_wav) return 0;
  AsrConfig cfg = asrConfigGet();

  // multipart/form-data: model + file
  String boundary = "----ESP32Boundary7MA4YWxk";
  String head;
  head += "--" + boundary + "\r\n";
  head += "Content-Disposition: form-data; name=\"model\"\r\n\r\n";
  head += cfg.model + "\r\n";
  head += "--" + boundary + "\r\n";
  head += "Content-Disposition: form-data; name=\"file\"; filename=\"rec.wav\"\r\n";
  head += "Content-Type: audio/wav\r\n\r\n";

  const String tail = "\r\n--" + boundary + "--\r\n";
  size_t total = head.length() + s_wavLen + tail.length();
  uint8_t* body = (uint8_t*)malloc(total);
  if (!body) {
    free(s_wav); s_wav = nullptr;
    s_state = VS_IDLE; s_err = "内存不足"; s_status = "识别失败";
    err = s_err; return -1;
  }
  memcpy(body, head.c_str(), head.length());
  memcpy(body + head.length(), s_wav, s_wavLen);
  memcpy(body + head.length() + s_wavLen, tail.c_str(), tail.length());
  free(s_wav); s_wav = nullptr;

  String headers = "Authorization: Bearer " + cfg.key + "\n"
                   "Content-Type: multipart/form-data; boundary=" + boundary + "\n";
  String resp;
  int code = 0;
  bool ok = httpsPostRaw(cfg.url, headers, body, total, resp, &code, 25000);
  free(body);
  s_state = VS_IDLE;
  if (!ok) {
    s_err = "ASR HTTP " + String(code);
    s_status = "识别失败";
    err = s_err;
    return -1;
  }
  String result = extractText(resp);
  if (result.length() == 0) {
    s_err = "ASR 无文字返回";
    s_status = "识别为空";
    err = s_err;
    return -1;
  }
  s_text = result;
  s_status = "";
  text = s_text;
  return 1;
}

void voiceCancel() {
  if (s_wav) { free(s_wav); s_wav = nullptr; }
  s_state = VS_IDLE;
  s_status = "";
}

const char* voiceStatus() { return s_status; }
