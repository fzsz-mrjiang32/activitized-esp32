#include "bus.h"

static SemaphoreHandle_t s_i2cMux = nullptr;

void busInit() {
  if (!s_i2cMux) s_i2cMux = xSemaphoreCreateRecursiveMutex();
}

bool busLock(uint32_t timeoutMs) {
  if (!s_i2cMux) busInit();
  if (!s_i2cMux) return false;
  return xSemaphoreTakeRecursive(s_i2cMux, pdMS_TO_TICKS(timeoutMs)) == pdTRUE;
}

void busUnlock() {
  if (s_i2cMux) xSemaphoreGiveRecursive(s_i2cMux);
}
