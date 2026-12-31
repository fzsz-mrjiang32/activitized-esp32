#include "apps.h"
#include "ui.h"
#include "config.h"
#include "module_elf.h"
#include "elf_loader.h"
#include "keyboard.h"
#include <Arduino.h>
#include <esp_heap_caps.h>
#include <string.h>

// 「外置应用」驻留宿主 Activity（label 外置应用，slot 25，launcher=false，仅 Intent 进入）。
// 状态机：IDLE -> (onIntent 同步加载) -> RUNNING / ERROR；BACK 未消费由 Manager 默认
// finish(IntentResult(0,false,""))。加载时机定稿为 onIntent 同步（包体毫秒级，
// 失败立即进错误页，避免 TICK 前绘制空页）。
//
// 单实例纪律：同一时刻仅允许 1 份 ELF 驻留（MALLOC_CAP_INTERNAL|MALLOC_CAP_EXEC 有限，
// 多实例已被 PRD P2 明确否定）。结构性保证：只有 launcher/appmgr 会 startActivity("elfapp")，
// 退出必经 destroy 卸载；仍在加载入口以模块级 s_bound + elfAppLoaded() 双重守卫兜底。
//
// Canvas 绑定纪律（唯一绑定者）：v2 绘制回调仅在 elfAppDraw 的绑定窗口内可解引用
// s_drawCanvas；进入窗口前绑定、返回后立即置空。单线程 + 仅栈顶 elfapp 调用。
//
// 键盘异步模型：模块经 api->kb_open 受理后本页进入 kbPending，期间全部事件路由给
// SoftKeyboard，模块收不到任何事件（TICK 也暂停）；提交/取消各回传一次 ACT_APP_EV_TEXT
// （取消时 text_len==0），模块收到回传前重复 kb_open 返回 0（宿主强制兜底）。
//
// v1 一次性模块误入：act_module_entry 初始化成功但缺少任一必需 act_app_* 符号时，
// 错误页明确提示"该模块不是驻留应用"，引导改走「应用 → 全部ELF」一次性运行。

namespace {

enum ElfState : uint8_t { ES_IDLE = 0, ES_LOADING, ES_RUNNING, ES_ERROR };

struct ElfAppState {
  ElfState state = ES_IDLE;
  bool kbPending = false;
  SoftKeyboard kb;              // 宿主软键盘（模块 kb_open 受理后进入待决）
};

// ---- 驻留镜像与 v2 API 表：进程级单实例，地址在整个驻留期间稳定 ----
static actelf::ElfLoadedImage s_img;
static bool s_bound = false;          // 当前有模块驻留（create..destroy 之间）
static bool s_residentErr = false;    // 错误页：v1 模块缺 act_app_*
static uint32_t s_elfTickMs = 0;      // act_app_tick_ms() 返回值；0 = 不转发 TICK
static uint32_t s_lastTickFwdMs = 0;
static String s_pkgPath;              // 驻留期间保持有效（arg/arg_view 数据源）
static const char* s_argPtr = nullptr;
static uint32_t s_argLen = 0;

static bool s_kbOpenPending = false;
static bool s_kbTextPending = false;  // kb_close 触发的延迟空 TEXT 回传
static uint16_t s_kbTextLen = 0;
static char s_kbTextBuf[ACT_APP_TEXT_MAX + 1];

static Canvas* s_drawCanvas = nullptr;
static ElfAppState* s_uiState = nullptr;   // 当前 UI 实例（单实例；仅 elfapp 自己使用）
static String s_lastError;                 // 错误页文案（ES_ERROR 时有效）

typedef int32_t (*AppCreateFn)(const ActModuleApi*, const char*, uint32_t);
typedef void (*AppDrawFn)(const ActModuleApi*);
typedef int32_t (*AppEventFn)(const ActModuleApi*, const ActAppEvent*);
typedef void (*AppDestroyFn)(const ActModuleApi*);
typedef uint32_t (*AppTickMsFn)(void);

static AppCreateFn s_fnCreate = nullptr;
static AppDrawFn s_fnDraw = nullptr;
static AppEventFn s_fnEvent = nullptr;
static AppDestroyFn s_fnDestroy = nullptr;
static AppTickMsFn s_fnTickMs = nullptr;

// ---- v2 API 回调实现（文件级 static；绘制回调仅在绑定窗口内解引用） ----

static void api_log_write(const uint8_t* data, uint32_t len) {
  if (len > 0u && !data) return;
  Serial.write(data, len);
}

static uint32_t api_host_mix(uint32_t a, uint32_t b) {
  return (a * 0x45d9f3bU) ^ (b + 0x9e3779b9U);
}

static const uint8_t* api_arg_view(uint32_t* out_len) {
  if (out_len) *out_len = s_argLen;
  return reinterpret_cast<const uint8_t*>(s_argPtr);
}

static void api_draw_pixel(int16_t x, int16_t y, uint8_t color) {
  if (s_drawCanvas) s_drawCanvas->drawPixel(x, y, color);
}

static void api_fill_rect(int16_t x, int16_t y, int16_t w, int16_t h, uint8_t color) {
  if (s_drawCanvas) s_drawCanvas->fillRect(x, y, w, h, color);
}

static void api_draw_rect(int16_t x, int16_t y, int16_t w, int16_t h, uint8_t color) {
  if (s_drawCanvas) s_drawCanvas->drawRect(x, y, w, h, color);
}

static void api_draw_text(int16_t x, int16_t baseline, const char* utf8,
                          uint32_t len, uint8_t font_id, uint8_t color) {
  if (!s_drawCanvas || !utf8 || len == 0) return;
  if (font_id > 5u) font_id = 5u;   // 钳到 TextFont 0..5
  char buf[129];
  uint32_t n = len > 128u ? 128u : len;
  memcpy(buf, utf8, n);
  buf[n] = '\0';
  txtDraw(*s_drawCanvas, x, baseline, buf, (TextFont)font_id, color);
}

static int16_t api_text_width(const char* utf8, uint32_t len, uint8_t font_id) {
  if (!s_drawCanvas || !utf8 || len == 0) return 0;
  if (font_id > 5u) font_id = 5u;
  char buf[129];
  uint32_t n = len > 128u ? 128u : len;
  memcpy(buf, utf8, n);
  buf[n] = '\0';
  return txtWidth(*s_drawCanvas, buf, (TextFont)font_id);
}

static uint8_t api_kb_open(const char* prompt, const char* initial, uint8_t maxlen) {
  ElfAppState* st = s_uiState;
  if (!st || s_kbOpenPending) return 0;   // 待决期间重复 open 一律拒绝
  st->kb.open(prompt && prompt[0] ? prompt : "输入",
              initial ? initial : "",
              maxlen ? maxlen : 60, false);
  s_kbOpenPending = true;
  st->kbPending = true;
  return 1;
}

static void api_kb_close(void) {
  ElfAppState* st = s_uiState;
  if (!st || !s_kbOpenPending) return;
  st->kb.close();
  st->kbPending = false;
  s_kbOpenPending = false;
  // 模块主动放弃 = 等效取消：延迟回传一次空 TEXT（避免在模块事件处理内重入）
  s_kbTextPending = true;
  s_kbTextLen = 0;
  s_kbTextBuf[0] = '\0';
}

static ActModuleApi buildApiTable() {
  ActModuleApi api;
  memset(&api, 0, sizeof(api));
  api.struct_size = (uint32_t)sizeof(ActModuleApi);
  api.abi_version = (uint32_t)ACT_MODULE_API_VERSION;
  api.log_write = api_log_write;
  api.host_mix = api_host_mix;
  api.arg_view = api_arg_view;
  api.draw_pixel = api_draw_pixel;
  api.draw_fill_rect = api_fill_rect;
  api.draw_rect = api_draw_rect;
  api.draw_text = api_draw_text;
  api.text_width = api_text_width;
  api.kb_open = api_kb_open;
  api.kb_close = api_kb_close;
  return api;
}

// 函数局部 static：首次加载时初始化，驻留期间地址与内容稳定（模块可缓存指针）。
static ActModuleApi& apiTable() {
  static ActModuleApi tbl = buildApiTable();
  return tbl;
}

// ---- 事件翻译：宿主 Event -> ActAppEvent POD ----

static void translateEvent(const Event& e, ActAppEvent* out) {
  memset(out, 0, sizeof(*out));
  switch (e.type) {
    case Event::TAP:      out->type = ACT_APP_EV_TAP; out->x = e.x; out->y = e.y; break;
    case Event::TICK: {
      // 定稿：TICK 用 dx/dy 复用承载 millis() 低 32 位（dx=低16位, dy=高16位）
      uint32_t now = millis();
      out->type = ACT_APP_EV_TICK;
      out->dx = (int16_t)(now & 0xFFFFu);
      out->dy = (int16_t)((now >> 16) & 0xFFFFu);
      break;
    }
    case Event::BACK:     out->type = ACT_APP_EV_BACK; break;
    case Event::SWIPE:    out->type = ACT_APP_EV_SWIPE; out->x = e.x; out->y = e.y;
                          out->dx = e.dx; out->dy = e.dy; break;
    case Event::KEY:      out->type = ACT_APP_EV_KEY; break;
    case Event::KEY2:     out->type = ACT_APP_EV_KEY2; break;
    case Event::KEY_LONG: out->type = ACT_APP_EV_KEY_LONG; break;
    case Event::CONFIRM:  out->type = ACT_APP_EV_CONFIRM; break;
    case Event::LONG_TAP: out->type = ACT_APP_EV_LONG_TAP; out->x = e.x; out->y = e.y; break;
    default:              out->type = ACT_APP_EV_NONE; break;
  }
}

// ---- 加载/卸载（零泄漏：destroy 固定序 act_app_destroy -> elfAppUnload） ----

static void unloadResident() {
  if (s_bound && s_fnDestroy) {
    s_fnDestroy(&apiTable());
  }
  elfAppUnload(s_img);
  if (elfExecLiveBlocks() != 0) {
    // 断言块计数归零：真机上只记录日志不 panic（数据块随 elfUnload 一起归还）
    Serial.printf("[elfapp] LEAK exec_live_blocks=%d\n", elfExecLiveBlocks());
  }
  s_fnCreate = nullptr;
  s_fnDraw = nullptr;
  s_fnEvent = nullptr;
  s_fnDestroy = nullptr;
  s_fnTickMs = nullptr;
  s_bound = false;
  s_elfTickMs = 0;
  s_kbOpenPending = false;
  s_kbTextPending = false;
  s_kbTextLen = 0;
  s_argPtr = nullptr;
  s_argLen = 0;
  s_drawCanvas = nullptr;
}

static bool loadResident(ElfAppState* s, const String& path, String& errMsg) {
  if (s_bound || elfAppLoaded()) {
    errMsg = "已有 ELF 应用驻留，请先退出当前外置应用";
    return false;
  }
  if (path.length() == 0) {
    errMsg = "未指定 .elf 驻留应用路径";
    return false;
  }
  String low = path;
  low.toLowerCase();
  if (!low.endsWith(".elf")) {
    errMsg = "传入路径不是 .elf 驻留应用";
    return false;
  }

  s_pkgPath = path;
  s_argPtr = s_pkgPath.c_str();
  s_argLen = (uint32_t)s_pkgPath.length();
  String err;
  if (!elfAppLoadFile(s_pkgPath.c_str(), &apiTable(), s_img, err)) {
    errMsg = err;
    s_argPtr = nullptr;
    s_argLen = 0;
    return false;
  }

  // 解析 4 必需 + 1 可选符号（v1 一次性模块在此被识别并明确提示）
  s_fnCreate = reinterpret_cast<AppCreateFn>(elfFindSymbol(&s_img, "act_app_create"));
  s_fnDraw = reinterpret_cast<AppDrawFn>(elfFindSymbol(&s_img, "act_app_draw"));
  s_fnEvent = reinterpret_cast<AppEventFn>(elfFindSymbol(&s_img, "act_app_event"));
  s_fnDestroy = reinterpret_cast<AppDestroyFn>(elfFindSymbol(&s_img, "act_app_destroy"));
  s_fnTickMs = reinterpret_cast<AppTickMsFn>(elfFindSymbol(&s_img, "act_app_tick_ms"));
  if (!s_fnCreate || !s_fnDraw || !s_fnEvent || !s_fnDestroy) {
    s_residentErr = true;
    elfAppUnload(s_img);
    s_argPtr = nullptr;
    s_argLen = 0;
    errMsg = "该模块不是驻留应用（缺少 act_app_* 接口），请在 应用 → 全部ELF 中一次性运行";
    return false;
  }
  s_residentErr = false;

  int32_t rc = s_fnCreate(&apiTable(), s_argPtr, s_argLen);
  if (rc != 0) {
    elfAppUnload(s_img);
    s_argPtr = nullptr;
    s_argLen = 0;
    errMsg = String("act_app_create 返回 ") + String((long)rc) + "，拒绝驻留";
    return false;
  }

  s_elfTickMs = s_fnTickMs ? s_fnTickMs() : 0u;
  s_lastTickFwdMs = millis();
  s_bound = true;
  Serial.printf("[elfapp] resident tick_ms=%lu\n", (unsigned long)s_elfTickMs);
  s->state = ES_RUNNING;
  return true;
}

// 键盘回传（提交/取消统一：一次 ACT_APP_EV_TEXT，取消时 text_len==0）
static void deliverKbText() {
  if (!s_fnEvent) { s_kbTextPending = false; return; }
  ActAppEvent ev;
  memset(&ev, 0, sizeof(ev));
  ev.type = ACT_APP_EV_TEXT;
  ev.text_len = s_kbTextLen;
  ev.text = s_kbTextBuf;
  s_fnEvent(&apiTable(), &ev);
  s_kbTextPending = false;
}

// ---- 绘制 ----

static void drawError(Canvas& c, const String& msg) {
  uiPageHeader(c, "外置应用");
  int y = 46;
  if (s_residentErr) {
    txtDraw(c, 6, y, "非驻留应用", TF_MID);
    y += 22;
  }
  // 错误原因按 20 字符/行近似折行（UTF-8 中文场景）
  String rest = msg;
  while (rest.length() > 0 && y < 150) {
    String line = rest.substring(0, 20);
    rest = rest.substring(line.length());
    txtDraw(c, 6, y, line.c_str(), TF_SMALL);
    y += 15;
  }
  char heapBuf[48];
  snprintf(heapBuf, sizeof(heapBuf), "内部RAM余量约 %u KB",
           (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024));
  txtDraw(c, 6, 158, heapBuf, TF_SMALL);
  txtDraw(c, 6, 174, "可执行内存余量以真机实测为准", TF_SMALL);
  uiFooterHint(c, "双击 BOOT 返回");
}

static void elfAppDraw(void* p, Canvas& c) {
  ElfAppState* s = (ElfAppState*)p;
  if (s->state == ES_RUNNING && s_bound && s_fnDraw) {
    // 键盘主动关闭的延迟回传：在下一次交互前下发空 TEXT
    if (s_kbTextPending && !s->kbPending) deliverKbText();
    c.fillScreen(0);
    s_drawCanvas = &c;               // 绑定窗口开始
    s_fnDraw(&apiTable());
    s_drawCanvas = nullptr;          // 绑定窗口结束
    if (s->kbPending) s->kb.draw(c); // 键盘子页覆盖绘制
    return;
  }
  c.fillScreen(0);
  if (s->state == ES_ERROR) {
    drawError(c, s_lastError);
    return;
  }
  txtCenter(c, SCR_W / 2, 100, s->state == ES_LOADING ? "正在加载外置应用..." : "外置应用", TF_BODY);
}

static void* elfAppCreate() {
  ElfAppState* s = new ElfAppState();
  s_uiState = s;
  return s;
}

static void elfAppDestroy(void* p) {
  // 固定序：act_app_destroy -> elfAppUnload（全部 EXEC/数据块归还，计数归零）
  unloadResident();
  s_uiState = nullptr;
  s_lastError = "";
  delete (ElfAppState*)p;
}

static bool elfAppEvent(void* p, const Event& e) {
  ElfAppState* s = (ElfAppState*)p;
  if (!s_bound || !s_fnEvent) return false;

  // 模块主动 kb_close 的延迟取消回传
  if (s_kbTextPending && !s->kbPending) {
    deliverKbText();
  }

  // 键盘待决：全部事件路由给 SoftKeyboard，模块收不到任何事件
  if (s->kbPending) {
    int r = s->kb.handleEvent(e);
    if (r == 2) {                    // 提交
      s->kb.close();
      s->kbPending = false;
      s_kbOpenPending = false;
      const char* t = s->kb.text();
      uint16_t n = 0;
      while (t && t[n] && n < ACT_APP_TEXT_MAX) { s_kbTextBuf[n] = t[n]; ++n; }
      s_kbTextBuf[n] = '\0';
      s_kbTextLen = n;
      deliverKbText();
      return true;
    }
    if (r == -1) {                   // BOOT 双击取消
      s->kb.close();
      s->kbPending = false;
      s_kbOpenPending = false;
      s_kbTextLen = 0;
      s_kbTextBuf[0] = '\0';
      deliverKbText();
      return true;
    }
    return r != 0;
  }

  if (e.type == Event::TICK) {
    if (s_elfTickMs == 0) return false;   // 模块未声明 tick：永不转发
    uint32_t now = millis();
    if (now - s_lastTickFwdMs < s_elfTickMs) return false;
    s_lastTickFwdMs = now;
    ActAppEvent ev;
    translateEvent(e, &ev);
    int32_t consumed = s_fnEvent(&apiTable(), &ev);
    return consumed != 0;
  }

  if (e.type == Event::BACK) {
    ActAppEvent ev;
    translateEvent(e, &ev);
    int32_t consumed = s_fnEvent(&apiTable(), &ev);
    if (consumed) return true;        // 模块消费 BACK
    return false;                     // 未消费 -> Manager 默认 finish
  }

  ActAppEvent ev;
  translateEvent(e, &ev);
  if (ev.type == ACT_APP_EV_NONE) return false;
  int32_t consumed = s_fnEvent(&apiTable(), &ev);
  return consumed != 0;
}

static void elfAppOnIntent(void* p, const Intent& intent) {
  ElfAppState* s = (ElfAppState*)p;
  if (s->state == ES_RUNNING && s_bound) {
    // 单实例守卫兜底：驻留期间再次收到 onIntent 直接进错误页
    s->state = ES_ERROR;
    s_lastError = "已有 ELF 应用驻留，请先退出当前外置应用";
    return;
  }
  s->state = ES_LOADING;
  String err;
  if (loadResident(s, intent.data, err)) {
    s_lastError = "";
    return;
  }
  s->state = ES_ERROR;
  s_lastError = err;
}

}  // namespace

const App elfAppApp = {
  "elfapp", elfAppCreate, elfAppDestroy, nullptr, nullptr,
  elfAppDraw, elfAppEvent, 100, elfAppOnIntent, nullptr
};
