#pragma once
#include <stdint.h>
#include <functional>
#include "canvas.h"
#include "text.h"
#include "app.h"
#include "ui.h"

// ------------------------- 声明式控件框架 -------------------------
// 设计目标：
//   - 所有可触控控件继承 Component，统一提供边界/焦点顺序/绘制/激活接口；
//   - 页面用声明式数组/列表交给 ComponentPanel 统一渲染与焦点分发；
//   - 过小控件直接拒绝：运行时构造函数校验 + 编译期 static_assert。

static constexpr int16_t kMinTouchW = 40;
static constexpr int16_t kMinTouchH = 20;
constexpr bool touchableSize(int16_t w, int16_t h) {
  return w >= kMinTouchW && h >= kMinTouchH;
}
#define COMPONENT_ASSERT_TOUCHABLE(w, h) \
  static_assert(::touchableSize((w), (h)), "touch component smaller than 40x20 is rejected")

struct CBox {
  int16_t x = 0, y = 0, w = 0, h = 0;
  constexpr CBox() = default;
  constexpr CBox(int16_t X, int16_t Y, int16_t W, int16_t H) : x(X), y(Y), w(W), h(H) {}
  bool contains(int16_t px, int16_t py) const {
    return px >= x && py >= y && px < x + w && py < y + h;
  }
};

// 统一 layout 判定：过小 / 越界 / 重叠，均由此处拒绝，页面不得自行绕过。
constexpr bool uiValidBox(const CBox& b) {
  return touchableSize(b.w, b.h) && b.x >= 0 && b.y >= 0 &&
         b.x + b.w <= SCR_W && b.y + b.h <= SCR_H;
}
constexpr bool boxesOverlap(const CBox& a, const CBox& b) {
  return a.x < b.x + b.w && b.x < a.x + a.w &&
         a.y < b.y + b.h && b.y < a.y + a.h;
}

class Component {
 public:
  Component(const CBox& b, uint8_t tabOrder = 0) : _box(b), _tabOrder(tabOrder) {
    _valid = uiValidBox(b);
  }
  virtual ~Component() {}
  const CBox& box() const { return _box; }
  uint8_t tabOrder() const { return _tabOrder; }
  bool valid() const { return _valid; }
  virtual void draw(Canvas& c, bool focused) const = 0;
  virtual bool activate() { return false; }   // 返回是否引起画面变化

 protected:
  CBox _box;
  uint8_t _tabOrder;
  bool _valid;
};

using CompAction = std::function<void()>;

class Button : public Component {
 public:
  enum Align : uint8_t { ALIGN_LEFT, ALIGN_CENTER };
  enum Style : uint8_t { STYLE_BOX, STYLE_LINE };  // STYLE_LINE：仅 1px 横线分隔

  Button(const CBox& b, const char* label, CompAction cb, uint8_t tabOrder = 0,
         bool arrow = false, TextFont font = TF_SMALL, Align align = ALIGN_LEFT,
         Style style = STYLE_BOX)
      : Component(b, tabOrder), _label(label ? label : ""), _cb(std::move(cb)),
        _arrow(arrow), _font(font), _align(align), _style(style) {
    if (!_valid) {
      Serial.printf("[ui] reject too-small component '%s' box=%d,%d %dx%d (min %dx%d)\n",
                    _label.c_str(), (int)b.x, (int)b.y, (int)b.w, (int)b.h,
                    (int)kMinTouchW, (int)kMinTouchH);
    }
  }

  void setLabel(const String& s) { _label = s; }
  void setBox(const CBox& b) {
    _box = b;
    _valid = uiValidBox(b);
  }
  void setCallback(CompAction cb) { _cb = std::move(cb); }
  void setStyle(Style st) { _style = st; }
  const String& label() const { return _label; }

  void draw(Canvas& c, bool focused) const override {
    if (!_valid) return;
    const int16_t x = _box.x, y = _box.y, w = _box.w, h = _box.h;
    if (_style == STYLE_LINE) {
      // 极简列表：项目之间只用 1px 横线分隔，焦点以左侧 3px 竖条标示
      c.drawLine(x, y + h - 1, x + w - 1, y + h - 1, 1);
      if (focused) c.fillRect(x, y + 3, 3, h - 7, 1);
    } else {
      c.drawRoundRect(x, y, w, h, UI_RADIUS, 1);
      if (focused) c.fillRoundRect(x + 2, y + 5, 3, h - 10, 1, 1);   // 左侧焦点条
    }
    int16_t textLeft = x + (_style == STYLE_LINE ? 7 : 9);
    int16_t textRight = x + w - (_arrow ? 18 : 5);
    if (_align == ALIGN_CENTER) {
      String t = txtEllipsize(c, _label, w - 10, _font);
      txtCenter(c, x + w / 2, y + (h + txtHeight(_font)) / 2 - 2, t.c_str(), _font);
    } else {
      String t = txtEllipsize(c, _label, textRight - textLeft, _font);
      txtDraw(c, textLeft, y + (h + txtHeight(_font)) / 2 - 2, t.c_str(), _font);
    }
    if (_arrow) {
      int16_t ax = x + w - 12, ay = y + h / 2;
      c.drawLine(ax - 2, ay - 4, ax + 2, ay, 1);
      c.drawLine(ax + 2, ay, ax - 2, ay + 4, 1);
    }
  }

  bool activate() override {
    if (!_valid) return false;
    if (_cb) { _cb(); return true; }
    return false;
  }

 private:
  String _label;
  CompAction _cb;
  bool _arrow;
  TextFont _font;
  Align _align;
  Style _style = STYLE_BOX;
};

// 固定容量控件面板：统一绘制、触摸命中、BOOT/PWR 焦点切换、PWR 双击确认。
class ComponentPanel {
 public:
  static const int kMax = 16;

  // allowOverlap 仅用于确实需要叠放的特殊容器；默认拒绝任何重叠与过小/越界控件。
  explicit ComponentPanel(bool allowOverlap = false) : _allowOverlap(allowOverlap) {}

  void clear() { _n = 0; _focus = -1; }
  bool add(Component* c) {
    if (!c) return false;
    if (!c->valid()) return false;        // 过小/越界控件直接拒掉
    if (_n >= kMax) return false;
    if (!_allowOverlap) {
      for (int i = 0; i < _n; i++) {
        if (boxesOverlap(c->box(), _items[i]->box())) {
          Serial.printf("[ui] reject overlap component #%d (box=%d,%d %dx%d)\n",
                        _n, (int)c->box().x, (int)c->box().y,
                        (int)c->box().w, (int)c->box().h);
          return false;
        }
      }
    }
    _items[_n++] = c;
    if (_focus < 0) _focus = 0;
    return true;
  }
  int count() const { return _n; }
  int focused() const { return _focus; }
  Component* item(int i) const { return (i >= 0 && i < _n) ? _items[i] : nullptr; }

  void focus(int i) {
    if (_n <= 0) { _focus = -1; return; }
    if (i < 0) i = _n - 1;
    if (i >= _n) i = 0;
    _focus = i;
  }
  void focusNext() { focus(_focus + 1); }
  void focusPrev() { focus(_focus - 1); }

  int hit(int16_t x, int16_t y) const {
    for (int i = 0; i < _n; i++) {
      if (_items[i]->valid() && _items[i]->box().contains(x, y)) return i;
    }
    return -1;
  }

  // BOOT 单击 = Shift+Tab（上一个），PWR 单击 = Tab（下一个），
  // PWR 双击 = 确定当前焦点；触摸点击 = 聚焦并激活命中项。
  bool handle(const Event& e) {
    if (_n <= 0) return false;
    if (e.type == Event::KEY) { focusPrev(); return true; }
    if (e.type == Event::KEY2) { focusNext(); return true; }
    if (e.type == Event::CONFIRM) {
      Component* c = item(_focus);
      return c ? c->activate() : false;
    }
    if (e.type == Event::TAP) {
      int i = hit(e.x, e.y);
      if (i < 0) return false;
      _focus = i;
      Component* c = _items[i];
      return c ? c->activate() : true;
    }
    return false;
  }

  void draw(Canvas& c) const {
    for (int i = 0; i < _n; i++) {
      if (_items[i] && _items[i]->valid()) _items[i]->draw(c, i == _focus);
    }
  }

 private:
  Component* _items[kMax] = {nullptr};
  int _n = 0;
  int _focus = -1;
  bool _allowOverlap;
};
