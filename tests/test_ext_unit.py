#!/usr/bin/env python3
"""纯核心单元测试：x86 ASan/UBSan 与 Xtensa QEMU freestanding 双跑，外加 mutant 反证。

不 skip：交叉工具链或 qemu-xtensa 缺失时抛 RuntimeError，由 run_all.py 记 FAIL。
"""
from __future__ import annotations

import os
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tests" / "elf"))
import toolchain  # noqa: E402

CORE_SOURCES = [
    ROOT / "src" / "auth_policy.cpp",
    ROOT / "src" / "act_meta.cpp",
    ROOT / "src" / "store_proto.cpp",
    ROOT / "src" / "ssh_crypto.cpp",
]
HARNESS_CPP = ROOT / "tests" / "native" / "core_unit_main.cpp"


def _run(cmd, timeout=180):
    return subprocess.run([str(c) for c in cmd], cwd=str(ROOT), capture_output=True,
                          text=True, timeout=timeout)


def _parse_kv_ints(out: str, prefix: str) -> dict:
    for line in out.splitlines():
        if line.startswith(prefix):
            out_kv = {}
            for tok in line.split()[1:]:
                if "=" in tok:
                    k, v = tok.split("=", 1)
                    out_kv[k] = v
            return out_kv
    return {}


def build_x86(out_dir: Path) -> Path:
    out_dir.mkdir(parents=True, exist_ok=True)
    bin_path = out_dir / "native_ext_unit"
    if bin_path.exists():
        bin_path.unlink()
    cmd = [
        "g++", "-std=c++17", "-Wall", "-Wextra", "-O1", "-g",
        "-fno-omit-frame-pointer", "-fsanitize=address,undefined",
        "-I" + str(ROOT / "include"), "-I" + str(ROOT / "src"),
        *[str(p) for p in CORE_SOURCES], str(HARNESS_CPP), "-o", str(bin_path),
    ]
    proc = _run(cmd)
    if proc.returncode != 0:
        raise RuntimeError(f"x86 单元测试编译失败：\n{proc.stderr}")
    return bin_path


def run_native_unit():
    """x86 ASan/UBSan 正常套件 + 4 个 mutant 全部被捕获。"""
    out_dir = ROOT / "tests" / "out"
    bin_path = build_x86(out_dir)

    normal = _run([str(bin_path)], timeout=120)
    if normal.returncode != 0:
        raise AssertionError(f"x86 单元测试失败 rc={normal.returncode}：\n{normal.stdout}\n{normal.stderr}")
    m = re.search(r"CASES_PASSED (\d+) META_CASES (\d+) URL_CASES (\d+) FUZZ_RUNS (\d+) ALL_OK", normal.stdout)
    if not m:
        raise AssertionError(f"缺少通过标记：\n{normal.stdout}")
    checks, meta_cases, url_cases, fuzz_runs = (int(x) for x in m.groups())
    if checks < 5000 or meta_cases < 30 or url_cases < 15 or fuzz_runs < 7000:
        raise AssertionError(f"用例覆盖数量不足：checks={checks} meta={meta_cases} url={url_cases} fuzz={fuzz_runs}")

    mut = _run([str(bin_path), "--mutant"], timeout=120)
    if mut.returncode != 0 or "ALL_MUTANTS_CAUGHT" not in mut.stdout:
        raise AssertionError(f"mutant 未全部被捕获 rc={mut.returncode}：\n{mut.stdout}\n{mut.stderr}")
    for name in ("auth_fallback", "pick_cancel_clear", "pair_invalid_direct", "commit_no_sha"):
        if f"MUTANT_CAUGHT {name}" not in mut.stdout:
            raise AssertionError(f"缺少 mutant 捕获标记 {name}：\n{mut.stdout}")

    # 单独 --mutant-one 供反模式测试复用，逐一验证返回 0
    for name in ("auth_fallback", "pick_cancel_clear", "pair_invalid_direct", "commit_no_sha"):
        one = _run([str(bin_path), "--mutant-one", name], timeout=60)
        if one.returncode != 0 or f"MUTANT_CAUGHT {name}" not in one.stdout:
            raise AssertionError(f"单 mutant {name} 未被捕获：\n{one.stdout}\n{one.stderr}")
    print(f"[unit:x86] PASS checks={checks} meta={meta_cases} url={url_cases} fuzz={fuzz_runs} mutants=4")


def run_qemu_unit():
    """交叉编译生产纯核心并在 qemu-xtensa 下真实运行同一套断言。"""
    tc = toolchain.find_toolchain()
    qemu = toolchain.find_qemu()
    build_dir = ROOT / ".pio" / "ext-tests"
    build_dir.mkdir(parents=True, exist_ok=True)
    bin_path = build_dir / "core_unit_qemu"
    if bin_path.exists():
        bin_path.unlink()

    cmd = (
        [tc["gxx"]] + toolchain.harness_cflags() + ["-ffunction-sections", "-fdata-sections"] + toolchain.harness_ldflags() + ["-Wl,--gc-sections"]
        + ["-I" + str(ROOT / "include"), "-I" + str(ROOT / "src")]
        + [str(p) for p in CORE_SOURCES]
        + [str(HARNESS_CPP), str(ROOT / "tests" / "elf" / "xtensa_runtime.S"),
           "-o", str(bin_path), "-lgcc"]
    )
    toolchain.run_cmd(cmd, timeout=180)
    nm_out = toolchain.run_cmd([tc["nm"], "-u", str(bin_path)]).stdout
    if nm_out.strip():
        raise AssertionError(f"QEMU 单测存在未定义符号：\n{nm_out}")
    objdump_out = toolchain.run_cmd([tc["objdump"], "-d", str(bin_path)]).stdout
    if "muluh" in objdump_out:
        raise AssertionError("QEMU 单测二进制仍含 muluh 指令")

    proc = subprocess.run([qemu, str(bin_path)], capture_output=True, text=True, timeout=60)
    if proc.returncode != 0 or "ALL_OK" not in proc.stdout:
        raise AssertionError(f"QEMU 单元测试失败 rc={proc.returncode}：\n{proc.stdout}\n{proc.stderr}")
    m = re.search(r"CASES_PASSED (\d+) META_CASES (\d+) URL_CASES (\d+) FUZZ_RUNS (\d+)", proc.stdout)
    if not m or int(m.group(2)) < 30 or int(m.group(3)) < 15:
        raise AssertionError(f"QEMU 用例计数异常：{proc.stdout}")

    # 在 QEMU 下也验证 4 个坏策略均被同一套断言判失败
    mproc = subprocess.run([qemu, str(bin_path), "--mutant"], capture_output=True, text=True, timeout=60)
    if mproc.returncode != 0 or "ALL_MUTANTS_CAUGHT" not in mproc.stdout:
        raise AssertionError(f"QEMU mutant 验证失败 rc={mproc.returncode}：\n{mproc.stdout}\n{mproc.stderr}")
    print(f"[unit:qemu] PASS {proc.stdout.strip()} mutants=4")


def test_native_unit():
    run_native_unit()


def test_qemu_unit():
    run_qemu_unit()


if __name__ == "__main__":
    test_native_unit()
    test_qemu_unit()
    print("PASS test_ext_unit")
