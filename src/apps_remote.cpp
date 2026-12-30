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
#include <Preferences.h>
#include <WiFi.h>
#include <stdio.h>
#include <string.h>
#include <vector>

// ============================== 远程（SSH / ADB / NC） ==============================
// SSH：自研极简 SSH-2（curve25519-sha256 + aes128-ctr + hmac-sha2-256），
//      支持密码与 SD 卡私钥（Ed25519 / RSA，经文件管理 Activity 选择）。
// ADB：WiFi ADB 5555，host:version -> host:transport-any -> shell:。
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
enum RmPhase : uint8_t { PH_CFG, PH_CONNECTING, PH_TERM, PH_ENDED, PH_ERR };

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
};

static const int CFG_X = 5, CFG_W = 190, CFG_H = 22, CFG_GAP = 3, CFG_Y0 = 44;
static const int CFG_BTN_Y = 172, CFG_BTN_H = 26;
COMPONENT_ASSERT_TOUCHABLE(CFG_W, CFG_H);
COMPONENT_ASSERT_TOUCHABLE(CFG_W, CFG_BTN_H);

static const int TERM_ROWS = 12;
static const int TERM_Y = 29, TERM_LH = 14;

static void remoteTermFeed(void* ctx, const uint8_t* data, size_t len) {
  ((RemoteState*)ctx)->term.feed(data, len);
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
  p.end();
  if (s->port == 0) s->port = 22;
}

static void rmSave(RemoteState* s) {
  Preferences p;
  if (!p.begin("remote", false)) return;
  p.putUChar("mode", (uint8_t)s->mode);
  p.putString("host", s->host);
  p.putString("user", s->user);
  p.putString("pass", s->pass);
  p.putString("key", s->keyPath);
  p.putUShort("port", s->port);
  p.end();
}

static uint16_t modeDefaultPort(RemoteMode m) {
  return m == RM_SSH ? 22 : (m == RM_ADB ? 5555 : 23);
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
  // 连接按钮必须加入 panel 才会被绘制与命中（否则只创建了对象却看不见）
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
    s->fields[3]->setLabel(String("密码: ") + (s->pass.length() ? String("********") : String("未设置")));
    s->fields[4]->setLabel(String("密钥: ") + (s->keyPath.length()
                            ? s->keyPath.substring(s->keyPath.lastIndexOf('/') + 1)
                            : String("无（点此选择 SD 私钥）")));
  } else {
    s->fields[0]->setLabel(String("主机: ") + (s->host.length() ? s->host : String("未设置")));
    s->fields[1]->setLabel(String("端口: ") + pb);
    s->fields[2]->setLabel("");
    s->fields[3]->setLabel("");
    s->fields[4]->setLabel("");
  }
}

// ------------------------- 连接 -------------------------
static void rmStart(RemoteState* s) {
  if (s->host.length() == 0) { s->err = "请先填写主机地址"; s->phase = PH_ERR; return; }
  if (s->mode == RM_SSH && s->user.length() == 0) { s->err = "请先填写用户名"; s->phase = PH_ERR; return; }
  if (!netConnected()) { s->err = "未连接 WiFi"; s->phase = PH_ERR; return; }
  s->err = "";
  s->phase = PH_CONNECTING;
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
        g_selectSshKeyMode = true;
        g_selectedSshKeyPath = "";
        mgr.push(&filesApp);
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

static void rmDraw(void* p, Canvas& c) {
  RemoteState* s = (RemoteState*)p;
  c.fillScreen(0);
  if (s->kb.isOpen()) { s->kb.draw(c); return; }

  if (s->phase == PH_TERM || s->phase == PH_ENDED) { drawTerm(s, c); return; }

  if (s->phase == PH_CONNECTING) {
    txtCenter(c, SCR_W / 2, 90, "连接中...", TF_BODY);
    txtCenter(c, SCR_W / 2, 118, txtEllipsize(c, s->host, 184, TF_SMALL).c_str(), TF_SMALL);
    return;
  }
  if (s->phase == PH_ERR) {
    txtCenter(c, SCR_W / 2, 60, "无法连接", TF_MID);
    std::vector<String> lines;
    txtWrap(c, s->err, 180, TF_SMALL, lines);
    int y = 96;
    for (size_t i = 0; i < lines.size() && i < 5; i++) { txtCenter(c, SCR_W / 2, y, lines[i].c_str(), TF_SMALL); y += 15; }
    return;
  }

  // 配置页：模式标签（SSH / ADB / NC）
  const char* modes[3] = {"SSH", "ADB", "NC"};
  for (int i = 0; i < 3; i++) {
    int x = 6 + i * 64;
    if (i == (int)s->mode) {
      c.fillRect(x, 35, 58, 2, 1);
      txtCenter(c, x + 29, 30, modes[i], TF_SMALL);
    } else txtCenter(c, x + 29, 30, modes[i], TF_SMALL);
  }
  c.drawLine(0, 40, SCR_W - 1, 40, 1);
  s->panel.draw(c);
}

// ------------------------- 事件 -------------------------
static void rmOpenInput(RemoteState* s) {
  s->editField = 5;
  s->kb.open("命令", "", 120, false);
}

static bool rmEvent(void* p, const Event& e) {
  RemoteState* s = (RemoteState*)p;

  // 仅当文件管理给出明确选择结果时同步（避免正常进入就清掉 NVS 中已保存的密钥路径）
  if (g_sshKeyResultValid && !g_selectSshKeyMode) {
    g_sshKeyResultValid = false;
    s->keyPath = g_selectedSshKeyPath;
    s->key.clear();
    if (s->keyPath.length() && sshKeyLoadFile(s->keyPath, s->key.key)) {
      if (!sshKeyPublic(s->key.key, s->key.alg, s->key.pubBlob)) {
        s->key.clear();
        s->err = "私钥格式/加密不支持";
      }
    }
    rmSave(s);
    rmSyncLabels(s);
  }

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
      } else s->kb.close();
      return true;
    }
    if (r < 0) { s->kb.close(); return true; }
    return r != 0;
  }

  if (e.type == Event::TICK) {
    if (s->phase == PH_CONNECTING) {
      uint32_t t0 = millis();
      bool ok = false;
      if (s->mode == RM_SSH) {
        if (s->keyPath.length() && s->key.key.type != SshKey::NONE) {
          ssh::KeyAuth ka{keyPubCb, keySignCb, &s->key};
          ok = s->ssh.connectWithKey(s->host.c_str(), s->port, s->user.c_str(), ka, 12000);
        } else {
          ok = s->ssh.connect(s->host.c_str(), s->port, s->user.c_str(), s->pass.c_str(), 12000);
        }
        Serial.printf("[remote] ssh ok=%d %lums err=%s fp=%s\n", (int)ok,
                      (unsigned long)(millis() - t0), s->ssh.error().c_str(),
                      s->ssh.hostKeyFingerprint().c_str());
        if (!ok) s->err = String(s->ssh.error().c_str());
      } else {
        RemoteKind rk = (s->mode == RM_ADB) ? RK_ADB : RK_NC;
        s->stream.setOutput(s, remoteTermFeed);
        ok = s->stream.connect(rk, s->host.c_str(), s->port, 8000);
        Serial.printf("[remote] %s ok=%d %lums err=%s\n",
                      rk == RK_ADB ? "adb" : "nc", (int)ok,
                      (unsigned long)(millis() - t0), s->stream.error().c_str());
        if (!ok) s->err = s->stream.error();
      }
      if (ok) {
        s->term.reset();
        s->phase = PH_TERM;
        s->scroll = 0;
        s->lastRx = 0;
        s->lastKa = millis();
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
    if (e.type == Event::BACK) { s->phase = PH_CFG; return true; }
    return false;
  }
  if (s->phase == PH_ERR) {
    if (e.type == Event::TAP || e.type == Event::BACK || e.type == Event::CONFIRM) {
      s->phase = PH_CFG; s->err = ""; return true;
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
      s->phase = PH_CFG; s->err = ""; return true;
    }
    return false;
  }
  if (s->phase == PH_ENDED) {
    if (e.type == Event::TAP || e.type == Event::BACK || e.type == Event::CONFIRM) {
      if (s->mode == RM_SSH) s->ssh.disconnect(); else s->stream.disconnect();
      s->phase = PH_CFG; s->err = ""; return true;
    }
    return false;
  }
  return false;
}

// ------------------------- 生命周期 -------------------------
// 隐藏字段用无效尺寸的 Box，ComponentPanel 会自动拒绝（不改变可见字段布局）
static const CBox kHiddenBox(-100, -100, 1, 1);

static void* rmCreate() {
  RemoteState* s = new RemoteState();
  rmLoad(s);
  g_sshKeyResultValid = false;
  g_selectedSshKeyPath = s->keyPath;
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
  rmUpdateFields(s);   // 内部把 connectBtn 一并加入 panel，保证绘制与命中

  s->panel.focus(0);
  rmSyncLabels(s);

  if (s->keyPath.length() && sshKeyLoadFile(s->keyPath, s->key.key)) {
    sshKeyPublic(s->key.key, s->key.alg, s->key.pubBlob);
  }
  return s;
}

static void rmDestroy(void* p) {
  RemoteState* s = (RemoteState*)p;
  if (s->mode == RM_SSH) s->ssh.disconnect(); else s->stream.disconnect();
  for (int i = 0; i < 5; i++) delete s->fields[i];
  delete s->connectBtn;
  delete s;
}

const App remoteApp = {
  "remote", rmCreate, rmDestroy, nullptr, nullptr,
  rmDraw, rmEvent, 200
};
