#!/usr/bin/env python3
"""商店打包脚本自洽与篡改拒绝测试：--check 纯 Python 无工具链运行、注入/重注入、重复节拒绝。"""
from __future__ import annotations

import hashlib
import json
import os
import shutil
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))
import build_store as bs  # noqa: E402

SCRIPT = ROOT / "tools" / "build_store.py"


def _clean_env() -> dict:
    env = dict(os.environ)
    env.pop("XTENSA_OBJCOPY", None)
    env.pop("XTENSA_TOOLCHAIN_DIR", None)
    env.pop("XTENSA_GCC", None)
    env["PATH"] = "/usr/bin:/bin"
    return env


def _run(args, env=None):
    return subprocess.run([sys.executable, str(SCRIPT), *[str(a) for a in args]],
                          capture_output=True, text=True, timeout=120, env=env or _clean_env())


def _append_dup_section(raw: bytes, target_name: bytes = b".act.meta") -> bytes:
    """在文件末尾复制一份节表并追加一条同 sh_name 的节头，构造真实重复节 ELF。"""
    e_shoff = struct.unpack_from("<I", raw, 32)[0]
    e_shentsize, e_shnum, e_shstrndx = struct.unpack_from("<HHH", raw, 46)
    shdrs = [raw[e_shoff + i * 40:e_shoff + (i + 1) * 40] for i in range(e_shnum)]
    str_sh = shdrs[e_shstrndx]
    str_off, str_size = struct.unpack_from("<II", str_sh, 16)
    chosen = None
    for s in shdrs:
        name_off = struct.unpack_from("<I", s, 0)[0]
        end = raw.find(b"\x00", str_off + name_off)
        nm = raw[str_off + name_off:end]
        if nm == target_name:
            chosen = s
            break
    if chosen is None:
        raise AssertionError("找不到目标节用于构造重复节")
    new_shdrs = shdrs + [chosen]
    new_shoff = (len(raw) + 3) & ~3
    out = bytearray(raw)
    out.extend(b"\x00" * (new_shoff - len(raw)))
    out.extend(b"".join(new_shdrs))
    struct.pack_into("<I", out, 32, new_shoff)
    struct.pack_into("<H", out, 48, len(new_shdrs))
    return bytes(out)


def test_store_build_and_check():
    # 1. 正式 store/ 构建并自检；无 Xtensa 环境变量且极简 PATH 下 --check 仍为 0
    p_build = _run([])
    assert p_build.returncode == 0, p_build.stderr
    p_check = _run(["--check"], env={**_clean_env(), "PATH": ""})
    assert p_check.returncode == 0, p_check.stderr

    # 用 Python 独立复核 index size/sha256
    idx = json.loads((ROOT / "store" / "index.json").read_text(encoding="utf-8"))
    # 本轮商店 4 个包：hello_demo / mix_echo + ELF 化的 stopwatch / calc（abi=2）
    assert idx["format_version"] == 1 and len(idx["packages"]) == 4, \
        f"store/index.json 应含 4 个包，实际 {len(idx['packages'])}"
    pkg_ids = {item["id"] for item in idx["packages"]}
    assert {"hello_demo", "mix_echo", "stopwatch", "calc"} == pkg_ids
    for item in idx["packages"]:
        raw = (ROOT / "store" / "packages" / (item["id"] + ".elf")).read_bytes()
        assert len(raw) == item["size"]
        assert hashlib.sha256(raw).hexdigest() == item["sha256"]
        meta, icon, _ = bs.extract_embedded(raw)
        assert meta["id"] == item["id"] and len(icon) == 200

    with tempfile.TemporaryDirectory() as td:
        troot = Path(td)

        def fresh_store_copy(tag: str) -> Path:
            dst = troot / tag
            shutil.copytree(ROOT / "store", dst)
            return dst

        # 包改 1 字节
        d1 = fresh_store_copy("flip1b")
        f1 = sorted((d1 / "packages").glob("*.elf"))[0]
        b = bytearray(f1.read_bytes())
        b[100] ^= 0x01
        f1.write_bytes(b)
        assert _run(["--check", "--store-dir", d1]).returncode != 0

        # size 改错
        d2 = fresh_store_copy("bad_size")
        j2p = d2 / "index.json"
        j2 = json.loads(j2p.read_text(encoding="utf-8"))
        j2["packages"][0]["size"] += 1
        j2p.write_text(json.dumps(j2, ensure_ascii=False, indent=2), encoding="utf-8")
        assert _run(["--check", "--store-dir", d2]).returncode != 0

        # sha256 改错
        d3 = fresh_store_copy("bad_sha")
        j3p = d3 / "index.json"
        j3 = json.loads(j3p.read_text(encoding="utf-8"))
        j3["packages"][0]["sha256"] = "0" * 64
        j3p.write_text(json.dumps(j3, ensure_ascii=False, indent=2), encoding="utf-8")
        assert _run(["--check", "--store-dir", d3]).returncode != 0

        # 孤儿 .elf
        d4 = fresh_store_copy("orphan")
        shutil.copyfile(sorted((d4 / "packages").glob("*.elf"))[0], d4 / "packages" / "orphan_pkg.elf")
        assert _run(["--check", "--store-dir", d4]).returncode != 0

        # 删除索引内包
        d5 = fresh_store_copy("missing")
        (d5 / "packages" / (idx["packages"][0]["id"] + ".elf")).unlink()
        assert _run(["--check", "--store-dir", d5]).returncode != 0

        # 重复 .act.meta 节 / SHF_ALLOC 篡改
        d6 = fresh_store_copy("dup_sec")
        target = d6 / "packages" / (idx["packages"][0]["id"] + ".elf")
        target.write_bytes(_append_dup_section(target.read_bytes()))
        # 同步更新 index size/sha 让脚本必须深入到 ELF 节检查才发现重复节
        j6p = d6 / "index.json"
        j6 = json.loads(j6p.read_text(encoding="utf-8"))
        raw_dup = target.read_bytes()
        j6["packages"][0]["size"] = len(raw_dup)
        j6["packages"][0]["sha256"] = hashlib.sha256(raw_dup).hexdigest()
        j6p.write_text(json.dumps(j6, ensure_ascii=False), encoding="utf-8")
        r_dup = _run(["--check", "--store-dir", d6])
        assert r_dup.returncode != 0 and "数量" in r_dup.stderr

        d7 = fresh_store_copy("alloc_flag")
        f7 = d7 / "packages" / (idx["packages"][0]["id"] + ".elf")
        raw7 = bytearray(f7.read_bytes())
        layout = bs.parse_elf_layout(bytes(raw7))
        sec_off = layout["by_name"][".act.meta"][0]["index"] * 40 + struct.unpack_from("<I", raw7, 32)[0]
        struct.pack_into("<I", raw7, sec_off + 8, 0x2)  # SHF_ALLOC
        f7.write_bytes(raw7)
        assert _run(["--check", "--store-dir", d7]).returncode != 0

        # 重复 index id
        d8 = fresh_store_copy("dup_idx_id")
        j8p = d8 / "index.json"
        j8 = json.loads(j8p.read_text(encoding="utf-8"))
        j8["packages"][1]["id"] = j8["packages"][0]["id"]
        j8p.write_text(json.dumps(j8, ensure_ascii=False), encoding="utf-8")
        assert _run(["--check", "--store-dir", d8]).returncode != 0

        # 2. strip 后再自检：非加载节不被 strip 移除
        strip_elf = troot / "strip_test.elf"
        shutil.copyfile(ROOT / "store" / "packages" / "hello_demo.elf", strip_elf)
        meta_before = strip_elf.read_bytes()
        m1, i1, mraw1 = bs.extract_embedded(meta_before)
        tc_strip = bs.find_tool("strip")
        subprocess.run([tc_strip, "--strip-debug", str(strip_elf)], check=True, timeout=30)
        m2, i2, mraw2 = bs.extract_embedded(strip_elf.read_bytes())
        assert m1 == m2 and i1 == i2 and mraw1 == mraw2

        # 3. --inject 与重复注入拒绝 / --force-reinject 覆盖 / --pkgs 收集
        bare_dir = troot / "bare_out"
        env_bare = dict(os.environ, OUT_DIR=str(bare_dir), XTENSA_TOOLCHAIN_DIR="/opt/xtensa-esp/bin")
        rb = subprocess.run(["bash", str(ROOT / "examples" / "elf_module" / "build.sh"), "--bare"],
                            capture_output=True, text=True, timeout=120, env=env_bare)
        assert rb.returncode == 0, rb.stderr
        bare_elf = bare_dir / "hello.elf"
        bs.parse_elf_layout(bare_elf.read_bytes())  # 裸 ELF 解析合法
        assert not bs.parse_elf_layout(bare_elf.read_bytes())["by_name"].get(".act.meta")

        icon_bin = troot / "icon.bin"
        icon_hex = (ROOT / "examples" / "elf_module" / "icon.hex").read_text()
        icon_bin.write_bytes(bytes.fromhex("".join(icon_hex.split())))
        meta_json = ROOT / "examples" / "elf_module" / "meta.json"
        out_pkg = troot / "hello_example.elf"
        ri1 = _run(["--inject", bare_elf, "--meta", meta_json, "--icon", icon_bin, "-o", out_pkg])
        assert ri1.returncode == 0, ri1.stderr
        # 叠同名节默认拒绝
        ri2 = _run(["--inject", out_pkg, "--meta", meta_json, "--icon", icon_bin, "-o", troot / "dup.elf"])
        assert ri2.returncode != 0
        # --force-reinject 成功且结果一致
        ri3 = _run(["--inject", out_pkg, "--meta", meta_json, "--icon", icon_bin,
                    "-o", out_pkg, "--force-reinject"])
        assert ri3.returncode == 0, ri3.stderr
        m3, i3, _ = bs.extract_embedded(out_pkg.read_bytes())
        assert m3["id"] == "hello_example" and i3 == icon_bin.read_bytes()

        # --pkgs 模式收集两个已注入包（文件基名须等于 id，先改规范名）
        collect_in = troot / "collect_in"
        collect_in.mkdir()
        shutil.copyfile(ROOT / "store" / "packages" / "hello_demo.elf", collect_in / "hello_demo.elf")
        shutil.copyfile(ROOT / "store" / "packages" / "mix_echo.elf", collect_in / "mix_echo.elf")
        collect_store = troot / "collect_store"
        rp = _run(["--pkgs", collect_in, "--store-dir", collect_store])
        assert rp.returncode == 0, rp.stderr
        rc = _run(["--check", "--store-dir", collect_store], env={**_clean_env(), "PATH": ""})
        assert rc.returncode == 0, rc.stderr

        # 示例默认 build.sh 产出打包版且节属性合规
        env_def = dict(os.environ, OUT_DIR=str(bare_dir), XTENSA_TOOLCHAIN_DIR="/opt/xtensa-esp/bin")
        rd = subprocess.run(["bash", str(ROOT / "examples" / "elf_module" / "build.sh")],
                            capture_output=True, text=True, timeout=120, env=env_def)
        assert rd.returncode == 0, rd.stderr
        m_ex, i_ex, _ = bs.extract_embedded((bare_dir / "hello.elf").read_bytes())
        assert m_ex["id"] == "hello_example" and len(i_ex) == 200

    print("[store_build] PASS 构建/自检/篡改 11 类/重复节/strip/inject/pkgs")


if __name__ == "__main__":
    test_store_build_and_check()
    print("PASS test_store_build")
