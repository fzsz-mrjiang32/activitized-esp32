#pragma once
#include <Arduino.h>

// BLE 双路连接管理：一个槽播音输出（HUAWEI FreeBuds），一个槽收音输入（Insta360 TX Mic Pro）。
// 使用框架新版 BLE API（#include <BLE.h>，本板 qio_opi 配置默认 NimBLE 后端）。
//
// 重要硬件限制（ESP32-S3 只有 BLE 5.0 LE，无经典蓝牙 BR/EDR，也无 LE Audio 硬件）：
//   - 普通 TWS 耳机（FreeBuds 等）的音频通常走经典蓝牙 A2DP，S3 无法建链，更无法真正出声；
//   - 本模块能做到的是「同时建立两条 BLE GATT 连接」：
//       播音槽：发现服务后选第一个可写特征，把 PCM 数据按 MTU 分片写入（尽力而为）；
//       收音槽：选第一个可通知/指示特征订阅，收到的通知原样进环形缓冲（原始编码帧）；
//   - 若设备提供 BLE GATT 音频/数据通道（自定义固件或开放 GATT 的麦克风），才可能真正传音频。
// 回调都在 BLE 栈任务执行：只做拷贝/置位，不调用任何阻塞 BLE API。

enum BleSlot : uint8_t {
  BLE_SPK = 0,        // 播音输出：HUAWEI FreeBuds
  BLE_MIC = 1,        // 收音输入：Insta360 TX Mic Pro
  BLE_SLOT_COUNT = 2
};

struct BleSlotStatus {
  bool connected = false;     // GATT 链路已连接
  bool ready = false;         // 已找到可用特征（写/通知）
  bool notify = false;        // 该槽是否订阅了通知（收音槽）
  int8_t rssi = 0;
  uint16_t mtu = 0;
  String name;                // 已连接设备广播名
  String status;              // 最近状态描述（中文）
  uint32_t txBytes = 0;
  uint32_t txFrames = 0;
  uint32_t txDrops = 0;
  uint32_t rxBytes = 0;
  uint32_t rxFrames = 0;
  uint32_t rxDrops = 0;
};

// 初始化 BLE 栈（懒加载，可重复调用）；失败返回 false
bool bleAudioBegin();
// 断开连接、停止扫描并关闭 BLE 栈
void bleAudioEnd();
bool bleAudioInited();

// 异步扫描（按目标名称匹配两个槽位，自动记录信号最强的设备）
bool bleAudioStartScan();
void bleAudioStopScan();
bool bleAudioScanning();

// 断开指定槽；bleAudioDisconnectAll 断开全部
void bleAudioDisconnect(uint8_t slot);
void bleAudioDisconnectAll();

// 主循环必须周期性调用：处理扫描完成后的自动连接、写播音队列、回环转发
void bleAudioPoll();

// 状态查询（主循环任务调用）
void bleAudioGetStatus(uint8_t slot, BleSlotStatus& out);
const char* bleAudioTargetName(uint8_t slot);

// 麦克风通知数据（原始 GATT 通知字节，非 PCM 解码）
size_t bleMicRead(uint8_t* out, size_t maxBytes);

// 回环转发开关：麦克风收到的数据直接写入播音槽（需要两路均 ready）
void bleAudioSetLoopback(bool on);
bool bleAudioLoopback();

// 音频任务调用：把解码后的 16-bit PCM（样本数，含声道）压入播音环形缓冲。
// 非阻塞，满则丢最旧之外的新数据并计入 txDrops。仅当 bleSpeakerActive() 为真才需要推。
void bleSpeakerPushPcm(const int16_t* samples, size_t sampleCount);
bool bleSpeakerActive();     // 播音槽 ready（volatile，供音频任务快速判断）
