/* 商店示例模块 hello_demo：演示 ActModuleApi 调用与入口参数读取。 */
#include "act_module_api.h"

static uint32_t g_call_bias = 7u;      /* 已初始化全局变量（.data） */
static uint32_t g_last_arg_len;        /* 未初始化全局变量（.bss） */

ACT_MODULE_ENTRY int32_t act_module_entry(const ActModuleApi* api,
                                          const char* arg,
                                          uint32_t arg_len) {
  static const uint8_t msg[] = "hello_demo: run from store pkg\n";
  if (!api || api->abi_version < ACT_MODULE_API_VERSION ||
      api->struct_size < sizeof(ActModuleApi)) {
    return -1;
  }
  api->log_write(msg, (uint32_t)(sizeof(msg) - 1u));

  uint32_t n = 0;
  const uint8_t* p = api->arg_view ? api->arg_view(&n) : 0;
  g_last_arg_len = n;
  if (arg && arg_len > 0u && (!p || arg_len != n)) {
    /* 显式参数与 arg_view 同时存在时，以显式参数长度参与混合 */
    n = arg_len;
  }

  uint32_t a = api->host_mix(3u, 5u) ^ (g_last_arg_len + g_call_bias);
  if (p && n > 0u) a ^= (uint32_t)p[0];
  return (int32_t)(a & 0xffffu);
}
