#!/usr/bin/env python3
"""T5 集成测试：注入内嵌节 ELF 的 Xtensa QEMU 真实执行 + POSIX 沙盒生产事务与商店故障矩阵。

不 skip：交叉工具链或 qemu-xtensa 缺失时由 toolchain 直接抛 RuntimeError。
"""
from __future__ import annotations

import hashlib
import json
import re
import shutil
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tests" / "elf"))
sys.path.insert(0, str(ROOT / "tools"))
import toolchain  # noqa: E402
import build_store as bs  # noqa: E402

WORK_ROOT = ROOT / ".pio" / "ext-tests" / "integration"
_CACHE = {}


def _run(cmd, timeout=180):
    return subprocess.run([str(c) for c in cmd], cwd=str(ROOT), capture_output=True,
                          text=True, timeout=timeout)


def _sha(b: bytes) -> str:
    return hashlib.sha256(b).hexdigest()


def _expected_rc(bias: int) -> int:
    # 与 store_src/hello_demo/module.c 对参数 "Z"（len=1）的计算保持一致（32 位无符号溢出）
    host_mix = (((3 * 0x45D9F3B) & 0xFFFFFFFF) ^ ((5 + 0x9E3779B9) & 0xFFFFFFFF)) & 0xFFFFFFFF
    return (host_mix ^ (1 + bias) ^ ord("Z")) & 0xFFFF


def _build_module(tc: dict, src_c: Path, out_elf: Path) -> None:
    cmd = [tc["gcc"], *toolchain.module_cflags(False),
           "-I" + str(ROOT / "include"), "-I" + str(src_c.parent),
           str(src_c), "-o", str(out_elf), *toolchain.module_ldflags(), "-lgcc"]
    toolchain.run_cmd(cmd, timeout=120)
    toolchain.run_cmd([tc["strip"], *toolchain.strip_args(), str(out_elf)], timeout=60)


def _check_sections_layout(raw: bytes, meta: dict, icon: bytes) -> None:
    lay = bs.parse_elf_layout(raw)
    for name in (".act.meta", ".act.icon"):
        entries = lay["by_name"].get(name, [])
        assert len(entries) == 1, f"{name} 节数量 {len(entries)}"
        s = entries[0]
        assert s["type"] == bs.SHT_PROGBITS, f"{name} 类型 {s['type']}"
        assert not (s["flags"] & bs.SHF_ALLOC), f"{name} 带 SHF_ALLOC"
        assert s["addr"] == 0, f"{name} addr={s['addr']}"
        lo, hi = s["offset"], s["offset"] + s["size"]
        for plo, phi in lay["load_ranges"]:
            assert hi <= plo or lo >= phi, f"{name} 区间落入 PT_LOAD [{plo},{phi})"
    m, ic, _ = bs.extract_embedded(raw)
    assert m["id"] == meta["id"] and m["version"] == meta["version"] and m["name"] == meta["name"]
    assert ic == icon and len(ic) == 200


def _prepare_packages() -> Path:
    """交叉编译 v1/v2 模块并注入内嵌节，生成 QEMU 头、fixture 目录与全部变体包。"""
    if "fix_dir" in _CACHE and (_CACHE["fix_dir"] / "manifest.txt").is_file():
        return _CACHE["fix_dir"]

    tc = toolchain.find_toolchain()
    WORK_ROOT.mkdir(parents=True, exist_ok=True)
    pkg_dir = WORK_ROOT / "pkgs"
    fix_dir = WORK_ROOT / "fixtures"
    if pkg_dir.exists():
        shutil.rmtree(pkg_dir)
    if fix_dir.exists():
        shutil.rmtree(fix_dir)
    pkg_dir.mkdir(parents=True)
    fix_dir.mkdir(parents=True)

    src_orig = (ROOT / "store_src" / "hello_demo" / "module.c").read_text(encoding="utf-8")
    assert "g_call_bias = 7u" in src_orig
    src_v2 = src_orig.replace("g_call_bias = 7u", "g_call_bias = 99u", 1)
    assert src_v2 != src_orig

    meta1_obj = json.loads((ROOT / "store_src" / "hello_demo" / "meta.json").read_text(encoding="utf-8"))
    meta2_obj = dict(meta1_obj, version="2.0.0")
    meta1_raw = json.dumps(meta1_obj, ensure_ascii=False, separators=(",", ":")).encode("utf-8")
    meta2_raw = json.dumps(meta2_obj, ensure_ascii=False, separators=(",", ":")).encode("utf-8")
    assert b'"abi":1' in meta1_raw
    icon_raw = bs.parse_icon_hex((ROOT / "store_src" / "hello_demo" / "icon.hex").read_text(encoding="utf-8"))

    built = {}
    for tag, code, mraw in (("v1", src_orig, meta1_raw), ("v2", src_v2, meta2_raw)):
        sub = pkg_dir / tag
        sub.mkdir()
        cfile = sub / "module.c"
        cfile.write_text(code, encoding="utf-8")
        bare = sub / "module.bare.elf"
        _build_module(tc, cfile, bare)
        packed = sub / f"{tag}.elf"
        bs.inject_sections(bare, mraw, icon_raw, packed)
        raw = packed.read_bytes()
        mobj = meta1_obj if tag == "v1" else meta2_obj
        _check_sections_layout(raw, mobj, icon_raw)
        built[tag] = (bare, packed, mraw)

    # readelf -W -S 双重核对两节为 PROGBITS 且无 A 标志
    for tag in ("v1", "v2"):
        out = toolchain.run_cmd([tc["readelf"], "-W", "-S", str(built[tag][1])]).stdout
        for sec in (".act.meta", ".act.icon"):
            line = next((ln for ln in out.splitlines() if sec in ln), None)
            assert line is not None and "PROGBITS" in line, f"readelf 缺少 {sec}: {out}"
            tail = line.split(sec, 1)[1]
            assert " A " not in f" {tail} " and not tail.rstrip().endswith("A"), f"{sec} 带 A 标志: {line}"

        # 注入后再 strip --strip-debug 两节仍在且解析不变
        strip_copy = pkg_dir / f"{tag}.restrip.elf"
        shutil.copyfile(built[tag][1], strip_copy)
        before = bs.extract_embedded(strip_copy.read_bytes())
        toolchain.run_cmd([tc["strip"], "--strip-debug", str(strip_copy)], timeout=60)
        after = bs.extract_embedded(strip_copy.read_bytes())
        assert before == after, f"{tag} strip 后内嵌节变化"

    # 生成 C 头嵌入 v1/v2 ELF、200B 期望图标与名称
    def arr_bytes(name: str, data: bytes) -> str:
        nums = ",".join(str(b) for b in data)
        return f"static const uint8_t {name}[{len(data)}] = {{{nums}}};\n"

    hdr = ["#pragma once", "#include <stdint.h>"]
    hdr.append(arr_bytes("kPkgV1", built["v1"][1].read_bytes()))
    hdr.append(f"static const uint32_t kPkgV1Size = {built['v1'][1].stat().st_size}u;")
    hdr.append(arr_bytes("kPkgV2", built["v2"][1].read_bytes()))
    hdr.append(f"static const uint32_t kPkgV2Size = {built['v2'][1].stat().st_size}u;")
    hdr.append(arr_bytes("kExpectedIcon", icon_raw))
    name1_vals = ", ".join(str(b) for b in (meta1_obj["name"].encode("utf-8") + b"\x00"))
    name2_vals = ", ".join(str(b) for b in (meta2_obj["name"].encode("utf-8") + b"\x00"))
    hdr.append(f"static const char kExpectedNameV1[] = {{ {name1_vals} }};")
    hdr.append(f"static const char kExpectedNameV2[] = {{ {name2_vals} }};")
    hdr.append(f"static const int32_t kExpectedRcV1 = {_expected_rc(7)};")
    hdr.append(f"static const int32_t kExpectedRcV2 = {_expected_rc(99)};")
    (WORK_ROOT / "embedded_pkgs.h").write_text("\n".join(hdr) + "\n", encoding="utf-8")

    # 构造 POSIX fixture 变体
    v1_raw = bytearray(built["v1"][1].read_bytes())
    meta_only = bytearray(v1_raw)
    lay1 = bs.parse_elf_layout(bytes(v1_raw))
    shoff = struct.unpack_from("<I", v1_raw, 32)[0]
    icon_sec_idx = lay1["by_name"][".act.icon"][0]["index"]
    struct.pack_into("<I", meta_only, shoff + icon_sec_idx * 40, 0)  # sh_name=0 -> 隐藏 .act.icon 名

    abi2 = bytearray(v1_raw)
    msec = lay1["by_name"][".act.meta"][0]
    moff, msz = msec["offset"], msec["size"]
    pos = bytes(abi2[moff:moff + msz]).find(b'"abi":1')
    assert pos >= 0
    abi2[moff + pos:moff + pos + 7] = b'"abi":2'

    abi3 = bytearray(abi2)
    pos3 = bytes(abi3[moff:moff + msz]).find(b'"abi":2')
    assert pos3 >= 0
    abi3[moff + pos3:moff + pos3 + 7] = b'"abi":3'

    bad_machine = bytearray(v1_raw)
    struct.pack_into("<H", bad_machine, 18, 62)  # EM_X86_64

    mix_pkg = (ROOT / "store" / "packages" / "mix_echo.elf").read_bytes()
    fixtures = {
        "v1": bytes(v1_raw),
        "v2": built["v2"][1].read_bytes(),
        "mix_echo": mix_pkg,
        "meta_only": bytes(meta_only),
        "abi2": bytes(abi2),
        "abi3": bytes(abi3),
        "bad_machine": bytes(bad_machine),
        "not_elf": b"NOT_AN_ELF_PAYLOAD_" + bytes(range(1, 80)),
        "bare": built["v1"][0].read_bytes(),
        "index_json": (ROOT / "store" / "index.json").read_bytes(),
    }
    manifest_lines = []
    for k, data in fixtures.items():
        p = fix_dir / f"{k}.bin"
        p.write_bytes(data)
        manifest_lines.append(f"{k}={p}")
    (fix_dir / "manifest.txt").write_text("\n".join(manifest_lines) + "\n", encoding="utf-8")

    _CACHE["fix_dir"] = fix_dir
    _CACHE["v1_bytes"] = bytes(v1_raw)
    _CACHE["v2_bytes"] = fixtures["v2"]
    _CACHE["pkg_dir"] = pkg_dir
    return fix_dir


def test_elf_embed_qemu():
    _prepare_packages()
    tc = toolchain.find_toolchain()
    qemu = toolchain.find_qemu()
    bin_path = WORK_ROOT / "qemu_meta_elf"
    if bin_path.exists():
        bin_path.unlink()

    cmd = (
        [tc["gxx"]] + toolchain.harness_cflags() + ["-ffunction-sections", "-fdata-sections"]
        + toolchain.harness_ldflags() + ["-Wl,--gc-sections"]
        + ["-I" + str(WORK_ROOT), "-I" + str(ROOT / "include"), "-I" + str(ROOT / "src")]
        + [str(ROOT / "src" / "elf_loader.cpp"), str(ROOT / "src" / "act_meta.cpp"),
           str(ROOT / "tests" / "native" / "qemu_meta_elf_main.cpp"),
           str(ROOT / "tests" / "elf" / "xtensa_runtime.S"),
           "-o", str(bin_path), "-lgcc"]
    )
    toolchain.run_cmd(cmd, timeout=180)
    nm_out = toolchain.run_cmd([tc["nm"], "-u", str(bin_path)]).stdout
    assert not nm_out.strip(), f"QEMU ELF 集成测试存在未定义符号：\n{nm_out}"
    objdump_out = toolchain.run_cmd([tc["objdump"], "-d", str(bin_path)]).stdout
    assert "muluh" not in objdump_out, "QEMU ELF 集成测试含不支持的 muluh 指令"

    proc = subprocess.run([qemu, str(bin_path)], capture_output=True, text=True, timeout=90)
    assert proc.returncode == 0 and "QEMU_META_ELF_OK" in proc.stdout, (
        f"QEMU ELF 集成执行失败 rc={proc.returncode}:\n{proc.stdout}\n{proc.stderr}")
    print(f"[integration:qemu] PASS {proc.stdout.strip()}")


SCENARIOS = [
    "install_direct", "install_default_proxy", "install_backup_proxy",
    "http_404", "http_403", "http_500",
    "redirect_https_ok", "redirect_relative_ok", "redirect_http_reject", "redirect_too_many",
    "timeout", "half_body", "extra_1_byte", "flip_1bit", "index_size_wrong",
    "meta_id_mismatch", "meta_version_mismatch", "meta_name_mismatch",
    "meta_only", "abi3", "abi2_ok", "bad_machine", "not_elf", "bare_no_meta",
    "bad_index_matrix", "update_ok", "dedup_same", "dedup_version_differs",
    "upd_bad_sha", "upd_bad_size", "upd_write_fail", "upd_short_write_fail", "upd_close_fail",
    "part_open_fail", "upd_bak_rename_fail", "upd_commit_rename_fail", "upd_rollback_fail_cleanup",
    "sd_not_ready", "http_scheme_reject",
    "import_ok", "import_bare_reject", "import_self_path", "uninstall_ok",
    "recovery_and_names",
]


def _build_posix_harness() -> Path:
    out_dir = ROOT / ".pio" / "ext-tests"
    out_dir.mkdir(parents=True, exist_ok=True)
    bin_path = out_dir / "posix_vfs_txn"
    if bin_path.exists():
        bin_path.unlink()
    cmd = [
        "g++", "-std=c++17", "-Wall", "-Wextra", "-O1", "-g",
        "-fno-omit-frame-pointer", "-fsanitize=address,undefined",
        "-I" + str(ROOT / "include"), "-I" + str(ROOT / "src"),
        str(ROOT / "tests" / "native" / "posix_vfs_main.cpp"),
        str(ROOT / "src" / "store_proto.cpp"), str(ROOT / "src" / "act_meta.cpp"),
        str(ROOT / "src" / "elf_loader.cpp"), str(ROOT / "src" / "ssh_crypto.cpp"),
        "-o", str(bin_path),
    ]
    proc = _run(cmd, timeout=180)
    assert proc.returncode == 0, f"POSIX 事务 harness 编译失败：\n{proc.stderr}"
    return bin_path


def test_posix_txn_and_store_faults():
    fix_dir = _prepare_packages()
    v1_sha = _sha(_CACHE["v1_bytes"])
    v2_sha = _sha(_CACHE["v2_bytes"])
    bin_path = _build_posix_harness()

    v1_expect = {
        "install_direct", "install_default_proxy", "install_backup_proxy",
        "redirect_https_ok", "redirect_relative_ok", "dedup_same",
        "dedup_version_differs",
        "upd_bad_sha", "upd_bad_size", "upd_write_fail", "upd_short_write_fail", "upd_close_fail",
        "part_open_fail", "upd_bak_rename_fail", "upd_commit_rename_fail", "upd_rollback_fail_cleanup",
        "import_ok", "import_self_path",
    }
    v2_expect = {"update_ok", "recovery_and_names"}
    missing_expect = set(SCENARIOS) - v1_expect - v2_expect
    assert len(SCENARIOS) >= 40 and len(SCENARIOS) == len(set(SCENARIOS))

    with tempfile.TemporaryDirectory(prefix="act-posix-txn-") as td:
        base = Path(td)
        for idx, sc in enumerate(SCENARIOS):
            sb = base / f"case_{idx:02d}_{sc}"
            sb.mkdir(parents=True)
            proc = _run([str(bin_path), "--scenario", sc, "--sandbox", str(sb),
                         "--fixtures", str(fix_dir)], timeout=60)
            assert proc.returncode == 0 and f"TXN_OK scenario={sc} " in proc.stdout, (
                f"场景 {sc} 失败 rc={proc.returncode}:\n{proc.stdout}\n{proc.stderr}")

            # Python 独立复核 0 .part / 0 .bak
            leftovers = [p for p in sb.rglob("*") if p.name.endswith((".part", ".bak"))]
            assert not leftovers, f"场景 {sc} 存在临时残留：{leftovers}"

            m = re.search(r"^TARGET_SHA (\S+)$", proc.stdout, re.M)
            assert m, f"场景 {sc} 未输出 TARGET_SHA：{proc.stdout}"
            got = m.group(1)
            if sc in v1_expect:
                want = v1_sha
            elif sc in v2_expect:
                want = v2_sha
            elif sc == "abi2_ok":
                # ABI 放宽后 abi=2 合法入库：目标 = abi2 fixture 哈希
                want = _sha((fix_dir / "abi2.bin").read_bytes())
            else:
                want = "MISSING"   # 失败场景无安装目标，harness 输出 TARGET_SHA MISSING"
            assert got == want, f"场景 {sc} 目标哈希不符：got={got} want={want}"

            # 外部来源文件未被破坏（C++ 已断言，Python 再独立核对）
            mod_target = sb / ".act.data" / "modules" / "hello_demo.elf"
            if sc == "uninstall_ok":
                assert not mod_target.exists()
                assert _sha((sb / "import_src" / "hello_demo.elf").read_bytes()) == v2_sha
            elif sc in ("import_ok", "import_self_path"):
                src = sb / "import_src" / "hello_demo.elf"
                if src.exists():
                    assert _sha(src.read_bytes()) == v1_sha

    # 固件 HTTPS 适配与独立扫描源码契约（假下载器不能覆盖的部分）
    net_src = (ROOT / "src" / "store_net.cpp").read_text(encoding="utf-8")
    assert "HTTPC_DISABLE_FOLLOW_REDIRECTS" in net_src
    assert "storeResolveRedirect(" in net_src
    assert "STORE_MAX_REDIRECTS" in net_src and "maxBytes" in net_src
    assert "STORE_ERR_URL_SCHEME" in net_src or '"https://"' in net_src
    mod_src = (ROOT / "src" / "module_elf.cpp").read_text(encoding="utf-8")
    m = re.search(r"int\s+appPkgsScan\s*\([^)]*\)\s*\{(.*?)\n\}", mod_src, re.S)
    assert m and "APP_PKG_MAX" in m.group(1) and "storeIsModuleElfName" in m.group(1)
    assert "ACT_MODULE_MAX" not in m.group(1), "appPkgsScan 误用 .bin 模块 16 槽上限"

    print(f"[integration:posix] PASS scenarios={len(SCENARIOS)} (含 >=22 类商店/事务故障) 0 .part/.bak 残留")


if __name__ == "__main__":
    test_elf_embed_qemu()
    test_posix_txn_and_store_faults()
    print("PASS test_ext_integration")
