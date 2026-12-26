#include "apps.h"
#include "ui.h"
#include "config.h"
#include "net.h"
#include "keyboard.h"
#include "online.h"
#include <Preferences.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

// =============================== 天气 ===============================
// 数据源：Open-Meteo（免费、无需 API Key）
struct WDay {
  int code = 0;
  float tmax = 0, tmin = 0;
};

enum WPhase : uint8_t { W_NEED, W_FETCH, W_READY, W_ERROR };

struct WeatherState {
  WPhase phase = W_NEED;
  String city;
  float lat = 39.9042f, lon = 116.4074f;
  bool hasCoord = false;
  float temp = 0, feels = 0, humidity = 0, wind = 0;
  int code = 0;
  WDay days[3];
  int dayCount = 0;
  String err;
  String updated;
  uint32_t fetchedMs = 0;
  SoftKeyboard kb;
  String kbCity;
};

static uint8_t wmoIcon(int code) {
  if (code == 0 || code == 1) return IC_SUN;
  if (code == 2 || code == 3) return IC_CLOUD;
  if (code == 45 || code == 48) return IC_FOG;
  if ((code >= 51 && code <= 67) || (code >= 80 && code <= 82)) return IC_RAIN;
  if ((code >= 71 && code <= 77) || code == 85 || code == 86) return IC_SNOW;
  if (code >= 95) return IC_THUNDER;
  return IC_CLOUD;
}

static const char* wmoDesc(int c) {
  switch (c) {
    case 0: return "晴";
    case 1: return "晴间多云";
    case 2: return "多云";
    case 3: return "阴";
    case 45: case 48: return "雾";
    case 51: case 53: case 55: return "毛毛雨";
    case 56: case 57: return "冻毛毛雨";
    case 61: return "小雨";
    case 63: return "中雨";
    case 65: return "大雨";
    case 66: case 67: return "冻雨";
    case 71: return "小雪";
    case 73: return "中雪";
    case 75: return "大雪";
    case 77: return "米雪";
    case 80: return "阵雨";
    case 81: return "强阵雨";
    case 82: return "暴雨";
    case 85: return "阵雪";
    case 86: return "强阵雪";
    case 95: return "雷阵雨";
    case 96: case 99: return "雷暴冰雹";
    default: return "未知";
  }
}

static bool jNum(const String& s, const char* key, float& out) {
  int i = s.indexOf(key);
  if (i < 0) return false;
  int p = i + (int)strlen(key);
  int n = (int)s.length();
  while (p < n && (s[p] == ' ' || s[p] == ':' || s[p] == '\t' || s[p] == '\n' || s[p] == '\r')) p++;
  if (p >= n) return false;
  const char* start = s.c_str() + p;
  char* end = nullptr;
  float v = strtof(start, &end);
  if (end == start) return false;
  out = v;
  return true;
}

static bool jStr(const String& s, const char* key, String& out) {
  int i = s.indexOf(key);
  if (i < 0) return false;
  int p = i + (int)strlen(key);
  int n = (int)s.length();
  while (p < n && (s[p] == ' ' || s[p] == ':' || s[p] == '\t')) p++;
  if (p >= n || s[p] != '"') return false;
  p++;
  out = "";
  while (p < n && s[p] != '"') {
    if (s[p] == '\\' && p + 1 < n) p++;
    out += s[p++];
  }
  return true;
}

static int jNumArray(const String& s, const char* keyWithBracket, float* out, int max) {
  int i = s.indexOf(keyWithBracket);
  if (i < 0) return 0;
  int p = i + (int)strlen(keyWithBracket);
  int n = (int)s.length();
  int cnt = 0;
  while (p < n && cnt < max) {
    while (p < n && (s[p] == ' ' || s[p] == ',' || s[p] == '\n')) p++;
    if (p >= n || s[p] == ']') break;
    const char* start = s.c_str() + p;
    char* end = nullptr;
    float v = strtof(start, &end);
    if (end == start) { p++; continue; }
    out[cnt++] = v;
    p = (int)(end - s.c_str());
  }
  return cnt;
}

static String httpsGet(const String& url, int& httpCode) {
  WiFiClientSecure client;
  client.setInsecure();
  client.setTimeout(10000);
  HTTPClient http;
  http.setTimeout(12000);
  http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
  httpCode = 0;
  if (!http.begin(client, url)) return "";
  int code = http.GET();
  httpCode = code;
  if (code != HTTP_CODE_OK) { http.end(); return ""; }
  String body = http.getString();
  http.end();
  return body;
}

static void wLoadPrefs(WeatherState* s) {
  Preferences p;
  p.begin("weather", true);
  s->city = p.getString("city", "北京");
  s->lat = p.getFloat("lat", 39.9042f);
  s->lon = p.getFloat("lon", 116.4074f);
  s->hasCoord = p.getBool("has", false);
  p.end();
}

static void wSavePrefs(WeatherState* s) {
  Preferences p;
  p.begin("weather", false);
  p.putString("city", s->city);
  p.putFloat("lat", s->lat);
  p.putFloat("lon", s->lon);
  p.putBool("has", s->hasCoord);
  p.end();
}

static bool wFetch(WeatherState* s) {
  if (!netConnected()) {
    s->err = "未连接 WiFi";
    return false;
  }
  if (!s->hasCoord) {
    String url = String("https://geocoding-api.open-meteo.com/v1/search?name=") +
                 urlEncode(s->city) + "&count=1&language=zh&format=json";
    int hc = 0;
    String body = httpsGet(url, hc);
    if (body.length() == 0) {
      Serial.printf("[weather] geocode failed http=%d\n", hc);
      s->err = "城市查询失败";
      return false;
    }
    float lat = 0, lon = 0;
    String nm;
    if (!jNum(body, "\"latitude\":", lat) || !jNum(body, "\"longitude\":", lon)) {
      s->err = "找不到这个城市";
      return false;
    }
    if (jStr(body, "\"name\":", nm) && nm.length()) s->city = nm;
    s->lat = lat;
    s->lon = lon;
    s->hasCoord = true;
    wSavePrefs(s);
  }
  char url[320];
  snprintf(url, sizeof(url),
           "https://api.open-meteo.com/v1/forecast?latitude=%.4f&longitude=%.4f"
           "&current=temperature_2m,relative_humidity_2m,apparent_temperature,weather_code,wind_speed_10m"
           "&daily=weather_code,temperature_2m_max,temperature_2m_min&timezone=auto&forecast_days=3",
           (double)s->lat, (double)s->lon);
  int hc = 0;
  String body = httpsGet(url, hc);
  if (body.length() == 0) {
    Serial.printf("[weather] forecast failed http=%d\n", hc);
    s->err = "天气服务连接失败";
    return false;
  }
  // 截取 current 对象（避免和 daily_units 中的同名 key 混淆）
  int ci = body.indexOf("\"current\":{");
  int di = body.indexOf("\"daily\":{");
  String cur = body;
  if (ci >= 0) {
    int end = body.indexOf('}', ci + 10);
    cur = (end > ci) ? body.substring(ci, end + 1) : body.substring(ci);
  }
  String daily = (di >= 0) ? body.substring(di) : String("");

  float v = 0;
  if (jNum(cur, "\"temperature_2m\":", v)) s->temp = v;
  if (jNum(cur, "\"relative_humidity_2m\":", v)) s->humidity = v;
  if (jNum(cur, "\"apparent_temperature\":", v)) s->feels = v;
  if (jNum(cur, "\"weather_code\":", v)) s->code = (int)v;
  if (jNum(cur, "\"wind_speed_10m\":", v)) s->wind = v;

  float maxs[3] = {0, 0, 0}, mins[3] = {0, 0, 0}, codes[3] = {0, 0, 0};
  int nmax = jNumArray(daily, "\"temperature_2m_max\":[", maxs, 3);
  int nmin = jNumArray(daily, "\"temperature_2m_min\":[", mins, 3);
  int ncod = jNumArray(daily, "\"weather_code\":[", codes, 3);
  int dn = nmax < nmin ? nmax : nmin;
  if (ncod < dn) dn = ncod;
  s->dayCount = dn;
  for (int i = 0; i < dn; i++) {
    s->days[i].tmax = maxs[i];
    s->days[i].tmin = mins[i];
    s->days[i].code = (int)codes[i];
  }
  time_t now = time(nullptr);
  struct tm lt;
  localtime_r(&now, &lt);
  char buf[16];
  snprintf(buf, sizeof(buf), "%02d:%02d", lt.tm_hour, lt.tm_min);
  s->updated = buf;
  s->fetchedMs = millis();
  return true;
}

static void* weatherCreate() {
  WeatherState* s = new WeatherState();
  wLoadPrefs(s);
  s->phase = W_NEED;
  return s;
}
static void weatherDestroy(void* p) { delete (WeatherState*)p; }

static void drawWeatherMain(WeatherState* s, Canvas& c) {
  c.fillScreen(0);

  if (s->phase == W_NEED || s->phase == W_FETCH) {
    txtCenter(c, SCR_W / 2, 78, "正在获取天气", TF_BODY);
    String cty = txtEllipsize(c, s->city, 160, TF_MID);
    txtCenter(c, SCR_W / 2, 102, cty.c_str(), TF_MID);
    txtCenter(c, SCR_W / 2, 128, "请稍候...", TF_SMALL);
    return;
  }

  if (s->phase == W_ERROR) {
    txtCenter(c, SCR_W / 2, 60, s->city.c_str(), TF_MID);
    txtCenter(c, SCR_W / 2, 86, "获取失败", TF_BODY);
    String e = txtEllipsize(c, s->err, 180, TF_SMALL);
    txtCenter(c, SCR_W / 2, 106, e.c_str(), TF_SMALL);
    c.drawRoundRect(52, 124, 96, 26, 4, 1);
    txtCenter(c, SCR_W / 2, 141, "修改城市", TF_SMALL);
    txtCenter(c, SCR_W / 2, 170, "点击空白处重试", TF_SMALL);
    return;
  }

  // 城市 + 更新时间
  String cty = txtEllipsize(c, s->city, 118, TF_BODY);
  txtDraw(c, 6, 30, cty.c_str(), TF_BODY);
  if (s->updated.length()) {
    String up = "更新 " + s->updated;
    txtRight(c, SCR_W - 6, 29, up.c_str(), TF_SMALL);
  }

  // 图标 + 大温度（度数用小空心圆，避免点阵大字库缺 ° 显得突兀）
  uiIcon(c, wmoIcon(s->code), 38, 64, 1);
  char tbuf[16];
  snprintf(tbuf, sizeof(tbuf), "%d", (int)lroundf(s->temp));
  int16_t tw = txtWidth(c, tbuf, TF_HUGE);
  int16_t ttx = 128 - (tw + 10) / 2;
  txtDraw(c, ttx, 74, tbuf, TF_HUGE);
  c.drawCircle(ttx + tw + 5, 51, 3, 1);

  // 天气描述
  txtCenter(c, SCR_W / 2, 97, wmoDesc(s->code), TF_BODY);

  // 详情
  char l1[48], l2[48];
  snprintf(l1, sizeof(l1), "体感 %d°   湿度 %d%%", (int)lroundf(s->feels), (int)lroundf(s->humidity));
  snprintf(l2, sizeof(l2), "风速 %.0f km/h", (double)s->wind);
  txtCenter(c, SCR_W / 2, 115, l1, TF_SMALL);
  txtCenter(c, SCR_W / 2, 129, l2, TF_SMALL);

  // 三天预报卡片
  static const char* kDays[3] = {"今天", "明天", "后天"};
  for (int i = 0; i < 3 && i < s->dayCount; i++) {
    int x = 4 + i * 64;
    int y = 140;
    int w = 60, h = 52;
    c.drawRoundRect(x, y, w, h, 6, 1);
    txtCenter(c, x + w / 2, y + 14, kDays[i], TF_SMALL);
    String d = txtEllipsize(c, wmoDesc(s->days[i].code), w - 6, TF_SMALL);
    txtCenter(c, x + w / 2, y + 27, d.c_str(), TF_SMALL);
    char tb[24];
    snprintf(tb, sizeof(tb), "%d/%d°", (int)lroundf(s->days[i].tmax), (int)lroundf(s->days[i].tmin));
    txtCenter(c, x + w / 2, y + 46, tb, TF_BODY);
  }
}

static void weatherDraw(void* p, Canvas& c) {
  WeatherState* s = (WeatherState*)p;
  if (s->kb.isOpen()) {
    c.fillScreen(0);
    s->kb.draw(c);
    return;
  }
  drawWeatherMain(s, c);
}

static bool weatherEvent(void* p, const Event& e) {
  WeatherState* s = (WeatherState*)p;

  if (s->kb.isOpen()) {
    if (e.type == Event::BACK) {
      s->kb.close();
      return true;
    }
    int r = 0;
    if (e.type == Event::TAP)        r = s->kb.handleTap(e.x, e.y);
    else if (e.type == Event::SWIPE) r = s->kb.handleSwipe(e.dx, e.dy);
    else if (e.type == Event::KEY)   r = s->kb.handleConfirm();
    else if (e.type == Event::KEY2)  r = s->kb.handleBackspace();
    else return false;
    if (r == 2) {
      String val = String(s->kb.text());
      s->kb.close();
      val.trim();
      if (val.length() > 0) {
        s->city = val;
        s->hasCoord = false;
        wSavePrefs(s);
        s->phase = W_NEED;
      }
      return true;
    }
    return r == 1;
  }

  if (e.type == Event::TICK) {
    if (s->phase == W_NEED) {
      s->phase = W_FETCH;
      return true;                 // 先画出“正在获取”
    }
    if (s->phase == W_FETCH) {
      bool ok = wFetch(s);
      s->phase = ok ? W_READY : W_ERROR;
      return true;
    }
    if (s->phase == W_READY && s->fetchedMs && millis() - s->fetchedMs > 30UL * 60UL * 1000UL) {
      s->phase = W_NEED;
      return true;
    }
    return false;
  }

  if (e.type == Event::KEY) {      // BOOT 单击刷新
    if (s->phase != W_FETCH) { s->phase = W_NEED; return true; }
    return false;
  }
  if (e.type == Event::TAP) {
    if (s->phase == W_ERROR) {
      if (e.y >= 118 && e.y <= 156) {
        s->kbCity = s->city;
        s->kb.open("城市名", s->kbCity.c_str(), 36, false);
        return true;
      }
      s->phase = W_NEED;
      return true;
    }
    if (s->phase == W_NEED || s->phase == W_FETCH) return false;
    if (e.y <= 40) {               // 点城市名改名
      s->kbCity = s->city;
      s->kb.open("城市名", s->kbCity.c_str(), 36, false);
      return true;
    }
    s->phase = W_NEED;
    return true;
  }
  return false;
}

const App weatherApp = {
  "weather", weatherCreate, weatherDestroy, nullptr, nullptr,
  weatherDraw, weatherEvent, 200
};
