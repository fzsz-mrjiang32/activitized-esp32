/* 最小受信 Xtensa ELF 模块示例：只通过 ActModuleApi 函数指针表调用宿主能力。
 * 注意：禁止引用未定义外部函数符号（会触发乐鑫 ld.bfd PLT 断言）；不依赖全局构造函数。
 * C++ 模块需写 extern "C" ACT_MODULE_ENTRY int32_t act_module_entry(...)，
 * 并追加 -fno-exceptions -fno-rtti -fno-use-cxa-atexit。
 */
#include "act_module_api.h"

ACT_MODULE_ENTRY int32_t act_module_entry(const ActModuleApi* api,
                                          const char* arg,
                                          uint32_t arg_len) {
  static const uint8_t msg[] = "hello from xtensa elf\n";
  if (api == 0 || api->abi_version < ACT_MODULE_API_VERSION ||
      api->struct_size < sizeof(ActModuleApi)) {
    return -1;
  }
  api->log_write(msg, (uint32_t)(sizeof(msg) - 1u));
  (void)arg;
  (void)arg_len;
  /* 返回可独立复算的演示值，便于宿主校验机器码确实执行。 */
  return (int32_t)(api->host_mix(3u, 5u) & 0xffffu);
}
