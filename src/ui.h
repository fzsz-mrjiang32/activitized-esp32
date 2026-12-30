#pragma once
#include <Arduino.h>
#include "canvas.h"
#include "text.h"

// 顶部状态栏高度（紧凑型 14px）：左时间，中 App 名称，右 WiFi 信号 + 电量
#define STATUS_H 14
// App 内容区起始 y（状态栏下方留 2px）
#define APP_Y    16
// 全局统一控件圆角半径（Material 3 风格：所有可点击描边按钮/卡片一致）
#define UI_RADIUS 4
// 全局统一几何：顶部标签栏、标题栏、底部提示区（8px 网格）
#define UI_TAB_Y     16
#define UI_TAB_H     24
#define UI_TAB_W     60
#define UI_TAB_PITCH 64
#define UI_HEADER_Y  27
#define UI_DIVIDER_Y 30
#define UI_FOOTER_Y  197

const char* appDisplayName(const char* key);

// 顶部状态栏（自动从 AppManager 取当前 App 名称）
void uiStatusBar(Canvas& c);
uint32_t uiStatusSignature();

// 点阵图标（Tabler Icons MIT，网络 SVG 光栅化生成，见 tools/gen_icons.py）
// 枚举顺序必须与 tools/gen_icons.py 的 ICONS 表、icons_data.cpp 严格一致。
enum IconKind : uint8_t {
  IC_AUTH, IC_CLOCK, IC_WEATHER, IC_MUSIC, IC_FILES, IC_NOTES, IC_READER,
  IC_CALC, IC_STOPWATCH, IC_BATTERY, IC_WIFI, IC_SYNC, IC_SETTINGS,
  IC_ABOUT, IC_POWER,
  // 天气状况
  IC_SUN, IC_CLOUD, IC_RAIN, IC_SNOW, IC_FOG, IC_THUNDER, IC_MOON,
  // 媒体控制
  IC_PREV, IC_NEXT, IC_PLAY, IC_PAUSE, IC_SEARCH, IC_DISC,
  // 应用与状态
  IC_GITHUB, IC_MAIL, IC_REMOTE, IC_AI, IC_VOICE, IC_BOLT,
  IC_BATTERY_CHG, IC_WIFI_OFF, IC_FOLDER, IC_FILE, IC_HEART, IC_HISTORY,
  IC_VOL, IC_VOL_OFF,
  IC_COUNT
};
static_assert(IC_COUNT == 42, "icon enum must match tools/gen_icons.py");

// 以 (cx, cy) 为中心绘制 40x40 图标；color=1 黑图标，color=0 反白
void uiIcon(Canvas& c, uint8_t kind, int16_t cx, int16_t cy, uint8_t color = 1);
// 将 40x40 图标缩放绘制到 (x, y, size)，用于状态栏等小图标（禁止手绘）
void uiIconScaled(Canvas& c, uint8_t kind, int16_t x, int16_t y, int16_t size, uint8_t color = 1);

// 卡片 / 进度条 / 复选
void uiCard(Canvas& c, int16_t x, int16_t y, int16_t w, int16_t h, bool filled = false);
void uiBar(Canvas& c, int16_t x, int16_t y, int16_t w, int16_t h, uint8_t pct);
void uiCheck(Canvas& c, int16_t x, int16_t y, bool on);
// 贴边细滚动条（右边缘 2px），供列表视图复用
void uiScrollBar(Canvas& c, int16_t y, int16_t h, int total, int visible, int top);
// Material 3 1-bit 统一元素：8px 网格、1px inset 分隔线、统一描边按钮（激活态底部指示条）
void uiDivider(Canvas& c, int16_t y, int16_t x0 = 8, int16_t x1 = 192);
void uiOutlined(Canvas& c, int16_t x, int16_t y, int16_t w, int16_t h, bool active = false);

// 统一页面框架（所有页面共用，杜绝各自手绘造成的圆角/字体/边距不一致）
void uiPageHeader(Canvas& c, const char* title);
void uiFooterHint(Canvas& c, const char* hint);
void uiTabs(Canvas& c, const char* const* names, int n, int active);
void uiActionList(Canvas& c, const char* const* labels, int n, int sel,
                  int16_t y0 = 40, int16_t rh = 24);

// 长文本自动换行 + 滚动视图（UTF-8）
class ScrollView {
 public:
  void wrap(Canvas& c, const String& text, int16_t widthPx, TextFont font = TF_BODY);
  void draw(Canvas& c, int16_t x, int16_t y, int16_t w, int16_t h,
            int16_t lineH = 0, TextFont font = TF_BODY, uint8_t color = 1);
  void scrollBy(int dLines);
  void scrollTo(int line);
  void reset();
  int  lineCount() const { return (int)_lines.size(); }
  int  visibleCount(int16_t h, int16_t lineH) const { return lineH > 0 ? h / lineH : 0; }
  int  topLine() const { return _top; }

 private:
  std::vector<String> _lines;
  TextFont _font = TF_BODY;
  int _top = 0;
  int _visible = 0;
  void clamp();
};
