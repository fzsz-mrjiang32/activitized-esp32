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
    onl_y0 = int(re.search(r"ONL_Y0\s*=\s*(\d+)", mu).group(1))
    src_y = int(re.search(r"uiOutlined\(c, 4, (\d+), 64, 22\)", mu).group(1))
    assert src_y >= tab_y + tab_h + 2, "音源/搜索行与标签栏重叠"
    assert onl_y0 > src_y + 22 + 20, "在线列表与搜索/分页行重叠"

    main = src("main.cpp")
    assert "if (iconsRefresh())" not in main, "主循环仍自动同步拉取图标包，会造成周期性卡顿"
    assert "绝不在主循环里做同步 HTTPS" in main, "主循环非阻塞说明缺失"

    # 在线页卡死根因：pollPlaybackTick 曾对 MV_ONLINE 无条件 changed=true，
    # 每 250ms 强制 0.3s 局刷饿死 touch.poll()。现仅在播放时节流重绘。
    assert "s->view == MV_ONLINE" not in mu[mu.index("pollPlaybackTick"):mu.index("openKeyboard")], \
        "pollPlaybackTick 仍对 MV_ONLINE 无条件触发重绘"
    assert "lastFlushMs" in main and "inputDirty" in main, "主循环刷屏节流保护缺失"


if __name__ == "__main__":
    test_cnfont_consistency()
    test_icon_enum()
    test_ui_bounds()
    test_no_ble_residual()
    test_github_fix_present()
    test_layout_regressions()
    print("PASS: 静态一致性测试（字库/图标/UI 边界/蓝牙清理/修复与布局防回归）")
