#include "ble_audio.h"
#include "config.h"
#include <BLE.h>
#include <vector>
#include <string.h>
#include <stdio.h>

namespace {

const uint32_t SCAN_MS = 6000;
const uint32_t CONNECT_TIMEOUT_MS = 5000;
const uint16_t RING_SIZE = 4096;      // 2 的幂
const uint16_t RING_MASK = RING_SIZE - 1;

struct Candidate {
  BTAddress addr;
  String name;
  int8_t rssi = -127;
  bool valid = false;
};

struct SlotRt {
  BLEClient client;
  BLERemoteCharacteristic chr;
  bool hasChr = false;
  bool notify = false;
  String name;
  String status;
  uint16_t mtu = 0;
};

bool s_inited = false;
volatile bool s_scanning = false;
volatile bool s_scanDone = false;
volatile bool s_loopback = false;
volatile bool s_speakerReady = false;
bool s_pending[BLE_SLOT_COUNT] = {false, false};

Candidate s_cand[BLE_SLOT_COUNT];
SlotRt s_slot[BLE_SLOT_COUNT];

// ---- 播音环形缓冲（音频任务写，主循环任务读） ----
uint8_t s_spkRing[RING_SIZE];
volatile uint16_t s_spkHead = 0, s_spkTail = 0;
volatile uint32_t s_spkDrops = 0;

// ---- 麦克风环形缓冲（BLE 通知回调写，主循环任务读） ----
uint8_t s_micRing[RING_SIZE];
volatile uint16_t s_micHead = 0, s_micTail = 0;
volatile uint32_t s_micDrops = 0;

// ---- 统计 ----
volatile uint32_t s_txBytes = 0, s_txFrames = 0;
volatile uint32_t s_rxBytes = 0, s_rxFrames = 0;

portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;

bool matchSlot(uint8_t slot, const String& lowerName) {
  if (slot == BLE_SPK) {
    return lowerName.indexOf("freebuds") >= 0;
  }
  return lowerName.indexOf("insta360") >= 0 || lowerName.indexOf("tx mic") >= 0 ||
         lowerName.indexOf("txmic") >= 0 || lowerName.indexOf("mic pro") >= 0;
}

bool slotConnected(uint8_t slot) {
  return slot < BLE_SLOT_COUNT && s_slot[slot].client && s_slot[slot].client.isConnected();
}

bool slotReady(uint8_t slot) {
  return slot < BLE_SLOT_COUNT && s_slot[slot].hasChr && slotConnected(slot);
}

// ---- 环形缓冲辅助 ----
size_t ringPush(uint8_t* ring, volatile uint16_t& head, volatile uint16_t& tail,
                uint8_t* data, size_t n, volatile uint32_t& drops) {
  size_t done = 0;
  portENTER_CRITICAL(&s_mux);
  while (done < n) {
    uint16_t next = (uint16_t)((head + 1) & RING_MASK);
    if (next == tail) {
      drops += (uint32_t)(n - done);
      break;
    }
    ring[head] = data[done++];
    head = next;
  }
  portEXIT_CRITICAL(&s_mux);
  return done;
}

size_t ringUsed(volatile uint16_t head, volatile uint16_t tail) {
  return (size_t)((uint16_t)(head - tail) & RING_MASK);
}

// 先 peek 再 consume，避免取走后写失败丢失
size_t ringPeek(const uint8_t* ring, volatile uint16_t head, volatile uint16_t tail,
                uint8_t* out, size_t maxN) {
  size_t used = ringUsed(head, tail);
  size_t n = used < maxN ? used : maxN;
  for (size_t i = 0; i < n; i++) out[i] = ring[(uint16_t)((tail + i) & RING_MASK)];
  return n;
}

// ---- BLE 回调（BLE 栈任务，禁止阻塞/禁止调用 GATT API） ----
void onScanResult(const BLEAdvertisedDevice& dev) {
  String nm = dev.getName();
  if (nm.length() == 0) return;
  String low = nm;
  low.toLowerCase();
  for (uint8_t slot = 0; slot < BLE_SLOT_COUNT; slot++) {
    if (!matchSlot(slot, low)) continue;
    int8_t rssi = dev.getRSSI();
    if (!s_cand[slot].valid || rssi > s_cand[slot].rssi) {
      s_cand[slot].addr = dev.getAddress();
      s_cand[slot].rssi = rssi;
      s_cand[slot].name = nm;
      s_cand[slot].valid = true;
    }
  }
}

void onMicNotify(uint8_t slot, const uint8_t* data, size_t len) {
  if (slot != BLE_MIC || !data || len == 0) return;
  ringPush(s_micRing, s_micHead, s_micTail, (uint8_t*)data, len, s_micDrops);
  s_rxBytes += (uint32_t)len;
  s_rxFrames++;
}

bool connectSlot(uint8_t slot) {
  if (slot >= BLE_SLOT_COUNT || !s_inited) return false;
  SlotRt& r = s_slot[slot];
  if (slotConnected(slot)) return true;
  if (!s_cand[slot].valid) {
    r.status = "未发现目标设备";
    return false;
  }
  r.status = "连接中...";
  Serial.printf("[ble] slot%u connect %s (%s) rssi=%d\n", (unsigned)slot,
                s_cand[slot].name.c_str(), s_cand[slot].addr.toString().c_str(),
                (int)s_cand[slot].rssi);

  r.client = BLE.createClient();
  if (!r.client) {
    r.status = "创建客户端失败";
    return false;
  }
  BTStatus st = r.client.connect(s_cand[slot].addr, CONNECT_TIMEOUT_MS);
  if (!st) {
    Serial.printf("[ble] slot%u connect failed: %s\n", (unsigned)slot, st.toString());
    r.status = String("连接失败 ") + st.toString();
    r.client = BLEClient();
    return false;
  }
  st = r.client.discoverServices();
  if (!st) {
    Serial.printf("[ble] slot%u discover failed: %s\n", (unsigned)slot, st.toString());
    r.status = String("服务发现失败 ") + st.toString();
    r.client.disconnect();
    r.client = BLEClient();
    return false;
  }
  r.mtu = r.client.getMTU();
  r.name = s_cand[slot].name;

  // 选特征：播音槽找第一个可写特征；收音槽找第一个可通知/指示特征并订阅
  std::vector<BLERemoteService> svcs = r.client.getServices();
  bool found = false;
  for (auto& svc : svcs) {
    std::vector<BLERemoteCharacteristic> chars = svc.getCharacteristics();
    for (auto& ch : chars) {
      if (slot == BLE_SPK) {
        if (ch.canWriteNoResponse() || ch.canWrite()) {
          r.chr = ch;
          r.hasChr = true;
          found = true;
          break;
        }
      } else {
        bool notify = ch.canNotify();
        bool indicate = ch.canIndicate();
        if (!notify && !indicate) continue;
        BLESubscription mode = notify ? BLESubscription::Notify : BLESubscription::Indicate;
        BTStatus sub = ch.subscribe(mode, [slot](BLERemoteCharacteristic& c,
                                                const uint8_t* d, size_t n,
                                                BLESubscription k) {
          (void)c;
          (void)k;
          onMicNotify(slot, d, n);
        });
        if (sub) {
          r.chr = ch;
          r.hasChr = true;
          r.notify = true;
          found = true;
          break;
        }
        Serial.printf("[ble] slot%u subscribe failed: %s\n", (unsigned)slot, sub.toString());
      }
    }
    if (found) break;
  }
  if (!found) {
    r.status = "未找到可用特征";
    s_speakerReady = false;
    return true;                      // 链路仍在，保留连接便于查看状态
  }
  r.status = "已连接";
  Serial.printf("[ble] slot%u ready (%s) mtu=%u\n", (unsigned)slot,
                r.name.c_str(), (unsigned)r.mtu);
  return true;
}

void drainSpeaker() {
  SlotRt& r = s_slot[BLE_SPK];
  uint16_t mtu = r.mtu ? r.mtu : 23;
  size_t chunk = mtu > 23 ? (size_t)(mtu - 3) : 20;
  if (chunk > 240) chunk = 240;
  uint8_t tmp[244];
  for (int tries = 0; tries < 3; tries++) {
    size_t avail = ringUsed(s_spkHead, s_spkTail);
    if (avail == 0) break;
    size_t n = ringPeek(s_spkRing, s_spkHead, s_spkTail, tmp, chunk);
    if (n == 0) break;
    BTStatus st = r.chr.writeValue(tmp, n, false);
    // 无论成功失败都消费掉：失败计丢包，避免死循环卡住旧数据
    portENTER_CRITICAL(&s_mux);
    s_spkTail = (uint16_t)((s_spkTail + n) & RING_MASK);
    portEXIT_CRITICAL(&s_mux);
    if (!st) {
      s_spkDrops += (uint32_t)n;
      r.status = "写入失败";
      break;
    }
    s_txBytes += (uint32_t)n;
    s_txFrames++;
  }
}

}  // namespace

bool bleAudioBegin() {
  if (s_inited) return true;
  Serial.println("[ble] init NimBLE stack...");
  BTStatus st = BLE.begin(BLE_DEVICE_NAME);
  if (!st) {
    Serial.printf("[ble] begin failed: %s\n", st.toString());
    return false;
  }
  s_inited = true;
  s_scanning = false;
  s_scanDone = false;
  s_loopback = false;
  s_speakerReady = false;
  for (uint8_t i = 0; i < BLE_SLOT_COUNT; i++) {
    s_pending[i] = false;
    s_cand[i] = Candidate();
    SlotRt& r = s_slot[i];
    r.client = BLEClient();
    r.chr = BLERemoteCharacteristic();
    r.hasChr = false;
    r.notify = false;
    r.name = "";
    r.status = "未连接";
    r.mtu = 0;
  }
  Serial.println("[ble] ready");
  return true;
}

void bleAudioEnd() {
  if (!s_inited) return;
  bleAudioStopScan();
  bleAudioDisconnectAll();
  BLE.end(false);
  s_inited = false;
  s_speakerReady = false;
  Serial.println("[ble] end");
}

bool bleAudioInited() { return s_inited; }
bool bleAudioScanning() { return s_scanning; }

bool bleAudioStartScan() {
  if (!bleAudioBegin()) return false;
  if (s_scanning) {
    BLE.getScan().stop();
    s_scanning = false;
  }
  for (uint8_t i = 0; i < BLE_SLOT_COUNT; i++) {
    s_cand[i].valid = false;
    s_pending[i] = false;
  }
  s_scanDone = false;
  BLEScan scan = BLE.getScan();
  scan.resetCallbacks();
  scan.setActiveScan(true);
  scan.setInterval(100);
  scan.setWindow(80);
  scan.onResult([](const BLEAdvertisedDevice& dev) { onScanResult(dev); });
  scan.onComplete([](BLEScan::Results& res) {
    (void)res;
    s_scanDone = true;
  });
  scan.clearResults();
  scan.clearDuplicateCache();
  BTStatus st = scan.start(SCAN_MS);
  if (!st) {
    Serial.printf("[ble] scan start failed: %s\n", st.toString());
    return false;
  }
  s_scanning = true;
  Serial.printf("[ble] scanning %lums...\n", (unsigned long)SCAN_MS);
  return true;
}

void bleAudioStopScan() {
  if (!s_inited) return;
  if (s_scanning || s_scanDone) {
    BLE.getScan().stop();
    s_scanning = false;
    s_scanDone = false;
  }
}

void bleAudioDisconnect(uint8_t slot) {
  if (slot >= BLE_SLOT_COUNT || !s_inited) return;
  SlotRt& r = s_slot[slot];
  if (r.client && r.client.isConnected()) r.client.disconnect();
  r.hasChr = false;
  r.notify = false;
  r.chr = BLERemoteCharacteristic();
  r.client = BLEClient();
  r.name = "";
  r.mtu = 0;
  r.status = "未连接";
  s_pending[slot] = false;
  s_cand[slot].valid = false;
  if (slot == BLE_SPK) s_speakerReady = false;
  Serial.printf("[ble] slot%u disconnected\n", (unsigned)slot);
}

void bleAudioDisconnectAll() {
  for (uint8_t i = 0; i < BLE_SLOT_COUNT; i++) bleAudioDisconnect(i);
}

void bleAudioPoll() {
  if (!s_inited) return;

  // 1) 扫描结束：对已发现的目标自动发起连接（在主循环任务执行，不阻塞 BLE 栈）
  if (s_scanning) {
    bool still = BLE.getScan().isScanning();
    if (s_scanDone || !still) {
      s_scanning = false;
      s_scanDone = false;
      Serial.println("[ble] scan done");
      for (uint8_t i = 0; i < BLE_SLOT_COUNT; i++) {
        if (s_cand[i].valid && !slotConnected(i)) s_pending[i] = true;
      }
    }
  }
  for (uint8_t i = 0; i < BLE_SLOT_COUNT; i++) {
    if (!s_pending[i]) continue;
    s_pending[i] = false;
    if (!slotConnected(i)) connectSlot(i);
  }

  // 2) 链路断开检测
  for (uint8_t i = 0; i < BLE_SLOT_COUNT; i++) {
    SlotRt& r = s_slot[i];
    if (r.hasChr && !slotConnected(i)) {
      r.status = "连接已断开";
      r.hasChr = false;
      r.notify = false;
      r.name = "";
      r.chr = BLERemoteCharacteristic();
      r.client = BLEClient();
      if (i == BLE_SPK) s_speakerReady = false;
    }
  }

  // 3) 回环转发：麦克风通知数据 -> 播音写队列
  if (s_loopback && slotReady(BLE_MIC) && slotReady(BLE_SPK)) {
    uint8_t tmp[128];
    for (int k = 0; k < 2; k++) {
      size_t n = ringPeek(s_micRing, s_micHead, s_micTail, tmp, sizeof(tmp));
      if (n == 0) break;
      portENTER_CRITICAL(&s_mux);
      s_micTail = (uint16_t)((s_micTail + n) & RING_MASK);
      portEXIT_CRITICAL(&s_mux);
      ringPush(s_spkRing, s_spkHead, s_spkTail, tmp, n, s_spkDrops);
    }
  }

  // 4) 播音队列出队
  bool ready = slotReady(BLE_SPK);
  s_speakerReady = ready;
  if (ready) drainSpeaker();
}

void bleAudioGetStatus(uint8_t slot, BleSlotStatus& out) {
  out = BleSlotStatus();
  if (slot >= BLE_SLOT_COUNT) return;
  SlotRt& r = s_slot[slot];
  out.connected = slotConnected(slot);
  out.ready = out.connected && r.hasChr;
  out.notify = r.notify;
  out.mtu = r.mtu;
  out.name = out.connected ? r.name : String("");
  out.status = s_inited ? r.status : String("蓝牙未初始化");
  if (out.connected) out.rssi = r.client.getRSSI();
  if (slot == BLE_SPK) {
    out.txBytes = s_txBytes;
    out.txFrames = s_txFrames;
    out.txDrops = s_spkDrops;
  } else {
    out.rxBytes = s_rxBytes;
    out.rxFrames = s_rxFrames;
    out.rxDrops = s_micDrops;
  }
}

const char* bleAudioTargetName(uint8_t slot) {
  return slot == BLE_SPK ? "HUAWEI FreeBuds" : "Insta360 TX Mic Pro";
}

size_t bleMicRead(uint8_t* out, size_t maxBytes) {
  if (!out || maxBytes == 0) return 0;
  size_t n = ringPeek(s_micRing, s_micHead, s_micTail, out, maxBytes);
  if (n == 0) return 0;
  portENTER_CRITICAL(&s_mux);
  s_micTail = (uint16_t)((s_micTail + n) & RING_MASK);
  portEXIT_CRITICAL(&s_mux);
  return n;
}

void bleAudioSetLoopback(bool on) {
  s_loopback = on;
  Serial.printf("[ble] loopback=%d\n", on ? 1 : 0);
}
bool bleAudioLoopback() { return s_loopback; }

void bleSpeakerPushPcm(const int16_t* samples, size_t sampleCount) {
  if (!s_inited || !samples || sampleCount == 0) return;
  ringPush(s_spkRing, s_spkHead, s_spkTail, (uint8_t*)samples,
           sampleCount * sizeof(int16_t), s_spkDrops);
}

bool bleSpeakerActive() { return s_speakerReady; }
