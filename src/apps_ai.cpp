#include "apps.h"
#include "ui.h"
#include "config.h"
#include "net.h"
#include "keyboard.h"
#include "component.h"
#include "ai.h"
#include "voice_input.h"
#include <stdio.h>

// ============================== AI 对话 ==============================
// OpenAI 兼容 API（默认 DeepSeek）；配置见设置 > AI 设置。
// 对话页：顶部返回 + 清空，中部 ScrollView 显示问答，底部输入框/发送。
enum AiPhase : uint8_t { AI_IDLE, AI_THINKING, AI_DONE, AI_ERR };

struct AiState {
  ScrollView view;
  String transcript;
  bool wrapped = false;
  String prompt;
  String answer;
  String err;
  AiPhase phase = AI_IDLE;
  SoftKeyboard kb;
  Button* topBtns[2] = {nullptr};
  ComponentPanel topPanel;
};

static const int AI_TEXT_H = 138;
static const int AI_INPUT_Y = 170, AI_INPUT_H = 26;
COMPONENT_ASSERT_TOUCHABLE(180, AI_INPUT_H);

static void aiDestroy(void* p) {
  AiState* s = (AiState*)p;
  for (int i = 0; i < 2; i++) delete s->topBtns[i];
  delete s;
}

static void aiDraw(void* p, Canvas& c) {
  AiState* s = (AiState*)p;
  c.fillScreen(0);
  if (s->kb.isOpen()) { s->kb.draw(c); return; }

  // 顶部：返回 / 清空
  s->topBtns[0]->setBox(CBox(4, 16, 92, 22));
  s->topBtns[1]->setBox(CBox(104, 16, 92, 22));
  s->topPanel.draw(c);
  c.drawLine(0, 40, SCR_W - 1, 40, 1);

  if (!s->wrapped) {
    String viewText = s->transcript;
    if (s->phase == AI_THINKING) viewText += "\n思考中...";
    else if (s->answer.length()) viewText += "\n" + s->answer;
    else if (s->err.length()) viewText += "\n" + s->err;
    s->view.wrap(c, viewText, 190, TF_SMALL);
    s->wrapped = true;
  }
  s->view.draw(c, 4, 42, 192, AI_TEXT_H, 15, TF_SMALL);

  c.drawRoundRect(4, AI_INPUT_Y, 146, AI_INPUT_H, 4, 1);
  String hint = s->prompt.length() ? s->prompt : String("点此输入问题");
  txtDraw(c, 10, AI_INPUT_Y + 17, txtEllipsize(c, hint, 134, TF_SMALL).c_str(), TF_SMALL);
  c.drawRoundRect(154, AI_INPUT_Y, 42, AI_INPUT_H, 4, 1);
  txtCenter(c, 175, AI_INPUT_Y + 17, "发送", TF_SMALL);
}

static bool aiEvent(void* p, const Event& e) {
  AiState* s = (AiState*)p;
  if (s->kb.isOpen()) {
    int r = s->kb.handleEvent(e);
    if (r == 2) {
      String v = String(s->kb.text());
      v.trim();
      s->kb.close();
      if (v.length() && s->phase != AI_THINKING) {
        s->prompt = v;
        s->answer = ""; s->err = "";
        s->phase = AI_THINKING;
        s->wrapped = false;
      }
      return true;
    }
    if (r < 0) { s->kb.close(); return true; }
    return r != 0;
  }
  if (e.type == Event::TICK && s->phase == AI_THINKING) {
    bool ok = aiAsk(s->prompt, s->answer, s->err);
    s->phase = ok ? AI_DONE : AI_ERR;
    String q = s->transcript;
    q += "\n> " + s->prompt + "\n";
    if (ok) q += s->answer;
    else q += "[错误] " + s->err;
    q += "\n";
    // 控制历史长度，防止 ScrollView 过大
    if (q.length() > 3600) q = q.substring(q.length() - 3600);
    s->transcript = q;
    s->prompt = "";
    s->wrapped = false;
    return true;
  }
  if (e.type == Event::TAP && e.y < 40) {
    if (s->topPanel.handle(e)) {
      if (e.x < 100) return false;   // 返回由 AppManager 处理
      s->transcript = "AI 对话\n";
      s->answer = ""; s->err = ""; s->wrapped = false;
      return true;
    }
    return false;
  }
  if (e.type == Event::SWIPE) { s->view.scrollBy(e.dy < 0 ? 4 : -4); return true; }
  if (e.type == Event::KEY)  { s->view.scrollBy(-5); return true; }
  if (e.type == Event::KEY2) { s->view.scrollBy(5);  return true; }
  if (e.type == Event::TAP) {
    if (e.y >= AI_INPUT_Y && e.x >= 154) {
      // 未提问时点「发送」等同打开输入
    }
    s->kb.open("输入问题", "", 160, false);
    return true;
  }
  return false;
}

static void* aiCreateState() {
  AiState* s = new AiState();
  s->transcript = "AI 对话\n";
  s->topBtns[0] = new Button(CBox(4, 16, 92, 22), "<", []() {}, 0, false, TF_BODY,
                             Button::ALIGN_CENTER, Button::STYLE_LINE);
  s->topBtns[1] = new Button(CBox(104, 16, 92, 22), "清空", []() {}, 1, false, TF_SMALL,
                             Button::ALIGN_CENTER, Button::STYLE_LINE);
  for (int i = 0; i < 2; i++) s->topPanel.add(s->topBtns[i]);
  return s;
}

const App aiApp = {
  "ai", aiCreateState, aiDestroy, nullptr, nullptr,
  aiDraw, aiEvent, 300
};

// ============================== 通用 API 配置页 ==============================
enum CfgKind : uint8_t { CFG_AI, CFG_ASR };
struct ApiCfgState {
  CfgKind kind;
  String url, key, model;
  String msg;                    // 保存结果提示（显式状态，不再静默）
  Button* btns[3] = {nullptr};
  ComponentPanel panel;
  int edit = -1;
  SoftKeyboard kb;
};

static const int CFG_Y = 30, CFG_H = 30;
COMPONENT_ASSERT_TOUCHABLE(192, CFG_H);

static void cfgLoad(ApiCfgState* s) {
  if (s->kind == CFG_AI) {
    AiConfig c = aiConfigGet();
    s->url = c.url; s->key = c.key; s->model = c.model;
  } else {
    AsrConfig c = asrConfigGet();
    s->url = c.url; s->key = c.key; s->model = c.model;
  }
}
static void cfgSave(ApiCfgState* s) {
  // A2：setter 真持久化并检查返回值，给显式保存结果提示
  bool ok = (s->kind == CFG_AI) ? aiConfigSet({s->url, s->key, s->model})
                                : asrConfigSet({s->url, s->key, s->model});
  s->msg = ok ? "已保存到 SD 卡" : "保存失败（SD 未就绪）";
}
static void cfgSync(ApiCfgState* s) {
  s->btns[0]->setLabel("URL: " + (s->url.length() > 26 ? s->url.substring(0, 26) + "…" : s->url));
  s->btns[1]->setLabel("Key: " + (s->key.length() ? String("********") : String("未设置")));
  s->btns[2]->setLabel("模型: " + s->model);
}

static void* cfgCreate(void* kindPtr) {
  ApiCfgState* s = new ApiCfgState();
  s->kind = (CfgKind)(uintptr_t)kindPtr;
  cfgLoad(s);
  static const char* titles[3] = {"API URL", "API Key", "模型名"};
  for (int i = 0; i < 3; i++) {
    s->btns[i] = new Button(CBox(4, CFG_Y + i * (CFG_H + 3), 192, CFG_H), "",
                            [s, i]() {
                              s->edit = i;
                              const char* init = (i == 0) ? s->url.c_str()
                                               : (i == 1) ? s->key.c_str()
                                                          : s->model.c_str();
                              s->kb.open(titles[i], init, 180, i == 1);
                            },
                            (uint8_t)i, false, TF_SMALL, Button::ALIGN_LEFT,
                            Button::STYLE_LINE);
    s->panel.add(s->btns[i]);
  }
  s->panel.focus(0);
  cfgSync(s);
  return s;
}
static void cfgDestroy(void* p) {
  ApiCfgState* s = (ApiCfgState*)p;
  for (int i = 0; i < 3; i++) delete s->btns[i];
  delete s;
}
static void cfgDraw(void* p, Canvas& c) {
  ApiCfgState* s = (ApiCfgState*)p;
  c.fillScreen(0);
  if (s->kb.isOpen()) { s->kb.draw(c); return; }
  txtDraw(c, 6, 25, s->kind == CFG_AI ? "AI API (OpenAI兼容)" : "语音识别 (Whisper)", TF_SMALL);
  c.drawLine(0, 28, SCR_W - 1, 28, 1);
  s->panel.draw(c);
  if (s->msg.length()) txtCenter(c, SCR_W / 2, 194, s->msg.c_str(), TF_SMALL);
}
static bool cfgEvent(void* p, const Event& e) {
  ApiCfgState* s = (ApiCfgState*)p;
  if (s->kb.isOpen()) {
    int r = s->kb.handleEvent(e);
    if (r == 2) {
      String v = String(s->kb.text()); v.trim();
      int f = s->edit;
      s->kb.close();
      if (f == 0 && v.startsWith("https://")) s->url = v;
      else if (f == 1) s->key = v;
      else if (f == 2 && v.length()) s->model = v;
      cfgSave(s); cfgSync(s);
      return true;
    }
    if (r < 0) { s->kb.close(); return true; }
    return r != 0;
  }
  return s->panel.handle(e);
}

static void* aiCfgCreate() { return cfgCreate((void*)(uintptr_t)CFG_AI); }
static void* asrCfgCreate() { return cfgCreate((void*)(uintptr_t)CFG_ASR); }

const App aiCfgApp = {
  "aicfg", aiCfgCreate, cfgDestroy, nullptr, nullptr,
  cfgDraw, cfgEvent, 0
};
const App asrCfgApp = {
  "asrcfg", asrCfgCreate, cfgDestroy, nullptr, nullptr,
  cfgDraw, cfgEvent, 0
};
