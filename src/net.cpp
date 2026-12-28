#include "net.h"
#include "config.h"
#include "rtc.h"
#include <WiFi.h>
#include <Preferences.h>
#include <esp_sntp.h>
#include <time.h>

static Preferences s_pref;
static String  s_ssid, s_pass;
static bool    s_haveSaved = false;
static bool    s_connecting = false;
static int     s_connectResult = 0;
static uint32_t s_connectStart = 0;
static uint32_t s_retryMs = 0;
static bool    s_autoSyncStarted = false;
static uint32_t s_autoSyncStart = 0;
static bool    s_synced = false;
static volatile bool s_ntpFlag = false;
static volatile bool s_scanning = false;

static void onNtpSync(struct timeval*) {
  s_ntpFlag = true;
}

static void writeRtcNow() {
  time_t now = time(nullptr);
  struct tm lt;
  localtime_r(&now, &lt);
  if (lt.tm_year + 1900 >= 2024) rtcWrite(lt);
}

void netBegin() {
  s_pref.begin("net", false);
  s_ssid = s_pref.getString("ssid", "");
  s_pass = s_pref.getString("pass", "");
  s_haveSaved = s_ssid.length() > 0;
  s_pref.end();

  sntp_set_time_sync_notification_cb(onNtpSync);
  WiFi.persistent(false);
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  if (s_haveSaved) {
    WiFi.begin(s_ssid.c_str(), s_pass.c_str());
    s_retryMs = millis();
  }
}

bool netConnected()  { return WiFi.status() == WL_CONNECTED; }
bool netConnecting() { return s_connecting; }
int  netConnectResult() { return s_connectResult; }
String netIP() { return netConnected() ? WiFi.localIP().toString() : String(""); }
int netRSSI()  { return netConnected() ? WiFi.RSSI() : 0; }

bool netHasSaved() { return s_haveSaved; }
bool netGetSaved(String& ssid, String& pass) {
  if (!s_haveSaved) return false;
  ssid = s_ssid; pass = s_pass;
  return true;
}

bool netBeginConnect(const String& ssid, const String& pass) {
  if (ssid.length() == 0) return false;
  WiFi.disconnect();
  WiFi.begin(ssid.c_str(), pass.length() ? pass.c_str() : nullptr);
  s_connecting = true;
  s_connectResult = 1;
  s_connectStart = millis();
  // 先暂存，连上后再持久化
  s_ssid = ssid; s_pass = pass;
  return true;
}

static void saveCreds() {
  s_pref.begin("net", false);
  s_pref.putString("ssid", s_ssid);
  s_pref.putString("pass", s_pass);
  s_pref.end();
  s_haveSaved = true;
}

void netDisconnect() { WiFi.disconnect(); }

void netForget() {
  s_pref.begin("net", false);
  s_pref.clear();
  s_pref.end();
  s_haveSaved = false;
  s_ssid = ""; s_pass = "";
  WiFi.disconnect(true);
}

int netScan(NetScanItem* out, int max) {
  if (!out || max <= 0) return 0;
  s_scanning = true;

  // 1) 扫描前必须处于 STA 模式，否则 esp_wifi_scan_start 直接失败
  if (WiFi.getMode() != WIFI_MODE_STA) {
    WiFi.mode(WIFI_STA);
    WiFi.setAutoReconnect(true);
    delay(80);
  }
  // 2) 正在连接/重连时扫描会返回 -2(WIFI_SCAN_FAILED)：先放弃本次连接尝试；
  //    已连接时不断开，保持联网。disconnect(false,false) 不关射频、不擦 NVS。
  if (s_connecting) {
    s_connecting = false;
    s_connectResult = -1;
  }
  if (WiFi.status() != WL_CONNECTED) {
    WiFi.disconnect(false, false);
    delay(120);
  }

  int n = -1;
  for (int attempt = 0; attempt < 3; attempt++) {
    WiFi.scanDelete();
    n = WiFi.scanNetworks(false, true, false, 200);
    if (n >= 0) break;
    Serial.printf("[wifi] scan attempt %d failed: %d\n", attempt + 1, (int)n);
    // 复位 STA 状态后重试
    WiFi.mode(WIFI_STA);
    WiFi.disconnect(false, false);
    delay(250);
  }
  Serial.printf("[wifi] scan done n=%d status=%d\n", (int)n, (int)WiFi.status());

  int cnt = 0;
  for (int i = 0; i < n && cnt < max; i++) {
    String ssid = WiFi.SSID(i);
    if (ssid.length() == 0) continue;
    bool dup = false;
    for (int j = 0; j < cnt; j++) {
      if (out[j].ssid == ssid) {
        if (WiFi.RSSI(i) > out[j].rssi) out[j].rssi = (int8_t)WiFi.RSSI(i);
        dup = true; break;
      }
    }
    if (dup) continue;
    out[cnt].ssid = ssid;
    out[cnt].rssi = (int8_t)WiFi.RSSI(i);
    out[cnt].enc  = (WiFi.encryptionType(i) != WIFI_AUTH_OPEN);
    cnt++;
  }
  WiFi.scanDelete();
  s_scanning = false;
  // 扫描结束后不在这里 begin，交由 netLoop 定时自动重连，避免打断用户操作
  return cnt;
}

bool netSyncTime(uint32_t timeoutMs) {
  if (!netConnected()) return false;
  s_ntpFlag = false;
  configTzTime(TZ_INFO, "ntp.aliyun.com", "ntp.tencent.com", "pool.ntp.org");
  uint32_t t0 = millis();
  while (!s_ntpFlag && millis() - t0 < timeoutMs) {
    delay(50);
  }
  if (!s_ntpFlag) return false;
  writeRtcNow();
  s_synced = true;
  return true;
}

bool netSynced() { return s_synced; }

void netLoop() {
  uint32_t now = millis();

  if (s_connecting) {
    if (WiFi.status() == WL_CONNECTED) {
      s_connecting = false;
      s_connectResult = 2;
      saveCreds();
      WiFi.setAutoReconnect(true);
    } else if (now - s_connectStart > 12000) {
      s_connecting = false;
      s_connectResult = -1;
      // 连接失败，恢复成之前保存的配置（如果有）
      s_pref.begin("net", false);
      s_ssid = s_pref.getString("ssid", "");
      s_pass = s_pref.getString("pass", "");
      s_pref.end();
      s_haveSaved = s_ssid.length() > 0;
    }
    return;
  }

  if (netConnected()) {
    if (!s_autoSyncStarted) {
      s_autoSyncStarted = true;
      s_autoSyncStart = now;
      s_ntpFlag = false;
      configTzTime(TZ_INFO, "ntp.aliyun.com", "ntp.tencent.com", "pool.ntp.org");
    } else if (!s_synced) {
      if (s_ntpFlag) {
        writeRtcNow();
        s_synced = true;
      } else if (now - s_autoSyncStart > 20000) {
        s_autoSyncStarted = false;   // 20s 没成功，稍后重试
      }
    }
  } else {
    s_autoSyncStarted = false;
    // 有保存的凭据时自动重连（15s 一次），但不要干扰主动连接
    if (s_haveSaved && !s_connecting && !s_scanning && now - s_retryMs > 15000) {
      s_retryMs = now;
      WiFi.begin(s_ssid.c_str(), s_pass.c_str());
    }
  }
}
