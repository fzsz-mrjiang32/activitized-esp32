#!/usr/bin/env python3
"""Launcher 组合渲染模型与契约测试：内置 19 项 + 已安装外置 ELF App 追加分页。

模型层：用 Python 复刻 apps_launcher.cpp 的分页/命中模型，验证外置条目在
内置 19 项之后的连续分页与启动意图契约；源码层：断言组合渲染关键结构与
M1（全部 startActivity 检查返回值）。
"""
from __future__ import annotations

import re
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SRC = ROOT / "src"

PER_PAGE = 9
COLS = 3
ROWS = 3
BUILTIN_LAUNCHERS = 19   # 移除 calc/stopwatch 后（registry.cpp 交叉核对）


def _launcher_src() -> str:
    return (SRC / "apps_launcher.cpp").read_text(encoding="utf-8")


def _registry_launcher_rows() -> list[str]:
    reg = (SRC / "registry.cpp").read_text(encoding="utf-8")
    rows = []
    for r in re.findall(r"add\(\{([^}]*)\}\)", reg):
        parts = [p.strip() for p in r.split(",")]
        if len(parts) >= 7 and parts[5] == "true":
            rows.append(parts[0])
    return rows


# ---------------------------------------------------------------- 模型层
class LauncherModel:
    """与 apps_launcher.cpp 同构的分页模型：内置段 + 外置段连续分页。"""

    def __init__(self, builtin_names: list[str], ext_names: list[str]):
        self.builtin = builtin_names
        self.ext = ext_names

    @property
    def total(self) -> int:
        return len(self.builtin) + len(self.ext)

    def page_count(self) -> int:
        return (self.total + PER_PAGE - 1) // PER_PAGE

    def page_items(self, page: int) -> list[tuple[str, str]]:
        """返回本页 (kind, name) 列表，kind ∈ {'builtin','ext'}。"""
        out = []
        base = page * PER_PAGE
        for k in range(PER_PAGE):
            idx = base + k
            if idx >= self.total:
                break
            if idx < len(self.builtin):
                out.append(("builtin", self.builtin[idx]))
            else:
                out.append(("ext", self.ext[idx - len(self.builtin)]))
        return out

    def hit(self, page: int, x: int, y: int) -> tuple[str, str] | None:
        """复刻 launcherEvent 的网格命中模型（GRID_X=4 GRID_Y=17 CELL=64x56）。"""
        grid_x, grid_y, cell_w, cell_h = 4, 17, 64, 56
        if y < grid_y or y >= grid_y + ROWS * cell_h:
            return None
        col = (x - grid_x) // cell_w
        row = (y - grid_y) // cell_h
        if not (0 <= col < COLS and 0 <= row < ROWS):
            return None
        idx = page * PER_PAGE + row * COLS + col
        if idx >= self.total:
            return None
        items = self.page_items(page)
        return items[row * COLS + col]


def test_launcher_ext_model() -> None:
    rows = _registry_launcher_rows()
    assert len(rows) == BUILTIN_LAUNCHERS, \
        f"registry launcher=true 实际 {len(rows)} != {BUILTIN_LAUNCHERS}"
    builtin = [n.strip('"') for n in rows]

    # 场景 1：未安装外置应用 -> 19 项 3 页（9/9/1），末页 1 项
    m = LauncherModel(builtin, [])
    assert m.page_count() == 3
    assert len(m.page_items(0)) == 9 and len(m.page_items(1)) == 9
    assert len(m.page_items(2)) == 1
    assert all(k == "builtin" for k, _ in m.page_items(2))

    # 场景 2：安装 2 个外置 App -> 21 项 3 页，末页 3 项 = 2 内置 + 1 外置
    m2 = LauncherModel(builtin, ["stopwatch", "calc"])
    assert m2.page_count() == 3
    last = m2.page_items(2)
    assert len(last) == 3
    assert [k for k, _ in last] == ["builtin", "ext", "ext"]
    assert last[1] == ("ext", "stopwatch") and last[2] == ("ext", "calc")

    # 场景 3：安装 8 个 -> 27 项 3 页整
    m3 = LauncherModel(builtin, [f"app{i}" for i in range(8)])
    assert m3.page_count() == 3
    assert all(len(m3.page_items(p)) == 9 for p in range(3))

    # 场景 4：安装 9 个 -> 28 项 4 页，第 3 页 9 项 = 1 内置 + 8 外置，末页 1 项外置
    m4 = LauncherModel(builtin, [f"app{i}" for i in range(9)])
    assert m4.page_count() == 4
    p3 = m4.page_items(2)
    assert [k for k, _ in p3] == ["builtin"] + ["ext"] * 8
    assert p3[1] == ("ext", "app0") and p3[8] == ("ext", "app7")
    assert m4.page_items(3) == [("ext", "app8")]

    # 命中模型：第 3 页 (s_page=2) 格 (0,0)=内置第 19 项、格 (1,0)=外置第一条
    hit = m2.hit(2, 4 + 20, 17 + 0 * 56 + 20)   # 格 (0,0)
    assert hit == ("builtin", "appmgr")
    hit2 = m2.hit(2, 4 + 1 * 64 + 20, 17 + 0 * 56 + 20)   # 格 (1,0)
    assert hit2 == ("ext", "stopwatch")
    hit3 = m2.hit(2, 4 + 2 * 64 + 20, 17 + 1 * 56 + 20)   # 越界格 (2,1)
    assert hit3 is None

    # 卸载后条目消失（模型等价：ext 列表清空 -> total 回 19）
    m5 = LauncherModel(builtin, [])
    assert m5.total == 19 and m5.page_count() == 3
    print("[launcher-ext] PASS 组合渲染分页模型（19 内置 9/9/1 + 外置连续分页 + 命中映射）")


# ---------------------------------------------------------------- 源码契约
def test_launcher_source_contract() -> None:
    s = _launcher_src()
    # 静态测试字面量（tests/test_intent.py:110 契约保持）
    assert "AppRegistry::launcherAt" in s
    assert "mgr.startActivity(Intent(IA_OPEN" in s
    # 外置段：数据源 appPkgsScan + create/resume 双刷新 + 内嵌图标 40x40
    assert "appPkgsScan" in s, "launcher 未接 appPkgsScan 数据源"
    assert "extRefresh" in s
    assert "launcherCreate" in s and "launcherResume" in s
    assert "drawBitmap" in s and "40, 40" in s, "外置条目未绘制内嵌 40x40 图标"
    # elfapp 驻留宿主启动意图
    assert 'Intent(IA_OPEN, "elfapp"' in s, "外置条目未启动 elfapp 宿主"
    # M1：全部 startActivity 检查返回值（elfrun 之外不允许裸调用）
    calls = re.findall(r"mgr\.startActivity\(", s)
    checked = re.findall(r"if\s*\(\s*!\s*mgr\.startActivity\(", s)
    assert calls and len(calls) == len(checked), \
        f"launcher {len(checked)}/{len(calls)} 处 startActivity 未检查返回值"
    # 启动失败提示通道
    assert "s_pageError" in s and "无法打开外置应用" in s
    # 不伪造编译期 App* 进 AppRegistry
    assert "&elfAppApp" not in s, "launcher 不得硬编码 elfAppApp 指针"
    print("[launcher-ext] PASS 源码契约（launcherAt 字面量/appPkgsScan/40x40 图标/M1 检查）")


def test_registry_and_ui_synced_with_removal() -> None:
    reg = (SRC / "registry.cpp").read_text(encoding="utf-8")
    ui = (SRC / "ui.cpp").read_text(encoding="utf-8")
    apps_h = (SRC / "apps.h").read_text(encoding="utf-8")
    assert "calcApp" not in apps_h and "stopwatchApp" not in apps_h
    assert '"calc"' not in reg and '"stopwatch"' not in reg
    assert '{"calc"' not in ui and '{"stopwatch"' not in ui
    # elfapp 注册（launcher=false，slot 25）与名称表
    assert re.search(r'"elfapp",\s*"外置应用",\s*&elfAppApp,\s*IC_BOLT,\s*25,\s*false,\s*false', reg)
    assert 'extern const App elfAppApp;' in apps_h
    assert '{"elfapp",    "外置应用"}' in ui
    # IC_CALC/IC_STOPWATCH 枚举保留（IC_COUNT==42 锁死）
    ui_h = (SRC / "ui.h").read_text(encoding="utf-8")
    assert "IC_CALC" in ui_h and "IC_STOPWATCH" in ui_h
    assert "IC_COUNT == 42" in ui_h
    # apps_calc.cpp 文件已删除
    assert not (SRC / "apps_calc.cpp").exists(), "apps_calc.cpp 应已删除"
    print("[launcher-ext] PASS 内置两 App 移除同步（apps.h/registry/ui/apps_calc.cpp）")


if __name__ == "__main__":
    test_launcher_ext_model()
    test_launcher_source_contract()
    test_registry_and_ui_synced_with_removal()
    print("PASS test_launcher_ext")
