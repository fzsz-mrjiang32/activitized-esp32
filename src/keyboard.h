#pragma once
#include <Arduino.h>
#include "canvas.h"
#include "app.h"

// 200x200 极速软键盘（4 列 x 3 行网格 + 右侧功能列）：
//   上：文本框（UTF-8 + 光标）
//   中：中文拼音候选栏（每页 6 个）
//   下：4x3 十二宫格，每键 45x36：
//        左侧 3x3 = 内容键（字母组 / 数字 / 符号）
//        最右一列 = 功能键（大小写或 0 / OK / 删除）
//   底：Tips
//
// 面板：
//   字母组 1/2/3：abc/def/ghi，jkl/mno/pqr，stu/vwx/yz + 空格
//   大小写由 Shift 键切换，不再单独设大写面板。
//   数字符号：同一组两页（数字页 1~9 + 右列 0；符号页 9 个常用符号 + 右列 0），
//             在网格上左右滑动切换，右列固定 OK/删。
//   中文：字母进入拼音缓冲 -> 候选栏 -> 点候选直接上屏；
//         PWR 双击整页翻候选（6 个/页），不再逐个移动。
//
// 输入模式物理按键：
//   BOOT 单击 = 弹出/关闭字符种类菜单（中文/英文/数字符号/abc/jkl/stu/空格/关闭/清空）
//   BOOT 双击 = 返回/取消（由 handleEvent 返回 -1）
//   BOOT 长按 = 提交完成（返回 2）
//   PWR  单击 = 呼出编辑菜单（OK/退格/换行/DELETE/光标左右/空格/清空/关闭）
//   PWR  双击 = 中文候选翻页；菜单打开时为确认执行
// 菜单打开时：PWR 单击移动焦点，PWR 双击执行，BOOT 单击关闭菜单，也可直接触摸点选。
class SoftKeyboard {
 public:
  void open(const char* title, const char* initial = "", uint8_t maxLen = 60, bool masked = false);
  void close();
  bool isOpen() const { return _open; }
  void draw(Canvas& c) const;

  // 返回值：1=画面变化，2=完成提交，-1=取消/关闭键盘，0=无变化
  int handleEvent(const Event& e);

  const char* text() const { return _buf; }
  void setText(const char* s);

 private:
  enum Kind : uint8_t {
    K_LOW1,   // abc/def/ghi
    K_LOW2,   // jkl/mno/pqr
    K_LOW3,   // stu/vwx/yz + 空格
    K_NUM,    // 数字页（1-9；右列顶为 0）
    K_SYM,    // 符号页（9 个常用符号；右列顶为 0）
  };
  enum MenuId : uint8_t { MN_NONE, MN_KIND, MN_EDIT };
  enum EditAct : uint8_t { EA_OK, EA_BACKSPACE, EA_ENTER, EA_DELETE, EA_LEFT, EA_RIGHT, EA_SPACE, EA_CLEAR, EA_CLOSE };

  bool _open = false;
  bool _masked = false;
  bool _voiceActive = false;
  bool _cn = false;               // 中文拼音输入
  bool _upper = false;            // 字母大写（Shift）
  uint8_t _maxLen = 60;
  char _title[64] = {0};
  char _buf[193] = {0};
  uint8_t _len = 0;
  uint8_t _cur = 0;               // UTF-8 字节光标位置
  Kind _kind = K_LOW1;
  MenuId _menu = MN_NONE;
  int _menuFocus = 0;             // 菜单焦点

  char _py[16] = {0};             // 拼音缓冲
  int _candIdx = 0;               // 当前高亮候选（也是候选页码锚点）
  int _candCount = 0;
  uint16_t _candGrp = 0xFFFF;

  bool candidateMode() const { return _cn && _py[0] != 0; }
  void setPanel(Kind k, bool cn);
  void updatePinyin();
  int  pageCandidate(int dir);
  int  commitCandidate();
  void flushPinyinAsText();

  bool insertBytes(const char* s, int n = -1);
  bool backspace();
  bool deleteForward();
  bool moveCursor(int dir);
  void normalizeCursor();

  int  gridIndexAt(int16_t x, int16_t y) const;   // 返回 0..11 格（col + row*4），-1 无命中
  int  menuIndexAt(int16_t x, int16_t y) const;
  int  candIndexAt(int16_t x, int16_t y) const;
  int  activeKindMenuItem() const;
  bool tapGrid(int contentIdx);                   // 左侧 3x3 内容键 0..8
  bool tapCandidate(int idx);
  void doKindMenuAction(int idx);
  void doEditAction(int idx);

  void drawTextBox(Canvas& c) const;
  void drawCandidates(Canvas& c) const;
  void drawGrid(Canvas& c) const;
  void drawTips(Canvas& c, const char* s) const;
};
