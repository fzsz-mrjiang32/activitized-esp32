#!/usr/bin/env python3
"""ELF App 驻留集成测试：QEMU 真跑秒表/计算器事件序列 + ABI v1 兼容矩阵。

- 秒表：KEY 开始 -> TICK 序列 -> TAP 暂停 -> TAP 重置 -> 再启动 -> BACK 未消费，
  断言 draw 文本 00:02/00:00/00:01 与卸载后 live_blocks==0。
- 计算器：TAP 序列 2 3 + 1 9 * 2 = 断言结果行 "61"；追加 2^10=1024 与 sin(30)=0.5。
- v1 一次性模块误入 elfapp -> 缺 act_app_* 走错误路径且零泄漏。
- 键盘异步模型：kb_open 受理/重复拒绝/TEXT 回传。
- ABI 兼容矩阵：tests/native/abi_v1_compat_main.cpp 宿主机 g++ 编译运行。

不 skip：工具链/QEMU/包缺失直接抛错失败。
"""
from __future__ import annotations

import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tests" / "elf"))
import toolchain  # noqa: E402

WORK_ROOT = ROOT / ".pio" / "elfapp-tests"


def _run(cmd, timeout=180):
    return subprocess.run([str(c) for c in cmd], cwd=str(ROOT),
                          capture_output=True, text=True, timeout=timeout)


def _prepare_embedded_header(work: Path) -> Path:
    """把 store/packages 两个驻留 App 与 v1 桩模块编译并嵌入 C 头。"""
    tc = toolchain.find_toolchain()
    work.mkdir(parents=True, exist_ok=True)
    v1_src = work / "mod_v1app.c"
    v1_src.write_text(
        (ROOT / "tests" / "elf" / "modules" / "mod_v1app.c").read_text(encoding="utf-8"),
        encoding="utf-8")
    v1_elf = work / "mod_v1app.bare.elf"
    toolchain.run_cmd([tc["gcc"], *toolchain.module_cflags(False),
                       "-I" + str(ROOT / "include"), str(v1_src),
                       "-o", str(v1_elf), *toolchain.module_ldflags(), "-lgcc"],
                      timeout=120)
    toolchain.run_cmd([tc["strip"], *toolchain.strip_args(), str(v1_elf)], timeout=60)

    pkgs = {
        "kPkgStopwatch": ROOT / "store" / "packages" / "stopwatch.elf",
        "kPkgCalc": ROOT / "store" / "packages" / "calc.elf",
        "kPkgV1App": v1_elf,
    }
    lines = ["#pragma once", "#include <stdint.h>"]
    for name, path in pkgs.items():
        raw = path.read_bytes()
        nums = ",".join(str(b) for b in raw)
        lines.append(f"static const uint8_t {name}[{len(raw)}] = {{{nums}}};")
        lines.append(f"static const uint32_t {name}Size = {len(raw)}u;")
    hdr = work / "embedded_app_pkgs.h"
    hdr.write_text("\n".join(lines) + "\n", encoding="utf-8")
    return hdr


def _build_qemu_harness(tc: dict, work: Path) -> Path:
    bin_path = work / "qemu_elfapp"
    if bin_path.exists():
        bin_path.unlink()
    cmd = (
        [tc["gxx"]] + toolchain.harness_cflags() + toolchain.harness_ldflags() + [
            "-I" + str(work),
            "-I" + str(ROOT / "include"),
            "-I" + str(ROOT / "src"),
            str(ROOT / "src" / "elf_loader.cpp"),
            str(ROOT / "tests" / "native" / "qemu_elfapp_main.cpp"),
            str(ROOT / "tests" / "elf" / "xtensa_runtime.S"),
            "-o", str(bin_path), "-lgcc",
        ]
    )
    toolchain.run_cmd(cmd, timeout=180)
    nm_out = toolchain.run_cmd([tc["nm"], "-u", str(bin_path)]).stdout
    assert not nm_out.strip(), f"elfapp harness 存在未定义符号：\n{nm_out}"
    objdump_out = toolchain.run_cmd([tc["objdump"], "-d", str(bin_path)]).stdout
    assert "muluh" not in objdump_out, "elfapp harness 含 QEMU 不支持的 muluh"
    return bin_path


def _run_scenario(qemu: str, harness: Path, name: str) -> str:
    proc = _run([qemu, harness, name], timeout=60)
    assert proc.returncode == 0, \
        f"场景 {name} QEMU 退出码 {proc.returncode}：\n{proc.stdout}\n{proc.stderr}"
    lines = proc.stdout.splitlines()
    assert f"CASE_OK {name}" in lines, f"场景 {name} 缺 CASE_OK：\n{proc.stdout}"
    return proc.stdout


def test_resident_qemu() -> None:
    tc = toolchain.find_toolchain()
    qemu = toolchain.find_qemu()
    work = WORK_ROOT
    _prepare_embedded_header(work)
    harness = _build_qemu_harness(tc, work)
    print(f"[elfapp] harness 编译完成：{harness}（nm -u 空、无 muluh）")

    # 秒表：事件序列与 draw 断言
    out = _run_scenario(qemu, harness, "stopwatch")
    assert "SW tick_ms=100" in out, out
    for line in ("SW_INIT txt_found=1", "SW_RUN txt_found=1",
                 "SW_PAUSE tick_consumed=0 txt_found=1",
                 "SW_RESET txt_found=1", "SW_RESTART txt_found=1",
                 "SW_BACK unconsumed=1"):
        assert line in out, f"秒表断言缺失 {line}：\n{out}"
    assert "ELFAPP_OK case=stopwatch live=0 canary=1" in out, out
    print("[elfapp] 秒表 PASS：KEY/TICK/TAP 序列 00:00->00:02->暂停->重置->00:01，"
          "BACK 未消费，destroy 后 live_blocks=0")

    # 计算器：23+19*2=61 + 2^10 + sin(30)
    out = _run_scenario(qemu, harness, "calc")
    assert "CALC_RESULT txt=61 found=1 baseline=86" in out, out
    assert "CALC_RESULT txt=1024 found=1" in out, out
    assert "CALC_RESULT txt=0.5 found=1" in out, out
    assert "ELFAPP_OK case=calc live=0 canary=1" in out, out
    print("[elfapp] 计算器 PASS：23+19*2=61（结果行 baseline=86）、2^10=1024、"
          "DEG sin(30)=0.5（软浮点精度），live_blocks=0")

    # v1 一次性模块误入 elfapp -> 错误路径
    out = _run_scenario(qemu, harness, "v1reject")
    assert "V1_REJECT kind=not_resident" in out, out
    assert "ELFAPP_OK case=v1reject live=0" in out, out
    print("[elfapp] v1 模块误入 PASS：缺 act_app_* 走错误路径且零泄漏")

    # 键盘异步模型
    out = _run_scenario(qemu, harness, "kb")
    assert "KB_OPEN accepted=1 dup_rejected=1" in out, out
    assert "KB_TEXT delivered=1" in out, out
    assert "KB_CLOSE close_ok=1 reopen_ok=1" in out, out
    assert "ELFAPP_OK case=kb live=0" in out, out
    print("[elfapp] 键盘异步模型 PASS：受理/重复拒绝/TEXT 回传/取消重开")

    # all 模式连续跑全部场景（跨场景槽位复用无累积泄漏）
    proc = _run([qemu, harness, "all"], timeout=90)
    assert proc.returncode == 0, proc.stdout + proc.stderr
    assert proc.stdout.count("CASE_OK ") == 4, proc.stdout
    assert "ALL_DONE fails=0" in proc.stdout, proc.stdout
    print("[elfapp] all 模式 PASS：单进程连续 4 场景全部通过且无累积泄漏")


def test_abi_v1_compat() -> None:
    tc = toolchain.find_toolchain()
    work = WORK_ROOT
    work.mkdir(parents=True, exist_ok=True)
    bin_path = work / "abi_v1_compat"
    cmd = [
        "g++", "-std=c++17", "-Wall", "-Wextra", "-O1", "-g",
        "-I" + str(ROOT / "include"),
        str(ROOT / "tests" / "native" / "abi_v1_compat_main.cpp"),
        "-o", str(bin_path),
    ]
    proc = _run(cmd)
    assert proc.returncode == 0, f"ABI 兼容测试编译失败：\n{proc.stderr}"
    proc = _run([bin_path])
    assert proc.returncode == 0, f"ABI 兼容矩阵失败：\n{proc.stdout}\n{proc.stderr}"
    assert "ABI_COMPAT_OK" in proc.stdout, proc.stdout
    print(f"[elfapp] ABI v2 兼容矩阵 PASS {proc.stdout.strip()}")


if __name__ == "__main__":
    test_resident_qemu()
    test_abi_v1_compat()
    print("PASS test_elfapp_resident")
