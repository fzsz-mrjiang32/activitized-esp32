#include "act_module_api.h"

/* 默认可见性模块内函数：其地址经数据指针引用，触发已定义符号的
 * R_XTENSA_GLOB_DAT(3)，验证 S = load_bias + st_value 后可间接调用。 */
int local_fn(int x) {
  return x * 13 + 7;
}

int (*local_fn_ptr)(int) = local_fn;

ACT_MODULE_ENTRY int32_t act_module_entry(const ActModuleApi* api,
                                          const char* arg,
                                          uint32_t arg_len) {
  (void)api;
  (void)arg;
  (void)arg_len;
  return (*local_fn_ptr)(6);
}
