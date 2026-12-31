#include "act_module_api.h"

/* 故意引用不在宿主显式导出表中的外部数据符号。 */
extern uint32_t missing_export_xyz;

ACT_MODULE_ENTRY int32_t act_module_entry(const ActModuleApi* api,
                                          const char* arg,
                                          uint32_t arg_len) {
  (void)api;
  (void)arg;
  (void)arg_len;
  return (int32_t)(missing_export_xyz + 1u);
}
