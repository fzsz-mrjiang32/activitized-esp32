/* ABI v2 向后兼容矩阵单测（宿主机 g++ 编译运行）：
 * 1. v1 头快照（拷贝 v1 版 ActModuleApi 五字段定义）× 生产 v2 宿主表：
 *    v1 模块桩只读 5 字段可跑；
 * 2. v2 能力探测唯一范式（abi_version>=2 && struct_size>=offsetof(kb_close)+sizeof(fn)）
 *    的 4 组合矩阵（abi_version × struct_size）；
 * 3. 布局静态断言：v1 五字段偏移一字不动、kb_close 恰为 v2 尾字段。
 */
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include "act_module_api.h"

static int g_failures = 0;
#define CHECK(cond, msg) do { \
    if (!(cond)) { printf("ABI_COMPAT_FAIL %s\n", msg); ++g_failures; } \
  } while (0)

/* ---- v1 头快照：与 v1 时代的 act_module_api.h 逐字段一致（勿改动） ---- */
typedef struct V1Api V1Api;
typedef void (*V1LogWriteFn)(const uint8_t* data, uint32_t len);
typedef uint32_t (*V1HostMixFn)(uint32_t a, uint32_t b);
typedef const uint8_t* (*V1ArgViewFn)(uint32_t* out_len);
struct V1Api {
  uint32_t struct_size;
  uint32_t abi_version;
  V1LogWriteFn log_write;
  V1HostMixFn host_mix;
  V1ArgViewFn arg_view;
};

/* v1 模块桩：按 v1 头编译视角，只读前 5 个字段，尾部 v2 字节不可见。 */
static int32_t v1_module_entry(const V1Api* api, const char* arg, uint32_t arg_len) {
  if (!api || api->abi_version < 1u || api->struct_size < sizeof(V1Api)) return -1;
  uint32_t n = 0;
  const uint8_t* p = api->arg_view ? api->arg_view(&n) : 0;
  (void)arg; (void)arg_len;
  if (p && n > 0 && p[0] != 'x') return -2;
  return (int32_t)(api->host_mix(3u, 5u) & 0xffffu);
}

/* v2 能力探测唯一范式（与头文件注释一致，唯一合法写法） */
static int v2_capable(const ActModuleApi* api) {
  return api && api->abi_version >= 2u &&
         api->struct_size >= offsetof(ActModuleApi, kb_close) + sizeof(ActAppKbCloseFn);
}

/* 宿主桩回调 */
static uint8_t g_log[64];
static uint32_t g_log_len = 0;
static void host_log_write(const uint8_t* data, uint32_t len) {
  if (len > 0u && !data) return;
  for (uint32_t i = 0; i < len && g_log_len < sizeof(g_log); ++i) g_log[g_log_len++] = data[i];
}
static uint32_t host_mix(uint32_t a, uint32_t b) {
  return (a * 0x45d9f3bU) ^ (b + 0x9e3779b9U);
}
static const uint8_t g_arg[] = { 'x', 'y' };
static const uint8_t* host_arg_view(uint32_t* out_len) {
  if (out_len) *out_len = (uint32_t)sizeof(g_arg);
  return g_arg;
}
static void stub_draw_pixel(int16_t x, int16_t y, uint8_t c) { (void)x; (void)y; (void)c; }
static void stub_fill_rect(int16_t x, int16_t y, int16_t w, int16_t h, uint8_t c) {
  (void)x; (void)y; (void)w; (void)h; (void)c;
}
static void stub_draw_rect(int16_t x, int16_t y, int16_t w, int16_t h, uint8_t c) {
  (void)x; (void)y; (void)w; (void)h; (void)c;
}
static void stub_draw_text(int16_t x, int16_t b, const char* s, uint32_t l, uint8_t f, uint8_t c) {
  (void)x; (void)b; (void)s; (void)l; (void)f; (void)c;
}
static int16_t stub_text_width(const char* s, uint32_t l, uint8_t f) {
  (void)s; (void)l; (void)f; return 0;
}
static uint8_t stub_kb_open(const char* p, const char* i, uint8_t m) {
  (void)p; (void)i; (void)m; return 1;
}
static void stub_kb_close(void) {}

/* 生产 v2 宿主表 */
static ActModuleApi make_v2_api(void) {
  ActModuleApi api;
  memset(&api, 0, sizeof(api));
  api.struct_size = (uint32_t)sizeof(ActModuleApi);
  api.abi_version = ACT_MODULE_API_VERSION;
  api.log_write = host_log_write;
  api.host_mix = host_mix;
  api.arg_view = host_arg_view;
  api.draw_pixel = stub_draw_pixel;
  api.draw_fill_rect = stub_fill_rect;
  api.draw_rect = stub_draw_rect;
  api.draw_text = stub_draw_text;
  api.text_width = stub_text_width;
  api.kb_open = stub_kb_open;
  api.kb_close = stub_kb_close;
  return api;
}

int main(void) {
  /* 1. 布局断言：v1 五字段偏移一字不动，v2 字段纯尾部追加。
   * 平台无关写法：u32 头两字段固定 0/4；指针字段用与 v1 快照逐字段同偏移断言。 */
  CHECK(offsetof(ActModuleApi, struct_size) == 0u, "struct_size offset");
  CHECK(offsetof(ActModuleApi, abi_version) == 4u, "abi_version offset");
  CHECK(offsetof(V1Api, struct_size) == 0u && offsetof(V1Api, abi_version) == 4u,
        "v1 head u32 offsets");
  CHECK(offsetof(ActModuleApi, log_write) == offsetof(V1Api, log_write), "log_write offset");
  CHECK(offsetof(ActModuleApi, host_mix) == offsetof(V1Api, host_mix), "host_mix offset");
  CHECK(offsetof(ActModuleApi, arg_view) == offsetof(V1Api, arg_view), "arg_view offset");
  CHECK(sizeof(V1Api) == offsetof(V1Api, arg_view) + sizeof(V1ArgViewFn),
        "v1 snapshot size = head + 3 fn ptrs");
  CHECK(offsetof(ActModuleApi, kb_close) + sizeof(ActAppKbCloseFn) == sizeof(ActModuleApi),
        "kb_close is last field");
  CHECK(ACT_MODULE_API_VERSION == 2u, "version is 2");

  ActModuleApi api = make_v2_api();

  /* 2. v1 模块桩 × v2 宿主表：同一结构体别名可跑，只读 5 字段 */
  {
    const V1Api* v1view = reinterpret_cast<const V1Api*>(&api);
    int32_t rc = v1_module_entry(v1view, "x", 1);
    uint32_t expect = host_mix(3u, 5u) & 0xffffu;
    CHECK(rc == (int32_t)expect, "v1 stub runs against v2 table");
    CHECK(g_log_len == 0, "v1 stub log untouched");
  }

  /* 3. v2 探测矩阵（abi_version × struct_size 4 组合） */
  {
    ActModuleApi m = make_v2_api();
    CHECK(v2_capable(&m) == 1, "matrix (2, full) capable");

    m = make_v2_api();
    m.abi_version = 2u;
    m.struct_size = (uint32_t)sizeof(V1Api);  /* 只改版本没改尺寸的坏宿主 */
    CHECK(v2_capable(&m) == 0, "matrix (2, v1size) not capable");

    m = make_v2_api();
    m.abi_version = 1u;
    m.struct_size = (uint32_t)sizeof(ActModuleApi);
    CHECK(v2_capable(&m) == 0, "matrix (1, full) not capable");

    m = make_v2_api();
    m.abi_version = 1u;
    m.struct_size = (uint32_t)sizeof(V1Api);
    CHECK(v2_capable(&m) == 0, "matrix (1, v1size) not capable");
  }

  /* 4. v1 头快照字节数与 v2 首五字段内容一致（同一内存的双视角） */
  {
    const V1Api* v1view = reinterpret_cast<const V1Api*>(&api);
    CHECK(v1view->struct_size == api.struct_size &&
          v1view->abi_version == api.abi_version &&
          (void*)v1view->log_write == (void*)api.log_write &&
          (void*)v1view->host_mix == (void*)api.host_mix &&
          (void*)v1view->arg_view == (void*)api.arg_view,
          "v1/v2 head views identical");
  }

  if (g_failures == 0) {
    printf("ABI_COMPAT_OK cases=9 v1_size=%u v2_size=%u\n",
           (unsigned)sizeof(V1Api), (unsigned)sizeof(ActModuleApi));
    return 0;
  }
  printf("ABI_COMPAT_FAILED failures=%d\n", g_failures);
  return 1;
}
