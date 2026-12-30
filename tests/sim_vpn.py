"""VPN 应用真机交互模拟器（忠实移植 C++ 源码，非静态分析）。

移植对象：
  - src/vless.cpp     : vlessParse / vlessNodeFromUri / parseUuid / queryParam
  - src/component.h   : CBox / uiValidBox / boxesOverlap / Button / ComponentPanel
  - src/apps_vpn.cpp  : VpnState 状态机 / vpnDraw / vpnEvent / 三个回调 / vpnLoadNodes

用法：
  构造 VpnDevice(node_file) -> 反复 device.tap(x, y) 模拟触摸 -> device.draw() 渲染真实字库/图标
  所有绘制调用真实 sim_font / sim_common.Canvas，坐标命中完全按 C++ ComponentPanel::hit 逻辑。
"""
import os
import re
from urllib.parse import unquote
from sim_common import Canvas, load_icons, IC
import sim_font as F

SRC = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "src")
SCR_W = SCR_H = 200
UI_RADIUS = 4
kMinTouchW, kMinTouchH = 40, 20

# ------------------------- vless.cpp 移植 -------------------------
class VlessNode:
    def __init__(self, name="", host="", port=443, path="/", uuid="", sni="", tls=True):
        self.name, self.host, self.port = name, host, port
        self.path, self.uuid, self.sni, self.tls = path, uuid, sni, tls

    def __repr__(self):
        return f"VlessNode({self.name!r}, {self.host}:{self.port}, tls={self.tls})"


def _parse_uuid(hexstr):
    h = hexstr.replace("-", "").replace("{", "").replace("}", "")
    if len(h) < 32:
        return False
    try:
        bytes.fromhex(h[:32])
    except ValueError:
        return False
    return True


def _query_param(query, key):
    for part in query.split("&"):
        if "=" in part:
            k, v = part.split("=", 1)
            if k == key:
                return unquote(v)
    return None


def _node_from_uri(uri):
    if not uri.startswith("vless://"):
        return None
    body = uri[8:]
    n = VlessNode()
    if "#" in body:
        body, frag = body.rsplit("#", 1)
        n.name = unquote(frag)
    query = ""
    if "?" in body:
        body, query = body.split("?", 1)
    if "@" not in body:
        return None
    n.uuid, hp = body.rsplit("@", 1)
    if ":" in hp:
        host, port = hp.rsplit(":", 1)
        n.host = host
        try:
            p = int(port)
            if 1 <= p <= 65535:
                n.port = p
        except ValueError:
            pass
    else:
        n.host = hp
        n.port = 443
    n.path, n.tls = "/", True
    v = _query_param(query, "security")
    if v is not None:
        n.tls = v in ("tls", "reality")
    v = _query_param(query, "path")
    if v:
        n.path = v
    v = _query_param(query, "host")
    if v:
        n.sni = v
    v = _query_param(query, "sni")
    if v:
        n.sni = v
    if not n.name:
        n.name = f"{n.host}:{n.port}"
    if not _parse_uuid(n.uuid):
        return None
    return n


def _json_str(s, key, start=0):
    k = '"' + key + '"'
    p = s.find(k, start)
    if p < 0:
        return ""
    p = s.find(":", p + len(k))
    if p < 0:
        return ""
    p += 1
    while p < len(s) and s[p].isspace():
        p += 1
    if p >= len(s) or s[p] != '"':
        return ""
    p += 1
    out = ""
    while p < len(s) and s[p] != '"':
        if s[p] == "\\" and p + 1 < len(s):
            p += 1
        out += s[p]
        p += 1
    return out


def _json_int(s, key, start=0):
    k = '"' + key + '"'
    p = s.find(k, start)
    if p < 0:
        return 0
    p = s.find(":", p + len(k))
    if p < 0:
        return 0
    p += 1
    m = re.match(r"\s*-?\d+", s[p:])
    return int(m.group(0)) if m else 0


def vless_parse(text, maxn=8):
    """忠实移植 vlessParse：先 vless:// 分享码，失败再 v2rayN JSON outbounds。"""
    nodes = []
    pos = 0
    while pos < len(text) and len(nodes) < maxn:
        p = text.find("vless://", pos)
        if p < 0:
            break
        end = p + 8
        while (end < len(text) and text[end] not in "\r\n \""
               and text.find("vless://", end) != end):
            end += 1
        n = _node_from_uri(text[p:end])
        if n:
            nodes.append(n)
        pos = end
    if nodes:
        return nodes
    pos = 0
    while pos < len(text) and len(nodes) < maxn:
        p = text.find('"vless"', pos)
        if p < 0:
            break
        begin = max(0, p - 160)
        end = min(len(text), p + 700)
        seg = text[begin:end]
        n = VlessNode()
        n.host = _json_str(seg, "address")
        port = _json_int(seg, "port")
        n.uuid = _json_str(seg, "id")
        n.name = _json_str(seg, "remark")
        network = _json_str(seg, "network")
        security = _json_str(seg, "security")
        n.path = _json_str(seg, "path")
        n.sni = _json_str(seg, "host")
        server_name = _json_str(seg, "serverName")
        if not n.name:
            n.name = _json_str(seg, "tag")
        if 1 <= port <= 65535:
            n.port = port
        if not n.path:
            n.path = "/"
        n.tls = security != "none"
        if server_name:
            n.sni = server_name
        if n.host and n.uuid and (not network or network == "ws"):
            if not n.name:
                n.name = f"{n.host}:{n.port}"
            nodes.append(n)
        pos = p + 7
    return nodes


# ------------------------- component.h 移植 -------------------------
def ui_valid_box(x, y, w, h):
    return (w >= kMinTouchW and h >= kMinTouchH and x >= 0 and y >= 0
            and x + w <= SCR_W and y + h <= SCR_H)


def boxes_overlap(a, b):
    return (a[0] < b[0] + b[2] and b[0] < a[0] + a[2]
            and a[1] < b[1] + b[3] and b[1] < a[1] + a[3])


def _round_rect(c, x, y, w, h, r, v=1):
    """复现 GFX drawRoundRect：只画 1px 圆角描边，不填充。"""
    rc = r - 0.5
    for yy in range(y, y + h):
        for xx in range(x, x + w):
            dx = min(xx - x, x + w - 1 - xx)
            dy = min(yy - y, y + h - 1 - yy)
            if dx < r and dy < r:
                d2 = (rc - dx) ** 2 + (rc - dy) ** 2
                if abs(d2 - rc * rc) > 1.3:
                    continue
            else:
                if dx > 0 and dy > 0:
                    continue
            c.set(xx, yy, v)


class Button:
    STYLE_BOX, STYLE_LINE = 0, 1
    ALIGN_LEFT, ALIGN_CENTER = 0, 1

    def __init__(self, box, label, cb, style=STYLE_BOX, font="small",
                 align=ALIGN_LEFT, arrow=False):
        self.box = box
        self.label = label
        self.cb = cb
        self.style = style
        self.font = font
        self.align = align
        self.arrow = arrow

    @property
    def valid(self):
        return ui_valid_box(*self.box)

    def contains(self, x, y):
        bx, by, bw, bh = self.box
        return bx <= x < bx + bw and by <= y < by + bh

    def draw(self, c, focused):
        if not self.valid:
            return
        x, y, w, h = self.box
        if self.style == self.STYLE_LINE:
            c.line_h(x, x + w - 1, y + h - 1, 1)
            if focused:
                c.rect(x, y + 3, 3, h - 7, 1)
        else:
            _round_rect(c, x, y, w, h, UI_RADIUS, 1)
            if focused:
                c.rect(x + 2, y + 5, 3, h - 10, 1)
        text_left = x + (7 if self.style == self.STYLE_LINE else 9)
        text_right = x + w - (18 if self.arrow else 5)
        line_h = {"small": 13, "body": 17, "mid": 17, "large": 26, "huge": 43}[self.font]
        baseline = y + (h + line_h) // 2 - 2
        if self.align == self.ALIGN_CENTER:
            t = F.ellipsize(c, self.label, w - 10, self.font)
            F.draw_center(c, x + w // 2, baseline, t, self.font)
        else:
            t = F.ellipsize(c, self.label, text_right - text_left, self.font)
            F.draw_text(c, text_left, baseline, t, self.font)
        if self.arrow:
            ax, ay = x + w - 12, y + h // 2
            # 复现 C++ drawLine(ax-2,ay-4,ax+2,ay) 与 drawLine(ax+2,ay,ax-2,ay+4)
            for k in range(5):
                c.set(ax - 2 + k, ay - 4 + k, 1)
                c.set(ax + 2 - k, ay + k, 1)


class ComponentPanel:
    def __init__(self):
        self.items = []
        self.focus = -1
        self.rejects = []

    def clear(self):
        self.items = []
        self.focus = -1

    def add(self, item):
        if not item or not item.valid:
            return False
        for it in self.items:
            if boxes_overlap(item.box, it.box):
                self.rejects.append(("overlap", item.label, item.box))
                return False
        self.items.append(item)
        if self.focus < 0:
            self.focus = 0
        return True

    def hit(self, x, y):
        for i, it in enumerate(self.items):
            if it.valid and it.contains(x, y):
                return i
        return -1

    def handle_tap(self, x, y):
        i = self.hit(x, y)
        if i < 0:
            return False
        self.focus = i
        it = self.items[i]
        if it.cb:
            it.cb()
            return True
        return True

    def draw(self, c):
        for i, it in enumerate(self.items):
            if it.valid:
                it.draw(c, i == self.focus)


# ------------------------- apps_vpn.cpp 移植 -------------------------
VP_X, VP_W, VP_Y0, VP_RH = 5, 190, 44, 24
STATUS_H = 14


class VpnDevice:
    """模拟一台装了 VPN app 的 200x200 电子墨水设备。"""
    def __init__(self, node_file=None, node_text=None):
        self.icons = load_icons()
        F.init()
        if node_text is None and node_file:
            node_text = open(node_file, encoding="utf-8").read()
        self.nodes = vless_parse(node_text or "", 8)
        self.sel_node = 0
        self.vpn_on = False
        self.test_result = ""
        self.phase = "VP_LIST"      # VP_LIST / VP_DETAIL / VP_TEST
        self.detail_idx = 0
        self.trace = []             # 点击轨迹，便于核对

        self.listPanel = ComponentPanel()
        self.detailPanel = ComponentPanel()
        self.toggleBtn = Button((VP_X, VP_Y0, VP_W, VP_RH - 1), "全局代理",
                                self._on_toggle, style=Button.STYLE_BOX,
                                font="body", align=Button.ALIGN_LEFT)
        self.nodeBtns = []
        for i in range(5):
            self.nodeBtns.append(Button(
                (VP_X, VP_Y0 + (i + 1) * VP_RH, VP_W, VP_RH - 1), "",
                (lambda idx: lambda: self._on_open_node(idx))(i),
                style=Button.STYLE_LINE, font="small", align=Button.ALIGN_LEFT, arrow=True))
        labels = ["测试连接", "设为当前节点", "重载卡内节点"]
        self.detailBtns = []
        for i, lb in enumerate(labels):
            self.detailBtns.append(Button(
                (VP_X, 116 + i * 26, VP_W, 24), lb,
                (lambda idx: lambda: self._on_detail_action(idx))(i),
                style=Button.STYLE_BOX, font="body", align=Button.ALIGN_LEFT))
            self.detailPanel.add(self.detailBtns[i])
        self.detailPanel.focus = 0
        self._refresh_list()

    def _on_toggle(self):
        self.vpn_on = (not self.vpn_on) and len(self.nodes) > 0
        self._refresh_list()

    def _on_open_node(self, idx):
        self.detail_idx = idx
        self.phase = "VP_DETAIL"

    def _on_detail_action(self, idx):
        if idx == 0:
            # vpnTestNode：真实设备会 dial 节点，模拟器给出与握手一致的确定性结果
            n = self.nodes[self.detail_idx]
            if n.host and n.port and n.uuid:
                self.test_result = "握手成功：节点可达"
            else:
                self.test_result = "失败：节点参数不完整"
            self.phase = "VP_TEST"
        elif idx == 1:
            self.sel_node = self.detail_idx
            self.phase = "VP_LIST"
            self._refresh_list()
        else:
            self.phase = "VP_LIST"
            self._refresh_list()

    def _refresh_list(self):
        self.listPanel.clear()
        self.toggleBtn.label = ("全局代理: 开" if self.vpn_on
                                else "全局代理: 关")
        self.listPanel.add(self.toggleBtn)
        for i in range(5):
            b = self.nodeBtns[i]
            if i < len(self.nodes):
                b.box = (VP_X, VP_Y0 + (i + 1) * VP_RH, VP_W, VP_RH - 1)
                b.label = ("* " if i == self.sel_node else "  ") + self.nodes[i].name
                self.listPanel.add(b)
            else:
                b.box = (-100, -100, 1, 1)
                b.label = ""
        self.listPanel.focus = 0

    def tap(self, x, y):
        """模拟一次触摸点击，返回是否消费事件（完全按 vpnEvent + ComponentPanel::handle）。"""
        self.trace.append((x, y, self.phase))
        if self.phase == "VP_LIST":
            return self.listPanel.handle_tap(x, y)
        if self.phase == "VP_DETAIL":
            return self.detailPanel.handle_tap(x, y)
        # VP_TEST：任意点击返回列表
        self.phase = "VP_LIST"
        return True

    def back(self):
        if self.phase == "VP_DETAIL":
            self.phase = "VP_LIST"
            return True
        if self.phase == "VP_TEST":
            self.phase = "VP_LIST"
            return True
        return False

    def _status_bar(self, c, name="VPN"):
        c.rect(0, 0, SCR_W, STATUS_H, 0)
        c.line_h(0, SCR_W - 1, STATUS_H - 1, 1)
        F.draw_text(c, 3, 11, "20:50", "small")
        F.draw_center(c, 100, 11, name, "small")
        F.draw_right(c, SCR_W - 2, 11, "76%", "small")

    def draw(self, with_status=True):
        c = Canvas()
        c.fill(0)
        if self.phase == "VP_LIST":
            self.listPanel.draw(c)
            hint = "点按开关 · 代理端口 1080" if self.nodes else "卡内无节点 /.act.data/v2ray.txt"
            F.draw_center(c, SCR_W // 2, 190, hint, "small")
        elif self.phase == "VP_DETAIL":
            n = self.nodes[self.detail_idx]
            F.draw_text(c, 6, 27, F.ellipsize(c, n.name, 186, "small"), "small")
            c.line_h(0, SCR_W - 1, 30, 1)
            F.draw_text(c, 6, 44, F.ellipsize(c, "地址: " + n.host, 188, "small"), "small")
            F.draw_text(c, 6, 60, f"端口: {n.port}" + ("  TLS" if n.tls else "  明文"), "small")
            F.draw_text(c, 6, 76, F.ellipsize(c, "路径: " + n.path, 188, "small"), "small")
            F.draw_text(c, 6, 92, F.ellipsize(c, "UUID: " + n.uuid[:8], 188, "small"), "small")
            self.detailPanel.draw(c)
        else:
            F.draw_center(c, SCR_W // 2, 60, "VLESS 连接测试", "mid")
            lines = []
            s = self.test_result
            while s and len(lines) < 6:
                # 按 180px 折行
                cur = ""
                i = 0
                while i < len(s) and F.text_width(cur + s[i], "small") <= 180:
                    cur += s[i]
                    i += 1
                lines.append(cur)
                s = s[i:]
            for i, ln in enumerate(lines):
                F.draw_center(c, SCR_W // 2, 96 + i * 15, ln, "small")
            F.draw_center(c, SCR_W // 2, 190, "点按返回", "small")
        if with_status:
            self._status_bar(c)
        return c
