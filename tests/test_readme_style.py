#!/usr/bin/env python3
"""README 文风与关键事实双向检查：禁词/emoji/破折号/加粗限制 + 必备契约关键词反向断言。"""
from __future__ import annotations

import re
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent

FORBIDDEN_WORDS = [
    "无缝", "赋能", "强大", "总而言之", "值得注意的是", "旨在", "致力于",
    "打造", "助力", "极大地", "众所周知", "值得一提的是", "不仅", "随着",
]
FORBIDDEN_REGEX = re.compile(r"不是[^。\n]{1,30}，?而是")

REQUIRED_SUBSTRINGS = [
    ".act.meta", ".act.icon", "objcopy --add-section", "200",
    "store/index.json", "tools/build_store.py", "--check", "sha256",
    "gh-proxy.com", "ghproxy.net", "gitproxy", "appmgr",
    "IA_PICK_FILE", "IR_PICK_ELF", "IR_RUN_ELF", "elfrun",
    "python3 tests/run_all.py", "python3 tools/build_store.py",
    "使用密码登录", "显式", "不回退", "6 位数字", "留空直连",
    "无 MMU", "act_module_entry", "19 个内置入口（含「应用」管理器）",
    "42×200 = 8400 字节", "/.act.data/modules/<id>.elf", "setInsecure()",
    "全量 13 组测试",
]


def _split_code_blocks(text: str):
    """返回 (正文散文, 全文含代码块)；按 ``` 围栏切分。"""
    prose_lines = []
    in_fence = False
    for line in text.splitlines():
        if line.lstrip().startswith("```"):
            in_fence = not in_fence
            continue
        if not in_fence:
            prose_lines.append(line)
    assert not in_fence, "README 存在未闭合的 ``` 代码块"
    return "\n".join(prose_lines), text


def test_readme_style():
    text = (ROOT / "README.md").read_text(encoding="utf-8")
    prose, full = _split_code_blocks(text)

    # 1. 禁用词在全文（含代码注释）均为 0
    for w in FORBIDDEN_WORDS:
        assert w not in full, f"README 含禁用词：{w}"
    m = FORBIDDEN_REGEX.search(full)
    assert not m, f"README 含「不是…而是」句式：{m.group(0) if m else ''}"

    # 2. 破折号与 emoji
    assert "——" not in full, "README 含双破折号 ——"
    for ch in full:
        cp = ord(ch)
        assert not (0x1F300 <= cp <= 0x1FAFF or 0x2600 <= cp <= 0x27BF), (
            f"README 含 emoji U+{cp:04X} {ch}")

    # 3. 自然段与普通文本行双口径加粗限制（最多 2 对且成对）
    for block in re.split(r"\n\s*\n", prose):
        if not block.strip():
            continue
        cnt = block.count("**")
        assert cnt % 2 == 0 and cnt <= 4, f"自然段加粗超限（{cnt}）：{block[:80]}"
    for line in prose.splitlines():
        if line.strip().startswith("|"):
            cnt = line.count("**")
            assert cnt <= 4 and cnt % 2 == 0, f"表格行加粗超限：{line[:80]}"
            continue
        cnt = line.count("**")
        assert cnt <= 4 and cnt % 2 == 0, f"文本行加粗超限（{cnt}）：{line[:80]}"

    # 4. 必备关键词反向断言
    for sub in REQUIRED_SUBSTRINGS:
        assert sub in full, f"README 缺少必备内容：{sub}"
    assert "42×2000" not in full and "19 个应用" not in full, "旧笔误未清理"
    assert "「不使用密钥（密码登录）」" not in full, "旧清除私钥错误说法未清理"

    # 5. 与代码事实交叉核对：registry.cpp 中 launcher=true 恰为 19 个（calc/stopwatch 已 ELF 化外置）
    reg = (ROOT / "src" / "registry.cpp").read_text(encoding="utf-8")
    rows = re.findall(r"add\(\{([^}]*)\}\)", reg)
    launchers = []
    for r in rows:
        parts = [p.strip() for p in r.split(",")]
        if len(parts) >= 7 and parts[5] == "true":
            launchers.append(parts[0])
    assert len(launchers) == 19, f"registry launcher=true 实际 {len(launchers)}"
    assert '"appmgr"' in launchers
    assert len(launchers) == len(set(launchers))

    print("[readme] PASS 文风禁词/emoji/破折号/加粗/必备契约/19 入口交叉核对")


if __name__ == "__main__":
    test_readme_style()
    print("PASS test_readme_style")
