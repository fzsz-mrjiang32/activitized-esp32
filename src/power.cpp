#include "power.h"
#include "config.h"

void powerInit() {
  analogReadResolution(12);
  // 丢弃第一次读数（ADC 上电建立）
  analogReadMilliVolts(PIN_BATT_ADC);
}

uint16_t powerBatteryMilliVolts() {
  // 8 次平均，抑制墨水屏刷新时的瞬态压降
  uint32_t sum = 0;
  for (int i = 0; i < 8; i++) {
    sum += analogReadMilliVolts(PIN_BATT_ADC);
  }
  return (uint16_t)((sum / 8) * 2);     // 1:2 分压
}

uint8_t powerBatteryPercent() {
  uint16_t mv = powerBatteryMilliVolts();
  if (mv <= 3300) return 0;
  if (mv >= 4200) return 100;
  return (uint8_t)((mv - 3300) * 100UL / (4200 - 3300));
}
