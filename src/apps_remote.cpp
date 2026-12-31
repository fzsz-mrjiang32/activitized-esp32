#include "apps.h"
#include "ui.h"
#include "config.h"
#include "net.h"
#include "store.h"
#include "keyboard.h"
#include "component.h"
#include "ssh_client.h"
#include "ssh_key.h"
#include "ssh_term.h"
#include "remote_stream.h"
#include "auth_policy.h"
#include <Preferences.h>
#include <WiFi.h>
#include <stdio.h>
#include <string.h>
#include <vector>

// ============================== 远程（SSH / ADB / NC） ==============================
// SSH：自研极简 SSH-2（curve25519-sha256 + aes128-ctr + hmac-sha2-256），
//      支持密码与 SD 卡私钥（Ed25519 / RSA，经文件管理 Activity 选择）。
// ADB：先配对/连接，设备列表 + 操作列表（shell / fastboot / reboot / push），
//      直连设备 5555 端口的 24 字节小端二进制协议（见 remote_stream.cpp）。
// NC ：原始 TCP 双向会话。
// 三者共用极简终端视图与软键盘输入；提示文案统一收敛到「关于」。

// ------------------------- WiFiClient 传输层 -------------------------
static WiFiClient s_sock;
static bool tcpOpen(void* ctx, const char* host, uint16_t port, int timeoutMs) {
  WiFiClient* c = (WiFiClient*)ctx;
  c->stop();
  return c->connect(host, port, timeoutMs) != 0;
}
static int tcpRead(void* ctx, uint8_t* buf, size_t len, int timeoutMs) {
  WiFiClient* c = (WiFiClient*)ctx;
  uint32_t t0 = millis();
  while (true) {
    int av = c->available();
    if (av > 0) {
      int n = c->read(buf, len);
      return n > 0 ? n : 0;
    }
    if (!c->connected()) return -1;
    if (timeoutMs <= 0) return 0;
    if ((int32_t)(millis() - t0) >= timeoutMs) return 0;
    delay(2);
  }
}
static bool tcpWrite(void* ctx, const uint8_t* buf, size_t len) {
  WiFiClient* c = (WiFiClient*)ctx;
  size_t off = 0;
  uint32_t t0 = millis();
  while (off < len) {
    size_t n = c->write(buf + off, len - off);
    if (n > 0) { off += n; continue; }
    if (!c->connected()) return false;
    if ((int32_t)(millis() - t0) > 6000) return false;
    delay(1);
  }
  return true;
}
static void tcpClose(void* ctx) { ((WiFiClient*)ctx)->stop(); }
static bool tcpAlive(void* ctx) { return ((WiFiClient*)ctx)->connected(); }
static void sshRng(void*, uint8_t* out, size_t n) {
  size_t i = 0;
  while (i < n) {
    uint32_t r = esp_random();
    for (int k = 0; k < 4 && i < n; k++, i++) out[i] = (uint8_t)(r >> (k * 8));
  }
}

// SD 私钥 -> ssh::KeyAuth 回调
struct KeyHolder {
  SshKey key;
  std::string alg;
  std::vector<uint8_t> pubBlob;
  void clear() { key.clear(); alg.clear(); pubBlob.clear(); }
};
static bool keyPubCb(void* ctx, std::string& alg, std::vector<uint8_t>& pubBlob) {
  KeyHolder* k = (KeyHolder*)ctx;
  alg = k->alg;
  pubBlob = k->pubBlob;
  return alg.length() && pubBlob.size();
}
static bool keySignCb(void* ctx, const uint8_t* data, size_t len,
                      std::vector<uint8_t>& sigOut) {
  KeyHolder* k = (KeyHolder*)ctx;
  return sshKeySign(k->key, data, len, sigOut);
}

// ------------------------- 状态 -------------------------
enum RemoteMode : uint8_t { RM_SSH = 0, RM_ADB = 1, RM_NC = 2 };
enum RmPhase : uint8_t {
  PH_CFG, PH_CONNECTING, PH_TERM, PH_ENDED, PH_ERR,
  PH_ADB_LIST, PH_ADB_PAIR, PH_ADB_ACTIONS, PH_ADB_DEL, PH_ADB_PUSH
};

struct RemoteState {
  RemoteMode mode = RM_SSH;
  RmPhase phase = PH_CFG;
  String host, user, pass, keyPath;
  uint16_t port = 22;
  String err;
  SoftKeyboard kb;
  Button* fields[5] = {nullptr};
  Button* connectBtn = nullptr;
  ComponentPanel panel;
  int editField = -1;

  ssh::Client ssh;
  KeyHolder key;
  RemoteStream stream;
  ssh::Terminal term;
  int scroll = 0;
  uint32_t lastRx = 0;
  uint32_t lastKa = 0;

  // ADB 设备列表 / 配对 / 操作
  std::vector<String> adbDevs;
  Button* adbListBtns[6] = {nullptr};   // 0=配对/连接设备，1..5=设备
  ComponentPanel adbListPanel;
  Button* adbPairFields[3] = {nullptr}; // IP / 端口 / 配对码
  Button* adbPairOk = nullptr;
  ComponentPanel adbPairPanel;
  Button* adbActBtns[5] = {nullptr};
  ComponentPanel adbActPanel;
  Button* adbPushPick = nullptr;
  Button* adbPushRemoteBtn = nullptr;
  Button* adbPushGo = nullptr;
  ComponentPanel adbPushPanel;
  String adbHost, adbPairCode, adbPushLocal, adbPushRemote;
  uint16_t adbPort = 5555;
  int adbActIdx = -1, adbDelIdx = -1;
  AdbService adbSvc = AS_SHELL;
  bool adbOneShot = false;
  String adbNotice;

  // SSH 显式认证方式与认证菜单状态（全部由本实例持有，不跨 Activity 共享）。
  uint8_t authMethod = SSH_AUTH_PASS;
  bool authMenuOpen = false;
  int authMenuSel = 0;
  bool confirmClearKey = false;
  bool adbPairReturnToPair = false;
  String authNotice;
};

static const int CFG_X = 5, CFG_W = 190, CFG_H = 22, CFG_GAP = 3, CFG_Y0 = 44;
static const int CFG_BTN_Y = 172, CFG_BTN_H = 26;
COMPONENT_ASSERT_TOUCHABLE(CFG_W, CFG_H);
COMPONENT_ASSERT_TOUCHABLE(CFG_W, CFG_BTN_H);
static_assert(CFG_Y0 + 4 * (CFG_H + CFG_GAP) + CFG_H < CFG_BTN_Y, "5th field above connect button");
static_assert(!sshAuthMayFallbackToPassword(), "key auth never falls back to password");

static const int ADB_LIST_Y0 = 44, ADB_LIST_RH = 24, ADB_LIST_MAX = 5;
static const int ADB_ACT_Y0 = 68, ADB_ACT_RH = 24, ADB_ACT_N = 5;
COMPONENT_ASSERT_TOUCHABLE(CFG_W, ADB_LIST_RH);
COMPONENT_ASSERT_TOUCHABLE(CFG_W, ADB_ACT_RH);

static const int TERM_ROWS = 12;
static const int TERM_Y = 29, TERM_LH = 14;

static void remoteTermFeed(void* ctx, const uint8_t* data, size_t len) {
  ((RemoteState*)ctx)->term.feed(data, len);
}

static bool rmKeyReady(const RemoteState* s) {
  return s->key.key.type != SshKey::NONE && s->key.alg.size() > 0 && !s->key.pubBlob.empty();
}

// 先加载到临时 holder，公钥材料就绪后才交给调用方，坏文件不污染已保存私钥。
static bool rmLoadKeyHolder(const String& path, KeyHolder& kh) {
  KeyHolder tmp;
  if (!sshKeyLoadFile(path, tmp.key)) { tmp.clear(); return false; }
  if (!sshKeyPublic(tmp.key, tmp.alg, tmp.pubBlob)) { tmp.clear(); return false; }
  kh.key = tmp.key;
  kh.alg = tmp.alg;
  kh.pubBlob = tmp.pubBlob;
  tmp.clear();
  return true;
}

// ------------------------- NVS -------------------------
static void rmLoad(RemoteState* s) {
  Preferences p;
  if (!p.begin("remote", true)) return;
  s->mode = (RemoteMode)constrain((int)p.getUChar("mode", 0), 0, 2);
  s->host = p.getString("host", "");
  s->user = p.getString("user", "root");
  s->pass = p.getString("pass", "");
  s->keyPath = p.getString("key", "");
  s->port = p.getUShort("port", 22);
  uint8_t rawAuth = p.getUChar("authMethod", 0xFF);
  p.end();
  if (s->port == 0) s->port = 22;
  s->authMethod = sshAuthMigrateMethod(rawAuth, s->keyPath.length() > 0);
  if (rawAuth > 1) {
    Preferences w;
    if (w.begin("remote", false)) {
      w.putUChar("authMethod", s->authMethod);
      w.end();
    }
  }
}

static void rmSave(RemoteState* s) {
  Preferences p;
  if (!p.begin("remote", false)) return;
  p.putUChar("mode", (uint8_t)s->mode);
  p.putString("host", s->host);
  p.putString("user", s->user);
  p.putString("pass", s->pass);
  p.putString("key", s->keyPath);
  p.putUChar("authMethod", s->authMethod);
  p.putUShort("port", s->port);
  p.end();
}

static uint16_t modeDefaultPort(RemoteMode m) {
  return m == RM_SSH ? 22 : (m == RM_ADB ? 5555 : 23);
}

// ------------------------- ADB 设备记录 -------------------------
static const char* kAdbDevFile = "/.act.data/adb_devices.txt";

static void adbLoadDevs(RemoteState* s) {
  s->adbDevs.clear();
  String txt;
  if (!sdReadText(kAdbDevFile, txt)) return;
  int start = 0;
  while (start < txt.length() && (int)s->adbDevs.size() < 5) {
    int nl = txt.indexOf('\n', start);
    String line = (nl < 0) ? txt.substring(start) : txt.substring(start, nl);
    line.trim();
    if (line.length()) s->adbDevs.push_back(line);
    if (nl < 0) break;
    start = nl + 1;
  }
}

static void adbSaveDevs(RemoteState* s) {
  String txt;
  for (size_t i = 0; i < s->adbDevs.size(); i++) {
    txt += s->adbDevs[i];
    txt += '\n';
  }
  sdWriteText(kAdbDevFile, txt);
}

static bool adbAddDev(RemoteState* s, const String& host, uint16_t port) {
  String rec = host + ":" + String(port);
  for (size_t i = 0; i < s->adbDevs.size(); i++)
    if (s->adbDevs[i] == rec) return false;
  if (s->adbDevs.size() >= 5) s->adbDevs.erase(s->adbDevs.begin());
  s->adbDevs.push_back(rec);
  adbSaveDevs(s);
  return true;
}

static bool parseHostPort(const String& in, String& host, uint16_t& port, uint16_t defPort) {
  String s = in;
  s.trim();
  if (!s.length()) return false;
  int colon = s.lastIndexOf(':');
  if (colon >= 0) {
    host = s.substring(0, colon);
    long p = s.substring(colon + 1).toInt();
    if (p < 1 || p > 65535) return false;
    port = (uint16_t)p;
  } else {
    host = s;
    port = defPort;
  }
  return host.length() > 0;
}

static void adbRefreshListBtns(RemoteState* s) {
  s->adbListPanel.clear();
  s->adbListBtns[0]->setLabel("配对 / 连接设备");
  s->adbListPanel.add(s->adbListBtns[0]);
  for (int i = 0; i < ADB_LIST_MAX; i++) {
    Button* b = s->adbListBtns[i + 1];
    if (i < (int)s->adbDevs.size()) {
      b->setBox(CBox(CFG_X, ADB_LIST_Y0 + (i + 1) * ADB_LIST_RH, CFG_W, ADB_LIST_RH - 1));
      b->setLabel(s->adbDevs[i]);
      s->adbListPanel.add(b);
    } else {
      b->setBox(CBox(-100, -100, 1, 1));
      b->setLabel("");
    }
  }
  s->adbListPanel.focus(0);
}

static void adbSyncPairBtns(RemoteState* s) {
  char pb[12];
  snprintf(pb, sizeof(pb), "%u", (unsigned)s->adbPort);
  s->adbPairFields[0]->setLabel(String("主机: ") + (s->adbHost.length() ? s->adbHost : "192.168.1.x"));
  s->adbPairFields[1]->setLabel(String("端口: ") + pb);
  String trimmedCode = s->adbPairCode;
  trimmedCode.trim();
  s->adbPairFields[2]->setLabel(trimmedCode.length()
      ? String("配对码: ") + s->adbPairCode
      : String("配对码: 无（留空直连）"));
}

static void adbSyncPushBtns(RemoteState* s) {
  String src = s->adbPushLocal.length()
      ? s->adbPushLocal.substring(s->adbPushLocal.lastIndexOf('/') + 1)
      : String("（未选择文件）");
  s->adbPushPick->setLabel(String("选择 SD 文件: ") + src);
  s->adbPushRemoteBtn->setLabel(String("设备路径: ") +
      (s->adbPushRemote.length() ? s->adbPushRemote : "/sdcard/"));
}

static void adbSyncActBtns(RemoteState* s) {
  static const char* kLabels[ADB_ACT_N] = {
    "adb shell", "adb fastboot", "adb reboot", "adb push", "删除设备记录"
  };
  for (int i = 0; i < ADB_ACT_N; i++) s->adbActBtns[i]->setLabel(kLabels[i]);
}

// 根据模式决定可见字段：SSH 五项，ADB/NC 仅主机+端口
static void rmUpdateFields(RemoteState* s) {
  s->panel.clear();
  s->fields[0]->setBox(CBox(CFG_X, CFG_Y0 + 0 * (CFG_H + CFG_GAP), CFG_W, CFG_H));
  s->fields[1]->setBox(CBox(CFG_X, CFG_Y0 + 1 * (CFG_H + CFG_GAP), CFG_W, CFG_H));
  s->panel.add(s->fields[0]);
  s->panel.add(s->fields[1]);
  for (int i = 2; i < 5; i++) {
    if (s->mode == RM_SSH) {
      s->fields[i]->setBox(CBox(CFG_X, CFG_Y0 + i * (CFG_H + CFG_GAP), CFG_W, CFG_H));
      s->panel.add(s->fields[i]);
    } else {
      s->fields[i]->setBox(CBox(-100, -100, 1, 1));
    }
  }
  if (s->connectBtn) s->panel.add(s->connectBtn);
  s->panel.focus(0);
}

static void rmSyncLabels(RemoteState* s) {
  char pb[12];
  snprintf(pb, sizeof(pb), "%u", (unsigned)s->port);
  if (s->mode == RM_SSH) {
    s->fields[0]->setLabel(String("主机: ") + (s->host.length() ? s->host : String("未设置")));
    s->fields[1]->setLabel(String("端口: ") + pb);
    s->fields[2]->setLabel(String("用户: ") + (s->user.length() ? s->user : String("未设置")));
    bool passNow = (s->authMethod == SSH_AUTH_PASS);
    s->fields[3]->setLabel(String("密码: ") +
        (s->pass.length() ? String("********") : String("未设置")) +
        (passNow ? String(" [当前]") : String(" [未用]")));
    bool keyOk = rmKeyReady(s);
    if (s->authMethod == SSH_AUTH_KEY) {
      if (keyOk) {
        String bn = s->keyPath.substring(s->keyPath.lastIndexOf('/') + 1);
        if (bn.length() > 14) bn = bn.substring(0, 14);
        s->fields[4]->setLabel(String("密钥: ") + bn + " [当前]");
      } else {
        s->fields[4]->setLabel("私钥错误! 点此处理");
      }
    } else if (s->authMethod == SSH_AUTH_PASS) {
      s->fields[4]->setLabel("认证: 密码（点此更改）");
    } else {
      s->fields[4]->setLabel("认证配置错误! 点此处理");
    }
  } else {
    s->fields[0]->setLabel(String("主机: ") + (s->host.length() ? s->host : String("未设置")));
    s->fields[1]->setLabel(String("端口: ") + pb);
    s->fields[2]->setLabel("");
    s->fields[3]->setLabel("");
    s->fields[4]->setLabel("");
  }
}

// ------------------------- 连接动作 -------------------------
static void rmStart(RemoteState* s) {
  s->adbPairReturnToPair = false;
  if (s->host.length() == 0) { s->err = "请先填写主机地址"; s->phase = PH_ERR; return; }
  if (s->mode == RM_SSH && s->user.length() == 0) { s->err = "请先填写用户名"; s->phase = PH_ERR; return; }
  if (s->mode == RM_SSH) {
    AuthInput ai{s->authMethod, s->pass.length() > 0, s->keyPath.length() > 0, rmKeyReady(s)};
    AuthDecision ad = sshAuthDecide(ai);
    if (ad.action == REJECT) {
      s->err = authErrText(ad.errCode);
      s->phase = PH_ERR;
      return;
    }
  }
  if (!netConnected()) { s->err = "未连接 WiFi"; s->phase = PH_ERR; return; }
  s->err = "";
  s->adbSvc = AS_SHELL;
  s->adbOneShot = false;
  s->phase = PH_CONNECTING;
}

static void adbRunAction(RemoteState* s, AdbService svc) {
  if (!netConnected()) { s->err = "未连接 WiFi"; s->phase = PH_ERR; return; }
  if (svc == AS_PUSH && (!s->adbPushLocal.length() || !s->adbPushRemote.length())) {
    s->err = "请先选择文件并填写设备路径"; s->phase = PH_ERR; return;
  }
  s->err = "";
  s->adbSvc = svc;
  s->adbOneShot = (svc != AS_SHELL);
  s->phase = PH_CONNECTING;
}

static void adbPairSubmit(RemoteState* s) {
  if (s->adbHost.length() == 0) {
    s->err = "请先填写主机 IP";
    s->adbPairReturnToPair = true;
    s->phase = PH_ERR;
    return;
  }
  uint8_t pa = adbPairDecide(s->adbPairCode.c_str());
  if (pa == ADB_PAIR_INVALID) {
    // 非法配对码不发起配对也不直连，保留原输入便于用户改正。
    s->err = "配对码须为 6 位数字，或留空直连";
    s->adbPairReturnToPair = true;
    s->phase = PH_ERR;
    adbSyncPairBtns(s);
    return;
  }
  if (!netConnected()) {
    s->err = "未连接 WiFi";
    s->adbPairReturnToPair = true;
    s->phase = PH_ERR;
    return;
  }
  s->adbPairReturnToPair = false;
  if (pa == ADB_PAIR_RUN) {
    char code6[7];
    String perr;
    if (!adbPairExtractCode(s->adbPairCode.c_str(), code6) ||
        !adbPairWifi(s->adbHost.c_str(), s->adbPort, code6, perr)) {
      s->err = perr.length() ? perr : String("配对失败");
      s->adbPairReturnToPair = true;
      s->phase = PH_ERR;
      return;
    }
    s->adbPairCode = "";
    s->adbPort = 5555;
    adbSyncPairBtns(s);
  }
  // 显式留空直连（或配对成功后）：走直连 shell 验证并保存设备记录。
  adbAddDev(s, s->adbHost, s->adbPort);
  adbRefreshListBtns(s);
  s->adbSvc = AS_SHELL;
  s->adbOneShot = false;
  s->adbNotice = pa == ADB_PAIR_RUN ? "配对成功，连接 5555" : "";
  s->phase = PH_CONNECTING;
}

static void adbOpenPair(RemoteState* s) {
  s->adbHost = "";
  s->adbPort = 5555;
  s->adbPairCode = "";
  adbSyncPairBtns(s);
  s->phase = PH_ADB_PAIR;
}

static void adbActRun(RemoteState* s, int hit) {
  if (hit < 0 || hit >= ADB_ACT_N) return;
  s->adbActIdx = hit;
  if (hit == 4) {
    s->adbDelIdx = -1;
    for (size_t i = 0; i < s->adbDevs.size(); i++)
      if (s->adbDevs[i] == s->adbHost + ":" + String(s->adbPort)) { s->adbDelIdx = (int)i; break; }
    if (s->adbDelIdx >= 0) { s->phase = PH_ADB_DEL; return; }
    s->adbNotice = "记录已不存在";
    return;
  }
  if (hit == 3) {
    s->adbPushLocal = "";
    s->adbPushRemote = "";
    adbSyncPushBtns(s);
    s->phase = PH_ADB_PUSH;
    return;
  }
  adbRunAction(s, hit == 0 ? AS_SHELL : (hit == 1 ? AS_REBOOT_BL : AS_REBOOT));
}

static void adbPairEdit(RemoteState* s, int f) {
  s->editField = f;
  if (f == 0) s->kb.open("主机 IP", s->adbHost.c_str(), 63, false);
  else if (f == 1) {
    char pb[12]; snprintf(pb, sizeof(pb), "%u", (unsigned)s->adbPort);
    s->kb.open("端口", pb, 5, false);
  } else s->kb.open("配对码(留空直连)", s->adbPairCode.c_str(), 16, false);
}

static void adbPushPickFile(RemoteState* s) {
  (void)s;
  mgr.startActivity(Intent(IA_PICK_PUSH, "files"), IR_PICK_PUSH);
}

static void rmApplyField(RemoteState* s, int field, String v) {
  v.trim();
  switch (field) {
    case 0:
      v.replace("ssh://", ""); v.replace("tcp://", "");
      { int sl = v.indexOf('/'); if (sl >= 0) v = v.substring(0, sl); }
      if (v.length()) s->host = v;
      break;
    case 1: {
      long p = v.toInt();
      if (p >= 1 && p <= 65535) s->port = (uint16_t)p;
      break;
    }
    case 2: if (v.length()) s->user = v; break;
    case 3: s->pass = v; break;
  }
  rmSave(s);
  rmSyncLabels(s);
}

static void rmActivate(RemoteState* s, int idx) {
  s->editField = idx;
  switch (idx) {
    case 0: s->kb.open("远程主机", s->host.c_str(), 63, false); break;
    case 1: {
      char pb[12]; snprintf(pb, sizeof(pb), "%u", (unsigned)s->port);
      s->kb.open("端口", pb, 5, false);
      break;
    }
    case 2: s->kb.open("用户名", s->user.c_str(), 31, false); break;
    case 3: s->kb.open("密码", s->pass.c_str(), 47, true); break;
    case 4:
      if (s->mode == RM_SSH) {
        s->editField = -1;
        s->authMenuOpen = true;
        s->authMenuSel = 0;
        s->confirmClearKey = false;
      }
      break;
  }
}

// ------------------------- 绘制 -------------------------
static void drawTerm(RemoteState* s, Canvas& c) {
  int total = s->term.lineCount();
  int maxScroll = total > TERM_ROWS ? total - TERM_ROWS : 0;
  if (s->scroll > maxScroll) s->scroll = maxScroll;
  if (s->scroll < 0) s->scroll = 0;
  int start = total - TERM_ROWS - s->scroll;
  if (start < 0) start = 0;
  for (int i = 0; i < TERM_ROWS; i++) {
    int idx = start + i;
    if (idx >= total) break;
    std::string ln = s->term.lineAt(idx);
    txtDraw(c, 3, TERM_Y + i * TERM_LH, ln.c_str(), TF_SMALL);
  }
  if (s->phase == PH_ENDED && s->err.length()) {
    txtCenter(c, SCR_W / 2, 194, txtEllipsize(c, s->err, 190, TF_SMALL).c_str(), TF_SMALL);
  }
}

static void drawModeTabs(Canvas& c, RemoteMode mode) {
  const char* modes[3] = {"SSH", "ADB", "NC"};
  uiTabs(c, modes, 3, (int)mode);
}

static void closeAuthMenu(RemoteState* s) {
  s->authMenuOpen = false;
  s->confirmClearKey = false;
}

static void openKeyPicker(RemoteState* s) {
  closeAuthMenu(s);
  s->editField = -1;
  if (!mgr.startActivity(Intent(IA_PICK_KEY, "files"), IR_PICK_KEY)) {
    s->authNotice = "无法打开文件选择";
  }
}

static void runAuthMenuAction(RemoteState* s, int idx) {
  if (idx < 0 || idx > 3) return;
  if (idx == 0) {
    s->authMethod = SSH_AUTH_PASS;
    rmSave(s);
    rmSyncLabels(s);
    closeAuthMenu(s);
    s->authNotice = "已切换为密码登录";
    return;
  }
  if (idx == 1) {
    if (s->keyPath.length() == 0) {
      openKeyPicker(s);
      return;
    }
    AuthInput ai{SSH_AUTH_KEY, s->pass.length() > 0, s->keyPath.length() > 0, rmKeyReady(s)};
    AuthDecision ad = sshAuthDecide(ai);
    if (ad.action == USE_KEY) {
      s->authMethod = SSH_AUTH_KEY;
      rmSave(s);
      rmSyncLabels(s);
      closeAuthMenu(s);
      s->authNotice = "已切换为私钥登录";
    } else {
      s->authNotice = "私钥不可用，请选择有效私钥";
    }
    return;
  }
  if (idx == 2) {
    openKeyPicker(s);
    return;
  }
  if (!s->confirmClearKey) {
    s->confirmClearKey = true;
    return;
  }
  SshAuthKeyState st;
  st.authMethod = s->authMethod;
  st.keyLoaded = rmKeyReady(s);
  size_t kn = (size_t)s->keyPath.length();
  if (kn > sizeof(st.keyPath) - 1u) kn = sizeof(st.keyPath) - 1u;
  memcpy(st.keyPath, s->keyPath.c_str(), kn);
  st.keyPath[kn] = '\0';
  sshAuthClearKey(st);
  s->authMethod = st.authMethod;
  s->keyPath = st.keyPath;
  s->key.clear();
  rmSave(s);
  rmSyncLabels(s);
  closeAuthMenu(s);
  s->authNotice = "已清除私钥，改用密码";
}

static void rmDraw(void* p, Canvas& c) {
  RemoteState* s = (RemoteState*)p;
  c.fillScreen(0);
  if (s->kb.isOpen()) { s->kb.draw(c); return; }

  if (s->phase == PH_TERM || s->phase == PH_ENDED) { drawTerm(s, c); return; }

  if (s->phase == PH_CONNECTING) {
    txtCenter(c, SCR_W / 2, 90,
              s->adbOneShot ? "ADB 执行中..." : "连接中...", TF_BODY);
    txtCenter(c, SCR_W / 2, 118,
              txtEllipsize(c, s->adbOneShot ? s->adbHost : s->host, 184, TF_SMALL).c_str(),
              TF_SMALL);
    return;
  }
  if (s->phase == PH_ERR) {
    txtCenter(c, SCR_W / 2, 60, "无法连接", TF_MID);
    std::vector<String> lines;
    txtWrap(c, s->err, 180, TF_SMALL, lines);
    int y = 96;
    for (size_t i = 0; i < lines.size() && i < 5; i++) {
      txtCenter(c, SCR_W / 2, y, lines[i].c_str(), TF_SMALL);
      y += 15;
    }
    return;
  }

  drawModeTabs(c, s->mode);

  if (s->mode == RM_ADB) {
    if (s->phase == PH_ADB_LIST) {
      s->adbListPanel.draw(c);
      uiFooterHint(c, "长按记录可删");
    } else if (s->phase == PH_ADB_PAIR) {
      s->adbPairPanel.draw(c);
      txtCenter(c, SCR_W / 2, 162, "6位数字配对；留空直连5555", TF_SMALL);
      txtCenter(c, SCR_W / 2, 178, "少于/多于6位将报错不直连", TF_SMALL);
    } else if (s->phase == PH_ADB_ACTIONS) {
      txtDraw(c, 6, 54, txtEllipsize(c, s->adbHost + ":" + String(s->adbPort), 186, TF_SMALL).c_str(), TF_SMALL);
      s->adbActPanel.draw(c);
      if (s->adbNotice.length())
        uiFooterHint(c, s->adbNotice.c_str());
    } else if (s->phase == PH_ADB_DEL) {
      txtCenter(c, SCR_W / 2, 70, "删除设备记录？", TF_MID);
      if (s->adbDelIdx >= 0 && s->adbDelIdx < (int)s->adbDevs.size())
        txtCenter(c, SCR_W / 2, 100, txtEllipsize(c, s->adbDevs[s->adbDelIdx], 180, TF_SMALL).c_str(), TF_SMALL);
      txtCenter(c, SCR_W / 2, 150, "点按确认 / BOOT 取消", TF_SMALL);
    } else if (s->phase == PH_ADB_PUSH) {
      txtDraw(c, 6, 27, "adb push 推送文件", TF_SMALL);
      s->adbPushPanel.draw(c);
      txtCenter(c, SCR_W / 2, 155, "源文件来自 SD 卡，", TF_SMALL);
      txtCenter(c, SCR_W / 2, 171, "设备路径如 /sdcard/a.txt", TF_SMALL);
    }
    return;
  }

  s->panel.draw(c);
  if (s->authMenuOpen) {
    c.fillRect(0, 38, 200, 162, 0);
    txtCenter(c, SCR_W / 2, 45, "选择 SSH 登录方式", TF_SMALL);
    const char* labels[4];
    labels[0] = "使用密码登录";
    labels[1] = "使用已选私钥";
    labels[2] = "选择 SD 私钥";
    labels[3] = s->confirmClearKey ? "再点一次确认清除" : "清除已选私钥";
    uiActionList(c, labels, 4, s->authMenuSel, 48, 25);
    if (s->authNotice.length()) {
      txtCenter(c, SCR_W / 2, 162,
                txtEllipsize(c, s->authNotice, 188, TF_SMALL).c_str(), TF_SMALL);
    }
    uiFooterHint(c, "BOOT/PWR换项 · 确认执行 · 双击关闭");
  }
}

// ------------------------- 事件 -------------------------
static void rmOpenInput(RemoteState* s) {
  s->editField = 5;
  s->kb.open("命令", "", 120, false);
}

static bool rmEvent(void* p, const Event& e) {
  RemoteState* s = (RemoteState*)p;

  if (s->kb.isOpen()) {
    int r = s->kb.handleEvent(e);
    if (r == 2) {
      if (s->editField == 5) {
        String cmd = String(s->kb.text());
        s->kb.close();
        if (s->mode == RM_SSH) {
          if (s->ssh.connected()) { s->ssh.sendLine(cmd.c_str()); s->scroll = 0; }
        } else if (s->stream.connected()) {
          if (s->stream.sendLine(cmd.c_str())) s->scroll = 0;
        }
      } else if (s->phase == PH_CFG) {
        String v = String(s->kb.text());
        int f = s->editField;
        s->kb.close();
        if (f >= 0 && f < 4) rmApplyField(s, f, v);
      } else if (s->phase == PH_ADB_PAIR) {
        String v = String(s->kb.text());
        int f = s->editField;
        s->kb.close();
        String rawPair = v;
        v.trim();
        if (f == 0) s->adbHost = v;
        else if (f == 1) { long p = v.toInt(); if (p >= 1 && p <= 65535) s->adbPort = (uint16_t)p; }
        else if (f == 2) { s->adbPairCode = rawPair; }
        adbSyncPairBtns(s);
      } else if (s->phase == PH_ADB_PUSH && s->editField == 7) {
        s->adbPushRemote = String(s->kb.text());
        s->adbPushRemote.trim();
        s->kb.close();
        adbSyncPushBtns(s);
      } else s->kb.close();
      return true;
    }
    if (r < 0) { s->kb.close(); return true; }
    return r != 0;
  }

  if (s->authMenuOpen) {
    if (e.type == Event::BACK) {
      if (s->confirmClearKey) s->confirmClearKey = false;
      else closeAuthMenu(s);
      return true;
    }
    if (e.type == Event::KEY) {
      s->authMenuSel = (s->authMenuSel + 3) % 4;
      s->confirmClearKey = false;
      return true;
    }
    if (e.type == Event::KEY2) {
      s->authMenuSel = (s->authMenuSel + 1) % 4;
      s->confirmClearKey = false;
      return true;
    }
    if (e.type == Event::CONFIRM) {
      runAuthMenuAction(s, s->authMenuSel);
      return true;
    }
    if (e.type == Event::TAP && e.y >= 48 && e.y < 48 + 4 * 25) {
      int hit = (e.y - 48) / 25;
      s->authMenuSel = hit;
      runAuthMenuAction(s, hit);
      return true;
    }
    return true;
  }

  if (e.type == Event::TICK) {
    if (s->phase == PH_CONNECTING) {
      uint32_t t0 = millis();
      bool ok = false;
      if (s->mode == RM_SSH) {
        AuthInput ai{s->authMethod, s->pass.length() > 0, s->keyPath.length() > 0, rmKeyReady(s)};
        AuthDecision ad = sshAuthDecide(ai);
        if (ad.action == USE_KEY) {
          ssh::KeyAuth ka{keyPubCb, keySignCb, &s->key};
          ok = s->ssh.connectWithKey(s->host.c_str(), s->port, s->user.c_str(), ka, 12000);
          if (!ok) s->err = String("私钥认证失败: ") + s->ssh.error().c_str();
        } else if (ad.action == USE_PASSWORD) {
          ok = s->ssh.connect(s->host.c_str(), s->port, s->user.c_str(), s->pass.c_str(), 12000);
          if (!ok) s->err = String(s->ssh.error().c_str());
        } else {
          ok = false;
          s->err = authErrText(ad.errCode);
        }
        Serial.printf("[remote] ssh ok=%d %lums err=%s fp=%s\n", (int)ok,
                      (unsigned long)(millis() - t0), s->ssh.error().c_str(),
                      s->ssh.hostKeyFingerprint().c_str());
      } else if (s->mode == RM_ADB) {
        s->stream.setOutput(s, remoteTermFeed);
        ok = s->stream.connectAdb(s->adbHost.c_str(), s->adbPort, s->adbSvc,
                                  s->adbPushLocal.length() ? s->adbPushLocal.c_str() : nullptr,
                                  s->adbPushRemote.length() ? s->adbPushRemote.c_str() : nullptr,
                                  8000);
        Serial.printf("[remote] adb svc=%u ok=%d %lums err=%s\n",
                      (unsigned)s->adbSvc, (int)ok,
                      (unsigned long)(millis() - t0), s->stream.error().c_str());
        if (!ok) s->err = s->stream.error();
      } else {
        s->stream.setOutput(s, remoteTermFeed);
        ok = s->stream.connect(RK_NC, s->host.c_str(), s->port, 8000);
        Serial.printf("[remote] nc ok=%d %lums err=%s\n", (int)ok,
                      (unsigned long)(millis() - t0), s->stream.error().c_str());
        if (!ok) s->err = s->stream.error();
      }
      if (ok) {
        if (s->adbOneShot) {
          s->adbNotice = s->adbSvc == AS_PUSH ? "推送完成"
                       : s->adbSvc == AS_REBOOT_BL ? "已进入 fastboot"
                       : "已发送重启";
          s->phase = PH_ADB_ACTIONS;
          s->adbPushLocal = "";
          s->adbPushRemote = "";
          adbSyncPushBtns(s);
        } else {
          s->term.reset();
          s->phase = PH_TERM;
          s->scroll = 0;
          s->lastRx = 0;
          s->lastKa = millis();
        }
      } else {
        if (s->mode == RM_SSH) s->ssh.disconnect();
        else s->stream.disconnect();
        if (s->err.length() == 0) s->err = "连接失败";
        s->phase = PH_ERR;
      }
      return true;
    }
    if (s->phase == PH_TERM || s->phase == PH_ENDED) {
      uint32_t rx = 0;
      bool live = false;
      if (s->mode == RM_SSH) {
        s->ssh.poll();
        live = s->ssh.connected();
        rx = s->ssh.rxBytes();
      } else {
        s->stream.poll();
        live = s->stream.connected();
        rx = (uint32_t)s->stream.rxBytes();
      }
      if (s->phase == PH_TERM && !live) {
        s->err = s->mode == RM_SSH ? String(s->ssh.error().c_str()) : s->stream.error();
        if (s->err.length() == 0) s->err = "连接已断开";
        s->phase = PH_ENDED;
        return true;
      }
      if (s->phase == PH_TERM) {
        uint32_t now = millis();
        if (s->mode == RM_SSH && now - s->lastKa > 20000) {
          s->lastKa = now;
          s->ssh.sendKeepAlive();
        }
        if (rx != s->lastRx) { s->lastRx = rx; s->scroll = 0; return !s->kb.isOpen(); }
      }
      return false;
    }
    return false;
  }

  // ---------------- ADB 列表 / 配对 / 操作 / 推送 ----------------
  if (s->mode == RM_ADB && s->phase == PH_ADB_LIST) {
    if (e.type == Event::LONG_TAP) {
      int row = (e.y - ADB_LIST_Y0) / ADB_LIST_RH - 1;
      if (row >= 0 && row < (int)s->adbDevs.size()) {
        s->adbDelIdx = row;
        s->adbActIdx = -1;
        s->phase = PH_ADB_DEL;
        return true;
      }
      return false;
    }
    if (e.type == Event::BACK) { s->phase = PH_CFG; return true; }
    bool changed = s->adbListPanel.handle(e);
    return changed;
  }
  if (s->mode == RM_ADB && s->phase == PH_ADB_PAIR) {
    if (e.type == Event::BACK) { s->phase = PH_ADB_LIST; return true; }
    return s->adbPairPanel.handle(e);
  }
  if (s->mode == RM_ADB && s->phase == PH_ADB_ACTIONS) {
    if (e.type == Event::BACK) { s->phase = PH_ADB_LIST; adbLoadDevs(s); adbRefreshListBtns(s); return true; }
    return s->adbActPanel.handle(e);
  }
  if (s->mode == RM_ADB && s->phase == PH_ADB_DEL) {
    if (e.type == Event::BACK) {
      s->phase = s->adbActIdx >= 0 ? PH_ADB_ACTIONS : PH_ADB_LIST;
      s->adbDelIdx = -1;
      s->adbActIdx = -1;
      return true;
    }
    if (e.type == Event::TAP || e.type == Event::CONFIRM) {
      if (s->adbDelIdx >= 0 && s->adbDelIdx < (int)s->adbDevs.size()) {
        s->adbDevs.erase(s->adbDevs.begin() + s->adbDelIdx);
        adbSaveDevs(s);
      }
      s->adbDelIdx = -1;
      s->adbActIdx = -1;
      s->adbNotice = "已删除记录";
      s->phase = PH_ADB_LIST;
      adbRefreshListBtns(s);
      return true;
    }
    return false;
  }
  if (s->mode == RM_ADB && s->phase == PH_ADB_PUSH) {
    if (e.type == Event::BACK) { s->phase = PH_ADB_ACTIONS; return true; }
    return s->adbPushPanel.handle(e);
  }

  if (s->phase == PH_CFG) {
    if (e.type == Event::TAP && e.y < 40) {
      for (int i = 0; i < 3; i++) {
        if (e.x >= 6 + i * 64 && e.x < 6 + i * 64 + 58) {
          if ((int)s->mode != i) {
            s->mode = (RemoteMode)i;
            s->port = modeDefaultPort(s->mode);
            rmUpdateFields(s);
            rmSave(s);
            rmSyncLabels(s);
            if (s->mode == RM_ADB) {
              adbLoadDevs(s);
              adbRefreshListBtns(s);
              s->phase = PH_ADB_LIST;
            }
          }
          return true;
        }
      }
      return false;
    }
    bool changed = s->panel.handle(e);
    if (changed) rmSyncLabels(s);
    return changed;
  }
  if (s->phase == PH_CONNECTING) {
    if (e.type == Event::BACK) {
      s->phase = s->adbOneShot ? PH_ADB_ACTIONS : PH_CFG;
      return true;
    }
    return false;
  }
  if (s->phase == PH_ERR) {
    if (e.type == Event::TAP || e.type == Event::BACK || e.type == Event::CONFIRM) {
      if (s->mode == RM_ADB && s->adbPairReturnToPair) {
        s->phase = PH_ADB_PAIR;
      } else {
        s->phase = s->mode == RM_ADB ? PH_ADB_LIST : PH_CFG;
      }
      s->adbPairReturnToPair = false;
      s->err = "";
      return true;
    }
    return false;
  }
  if (s->phase == PH_TERM) {
    if (e.type == Event::TAP || e.type == Event::CONFIRM) { rmOpenInput(s); return true; }
    if (e.type == Event::KEY_LONG && s->mode == RM_SSH) { s->ssh.sendCtrlC(); return true; }
    if (e.type == Event::KEY || e.type == Event::KEY2 || e.type == Event::SWIPE) {
      int dir = (e.type == Event::KEY) ? 6 : (e.type == Event::KEY2 ? -6 : (e.dy < 0 ? 6 : -6));
      int maxScroll = s->term.lineCount() > TERM_ROWS ? s->term.lineCount() - TERM_ROWS : 0;
      int ns = constrain(s->scroll + dir, 0, maxScroll);
      if (ns == s->scroll) return false;
      s->scroll = ns;
      return true;
    }
    if (e.type == Event::BACK) {
      if (s->mode == RM_SSH) s->ssh.disconnect(); else s->stream.disconnect();
      s->phase = s->mode == RM_ADB ? PH_ADB_LIST : PH_CFG;
      s->err = "";
      return true;
    }
    return false;
  }
  if (s->phase == PH_ENDED) {
    if (e.type == Event::TAP || e.type == Event::BACK || e.type == Event::CONFIRM) {
      if (s->mode == RM_SSH) s->ssh.disconnect(); else s->stream.disconnect();
      s->phase = s->mode == RM_ADB ? PH_ADB_LIST : PH_CFG;
      s->err = "";
      return true;
    }
    return false;
  }
  return false;
}

// ------------------------- 生命周期 -------------------------
// 标准 Intent 结果回调：取代原先在 rmEvent 开头轮询全局结果标志
static void rmOnResult(void* p, const IntentResult& r) {
  RemoteState* s = (RemoteState*)p;
  if (r.requestCode == IR_PICK_KEY) {
    SshAuthKeyState shadow;
    shadow.authMethod = s->authMethod;
    shadow.keyLoaded = rmKeyReady(s);
    size_t kn = (size_t)s->keyPath.length();
    if (kn > sizeof(shadow.keyPath) - 1u) kn = sizeof(shadow.keyPath) - 1u;
    memcpy(shadow.keyPath, s->keyPath.c_str(), kn);
    shadow.keyPath[kn] = '\0';

    if (!r.ok || r.data.length() == 0) {
      SshAuthKeyState probe = shadow;
      (void)sshKeyPickApply(probe, r.ok, r.data.c_str(), false);
      s->authNotice = "已取消选择，保留原私钥";
      rmSyncLabels(s);
      return;
    }
    bool loadedOk = false;
    KeyHolder tmpHolder;
    if (r.data.startsWith("/") && !r.data.startsWith("/sdcard/") &&
        (size_t)r.data.length() < sizeof(shadow.keyPath)) {
      loadedOk = rmLoadKeyHolder(r.data, tmpHolder);
    }
    SshKeyPickStatus ps = sshKeyPickApply(shadow, r.ok, r.data.c_str(), loadedOk);
    if (ps == SSH_PICK_APPLIED) {
      s->key.key = tmpHolder.key;
      s->key.alg = tmpHolder.alg;
      s->key.pubBlob = tmpHolder.pubBlob;
      tmpHolder.clear();
      s->keyPath = shadow.keyPath;
      s->authMethod = shadow.authMethod;
      rmSave(s);
      s->authNotice = "已启用私钥认证";
    } else {
      tmpHolder.clear();
      s->authNotice = "所选私钥加载失败，已保留原设置";
    }
    rmSyncLabels(s);
  } else if (r.requestCode == IR_PICK_PUSH && r.ok && r.data.length()) {
    s->adbPushLocal = String(SD_MOUNT) + r.data;
    String base = r.data.substring(r.data.lastIndexOf('/') + 1);
    if (s->adbPushRemote.length() == 0 || s->adbPushRemote.endsWith("/"))
      s->adbPushRemote += base;
    adbSyncPushBtns(s);
  }
}

static void* rmCreate() {
  RemoteState* s = new RemoteState();
  rmLoad(s);
  ssh::Transport tr;
  tr.ctx = &s_sock;
  tr.open = tcpOpen; tr.read = tcpRead; tr.write = tcpWrite;
  tr.close = tcpClose; tr.alive = tcpAlive;
  s->ssh.setup(tr, sshRng, nullptr);

  for (int i = 0; i < 5; i++) {
    CBox b(CFG_X, CFG_Y0 + i * (CFG_H + CFG_GAP), CFG_W, CFG_H);
    s->fields[i] = new Button(b, "", [s, i]() { rmActivate(s, i); }, (uint8_t)i, true,
                              TF_SMALL, Button::ALIGN_LEFT, Button::STYLE_LINE);
  }
  s->connectBtn = new Button(CBox(CFG_X, CFG_BTN_Y, CFG_W, CFG_BTN_H), "连接",
             [s]() { rmStart(s); }, 5, false, TF_BODY,
             Button::ALIGN_CENTER, Button::STYLE_BOX);
  rmUpdateFields(s);

  // ADB 列表：首项配对/连接 + 最多 5 条设备记录
  s->adbListBtns[0] = new Button(CBox(CFG_X, ADB_LIST_Y0, CFG_W, ADB_LIST_RH - 1),
      "配对 / 连接设备", [s]() { adbOpenPair(s); },
      0, true, TF_SMALL, Button::ALIGN_LEFT, Button::STYLE_BOX);
  for (int i = 0; i < ADB_LIST_MAX; i++) {
    s->adbListBtns[i + 1] = new Button(
        CBox(CFG_X, ADB_LIST_Y0 + (i + 1) * ADB_LIST_RH, CFG_W, ADB_LIST_RH - 1),
        "", [s, i]() {
          if (!parseHostPort(s->adbDevs[i], s->adbHost, s->adbPort, 5555)) return;
          s->adbActIdx = -1;
          s->adbNotice = "";
          adbSyncActBtns(s);
          s->phase = PH_ADB_ACTIONS;
        }, (uint8_t)(i + 1), true, TF_SMALL, Button::ALIGN_LEFT, Button::STYLE_LINE);
  }

  // ADB 配对/连接页
  for (int i = 0; i < 3; i++) {
    s->adbPairFields[i] = new Button(
        CBox(CFG_X, CFG_Y0 + i * (CFG_H + CFG_GAP), CFG_W, CFG_H),
        "", [s, i]() { adbPairEdit(s, i); }, (uint8_t)i,
        true, TF_SMALL, Button::ALIGN_LEFT, Button::STYLE_LINE);
    s->adbPairPanel.add(s->adbPairFields[i]);
  }
  s->adbPairOk = new Button(CBox(CFG_X, 126, CFG_W, 26), "连接 / 配对",
      [s]() { adbPairSubmit(s); }, 3, false, TF_BODY,
      Button::ALIGN_CENTER, Button::STYLE_BOX);
  s->adbPairPanel.add(s->adbPairOk);
  s->adbPairPanel.focus(0);
  adbSyncPairBtns(s);

  // ADB 操作列表
  for (int i = 0; i < ADB_ACT_N; i++) {
    s->adbActBtns[i] = new Button(
        CBox(CFG_X, ADB_ACT_Y0 + i * ADB_ACT_RH, CFG_W, ADB_ACT_RH - 1),
        "", [s, i]() { adbActRun(s, i); }, (uint8_t)i,
        false, TF_SMALL, Button::ALIGN_LEFT, Button::STYLE_LINE);
    s->adbActPanel.add(s->adbActBtns[i]);
  }
  s->adbActPanel.focus(0);
  adbSyncActBtns(s);

  // ADB push 页
  s->adbPushPick = new Button(CBox(CFG_X, 44, CFG_W, 24), "选择 SD 文件",
      [s]() { adbPushPickFile(s); }, 0, true, TF_SMALL,
      Button::ALIGN_LEFT, Button::STYLE_BOX);
  s->adbPushRemoteBtn = new Button(CBox(CFG_X, 72, CFG_W, 22), "设备路径",
      [s]() {
        s->editField = 7;
        s->kb.open("设备路径", s->adbPushRemote.c_str(), 120, false);
      }, 1, true, TF_SMALL, Button::ALIGN_LEFT, Button::STYLE_LINE);
  s->adbPushGo = new Button(CBox(CFG_X, 104, CFG_W, 26), "开始推送",
      [s]() { adbRunAction(s, AS_PUSH); }, 2, false, TF_BODY,
      Button::ALIGN_CENTER, Button::STYLE_BOX);
  s->adbPushPanel.add(s->adbPushPick);
  s->adbPushPanel.add(s->adbPushRemoteBtn);
  s->adbPushPanel.add(s->adbPushGo);
  s->adbPushPanel.focus(0);
  adbSyncPushBtns(s);

  adbLoadDevs(s);
  adbRefreshListBtns(s);
  if (s->mode == RM_ADB) s->phase = PH_ADB_LIST;

  s->panel.focus(0);
  rmSyncLabels(s);

  if (s->keyPath.length() > 0) {
    KeyHolder tmpHolder;
    if (rmLoadKeyHolder(s->keyPath, tmpHolder)) {
      s->key.key = tmpHolder.key;
      s->key.alg = tmpHolder.alg;
      s->key.pubBlob = tmpHolder.pubBlob;
      tmpHolder.clear();
    } else {
      s->key.clear();
      s->authNotice = "私钥不可用，点此处理";
    }
  }
  rmSyncLabels(s);
  return s;
}

static void rmDestroy(void* p) {
  RemoteState* s = (RemoteState*)p;
  if (s->mode == RM_SSH) s->ssh.disconnect(); else s->stream.disconnect();
  for (int i = 0; i < 5; i++) delete s->fields[i];
  delete s->connectBtn;
  for (int i = 0; i < 6; i++) delete s->adbListBtns[i];
  for (int i = 0; i < 3; i++) delete s->adbPairFields[i];
  delete s->adbPairOk;
  for (int i = 0; i < ADB_ACT_N; i++) delete s->adbActBtns[i];
  delete s->adbPushPick;
  delete s->adbPushRemoteBtn;
  delete s->adbPushGo;
  delete s;
}

const App remoteApp = {
  "remote", rmCreate, rmDestroy, nullptr, nullptr,
  rmDraw, rmEvent, 200, nullptr, rmOnResult
};
