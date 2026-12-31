#ifndef ACT_MODULE_API_H
#define ACT_MODULE_API_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ACT_MODULE_API_VERSION 2u

typedef struct ActModuleApi ActModuleApi;

/* 纯 C ABI 入口：只传定宽整数与显式长度指针，禁止跨边界传 String/STL 对象。 */
typedef int32_t (*ActModuleEntryFn)(const ActModuleApi* api,
                                    const char* arg,
                                    uint32_t arg_len);
typedef void (*ActLogWriteFn)(const uint8_t* data, uint32_t len);
typedef uint32_t (*ActHostMixFn)(uint32_t a, uint32_t b);
typedef const uint8_t* (*ActArgViewFn)(uint32_t* out_len);

/* ---- v2 绘制回调（坐标为屏幕绝对坐标，与宿主 Event/TAP 坐标系一致） ----
 * font_id 映射宿主 TextFont 枚举：0=SMALL 1=BODY 2=MID 3=BOLD 4=LARGE 5=HUGE。
 * 文本一律 UTF-8 且显式长度（utf8 只读、仅本次回调内有效），宿主内部拷贝并
 * NUL 化后落 txtDraw；color 1=黑（有墨）0=白。
 *
 * 宿主纪律：以下回调实现里只允许解引用"调用 act_app_draw 前刚绑定的"文件级
 * Canvas 指针，其余任何时刻不得解引用（单线程 + 仅栈顶 elfapp Activity 调用，
 * 见 src/apps_elfapp.cpp 注释）。elfapp 是唯一合法的绑定者。 */
typedef void    (*ActAppDrawPixelFn)(int16_t x, int16_t y, uint8_t color);
typedef void    (*ActAppFillRectFn)(int16_t x, int16_t y, int16_t w, int16_t h, uint8_t color);
typedef void    (*ActAppDrawRectFn)(int16_t x, int16_t y, int16_t w, int16_t h, uint8_t color); /* 1px 描边 */
typedef void    (*ActAppDrawTextFn)(int16_t x, int16_t baseline, const char* utf8,
                                    uint32_t len, uint8_t font_id, uint8_t color);
typedef int16_t (*ActAppTextWidthFn)(const char* utf8, uint32_t len, uint8_t font_id);

/* 软键盘（宿主提供，异步事件模型）：
 * kb_open 受理后宿主切键盘子页，期间其他事件一律不再转发给模块（TICK 也暂停）；
 * 提交/取消各以一次 ACT_APP_EV_TEXT 事件回传（取消时 text_len==0）。
 * 受理期间重复 kb_open 返回 0（"模块收到回传前不重复调 open"由宿主强制兜底）。 */
typedef uint8_t (*ActAppKbOpenFn)(const char* prompt, const char* initial, uint8_t maxlen);
typedef void    (*ActAppKbCloseFn)(void);   /* 模块主动放弃本次输入（等效取消） */

/* 宿主能力通过函数指针表显式传入，模块无需引用任何未定义外部函数符号。
 *
 * v2 兼容规则（唯一探测范式，模块侧禁止自造偏移）：
 *   api->abi_version >= 2 &&
 *   api->struct_size >= offsetof(ActModuleApi, kb_close) + sizeof(ActAppKbCloseFn)
 * - v1 模块按 v1 头编译（只读前 5 个字段），宿主传完整 v2 结构体时尾部字节
 *   对其不可见，天然向后兼容；
 * - 宿主永远传同一份完整 v2 结构体，绝不构造"截断的 v1 视图"（避免模块把
 *   指针存静态区后视图失效产生悬挂指针）。 */
struct ActModuleApi {
  /* ---- v1 头部（一字段不动、一语义不改） ---- */
  uint32_t struct_size;       /* 固定首字段：宿主填 sizeof(ActModuleApi)（v2 尺寸） */
  uint32_t abi_version;       /* 固定次字段：宿主填 ACT_MODULE_API_VERSION（当前 2） */
  ActLogWriteFn log_write;    /* 追加有上限的宿主日志，允许非 NUL 结尾数据 */
  ActHostMixFn  host_mix;     /* 示例宿主计算：(a*0x45d9f3bU) ^ (b+0x9e3779b9U) */
  ActArgViewFn  arg_view;     /* 获取本次入口参数的只读视图与长度 */
  /* ---- v2 尾部追加（仅允许追加，绝不重排/改型 v1 字段） ---- */
  ActAppDrawPixelFn draw_pixel;
  ActAppFillRectFn  draw_fill_rect;
  ActAppDrawRectFn  draw_rect;
  ActAppDrawTextFn  draw_text;      /* utf8 只读，长度显式；宿主拷贝后落 txtDraw */
  ActAppTextWidthFn text_width;
  ActAppKbOpenFn    kb_open;
  ActAppKbCloseFn   kb_close;
};

/* 驻留应用事件类型：与宿主 Event::Type 一一对应；TEXT 为键盘异步回传，独有。 */
enum ActAppEv {
  ACT_APP_EV_NONE = 0,
  ACT_APP_EV_TAP = 1,
  ACT_APP_EV_TICK = 2,
  ACT_APP_EV_BACK = 3,
  ACT_APP_EV_SWIPE = 4,
  ACT_APP_EV_KEY = 5,
  ACT_APP_EV_KEY2 = 6,
  ACT_APP_EV_KEY_LONG = 7,
  ACT_APP_EV_CONFIRM = 8,
  ACT_APP_EV_LONG_TAP = 9,
  ACT_APP_EV_TEXT = 10
};
/* C 模块使用无 struct 关键字的类型名，显式 typedef（C++ 下同名规则天然兼容）。 */
typedef enum ActAppEv ActAppEv;

#define ACT_APP_TEXT_MAX 192   /* 与宿主 SoftKeyboard 缓冲 193B 对齐 */

/* 事件 POD：TICK 事件用 dx/dy 复用承载宿主 millis() 低 32 位
 * （dx = 低 16 位，dy = 高 16 位），仅 ACT_APP_EV_TICK 有效，其余事件恒 0；
 * TAP 无 SWIPE 时 dx/dy 恒 0。rawX/rawY 仅触摸校准用，不进 C ABI。 */
struct ActAppEvent {
  uint8_t  type;
  int16_t  x, y, dx, dy;
  uint16_t text_len;           /* 仅 ACT_APP_EV_TEXT 有效，<= ACT_APP_TEXT_MAX */
  const char* text;            /* 宿主临时缓冲，仅本次 act_app_event 调用内有效；
                                  模块需保留必须立即拷贝 */
};
typedef struct ActAppEvent ActAppEvent;

/* 驻留应用导出符号约定（全部 ACT_MODULE_ENTRY 可见性、C 链接）：
 *   必需 4 符号（缺任一 = 非 v2 驻留应用，宿主错误页明确提示）：
 *     int32_t act_app_create (const ActModuleApi* api, const char* arg, uint32_t arg_len); 0=成功
 *     void    act_app_draw   (const ActModuleApi* api);   宿主绑定 Canvas 后调用
 *     int32_t act_app_event  (const ActModuleApi* api, const ActAppEvent* ev); 1=已消费 0=未消费
 *     void    act_app_destroy(const ActModuleApi* api);
 *   可选 1 符号：uint32_t act_app_tick_ms(void); 缺省视为 0（不产生 TICK 转发）。
 * act_module_entry 仍是唯一加载预检入口：elfapp 先调它做一次性初始化
 * （返回非 0 = 拒绝驻留），随后用 elfFindSymbol 解析 act_app_*。
 * elfrun 一次性路径与 elfapp 驻留路径并存时互不干扰。 */

/* 跨平台布局守卫：v1 头部五字段偏移一字不动、v2 尾部 kb_close 恰为末字段。
 * 对 4 字节指针（Xtensa）与 8 字节指针（x86_64 宿主测试）自动成立。 */
#ifdef __cplusplus
#define ACT_API_STATIC_ASSERT(cond, msg) static_assert(cond, msg)
#else
#define ACT_API_STATIC_ASSERT(cond, msg) _Static_assert(cond, msg)
#endif
ACT_API_STATIC_ASSERT(offsetof(ActModuleApi, struct_size) == 0u, "v1 head field 0");
ACT_API_STATIC_ASSERT(offsetof(ActModuleApi, abi_version) == 4u, "v1 head field 1");
ACT_API_STATIC_ASSERT(sizeof(ActModuleApi) ==
                      offsetof(ActModuleApi, kb_close) + sizeof(ActAppKbCloseFn),
                      "kb_close must be the last field of ActModuleApi");

/* 仅声明符号可见性；C++ 模块需自行加 extern "C" 链接声明。 */
#define ACT_MODULE_ENTRY __attribute__((visibility("default")))

#ifdef __cplusplus
}
#endif

#endif /* ACT_MODULE_API_H */
