#!/usr/bin/env python3
"""审计必修项专项断言（A1/A2/H1/H2/H3/M1/M2/M3/M4/M5/M6 + 信息级清零）。

每条断言对应 docs/legacy-app-audit.md 的违规清单与 docs/design-elf-apps.md §3.6 的
最小修法验证点；全部为可判定的源码契约断言，不允许静默 skip。
"""
from __future__ import annotations

import os
import re
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SRC = ROOT / "src"
README = ROOT / "README.md"


def _src(name: str) -> str:
    return (SRC / name).read_text(encoding="utf-8")


def _fn_body(text: str, name: str) -> str:
    """粗粒度函数体提取：从 name( 的定义行（行尾无分号）到配对 `}`。"""
    body = ""
    for m in re.finditer(r"^([ \t]*(?:static\s+)?[\w:<>~&*\s]*\b" + re.escape(name) +
                         r"\s*\([^;{}]*\)[^;{}]*)(\{)", text, re.M):
        start = m.start(2)
        depth = 0
        for i in range(start, len(text)):
            if text[i] == "{":
                depth += 1
            elif text[i] == "}":
                depth -= 1
                if depth == 0:
                    return text[start:i + 1]
        return text[start:]
    return body


# ---------------------------------------------------------------- A1
def test_a1_spotify_token_real_save() -> None:
    online = _src("online.cpp")
    body = _fn_body(online, "spotifyTokenSet")
    assert "actPath(\"spotify.txt\")" in body, "spotifyTokenSet 未写 actPath(spotify.txt)"
    assert "sdWriteText" in body, "spotifyTokenSet 未调 sdWriteText"
    assert "(void)token" not in body, "spotifyTokenSet 仍是空实现桩"
    assert "boolspotifyTokenSet" in online.replace(" ", ""), "setter 返回类型应为 bool"
    header = (SRC / "online.h").read_text(encoding="utf-8")
    assert "boolspotifyTokenSet" in header.replace(" ", "")
    music = _src("apps_music.cpp")
    sp_body = _fn_body(music, "spEvent")
    assert "bool ok = spotifyTokenSet(v);" in sp_body, "调用点未检查保存返回值"
    assert "已保存 Spotify Token" in sp_body, "保存成功无提示"
    assert "保存失败（SD 未就绪）" in sp_body, "保存失败无提示"
    print("[audit] A1 Spotify Token 真保存 + 显式成功/失败提示 PASS")


# ---------------------------------------------------------------- A2
def test_a2_ai_asr_config_real_save() -> None:
    for fname, setter, path in (("ai.cpp", "aiConfigSet", "actPath(\"ai.txt\")"),
                                ("voice_input.cpp", "asrConfigSet", "actPath(\"asr.txt\")")):
        body = _fn_body(_src(fname), setter)
        assert path in body, f"{setter} 未写 {path}"
        assert "sdWriteText" in body, f"{setter} 未调 sdWriteText"
        assert "(void)cfg" not in body, f"{setter} 仍是空实现桩"
        assert "KEY=" in body and "URL=" in body and "MODEL=" in body, \
            f"{setter} 写入格式须与 Get 解析兼容（KEY=/URL=/MODEL=）"
    for hname, setter in (("ai.h", "aiConfigSet"), ("voice_input.h", "asrConfigSet")):
        header = (SRC / hname).read_text(encoding="utf-8")
        assert re.search(r"bool\s+" + setter, header), f"{hname} setter 返回类型应为 bool"
    ai_app = _src("apps_ai.cpp")
    save_body = _fn_body(ai_app, "cfgSave")
    assert "aiConfigSet" in save_body and "asrConfigSet" in save_body
    assert "保存失败（SD 未就绪）" in ai_app and "已保存到 SD 卡" in ai_app, \
        "aicfg/asrcfg 页缺保存结果提示"
    print("[audit] A2 AI/ASR 配置真持久化 + 保存提示 PASS")


# ---------------------------------------------------------------- H1
def test_h1_wifi_saved_credential_hint() -> None:
    net = _src("apps_net.cpp")
    assert "凭据来源：已保存密码" in net, "连接页缺已保存凭据来源提示"
    # 提示必须位于已保存分支（两处命中点都先置 usedSaved）
    saved_hits = [m.start() for m in re.finditer(r"s->usedSaved = true;", net)]
    assert len(saved_hits) >= 2, "已保存凭据命中点未全部标记 usedSaved"
    wifi_draw = _fn_body(net, "wifiDraw")
    assert "凭据来源" in wifi_draw, "提示未绘制在连接页（wifiDraw）"
    saved_draw = _fn_body(net, "wifiDrawSaved")
    assert "连接 = 使用已保存密码直连" in saved_draw, "已保存网络子页缺优先级说明"
    print("[audit] H1 WiFi 已保存凭据来源提示 PASS")


# ---------------------------------------------------------------- H2
def test_h2_settings_startactivity_checked() -> None:
    net = _src("apps_net.cpp")
    body = _fn_body(net, "setActivate")
    calls = re.findall(r"mgr\.startActivity\(", body)
    # 6 处审计点位 + 既有 case 14（appmgr）= 7 处，全部要求检查返回值
    assert len(calls) == 7, f"setActivate startActivity 调用数 {len(calls)} != 7"
    checked = len(re.findall(r"if\s*\(\s*!\s*mgr\.startActivity\(", body))
    assert checked == 7, f"setActivate 仅 {checked}/7 处检查返回值"
    for name in ("网络设置", "时间同步", "文件选择", "触摸校准", "电源页", "关于页", "应用管理"):
        assert f"无法打开{name}" in body, f"缺 {name} 失败提示"
    print("[audit] H2 settings 六处 startActivity 返回值检查 PASS")


# ---------------------------------------------------------------- H3
def test_h3_files_startactivity_checked() -> None:
    files = _src("apps_files.cpp")
    body = _fn_body(files, "filesSendIntent")
    assert body.count("mgr.startActivity(") == 3, "filesSendIntent 应有 3 处 startActivity"
    assert body.count("if (!mgr.startActivity(") == 3, "三处调用均需检查返回值"
    assert body.count('s->hint = "无法打开目标应用";') == 2, "H3 两处缺 hint 失败提示"
    print("[audit] H3 files 两处 startActivity 返回值检查 PASS")


# ---------------------------------------------------------------- M1
def test_m1_launcher_startactivity_checked() -> None:
    launch = _src("apps_launcher.cpp")
    assert "AppRegistry::launcherAt" in launch and "mgr.startActivity(Intent(IA_OPEN" in launch
    calls = re.findall(r"mgr\.startActivity\(", launch)
    checked = re.findall(r"if\s*\(\s*!\s*mgr\.startActivity\(", launch)
    assert len(calls) >= 2 and len(calls) == len(checked), \
        f"launcher {len(checked)}/{len(calls)} 处 startActivity 未检查返回值"
    assert "无法打开外置应用" in launch, "外置条目缺失败提示"
    print("[audit] M1 launcher 全部 startActivity 返回值检查 PASS")


# ---------------------------------------------------------------- M2
def test_m2_touchcal_standard_finish() -> None:
    cal = _src("apps_cal.cpp")
    assert "mgr.pop(" not in cal, "touchcal 仍绕过 finish 契约使用 mgr.pop"
    assert cal.count("mgr.finish(IntentResult())") == 2, "touchcal 应有 2 处标准 finish"
    print("[audit] M2 touchcal 走标准 finish 契约 PASS")


# ---------------------------------------------------------------- M3
def test_m3_mail_port_explicit_error() -> None:
    social = _src("apps_social.cpp")
    body = _fn_body(social, "mailApplyField")
    assert "端口须为 1-65535" in body, "缺端口非法明确报错"
    assert not re.search(r"\?\s*p\s*:\s*993|\]\s*:\s*993", body), "仍存在静默改 993 的三元回退"
    assert not re.search(r"\(\w+\s*>=\s*1\s*&&\s*\w+\s*<=\s*65535\)\s*\?\s*\w+\s*:\s*993", social), \
        "全文件仍有 (p>=1&&p<=65535)?p:993 模式"
    print("[audit] M3 邮件端口非法输入明确报错 PASS")


# ---------------------------------------------------------------- M4
def test_m4_ssh_key_dead_write_removed() -> None:
    for fn in sorted(os.listdir(SRC)):
        if fn.endswith((".cpp", ".h")):
            t = _src(fn)
            assert "ssh_key.txt" not in t or "sdWriteText" not in _fn_body(t, "setOnResult"), \
                f"{fn} 仍有 ssh_key.txt 写入"
    net = _src("apps_net.cpp")
    body = _fn_body(net, "setOnResult")
    assert "sdWriteText" not in body, "setOnResult 仍写死配置文件"
    assert "ssh_key.txt" not in net, "apps_net.cpp 残留 ssh_key.txt"
    readme = README.read_text(encoding="utf-8")
    assert re.search(r"私钥.{0,200}远程应用|远程应用.{0,200}私钥", readme, re.S), \
        "README 私钥章节缺「默认密钥由远程应用内选择」说明"
    print("[audit] M4 ssh_key.txt 死写入已删 + README 私钥说明 PASS")


# ---------------------------------------------------------------- M5 / M6
def test_m5_auth_hint_direction() -> None:
    auth = _src("apps_auth.cpp")
    assert "BOOT 上一个 · PWR 下一个" in auth, "令牌页文案未修正"
    assert "BOOT 下一个   2xBOOT 返回" not in auth, "旧错误文案残留"
    print("[audit] M5 auth 令牌页文案修正 PASS")


def test_m6_reader_hint_direction() -> None:
    files = _src("apps_files.cpp")
    assert "BOOT 单击：向上翻页" in files, "reader 帮助文案未修正"
    assert "PWR 短按：向下翻页" in files, "reader 帮助文案未修正"
    assert "BOOT 单击：向下翻页" not in files, "reader 旧方向错误文案残留"
    print("[audit] M6 reader 帮助文案方向修正 PASS")


# ---------------------------------------------------------------- README §3 按键表
def test_readme_special_key_table() -> None:
    text = README.read_text(encoding="utf-8")
    for need in ("sync（BOOT=立即同步）", "weather（BOOT=刷新）",
                 "music 播放页（BOOT=音量−5、PWR=+5）",
                 "remote 终端（BOOT/PWR=上下滚动、BOOT 长按=Ctrl-C）",
                 "touchcal（校准完成 BOOT=退出）"):
        assert need in text, f"README §3 按键表缺特化键说明：{need}"
    print("[audit] README §3 功能页特化按键补录 PASS")


# ---------------------------------------------------------------- 信息级：store_proto 去重
def test_store_proto_dedup_meta_gate() -> None:
    proto = _src("store_proto.cpp")
    # 去重捷径必须同时校验 id/version/name（不满足则落空走完整下载校验路径）
    m = re.search(r"// 去重：.*?\n(.*?)\n    }\n\n    bool hadTarget", proto, re.S)
    assert m, "去重段定位失败"
    block = m.group(1)
    for need in ('strEq(m.id, item.id)', 'strEq(m.version, item.version)',
                 'strEq(m.name, item.name)'):
        assert need in block, f"去重捷径缺一致性校验：{need}"
    # 去重不满足时不报错不提前 return（不能出现 errCode 赋值）
    assert "errCode" not in block, "去重不满足时不得直接报错，须落空走完整校验"
    print("[audit] store_proto 去重捷径补 version/name 一致性校验 PASS")


# ---------------------------------------------------------------- 信息级：AP-02/AP-10 收紧双向
def test_compliance_rules_tightened() -> None:
    import sys
    sys.path.insert(0, str(ROOT / "tests"))
    import compliance  # noqa: E402

    ap02 = (ROOT / "tests" / "antipatterns" / "source" /
            "AP-02_ssh_silent_pass_fallback.snippet").read_text(encoding="utf-8")
    ap10 = (ROOT / "tests" / "antipatterns" / "source" /
            "AP-10_part_file_leak.snippet").read_text(encoding="utf-8")
    assert "ssh_silent_pass_fallback" in compliance.scan_source_text(ap02, "snippet.cpp"), \
        "收紧后 AP-02 snippet 不再命中"
    assert "part_file_leak" in compliance.scan_source_text(ap10, "snippet.cpp"), \
        "收紧后 AP-10 snippet 不再命中"
    violations = {k: v for k, v in compliance.scan_repository(str(ROOT)).items() if v}
    assert not violations, f"收紧后生产代码出现违规：{violations}"
    # AP-02：显式失败路径（else 内含 return）不得命中
    ok_shape = ("bool connectAccount(User* s, const KeyHolder* key) {\n"
                "  if (s->keyPath.length() && s->keyLoaded) connectKey();\n"
                "  else { s->err = \"需要密码\"; return false; }\n"
                "  return true;\n"
                "}\n")
    assert "ssh_silent_pass_fallback" not in compliance.scan_source_text(ok_shape, "x.cpp"), \
        "AP-02 误伤显式失败路径"
    print("[audit] AP-02/AP-10 收紧后 snippet 命中 + 生产 0 违规 + 显式失败路径不误伤 PASS")


ALL_TESTS = [
    test_a1_spotify_token_real_save,
    test_a2_ai_asr_config_real_save,
    test_h1_wifi_saved_credential_hint,
    test_h2_settings_startactivity_checked,
    test_h3_files_startactivity_checked,
    test_m1_launcher_startactivity_checked,
    test_m2_touchcal_standard_finish,
    test_m3_mail_port_explicit_error,
    test_m4_ssh_key_dead_write_removed,
    test_m5_auth_hint_direction,
    test_m6_reader_hint_direction,
    test_readme_special_key_table,
    test_store_proto_dedup_meta_gate,
    test_compliance_rules_tightened,
]


if __name__ == "__main__":
    for fn in ALL_TESTS:
        fn()
    print(f"[audit] PASS {len(ALL_TESTS)} 组审计专项断言全部通过")
