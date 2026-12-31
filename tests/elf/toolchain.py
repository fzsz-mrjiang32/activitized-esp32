"""Xtensa 交叉工具链与 QEMU 探测、固定编译预设。

显式指定的环境变量（XTENSA_GCC / XTENSA_TOOLCHAIN_DIR / XTENSA_GXX / QEMU_XTENSA）
若路径无效会立即抛出带中文安装指引的 RuntimeError，不静默回退掩盖配置错误。
"""
from __future__ import annotations

import os
import shutil
import subprocess
from pathlib import Path
from typing import Dict, List, Sequence

PREFIXES = ("xtensa-esp32s3-elf-", "xtensa-esp32-elf-", "xtensa-esp-elf-")
DEFAULT_BIN_DIRS = (
    "/opt/xtensa-esp/bin",
    os.path.expanduser("~/.platformio/packages/toolchain-xtensa-esp-elf/bin"),
    os.path.expanduser("~/.platformio/packages/toolchain-xtensa-esp32s3/bin"),
)
QEMU_CANDIDATES = ("/usr/bin/qemu-xtensa", "/usr/local/bin/qemu-xtensa")


def _is_exe(path: str | Path) -> bool:
    return Path(path).is_file() and os.access(str(path), os.X_OK)


def _install_hint() -> str:
    return (
        "安装/配置指引：乐鑫 Xtensa 工具链可通过 PlatformIO espressif32 平台自动安装，"
        "或把 xtensa-esp32s3-elf-gcc/g++/strip/readelf/nm 所在目录加入 PATH，"
        "或用 XTENSA_TOOLCHAIN_DIR=/opt/xtensa-esp/bin、XTENSA_GCC=<完整gcc路径> 指定；"
        "QEMU 用 `apt-get update && apt-get install -y qemu-user` 安装，"
        "或用 QEMU_XTENSA=/path/to/qemu-xtensa 指定。"
    )


def _tools_from_bin_dir(bin_dir: Path) -> Dict[str, str]:
    for prefix in PREFIXES:
        gcc = bin_dir / (prefix + "gcc")
        if _is_exe(gcc):
            tools = {"bin_dir": str(bin_dir), "prefix": prefix}
            for key, suffix in (
                ("gcc", "gcc"), ("gxx", "g++"), ("strip", "strip"),
                ("readelf", "readelf"), ("objdump", "objdump"), ("nm", "nm"),
            ):
                p = bin_dir / (prefix + suffix)
                if not _is_exe(p):
                    raise RuntimeError(f"工具链目录缺少 {p}；{_install_hint()}")
                tools[key] = str(p)
            return tools
    raise RuntimeError(f"目录 {bin_dir} 下未找到 Xtensa gcc；{_install_hint()}")


def _tools_from_gcc(gcc_path: str) -> Dict[str, str]:
    p = Path(gcc_path)
    if not _is_exe(p):
        raise RuntimeError(f"XTENSA_GCC 指向不可执行文件：{p}；{_install_hint()}")
    name = p.name
    if not name.endswith("gcc"):
        raise RuntimeError(f"XTENSA_GCC 文件名应以 gcc 结尾：{name}；{_install_hint()}")
    prefix = name[:-len("gcc")]
    bin_dir = p.resolve().parent
    tools = {"bin_dir": str(bin_dir), "prefix": prefix, "gcc": str(bin_dir / name)}
    for key, suffix in (
        ("gxx", "g++"), ("strip", "strip"), ("readelf", "readelf"),
        ("objdump", "objdump"), ("nm", "nm"),
    ):
        candidate = bin_dir / (prefix + suffix)
        if not _is_exe(candidate):
            raise RuntimeError(f"工具链缺少配套工具 {candidate}；{_install_hint()}")
        tools[key] = str(candidate)
    return tools


def find_toolchain() -> Dict[str, str]:
    """探测工具链并返回 gcc/gxx/strip/readelf/objdump/nm 绝对路径字典。"""
    env_gcc = os.environ.get("XTENSA_GCC")
    env_dir = os.environ.get("XTENSA_TOOLCHAIN_DIR")
    if env_gcc:
        tools = _tools_from_gcc(env_gcc)
    elif env_dir:
        tools = _tools_from_bin_dir(Path(env_dir))
    else:
        tools = None
        for cand in DEFAULT_BIN_DIRS:
            bdir = Path(cand)
            if bdir.is_dir():
                try:
                    tools = _tools_from_bin_dir(bdir)
                    break
                except RuntimeError:
                    tools = None
        if tools is None:
            for prefix in PREFIXES:
                found = shutil.which(prefix + "gcc")
                if found:
                    tools = _tools_from_gcc(found)
                    break
        if tools is None:
            raise RuntimeError(f"未找到 Xtensa 交叉工具链（已尝试环境变量 XTENSA_TOOLCHAIN_DIR、XTENSA_GCC、"
                               f"{', '.join(DEFAULT_BIN_DIRS)} 与 PATH）；{_install_hint()}")

    env_gxx = os.environ.get("XTENSA_GXX")
    if env_gxx:
        if not _is_exe(env_gxx):
            raise RuntimeError(f"XTENSA_GXX 指向不可执行文件：{env_gxx}；{_install_hint()}")
        tools["gxx"] = str(Path(env_gxx).resolve())
    return tools


def find_qemu() -> str:
    """探测 qemu-xtensa，找不到时明确失败而不 skip。"""
    env_qemu = os.environ.get("QEMU_XTENSA")
    if env_qemu:
        if not _is_exe(env_qemu):
            raise RuntimeError(f"QEMU_XTENSA 指向不可执行文件：{env_qemu}；{_install_hint()}")
        return str(Path(env_qemu).resolve())
    found = shutil.which("qemu-xtensa")
    if found:
        return found
    for cand in QEMU_CANDIDATES:
        if _is_exe(cand):
            return cand
    raise RuntimeError(f"未找到 qemu-xtensa（环境变量 QEMU_XTENSA、PATH、/usr/bin 均未找到）。{_install_hint()}")


def module_cflags(is_cxx: bool = False) -> List[str]:
    flags = [
        "-nostdlib", "-nostartfiles", "-fPIC", "-fno-builtin",
        "-fno-stack-protector", "-fno-tree-loop-distribute-patterns",
        "-O2", "-fdata-sections", "-ffunction-sections",
    ]
    if is_cxx:
        flags += ["-fno-exceptions", "-fno-rtti", "-fno-use-cxa-atexit", "-std=gnu++17"]
    return flags


def module_ldflags() -> List[str]:
    return [
        "-shared", "-nostdlib", "-nostartfiles",
        "-Wl,--gc-sections", "-Wl,-e,act_module_entry", "-Wl,--export-dynamic",
    ]


def harness_cflags() -> List[str]:
    return [
        "-std=gnu++17", "-O2", "-fno-exceptions", "-fno-rtti", "-fno-builtin",
        "-fno-stack-protector", "-ffreestanding", "-nostdlib", "-nostartfiles",
        "-static", "-fno-pic", "-fno-tree-loop-distribute-patterns",
    ]


def harness_ldflags() -> List[str]:
    # 禁止 -Ttext=0x40000000：QEMU xtensa linux-user 用户地址上限为 0x3fffffff。
    return ["-Wl,-e,_start"]


def strip_args() -> List[str]:
    return ["--strip-debug", "--remove-section=.comment"]


def run_cmd(cmd: Sequence[str], cwd: str | Path | None = None,
            timeout: float = 120.0, env: Dict[str, str] | None = None) -> subprocess.CompletedProcess:
    """执行外部命令，失败时抛出含完整命令与 stderr 的 RuntimeError。"""
    proc = subprocess.run(list(cmd), cwd=str(cwd) if cwd else None, env=env,
                          capture_output=True, text=True, timeout=timeout)
    if proc.returncode != 0:
        raise RuntimeError(
            f"命令失败（退出码 {proc.returncode}）：{' '.join(str(x) for x in cmd)}\n"
            f"stdout:\n{proc.stdout}\nstderr:\n{proc.stderr}"
        )
    return proc
