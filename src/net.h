#pragma once
#include <Arduino.h>

struct NetScanItem {
  String ssid;
  int8_t rssi;
  bool enc;
};

void netBegin();
void netLoop();

bool netConnected();
bool netConnecting();
int  netConnectResult();        // 0=idle 1=connecting 2=ok -1=fail
bool netBeginConnect(const String& ssid, const String& pass);
void netDisconnect();
void netForget();
bool netHasSaved();
bool netGetSaved(String& ssid, String& pass);
String netIP();
int netRSSI();

int  netScan(NetScanItem* out, int max);   // 阻塞扫描，返回条数
bool netSyncTime(uint32_t timeoutMs);      // 阻塞等待 NTP，成功后写 RTC
bool netSynced();                          // 开机后是否已自动对时成功

// 多 WiFi 凭据（存 SD 卡 /wifi.txt，可保存多个网络的密码；最近连接的排在首位）
int  netSavedCount();
bool netSavedAt(int i, String& ssid, String& pass);
bool netSavedHas(const String& ssid, String* passOut = nullptr);
bool netSavedUpsert(const String& ssid, const String& pass);   // 新增或更新，并移到首位
bool netSavedRemove(const String& ssid);
void netSavedClear();
