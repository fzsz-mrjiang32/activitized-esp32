#include "ota.h"
#include "store.h"
#include "config.h"
#include <SD_MMC.h>
#include <esp_ota_ops.h>
#include <esp_partition.h>
#include <esp_system.h>
#include <string.h>

#define OTA_FW_PATH ACT_ROOT "update/firmware.bin"
#define OTA_CHUNK   8192

static File            s_fw;
static esp_ota_handle_t s_handle = 0;
static uint32_t        s_total = 0;
static uint32_t        s_written = 0;
static bool            s_active = false;

String otaCurrentPartition() {
  const esp_partition_t* p = esp_ota_get_running_partition();
  return p ? String(p->label) : String("?");
}

bool otaHasPendingUpdate() {
  const esp_partition_t* boot = esp_ota_get_boot_partition();
  const esp_partition_t* run = esp_ota_get_running_partition();
  return boot && run && (strcmp(boot->label, run->label) != 0);
}

void otaRebootToUpdated() { esp_restart(); }

bool otaRunning() { return s_active; }

int otaProgressPct() {
  if (!s_active || s_total == 0) return 0;
  int pct = (int)((uint64_t)s_written * 100 / s_total);
  return pct > 100 ? 100 : pct;
}

void otaAbort() {
  if (s_active) {
    esp_ota_abort(s_handle);
    s_active = false;
    s_handle = 0;
  }
  if (s_fw) s_fw.close();
  s_total = s_written = 0;
}

bool otaStart(String& err) {
  err = "";
  if (s_active) { err = "升级进行中"; return false; }
  if (!sdReady()) { err = "SD 未挂载"; return false; }
  s_fw = SD_MMC.open(OTA_FW_PATH, FILE_READ);
  if (!s_fw) { err = "未找到 update/firmware.bin"; return false; }
  s_total = s_fw.size();
  if (s_total < 1024) { err = "固件文件过小"; s_fw.close(); return false; }
  const esp_partition_t* part = esp_ota_get_next_update_partition(nullptr);
  if (!part) { err = "无可用 OTA 分区（检查 partitions.csv）"; s_fw.close(); return false; }
  if (s_total > part->size) { err = "固件超出分区容量"; s_fw.close(); return false; }
  esp_err_t e = esp_ota_begin(part, OTA_SIZE_UNKNOWN, &s_handle);
  if (e != ESP_OK) {
    err = "OTA 初始化失败";
    s_fw.close();
    return false;
  }
  s_written = 0;
  s_active = true;
  return true;
}

bool otaPoll(String& err) {
  err = "";
  if (!s_active) return true;
  uint8_t* buf = (uint8_t*)malloc(OTA_CHUNK);
  if (!buf) { err = "内存不足"; otaAbort(); return true; }
  int got = s_fw.read(buf, OTA_CHUNK);
  if (got > 0) {
    esp_err_t e = esp_ota_write(s_handle, buf, (size_t)got);
    free(buf);
    if (e != ESP_OK) { err = "OTA 写入失败"; otaAbort(); return true; }
    s_written += (uint32_t)got;
    if (s_written < s_total) return false;   // 未完，下一轮继续
  } else {
    free(buf);
  }
  // 全部写完，结束并切换启动分区
  esp_err_t e = esp_ota_end(s_handle);
  s_active = false;
  s_handle = 0;
  s_fw.close();
  if (e != ESP_OK) { err = "OTA 校验失败（固件不完整）"; return true; }
  const esp_partition_t* part = esp_ota_get_next_update_partition(nullptr);
  if (!part || esp_ota_set_boot_partition(part) != ESP_OK) {
    err = "切换启动分区失败";
    return true;
  }
  s_written = s_total;
  return true;
}
