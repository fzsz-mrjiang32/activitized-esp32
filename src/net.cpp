#include "net.h"
#include "config.h"
#include "rtc.h"
#include "store.h"
#include <WiFi.h>
#include <Preferences.h>
#include <SD_MMC.h>
#include <esp_sntp.h>
#include <time.h>

// 多 WiFi 凭据存 SD 卡 /wifi.txt（每行 "ssid\tpass"，反斜杠与制表符转义）。
// 开机由 sdBegin() 先挂载 SD，再 netBegin() 载入；无 SD 时退回 NVS 单条凭据。
namespace {
const int kMaxCreds = 16;
const char* kCredFile = "/.act.data/wifi.txt";

struct Cred { String ssid, pass; };
Cred s_creds[kMaxCreds];
int  s_count = 0;
Cred s_pending;              // 正在连接的凭据（成功后才写入 SD 列表）
int  s_autoIdx = 0;          // 断线自动重连时的轮转下标
bool s_loaded = false;
bool s_connecting = false;
int  s_connectResult = 0;
uint32_t s_connectStart = 0;
uint32_t s_retryMs = 0;
bool s_autoSyncStarted = false;
uint32_t s_autoSyncStart = 0;
bool s_synced = false;
volatile bool s_ntpFlag = false;
volatile bool s_scanning = false;

String escapeField(const String& s) {
  String out;
  out.reserve(s.length() + 4);
  for (int i = 0; i < (int)s.length(); i++) {
    char c = s[i];
    if (c == '\\') out += "\\\\";
    else if (c == '\t') out += "\\t";
    else if (c == '\n' || c == '\r') continue;
    else out += c;
  }
  return out;
}

bool splitLine(const String& line, String& ssid, String& pass) {
  ssid = ""; pass = "";
  bool inPass = false, esc = false;
  for (int i = 0; i < (int)line.length(); i++) {
    char c = line[i];
    if (esc) {
      (inPass ? pass : ssid) += (c == 't' ? '\t' : c);
      esc = false;
      continue;
    }
    if (c == '\\') { esc = true; continue; }
    if (c == '\t' && !inPass) { inPass = true; continue; }
    (inPass ? pass : ssid) += c;
  }
  return ssid.length() > 0;
}

void loadFromSd() {
  s_count = 0;
  if (!sdReady()) return;
  File f = SD_MMC.open(kCredFile, FILE_READ);
  if (!f) return;
  String line;
  while (f.available() && s_count < kMaxCreds) {
    int c = f.read();
    if (c == '\n' || c < 0) {
      String a, b;
      if (splitLine(line, a, b)) {
        s_creds[s_count].ssid = a;
        s_creds[s_count].pass = b;
        s_count++;
      }
      line = "";
      if (c < 0) break;
    } else if (c != '\r') {
      line += (char)c;
    }
  }
  f.close();
}

void saveToSd() {
  if (!sdReady()) return;
  String out;
  for (int i = 0; i < s_count; i++) {
    out += escapeField(s_creds[i].ssid);
    out += '\t';
    out += escapeField(s_creds[i].pass);
    out += '\n';
  }
  SD_MMC.remove(kCredFile);        // 确保覆盖而非追加
  File f = SD_MMC.open(kCredFile, FILE_WRITE);
  if (!f) {
    Serial.println("[wifi] save /wifi.txt failed");
    return;
  }
  f.write((const uint8_t*)out.c_str(), out.length());
  f.close();
}

void onNtpSync(struct timeval*) {
  s_ntpFlag = true;
}

void writeRtcNow() {
  time_t now = time(nullptr);
  struct tm lt;
  localtime_r(&now, &lt);
  if (lt.tm_year + 1900 >= 2024) rtcWrite(lt);
}
}  // namespace

void netBegin() {
  Preferences p;
  p.begin("net", false);
  String oldSsid = p.getString("ssid", "");
  String oldPass = p.getString("pass", "");
  p.end();

  loadFromSd();
  s_loaded = true;
  // 从旧版 NVS 单条凭据迁移到 SD
  if (s_count == 0 && oldSsid.length()) {
    netSavedUpsert(oldSsid, oldPass);
  }

  sntp_set_time_sync_notification_cb(onNtpSync);
  WiFi.persistent(false);
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  if (s_count > 0) {
    WiFi.begin(s_creds[0].ssid.c_str(), s_creds[0].pass.length() ? s_creds[0].pass.c_str() : nullptr);
    s_retryMs = millis();
  }
}

bool netConnected()  { return WiFi.status() == WL_CONNECTED; }
bool netConnecting() { return s_connecting; }
int  netConnectResult() { return s_connectResult; }
String netIP() { return netConnected() ? WiFi.localIP().toString() : String(""); }
int netRSSI()  { return netConnected() ? WiFi.RSSI() : 0; }

bool netHasSaved() { return s_count > 0; }
bool netGetSaved(String& ssid, String& pass) {
  if (s_count <= 0) return false;
  ssid = s_creds[0].ssid; pass = s_creds[0].pass;
  return true;
}

int netSavedCount() { return s_count; }

bool netSavedAt(int i, String& ssid, String& pass) {
  if (i < 0 || i >= s_count) return false;
  ssid = s_creds[i].ssid; pass = s_creds[i].pass;
  return true;
}

bool netSavedHas(const String& ssid, String* passOut) {
  for (int i = 0; i < s_count; i++) {
    if (s_creds[i].ssid == ssid) {
      if (passOut) *passOut = s_creds[i].pass;
      return true;
    }
  }
  return false;
}

bool netSavedUpsert(const String& ssid, const String& pass) {
  if (ssid.length() == 0) return false;
  int at = -1;
  for (int i = 0; i < s_count; i++) {
    if (s_creds[i].ssid == ssid) { at = i; break; }
  }
  if (at < 0) {
    if (s_count >= kMaxCreds) {
      // 满时淘汰最旧一条
      for (int i = s_count - 1; i > 0; i--) s_creds[i] = s_creds[i - 1];
      s_count--;
      at = 0;
    } else {
      at = s_count++;
    }
  }
  // 移到首位（最近使用优先自动连接）
  Cred c{ssid, pass};
  for (int i = at; i > 0; i--) s_creds[i] = s_creds[i - 1];
  s_creds[0] = c;
  s_autoIdx = 0;
  saveToSd();
  // 同步一份到 NVS，作为 SD 损坏时的兜底
  Preferences p;
  if (p.begin("net", false)) {
    p.putString("ssid", s_creds[0].ssid);
    p.putString("pass", s_creds[0].pass);
    p.end();
  }
  return true;
}

bool netSavedRemove(const String& ssid) {
  int at = -1;
  for (int i = 0; i < s_count; i++) {
    if (s_creds[i].ssid == ssid) { at = i; break; }
  }
  if (at < 0) return false;
  for (int i = at; i < s_count - 1; i++) s_creds[i] = s_creds[i + 1];
  s_count--;
  s_autoIdx = 0;
  saveToSd();
  Preferences p;
  if (p.begin("net", false)) {
    if (s_count > 0) {
      p.putString("ssid", s_creds[0].ssid);
      p.putString("pass", s_creds[0].pass);
    } else p.clear();
    p.end();
  }
  return true;
}

void netSavedClear() {
  s_count = 0;
  s_autoIdx = 0;
  if (sdReady()) SD_MMC.remove(kCredFile);
  Preferences p;
  if (p.begin("net", false)) { p.clear(); p.end(); }
}

bool netBeginConnect(const String& ssid, const String& pass) {
  if (ssid.length() == 0) return false;
  s_pending.ssid = ssid;
  s_pending.pass = pass;
  WiFi.disconnect();
  WiFi.begin(ssid.c_str(), pass.length() ? pass.c_str() : nullptr);
  s_connecting = true;
  s_connectResult = 1;
  s_connectStart = millis();
  return true;
}

void netDisconnect() { WiFi.disconnect(); }

void netForget() {
  netSavedClear();
  WiFi.disconnect(true);
}

int netScan(NetScanItem* out, int max) {
  if (!out || max <= 0) return 0;
  s_scanning = true;

  if (WiFi.getMode() != WIFI_MODE_STA) {
    WiFi.mode(WIFI_STA);
    WiFi.setAutoReconnect(true);
    delay(80);
  }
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
  return cnt;
}

bool netSyncTime(uint32_t timeoutMs) {
  if (!netConnected()) return false;
  s_ntpFlag = false;
  configTzTime(TZ_INFO, "ntp.aliyun.com", "ntp.tencent.com", "pool.ntp.org");
  uint32_t t0 = millis();
  while (!s_ntpFlag && millis() - t0 < timeoutMs) delay(50);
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
      netSavedUpsert(s_pending.ssid, s_pending.pass);   // 连上后再持久化到 SD
      WiFi.setAutoReconnect(true);
    } else if (now - s_connectStart > 12000) {
      s_connecting = false;
      s_connectResult = -1;
    }
    return;
  }

  if (netConnected()) {
    s_autoIdx = 0;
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
        s_autoSyncStarted = false;
      }
    }
  } else {
    s_autoSyncStarted = false;
    // 逐个尝试 SD 中保存的 WiFi，15s 一次，避免卡在失效的首个网络
    if (s_count > 0 && !s_scanning && now - s_retryMs > 15000) {
      s_retryMs = now;
      int idx = s_autoIdx % s_count;
      s_autoIdx = (s_autoIdx + 1) % s_count;
      WiFi.begin(s_creds[idx].ssid.c_str(),
                 s_creds[idx].pass.length() ? s_creds[idx].pass.c_str() : nullptr);
    }
  }
}
