#!/usr/bin/env python3
"""SoftF 软浮点对照 fuzz 测试（QA 第 1 轮 harness 固化）。

x86 g++ + ASan/UBSan 直接编译 store_src/calc/module.c（含全部 static 数值层），
对照参照：long double（x87 64 位尾数）经 man·2^exp 独立重算。
断言：随机四则误差阈值（乘 ≤5ulp / 除 ≤5ulp / 加减 ≤4ulp / 近相消 ≤4ulp）、
超越函数 vs libm rel<1e-9、解析 vs strtold rel<1e-16（6000 样本）、
格式化 vs Python 精确十进制（1435 例）、QA B1-B4 四个最小复现回归。
不 skip：g++ 缺失或断言失败直接报错。
"""
from __future__ import annotations

import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
WORK = ROOT / ".pio" / "softf-tests"
HARNESS = ROOT / "tests" / "native" / "softf_fuzz_main.cpp"


def test_softf_fuzz() -> None:
    WORK.mkdir(parents=True, exist_ok=True)
    bin_path = WORK / "softf_fuzz"
    if bin_path.exists():
        bin_path.unlink()
    cmd = [
        "g++", "-std=gnu++17", "-O1", "-g",
        "-fno-omit-frame-pointer", "-fsanitize=address,undefined",
        "-I", str(ROOT / "include"), "-I", str(ROOT),
        str(HARNESS), "-o", str(bin_path), "-lm",
    ]
    proc = subprocess.run(cmd, capture_output=True, text=True, timeout=300)
    assert proc.returncode == 0, f"SoftF fuzz 编译失败：\n{proc.stderr}"
    proc = subprocess.run([str(bin_path)], capture_output=True, text=True, timeout=600)
    assert proc.returncode == 0, (
        f"SoftF fuzz 断言失败 rc={proc.returncode}：\n{proc.stdout}\n{proc.stderr}")
    assert "SOFTF_OK" in proc.stdout, f"缺少 SOFTF_OK：\n{proc.stdout}"
    # B1-B4 回归必须显式通过
    assert "[B1-B4] regressions passed" in proc.stdout, proc.stdout
    # 解析 fuzz 样本量
    import re
    m = re.search(r"TOTAL=(\d+) FAIL=(\d+)", proc.stdout)
    assert m and int(m.group(2)) == 0, proc.stdout
    print(f"[softf] PASS SOFTF_OK TOTAL={m.group(1)}（四则/近相消/解析/超越/格式化/B1-B4 回归全过）")


if __name__ == "__main__":
    test_softf_fuzz()
    print("PASS test_softf")
