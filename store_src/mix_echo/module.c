/* 商店示例模块 mix_echo：演示 arg_view、host_mix、已初始化全局与 .bss。 */
#include "act_module_api.h"

volatile uint32_t g_mix_salt = 0x5a17u;   /* .data：防止 --gc-sections 丢弃 */
static uint32_t g_mix_round;              /* .bss */

ACT_MODULE_ENTRY int32_t act_module_entry(const ActModuleApi* api,
                                          const char* arg,
                                          uint32_t arg_len) {
  static const uint8_t tag[] = "mix_echo ok\n";
  if (!api || api->abi_version < ACT_MODULE_API_VERSION ||
      api->struct_size < sizeof(ActModuleApi)) {
    return -2;
  }
  (void)arg;
  (void)arg_len;

  uint32_t n = 0;
  const uint8_t* p = api->arg_view ? api->arg_view(&n) : 0;
  uint32_t a = (p && n > 0u) ? (uint32_t)p[0] : 0x2au;
  ++g_mix_round;
  uint32_t mixed = api->host_mix(a, 0x31u) ^ g_mix_salt ^ (g_mix_round << 8);
  api->log_write(tag, (uint32_t)(sizeof(tag) - 1u));
  return (int32_t)(mixed & 0xffffu);
}
