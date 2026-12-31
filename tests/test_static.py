"""源码一致性静态测试：字库数组、图标枚举、UI 坐标越界、extern 链接、蓝牙残留。"""
import os
import re
from sim_common import SRC, load_icons, ICON_BYTES, ICON_NAMES

ROOT = os.path.dirname(SRC)


def src(name):
    return open(os.path.join(SRC, name), encoding="utf-8").read()


def test_cnfont_consistency():
    t = src("cnfont_data.cpp")
    t = re.sub(r"//[^\n]*", "", t)
    cnt = int(re.search(r"kCnCount\s*=\s*(\d+)", t).group(1))
    def arr(name):
        a = t.index(name + "[]")
        b = t.index("};", a)
        return [int(x, 16) for x in re.findall(r"0x[0-9a-fA-F]+", t[a:b])]
    codes, g16, g12 = arr("kCnCodes"), arr("kCnGlyph16"), arr("kCnGlyph12")
    assert len(codes) == cnt, f"codes {len(codes)} != {cnt}"
    assert len(g16) == cnt * 32, f"g16 {len(g16)} != {cnt*32}"
    assert len(g12) == cnt * 18, f"g12 {len(g12)} != {cnt*18}"
    assert all(codes[i] < codes[i + 1] for i in range(cnt - 1)), "codes 必须升序（二分查找）"
    # 链接属性：C++ const 全局必须 extern 才有外部链接
    for sym in ("kCnCount", "kCnCodes", "kCnGlyph16", "kCnGlyph12"):
        assert re.search(r"extern\s+const\s+\w+\s+" + sym, t), f"{sym} 缺 extern"


def test_icon_enum():
    ui = src("ui.h")
    ic = re.search(r"enum IconKind[^}]*?\bIC_COUNT\b", ui, re.S)
    assert ic, "IC_COUNT 未找到"
    enum_names = re.findall(r"\b(IC_[A-Z0-9_]+)\b", ui[ui.index("enum IconKind"):ui.index("IC_COUNT")])
    assert enum_names == ICON_NAMES, f"枚举与模拟器不一致: {len(enum_names)} vs {len(ICON_NAMES)}"
    assert "IC_COUNT == 42" in ui
    assert len(load_icons()) == 42
    assert ICON_BYTES == 200
    gen = open(os.path.join(ROOT, "tools", "gen_icons.py"), encoding="utf-8").read()
    gen_names = re.findall(r'\("(IC_[A-Z0-9_]+)"', gen)
    assert gen_names == ICON_NAMES, "gen_icons.py 与 ui.h 顺序不一致"


def test_ui_bounds():
    """扫描所有 uiOutlined / CBox / fillRect 的常量参数，不得越界或小于触控下限。"""
    def num(s):
        s = s.strip()
        try:
            return int(s, 0)
        except Exception:
            return None
    for fn in sorted(os.listdir(SRC)):
        if not fn.endswith(".cpp"):
            continue
        lines = src(fn).splitlines()
        for lineno, line in enumerate(lines, 1):
            for call in ("uiOutlined", "uiCard", "CBox", "fillRect", "drawRect"):
                m = re.search(r"\b" + call + r"\s*\(([^;]*)\)", line)
                if not m:
                    continue
                args = [num(a) for a in m.group(1).split(",")]
                if len(args) < 5 or args[0] is not None:
                    continue
                x, y, w, h = args[1:5]
                if None in (x, y, w, h):
                    continue
                assert x + w <= 200 and y + h <= 200, f"{fn}:{lineno} {call} 越界 ({x},{y},{w},{h})"
                if call in ("uiOutlined", "uiCard", "CBox"):
                    assert w >= 40 and h >= 20, f"{fn}:{lineno} {call} 触控过小 ({w}x{h})"


def test_no_ble_residual():
    for fn in sorted(os.listdir(SRC)):
        if fn.endswith((".cpp", ".h")):
            t = src(fn)
            assert "bleAudio" not in t and "BLE_DEVICE_NAME" not in t, f"{fn} 残留蓝牙代码"


def test_github_fix_present():
    s = src("apps_social.cpp")
    assert "跳过 key 名本身" in s, "ghStrAfter 修复缺失"
    assert '"repo", 1' in s, "repo.name 嵌套解析缺失"
    assert "disableLoopWDT" in src("main.cpp"), "看门狗加固缺失"
    assert "开机阶段严禁同步 HTTPS" in src("icons.cpp"), "iconsInit 非阻塞加固缺失"


def test_layout_regressions():
    """本轮三处修复的防回归断言：远程连接按钮、音乐搜索重叠、主循环卡顿。"""
    rm = src("apps_remote.cpp")
    assert "s->panel.add(s->connectBtn)" in rm, "连接按钮未加入 panel，将不可见"
    cfg_h = int(re.search(r"CFG_H\s*=\s*(\d+)", rm).group(1))
    cfg_gap = int(re.search(r"CFG_GAP\s*=\s*(\d+)", rm).group(1))
    cfg_y0 = int(re.search(r"CFG_Y0\s*=\s*(\d+)", rm).group(1))
    btn_y = int(re.search(r"CFG_BTN_Y\s*=\s*(\d+)", rm).group(1))
    last_field_bottom = cfg_y0 + 4 * (cfg_h + cfg_gap) + cfg_h
    assert last_field_bottom < btn_y, f"第5字段底 {last_field_bottom} 与连接按钮 {btn_y} 重叠"

    mu = src("apps_music.cpp")
    tab_h = int(re.search(r"TAB_H\s*=\s*(\d+)", mu).group(1))
    tab_y = int(re.search(r"TAB_Y\s*=\s*(\d+)", mu).group(1))
    src_y = int(re.search(r"uiOutlined\(c, 4, (\d+), 64, 22\)", mu).group(1))
    assert src_y >= tab_y + tab_h + 2, "音源/搜索行与标签栏重叠"
    assert "MV_SEARCH" in mu and "drawSearch" in mu, "独立搜索结果页缺失"

    main = src("main.cpp")
    assert "if (iconsRefresh())" not in main, "主循环仍自动同步拉取图标包，会造成周期性卡顿"
    assert "绝不在主循环里做同步 HTTPS" in main, "主循环非阻塞说明缺失"

    # 在线页卡死根因：pollPlaybackTick 曾对 MV_ONLINE 无条件 changed=true，
    # 每 250ms 强制 0.3s 局刷饿死 touch.poll()。现仅在播放时节流重绘。
    assert "s->view == MV_ONLINE" not in mu[mu.index("pollPlaybackTick"):mu.index("openKeyboard")], \
        "pollPlaybackTick 仍对 MV_ONLINE 无条件触发重绘"
    assert "lastFlushMs" in main and "inputDirty" in main, "主循环刷屏节流保护缺失"


def test_latest_features():
    """本轮新增：ADB 二进制协议/设备列表、VPN(VLESS 443:ws)、文件选择泛化、.act.data 迁移。"""
    rs = src("remote_stream.cpp")
    for sym in ("A_CNXN", "A_OPEN", "A_WRTE", "A_OKAY", "A_CLSE",
                "adbPairWifi", "connectAdb", "adbPush", "adbHandshake", "adbDispatch"):
        assert sym in rs, f"remote_stream.cpp 缺 {sym}"
    assert "host:version" not in rs, "仍残留 adb server 5037 文本协议"

    rm = src("apps_remote.cpp")
    for sym in ("adb_devices.txt", "PH_ADB_LIST", "PH_ADB_PAIR", "PH_ADB_ACTIONS",
                "PH_ADB_DEL", "PH_ADB_PUSH", "adb shell", "adb fastboot", "adb push"):
        assert sym in rm, f"apps_remote.cpp 缺 {sym}"
    assert "IA_PICK_PUSH" in src("apps_files.cpp") and "IR_PICK_PUSH" in rm, "文件选择未通过 Intent 泛化给 ADB push"

    vh, vc, va = src("vless.h"), src("vless.cpp"), src("apps_vpn.cpp")
    for sym in ("VlessNode", "VlessClient"):
        assert sym in vh and sym in vc, f"VLESS 模块缺 {sym}"
    assert "vless://" in vc and "Sec-WebSocket-Key" in vc, "VLESS URI/WS 握手缺失"
    assert "vpnProxyPoll" in va and "1080" in va, "VPN 本地代理缺失"
    assert "&vpnApp" in src("registry.cpp"), "VPN 未注册到 AppRegistry/Launcher"
    assert "vpnProxyPoll" in src("main.cpp"), "主循环未接入 VPN 代理轮询"

    st = src("store.cpp")
    assert "actMigrate()" in st and "ACT_DIR" in st, ".act.data 迁移缺失"
    assert "removeTree" in st, "真实格式化递归删除缺失"


def test_brace_balance():
    """所有源文件括号/花括号平衡（忽略注释与字符串字面量），提前拦截编译语法错误。"""
    def strip_literals(t):
        out = []
        i = 0
        n = len(t)
        while i < n:
            c = t[i]
            if c == '/' and i + 1 < n and t[i + 1] == '/':
                i += 2
                while i < n and t[i] != '\n':
                    i += 1
                continue
            if c == '/' and i + 1 < n and t[i + 1] == '*':
                i += 2
                while i + 1 < n and not (t[i] == '*' and t[i + 1] == '/'):
                    i += 1
                i += 2
                continue
            if c in ('"', "'"):
                q = c
                i += 1
                while i < n and t[i] != q:
                    if t[i] == '\\':
                        i += 1
                    i += 1
                i += 1
                continue
            out.append(c)
            i += 1
        return ''.join(out)

    for fn in sorted(os.listdir(SRC)):
        if not fn.endswith((".cpp", ".h")):
            continue
        t = strip_literals(src(fn))
        for op, cl in (("{", "}"), ("(", ")"), ("[", "]")):
            assert t.count(op) == t.count(cl), f"{fn} {op}{cl} 不平衡: {t.count(op)} vs {t.count(cl)}"


def test_cstr_arg_guard():
    """防止把 Arduino String / StringSumHelper 直接传给 const char* 形参（编译期报错）。"""
    import re
    # SoftKeyboard::open(const char*, const char*, ...) 的已知 String 变量参数必须 .c_str()
    for fn in sorted(os.listdir(SRC)):
        if not fn.endswith(".cpp"):
            continue
        for i, line in enumerate(src(fn).splitlines(), 1):
            s = line.strip()
            if s.startswith("//"):
                continue
            for m in re.finditer(r"\.kb\.open\s*\(", line):
                # 取括号内参数
                start = m.end()
                depth, j = 1, start
                while j < len(line) and depth:
                    if line[j] == "(":
                        depth += 1
                    elif line[j] == ")":
                        depth -= 1
                    j += 1
                parts, d, part = [], 0, ""
                for ch in line[start:j - 1]:
                    if ch in "(<[":
                        d += 1
                    elif ch in ")>]":
                        d -= 1
                    if ch == "," and d == 0:
                        parts.append(part.strip())
                        part = ""
                    else:
                        part += ch
                parts.append(part.strip())
                for idx, a in enumerate(parts[:2]):
                    if ".c_str()" in a or a.startswith('"'):
                        continue
                    # 裸 String 变量（s->xxx / xxx 但非字符串字面量、非 char 数组）在本工程中均为 String
                    assert not re.match(r"^(s->[A-Za-z_]\w*|[A-Za-z_]\w*)$", a), \
                        f"{fn}:{i} kb.open 第{idx+1}参数疑似 String 未 .c_str(): {a}"


def test_compile_error_guard():
    """防止本轮编译错误回归：多字符常量、deprecated server.available、成员重名。"""
    import re
    # 多字符字符常量（如 '\r\n'）在 C++ 是 int 且触发 -Wmultichar/-Woverflow
    for fn in sorted(os.listdir(SRC)):
        if not fn.endswith((".cpp", ".h")):
            continue
        t = src(fn)
        assert not re.search(r"'\\[rn][^']+'", t), f"{fn} 存在多字符常量"
        assert "server.available()" not in t, f"{fn} 使用了 deprecated server.available()"
    rm = src("apps_remote.cpp")
    # RemoteState 中 Button* 与 String 不得同名（仅检查结构体成员块）
    m = re.search(r"struct RemoteState\s*\{(.*?)\n\};", rm, re.S)
    assert m, "未找到 RemoteState 定义"
    decls = re.findall(r"^\s*(?:Button\*|String)\s+(\w+)", m.group(1), re.M)
    assert len(decls) == len(set(decls)), "RemoteState 成员声明存在重名"
    assert "adbPushRemoteBtn" in rm and "String adbPushRemote" not in rm.replace(
        "String adbHost, adbPairCode, adbPushLocal, adbPushRemote;", ""), \
        "adbPushRemote 按钮与路径字符串应分离命名"


def test_elf_apps_removal():
    """本轮新增：内置计算器/秒表 ELF 化移除的静态同步断言。"""
    apps_h = src("apps.h")
    assert "calcApp" not in apps_h and "stopwatchApp" not in apps_h, \
        "apps.h 仍声明 calcApp/stopwatchApp"
    reg = src("registry.cpp")
    assert '"calc"' not in reg and '"stopwatch"' not in reg, \
        "registry.cpp 仍注册 calc/stopwatch"
    ui = src("ui.cpp")
    assert '{"calc"' not in ui and '{"stopwatch"' not in ui, \
        "ui.cpp 名称表仍含 calc/stopwatch"
    assert not os.path.exists(os.path.join(SRC, "apps_calc.cpp")), \
        "apps_calc.cpp 应已删除"
    misc = src("apps_misc.cpp")
    assert "stopwatchApp" not in misc and "swElapsed" not in misc, \
        "apps_misc.cpp 仍含秒表实现"
    # elfapp 驻留宿主注册与 apps.h/registry/ui 三方一致
    assert "extern const App elfAppApp;" in apps_h
    assert re.search(r'"elfapp",\s*"外置应用",\s*&elfAppApp', reg)
    # launcher 组合渲染契约（外置段）
    launch = src("apps_launcher.cpp")
    assert "appPkgsScan" in launch and "drawBitmap" in launch
    assert 'Intent(IA_OPEN, "elfapp"' in launch


if __name__ == "__main__":
    test_elf_apps_removal()
    test_cnfont_consistency()
    test_icon_enum()
    test_ui_bounds()
    test_no_ble_residual()
    test_github_fix_present()
    test_layout_regressions()
    test_latest_features()
    test_brace_balance()
    test_cstr_arg_guard()
    test_compile_error_guard()
    print("PASS: 静态一致性测试（字库/图标/UI 边界/蓝牙清理/修复与布局防回归/新功能/括号平衡/cstr/编译错误守卫）")
