/* v1 一次性模块桩：act_module_entry 返回 0（初始化成功）但没有任何 act_app_*
 * 驻留符号 —— 用于 elfapp 错误页路径（“该模块不是驻留应用”）与 ABI v1 兼容验证。 */
#include "act_module_api.h"

ACT_MODULE_ENTRY int32_t act_module_entry(const ActModuleApi* api,
                                          const char* arg, uint32_t arg_len) {
  (void)api;
  (void)arg;
  (void)arg_len;
  return 0;
}
