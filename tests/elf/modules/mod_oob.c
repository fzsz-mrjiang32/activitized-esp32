#include "act_module_api.h"

ACT_MODULE_ENTRY int32_t act_module_entry(const ActModuleApi* api,
                                          const char* arg,
                                          uint32_t arg_len) {
  (void)api;
  (void)arg;
  (void)arg_len;
  /* 写入 QEMU 用户态未映射高地址触发 SIGSEGV，由独立子进程隔离观察。 */
  volatile uint32_t* bad = (volatile uint32_t*)0x7fff0000u;
  *bad = 0xdeadbeefu;
  return 1234;
}
