#!/usr/bin/env python3
"""反模式双向测试：样本必命中自身规则、坏策略 mutant 全被捕获、编译正反例双工具链验证、生产 0 误伤。"""
from __future__ import annotations

import json
import re
import shlex
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
TESTS = ROOT / "tests"
sys.path.insert(0, str(TESTS))
sys.path.insert(0, str(TESTS / "elf"))

import compliance  # noqa: E402
import toolchain  # noqa: E402
import test_ext_unit  # noqa: E402

AP_DIR = ROOT / "tests" / "antipatterns"


def _compile_samples():
    data = json.loads((AP_DIR / "cases.json").read_text(encoding="utf-8"))
    tc = toolchain.find_toolchain()
    inc_args = ["-I" + str(ROOT / "include"), "-I" + str(ROOT / "src")]

    # 提取固件真实 include/define flags（供 intent.h / component.h 依赖 Arduino 的正反样本）
    ccdb = ROOT / "compile_commands.json"
    if not ccdb.is_file():
        subprocess.run([sys.executable, "-m", "platformio", "run", "-e", "esp32s3", "-t", "compiledb"],
                       cwd=str(ROOT), check=True, capture_output=True, timeout=180)
    cc_entries = json.loads(ccdb.read_text(encoding="utf-8"))
    fw_flags = []
    for entry in cc_entries:
        file_path = entry.get("file", "")
        if file_path.endswith("apps_remote.cpp"):
            argv = entry.get("arguments") or shlex.split(entry["command"])
            skip_next = False
            for i, tok in enumerate(argv):
                if skip_next:
                    skip_next = False
                    continue
                if tok in ("-I", "-isystem", "-D", "-iprefix"):
                    fw_flags.extend([tok, argv[i + 1]])
                    skip_next = True
                elif tok.startswith(("-I", "-D", "@")) and len(tok) > 2:
                    fw_flags.append(tok)
            break
    if not fw_flags:
        raise AssertionError("compile_commands.json 未提取到固件 -I/-D flags")

    results = []
    for cc in data["compile_cases"]:
        name = cc["name"]
        fpath = AP_DIR / "compile_fail" / (name + ".cpp")
        ppath = AP_DIR / "compile_pass" / (name + ".cpp")
        assert fpath.is_file() and ppath.is_file(), f"缺少编译样本 {name}"
        if cc["pure"]:
            # 纯头 4 组：宿主机 g++ 与 Xtensa g++ 各跑一遍
            for label, compiler, extra in (
                ("host", "g++", ["-std=c++17"]),
                ("xtensa", tc["gxx"], ["-std=gnu++17"]),
            ):
                common = [compiler, *extra, "-fsyntax-only", *inc_args]
                pf = subprocess.run([*common, *cc["fail_flags"], str(fpath)],
                                    capture_output=True, text=True, timeout=20)
                if pf.returncode == 0:
                    raise AssertionError(f"{name}({label}) 反例竟然编译通过")
                if "static assertion failed" not in pf.stderr and "static_assert" not in pf.stderr:
                    raise AssertionError(f"{name}({label}) 非 static_assert 报错：\n{pf.stderr}")
                if cc["keyword"] not in pf.stderr:
                    raise AssertionError(f"{name}({label}) stderr 缺少关键字 {cc['keyword']}：\n{pf.stderr}")

                pp = subprocess.run([*common, *cc["pass_flags"], str(ppath)],
                                    capture_output=True, text=True, timeout=20)
                if pp.returncode != 0:
                    raise AssertionError(f"{name}({label}) 正对照编译失败：\n{pp.stderr}")
                results.append(f"{name}:{label}")
        else:
            # intent.h / component.h 两组：Xtensa 真实固件 include/define flags 下正反验证
            common = [tc["gxx"], "-std=gnu++17", "-fsyntax-only", *inc_args, *fw_flags, "-std=gnu++17"]
            pf = subprocess.run([*common, str(fpath)], capture_output=True, text=True, timeout=20, cwd=str(ROOT))
            if pf.returncode == 0:
                raise AssertionError(f"{name} 反例竟然编译通过")
            if "static assertion failed" not in pf.stderr and "static_assert" not in pf.stderr:
                raise AssertionError(f"{name} 非 static_assert 报错：\n{pf.stderr}")
            if cc["keyword"] not in pf.stderr:
                raise AssertionError(f"{name} stderr 缺少关键字 {cc['keyword']}：\n{pf.stderr}")

            pp = subprocess.run([*common, str(ppath)], capture_output=True, text=True, timeout=20, cwd=str(ROOT))
            if pp.returncode != 0:
                raise AssertionError(f"{name} 正对照编译失败：\n{pp.stderr}")
            results.append(f"{name}:xtensa")
    return results


def test_antipatterns_bidirectional():
    data = json.loads((AP_DIR / "cases.json").read_text(encoding="utf-8"))
    assert data["version"] == 1

    source_cases = [c for c in data["cases"] if c["kind"] == "source"]
    behavior_cases = [c for c in data["cases"] if c["kind"] == "behavior"]
    assert len(source_cases) == 14, f"应有 14 个 source 样本，实际 {len(source_cases)}"
    assert {c["id"] for c in source_cases} == {f"AP-{i:02d}" for i in range(1, 15)}

    for case in source_cases:
        text = (AP_DIR / case["file"]).read_text(encoding="utf-8")
        hits = compliance.scan_source_text(text, "sample/" + Path(case["file"]).name)
        assert case["rule_id"] in hits, f"{case['id']} 未命中声明规则：{hits}"
        assert set(hits) == {case["rule_id"]}, f"{case['id']} 交叉命中其它规则：{hits}"

    # 行为 mutant 自证：同一套单测断言在 4 个坏策略下全部失败
    bin_path = test_ext_unit.build_x86(ROOT / "tests" / "out")
    mut = subprocess.run([str(bin_path), "--mutant"], capture_output=True, text=True, timeout=120)
    assert mut.returncode == 0 and "ALL_MUTANTS_CAUGHT" in mut.stdout, mut.stdout + mut.stderr
    mutant_names = {c["mutant"] for c in behavior_cases}
    assert mutant_names == {"auth_fallback", "pick_cancel_clear", "pair_invalid_direct", "commit_no_sha"}
    for mname in mutant_names:
        assert f"MUTANT_CAUGHT {mname}" in mut.stdout

    # 编译正反例双向验证（x86 4 组 + Xtensa 6 组）
    compiled_ok = _compile_samples()
    assert len(compiled_ok) == 10

    # 方向 B：生产 src/include 零误伤
    repo_hits = compliance.scan_repository(str(ROOT))
    total = sum(len(v) for v in repo_hits.values())
    assert total == 0, f"生产源码存在合规违规：{ {k: v for k, v in repo_hits.items() if v} }"

    # 正对照干净片段返回 []
    clean_snippet = """
void applyClean(SshAuthKeyState& st, bool ok, const char* p, bool loaded) {
  sshKeyPickApply(st, ok, p, loaded);
  CBox b(4, 16, 192, 22);
  String idxUrl = storeBuildUrl("https://gh-proxy.com/", raw);
  (void)idxUrl;
  size_t n = boundedLen(metaRaw, 2048);
}
"""
    assert compliance.scan_source_text(clean_snippet) == []

    # 字符串字面量里写假违规代码不会触发 code 视图规则（URL 规则单独验证）
    for sample_name in (
        "s->keyPath = r.ok ? r.data : empty;",
        "if (keyPath.length() && keyLoaded) connectKey();",
        "s->adbPairCode.length() < 6) s->adbPairCode = x;",
        "elfModuleRunFile(p, nullptr, 0, summary);",
        "return strlen(metaRaw);",
        "return *(const uint32_t*)(buf + 32);",
    ):
        wrapped = "const char* doc = " + json.dumps(sample_name) + ";\n"
        assert compliance.scan_source_text(wrapped, "doc.cpp") == [], f"字符串假违规误报：{sample_name}"
    assert compliance.scan_source_text('const char* u = "http://evil.example/x.elf";', "u.cpp") == ["plaintext_http_url"]
    assert compliance.scan_source_text('if (url.startsWith("http://")) return false;', "ok.cpp") == []

    # remote 历史坏语句不再存在
    rem_code = compliance.split_views((ROOT / "src" / "apps_remote.cpp").read_text(encoding="utf-8"))[0]
    assert 's->keyPath = r.ok ? r.data : "";' not in (ROOT / "src" / "apps_remote.cpp").read_text(encoding="utf-8")
    assert "adbPairCode.length() < 6) s->adbPairCode = " not in rem_code

    # 文档完整性：AP-01..AP-14、rule_id、历史出处行号说明
    doc = (ROOT / "docs" / "antipatterns.md").read_text(encoding="utf-8")
    for i in range(1, 15):
        assert f"AP-{i:02d}" in doc
    for rid in compliance.RULE_IDS:
        assert rid in doc, f"文档缺少 rule_id {rid}"
    for token in ("apps_remote.cpp", "582", "790", "563", "修复前"):
        assert token in doc
    for sec in ("典型代码片段", "后果与根因", "正确写法", "对应拦截测试"):
        assert doc.count(sec) >= 14, f"五段式字段 {sec} 数量不足"

    print(f"[antipatterns] PASS 14 source 精确单规则 / 4 mutant / {len(compiled_ok)} 编译正反组 / 生产 0 违规")


if __name__ == "__main__":
    test_antipatterns_bidirectional()
    print("PASS test_antipatterns")
