#include "act_module_api.h"

/* 默认可见性的模块内已定义全局符号：在 -shared PIC 下产生
 * type=R_XTENSA_GLOB_DAT(3)、sym=本模块已定义符号 的重定位，
 * 必须按 S = load_bias + st_value 计算，否则 gp 会指向错误地址。
 */
int local_v = 42;
int* gp = &local_v;

ACT_MODULE_ENTRY int32_t act_module_entry(const ActModuleApi* api,
                                          const char* arg,
                                          uint32_t arg_len) {
  (void)api;
  (void)arg;
  (void)arg_len;
  if (*gp != 42) return -300;
  *gp = 77;
  return *gp + 1; /* 期望 78 */
}
