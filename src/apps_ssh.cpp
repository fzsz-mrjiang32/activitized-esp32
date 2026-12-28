#include "apps.h"
#include "ui.h"
#include "config.h"
#include "net.h"
#include "keyboard.h"
#include "component.h"
#include "ssh_client.h"
#include <Preferences.h>
#include <WiFi.h>
#include <stdio.h>
#include <string.h>
#include <vector>

// ============================== SSH 客户端 ==============================
// 自研极简 SSH-2 客户端（src/ssh_crypto.cpp / ssh_client.cpp / ssh_term.cpp）：
//   curve25519-sha256 密钥交换、ssh-ed25519/rsa 主机密钥（显示指纹不校验签名）、
//   aes128-ctr + hmac-sha2-256、密码认证、pty(28x12) + shell。
// 配置页：声明式 Button 数组 + ComponentPanel（BOOT 上一个 / PWR 下一个 / 双击编辑或连接）。
// 终端页：点屏或 PWR 双击呼出软键盘输入命令并发送；BOOT/PWR 上下翻历史；
//         BOOT 长按发送 Ctrl-C；BOOT 双击断开并返回配置页。
// 主机密钥指纹打印到串口（[ssh] fp=...），不做持久化校验（与 setInsecure 同级的便利性取舍）。

// ------------------------- WiFiClient 传输层 -------------------------
static WiFiClient s_sock;
static bool sshTcpOpen(void* ctx, const char* host, uint16_t port, int timeoutMs) {
  WiFiClient* c = (WiFiClient*)ctx;
  c->stop();
  return c->connect(host, port, timeoutMs) != 0;
}

static int sshTcpRead(void* ctx, uint8_t* buf, size_t len, int timeoutMs) {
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

static bool sshTcpWrite(void* ctx, const uint8_t* buf, size_t len) {
  WiFiClient* c = (WiFiClient*)ctx;
  size_t off = 0;
  uint32_t t0 = millis();
  while (off < len) {
    size_t n = c->write(buf + off, len - off);
    if (n > 0) {
      off += n;
      continue;
    }
    if (!c->connected()) return false;
    if ((int32_t)(millis() - t0) > 6000) return false;
    delay(1);
  }
  return true;
}

static void sshTcpClose(void* ctx) { ((WiFiClient*)ctx)->stop(); }
static bool sshTcpAlive(void* ctx) { return ((WiFiClient*)ctx)->connected(); }
static void sshRng(void*, uint8_t* out, size_t n) {
  // 用 esp_random() 填充（与音乐随机播放同源，硬件 RNG）
  size_t i = 0;
  while (i < n) {
    uint32_t r = esp_random();
    for (int k = 0; k < 4 && i < n; k++, i++) out[i] = (uint8_t)(r >> (k * 8));
  }
}

// ------------------------- 状态 -------------------------
enum SshPhase : uint8_t { PH_CFG, PH_CONNECTING, PH_TERM, PH_ENDED, PH_ERR };

struct SshState {
  SshPhase phase = PH_CFG;
  String host;
  String user;
  String pass;
  uint16_t port = 22;
  String err;
  SoftKeyboard kb;
  Button* fields[5] = {nullptr};   // 0 服务器 1 端口 2 用户 3 密码 4 连接
  ComponentPanel panel;
  int editField = -1;
  ssh::Client client;
  int scroll = 0;                  // 向上回滚的行数（0 = 跟随底部）
  uint32_t lastRx = 0;
  uint32_t lastKa = 0;
};

// 配置页几何：4 个字段 190x26 + 连接按钮 190x32，均满足 40x20 触控下限
static const int CFG_X = 5, CFG_W = 190, CFG_H = 26, CFG_GAP = 3, CFG_Y0 = 20;
static const int CFG_BTN_Y = 140, CFG_BTN_H = 32;
COMPONENT_ASSERT_TOUCHABLE(CFG_W, CFG_H);
COMPONENT_ASSERT_TOUCHABLE(CFG_W, CFG_BTN_H);

// 终端显示区：11 行 x 14px，baseline 29..169，底部 193 为提示行
static const int TERM_ROWS = 11;
static const int TERM_Y = 29, TERM_LH = 14;

// ------------------------- NVS -------------------------
static void sshLoadCfg(SshState* s) {
  Preferences p;
  if (!p.begin("ssh", true)) return;
  s->host = p.getString("host", "");
  s->port = p.getUShort("port", 22);
  s->user = p.getString("user", "");
  s->pass = p.getString("pass", "");
  p.end();
  if (s->port == 0) s->port = 22;
}

static void sshSaveCfg(SshState* s) {
  Preferences p;
  if (!p.begin("ssh", false)) return;
  p.putString("host", s->host);
  p.putUShort("port", s->port);
  p.putString("user", s->user);
  p.putString("pass", s->pass);
  p.end();
}

static void sshSyncLabels(SshState* s) {
  char pb[12];
  snprintf(pb, sizeof(pb), "%u", (unsigned)s->port);
  s->fields[0]->setLabel(String("服务器: ") + (s->host.length() ? s->host : String("未设置")));
  s->fields[1]->setLabel(String("端口: ") + pb);
  s->fields[2]->setLabel(String("用户: ") + (s->user.length() ? s->user : String("未设置")));
  s->fields[3]->setLabel(String("密码: ") + (s->pass.length() ? String("********") : String("未设置")));
}

// ------------------------- 配置页逻辑 -------------------------
static void sshStartConnect(SshState* s) {
  if (s->host.length() == 0) {
    s->err = "请先填写服务器地址";
    s->phase = PH_ERR;
    return;
  }
  if (s->user.length() == 0) {
    s->err = "请先填写用户名";
    s->phase = PH_ERR;
    return;
  }
  if (!netConnected()) {
    s->err = "未连接 WiFi，请先到「网络」应用连接";
    s->phase = PH_ERR;
    return;
  }
  s->err = "";
  s->phase = PH_CONNECTING;
}

static void sshApplyField(SshState* s, int field, String v) {
  v.trim();
  switch (field) {
    case 0: {
      v.replace("ssh://", "");
      int slash = v.indexOf('/');
      if (slash >= 0) v = v.substring(0, slash);
      if (v.length()) s->host = v;
      break;
    }
    case 1: {
      long p = v.toInt();
      if (p >= 1 && p <= 65535) s->port = (uint16_t)p;
      break;
    }
    case 2:
      if (v.length()) s->user = v;
      break;
    case 3:
      s->pass = v;
      break;
  }
  sshSaveCfg(s);
  sshSyncLabels(s);
}

static void sshActivate(SshState* s, int idx) {
  s->editField = idx;
  switch (idx) {
    case 0: s->kb.open("SSH 服务器", s->host.c_str(), 63, false); break;
    case 1: {
      char pb[12];
      snprintf(pb, sizeof(pb), "%u", (unsigned)s->port);
      s->kb.open("SSH 端口", pb, 5, false);
      break;
    }
    case 2: s->kb.open("SSH 用户名", s->user.c_str(), 31, false); break;
    case 3: s->kb.open("SSH 密码", s->pass.c_str(), 47, true); break;
    case 4:
      s->editField = -1;
      sshStartConnect(s);
      break;
  }
}

// ------------------------- 绘制 -------------------------
static void sshDrawTerm(SshState* s, Canvas& c) {
  ssh::Terminal& t = s->client.terminal();
  const int total = t.lineCount();
  const int maxScroll = total > TERM_ROWS ? total - TERM_ROWS : 0;
  if (s->scroll > maxScroll) s->scroll = maxScroll;
  if (s->scroll < 0) s->scroll = 0;
  int start = total - TERM_ROWS - s->scroll;
  if (start < 0) start = 0;
  for (int i = 0; i < TERM_ROWS; i++) {
    int idx = start + i;
    if (idx >= total) break;
    std::string ln = t.lineAt(idx);
    txtDraw(c, 3, TERM_Y + i * TERM_LH, ln.c_str(), TF_SMALL);
  }
  if (s->phase == PH_ENDED) {
    String e = String("已断开: ") + s->err;
    e = txtEllipsize(c, e, 190, TF_SMALL);
    txtCenter(c, SCR_W / 2, 193, e.c_str(), TF_SMALL);
  } else if (s->scroll > 0) {
    char b[40];
    snprintf(b, sizeof(b), "历史回滚 %d 行 PWR下翻", s->scroll);
    txtCenter(c, SCR_W / 2, 193, b, TF_SMALL);
  } else {
    txtCenter(c, SCR_W / 2, 193, "点屏输入 长按BOOT中断", TF_SMALL);
  }
}

static void sshDraw(void* p, Canvas& c) {
  SshState* s = (SshState*)p;
  c.fillScreen(0);
  if (s->kb.isOpen()) {
    s->kb.draw(c);
    return;
  }
  if (s->phase == PH_CFG) {
    s->panel.draw(c);
    txtCenter(c, SCR_W / 2, 193, "BOOT上 PWR下 双击编辑/连接", TF_SMALL);
    return;
  }
  if (s->phase == PH_CONNECTING) {
    txtCenter(c, SCR_W / 2, 66, "正在连接 SSH...", TF_BODY);
    char pb[12];
    snprintf(pb, sizeof(pb), ":%u", (unsigned)s->port);
    String target = s->user + "@" + s->host + pb;
    target = txtEllipsize(c, target, 186, TF_SMALL);
    txtCenter(c, SCR_W / 2, 96, target.c_str(), TF_SMALL);
    txtCenter(c, SCR_W / 2, 122, "密钥交换 + 认证 约 2~5 秒", TF_SMALL);
    return;
  }
  if (s->phase == PH_ERR) {
    txtCenter(c, SCR_W / 2, 46, "无法连接", TF_MID);
    std::vector<String> lines;
    txtWrap(c, s->err, 178, TF_SMALL, lines);
    int y = 78;
    for (size_t i = 0; i < lines.size() && i < 4; i++) {
      txtCenter(c, SCR_W / 2, y, lines[i].c_str(), TF_SMALL);
      y += 16;
    }
    txtCenter(c, SCR_W / 2, 164, "点按返回配置", TF_SMALL);
    return;
  }
  if (s->phase == PH_TERM || s->phase == PH_ENDED) {
    sshDrawTerm(s, c);
    return;
  }
}

// ------------------------- 事件 -------------------------
static void sshOpenInput(SshState* s) {
  s->editField = 4;   // 标记本次键盘用于终端命令输入
  s->kb.open("输入命令", "", 120, false);
}

static bool sshEvent(void* p, const Event& e) {
  SshState* s = (SshState*)p;

  // 软键盘优先（输入命令 / 配置字段共用）
  if (s->kb.isOpen()) {
    int r = s->kb.handleEvent(e);
    if (r == 2) {
      if (s->editField == 4) {
        String cmd = String(s->kb.text());
        s->kb.close();
        if (s->client.connected()) {
          s->client.sendLine(cmd.c_str());
          s->scroll = 0;
        }
      } else if (s->phase == PH_CFG) {
        String v = String(s->kb.text());
        int f = s->editField;
        s->kb.close();
        if (f >= 0 && f < 4) sshApplyField(s, f, v);
      } else {
        s->kb.close();
      }
      return true;
    }
    if (r < 0) {
      s->kb.close();
      return true;
    }
    return r != 0;
  }

  // ---------------- 定时任务 ----------------
  if (e.type == Event::TICK) {
    if (s->phase == PH_CONNECTING) {
      Serial.printf("[ssh] connecting %s@%s:%u\n", s->user.c_str(), s->host.c_str(),
                    (unsigned)s->port);
      uint32_t t0 = millis();
      bool ok = s->client.connect(s->host.c_str(), s->port, s->user.c_str(), s->pass.c_str(),
                                  12000);
      Serial.printf("[ssh] connect ok=%d %lums err=%s fp=%s\n", (int)ok,
                    (unsigned long)(millis() - t0), s->client.error().c_str(),
                    s->client.hostKeyFingerprint().c_str());
      if (ok) {
        s->phase = PH_TERM;
        s->scroll = 0;
        s->lastRx = s->client.rxBytes();
        s->lastKa = millis();
      } else {
        s->err = String(s->client.error().c_str());
        if (s->err.length() == 0) s->err = "连接失败";
        s->client.disconnect();
        s->phase = PH_ERR;
      }
      return true;
    }
    if (s->phase == PH_TERM || s->phase == PH_ENDED) {
      s->client.poll();
      if (s->phase == PH_TERM && !s->client.connected()) {
        s->err = String(s->client.error().c_str());
        if (s->err.length() == 0) s->err = "连接已断开";
        s->phase = PH_ENDED;
        return true;
      }
      if (s->phase == PH_TERM) {
        uint32_t now = millis();
        if (now - s->lastKa > 20000) {
          s->lastKa = now;
          s->client.sendKeepAlive();
        }
        if (s->client.rxBytes() != s->lastRx) {
          s->lastRx = s->client.rxBytes();
          s->scroll = 0;
          return !s->kb.isOpen();   // 软键盘打开时不重刷全屏，关键盘后再刷新
        }
      }
      return false;
    }
    return false;
  }

  // ---------------- 配置页：声明式控件面板 ----------------
  if (s->phase == PH_CFG) {
    if (e.type == Event::SWIPE) {
      // 上下滑动在字段间移动焦点
      if (e.dy < 0) s->panel.focusNext();
      else if (e.dy > 0) s->panel.focusPrev();
      else return false;
      return true;
    }
    bool changed = s->panel.handle(e);
    if (changed) sshSyncLabels(s);
    return changed;
  }

  // ---------------- 连接中：可取消 ----------------
  if (s->phase == PH_CONNECTING) {
    if (e.type == Event::BACK) {
      s->phase = PH_CFG;
      return true;
    }
    return false;
  }

  // ---------------- 错误提示页 ----------------
  if (s->phase == PH_ERR) {
    if (e.type == Event::TAP || e.type == Event::BACK || e.type == Event::CONFIRM) {
      s->phase = PH_CFG;
      s->err = "";
      return true;
    }
    return false;
  }

  // ---------------- 终端页 ----------------
  if (s->phase == PH_TERM) {
    if (e.type == Event::TAP) {
      sshOpenInput(s);
      return true;
    }
    if (e.type == Event::CONFIRM) {
      sshOpenInput(s);
      return true;
    }
    if (e.type == Event::KEY_LONG) {
      s->client.sendCtrlC();
      return true;
    }
    if (e.type == Event::KEY || e.type == Event::KEY2) {
      ssh::Terminal& t = s->client.terminal();
      int total = t.lineCount();
      int maxScroll = total > TERM_ROWS ? total - TERM_ROWS : 0;
      int ns = s->scroll + (e.type == Event::KEY ? 6 : -6);
      if (ns < 0) ns = 0;
      if (ns > maxScroll) ns = maxScroll;
      if (ns == s->scroll) return false;
      s->scroll = ns;
      return true;
    }
    if (e.type == Event::SWIPE) {
      ssh::Terminal& t = s->client.terminal();
      int total = t.lineCount();
      int maxScroll = total > TERM_ROWS ? total - TERM_ROWS : 0;
      int ns = s->scroll + (e.dy < 0 ? 6 : -6);
      if (ns < 0) ns = 0;
      if (ns > maxScroll) ns = maxScroll;
      if (ns == s->scroll) return false;
      s->scroll = ns;
      return true;
    }
    if (e.type == Event::BACK) {
      s->client.disconnect();
      s->phase = PH_CFG;
      s->err = "";
      return true;
    }
    return false;
  }

  if (s->phase == PH_ENDED) {
    if (e.type == Event::TAP || e.type == Event::BACK || e.type == Event::CONFIRM) {
      s->client.disconnect();
      s->phase = PH_CFG;
      s->err = "";
      return true;
    }
    return false;
  }
  return false;
}

// ------------------------- 生命周期 -------------------------
static void* sshCreate() {
  SshState* s = new SshState();
  sshLoadCfg(s);
  ssh::Transport tr;
  tr.ctx = &s_sock;
  tr.open = sshTcpOpen;
  tr.read = sshTcpRead;
  tr.write = sshTcpWrite;
  tr.close = sshTcpClose;
  tr.alive = sshTcpAlive;
  s->client.setup(tr, sshRng, nullptr);
  for (int i = 0; i < 4; i++) {
    CBox b(CFG_X, CFG_Y0 + i * (CFG_H + CFG_GAP), CFG_W, CFG_H);
    s->fields[i] = new Button(b, "", [s, i]() { sshActivate(s, i); }, (uint8_t)i, true,
                              TF_SMALL, Button::ALIGN_LEFT);
  }
  s->fields[4] = new Button(CBox(CFG_X, CFG_BTN_Y, CFG_W, CFG_BTN_H), "连接 SSH",
                            [s]() { sshActivate(s, 4); }, 4, false, TF_BODY,
                            Button::ALIGN_CENTER);
  for (int i = 0; i < 5; i++) s->panel.add(s->fields[i]);
  s->panel.focus(0);
  sshSyncLabels(s);
  return s;
}

static void sshDestroy(void* p) {
  SshState* s = (SshState*)p;
  s->client.disconnect();
  for (int i = 0; i < 5; i++) delete s->fields[i];
  delete s;
}

const App sshApp = {
  "ssh", sshCreate, sshDestroy, nullptr, nullptr,
  sshDraw, sshEvent, 80
};
