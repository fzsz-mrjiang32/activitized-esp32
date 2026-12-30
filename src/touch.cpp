#include "touch.h"
#include "canvas.h"
#include "bus.h"
#include <Preferences.h>
#include <math.h>
#include <string.h>

// 校准矩阵：x = m0*rx + m1*ry + m2，y = m3*rx + m4*ry + m5
static float  s_cal[6] = {1, 0, 0, 0, 1, 0};
static bool   s_calValid = false;
static bool   s_calLoaded = false;
// 点击/滑动判定阈值：200x200 屏上 20px 高的按钮，16px 太容易被手指微抖误判成滑动，
// 导致小按钮"点不动"。用平滑坐标 + 20px 阈值，仍能可靠区分点击与真正滑动。
static const int16_t kMoveThreshold = 20;

static void calLoad() {
  if (s_calLoaded) return;
  s_calLoaded = true;
  Preferences p;
  p.begin("touch", true);
  if (p.getBytesLength("cal") == sizeof(s_cal)) {
    p.getBytes("cal", s_cal, sizeof(s_cal));
    s_calValid = true;
  }
  p.end();
}

static void calSave() {
  Preferences p;
  p.begin("touch", false);
  p.putBytes("cal", s_cal, sizeof(s_cal));
  p.end();
}

void touchCalApply(int16_t rx, int16_t ry, int16_t& x, int16_t& y) {
  calLoad();
  float fx = s_cal[0] * rx + s_cal[1] * ry + s_cal[2];
  float fy = s_cal[3] * rx + s_cal[4] * ry + s_cal[5];
  if (!isfinite(fx) || !isfinite(fy)) { fx = rx; fy = ry; }
  // 允许 1px 溢出边界，其余钳制
  x = (int16_t)constrain((int)lroundf(fx), 0, SCR_W - 1);
  y = (int16_t)constrain((int)lroundf(fy), 0, SCR_H - 1);
}

static bool solve3(const double a[3][3], const double b[3], double out[3]) {
  double det = a[0][0] * (a[1][1] * a[2][2] - a[1][2] * a[2][1])
             - a[0][1] * (a[1][0] * a[2][2] - a[1][2] * a[2][0])
             + a[0][2] * (a[1][0] * a[2][1] - a[1][1] * a[2][0]);
  if (fabs(det) < 1e-6) return false;
  for (int col = 0; col < 3; col++) {
    double m[3][3];
    for (int i = 0; i < 3; i++)
      for (int j = 0; j < 3; j++)
        m[i][j] = (j == col) ? b[i] : a[i][j];
    double d = m[0][0] * (m[1][1] * m[2][2] - m[1][2] * m[2][1])
             - m[0][1] * (m[1][0] * m[2][2] - m[1][2] * m[2][0])
             + m[0][2] * (m[1][0] * m[2][1] - m[1][1] * m[2][0]);
    out[col] = d / det;
  }
  return true;
}

bool touchCalComputeAndSave(const int16_t rawX[3], const int16_t rawY[3],
                            const int16_t scrX[3], const int16_t scrY[3]) {
  double a[3][3];
  for (int i = 0; i < 3; i++) {
    a[i][0] = rawX[i];
    a[i][1] = rawY[i];
    a[i][2] = 1.0;
  }
  double bx[3] = {(double)scrX[0], (double)scrX[1], (double)scrX[2]};
  double by[3] = {(double)scrY[0], (double)scrY[1], (double)scrY[2]};
  double mx[3], my[3];
  if (!solve3(a, bx, mx) || !solve3(a, by, my)) return false;
  float m[6] = {(float)mx[0], (float)mx[1], (float)mx[2],
                (float)my[0], (float)my[1], (float)my[2]};
  // 合理性检查：变换后的 3 个点必须仍接近目标（避免误触导致的垃圾矩阵）
  for (int i = 0; i < 3; i++) {
    float px = m[0] * rawX[i] + m[1] * rawY[i] + m[2];
    float py = m[3] * rawX[i] + m[4] * rawY[i] + m[5];
    if (fabsf(px - scrX[i]) > 4.0f || fabsf(py - scrY[i]) > 4.0f) return false;
  }
  memcpy(s_cal, m, sizeof(s_cal));
  s_calValid = true;
  s_calLoaded = true;
  calSave();
  return true;
}

void touchCalReset() {
  float m[6] = {1, 0, 0, 0, 1, 0};
  memcpy(s_cal, m, sizeof(s_cal));
  s_calValid = false;
  s_calLoaded = true;
  Preferences p;
  p.begin("touch", false);
  p.remove("cal");
  p.end();
}

bool touchCalValid() {
  calLoad();
  return s_calValid;
}

bool Touch::begin() {
  busInit();
  calLoad();

  // 复位时序对齐微雪官方 ft6336_bsp.cpp：高 → 低 → 高，各保持 100ms。
  pinMode(PIN_TP_RST, OUTPUT);
  digitalWrite(PIN_TP_RST, HIGH);
  delay(100);
  digitalWrite(PIN_TP_RST, LOW);
  delay(100);
  digitalWrite(PIN_TP_RST, HIGH);
  delay(100);

  Wire.begin(PIN_TP_SDA, PIN_TP_SCL, 400000);
  busLock();
  Wire.beginTransmission(FT6336_ADDR);
  bool ok = (Wire.endTransmission() == 0);
  busUnlock();
  return ok;
}

// 读原始坐标（official ft6336_bsp.cpp：0x02 TD_STATUS，随后 0x03..0x06 为 XH/XL/YH/YL）
bool Touch::readPoint(bool& down, int16_t& rx, int16_t& ry) {
  if (!busLock(20)) return false;
  Wire.beginTransmission(FT6336_ADDR);
  Wire.write(0x02);
  bool ok = (Wire.endTransmission(false) == 0);
  if (ok && Wire.requestFrom((uint8_t)FT6336_ADDR, (uint8_t)5) == 5) {
    uint8_t n  = Wire.read() & 0x0F;
    uint8_t xh = Wire.read();
    uint8_t xl = Wire.read();
    uint8_t yh = Wire.read();
    uint8_t yl = Wire.read();
    busUnlock();

    rx = (int16_t)((((uint16_t)xh & 0x0F) << 8) | xl);
    ry = (int16_t)((((uint16_t)yh & 0x0F) << 8) | yl);
    down = n > 0;
    return true;
  }
  busUnlock();
  return false;
}

bool Touch::poll(TouchEvent& ev) {
  ev.type = TouchEvent::NONE;
  bool down = false;
  int16_t rx = 0, ry = 0;
  if (!readPoint(down, rx, ry)) return false;

  int16_t x = 0, y = 0;
  touchCalApply(rx, ry, x, y);

  uint32_t now = millis();
  if (down && !_down) {
    _down = true;
    _moved = false;
    _sx = x; _sy = y;        // 按下点（滑动起点）
    _lx = x; _ly = y;        // 平滑轨迹
    _lrx = rx; _lry = ry;
    _downMs = now;
    return false;
  }
  if (down && _down) {
    // 一阶低通，抑制 FT6336 单帧抖动
    _lx = (int16_t)((2 * _lx + x) / 3);
    _ly = (int16_t)((2 * _ly + y) / 3);
    _lrx = rx; _lry = ry;
    // 用平滑后的坐标判移动，滤掉 FT6336 单帧毛刺导致的误判
    int dx = _lx - _sx, dy = _ly - _sy;
    if (!_moved && (abs(dx) >= kMoveThreshold || abs(dy) >= kMoveThreshold)) _moved = true;
    return false;
  }
  if (!down && _down) {
    _down = false;
    if (now - _lastEventMs < 60) return false;   // 防止松手抖动连发
    _lastEventMs = now;
    int dx = _lx - _sx, dy = _ly - _sy;
    if (_moved || abs(dx) >= kMoveThreshold || abs(dy) >= kMoveThreshold) {
      ev.type = TouchEvent::SWIPE;
      ev.x = _sx; ev.y = _sy;
      ev.dx = dx; ev.dy = dy;
    } else if (now - _downMs >= 600) {
      ev.type = TouchEvent::LONG;   // 长按唤出操作列表
      ev.x = _lx; ev.y = _ly;
    } else if (now - _downMs < 1200) {
      ev.type = TouchEvent::TAP;
      // 用抬手前平滑后的位置，比按下第一帧准
      ev.x = _lx; ev.y = _ly;
    } else {
      return false;
    }
    ev.rawX = _lrx; ev.rawY = _lry;
    return true;
  }
  return false;
}
