#pragma once
#include <Arduino.h>

// ------------------------- SD 卡固件 OTA 升级 -------------------------
// 无需插线刷固件：把新固件放到 /.act.data/update/firmware.bin，
// 由设置页触发，非阻塞分块写入备用 OTA 分区，重启后生效。
// 分区表见 partitions.csv（双 app 分区 ota_0 / ota_1）。
bool   otaStart(String& err);          // 校验文件并开启升级，返回是否可开始
bool   otaPoll(String& err);           // 写入一块；返回 true 表示结束（err 非空=失败）
void   otaAbort();
bool   otaRunning();
int    otaProgressPct();               // 0..100
String otaCurrentPartition();          // 当前运行分区 label
bool   otaHasPendingUpdate();          // 是否已设置下次启动到新分区
void   otaRebootToUpdated();
