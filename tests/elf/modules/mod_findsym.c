/* elfFindSymbol 正反例专用模块：同时导出一个函数符号与一个数据符号。
 * 数据符号（STT_OBJECT）必须在 dynsym 中可枚举但被 elfFindSymbol 的
 * STT_FUNC/STT_NOTYPE 过滤拒绝。 */
#include "act_module_api.h"

uint32_t g_findsym_probe_data = 0x5A5A5A5Au;  /* 非静态全局：导出到 .dynsym（STT_OBJECT） */

static uint32_t probe_read(void) {
  return g_findsym_probe_data;
}

ACT_MODULE_ENTRY int32_t act_module_entry(const ActModuleApi* api,
                                          const char* arg,
                                          uint32_t arg_len) {
  (void)api;
  (void)arg;
  (void)arg_len;
  return (int32_t)(probe_read() ^ 0xA5A5A5A5u);  /* 0x5A5A5A5A ^ 0xA5A5A5A5 = 0xFFFFFFFF */
}
