#include "act_module_api.h"

static uint32_t s_data = 7u;
static uint32_t s_bss[8];

ACT_MODULE_ENTRY int32_t act_module_entry(const ActModuleApi* api,
                                          const char* arg,
                                          uint32_t arg_len) {
  (void)api;
  (void)arg;
  (void)arg_len;
  /* 每次重新加载都必须看到 .data=7 与全 0 的 .bss。 */
  if (s_data != 7u) return -100;
  for (uint32_t i = 0; i < 8u; ++i) {
    if (s_bss[i] != 0u) return -101;
    s_bss[i] = i + 1u;
  }
  s_data += 3u;
  uint32_t sum = 0;
  for (uint32_t i = 0; i < 8u; ++i) sum += s_bss[i];
  return (int32_t)(s_data + sum); /* 10 + 36 = 46 */
}
