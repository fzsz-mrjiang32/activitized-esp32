#!/usr/bin/env python3
"""appmgr Intent 路由模型（FakeManager 含 extra 与栈深上限 6）与生产源码契约测试。"""
from __future__ import annotations

import re
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SRC = ROOT / "src"


def strip_comments(text: str) -> str:
    text = re.sub(r"//[^\n]*", "", text)
    return re.sub(r"/\*.*?\*/", lambda m: "\n" * m.group(0).count("\n"), text, flags=re.S)


def read_src(name: str) -> str:
    return strip_comments((SRC / name).read_text(encoding="utf-8"))


class Intent:
    def __init__(self, action, target, data="", extra=""):
        self.action = action
        self.target = target
        self.data = data
        self.extra = extra

    def valid(self):
        return self.action != 0 and bool(self.target)


class Result:
    def __init__(self, ok=False, data="", requestCode=0):
        self.ok = ok
        self.data = data
        self.requestCode = requestCode


class FakeActivity:
    def __init__(self, name, on_intent=None, on_result=None, on_event=None, on_create=None):
        self.name = name
        self.on_intent = on_intent
        self.on_result = on_result
        self.on_event = on_event
        self.on_create = on_create


class FakeManager:
    """语义对齐 src/manager.cpp：未注册目标或 _n>=6 时 startActivity 返回 False；
    push 保存 requestCode；finish pop 后以保存的 rc 覆盖结果 requestCode 再回调父 onResult。"""

    MAX_DEPTH = 6
    IA_NONE, IA_OPEN, IA_PLAY, IA_EDIT, IA_VIEW, IA_PICK_FILE = 0, 1, 2, 3, 4, 5

    def __init__(self):
        self.activities = {}
        self.stack = []
        self.log = []

    def register(self, act: FakeActivity):
        self.activities[act.name] = act

    def push(self, app_name: str, intent: Intent, rc: int) -> bool:
        if not app_name in self.activities or len(self.stack) >= self.MAX_DEPTH:
            return False
        st = {}
        entry = {"app": self.activities[app_name], "st": st, "intent": intent, "rc": rc}
        self.stack.append(entry)
        if entry["app"].on_create:
            entry["app"].on_create(st)
        return True

    def startActivity(self, intent: Intent, requestCode: int = 0) -> bool:
        if not intent.valid():
            return False
        act = self.activities.get(intent.target)
        if act is None or len(self.stack) >= self.MAX_DEPTH:
            return False
        ok = self.push(intent.target, intent, requestCode)
        if not ok:
            return False
        top = self.stack[-1]
        self.log.append(("start", intent.target, intent.data, intent.extra, requestCode))
        if act.on_intent:
            act.on_intent(top["st"], intent)
        return True

    def finish(self, result: Result | None = None) -> bool:
        if len(self.stack) <= 1:
            return False
        entry = self.stack.pop()
        rc = entry["rc"]
        r = result or Result()
        r.requestCode = rc
        parent = self.stack[-1]
        self.log.append(("finish", parent["app"].name, rc, r.ok, r.data))
        if parent["app"].on_result:
            parent["app"].on_result(parent["st"], r)
        return True

    def back(self):
        # 模拟 App event(BACK) 返回 false 后由 AppManager 默认 finish 取消结果
        self.finish(Result(ok=False, data=""))


IR_NONE, IR_PICK_ELF, IR_RUN_ELF = 0, 4, 5


def _make_model_appmgr():
    """与生产 appMgrOnIntent/appMgrOnResult/按钮动作一致的精简模型。"""

    def on_create(st):
        st.update({"tab": 0, "view": 0, "selectedFile": "", "notice": "", "installed": ["a_old.elf"]})

    def on_intent(st, intent):
        if not intent.data:
            st["tab"] = 0
            st["view"] = 0

    def on_result(st, r: Result):
        if r.requestCode == IR_PICK_ELF:
            if not r.ok:
                st["notice"] = "已取消导入"
                return
            name = r.data.rsplit("/", 1)[-1]
            if name not in st["installed"]:
                st["installed"].append(name)
            st["selectedFile"] = name
            st["notice"] = "导入完成"
        elif r.requestCode == IR_RUN_ELF:
            if r.data:
                st["notice"] = ("上次运行: " + r.data) if r.ok else ("上次运行失败: " + r.data)
            else:
                st["notice"] = "未运行/已取消"

    def on_event(st, e, mgr: FakeManager):
        if e == "import":
            before = (st["view"], st["tab"], st["selectedFile"])
            ok = mgr.startActivity(Intent(FakeManager.IA_PICK_FILE, "files", "", ".elf"), IR_PICK_ELF)
            if not ok:
                st["notice"] = "无法打开文件选择"
                st["unchanged"] = (before == (st["view"], st["tab"], st["selectedFile"]))
            return ok
        if e == "run":
            pkg_path = "/.act.data/modules/" + st["selectedFile"]
            before = (st["view"], st["tab"], st["selectedFile"])
            ok = mgr.startActivity(Intent(FakeManager.IA_OPEN, "elfrun", pkg_path, "pkg_id"), IR_RUN_ELF)
            if not ok:
                st["notice"] = "无法打开运行页"
                st["unchanged"] = (before == (st["view"], st["tab"], st["selectedFile"]))
            return ok
        if e == "run_detail":
            st["view"] = 1
            return True
        return False

    return FakeActivity("appmgr", on_intent, on_result, on_event, on_create)


def _make_model_files():
    def on_intent(st, intent):
        st["filter"] = intent.extra
        st["picked"] = False

    def on_event(st, e, mgr: FakeManager):
        if e == "pick_ok":
            st["picked"] = True
            return mgr.finish(Result(ok=True, data="/ext/a.elf"))
        if e == "cancel_back":
            return False  # 不消费 BACK -> FakeManager.back() 自动取消
        return False

    return FakeActivity("files", on_intent, None, on_event)


def _make_model_elfrun():
    """与 elf_runner 契约一致：extra -> runArg，执行摘要非空才由 finishExecuted 回传。"""

    def on_create(st):
        st.update({"page": 0, "from_list": False, "path": "", "runArg": "", "executed": False})

    def on_intent(st, intent):
        st["runArg"] = intent.extra
        if intent.data.endswith(".elf"):
            st["page"] = 1
            st["path"] = intent.data
            st["from_list"] = False
        else:
            st["page"] = 0

    def on_event(st, e, mgr: FakeManager):
        if e == "execute_twice_confirm":
            st["executed"] = True
            st["page"] = 2
            return True
        if e == "finish_result":
            summary = "返回码 0（已执行，arg=" + st["runArg"] + "）" if st["executed"] else ""
            if st["page"] == 2 and summary:
                return mgr.finish(Result(ok=True, data=summary))
            return False
        if e == "back_detail":
            if st["page"] == 1 and st["from_list"]:
                st["page"] = 0
                return True
            return False  # 未执行直接 BACK -> manager 默认取消 data=""
        return False

    return FakeActivity("elfrun", on_intent, None, on_event, on_create)


def _build_manager() -> tuple:
    mgr = FakeManager()
    appmgr = _make_model_appmgr()
    files = _make_model_files()
    elfrun = _make_model_elfrun()
    launcher = FakeActivity("launcher")
    for a in (launcher, appmgr, files, elfrun):
        mgr.register(a)
    mgr.push("launcher", Intent(1, "launcher"), 0)
    assert mgr.startActivity(Intent(1, "appmgr"), 0)
    return mgr, appmgr, files, elfrun


def test_appmgr_intent_routing():
    # ① appmgr -> files(IA_PICK_FILE, extra=".elf", rc=4) 选中 -> rc=4, ok=True, data 回传并更新安装列表
    mgr, appmgr, files, elfrun = _build_manager()
    s_am = mgr.stack[-1]["st"]
    assert appmgr.on_event(s_am, "import", mgr)
    top = mgr.stack[-1]
    assert top["app"].name == "files" and top["rc"] == IR_PICK_ELF
    assert top["intent"].action == FakeManager.IA_PICK_FILE and top["intent"].extra == ".elf"
    top["app"].on_event(top["st"], "pick_ok", mgr)
    assert len(mgr.stack) == 2 and mgr.stack[-1]["app"].name == "appmgr"
    assert s_am["installed"][-1] == "a.elf" and "/ext/a.elf" == "/ext/" + s_am["selectedFile"]

    # ② 选文件取消 / 子页 BACK -> rc=4, ok=False，列表与选中态不变
    installed_before = list(s_am["installed"])
    sel_before = s_am["selectedFile"]
    assert appmgr.on_event(s_am, "import", mgr)
    mgr.back()
    assert s_am["notice"] == "已取消导入"
    assert s_am["installed"] == installed_before and s_am["selectedFile"] == sel_before
    # 文件页 on_event 返回 False 的 BACK 语义
    assert appmgr.on_event(s_am, "import", mgr)
    files_st = mgr.stack[-1]["st"]
    assert files.on_event(files_st, "cancel_back", mgr) is False
    mgr.back()
    assert s_am["installed"] == installed_before and s_am["selectedFile"] == sel_before

    # ③ appmgr -> elfrun(IA_OPEN, data=pkgPath, rc=5) 确认执行 -> 收到非空摘要且栈深恢复
    s_am["selectedFile"] = "a.elf"
    assert appmgr.on_event(s_am, "run", mgr)
    elf_entry = mgr.stack[-1]
    assert elf_entry["app"].name == "elfrun" and elf_entry["rc"] == IR_RUN_ELF
    assert elf_entry["intent"].data == "/.act.data/modules/a.elf" and elf_entry["intent"].extra == "pkg_id"
    elf_st = elf_entry["st"]
    assert elf_st["runArg"] == "pkg_id" and elf_st["from_list"] is False
    elfrun.on_event(elf_st, "execute_twice_confirm", mgr)
    elfrun.on_event(elf_st, "finish_result", mgr)
    assert len(mgr.stack) == 2 and mgr.stack[-1]["app"].name == "appmgr"
    assert s_am["notice"].startswith("上次运行: ") and len(s_am["notice"]) > 8

    # ④ elfrun 详情未执行直接 BACK -> appmgr 收到 rc=5, ok=False, data==""
    assert appmgr.on_event(s_am, "run", mgr)
    elf_st2 = mgr.stack[-1]["st"]
    assert elfrun.on_event(elf_st2, "back_detail", mgr) is False
    mgr.back()
    assert s_am["notice"] == "未运行/已取消" and len(mgr.stack) == 2

    # ⑤ startActivity 目标未注册与栈满两种 False：appmgr 写错误 notice 且页面状态不变
    mgr.unregister_missing = None
    del mgr.activities["files"]
    s_am["view"], s_am["tab"], s_am["selectedFile"] = 0, 0, "keep.elf"
    assert appmgr.on_event(s_am, "import", mgr) is False
    assert s_am["notice"] and s_am["unchanged"] and s_am["selectedFile"] == "keep.elf"

    # 栈深满 _n == 6（在 appmgr 上垫 4 层占位 Activity）
    filler = FakeActivity("filler")
    mgr.register(filler)
    for _ in range(4):
        assert mgr.startActivity(Intent(1, "filler"), 0)
    assert len(mgr.stack) == 6
    mgr.register(appmgr)  # 确保 appmgr 引用一致（当前栈顶不是 appmgr，直接测状态方法）
    top_st = mgr.stack[1]["st"]  # 原 appmgr 实例状态
    top_st["unchanged"] = False
    assert appmgr.on_event(top_st, "import", mgr) is False
    assert top_st["notice"] and top_st["unchanged"] and top_st["selectedFile"] == "keep.elf"

    # 从栈深 1 到满栈逐层验证上限：栈深 5 可启动，栈深 6 拒绝
    mgr2 = FakeManager()
    for n in ("launcher", "appmgr", "elfrun"):
        mgr2.register(FakeActivity(n))
    mgr2.push("launcher", Intent(1, "launcher"), 0)
    for expected in range(2, 7):
        assert mgr2.startActivity(Intent(1, "elfrun"), IR_RUN_ELF) == (expected <= 6)
        assert len(mgr2.stack) == expected
    assert mgr2.startActivity(Intent(1, "elfrun"), IR_RUN_ELF) is False and len(mgr2.stack) == 6
    # 未注册目标返回 False
    assert mgr2.startActivity(Intent(1, "no_such_activity"), 0) is False

    print("[appmgr:intent] PASS 导入/取消/运行回传/未执行取消/目标未注册与栈满 5 组")


def _extract_func_body(code: str, func_name: str) -> str:
    m = re.search(r"\b" + re.escape(func_name) + r"\s*\([^;{}]*\)\s*\{", code)
    if not m:
        raise AssertionError(f"找不到函数 {func_name}")
    start = code.index("{", m.start())
    depth = 0
    for i in range(start, len(code)):
        if code[i] == "{":
            depth += 1
        elif code[i] == "}":
            depth -= 1
            if depth == 0:
                return code[start:i + 1]
    raise AssertionError(f"函数 {func_name} 花括号不闭合")


def test_appmgr_source_contracts():
    am = read_src("apps_appmgr.cpp")
    rem = read_src("apps_remote.cpp")
    net = read_src("apps_net.cpp")
    runner = read_src("elf_runner.cpp")
    intent_h = read_src("intent.h")
    reg = read_src("registry.cpp")
    sn = read_src("store_net.cpp")

    for token in ("IR_PICK_ELF", "IR_RUN_ELF", 'Intent(IA_PICK_FILE, "files"', 'Intent(IA_OPEN, "elfrun"'):
        assert token in am, f"apps_appmgr.cpp 缺少 {token}"

    m = re.search(r"const\s+App\s+appMgrApp\s*=\s*\{([^}]*)\}", am)
    assert m, "缺少 appMgrApp 初始化表"
    fields = [x.strip() for x in m.group(1).split(",") if x.strip()]
    assert len(fields) == 10, f"appMgrApp 字段数应为 10（与 App 结构体一致），实际 {len(fields)}"
    assert re.fullmatch(r"\w+", fields[8]) and re.fullmatch(r"\w+", fields[9])
    assert fields[8] != "nullptr" and fields[9] != "nullptr"
    assert fields[7] == "100"  # tickMs=100，下载放 TICK

    starts = re.findall(r"bool\s+(\w+)\s*=\s*mgr\.startActivity\(", am)
    assert len(starts) >= 2, "至少两处 startActivity 返回值赋给 bool 变量"
    for var in starts:
        assert re.search(r"if\s*\(\s*!" + re.escape(var) + r"\s*\)", am), f"未检查 {var} 返回值"

    assert "elfModuleRunFile(" not in am
    assert "mgr.pop(" not in am

    # draw 函数及私有绘制函数体内绝不联网/写事务/执行
    draw_bodies = [_extract_func_body(am, name) for name in re.findall(r"\b(?:\w+\s+)?(draw\w*)\s*\([^;{}]*\)\s*\{", am)]
    draw_bodies.append(_extract_func_body(am, "appMgrDraw"))
    assert len(draw_bodies) >= 5
    for body in draw_bodies:
        for bad in ("httpsGetRaw", "http.GET", "storeInstallItem(", "storeImportLocal(",
                    "SD_MMC.open", "openWriteTrunc", "elfModuleRunFile(", "elfCallEntry("):
            assert bad not in body, f"draw 相关函数出现非纯绘制调用：{bad}"

    # TICK 才执行网络/安装任务
    assert "runPendingTasks(s)" in _extract_func_body(am, "appMgrEvent")
    assert "runPendingTasks" not in " ".join(draw_bodies)

    # 独立扫描与上限常量
    assert "appPkgsScan" in am and "modulesScan()" in am and "appPkgRecoverTxns" in am
    assert "APP_PKG_MAX" in am

    # remote 调用纯策略函数且清除旧坏语句
    assert "sshAuthDecide(" in rem and "adbPairDecide(" in rem
    assert 's->keyPath = r.ok ? r.data : "";' not in rem
    assert "s->adbPairCode.length() < 6) s->adbPairCode = \"\";" not in rem
    assert '"authMethod"' in rem

    # apps_net case 14 指向 appmgr 且检查返回值
    c14 = re.search(r"case 14:\s*(.*?)\n\s*\}", net, flags=re.S)
    assert c14 and '"appmgr"' in c14.group(1)
    assert "if (!mgr.startActivity(Intent(IA_OPEN, \"appmgr\")))" in c14.group(1)
    assert "应用管理" in (SRC / "apps_net.cpp").read_text(encoding="utf-8")

    # elf_runner runArg 与摘要回传收口
    assert "intent.extra" in runner and "runArg" in runner
    assert "finishExecuted" in runner
    assert runner.count("finishExecuted(s)") >= 2
    assert "IntentResult(0, s->summary.ok, data)" in runner

    # intent.h 枚举值与静态断言
    assert "IR_PICK_ELF   = 4" in (SRC / "intent.h").read_text(encoding="utf-8")
    assert "static_assert(IR_PICK_ELF == 4 && IR_RUN_ELF == 5" in intent_h
    assert "IA_PICK_FILE == 5" in intent_h

    # registry 注册与图标 slot 20 launcher=true external=false
    reg_lines = [l for l in (SRC / "registry.cpp").read_text(encoding="utf-8").splitlines() if "appmgr" in l]
    assert reg_lines and any(re.search(r'"appmgr",\s*"应用",\s*&appMgrApp,\s*IC_FOLDER,\s*20,\s*true,\s*false', l) for l in reg_lines)
    apps_h = (SRC / "apps.h").read_text(encoding="utf-8")
    assert "extern const App appMgrApp;" in apps_h

    # store_net 固件适配契约
    assert "HTTPC_DISABLE_FOLLOW_REDIRECTS" in sn
    assert "storeResolveRedirect" in sn and "STORE_MAX_REDIRECTS" in sn
    assert "endsPartSuffix(appPath)" in sn  # openWriteTrunc 只许 .part
    assert "toPosixSdPath" in sn
    assert "http.begin(sess->secure, cur)" in sn and "http.GET" not in sn.replace("sess->http.GET()", "")

    # 禁用全局名不在生产源码出现
    for sym in ("g_appmgrStore", "g_appMgrState", "g_elfRunRequest",
                "g_storeInstall", "g_lastElfSummary", "g_appMgrSelectedPath"):
        assert sym not in am

    print("[appmgr:src] PASS 初始化表/Intent 字面量/返回值检查/draw 纯绘制/适配层契约")


if __name__ == "__main__":
    test_appmgr_intent_routing()
    test_appmgr_source_contracts()
    print("PASS test_appmgr_intent")
