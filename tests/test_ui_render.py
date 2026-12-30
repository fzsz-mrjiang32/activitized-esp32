"""界面模拟渲染：真实字体 + 真实图标，渲染状态栏、桌面、GitHub 列表。

用于目视检查 Material 3 对齐、溢出、图标大小、文字重叠。
"""
import os
from sim_common import Canvas, load_icons, IC, ICON_PX
import sim_font as F

OUT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "out")
os.makedirs(OUT, exist_ok=True)

STATUS_H = 14
APP_Y = 16
SCR_W = SCR_H = 200


def ui_icon_scaled(c, icon, x, y, size, color=1):
    """复现修复后的 uiIconScaled：小尺寸 1/8 阈值，大尺寸 1/4。"""
    for dy in range(size):
        y0 = dy * ICON_PX // size
        y1 = (dy + 1) * ICON_PX // size
        if y1 <= y0:
            y1 = y0 + 1
        for dx in range(size):
            x0 = dx * ICON_PX // size
            x1 = (dx + 1) * ICON_PX // size
            if x1 <= x0:
                x1 = x0 + 1
            cnt = 0
            for sy in range(y0, y1):
                for sx in range(x0, x1):
                    cnt += (icon[sy * 5 + (sx >> 3)] >> (7 - (sx & 7))) & 1
            tot = (x1 - x0) * (y1 - y0)
            denom = 8 if size <= 12 else 4
            if cnt * denom >= tot:
                c.set(x + dx, y + dy, color)


def ui_icon(c, icon, cx, cy, color=1):
    x0, y0 = cx - ICON_PX // 2, cy - ICON_PX // 2
    for y in range(ICON_PX):
        for x in range(ICON_PX):
            if (icon[y * 5 + (x >> 3)] >> (7 - (x & 7))) & 1:
                c.set(x0 + x, y0 + y, color)


def ui_divider(c, y, x0=8, x1=192):
    c.line_h(x0, x1, y, 1)


def ui_scrollbar(c, y, h, total, visible, top):
    if total <= visible or visible <= 0:
        return
    bx = SCR_W - 2
    for yy in range(y, y + h):
        c.set(bx, yy, 1)
    th = max(6, h * visible // total)
    th = min(th, h)
    ty = y + (h - th) * top // max(1, total - visible)
    c.rect(bx, ty, 2, th, 1)


def ui_outlined(c, x, y, w, h, active=False):
    for xx in range(x, x + w):
        c.set(xx, y, 1); c.set(xx, y + h - 1, 1)
    for yy in range(y, y + h):
        c.set(x, yy, 1); c.set(x + w - 1, yy, 1)
    if active:
        c.rect(x, y + h - 2, w, 2, 1)


def status_bar(c, icons, app_name, pct=76, chg=False, wifi=True, hhmm="12:35"):
    c.rect(0, 0, SCR_W, STATUS_H, 0)
    c.line_h(0, SCR_W - 1, STATUS_H - 1, 1)
    F.draw_text(c, 3, 11, hhmm, "small")
    F.draw_center(c, 100, 11, F.ellipsize(c, app_name, 60, "small"), "small")
    ui_icon_scaled(c, icons[IC["IC_WIFI" if wifi else "IC_WIFI_OFF"]], 137, 1, 12)
    ui_icon_scaled(c, icons[IC["IC_BATTERY_CHG" if chg else "IC_BATTERY"]], 152, 1, 12)
    F.draw_right(c, SCR_W - 2, 11, f"{pct}%", "small")


def launcher(c, icons, page=0):
    items = [
        ("IC_AUTH", "令牌"), ("IC_CLOCK", "时钟"), ("IC_WEATHER", "天气"),
        ("IC_MUSIC", "音乐"), ("IC_FILES", "文件"), ("IC_NOTES", "笔记"),
        ("IC_READER", "阅读"), ("IC_CALC", "计算器"), ("IC_STOPWATCH", "秒表"),
        ("IC_BATTERY", "电量"), ("IC_WIFI", "网络"), ("IC_SYNC", "对时"),
        ("IC_SETTINGS", "设置"), ("IC_ABOUT", "关于"), ("IC_POWER", "电源"),
        ("IC_GITHUB", "GitHub"), ("IC_MAIL", "邮件"), ("IC_REMOTE", "远程"),
        ("IC_AI", "AI"), ("IC_SYNC", "VPN"),
    ]
    GRID_X, GRID_Y, CELL_W, CELL_H = 4, 17, 64, 56
    ICON_CY_OFF, LABEL_BASE = 19, 52
    base = page * 9
    for k in range(9):
        idx = base + k
        if idx >= len(items):
            break
        name, label = items[idx]
        col, row = k % 3, k // 3
        cx = GRID_X + col * CELL_W + CELL_W // 2
        cy = GRID_Y + row * CELL_H
        ui_icon(c, icons[IC[name]], cx, cy + ICON_CY_OFF)
        F.draw_center(c, cx, cy + LABEL_BASE, label, "small")
    # 页码胶囊
    midX, y = SCR_W // 2, 194
    for i in range(3):
        dx = midX + i * 14 - 2 * 7
        if i == page:
            c.rect(dx - 5, y - 2, 10, 4, 1)
        else:
            c.set(dx, y, 1)


def github_list(c, icons, items):
    TB_Y, TB_W, TB_H = 18, 60, 24
    for x, label in [(4, "刷新"), (70, "登录"), (136, "用户")]:
        ui_outlined(c, x, TB_Y, TB_W, TB_H)
        F.draw_center(c, x + TB_W // 2, TB_Y + 16, label, "small")
    c.line_h(0, SCR_W - 1, 44, 1)
    F.draw_text(c, 6, 56, F.ellipsize(c, "@torvalds  3条  1页", 192, "small"), "small")
    GH_Y0, GH_RH, GH_ROWS = 60, 22, 6
    c.line_h(0, SCR_W - 1, GH_Y0 - 2, 1)
    for i, (typ, repo, when) in enumerate(items):
        y = GH_Y0 + i * GH_RH
        ui_outlined(c, 4, y, 36, 18)
        F.draw_center(c, 22, y + 13, typ, "small")
        when_w = F.text_width(when, "small")
        repo_max = max(24, 196 - when_w - 4 - 44)
        F.draw_text(c, 44, y + 13, F.ellipsize(c, repo, repo_max, "small"), "small")
        F.draw_right(c, 196, y + 13, when, "small")
        ui_divider(c, y + GH_RH - 2)


def ui_tabs(c, names, active):
    """统一标签栏（与 ui.cpp uiTabs 一致）。"""
    TAB_Y, TAB_H, TAB_W, TAB_PITCH = 16, 24, 60, 64
    for i, name in enumerate(names):
        x = 4 + i * TAB_PITCH
        F.draw_center(c, x + TAB_W // 2, TAB_Y + 16, name, "small")
        if i == active:
            c.rect(x, TAB_Y + TAB_H - 2, TAB_W, 2, 1)
    c.line_h(0, SCR_W - 1, TAB_Y + TAB_H, 1)


def music_tabs(c, sel=2):
    ui_tabs(c, ["本地", "歌单", "在线"], sel)


def music_online(c):
    ROW4_X = [4, 53, 102, 151]
    ROW4_W = 45
    # 第一行：音源 + 搜索框（44..66）
    src = "QQ音乐 ▸"
    ui_outlined(c, 4, 44, 64, 22)
    F.draw_center(c, 36, 60, src, "small")
    ui_outlined(c, 72, 44, 124, 22)
    F.draw_text(c, 78, 60, F.ellipsize(c, "搜: 晴天", 112, "small"), "small")
    # 第二行：分页 + 历史（68..88）
    for i in range(4):
        ui_outlined(c, ROW4_X[i], 68, ROW4_W, 20, i == 1)
    F.draw_center(c, ROW4_X[0] + 22, 83, "<", "small")
    F.draw_center(c, ROW4_X[1] + 22, 83, "1/3", "small")
    F.draw_center(c, ROW4_X[2] + 22, 83, ">", "small")
    F.draw_center(c, ROW4_X[3] + 22, 83, "历史", "small")
    # 列表（90..180）
    ONL_Y0, ONL_RH, ONL_ROWS = 90, 30, 3
    songs = [
        ("晴天", "周杰伦 · 叶惠美  4:29"),
        ("稻香", "周杰伦 · 魔杰座  3:43"),
        ("夜曲", "周杰伦 · 十一月的萧邦  3:46"),
    ]
    for i, (title, sub) in enumerate(songs):
        y = ONL_Y0 + i * ONL_RH
        tb = y + (ONL_RH * 13) // 34
        sb = y + (ONL_RH * 27) // 34
        F.draw_text(c, 8, tb, F.ellipsize(c, title, 166, "small"), "small")
        F.draw_text(c, 8, sb, F.ellipsize(c, sub, 166, "small"), "small")
        ui_divider(c, y + ONL_RH - 1)
    ui_scrollbar(c, ONL_Y0, ONL_ROWS * ONL_RH, 30, ONL_ROWS, 0)


def remote_cfg(c):
    ui_tabs(c, ["SSH", "ADB", "NC"], 0)
    # 5 个字段（44..166）
    CFG_X, CFG_W, CFG_H, CFG_GAP, CFG_Y0 = 5, 190, 22, 3, 44
    labels = ["主机: 192.168.1.10", "端口: 22", "用户: root",
              "密码: ********", "密钥: 无（点此选择 SD 私钥）"]
    for i, label in enumerate(labels):
        y = CFG_Y0 + i * (CFG_H + CFG_GAP)
        c.line_h(CFG_X, CFG_X + CFG_W - 1, y + CFG_H - 1, 1)
        if i == 0:
            c.rect(CFG_X, y + 3, 3, CFG_H - 7, 1)
        base = y + (CFG_H + 11) // 2 - 2
        F.draw_text(c, CFG_X + 7, base, F.ellipsize(c, label, CFG_W - 25, "small"), "small")
        c.line_h(CFG_X + CFG_W - 18, CFG_X + CFG_W - 14, y + CFG_H // 2, 1)
        c.line_h(CFG_X + CFG_W - 14, CFG_X + CFG_W - 18, y + CFG_H // 2 + 4, 1)
    # 连接按钮（172..198，STYLE_BOX 描边 + 左侧焦点条）
    bx, by, bw, bh = 5, 172, 190, 26
    ui_outlined(c, bx, by, bw, bh)
    c.rect(bx + 2, by + 5, 3, bh - 10, 1)
    F.draw_center(c, bx + bw // 2, by + (bh + 15) // 2 - 2, "连接", "body")


def remote_adb_list(c, devs):
    """ADB 设备列表：首项配对/连接 + 设备记录 + 底部提示。"""
    ui_tabs(c, ["SSH", "ADB", "NC"], 1)
    x, w, y0, rh = 5, 190, 44, 24
    ui_outlined(c, x, y0, w, rh - 1)
    c.rect(x + 2, y0 + 5, 3, rh - 11, 1)
    F.draw_text(c, x + 9, y0 + 15, "配对 / 连接设备", "small")
    for k in range(5):
        c.set(x + w - 18 + k, y0 + rh // 2 - 4 + k, 1)
        c.set(x + w - 18 + k, y0 + rh // 2 + 4 - k, 1)
    for i, d in enumerate(devs):
        y = y0 + (i + 1) * rh
        c.line_h(x, x + w - 1, y + rh - 2, 1)
        F.draw_text(c, x + 7, y + 15, F.ellipsize(c, d, w - 25, "small"), "small")
    F.draw_right(c, 196, 197, "长按记录可删", "small")


def remote_adb_actions(c, host):
    """ADB 操作列表。"""
    ui_tabs(c, ["SSH", "ADB", "NC"], 1)
    F.draw_text(c, 6, 54, F.ellipsize(c, host, 186, "small"), "small")
    labels = ["adb shell", "adb fastboot", "adb reboot", "adb push", "删除设备记录"]
    x, w, y0, rh = 5, 190, 68, 24
    for i, label in enumerate(labels):
        y = y0 + i * rh
        c.line_h(x, x + w - 1, y + rh - 2, 1)
        if i == 0:
            c.rect(x, y + 3, 3, rh - 7, 1)
        F.draw_text(c, x + 7, y + 15, label, "small")


def vpn_list(c, nodes):
    """VPN 节点列表：全局代理开关 + 节点。"""
    x, w, y0, rh = 5, 190, 44, 24
    ui_outlined(c, x, y0, w, rh - 1)
    c.rect(x + 2, y0 + 5, 3, rh - 11, 1)
    F.draw_text(c, x + 9, y0 + 15, "全局代理: 开（点击关闭）", "body")
    for i, name in enumerate(nodes):
        y = y0 + (i + 1) * rh
        c.line_h(x, x + w - 1, y + rh - 2, 1)
        label = ("* " if i == 0 else "  ") + name
        F.draw_text(c, x + 7, y + 15, F.ellipsize(c, label, w - 25, "small"), "small")
    F.draw_center(c, 100, 190, "代理端口 1080", "small")


def render_all():
    icons = load_icons()
    F.init()

    # 1. 桌面
    c = Canvas(); c.fill(0)
    launcher(c, icons, 0)
    status_bar(c, icons, "主页")
    c.save_png(os.path.join(OUT, "ui_launcher.png"), 3)

    # 2. 状态栏（充电 + WiFi 开 + 高电量）
    c = Canvas(); c.fill(0)
    launcher(c, icons, 0)
    status_bar(c, icons, "天气", pct=98, chg=True, wifi=True, hhmm="12:35")
    c.save_png(os.path.join(OUT, "ui_statusbar.png"), 3)

    # 3. GitHub 列表（修复后解析的样例）
    c = Canvas(); c.fill(0)
    github_list(c, icons, [
        ("推送", "torvalds/linux", "12-30 12:23"),
        ("议题", "octocat/Hello-World", "12-29 09:10"),
        ("标星", "esp32/arduino", "12-28 01:02"),
        ("PR", "mrjiang32/activitized-esp32", "12-27 20:15"),
        ("评论", "torvalds/linux", "12-27 18:03"),
        ("派生", "esp32/arduino", "12-26 11:40"),
    ])
    status_bar(c, icons, "GitHub")
    c.save_png(os.path.join(OUT, "ui_github.png"), 3)

    # 4. 音乐在线搜索页（修复标签栏重叠）
    c = Canvas(); c.fill(0)
    music_tabs(c, 2)
    music_online(c)
    status_bar(c, icons, "音乐")
    c.save_png(os.path.join(OUT, "ui_music_online.png"), 3)

    # 5. 远程配置页（连接按钮可见、无重叠）
    c = Canvas(); c.fill(0)
    remote_cfg(c)
    status_bar(c, icons, "远程")
    c.save_png(os.path.join(OUT, "ui_remote.png"), 3)

    # 6. ADB 设备列表（首项配对/连接 + 设备记录）
    c = Canvas(); c.fill(0)
    remote_adb_list(c, ["192.168.1.23:5555", "192.168.1.88:42123"])
    status_bar(c, icons, "远程")
    c.save_png(os.path.join(OUT, "ui_adb_list.png"), 3)

    # 7. ADB 操作列表
    c = Canvas(); c.fill(0)
    remote_adb_actions(c, "192.168.1.23:5555")
    status_bar(c, icons, "远程")
    c.save_png(os.path.join(OUT, "ui_adb_actions.png"), 3)

    # 8. VPN 节点列表
    c = Canvas(); c.fill(0)
    vpn_list(c, ["US-01 (vless 443:ws)", "JP-Tokyo", "HK-01"])
    status_bar(c, icons, "VPN")
    c.save_png(os.path.join(OUT, "ui_vpn_list.png"), 3)
    print("wrote ui_launcher / ui_statusbar / ui_github / ui_music_online / "
          "ui_remote / ui_adb_list / ui_adb_actions / ui_vpn_list")


if __name__ == "__main__":
    render_all()
    print("PASS: 界面模拟渲染完成")
