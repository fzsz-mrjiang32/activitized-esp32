#include "apps.h"
#include "ui.h"
#include "component.h"
#include "ble_audio.h"
#include "config.h"
#include <stdio.h>

// ================================ 蓝牙 ================================
// 两个槽位：播音输出（HUAWEI FreeBuds）与收音输入（Insta360 TX Mic Pro）。
// 控件使用声明式 Button 数组 + ComponentPanel：
//   BOOT 单击=上一控件，PWR 单击=下一控件，PWR 双击=确定，触摸=点选即触发。
// 触摸上方两个通道卡片可切换当前选中通道；左右滑动也可切换。
struct BleState {
  int slot = 0;
  String msg;
  uint32_t sig = 0;
  ComponentPanel panel;
  Button* btns[4] = {nullptr};
};

static const int BLE_ROW0_Y = 16, BLE_ROW1_Y = 64, BLE_ROW_H = 46;
static const int BLE_BTN_X[4] = {4, 102, 4, 102};
static const int BLE_BTN_Y[4] = {114, 114, 148, 148};
static const int BLE_BTN_W = 94, BLE_BTN_H = 30;
COMPONENT_ASSERT_TOUCHABLE(BLE_BTN_W, BLE_BTN_H);

static void bleActivate(BleState* s, int idx) {
  switch (idx) {
    case 0:
      s->slot ^= 1;
      s->msg = s->slot == BLE_SPK ? "当前通道: 播音输出" : "当前通道: 收音输入";
      break;
    case 1:
      if (!bleAudioInited() && !bleAudioBegin()) {
        s->msg = "BLE 初始化失败";
        break;
      }
      if (bleAudioScanning()) {
        bleAudioStopScan();
        s->msg = "已停止扫描";
      } else {
        bool ok = bleAudioStartScan();
        s->msg = ok ? "扫描中: FreeBuds / TX Mic Pro" : "扫描启动失败";
      }
      break;
    case 2:
      bleAudioDisconnect(s->slot);
      s->msg = "已断开当前通道";
      break;
    case 3: {
      bool on = !bleAudioLoopback();
      bleAudioSetLoopback(on);
      s->msg = on ? "回环转发已开启" : "回环转发已关闭";
      break;
    }
  }
}

static void* bleCreate() {
  BleState* s = new BleState();
  if (!bleAudioBegin()) s->msg = "BLE 初始化失败";
  static const char* kLabels[4] = {"切换通道", "扫描/连接", "断开", "回环: 关"};
  for (int i = 0; i < 4; i++) {
    CBox b(BLE_BTN_X[i], BLE_BTN_Y[i], BLE_BTN_W, BLE_BTN_H);
    s->btns[i] = new Button(b, kLabels[i], [s, i]() { bleActivate(s, i); },
                            (uint8_t)i, false, TF_SMALL, Button::ALIGN_CENTER);
    s->panel.add(s->btns[i]);
  }
  s->panel.focus(0);
  return s;
}

static void bleDestroy(void* p) {
  BleState* s = (BleState*)p;
  // 故意不关闭 BLE 栈：离开界面后音乐仍可继续向播音槽推流；关机/深睡自动断开
  for (int i = 0; i < 4; i++) delete s->btns[i];
  delete s;
}

static void bleDrawRow(Canvas& c, int y, bool selected, uint8_t slot) {
  BleSlotStatus st;
  bleAudioGetStatus(slot, st);

  if (selected) {
    c.drawRoundRect(4, y, 192, BLE_ROW_H, 6, 1);
    c.drawRoundRect(5, y + 1, 190, BLE_ROW_H - 2, 5, 1);
    c.fillRoundRect(6, y + 5, 3, BLE_ROW_H - 10, 1, 1);
  } else {
    c.drawRoundRect(4, y, 192, BLE_ROW_H, 6, 1);
  }

  // 第 1 行：通道标题 + 状态徽标
  const char* title = slot == BLE_SPK ? "播音输出 · FreeBuds" : "收音输入 · TX Mic Pro";
  txtDraw(c, 12, y + 14, title, TF_SMALL);
  const char* badge = "未连接";
  if (st.ready) badge = slot == BLE_SPK ? "输出中" : "收音中";
  else if (st.connected) badge = "无特征";
  else if (bleAudioScanning()) badge = "扫描中";
  txtRight(c, 190, y + 14, badge, TF_SMALL);

  // 第 2 行：连接设备名或最近状态
  String line2 = st.connected ? (st.name.length() ? st.name : String(bleAudioTargetName(slot)))
                              : st.status;
  line2 = txtEllipsize(c, line2, 178, TF_SMALL);
  txtDraw(c, 12, y + 28, line2.c_str(), TF_SMALL);

  // 第 3 行：目标与统计
  char buf[128];
  if (slot == BLE_SPK) {
    snprintf(buf, sizeof(buf), "目标 %s TX %luB 帧%lu 丢%lu %d", bleAudioTargetName(slot),
             (unsigned long)st.txBytes, (unsigned long)st.txFrames,
             (unsigned long)st.txDrops, (int)st.rssi);
  } else {
    snprintf(buf, sizeof(buf), "目标 %s RX %luB 帧%lu 丢%lu %d", bleAudioTargetName(slot),
             (unsigned long)st.rxBytes, (unsigned long)st.rxFrames,
             (unsigned long)st.rxDrops, (int)st.rssi);
  }
  String l3 = txtEllipsize(c, String(buf), 178, TF_SMALL);
  txtDraw(c, 12, y + 42, l3.c_str(), TF_SMALL);
}

static void bleDraw(void* p, Canvas& c) {
  BleState* s = (BleState*)p;
  c.fillScreen(0);

  bleDrawRow(c, BLE_ROW0_Y, s->slot == BLE_SPK, BLE_SPK);
  bleDrawRow(c, BLE_ROW1_Y, s->slot == BLE_MIC, BLE_MIC);

  s->btns[3]->setLabel(bleAudioLoopback() ? "回环: 开" : "回环: 关");
  s->panel.draw(c);

  if (s->msg.length()) {
    String m = txtEllipsize(c, s->msg, 192, TF_SMALL);
    txtCenter(c, SCR_W / 2, 197, m.c_str(), TF_SMALL);
  } else {
    txtCenter(c, SCR_W / 2, 197, "BOOT/PWR选钮 双击确定 触摸通道", TF_SMALL);
  }
}

static uint32_t bleSig(BleState* s) {
  uint32_t h = 2166136261u;
  auto mix = [&](uint32_t v) { h ^= v; h *= 16777619u; };
  for (int i = 0; i < BLE_SLOT_COUNT; i++) {
    BleSlotStatus st;
    bleAudioGetStatus(i, st);
    mix(st.connected ? 1u : 0u);
    mix(st.ready ? 2u : 0u);
    mix((uint32_t)(uint8_t)st.rssi);
    mix(st.txBytes);
    mix(st.txFrames);
    mix(st.txDrops);
    mix(st.rxBytes);
    mix(st.rxFrames);
    mix(st.rxDrops);
    mix((uint32_t)st.mtu);
    for (unsigned k = 0; k < st.status.length(); k++) mix((uint8_t)st.status[k]);
    for (unsigned k = 0; k < st.name.length(); k++) mix((uint8_t)st.name[k]);
  }
  mix(bleAudioScanning() ? 1u : 0u);
  mix(bleAudioLoopback() ? 1u : 0u);
  mix((uint32_t)s->slot);
  for (unsigned k = 0; k < s->msg.length(); k++) mix((uint8_t)s->msg[k]);
  return h;
}

static bool bleEvent(void* p, const Event& e) {
  BleState* s = (BleState*)p;

  if (e.type == Event::TICK) {
    uint32_t sig = bleSig(s);
    if (sig != s->sig) {
      s->sig = sig;
      return true;
    }
    return false;
  }
  if (e.type == Event::SWIPE) {
    s->slot ^= 1;
    s->msg = "";
    return true;
  }
  if (e.type == Event::TAP && e.x >= 4 && e.x < 196 &&
      e.y >= BLE_ROW0_Y && e.y < BLE_ROW1_Y + BLE_ROW_H) {
    s->slot = (e.y >= BLE_ROW1_Y) ? BLE_MIC : BLE_SPK;
    s->msg = "";
    return true;
  }
  if (e.type == Event::KEY || e.type == Event::KEY2 ||
      e.type == Event::CONFIRM || e.type == Event::TAP) {
    return s->panel.handle(e);
  }
  return false;
}

const App bleApp = {
  "ble", bleCreate, bleDestroy, nullptr, nullptr,
  bleDraw, bleEvent, 300
};
