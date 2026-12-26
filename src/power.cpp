#include "power.h"
#include "config.h"

namespace {

// Li-ion 开路电压 -> 电量（非线性，比 3.3~4.2 线性准确得多）
struct VPoint { uint16_t mv; uint8_t pct; };
const VPoint kCurve[] = {
  {4200, 100}, {4150, 98}, {4100, 94}, {4050, 89}, {4000, 84}, {3950, 78},
  {3900, 72},  {3850, 65}, {3800, 58}, {3750, 51}, {3700, 44}, {3650, 36},
  {3600, 28},  {3550, 21}, {3500, 15}, {3450, 10}, {3400, 6},  {3350, 3},
  {3300, 1},   {3250, 0},
};
const int kCurveN = (int)(sizeof(kCurve) / sizeof(kCurve[0]));
const uint32_t SAMPLE_MS = 500;

uint16_t s_mv = 0;          // 滤波后显示电压
uint8_t  s_pct = 0;
bool     s_charging = false;
bool     s_inited = false;
float    s_fast = 0;        // 快 EMA (tau ~ 4s)
float    s_slow = 0;        // 慢 EMA (tau ~ 40s)
uint32_t s_lastSampleMs = 0;
uint32_t s_lastPctMs = 0;
uint32_t s_chgCandMs = 0;   // 正在上升的起点
uint32_t s_disCandMs = 0;   // 正在下降的起点
uint16_t s_lastLoggedPct = 255;

uint16_t readMedianMv() {
  uint16_t v[9];
  for (int i = 0; i < 9; i++) {
    uint32_t mv = analogReadMilliVolts(PIN_BATT_ADC);
    v[i] = (uint16_t)(mv * 2);   // 1:2 分压
  }
  // 插入排序
  for (int i = 1; i < 9; i++) {
    uint16_t k = v[i];
    int j = i - 1;
    while (j >= 0 && v[j] > k) { v[j + 1] = v[j]; j--; }
    v[j + 1] = k;
  }
  return v[4];
}

uint8_t pctFromMv(float mv) {
  if (mv >= kCurve[0].mv) return 100;
  if (mv <= kCurve[kCurveN - 1].mv) return 0;
  for (int i = 1; i < kCurveN; i++) {
    if (mv >= (float)kCurve[i].mv) {
      float a = (float)kCurve[i - 1].pct;
      float b = (float)kCurve[i].pct;
      float t = (mv - (float)kCurve[i].mv) / (float)(kCurve[i - 1].mv - kCurve[i].mv);
      return (uint8_t)(b + (a - b) * t + 0.5f);
    }
  }
  return 0;
}

void sample(bool first) {
  uint32_t now = millis();
  uint16_t mv = readMedianMv();
  if (first) {
    s_fast = s_slow = (float)mv;
    s_mv = mv;
  } else {
    // 限制单次异常跳变（EPD 刷新/音频负载瞬态）：偏离快值超过 120mV 视为毛刺
    float diff = (float)mv - s_fast;
    if (diff > 120.0f) mv = (uint16_t)(s_fast + 120.0f);
    else if (diff < -120.0f) mv = (uint16_t)(s_fast - 120.0f);
    s_fast += ((float)mv - s_fast) * 0.18f;
    s_slow += ((float)mv - s_slow) * 0.03f;
    s_mv = (uint16_t)(s_fast + 0.5f);
  }

  if (!first) {
    float rise = s_fast - s_slow;
    if (rise > 12.0f) {
      // 电压持续上升 -> 充电中
      if (s_chgCandMs == 0) s_chgCandMs = now;
      s_disCandMs = 0;
      if (!s_charging && now - s_chgCandMs >= 4000) {
        s_charging = true;
        s_chgCandMs = 0;
        Serial.println("[pwr] charging detected");
      }
    } else if (rise < -10.0f) {
      // 电压持续下降 -> 放电（拔掉充电器后一般会快速回落）
      if (s_disCandMs == 0) s_disCandMs = now;
      s_chgCandMs = 0;
      if (s_charging && now - s_disCandMs >= 2500) {
        s_charging = false;
        s_disCandMs = 0;
        Serial.println("[pwr] charger removed");
      }
    } else {
      s_chgCandMs = 0;
      s_disCandMs = 0;
    }
  }

  // 电量估算：充电时端电压被抬高约 30~50mV，先做补偿再查表
  float est = s_fast - (s_charging ? 35.0f : 0.0f);
  uint8_t target = pctFromMv(est);

  if (first) {
    s_pct = target;
    s_lastPctMs = now;
  } else if (target != s_pct) {
    uint32_t interval = (target > s_pct) ? (s_charging ? 2500 : 8000) : 10000;
    if (now - s_lastPctMs >= interval) {
      s_pct = (target > s_pct) ? (uint8_t)(s_pct + 1) : (uint8_t)(s_pct - 1);
      s_lastPctMs = now;
    }
  } else {
    s_lastPctMs = now;
  }

  if (s_pct != s_lastLoggedPct) {
    s_lastLoggedPct = s_pct;
    Serial.printf("[pwr] %u%%  %u mV  chg=%d\n", (unsigned)s_pct, (unsigned)s_mv, (int)s_charging);
  }
}

}  // namespace

void powerInit() {
  analogReadResolution(12);
  analogSetPinAttenuation(PIN_BATT_ADC, ADC_11db);
  analogReadMilliVolts(PIN_BATT_ADC);   // 丢弃首读
  delay(5);
  s_inited = true;
  s_lastSampleMs = millis();
  sample(true);
}

void powerLoop() {
  if (!s_inited) return;
  uint32_t now = millis();
  if (now - s_lastSampleMs < SAMPLE_MS) return;
  s_lastSampleMs = now;
  sample(false);
}

uint16_t powerBatteryMilliVolts() { return s_mv; }
uint8_t  powerBatteryPercent()    { return s_pct; }
bool     powerCharging()          { return s_charging; }
