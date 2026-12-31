#include "act_module_api.h"

/* 未定义数据符号触发 R_XTENSA_GLOB_DAT，由显式导出表解析。 */
extern uint32_t act_host_counter;

ACT_MODULE_ENTRY int32_t act_module_entry(const ActModuleApi* api,
                                          const char* arg,
                                          uint32_t arg_len) {
  (void)api;
  (void)arg;
  (void)arg_len;
  return (int32_t)(act_host_counter + 1u);
}
