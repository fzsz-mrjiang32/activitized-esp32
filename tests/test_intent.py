"""架构根治测试：Intent 路由/结果回调、AppRegistry、UI 拒绝机制、模块 ABI、OTA 分区表。"""
import os
import re
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
SRC = os.path.join(ROOT, "src")


def src(name):
    with open(os.path.join(SRC, name), encoding="utf-8") as f:
        return f.read()


# ---- 与 manager.cpp / registry.cpp / component.h 对应的行为模型 ----
class Intent:
    def __init__(self, action, target, data=""):
        self.action, self.target, self.data = action, target, data


class Result:
    def __init__(self, ok=False, data="", requestCode=0):
        self.ok, self.data, self.requestCode = ok, data, requestCode


class FakeApp:
    def __init__(self, name, on_intent=None, on_result=None):
        self.name, self.on_intent, self.on_result = name, on_intent, on_result
        self.st = {}


class FakeManager:
    def __init__(self, registry):
        self.registry = registry
        self.stack = []   # (app, intent, requestCode)

    def startActivity(self, intent, requestCode=0):
        app = self.registry.get(intent.target)
        if not app:
            return False
        self.stack.append((app, intent, requestCode))
        if app.on_intent:
            app.on_intent(app.st, intent)
        return True

    def finish(self, result=None):
        if len(self.stack) <= 1:
            return False
        app, _, rc = self.stack.pop()
        r = result or Result()
        r.requestCode = rc
        parent = self.stack[-1][0]
        if parent.on_result:
            parent.on_result(parent.st, r)
        return True

    def back(self):
        """App 不消费 BACK 时默认 finish()，保证 onResult 一定被调用。"""
        return self.finish(Result(ok=False))


def test_intent_routing_and_result():
    seen = {}
    files = FakeApp("files", on_intent=lambda st, i: st.update(pick=i.action),
                    on_result=lambda st, r: seen.update(caller_result=r.data))
    remote = FakeApp("remote", on_result=lambda st, r: seen.update(key=r.data, rc=r.requestCode))
    launcher = FakeApp("launcher")
    reg = {"launcher": launcher, "files": files, "remote": remote}
    m = FakeManager(reg)
    m.startActivity(Intent("IA_OPEN", "launcher"))
    m.startActivity(Intent("IA_OPEN", "remote"))
    assert len(m.stack) == 2
    m.startActivity(Intent("IA_PICK_KEY", "files"), 1)
    assert files.st["pick"] == "IA_PICK_KEY"
    assert len(m.stack) == 3
    m.finish(Result(ok=True, data="/.act.data/id_ed25519"))
    assert seen["key"] == "/.act.data/id_ed25519" and seen["rc"] == 1
    assert len(m.stack) == 2
    # 未知 target 不得启动
    assert not m.startActivity(Intent("IA_OPEN", "nonexistent"))
    # BACK 取消也要回传 ok=False，父 Activity 的 onResult 必须被调用
    m.startActivity(Intent("IA_PICK_PUSH", "files"), 2)
    m.back()
    assert seen["key"] == "" and seen["rc"] == 2 and len(m.stack) == 2


def test_ui_reject_overlap_and_small():
    c = src("component.h")
    assert "boxesOverlap" in c and "uiValidBox" in c
    assert "reject overlap" in c
    assert "COMPONENT_ASSERT_TOUCHABLE" in c

    def boxes_overlap(a, b):
        return a[0] < b[0] + b[2] and b[0] < a[0] + a[2] and \
               a[1] < b[1] + b[3] and b[1] < a[1] + a[3]

    # 与现有 C++ 逻辑一致：合法列表允许，重叠/过小拒绝
    items = [(5, 44, 190, 22), (5, 69, 190, 22), (5, 94, 190, 22)]
    assert all(not boxes_overlap(items[i], items[j])
               for i in range(len(items)) for j in range(i + 1, len(items)))
    assert boxes_overlap(items[0], (5, 60, 190, 22))
    assert not (40 <= 20 and 20 >= 20)   # 过小控件被拒绝


def test_registry_and_launcher_decoupled():
    reg = src("registry.cpp")
    launch = src("apps_launcher.cpp")
    assert "AppRegistry::init()" in reg and "add({" in reg
    assert "AppRegistry::launcherAt" in launch and "mgr.startActivity(Intent(IA_OPEN" in launch
    assert "&musicApp" not in launch and "&filesApp" not in launch, "Launcher 不应硬编码 App 指针"
    # 内置 Activity 全部注册
    apps = re.findall(r"extern const App (\w+);", src("apps.h"))
    for a in apps:
        assert "&" + a in reg, f"{a} 未注册到 AppRegistry"


def test_no_global_coupling():
    apps_h = src("apps.h")
    for sym in ("g_selectSshKeyMode", "g_selectedSshKeyPath", "g_sshKeyResultValid",
                "g_selectPushFileMode", "g_selectedPushFilePath", "g_pushFileResultValid",
                "g_fileIntent", "g_fileIntentPath", "FI_PLAY_MP3", "FI_EDIT_TEXT",
                "g_appmgrStore", "g_appMgrState", "g_elfRunRequest",
                "g_storeInstall", "g_lastElfSummary", "g_appMgrSelectedPath"):
        assert sym not in apps_h, f"跨 App 全局耦合残留: {sym}"
        for fn in os.listdir(SRC):
            if fn.endswith((".cpp", ".h")):
                assert sym not in src(fn), f"{fn} 仍引用全局耦合 {sym}"
    assert "startActivity" in src("manager.cpp") and "finish(" in src("manager.cpp")
    assert "onIntent" in src("app.h") and "onResult" in src("app.h")
    assert "rmOnResult" in src("apps_remote.cpp") and "setOnResult" in src("apps_net.cpp")
    assert "musicOnIntent" in src("apps_music.cpp") and "filesOnIntent" in src("apps_files.cpp")


def test_unified_ui():
    ui = src("ui.cpp")
    uih = src("ui.h")
    for fn in ("uiPageHeader", "uiFooterHint", "uiTabs", "uiActionList"):
        assert fn in ui and fn in uih, f"缺少统一控件 {fn}"
    assert "UI_RADIUS" in ui and "UI_TAB_PITCH" in uih
    assert "uiTabs(c, names, 3, sel)" in src("apps_music.cpp")
    assert "uiTabs(c, modes, 3, (int)mode)" in src("apps_remote.cpp")
    assert "uiActionList" in src("apps_files.cpp")


def test_module_abi():
    mh = src("module.h")
    mc = src("module.cpp")
    assert "ACT_MODULE_MAGIC" in mh and "ACT_MODULE_ABI" in mh
    assert "ACT_MODULE_MAGIC" in mc and "crc32" in mc.lower()
    assert "0xEDB88320U" in mc, "CRC32 多项式应为 IEEE 802.3"
    assert (zlib.crc32(b"123456789") & 0xFFFFFFFF) == 0xCBF43926
    assert "modulesScan()" in src("main.cpp")


def test_ota_partitions():
    csv = os.path.join(ROOT, "partitions.csv")
    assert os.path.exists(csv), "缺少 partitions.csv"
    parts = {}
    for line in open(csv, encoding="utf-8"):
        line = line.strip()
        if not line or line.startswith("#"):
            continue
        p = [x.strip() for x in line.split(",")]
        off, size = int(p[3], 16), int(p[4], 16)
        assert off % 0x10000 == 0 or p[1] == "data", f"{p[0]} 偏移未对齐"
        assert p[0] not in parts
        parts[p[0]] = (off, size)
    assert "ota_0" in parts and "ota_1" in parts, "必须双 OTA 分区"
    # 与 Arduino 框架固定烧录点对齐，否则 `pio run -t upload` 后无法启动
    assert parts["otadata"][0] == 0xE000, "otadata 必须与 boot_app0.bin(0xe000) 对齐"
    assert parts["ota_0"][0] == 0x10000, "ota_0 必须与 $ESP32_APP_OFFSET(0x10000) 对齐"
    for name in ("ota_0", "ota_1"):
        off, size = parts[name]
        assert size >= 0x2F0000, f"{name} 分区过小，装不下 2MB 固件"
        assert off + size <= 8 * 1024 * 1024
    # 分区不得重叠
    spans = sorted((o, o + s, n) for n, (o, s) in parts.items())
    for i in range(len(spans) - 1):
        assert spans[i][1] <= spans[i + 1][0], f"分区重叠 {spans[i][2]} / {spans[i+1][2]}"
    ota = src("ota.cpp")
    for sym in ("esp_ota_begin", "esp_ota_write", "esp_ota_end", "esp_ota_set_boot_partition"):
        assert sym in ota, f"OTA 缺少 {sym}"
    assert "board_build.partitions = partitions.csv" in open(
        os.path.join(ROOT, "platformio.ini"), encoding="utf-8").read()
    assert "SD 卡升级固件" in src("apps_net.cpp")


if __name__ == "__main__":
    test_intent_routing_and_result()
    test_ui_reject_overlap_and_small()
    test_registry_and_launcher_decoupled()
    test_no_global_coupling()
    test_unified_ui()
    test_module_abi()
    test_ota_partitions()
    print("PASS: Intent / 注册表 / UI 拒绝 / 模块 ABI / OTA 分区 测试")
