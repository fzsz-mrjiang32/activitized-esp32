#ifndef ACT_MODULE_API_H
#define ACT_MODULE_API_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ACT_MODULE_API_VERSION 1u

typedef struct ActModuleApi ActModuleApi;

/* 纯 C ABI 入口：只传定宽整数与显式长度指针，禁止跨边界传 String/STL 对象。 */
typedef int32_t (*ActModuleEntryFn)(const ActModuleApi* api,
                                    const char* arg,
                                    uint32_t arg_len);
typedef void (*ActLogWriteFn)(const uint8_t* data, uint32_t len);
typedef uint32_t (*ActHostMixFn)(uint32_t a, uint32_t b);
typedef const uint8_t* (*ActArgViewFn)(uint32_t* out_len);

/* 宿主能力通过函数指针表显式传入，模块无需引用任何未定义外部函数符号。 */
struct ActModuleApi {
  uint32_t struct_size;       /* 固定首字段：sizeof(ActModuleApi) */
  uint32_t abi_version;       /* 固定次字段：>= ACT_MODULE_API_VERSION */
  ActLogWriteFn log_write;    /* 追加有上限的宿主日志，允许非 NUL 结尾数据 */
  ActHostMixFn host_mix;      /* 示例宿主计算：(a*0x45d9f3bU) ^ (b+0x9e3779b9U) */
  ActArgViewFn arg_view;      /* 获取本次入口参数的只读视图与长度 */
};

/* 仅声明符号可见性；C++ 模块需自行加 extern "C" 链接声明。 */
#define ACT_MODULE_ENTRY __attribute__((visibility("default")))

#ifdef __cplusplus
}
#endif

#endif /* ACT_MODULE_API_H */
