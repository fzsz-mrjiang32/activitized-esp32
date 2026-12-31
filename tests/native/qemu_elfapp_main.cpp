/* QEMU Xtensa 驻留 ELF App 集成 harness：实现与固件 src/apps_elfapp.cpp 同构的
 * 宿主最小模型（v2 API 表 + Canvas 绘制记录器 + 假键盘 + 事件泵），链接生产
 * src/elf_loader.cpp 真实加载 store/packages/{stopwatch,calc}.elf。
 *
 * 场景（argv[1]）：
 *   stopwatch  秒表事件序列：KEY/TAP 开始 -> TICK 序列 -> 暂停 -> 重置 -> BACK，
 *              断言 draw 文本（00:02/00:00/00:01）与状态；
 *   calc       计算器 TAP 序列 2 3 + 1 9 * 2 = 断言结果行 "61"；
 *              追加 2^10=1024（sf_pow）与 DEG sin(30)=0.5（sf_sin 精度）；
 *   v1reject   v1 一次性模块（无 act_app_*）-> 缺必需符号走错误路径；
 *   kb         宿主键盘异步模型：kb_open 受理/重复拒绝/提交回传 TEXT。
 * 退出码 0 且输出 ELFAPP_OK 表示全部断言通过；泄漏由 live_blocks==0 断言。 */
#include <stddef.h>
#include <stdint.h>
#include "act_module_api.h"
#include "elf_loader.h"
#include "embedded_app_pkgs.h"

extern "C" {
int32_t act_sys_write(uint32_t fd, const void* buf, uint32_t len);
int32_t act_sys_exit(int32_t code);
int32_t act_sys_brk(uint32_t addr);
int32_t act_sys_mprotect(uint32_t addr, uint32_t len, uint32_t prot);
int harness_main(int argc, const char** argv);
}

extern "C" void* memcpy(void* dst, const void* src, size_t n) {
  uint8_t* d = static_cast<uint8_t*>(dst);
  const uint8_t* s = static_cast<const uint8_t*>(src);
  for (size_t i = 0; i < n; ++i) d[i] = s[i];
  return dst;
}
extern "C" void* memset(void* dst, int c, size_t n) {
  uint8_t* d = static_cast<uint8_t*>(dst);
  for (size_t i = 0; i < n; ++i) d[i] = (uint8_t)c;
  return dst;
}
extern "C" void* memmove(void* dst, const void* src, size_t n) {
  uint8_t* d = static_cast<uint8_t*>(dst);
  const uint8_t* s = static_cast<const uint8_t*>(src);
  if (d < s) {
    for (size_t i = 0; i < n; ++i) d[i] = s[i];
  } else if (d > s) {
    for (size_t i = n; i > 0; --i) d[i - 1u] = s[i - 1u];
  }
  return dst;
}
extern "C" int memcmp(const void* a, const void* b, size_t n) {
  const uint8_t* x = static_cast<const uint8_t*>(a);
  const uint8_t* y = static_cast<const uint8_t*>(b);
  for (size_t i = 0; i < n; ++i) {
    if (x[i] != y[i]) return (int)x[i] - (int)y[i];
  }
  return 0;
}
extern "C" size_t strlen(const char* s) {
  size_t n = 0;
  if (!s) return 0;
  while (s[n]) ++n;
  return n;
}

namespace {

using namespace actelf;

/* ---------------- 输出工具（避免 muluh 的十进制转换） ---------------- */

static void write_all(const char* s, uint32_t n) {
  uint32_t done = 0;
  while (done < n) {
    int32_t r = act_sys_write(1u, s + done, n - done);
    if (r <= 0) return;
    done += (uint32_t)r;
  }
}
static void write_str(const char* s) { if (s) write_all(s, (uint32_t)strlen(s)); }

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
static void write_u32(uint32_t v) {
  char buf[12];
  uint32_t pos = 12;
  do {
    uint32_t rem = 0;
    v = divmod10u(v, &rem);
    buf[--pos] = (char)('0' + rem);
  } while (v != 0);
  write_all(buf + pos, 12u - pos);
}
static void write_i32(int32_t v) {
  if (v < 0) { write_str("-"); write_u32((uint32_t)(-(v + 1)) + 1u); }
  else write_u32((uint32_t)v);
}

static bool streq(const char* a, const char* b) {
  if (!a || !b) return false;
  while (*a && *b) { if (*a != *b) return false; ++a; ++b; }
  return *a == *b;
}

/* ---------------- EXEC 分配器（PROT_NONE guard + canary + 泄漏计数） ---------------- */

static constexpr uint32_t kSlotCount = 8u;
static constexpr uint32_t kSlotStride = 0x100000u;
static constexpr uint32_t kPage = 0x1000u;
static constexpr uint32_t kDataOff = kPage;
static constexpr uint32_t kDataWindow = kSlotStride - 2u * kPage;
static constexpr uint8_t kCanaryByte = 0xA5u;

struct TrackSlot {
  uintptr_t region_base;
  void* block_base;
  uint32_t block_size;
  uint32_t data_pages;
  bool active;
};
static TrackSlot g_slots[kSlotCount];
static bool g_alloc_ready = false;
static int32_t g_live_blocks = 0;
static bool g_canary_ok = true;
static bool g_alloc_error = false;

static bool init_allocator() {
  if (g_alloc_ready) return true;
  int32_t cur = act_sys_brk(0u);
  if (cur <= 0) return false;
  uint32_t base = ((uint32_t)cur + kPage - 1u) & ~(kPage - 1u);
  uint32_t total = kSlotCount * kSlotStride;
  if ((uint32_t)act_sys_brk(base + total) != base + total) return false;
  if (act_sys_mprotect(base, total, 0u) != 0) return false;
  for (uint32_t i = 0; i < kSlotCount; ++i) {
    g_slots[i].region_base = base + i * kSlotStride;
    g_slots[i].active = false;
  }
  g_alloc_ready = true;
  return true;
}

static TrackSlot* slot_by_base(void* p) {
  for (uint32_t i = 0; i < kSlotCount; ++i) {
    if (g_slots[i].active && g_slots[i].block_base == p) return &g_slots[i];
  }
  return nullptr;
}

static void* hook_alloc_exec(void* ctx, uint32_t size, uint32_t align) {
  (void)ctx;
  if (!g_alloc_ready || size == 0 || align > 64u) return nullptr;
  uint32_t needed = (size + 128u + kPage - 1u) & ~(kPage - 1u);
  if (needed > kDataWindow) return nullptr;
  for (uint32_t i = 0; i < kSlotCount; ++i) {
    TrackSlot& s = g_slots[i];
    if (s.active) continue;
    uintptr_t data_start = s.region_base + kDataOff;
    if (act_sys_mprotect((uint32_t)data_start, needed, 7u) != 0) return nullptr;
    s.block_base = reinterpret_cast<void*>(data_start + 64u);
    s.block_size = size;
    s.data_pages = needed;
    s.active = true;
    uint8_t* b = static_cast<uint8_t*>(s.block_base);
    for (uint32_t k = 0; k < 64u; ++k) {
      b[-(int32_t)(64u - k)] = kCanaryByte;
      b[size + k] = kCanaryByte;
    }
    ++g_live_blocks;
    return s.block_base;
  }
  return nullptr;
}

static void hook_free_exec(void* ctx, void* ptr, uint32_t size) {
  (void)ctx;
  TrackSlot* s = slot_by_base(ptr);
  if (!s) { g_alloc_error = true; return; }
  const uint8_t* b = static_cast<const uint8_t*>(ptr);
  for (uint32_t i = 1; i <= 64u; ++i) {
    if (b[-(int32_t)i] != kCanaryByte) g_canary_ok = false;
    if (b[s->block_size + i - 1u] != kCanaryByte) g_canary_ok = false;
  }
  if (s->block_size != size) g_canary_ok = false;
  if (act_sys_mprotect((uint32_t)(s->region_base + kDataOff), s->data_pages, 0u) != 0) {
    g_alloc_error = true;
  }
  s->active = false;
  s->block_base = nullptr;
  s->block_size = 0;
  s->data_pages = 0;
  --g_live_blocks;
}

static bool hook_prepare_exec(void* ctx, void* base, uint32_t size) {
  (void)ctx;
  if (!base || size == 0) return false;
  uintptr_t lo = reinterpret_cast<uintptr_t>(base) & ~(uintptr_t)(kPage - 1u);
  uintptr_t hi = (reinterpret_cast<uintptr_t>(base) + size + kPage - 1u) &
                 ~(uintptr_t)(kPage - 1u);
  return act_sys_mprotect((uint32_t)lo, (uint32_t)(hi - lo), 7u) == 0;
}

static uint32_t hook_stack_free(void* ctx) {
  (void)ctx;
  return 65536u;
}

static ElfPlatformHooks g_hooks = {
  hook_alloc_exec, hook_free_exec, hook_prepare_exec, hook_stack_free, nullptr,
};

/* ---------------- v2 宿主桩：绘制记录器 + 假键盘 ---------------- */

struct DrawRec {
  uint8_t op;                 /* 0=pixel 1=fill 2=rect 3=text */
  int16_t x, y, w, h;
  uint8_t font, color;
  char text[80];
};
static constexpr int kDrawCap = 512;
static DrawRec g_draw[kDrawCap];
static int g_draw_n = 0;

static void draw_reset() { g_draw_n = 0; }

static void rec_text(int16_t x, int16_t y, const char* s, uint8_t font, uint8_t color) {
  if (g_draw_n >= kDrawCap) return;
  DrawRec& r = g_draw[g_draw_n++];
  r.op = 3;
  r.x = x; r.y = y; r.w = 0; r.h = 0;
  r.font = font; r.color = color;
  uint32_t i = 0;
  for (; s[i] && i < sizeof(r.text) - 1u; ++i) r.text[i] = s[i];
  r.text[i] = '\0';
}

static void api_draw_pixel(int16_t x, int16_t y, uint8_t color) {
  if (g_draw_n < kDrawCap) {
    DrawRec& r = g_draw[g_draw_n++];
    r.op = 0; r.x = x; r.y = y; r.w = 1; r.h = 1;
    r.font = 0; r.color = color; r.text[0] = '\0';
  }
}
static void api_fill_rect(int16_t x, int16_t y, int16_t w, int16_t h, uint8_t color) {
  if (g_draw_n < kDrawCap) {
    DrawRec& r = g_draw[g_draw_n++];
    r.op = 1; r.x = x; r.y = y; r.w = w; r.h = h;
    r.font = 0; r.color = color; r.text[0] = '\0';
  }
}
static void api_draw_rect(int16_t x, int16_t y, int16_t w, int16_t h, uint8_t color) {
  if (g_draw_n < kDrawCap) {
    DrawRec& r = g_draw[g_draw_n++];
    r.op = 2; r.x = x; r.y = y; r.w = w; r.h = h;
    r.font = 0; r.color = color; r.text[0] = '\0';
  }
}
static void api_draw_text(int16_t x, int16_t baseline, const char* utf8,
                          uint32_t len, uint8_t font_id, uint8_t color) {
  if (!utf8 || len == 0) return;
  if (g_draw_n < kDrawCap) {
    DrawRec& r = g_draw[g_draw_n++];
    r.op = 3; r.x = x; r.y = baseline; r.w = 0; r.h = 0;
    r.font = font_id; r.color = color;
    uint32_t i = 0;
    for (; i < len && i < sizeof(r.text) - 1u; ++i) r.text[i] = utf8[i];
    r.text[i] = '\0';
  }
}
static int16_t api_text_width(const char* utf8, uint32_t len, uint8_t font_id) {
  /* 确定性宽度：每个 UTF-8 字符 10px（calc 的 tail-fit 依赖单调性即可） */
  (void)font_id;
  if (!utf8 || len == 0) return 0;
  int16_t chars = 0;
  for (uint32_t i = 0; i < len; ++i) {
    if (((uint8_t)utf8[i] & 0xC0u) != 0x80u) ++chars;
  }
  return (int16_t)(chars * 10);
}

static char g_kb_prompt[64];
static int g_kb_opens = 0;
static int g_kb_closes = 0;
static int g_kb_pending = 0;

static uint8_t api_kb_open(const char* prompt, const char* initial, uint8_t maxlen) {
  (void)initial;
  if (g_kb_pending) return 0;          /* 待决期间重复 open 拒绝（宿主兜底） */
  g_kb_pending = 1;
  ++g_kb_opens;
  uint32_t i = 0;
  for (; prompt && prompt[i] && i < sizeof(g_kb_prompt) - 1u; ++i) g_kb_prompt[i] = prompt[i];
  g_kb_prompt[i] = '\0';
  (void)maxlen;
  return 1;
}
static void api_kb_close(void) {
  if (!g_kb_pending) return;
  g_kb_pending = 0;
  ++g_kb_closes;
}

static void api_log_write(const uint8_t* data, uint32_t len) {
  if (len > 0u && !data) return;
  write_all(reinterpret_cast<const char*>(data), len);
}
static uint32_t api_host_mix(uint32_t a, uint32_t b) {
  return (a * 0x45d9f3bU) ^ (b + 0x9e3779b9U);
}
static const char* g_arg_path = "";
static const uint8_t* api_arg_view(uint32_t* out_len) {
  if (out_len) *out_len = (uint32_t)strlen(g_arg_path);
  return reinterpret_cast<const uint8_t*>(g_arg_path);
}

static ActModuleApi make_api() {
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

/* ---------------- 驻留宿主最小模型（与 apps_elfapp.cpp 同构） ---------------- */

typedef int32_t (*AppCreateFn)(const ActModuleApi*, const char*, uint32_t);
typedef void (*AppDrawFn)(const ActModuleApi*);
typedef int32_t (*AppEventFn)(const ActModuleApi*, const ActAppEvent*);
typedef void (*AppDestroyFn)(const ActModuleApi*);
typedef uint32_t (*AppTickMsFn)(void);

struct Resident {
  ElfLoadedImage img;
  ActModuleApi api;
  AppCreateFn f_create;
  AppDrawFn f_draw;
  AppEventFn f_event;
  AppDestroyFn f_destroy;
  AppTickMsFn f_tick;
  uint32_t tick_ms;
  int32_t text_events;        /* 模块收到的 TEXT 事件计数 */
};

static void resident_text_counter(const ActAppEvent* ev) {
  (void)ev;
}

static int resident_load(Resident* rs, const uint8_t* data, uint32_t size,
                         const char* pkg_path, const char** err_kind) {
  memset(rs, 0, sizeof(*rs));
  rs->api = make_api();
  g_arg_path = pkg_path;
  ElfErrorDetail detail;
  elfClearDetail(&detail);
  ElfError err = elfLoad(&g_hooks, nullptr, data, size, nullptr, 0, &rs->img, &detail);
  if (err != ELF_OK) { *err_kind = "load_failed"; return 1; }
  int32_t rc = 0;
  err = elfCallEntry(&rs->img, &g_hooks, &rs->api, pkg_path,
                     (uint32_t)strlen(pkg_path), &rc, &detail);
  if (err != ELF_OK || rc != 0) { *err_kind = "entry_rejected"; return 2; }
  rs->f_create = reinterpret_cast<AppCreateFn>(elfFindSymbol(&rs->img, "act_app_create"));
  rs->f_draw = reinterpret_cast<AppDrawFn>(elfFindSymbol(&rs->img, "act_app_draw"));
  rs->f_event = reinterpret_cast<AppEventFn>(elfFindSymbol(&rs->img, "act_app_event"));
  rs->f_destroy = reinterpret_cast<AppDestroyFn>(elfFindSymbol(&rs->img, "act_app_destroy"));
  rs->f_tick = reinterpret_cast<AppTickMsFn>(elfFindSymbol(&rs->img, "act_app_tick_ms"));
  if (!rs->f_create || !rs->f_draw || !rs->f_event || !rs->f_destroy) {
    /* v1 一次性模块：缺必需 act_app_*（与 apps_elfapp 错误路径一致：立即卸载零泄漏） */
    elfUnload(&g_hooks, &rs->img);
    memset(rs, 0, sizeof(*rs));
    *err_kind = "not_resident";
    return 3;
  }
  rs->tick_ms = rs->f_tick ? rs->f_tick() : 0u;
  int32_t crc = rs->f_create(&rs->api, pkg_path, (uint32_t)strlen(pkg_path));
  if (crc != 0) { *err_kind = "create_rejected"; return 4; }
  return 0;
}

static void resident_unload(Resident* rs) {
  if (rs->f_destroy) rs->f_destroy(&rs->api);
  elfUnload(&g_hooks, &rs->img);
  memset(rs, 0, sizeof(*rs));
}

static int32_t resident_event(Resident* rs, const ActAppEvent* ev) {
  if (ev->type == ACT_APP_EV_TEXT) ++rs->text_events;
  return rs->f_event(&rs->api, ev);
}

static void resident_draw(Resident* rs) {
  draw_reset();
  rs->f_draw(&rs->api);
}

/* 诊断输出：本帧结果行（baseline 86）与表达式行文本 */
static void calc_dump_texts(const char* tag) {
  write_str("CALC_DRAW tag=");
  write_str(tag);
  for (int i = 0; i < g_draw_n; ++i) {
    if (g_draw[i].op == 3 && (g_draw[i].y == 86 || g_draw[i].y == 56)) {
      write_str(" [f");
      write_u32(g_draw[i].font);
      write_str("@");
      write_i32(g_draw[i].y);
      write_str("]");
      write_str(g_draw[i].text);
    }
  }
  write_str("\n");
}

/* 在绘制记录里找指定文本（可选 font 过滤），找到返回记录指针 */
static const DrawRec* find_text(const char* s, int font) {
  for (int i = g_draw_n - 1; i >= 0; --i) {
    if (g_draw[i].op == 3 && streq(g_draw[i].text, s) &&
        (font < 0 || (int)g_draw[i].font == font)) {
      return &g_draw[i];
    }
  }
  return nullptr;
}

static void set_ev(ActAppEvent* e, uint8_t type, int16_t x, int16_t y,
                   int16_t dx, int16_t dy) {
  memset(e, 0, sizeof(*e));
  e->type = type;
  e->x = x; e->y = y; e->dx = dx; e->dy = dy;
}
static void ev_tap(ActAppEvent* e, int16_t x, int16_t y) { set_ev(e, ACT_APP_EV_TAP, x, y, 0, 0); }
static void ev_key(ActAppEvent* e) { set_ev(e, ACT_APP_EV_KEY, 0, 0, 0, 0); }
static void ev_key2(ActAppEvent* e) { set_ev(e, ACT_APP_EV_KEY2, 0, 0, 0, 0); }
static void ev_tick(ActAppEvent* e, uint32_t now) {
  set_ev(e, ACT_APP_EV_TICK, 0, 0, (int16_t)(now & 0xFFFFu), (int16_t)((now >> 16) & 0xFFFFu));
}
static void ev_back(ActAppEvent* e) { set_ev(e, ACT_APP_EV_BACK, 0, 0, 0, 0); }

/* 计算器键位：col/row -> 屏幕坐标（CK_X0=4 CK_Y0=96 CK_W=36 CK_H=23 CK_G=2） */
static void ev_keypad(ActAppEvent* e, int col, int row) {
  ev_tap(e, (int16_t)(4 + col * 38 + 18), (int16_t)(96 + row * 25 + 11));
}

static int finish_scenario(const char* name, int rc) {
  if (rc == 0) {
    write_str("ELFAPP_OK case=");
    write_str(name);
    write_str(" live=");
    write_i32(g_live_blocks);
    write_str(" canary=");
    write_u32(g_canary_ok ? 1u : 0u);
    write_str("\n");
    write_str("CASE_OK ");
    write_str(name);
    write_str("\n");
  }
  return rc;
}

static int run_stopwatch() {
  Resident rs;
  const char* kind = "";
  int lr = resident_load(&rs, kPkgStopwatch, kPkgStopwatchSize,
                         "/.act.data/modules/stopwatch.elf", &kind);
  if (lr != 0) {
    write_str("LOAD_FAIL kind=");
    write_str(kind);
    write_str("\n");
    return 61;
  }
  int rc = 0;
  write_str("SW tick_ms=");
  write_u32(rs.tick_ms);
  write_str("\n");

  /* 初始帧：00:00（font 5 大数字） */
  resident_draw(&rs);
  if (!find_text("00:00", 5)) rc = 71;
  write_str("SW_INIT txt_found=");
  write_u32(find_text("00:00", 5) ? 1u : 0u);
  write_str("\n");

  /* BOOT 开始（KEY）：先喂 TICK(1000) 建立当前时间，3400 时 elapsed=2400ms -> 00:02 */
  ActAppEvent e1;
  ev_tick(&e1, 1000); resident_event(&rs, &e1);
  ev_key(&e1);
  if (resident_event(&rs, &e1) != 1) rc = 72;
  ev_tick(&e1, 2000); resident_event(&rs, &e1);
  ev_tick(&e1, 3400); resident_event(&rs, &e1);
  resident_draw(&rs);
  if (!find_text("00:02", 5)) rc = 73;
  write_str("SW_RUN txt_found=");
  write_u32(find_text("00:02", 5) ? 1u : 0u);
  write_str("\n");

  /* TAP 开始/暂停按钮 (54,125) 暂停；TICK 4000 不再走表 */
  ActAppEvent e2;
  ev_tap(&e2, 54, 125);
  if (resident_event(&rs, &e2) != 1) rc = 74;
  ev_tick(&e2, 4000);
  int32_t consumed = resident_event(&rs, &e2);
  resident_draw(&rs);
  if (consumed != 0 || !find_text("00:02", 5)) rc = 75;
  write_str("SW_PAUSE tick_consumed=");
  write_i32(consumed);
  write_str(" txt_found=");
  write_u32(find_text("00:02", 5) ? 1u : 0u);
  write_str("\n");

  /* TAP 重置按钮 (146,125) -> 00:00 */
  ActAppEvent e3;
  ev_tap(&e3, 146, 125);
  if (resident_event(&rs, &e3) != 1) rc = 76;
  resident_draw(&rs);
  if (!find_text("00:00", 5)) rc = 77;
  write_str("SW_RESET txt_found=");
  write_u32(find_text("00:00", 5) ? 1u : 0u);
  write_str("\n");

  /* 再启动验证累计：TICK 5000（复位后基准）-> KEY 启动 -> TICK 6200 -> 00:01 */
  ActAppEvent e4;
  ev_tick(&e4, 5000); resident_event(&rs, &e4);
  ev_key(&e4);
  if (resident_event(&rs, &e4) != 1) rc = 78;
  ev_tick(&e4, 6200); resident_event(&rs, &e4);
  resident_draw(&rs);
  if (!find_text("00:01", 5)) rc = 79;
  write_str("SW_RESTART txt_found=");
  write_u32(find_text("00:01", 5) ? 1u : 0u);
  write_str("\n");

  /* BACK 未消费 -> 宿主默认 finish */
  ActAppEvent e5;
  ev_back(&e5);
  if (resident_event(&rs, &e5) != 0) rc = 80;
  write_str("SW_BACK unconsumed=");
  ev_back(&e5);
  write_u32(resident_event(&rs, &e5) == 0 ? 1u : 0u);
  write_str("\n");

  if (g_live_blocks != 1) rc = 81;   /* 驻留期间恰 1 个 EXEC 块 */
  resident_unload(&rs);
  if (g_live_blocks != 0 || !g_canary_ok || g_alloc_error) rc = 82;
  return finish_scenario("stopwatch", rc);
}

static int run_calc() {
  Resident rs;
  const char* kind = "";
  int lr = resident_load(&rs, kPkgCalc, kPkgCalcSize,
                         "/.act.data/modules/calc.elf", &kind);
  if (lr != 0) {
    write_str("LOAD_FAIL kind=");
    write_str(kind);
    write_str("\n");
    return 62;
  }
  int rc = 0;

  /* 验收序列：2 3 + 1 9 * 2 = -> 61 */
  resident_draw(&rs);
  if (!find_text("0", 1)) rc = 71;   /* 初始表达式行显示 0 */
  struct { int col, row; } seq[] = {
    {1, 2},  /* 2 */
    {2, 2},  /* 3 */
    {3, 3},  /* + */
    {0, 2},  /* 1 */
    {2, 0},  /* 9 */
    {3, 1},  /* * */
    {1, 2},  /* 2 */
    {4, 3},  /* = */
  };
  ActAppEvent e;
  for (unsigned i = 0; i < sizeof(seq) / sizeof(seq[0]); ++i) {
    ev_keypad(&e, seq[i].col, seq[i].row);
    if (resident_event(&rs, &e) != 1) rc = 72;
  }
  resident_draw(&rs);
  calc_dump_texts("61");
  const DrawRec* r61 = find_text("61", 2);
  if (!r61 || r61->y != 86) rc = 73;
  write_str("CALC_RESULT txt=61 found=");
  write_u32(r61 ? 1u : 0u);
  if (r61) { write_str(" baseline="); write_i32(r61->y); }
  write_str("\n");

  /* 2^10 = 1024（sf_pow：负底数整数指数之外的正幂路径） */
  ev_keypad(&e, 2, 3); resident_event(&rs, &e);   /* AC */
  ev_keypad(&e, 1, 2); resident_event(&rs, &e);   /* 2 */
  ev_key2(&e); if (resident_event(&rs, &e) != 1) rc = 74;  /* PWR -> 科学页 */
  ev_keypad(&e, 1, 3); resident_event(&rs, &e);   /* ^（科学页 row3 col1） */
  ev_key2(&e); resident_event(&rs, &e);           /* 回基本页 */
  ev_keypad(&e, 0, 2); resident_event(&rs, &e);   /* 1 */
  ev_keypad(&e, 0, 3); resident_event(&rs, &e);   /* 0 */
  ev_key(&e); resident_event(&rs, &e);            /* BOOT = 计算 */
  resident_draw(&rs);
  calc_dump_texts("1024");
  const DrawRec* r1024 = find_text("1024", 2);
  if (!r1024) rc = 75;
  write_str("CALC_RESULT txt=1024 found=");
  write_u32(r1024 ? 1u : 0u);
  write_str("\n");

  /* DEG 模式 sin(30) = 0.5（sf_sin 区间缩减 + Taylor 精度） */
  ev_keypad(&e, 2, 3); resident_event(&rs, &e);   /* AC */
  ev_key2(&e); resident_event(&rs, &e);           /* 科学页 */
  ev_keypad(&e, 0, 0); resident_event(&rs, &e);   /* sin( */
  ev_key2(&e); resident_event(&rs, &e);           /* 基本页 */
  ev_keypad(&e, 2, 2); resident_event(&rs, &e);   /* 3 */
  ev_keypad(&e, 0, 3); resident_event(&rs, &e);   /* 0 */
  ev_key2(&e); resident_event(&rs, &e);           /* 科学页 */
  ev_keypad(&e, 3, 3); resident_event(&rs, &e);   /* ）（科学页 row3 col3） */
  ev_key(&e); resident_event(&rs, &e);            /* 计算 */
  resident_draw(&rs);
  calc_dump_texts("0.5");
  const DrawRec* r05 = find_text("0.5", 2);
  if (!r05) rc = 76;
  write_str("CALC_RESULT txt=0.5 found=");
  write_u32(r05 ? 1u : 0u);
  write_str("\n");

  if (g_live_blocks != 1) rc = 77;
  resident_unload(&rs);
  if (g_live_blocks != 0 || !g_canary_ok || g_alloc_error) rc = 78;
  return finish_scenario("calc", rc);
}

static int run_v1_reject() {
  Resident rs;
  const char* kind = "";
  int lr = resident_load(&rs, kPkgV1App, kPkgV1AppSize,
                         "/.act.data/modules/v1app.elf", &kind);
  if (lr != 3) {
    /* 期望：入口成功但缺 act_app_* -> kind=not_resident */
    write_str("V1_EXPECT_NOT_RESIDENT got=");
    write_str(kind);
    write_str("\n");
    if (lr == 0) resident_unload(&rs);
    return 63;
  }
  write_str("V1_REJECT kind=not_resident\n");
  if (g_live_blocks != 0) return 64;   /* 错误路径必须零泄漏 */
  return finish_scenario("v1reject", 0);
}

static int run_kb() {
  Resident rs;
  const char* kind = "";
  int lr = resident_load(&rs, kPkgStopwatch, kPkgStopwatchSize,
                         "/.act.data/modules/stopwatch.elf", &kind);
  if (lr != 0) return 65;

  /* 模块视角调 kb_open：受理返回 1，待决期间重复调用返回 0（宿主强制兜底） */
  int first = rs.api.kb_open("输入", "", 10);
  int second = rs.api.kb_open("again", "", 10);
  if (first != 1 || second != 0 || g_kb_pending != 1) {
    write_str("KB_FAIL first=");
    write_i32(first);
    write_str(" second=");
    write_i32(second);
    write_str("\n");
    resident_unload(&rs);
    return 66;
  }
  write_str("KB_OPEN accepted=1 dup_rejected=1\n");

  /* 提交：宿主把 TEXT 回传给模块（秒表忽略 TEXT，返回 0 不影响） */
  ActAppEvent te;
  memset(&te, 0, sizeof(te));
  te.type = ACT_APP_EV_TEXT;
  te.text_len = 3;
  te.text = "abc";
  int32_t consumed = resident_event(&rs, &te);
  g_kb_pending = 0;   /* 宿主提交后复位 */
  if (rs.text_events != 1) {
    write_str("KB_FAIL text_events=");
    write_i32(rs.text_events);
    write_str("\n");
    resident_unload(&rs);
    return 67;
  }
  write_str("KB_TEXT delivered=1 module_consumed=");
  write_i32(consumed);
  write_str("\n");

  /* 取消路径：重新受理 -> 模块 kb_close 放弃 -> 再 open 恢复可用 */
  int re1 = rs.api.kb_open("reopen1", "", 10);
  rs.api.kb_close();
  int reopen = rs.api.kb_open("again2", "", 10);
  if (g_kb_closes != 1 || reopen != 1 || re1 != 1) {
    resident_unload(&rs);
    return 68;
  }
  write_str("KB_CLOSE close_ok=1 reopen_ok=1\n");

  resident_unload(&rs);
  if (g_live_blocks != 0) return 69;
  return finish_scenario("kb", 0);
}

}  // namespace

extern "C" int harness_main(int argc, const char** argv) {
  write_str("INFO elfapp_harness abi=v2 api_size=");
  write_u32((uint32_t)sizeof(ActModuleApi));
  write_str("\n");
  if (!init_allocator()) {
    write_str("FATAL allocator_init_failed\n");
    return 70;
  }
  const char* cmd = argc > 1 ? argv[1] : "all";
  if (streq(cmd, "stopwatch")) return run_stopwatch();
  if (streq(cmd, "calc")) return run_calc();
  if (streq(cmd, "v1reject")) return run_v1_reject();
  if (streq(cmd, "kb")) return run_kb();
  if (streq(cmd, "all")) {
    int fails = 0;
    fails += (run_stopwatch() != 0);
    fails += (run_calc() != 0);
    fails += (run_v1_reject() != 0);
    fails += (run_kb() != 0);
    write_str("ALL_DONE fails=");
    write_i32(fails);
    write_str("\n");
    return fails == 0 ? 0 : 1;
  }
  write_str("unknown case: ");
  write_str(cmd);
  write_str("\n");
  return 3;
}
