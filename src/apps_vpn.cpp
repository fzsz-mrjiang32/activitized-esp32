#include "apps.h"
#include "ui.h"
#include "config.h"
#include "net.h"
#include "store.h"
#include "keyboard.h"
#include "component.h"
#include "vless.h"
#include <WiFi.h>
#include <stdio.h>
#include <string.h>

// ============================== VPN（VLESS 443:ws） ==============================
// 从 SD 卡 /.act.data/v2ray.txt 读取 v2rayN 导出的节点文件（vless:// 分享码
// 或 v2rayN JSON 配置），开启后在本机 1080 端口提供 HTTP/CONNECT 代理，
// 将流量经 VLESS over WebSocket(TLS 443) 隧道转发。
// 说明：ESP32 Arduino 无内核 TUN 设备，"全局代理"通过本机 1080 端口提供，
//       局域网设备可将 HTTP/HTTPS 代理指向 <本机IP>:1080。

static const char* kNodesFile = "/.act.data/v2ray.txt";
static const char* kStateFile = "/.act.data/vpn_state.txt";

static VlessNode g_nodes[8];
static int g_nodeCount = 0;
static int g_selNode = 0;
static bool g_vpnOn = false;
static String g_testResult = "";

static void vpnLoadNodes() {
  String txt;
  g_nodeCount = 0;
  if (!sdReadText(kNodesFile, txt, 24000)) return;
  g_nodeCount = vlessParse(txt, g_nodes, 8);
  if (g_selNode >= g_nodeCount) g_selNode = 0;
}

static void vpnSaveState() {
  String txt = String(g_vpnOn ? "1" : "0") + "\n" + String(g_selNode) + "\n";
  sdWriteText(kStateFile, txt);
}

static void vpnLoadState() {
  String txt;
  if (!sdReadText(kStateFile, txt)) return;
  int nl = txt.indexOf('\n');
  if (nl < 0) return;
  g_vpnOn = txt.substring(0, nl).toInt() != 0;
  g_selNode = constrain(txt.substring(nl + 1).toInt(), 0, 7);
}

// ------------------------- 本地 HTTP 代理（非阻塞轮询） -------------------------
struct VpnProxy {
  WiFiServer server{1080};
  WiFiClient client;
  VlessClient vless;
  uint8_t phase = 0;    // 0=idle, 1=read request, 2=tunnel
  String req;
  uint32_t t0 = 0;
  bool started = false;
  bool isConnect = false;
  String pendingOut;

  void start() {
    if (started) return;
    server.begin(1080);
    server.setNoDelay(true);
    started = true;
  }
  void stop() {
    client.stop();
    vless.close();
    server.stop();
    started = false;
    phase = 0;
    req = "";
  }
  void closeConn() {
    client.stop();
    vless.close();
    phase = 0;
    req = "";
    pendingOut = "";
  }
  void poll();
};
static VpnProxy s_proxy;

static bool parseTarget(const String& hp, String& host, uint16_t& port, uint16_t defPort) {
  if (!hp.length()) return false;
  if (hp[0] == '[') {   // IPv6 [::1]:443
    int rb = hp.indexOf(']');
    if (rb < 0) return false;
    host = hp.substring(1, rb);
    if (rb + 1 < hp.length() && hp[rb + 1] == ':') {
      long p = hp.substring(rb + 2).toInt();
      if (p < 1 || p > 65535) return false;
      port = (uint16_t)p;
    } else port = defPort;
    return true;
  }
  int colon = hp.lastIndexOf(':');
  if (colon >= 0) {
    host = hp.substring(0, colon);
    long p = hp.substring(colon + 1).toInt();
    if (p < 1 || p > 65535) return false;
    port = (uint16_t)p;
  } else {
    host = hp;
    port = defPort;
  }
  return host.length() > 0;
}

void VpnProxy::poll() {
  if (!started || !netConnected()) return;
  uint32_t tickStart = millis();
  if (phase == 0) {
    WiFiClient c = server.accept();
    if (c) {
      client = c;
      client.setNoDelay(true);
      phase = 1;
      req = "";
      t0 = millis();
    }
    return;
  }
  if (phase == 1) {
    while (req.length() < 2048 && (int32_t)(millis() - t0) < 1500) {
      int av = client.available();
      if (av <= 0) break;
      int ch = client.read();
      if (ch < 0) { closeConn(); return; }
      req += (char)ch;
      if (req.endsWith("\r\n\r\n")) break;
    }
    if (!req.endsWith("\r\n\r\n")) {
      if ((int32_t)(millis() - t0) >= 1500) closeConn();
      return;
    }
    int firstEnd = req.indexOf("\r\n");
    String line = req.substring(0, firstEnd);
    int sp = line.indexOf(' ');
    int sp2 = sp >= 0 ? line.indexOf(' ', sp + 1) : -1;
    if (sp < 0 || sp2 < 0) { client.print("HTTP/1.1 400 Bad Request\r\n\r\n"); closeConn(); return; }

    String targetHost;
    uint16_t targetPort = 80;
    isConnect = line.startsWith("CONNECT ");
    if (isConnect) {
      if (!parseTarget(line.substring(sp + 1, sp2), targetHost, targetPort, 443)) {
        client.print("HTTP/1.1 400 Bad Request\r\n\r\n"); closeConn(); return;
      }
    } else {
      String url = line.substring(sp + 1, sp2);
      if (!url.startsWith("http://")) {
        client.print("HTTP/1.1 400 Bad Request\r\n\r\n"); closeConn(); return;
      }
      String rest = url.substring(7);
      int slash = rest.indexOf('/');
      String hp = slash >= 0 ? rest.substring(0, slash) : rest;
      String path = slash >= 0 ? rest.substring(slash) : "/";
      if (!parseTarget(hp, targetHost, targetPort, 80)) {
        client.print("HTTP/1.1 400 Bad Request\r\n\r\n"); closeConn(); return;
      }
      String rewritten = line.substring(0, sp + 1) + path +
                         line.substring(sp2) + req.substring(firstEnd + 2);
      pendingOut = rewritten;
    }
    if (g_selNode < 0 || g_selNode >= g_nodeCount) {
      client.print("HTTP/1.1 503 No Node\r\n\r\n"); closeConn(); return;
    }
    if (!vless.dial(g_nodes[g_selNode], targetHost.c_str(), targetPort, 4000)) {
      client.print("HTTP/1.1 502 Bad Gateway\r\n\r\n"); closeConn(); return;
    }
    if (isConnect) {
      client.print("HTTP/1.1 200 Connection Established\r\n\r\n");
    } else {
      if (!vless.write((const uint8_t*)pendingOut.c_str(), pendingOut.length())) {
        closeConn(); return;
      }
    }
    phase = 2;
    return;
  }
  // phase == 2：双向转发
  uint8_t buf[1024];
  int av = client.available();
  if (av > 0) {
    size_t want = av > (int)sizeof(buf) ? sizeof(buf) : (size_t)av;
    int n = client.read(buf, want);
    if (n > 0 && !vless.write(buf, (size_t)n)) { closeConn(); return; }
  }
  int n = vless.read(buf, sizeof(buf), 15);
  if (n < 0) { closeConn(); return; }
  if (n > 0) {
    if (client.write(buf, (size_t)n) != (size_t)n) { closeConn(); return; }
  }
  if (!client.connected() || !vless.connected()) { closeConn(); return; }
  if ((int32_t)(millis() - tickStart) > 10) return;
}

void vpnProxyPoll() { s_proxy.poll(); }

static void vpnApplyOn(bool on) {
  g_vpnOn = on;
  if (on) {
    if (g_nodeCount == 0) vpnLoadNodes();
    if (g_nodeCount > 0) s_proxy.start();
    else g_vpnOn = false;
  } else {
    s_proxy.stop();
  }
  vpnSaveState();
}

// ------------------------- UI -------------------------
enum VpnPhase : uint8_t { VP_LIST, VP_DETAIL, VP_TEST };

struct VpnState {
  VpnPhase phase = VP_LIST;
  int detailIdx = 0;
  Button* toggleBtn = nullptr;
  Button* nodeBtns[5] = {nullptr};
  ComponentPanel listPanel;
  Button* detailBtns[3] = {nullptr};
  ComponentPanel detailPanel;
};

static const int VP_X = 5, VP_W = 190, VP_Y0 = 44, VP_RH = 24;
COMPONENT_ASSERT_TOUCHABLE(VP_W, VP_RH);

static void vpnRefreshList(VpnState* s) {
  s->listPanel.clear();
  s->toggleBtn->setLabel(g_vpnOn ? "全局代理: 开" : "全局代理: 关");
  s->listPanel.add(s->toggleBtn);
  for (int i = 0; i < 5; i++) {
    Button* b = s->nodeBtns[i];
    if (i < g_nodeCount) {
      b->setBox(CBox(VP_X, VP_Y0 + (i + 1) * VP_RH, VP_W, VP_RH - 1));
      String label = (i == g_selNode ? "* " : "  ") + g_nodes[i].name;
      b->setLabel(label);
      s->listPanel.add(b);
    } else {
      b->setBox(CBox(-100, -100, 1, 1));
      b->setLabel("");
    }
  }
  s->listPanel.focus(0);
}

static void vpnDraw(void* p, Canvas& c) {
  VpnState* s = (VpnState*)p;
  c.fillScreen(0);
  if (s->phase == VP_LIST) {
    s->listPanel.draw(c);
    String hint = g_nodeCount
        ? String("点按开关 · 代理端口 1080")
        : String("卡内无节点 /.act.data/v2ray.txt");
    txtCenter(c, SCR_W / 2, 190, hint.c_str(), TF_SMALL);
  } else if (s->phase == VP_DETAIL) {
    const VlessNode& n = g_nodes[s->detailIdx];
    txtDraw(c, 6, 27, txtEllipsize(c, n.name, 186, TF_SMALL).c_str(), TF_SMALL);
    c.drawLine(0, 30, SCR_W - 1, 30, 1);
    txtDraw(c, 6, 44, txtEllipsize(c, String("地址: ") + n.host, 188, TF_SMALL).c_str(), TF_SMALL);
    String portLine = String("端口: ") + String(n.port) + (n.tls ? "  TLS" : "  明文");
    txtDraw(c, 6, 60, portLine.c_str(), TF_SMALL);
    txtDraw(c, 6, 76, txtEllipsize(c, String("路径: ") + n.path, 188, TF_SMALL).c_str(), TF_SMALL);
    txtDraw(c, 6, 92, txtEllipsize(c, String("UUID: ") + n.uuid.substring(0, 8), 188, TF_SMALL).c_str(), TF_SMALL);
    s->detailPanel.draw(c);
  } else {
    txtCenter(c, SCR_W / 2, 60, "VLESS 连接测试", TF_MID);
    std::vector<String> lines;
    txtWrap(c, g_testResult, 180, TF_SMALL, lines);
    int y = 96;
    for (size_t i = 0; i < lines.size() && i < 6; i++) {
      txtCenter(c, SCR_W / 2, y, lines[i].c_str(), TF_SMALL);
      y += 15;
    }
    txtCenter(c, SCR_W / 2, 190, "点按返回", TF_SMALL);
  }
}

static void vpnTestNode(int idx) {
  if (idx < 0 || idx >= g_nodeCount) return;
  VlessClient vc;
  bool ok = vc.dial(g_nodes[idx], "www.googleapis.com", 443, 6000);
  g_testResult = ok ? "握手成功：节点可达" : String("失败：") + vc.error();
  vc.close();
}

static bool vpnEvent(void* p, const Event& e) {
  VpnState* s = (VpnState*)p;
  if (s->phase == VP_LIST) {
    if (e.type == Event::BACK) return false;
    return s->listPanel.handle(e);
  }
  if (s->phase == VP_DETAIL) {
    if (e.type == Event::BACK) { s->phase = VP_LIST; return true; }
    return s->detailPanel.handle(e);
  }
  if (e.type == Event::TAP || e.type == Event::BACK || e.type == Event::CONFIRM) {
    s->phase = VP_LIST;
    return true;
  }
  return false;
}

static void* vpnCreate() {
  VpnState* s = new VpnState();
  vpnLoadNodes();
  vpnLoadState();
  if (g_vpnOn && g_nodeCount > 0) s_proxy.start();

  s->toggleBtn = new Button(CBox(VP_X, VP_Y0, VP_W, VP_RH - 1), "全局代理",
      [s]() {
        vpnApplyOn(!g_vpnOn);
        vpnRefreshList(s);
      }, 0, false, TF_BODY, Button::ALIGN_LEFT, Button::STYLE_BOX);
  for (int i = 0; i < 5; i++) {
    s->nodeBtns[i] = new Button(CBox(VP_X, VP_Y0 + (i + 1) * VP_RH, VP_W, VP_RH - 1),
        "", [s, i]() {
          s->detailIdx = i;
          s->phase = VP_DETAIL;
        }, (uint8_t)(i + 1), true, TF_SMALL, Button::ALIGN_LEFT, Button::STYLE_LINE);
  }
  vpnRefreshList(s);

  static const char* kLabels[3] = {"测试连接", "设为当前节点", "重载卡内节点"};
  for (int i = 0; i < 3; i++) {
    s->detailBtns[i] = new Button(
        CBox(VP_X, 116 + i * 26, VP_W, 24), kLabels[i],
        [s, i]() {
          if (i == 0) {
            vpnTestNode(s->detailIdx);
            s->phase = VP_TEST;
          } else if (i == 1) {
            g_selNode = s->detailIdx;
            vpnSaveState();
            if (g_vpnOn) { s_proxy.stop(); s_proxy.start(); }
            s->phase = VP_LIST;
            vpnRefreshList(s);
          } else {
            vpnLoadNodes();
            s->detailIdx = constrain(s->detailIdx, 0, g_nodeCount > 0 ? g_nodeCount - 1 : 0);
            s->phase = VP_LIST;
            vpnRefreshList(s);
          }
        }, (uint8_t)i, false, TF_BODY, Button::ALIGN_LEFT, Button::STYLE_BOX);
    s->detailPanel.add(s->detailBtns[i]);
  }
  s->detailPanel.focus(0);
  return s;
}

static void vpnDestroy(void* p) {
  VpnState* s = (VpnState*)p;
  delete s->toggleBtn;
  for (int i = 0; i < 5; i++) delete s->nodeBtns[i];
  for (int i = 0; i < 3; i++) delete s->detailBtns[i];
  delete s;
}

const App vpnApp = {
  "vpn", vpnCreate, vpnDestroy, nullptr, nullptr,
  vpnDraw, vpnEvent, 0
};
