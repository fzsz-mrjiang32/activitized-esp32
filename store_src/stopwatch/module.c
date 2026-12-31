/* 秒表驻留 ELF App（ABI v2，原内置版 apps_misc.cpp 外置化）。
 * 交互与内置版一致：BOOT 单击 = 开始/暂停；TAP 命中开始/暂停按钮或重置按钮；
 * TICK 节流刷新（宿主 100ms 节拍，act_app_tick_ms=100）。
 * 时间来源：TICK 事件 dx/dy 复用承载宿主 millis() 低 32 位（dx=低16位, dy=高16位）。
 * API 消耗面：draw_fill_rect/draw_rect/draw_text/text_width + 4 必需符号（无键盘）。 */
#include "act_module_api.h"

/* v2 能力探测唯一范式（与头文件注释一致） */
static int api_is_v2(const ActModuleApi* api) {
  return api && api->abi_version >= 2u &&
         api->struct_size >= __builtin_offsetof(ActModuleApi, kb_close) +
                             sizeof(ActAppKbCloseFn);
}

/* QEMU freestanding：非 2 幂除法用移位减法（避免 muluh，QEMU 8.2 未解码）。 */
static uint32_t divmod10u(uint32_t v, uint32_t* rem_out) {
  uint32_t rem = 0, q = 0;
  for (int i = 0; i < 32; ++i) {
    rem = (rem << 1) | (v >> 31);
    v <<= 1;
    q <<= 1;
    if (rem >= 10u) { rem -= 10u; q |= 1u; }
  }
  if (rem_out) *rem_out = rem;
  return q;
}

static uint32_t divmod60u(uint32_t v, uint32_t* rem_out) {
  uint32_t rem = 0, q = 0;
  for (int i = 0; i < 32; ++i) {
    rem = (rem << 1) | (v >> 31);
    v <<= 1;
    q <<= 1;
    if (rem >= 60u) { rem -= 60u; q |= 1u; }
  }
  if (rem_out) *rem_out = rem;
  return q;
}

/* ms -> 秒（除以 1000 = 连除三次 10） */
static uint32_t ms_to_sec(uint32_t ms) {
  uint32_t q = divmod10u(ms, 0);
  q = divmod10u(q, 0);
  return divmod10u(q, 0);
}

static void put2(char* out, uint32_t v) {
  uint32_t hi = divmod10u(v, 0);        /* v/10 */
  uint32_t lo = v - hi * 10u;
  if (hi > 9u) hi = 9u;                 /* 两位数钳位（>=100 分钟显示 99） */
  if (lo > 9u) lo = 9u;
  out[0] = (char)('0' + hi);
  out[1] = (char)('0' + lo);
}

static struct {
  uint8_t running;
  uint32_t startMs;
  uint32_t accumMs;
  int32_t lastSec;
  uint32_t nowMs;   /* 最近一次 TICK 携带的宿主时间 */
} sw;

static const ActModuleApi* g_api = 0;

static uint32_t sw_elapsed(void) {
  return sw.accumMs + (sw.running ? (sw.nowMs - sw.startMs) : 0u);
}

static void sw_toggle(void) {
  if (sw.running) {
    sw.accumMs += sw.nowMs - sw.startMs;
    sw.running = 0;
    sw.lastSec = -1;
  } else {
    sw.startMs = sw.nowMs;
    sw.running = 1;
  }
}

static void sw_reset(void) {
  sw.running = 0;
  sw.accumMs = 0;
  sw.lastSec = -1;
}

static void sw_text_center(int16_t cx, int16_t baseline, const char* s,
                           uint8_t font, uint8_t color) {
  if (!g_api || !g_api->draw_text) return;
  uint32_t n = 0;
  while (s[n]) ++n;
  int16_t w = g_api->text_width ? g_api->text_width(s, n, font) : 0;
  g_api->draw_text((int16_t)(cx - w / 2), baseline, s, n, font, color);
}

ACT_MODULE_ENTRY int32_t act_module_entry(const ActModuleApi* api,
                                          const char* arg, uint32_t arg_len) {
  (void)arg; (void)arg_len;
  if (!api_is_v2(api)) return -1;   /* 非 v2 宿主拒绝驻留（一次性预检入口） */
  g_api = api;
  return 0;
}

/* 必需驻留符号：create 复位计时状态；0 = 成功 */
int32_t act_app_create(const ActModuleApi* api, const char* arg, uint32_t arg_len) {
  (void)arg; (void)arg_len;
  if (!api_is_v2(api)) return -1;
  g_api = api;
  sw.running = 0;
  sw.startMs = 0;
  sw.accumMs = 0;
  sw.lastSec = -1;
  sw.nowMs = 0;
  return 0;
}

void act_app_draw(const ActModuleApi* api) {
  if (!api_is_v2(api)) return;
  g_api = api;

  uint32_t sec = ms_to_sec(sw_elapsed());
  uint32_t min = divmod60u(sec, &sec);

  char buf[8];
  put2(buf, min);
  buf[2] = ':';
  put2(buf + 3, sec);
  buf[5] = '\0';

  api->draw_fill_rect(0, 0, 200, 200, 0);
  /* 大数字 MM:SS：font 5（HUGE），居中于 (100, baseline 86)，与内置版一致 */
  {
    uint32_t n = 0;
    while (buf[n]) ++n;
    int16_t w = api->text_width ? api->text_width(buf, n, 5u) : 0;
    api->draw_text((int16_t)(100 - w / 2), 86, buf, n, 5u, 1u);
  }

  /* 两个描边按钮（坐标与内置版一致：开始/暂停 + 重置） */
  api->draw_rect(12, 106, 84, 38, 1u);
  sw_text_center(54, 130, sw.running ? "\xe6\x9a\x82\xe5\x81\x9c" /* 暂停 */
                                     : "\xe5\xbc\x80\xe5\xa7\x8b" /* 开始 */, 2u, 1u);
  api->draw_rect(104, 106, 84, 38, 1u);
  sw_text_center(146, 130, "\xe9\x87\x8d\xe7\xbd\xae" /* 重置 */, 1u, 1u);
}

int32_t act_app_event(const ActModuleApi* api, const ActAppEvent* ev) {
  if (!api_is_v2(api) || !ev) return 0;
  g_api = api;
  switch (ev->type) {
    case ACT_APP_EV_TICK: {
      sw.nowMs = ((uint32_t)(uint16_t)ev->dy << 16) | (uint32_t)(uint16_t)ev->dx;
      if (!sw.running) return 0;
      int32_t sec = (int32_t)ms_to_sec(sw_elapsed());
      if (sec == sw.lastSec) return 0;
      sw.lastSec = sec;
      return 1;   /* 秒变化 -> 需要重绘 */
    }
    case ACT_APP_EV_KEY:
      sw_toggle();
      return 1;
    case ACT_APP_EV_TAP:
      if (ev->y >= 104 && ev->y <= 146) {
        if (ev->x >= 10 && ev->x < 100) { sw_toggle(); return 1; }
        if (ev->x >= 100 && ev->x < 192) { sw_reset(); return 1; }
      }
      return 0;
    case ACT_APP_EV_BACK:
      return 0;   /* 未消费：宿主默认 finish 退出 */
    default:
      return 0;
  }
}

void act_app_destroy(const ActModuleApi* api) {
  (void)api;
  sw.running = 0;
  sw.startMs = 0;
  sw.accumMs = 0;
  sw.lastSec = -1;
  sw.nowMs = 0;
}

uint32_t act_app_tick_ms(void) {
  return 100u;
}
