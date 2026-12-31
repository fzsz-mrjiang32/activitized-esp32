#include "act_module_api.h"

extern "C" ACT_MODULE_ENTRY int32_t act_module_entry(
    const ActModuleApi* api, const char* arg, uint32_t arg_len) {
  if (!api || api->abi_version < ACT_MODULE_API_VERSION ||
      api->struct_size < sizeof(ActModuleApi)) {
    return -200;
  }
  static const uint8_t tag[] = "xtensa-ok";
  api->log_write(tag, (uint32_t)(sizeof(tag) - 1u));

  uint32_t view_len = 0;
  const uint8_t* view = api->arg_view(&view_len);
  if (view_len != arg_len || (view_len > 0u && !view)) return -201;
  for (uint32_t i = 0; i < view_len; ++i) {
    if (view[i] != (uint8_t)arg[i]) return -202;
  }
  uint32_t mixed = api->host_mix(7u, 11u);
  return (int32_t)(mixed ^ (view_len * 3u));
}
