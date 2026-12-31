#!/usr/bin/env python3
"""Xtensa ELF 加载器实测测试：交叉编译真实 ELF 与加载核心，在 qemu-xtensa 中执行。

运行方式：
  python3 tests/test_elf_loader.py
也可由 tests/run_all.py 第 9 组调用 test_elf_loader()。
工具链或 QEMU 缺失时抛出 RuntimeError 明确失败，绝不静默 skip。
"""
from __future__ import annotations

import hashlib
import json
import os
import re
import struct
import subprocess
import sys
from collections import Counter
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
ELF_DIR = HERE / "elf"
sys.path.insert(0, str(ELF_DIR))

import toolchain  # noqa: E402

BUILD_DIR = ROOT / ".pio" / "elf-tests"
MOD_DIR = BUILD_DIR / "modules"
GEN_DIR = BUILD_DIR / "generated"
TRACE_DIR = BUILD_DIR / "traces"
HARNESS = BUILD_DIR / "harness"

# ELF 错误码常量（与 src/elf_loader.h 严格一致）
ERR_OK = 0
ERR_BAD_MAGIC = 1
ERR_BAD_CLASS = 2
ERR_BAD_ENDIAN = 3
ERR_BAD_VERSION = 4
ERR_MACHINE = 5
ERR_ELF_TYPE = 6
ERR_PHDR = 7
ERR_SECTION_BOUNDS = 8
ERR_FILE_SIZE = 9
ERR_SEGMENT_BOUNDS = 12
ERR_SEGMENT_SIZE = 13
ERR_SEGMENT_OVERLAP = 14
ERR_SEGMENT_LIMIT = 15
ERR_ALIGNMENT = 16
ERR_ADDR_OVERFLOW = 17
ERR_MEMORY_LIMIT = 18
ERR_INTERP = 19
ERR_DYNAMIC_MISSING = 20
ERR_DYNAMIC_BOUNDS = 21
ERR_DYNAMIC_NEEDED = 22
ERR_DYNAMIC_TAG = 23
ERR_RELA_FORMAT = 24
ERR_RELOC_BOUNDS = 25
ERR_UNSUPPORTED_RELOC = 26
ERR_SYMBOL_TABLE = 27
ERR_SYMBOL_NOT_EXPORTED = 28
ERR_ENTRY_NOT_FOUND = 29
ERR_ENTRY_TYPE = 30
ERR_ENTRY_RANGE = 31
ERR_STACK_BUDGET = 33
ERR_API_ABI = 35


def to_i32(v: int) -> int:
    v &= 0xFFFFFFFF
    return v - 0x100000000 if v >= 0x80000000 else v


def host_mix(a: int, b: int) -> int:
    return ((a * 0x45D9F3B) ^ ((b + 0x9E3779B9) & 0xFFFFFFFF)) & 0xFFFFFFFF


def u16(b: bytes, off: int) -> int:
    return struct.unpack_from("<H", b, off)[0]


def u32(b: bytes, off: int) -> int:
    return struct.unpack_from("<I", b, off)[0]


def p16(b: bytearray, off: int, val: int) -> None:
    struct.pack_into("<H", b, off, val & 0xFFFF)


def p32(b: bytearray, off: int, val: int) -> None:
    struct.pack_into("<I", b, off, val & 0xFFFFFFFF)


def elf_layout(b: bytes) -> dict:
    if len(b) < 52:
        raise ValueError("ELF 小于 52 字节")
    fields = struct.unpack_from("<16sHHIIIIIHHHHHH", b, 0)
    (_, etype, machine, version, entry, phoff, shoff, _flags, ehsize,
     phentsize, phnum, shentsize, shnum, _shstrndx) = fields
    if phentsize != 32 or phoff + phnum * 32 > len(b):
        raise ValueError("程序头表不完整")
    phdrs = []
    for i in range(phnum):
        off = phoff + i * phentsize
        t, po, pv, _pp, pf, pm, pfl, pa = struct.unpack_from("<8I", b, off)
        phdrs.append({
            "idx": i, "hdr_off": off, "type": t, "offset": po, "vaddr": pv,
            "filesz": pf, "memsz": pm, "flags": pfl, "align": pa,
        })
    loads = [p for p in phdrs if p["type"] == 1 and p["memsz"] > 0]
    if not loads:
        raise ValueError("没有非空 PT_LOAD")

    def v2o(vaddr: int, length: int = 1) -> int:
        for s in loads:
            if vaddr >= s["vaddr"] and (vaddr - s["vaddr"]) + length <= s["filesz"]:
                return s["offset"] + (vaddr - s["vaddr"])
        raise ValueError(f"vaddr 0x{vaddr:x}+0x{length:x} 不在 PT_LOAD 文件支撑区")

    dyn_ph = next((p for p in phdrs if p["type"] == 2), None)
    dyn_tags: dict[int, list[tuple[int, int]]] = {}
    dyn_items = []
    if dyn_ph:
        doff = v2o(dyn_ph["vaddr"], dyn_ph["memsz"])
        for k in range(dyn_ph["memsz"] // 8):
            eoff = doff + k * 8
            tag, val = struct.unpack_from("<iI", b, eoff)
            dyn_items.append((tag, val, eoff))
            if tag == 0:
                break
            dyn_tags.setdefault(tag, []).append((val, eoff))

    def tag1(tag: int):
        lst = dyn_tags.get(tag)
        return lst[0] if lst else (None, None)

    rela_vaddr, _ = tag1(7)
    relasz, _ = tag1(8)
    rela_off = v2o(rela_vaddr, relasz) if rela_vaddr is not None and relasz else None
    hash_vaddr, _ = tag1(4)
    strtab_vaddr, _ = tag1(5)
    symtab_vaddr, _ = tag1(6)
    strsz, _ = tag1(10)
    nchain = 0
    if hash_vaddr is not None:
        nchain = u32(b, v2o(hash_vaddr, 8) + 4)
    elif strtab_vaddr is not None and symtab_vaddr is not None and strtab_vaddr >= symtab_vaddr:
        nchain = (strtab_vaddr - symtab_vaddr) // 16
    syms = []
    if symtab_vaddr is not None and strtab_vaddr is not None and nchain:
        soff = v2o(symtab_vaddr, nchain * 16)
        stroff = v2o(strtab_vaddr, strsz)
        for i in range(nchain):
            e = soff + i * 16
            st_name, st_value, st_size = struct.unpack_from("<III", b, e)
            st_info = b[e + 12]
            st_shndx = u16(b, e + 14)
            end = b.find(b"\x00", stroff + st_name, stroff + strsz)
            name = b[stroff + st_name:end].decode("utf-8", errors="replace") if end >= 0 else ""
            syms.append({
                "idx": i, "off": e, "name_off": st_name, "name": name,
                "value": st_value, "size": st_size, "info": st_info, "shndx": st_shndx,
            })

    sections = []
    if shnum and shoff + shnum * 40 <= len(b):
        for i in range(shnum):
            h = shoff + i * shentsize
            vals = struct.unpack_from("<10I", b, h)
            sections.append({
                "idx": i, "hdr_off": h, "name": vals[0], "type": vals[1],
                "flags": vals[2], "addr": vals[3], "offset": vals[4],
                "size": vals[5], "link": vals[6], "info": vals[7],
                "addralign": vals[8], "entsize": vals[9],
            })

    span_lo = min(s["vaddr"] & ~0xFFF for s in loads)
    span_hi = max((s["vaddr"] + s["memsz"] + 0xFFF) & ~0xFFF for s in loads)
    return {
        "etype": etype, "machine": machine, "version": version, "entry": entry,
        "phoff": phoff, "phnum": phnum, "shoff": shoff, "shnum": shnum,
        "shentsize": shentsize, "ehsize": ehsize, "phdrs": phdrs, "loads": loads,
        "dyn_ph": dyn_ph, "dyn_items": dyn_items, "dyn_tags": dyn_tags,
        "rela_vaddr": rela_vaddr, "relasz": relasz, "rela_off": rela_off,
        "strsz": strsz, "nchain": nchain, "syms": syms, "sections": sections,
        "span_lo": span_lo, "span_hi": span_hi, "span_bytes": span_hi - span_lo,
    }


def build_module(tc: dict, filename: str) -> bytes:
    src = ELF_DIR / "modules" / filename
    is_cxx = src.suffix == ".cpp"
    out_unstrip = MOD_DIR / (src.stem + ".unstripped.elf")
    out = MOD_DIR / (src.stem + ".elf")
    cc = tc["gxx"] if is_cxx else tc["gcc"]
    cmd = [cc] + toolchain.module_cflags(is_cxx) + [
        "-I" + str(ROOT / "include"),
    ] + toolchain.module_ldflags() + [str(src), "-o", str(out_unstrip), "-lgcc"]
    toolchain.run_cmd(cmd)
    # 保留未 strip 副本用于调试，正式测试使用 strip 后 ELF。
    out.write_bytes(out_unstrip.read_bytes())
    toolchain.run_cmd([tc["strip"]] + toolchain.strip_args() + [str(out)])
    data = out.read_bytes()
    lay = elf_layout(data)
    assert lay["etype"] == 3 and lay["machine"] == 94, f"{filename} 不是 Xtensa ET_DYN"
    return data


def has_defined_glob_dat(b: bytes) -> bool:
    lay = elf_layout(b)
    sections = lay["sections"]
    for s in sections:
        if s["type"] != 4 or s["size"] == 0:  # SHT_RELA
            continue
        entsize = s["entsize"] or 12
        for off in range(s["offset"], s["offset"] + s["size"], entsize):
            r_offset, r_info = struct.unpack_from("<II", b, off)
            if (r_info & 0xFF) == 3:
                sym_idx = r_info >> 8
                for d in sections:
                    if d["type"] == 2:  # SHT_DYNSYM
                        shndx = u16(b, d["offset"] + sym_idx * 16 + 14)
                        if shndx != 0:
                            return True
    return False


def entry_symbol(lay: dict) -> dict:
    matches = [s for s in lay["syms"] if s["name"] == "act_module_entry"]
    assert matches, "dynsym 缺少 act_module_entry"
    return matches[0]


def dyn_rela_records(b: bytes, lay: dict) -> list[dict]:
    """从 DT_RELA/DT_RELASZ 权威动态表读取重定位及符号信息（不依赖节头）。"""
    relas = []
    rela_off = lay["rela_off"]
    relasz = lay["relasz"] or 0
    if rela_off is None:
        return relas
    for i in range(relasz // 12):
        off = rela_off + i * 12
        r_offset, r_info, r_addend = struct.unpack_from("<III", b, off)
        sym_idx = r_info >> 8
        sym = lay["syms"][sym_idx] if sym_idx < len(lay["syms"]) else None
        relas.append({
            "off": off, "r_offset": r_offset, "r_info": r_info,
            "r_addend": r_addend, "sym_idx": sym_idx,
            "type": r_info & 0xFF, "sym_name": sym["name"] if sym else "",
            "shndx": sym["shndx"] if sym else None,
        })
    return relas


def find_rela_replace_tag(lay: dict, old_tag: int, new_tag: int, new_val: int) -> tuple[int, bytes]:
    for tag, val, off in lay["dyn_items"]:
        if tag == old_tag:
            out_off = off
            return out_off, struct.pack("<iI", new_tag, new_val)
    raise AssertionError(f"动态表缺少 tag={old_tag} 可用于变异")


def build_case_table(tc: dict) -> list[dict]:
    basic = build_module(tc, "mod_basic.c")
    glob = build_module(tc, "mod_globals.c")
    host = build_module(tc, "mod_host_api.cpp")
    exp_data = build_module(tc, "mod_export_data.c")
    local_glob = build_module(tc, "mod_local_glob.c")
    local_func_glob = build_module(tc, "mod_local_func_glob.c")
    unexp = build_module(tc, "mod_unexported.c")
    spin = build_module(tc, "mod_spin.c")
    oob = build_module(tc, "mod_oob.c")
    findsym = build_module(tc, "mod_findsym.c")

    for label, blob in (("basic", basic), ("globals", glob), ("host_api", host)):
        lay = elf_layout(blob)
        print(f"[elftest] 模块 {label}: size={len(blob)} sha256={hashlib.sha256(blob).hexdigest()} "
              f"e_type={lay['etype']} e_machine={lay['machine']} PT_LOAD={len(lay['loads'])} "
              f"relocs={int(lay['relasz'] or 0) // 12}")
    assert has_defined_glob_dat(local_glob), "mod_local_glob 应包含已定义符号的 GLOB_DAT 重定位"
    assert any(s["shndx"] == 0
               for s in elf_layout(unexp)["syms"] if s["name"] == "missing_export_xyz"), \
        "mod_unexported 应引用未定义外部数据符号"

    lay_b = elf_layout(basic)
    lay_g = elf_layout(glob)
    lay_h = elf_layout(host)
    entry_b = entry_symbol(lay_b)
    non_exec = next(s for s in lay_b["loads"] if not (s["flags"] & 1))

    cases: list[dict] = []

    def add(name, data, mode, expected_err=0, expected_rc=0,
            limit_mode=0, limit_arg=0, log_hex=None, neg_name=None):
        cases.append({
            "name": name, "data": bytes(data), "mode": mode,
            "expected_err": expected_err, "expected_rc": to_i32(expected_rc),
            "limit_mode": limit_mode, "limit_arg": limit_arg,
            "log_hex": log_hex, "neg_name": neg_name,
        })

    host_rc = to_i32(host_mix(7, 11) ^ (5 * 3))
    host_log_hex = b"xtensa-ok".hex()

    # ---- 正向与内部一致性用例 ----
    add("basic", basic, 0, expected_rc=0x12345678)
    add("globals", glob, 0, expected_rc=46)
    add("repeat_globals", glob, 1, expected_rc=46)
    add("host_api", host, 0, expected_rc=host_rc, log_hex=host_log_hex)
    add("export_sym", exp_data, 0, expected_rc=42)
    add("local_glob_dat", local_glob, 0, expected_rc=78)

    # 补充边界：外部 GLOB_DAT 带非零 r_addend，目标地址应为 S + 4，读取 words[1]=99 后返回 100。
    lay_exp = elf_layout(exp_data)
    ext_gds = [r for r in dyn_rela_records(exp_data, lay_exp)
               if r["type"] == 3 and r["sym_name"] == "act_host_counter"]
    assert len(ext_gds) == 1 and ext_gds[0]["r_addend"] == 0
    x = bytearray(exp_data)
    p32(x, ext_gds[0]["off"] + 8, 4)
    assert sum(a != b for a, b in zip(exp_data, x)) <= 4
    add("glob_dat_ext_addend4", x, 0, expected_rc=100)

    # 补充边界：模块内已定义函数地址经 GLOB_DAT 重定位后间接调用（6*13+7=85）。
    lay_lf = elf_layout(local_func_glob)
    fn_gds = [r for r in dyn_rela_records(local_func_glob, lay_lf)
              if r["type"] == 3 and r["sym_name"] == "local_fn" and r["shndx"] != 0]
    assert fn_gds, "mod_local_func_glob 应含已定义 local_fn 的 GLOB_DAT"
    add("local_func_glob_dat", local_func_glob, 0, expected_rc=85)

    b_no_sh = bytearray(host)
    p16(b_no_sh, 48, 0)
    p32(b_no_sh, 32, 0)
    add("no_shdr", b_no_sh, 0, expected_rc=host_rc, log_hex=host_log_hex)

    b_dirty_sh = bytearray(host)
    rela_secs = [s for s in lay_h["sections"] if s["type"] == 4]
    assert rela_secs, "host_api 缺少 SHT_RELA 节供非权威变异测试"
    sh_off = rela_secs[0]["hdr_off"] + 16  # Elf32_Shdr.sh_offset
    p32(b_dirty_sh, sh_off, 0x40)  # 文件内其他合法偏移；加载器必须完全忽略节内容
    add("no_shdr_dirty_sechdr", b_dirty_sh, 0, expected_rc=host_rc, log_hex=host_log_hex)

    add("run_api_smoke", basic, 2, expected_rc=0x12345678)
    add("self_error_text", basic, 4)
    add("self_guard_check", basic, 5)

    # ---- 畸形/不支持 ELF 负例矩阵（精确错误码断言） ----
    def neg(name, data, err, **kw):
        add(name, data, 3, expected_err=err, **kw)

    x = bytearray(basic); x[0] ^= 0xFF
    neg("neg_magic", x, ERR_BAD_MAGIC)
    x = bytearray(basic); x[4] = 2
    neg("neg_class64", x, ERR_BAD_CLASS)
    x = bytearray(basic); x[5] = 2
    neg("neg_endian", x, ERR_BAD_ENDIAN)
    x = bytearray(basic); x[6] = 0
    neg("neg_version_ident", x, ERR_BAD_VERSION)
    x = bytearray(basic); p32(x, 20, 0)
    neg("neg_version_field", x, ERR_BAD_VERSION)
    x = bytearray(basic); p16(x, 18, 62)
    neg("neg_machine", x, ERR_MACHINE)
    x = bytearray(basic); p16(x, 16, 2)
    neg("neg_etype_exec", x, ERR_ELF_TYPE)
    x = bytearray(basic); p16(x, 42, 40)
    neg("neg_phentsize", x, ERR_PHDR)
    x = bytearray(basic); p32(x, 28, len(x) - 8)
    neg("neg_ph_truncated", x, ERR_PHDR)
    neg("neg_file_size_limit", basic, ERR_FILE_SIZE,
        limit_mode=1, limit_arg=len(basic) - 1)
    neg("neg_short_file", basic[:20], ERR_FILE_SIZE)
    neg("neg_phdr_table_truncated", basic[:lay_b["phoff"] + 16], ERR_PHDR)

    x = bytearray(basic)
    p_off = lay_b["loads"][0]["hdr_off"] + 4
    p32(x, p_off, (len(x) & ~3))
    neg("neg_load_offset_oob", x, ERR_SEGMENT_BOUNDS)

    x = bytearray(basic)
    m_off = lay_b["loads"][0]["hdr_off"] + 20
    p32(x, m_off, lay_b["loads"][0]["filesz"] - 4)
    neg("neg_filesz_gt_memsz", x, ERR_SEGMENT_SIZE)

    x = bytearray(basic)
    p0 = lay_b["loads"][0]["hdr_off"]
    p1 = lay_b["loads"][1]["hdr_off"]
    x[p1:p1 + 32] = x[p0:p0 + 32]
    neg("neg_load_overlap", x, ERR_SEGMENT_OVERLAP)

    neg("neg_segment_limit", basic, ERR_SEGMENT_LIMIT, limit_mode=2, limit_arg=1)

    x = bytearray(basic)
    p_align = lay_b["loads"][0]["hdr_off"] + 28
    p32(x, p_align, 0x300)
    neg("neg_align_pow2", x, ERR_ALIGNMENT)

    x = bytearray(basic)
    p32(x, p_align, 0x1000)
    p_vaddr = lay_b["loads"][0]["hdr_off"] + 8
    p32(x, p_vaddr, (lay_b["loads"][0]["vaddr"] + 4))
    neg("neg_align_congruence", x, ERR_ALIGNMENT)

    x = bytearray(basic)
    p32(x, p_align, 4)
    p32(x, p_vaddr, 0xFFFFFFF0)
    neg("neg_addr_overflow", x, ERR_ADDR_OVERFLOW)

    neg("neg_memory_limit", basic, ERR_MEMORY_LIMIT,
        limit_mode=3, limit_arg=lay_b["span_bytes"] - 0x1000)

    # 追加程序头表以干净加入 PT_INTERP，不破坏原 PT_LOAD/PT_DYNAMIC
    orig_ph_bytes = bytes(basic[lay_b["phoff"]:lay_b["phoff"] + lay_b["phnum"] * 32])
    extra_ph = struct.pack("<8I", 3, 0, 0, 0, 0, 0, 4, 4)
    new_phoff = (len(basic) + 3) & ~3
    x = bytearray(basic) + bytearray(new_phoff - len(basic)) + bytearray(orig_ph_bytes + extra_ph)
    p32(x, 28, new_phoff)
    p16(x, 44, lay_b["phnum"] + 1)
    neg("neg_interp", x, ERR_INTERP)

    x = bytearray(basic)
    p32(x, lay_b["dyn_ph"]["hdr_off"] + 0, 0x6FFFFFFE)  # 非 PT_LOAD/PT_DYNAMIC/INTERP
    neg("neg_dynamic_missing", x, ERR_DYNAMIC_MISSING)

    eoff, patch = find_rela_replace_tag(lay_b, 3, 1, 0)  # DT_PLTGOT -> DT_NEEDED
    x = bytearray(basic); x[eoff:eoff + 8] = patch
    neg("neg_dyn_needed", x, ERR_DYNAMIC_NEEDED)

    eoff, patch = find_rela_replace_tag(lay_b, 3, 0x12345678, 0)
    x = bytearray(basic); x[eoff:eoff + 8] = patch
    neg("neg_dyn_unknown_tag", x, ERR_DYNAMIC_TAG)

    eoff, patch = find_rela_replace_tag(lay_b, 3, 17, 0)  # DT_REL 不支持
    x = bytearray(basic); x[eoff:eoff + 8] = patch
    neg("neg_dt_rel_tag", x, ERR_DYNAMIC_TAG)

    eoff, patch = find_rela_replace_tag(lay_b, 3, 9, 8)  # DT_RELAENT=8
    x = bytearray(basic); x[eoff:eoff + 8] = patch
    neg("neg_relaent", x, ERR_RELA_FORMAT)

    eoff, patch = find_rela_replace_tag(lay_b, 3, 8, 13)  # DT_RELASZ=13 且无 DT_RELA
    x = bytearray(basic); x[eoff:eoff + 8] = patch
    neg("neg_relasz_format", x, ERR_RELA_FORMAT)

    assert lay_g["rela_off"] is not None and lay_g["relasz"] >= 12
    roff = lay_g["rela_off"]
    x = bytearray(glob); p32(x, roff + 0, 0x70000000)
    neg("neg_reloc_offset", x, ERR_RELOC_BOUNDS)
    orig_r_offset = u32(glob, roff)
    x = bytearray(glob); p32(x, roff + 0, orig_r_offset + 2)
    neg("neg_reloc_unaligned", x, ERR_RELOC_BOUNDS)
    x = bytearray(glob)
    r_info = u32(glob, roff + 4)
    p32(x, roff + 4, (r_info & ~0xFF) | 20)  # R_XTENSA_SLOT0_OP
    add("neg_reloc_type", x, 3, expected_err=ERR_UNSUPPORTED_RELOC)
    x = bytearray(glob); p32(x, roff + 4, (r_info & ~0xFF) | 1)  # R_XTENSA_32 不支持
    neg("neg_reloc_r32", x, ERR_UNSUPPORTED_RELOC)

    # DT_RELA 指向未映射虚拟地址（不在任何 PT_LOAD 内）
    rela_tag_val_off = None
    for tag, _val, e_off in lay_g["dyn_items"]:
        if tag == 7:
            rela_tag_val_off = e_off + 4
            break
    assert rela_tag_val_off is not None
    x = bytearray(glob); p32(x, rela_tag_val_off, 0x70000000)
    neg("neg_dt_rela_vaddr_oob", x, ERR_DYNAMIC_BOUNDS)

    # 设计 3.6 B.2：R_XTENSA_RELATIVE 要求 sym_idx==0 且 r_addend==0，仅改 r_addend 字段。
    rel5 = next(r for r in dyn_rela_records(glob, lay_g) if r["type"] == 5)
    assert rel5["sym_idx"] == 0 and rel5["r_addend"] == 0
    x = bytearray(glob)
    p32(x, rel5["off"] + 8, 4)
    neg("neg_relative_addend", x, ERR_UNSUPPORTED_RELOC)

    neg("neg_unexported_sym", unexp, ERR_SYMBOL_NOT_EXPORTED, neg_name="missing_export_xyz")

    x = bytearray(basic); p16(x, entry_b["off"] + 14, 0)
    neg("neg_missing_entry", x, ERR_ENTRY_NOT_FOUND)

    x = bytearray(basic); x[entry_b["off"] + 12] = (x[entry_b["off"] + 12] & 0xF0) | 1
    neg("neg_entry_type", x, ERR_ENTRY_TYPE)

    x = bytearray(basic); p32(x, entry_b["off"] + 4, entry_b["value"] + 1)
    neg("neg_entry_odd_align", x, ERR_ENTRY_TYPE)

    x = bytearray(basic)
    p32(x, 24, 0)
    p32(x, entry_b["off"] + 4, non_exec["vaddr"])
    neg("neg_entry_in_bss", x, ERR_ENTRY_RANGE)

    # 指向 PF_X 段的 BSS 尾部（在 memsz 内但超出 filesz）
    pf_x = next(s for s in lay_b["loads"] if s["flags"] & 1)
    tail_addr = (pf_x["vaddr"] + pf_x["filesz"] + 3) & ~3
    assert tail_addr + 4 < non_exec["vaddr"], "PF_X 段后间距不足以构造 BSS 尾部用例"
    x = bytearray(basic)
    p32(x, 24, 0)
    p32(x, pf_x["hdr_off"] + 20, pf_x["memsz"] + (tail_addr - (pf_x["vaddr"] + pf_x["filesz"])) + 16)
    p32(x, entry_b["off"] + 4, tail_addr)
    neg("neg_entry_bss_tail", x, ERR_ENTRY_RANGE)

    x = bytearray(basic)
    p16(x, 48, 1); p16(x, 46, 40); p32(x, 32, len(x) - 8)
    neg("neg_section_table_oob", x, ERR_SECTION_BOUNDS)

    # 运行前栈余量门禁 / API ABI 门禁（加载成功后调用前拒绝）
    add("neg_stack_budget", basic, 6, expected_err=ERR_STACK_BUDGET)
    add("neg_api_abi", basic, 7, expected_err=ERR_API_ABI)

    # 自定义 ElfLimits 调用前门禁（max_arg_bytes / min_stack_free_bytes）及 elfRun 透传
    add("custom_limits_enforced", basic, 9)

    # elfFindSymbol 正反例（T1 ABI v2）：入口函数命中、数据符号/未定义名字被过滤
    lay_fs = elf_layout(findsym)
    probe = [s for s in lay_fs["syms"]
             if s["name"] == "g_findsym_probe_data" and s["shndx"] != 0]
    assert probe and (probe[0]["info"] & 0x0F) == 1, \
        "mod_findsym 必须在 dynsym 中导出已定义的 STT_OBJECT 数据符号"
    add("findsym", findsym, 10)

    # 解析/加载模糊输入自检（不调用随机变异后的机器码入口）
    add("fuzz", glob, 8, expected_rc=103)

    # 跑飞/越界模块：数据入表供独立 QEMU 进程按名运行
    add("spin", spin, 0, expected_rc=0)
    add("oob", oob, 0, expected_rc=0)
    return cases


def write_cases_header(cases: list[dict]) -> None:
    lines = [
        "#pragma once",
        "#include <stdint.h>",
        "struct EmbeddedCase {",
        "  const char* name;",
        "  const uint8_t* data;",
        "  uint32_t size;",
        "  const char* sha256;",
        "  int32_t expected_err;",
        "  uint32_t mode;",
        "  uint32_t limit_mode;",
        "  uint32_t limit_arg;",
        "  int32_t expected_rc;",
        "};",
    ]
    for i, c in enumerate(cases):
        raw = c["data"]
        lines.append(f"static const uint8_t kBlob{i}[] = {{")
        for pos in range(0, len(raw), 16):
            chunk = raw[pos:pos + 16]
            lines.append("  " + ",".join(str(v) for v in chunk) + ",")
        lines.append("};")
    lines.append("static const EmbeddedCase kCases[] = {")
    for i, c in enumerate(cases):
        sha = hashlib.sha256(c["data"]).hexdigest()
        lines.append(
            f"  {{{json.dumps(c['name'])}, kBlob{i}, {len(c['data'])}u, \"{sha}\", "
            f"{c['expected_err']}, {c['mode']}u, {c['limit_mode']}u, "
            f"{c['limit_arg']}u, {c['expected_rc']}}},"
        )
    lines.append("};")
    lines.append(f"static const uint32_t kCaseCount = {len(cases)}u;")
    (GEN_DIR / "cases_blob.h").write_text("\n".join(lines) + "\n", encoding="utf-8")


def build_harness(tc: dict) -> str:
    cmd = (
        [tc["gxx"]] + toolchain.harness_cflags() + toolchain.harness_ldflags() + [
            "-I" + str(ROOT / "include"),
            "-I" + str(ROOT / "src"),
            "-I" + str(GEN_DIR),
            str(ROOT / "src" / "elf_loader.cpp"),
            str(ELF_DIR / "harness_main.cpp"),
            str(ELF_DIR / "xtensa_runtime.S"),
            "-o", str(HARNESS), "-lgcc",
        ]
    )
    toolchain.run_cmd(cmd)
    nm_out = toolchain.run_cmd([tc["nm"], "-u", str(HARNESS)]).stdout
    assert not nm_out.strip(), f"harness 存在未定义符号：\n{nm_out}"
    objdump_out = toolchain.run_cmd([tc["objdump"], "-d", str(HARNESS)]).stdout
    assert "muluh" not in objdump_out, "QEMU 8.2 xtensa 不支持 muluh，harness 仍含该指令"
    return str(HARNESS)


def parse_kv_line(line: str) -> dict:
    out = {}
    for tok in line.split()[1:]:
        if "=" in tok:
            k, v = tok.split("=", 1)
            out[k] = v
    return out


def qemu_cmd(qemu: str, harness: str, case_name: str, trace: Path | None = None) -> list[str]:
    cmd = [qemu]
    if trace is not None:
        cmd += ["-d", "in_asm,exec,nochain", "-D", str(trace)]
    cmd += [harness, case_name]
    return cmd


def check_positive_run(qemu: str, harness: str, c: dict, run_trace: bool = True) -> tuple[bool, str]:
    name = c["name"]
    trace = TRACE_DIR / f"{name}.log" if run_trace else None
    proc = subprocess.run(qemu_cmd(qemu, harness, name, trace),
                          capture_output=True, text=True, timeout=5.0)
    assert proc.returncode == 0, f"用例 {name} QEMU 退出码 {proc.returncode}：\n{proc.stdout}\n{proc.stderr}"
    lines = proc.stdout.splitlines()
    assert f"CASE_OK {name}" in lines, f"用例 {name} 缺少 CASE_OK：\n{proc.stdout}"
    results = [ln for ln in lines if ln.startswith("RESULT ")]
    assert len(results) == 1, f"RESULT 行数量异常：{results}"
    r = parse_kv_line(results[0])
    assert r.get("outcome") == "ran", f"{name} outcome 异常：{r}"
    assert int(r["err"]) == 0, f"{name} err={r['err']}：\n{proc.stdout}"
    assert int(r["rc"]) == c["expected_rc"], f"{name} 返回值 {r['rc']} != {c['expected_rc']}"
    assert int(r["live"]) == 0 and int(r["canary"]) == 1, f"{name} 泄漏/canary 异常：{r}"
    if name not in ("self_error_text", "self_guard_check"):
        assert int(r["entry_called"]) == 1, f"{name} 未进入模块入口：{r}"

    log_lines = [ln for ln in lines if ln.startswith("LOG_HEX ")]
    if log_lines:
        lg = parse_kv_line(log_lines[0])
        expected_hex = c["log_hex"] or ""
        assert lg.get("hex", "") == expected_hex, \
            f"{name} 日志 hex 不符：{lg.get('hex')} != {expected_hex}"

    if name == "repeat_globals":
        assert "REPEAT_OK first_rc=46 second_rc=46" in proc.stdout, proc.stdout

    entry_hit = False
    if run_trace and c["mode"] in (0, 1, 2) and name not in ("self_error_text", "self_guard_check"):
        infos = [parse_kv_line(ln) for ln in lines if ln.startswith("ELF_INFO ")]
        assert infos, f"{name} 缺少 ELF_INFO：{proc.stdout}"
        info = infos[0]
        assert int(info["etype"]) == 3 and int(info["machine"]) == 94
        assert info["sha256"] == hashlib.sha256(c["data"]).hexdigest()
        exec_lo, exec_hi = int(info["exec_lo"], 16), int(info["exec_hi"], 16)
        entry = int(info["entry"], 16)
        assert exec_lo <= entry < exec_hi, f"入口不在可执行映射区间：{info}"
        trace_text = trace.read_text(encoding="utf-8", errors="replace")
        pcs = [int(m.group(1), 16) for m in re.finditer(r"(?m)^0x([0-9a-fA-F]+):", trace_text)]
        exec_pcs = [int(m.group(1), 16) for m in re.finditer(
            r"(?m)^Trace \d+: \S+ \[[0-9a-fA-F]+/([0-9a-fA-F]+)/", trace_text)]
        hits = [pc for pc in exec_pcs if exec_lo <= pc < exec_hi]
        assert hits, f"QEMU exec trace 无 PC 落在模块可执行区 [{exec_lo:#x},{exec_hi:#x}) 内"
        entry_hit = entry in pcs and entry in exec_pcs
        assert entry in pcs, f"{name} 的入口地址 {entry:#x} 未出现在 QEMU in_asm trace 中"
        assert entry in exec_pcs, f"{name} 的入口 TB {entry:#x} 未出现在 QEMU exec 执行 trace 中"
        assert entry_hit
        return True, (f"exec_tb_hits={len(hits)} exec_range=[{exec_lo:#x},{exec_hi:#x}) "
                      f"entry_exact_hit=1 exec_entry_hit=1")
    return True, ""


def check_toolchain_missing_error() -> None:
    code = (
        "import sys\n"
        f"sys.path.insert(0, {str(ELF_DIR)!r})\n"
        "import toolchain\n"
        "try:\n"
        "    toolchain.find_toolchain()\n"
        "except RuntimeError as e:\n"
        "    print(str(e))\n"
        "    sys.exit(0)\n"
        "sys.exit(1)\n"
    )
    env = {"PATH": "", "XTENSA_TOOLCHAIN_DIR": "/nonexistent/xtensa-toolchain"}
    p = subprocess.run([sys.executable, "-c", code], env=env,
                       capture_output=True, text=True, timeout=10.0)
    assert p.returncode == 0 and "安装/配置指引" in p.stdout, \
        f"缺工具链探测未明确报错：{p.stdout} {p.stderr}"

    code_q = (
        "import sys\n"
        f"sys.path.insert(0, {str(ELF_DIR)!r})\n"
        "import toolchain\n"
        "try:\n"
        "    toolchain.find_qemu()\n"
        "except RuntimeError as e:\n"
        "    print(str(e))\n"
        "    sys.exit(0)\n"
        "sys.exit(1)\n"
    )
    p2 = subprocess.run([sys.executable, "-c", code_q],
                        env={"PATH": "", "QEMU_XTENSA": "/nonexistent/qemu-xtensa"},
                        capture_output=True, text=True, timeout=10.0)
    assert p2.returncode == 0 and "安装/配置指引" in p2.stdout, \
        f"缺 QEMU 探测未明确报错：{p2.stdout} {p2.stderr}"


def _to_text(s) -> str:
    if s is None:
        return ""
    if isinstance(s, bytes):
        return s.decode("utf-8", errors="replace")
    return s


def test_elf_loader() -> None:
    tc = toolchain.find_toolchain()
    qemu = toolchain.find_qemu()
    gcc_ver = toolchain.run_cmd([tc["gcc"], "--version"]).stdout.splitlines()[0]
    gxx_ver = toolchain.run_cmd([tc["gxx"], "--version"]).stdout.splitlines()[0]
    qemu_ver = subprocess.run([qemu, "--version"], capture_output=True, text=True,
                              check=True).stdout.splitlines()[0]
    print(f"[elftest] gcc: {gcc_ver}")
    print(f"[elftest] g++: {gxx_ver}")
    print(f"[elftest] 模拟器: {qemu_ver} ({qemu})")

    check_toolchain_missing_error()
    for d in (MOD_DIR, GEN_DIR, TRACE_DIR):
        d.mkdir(parents=True, exist_ok=True)

    cases = build_case_table(tc)
    write_cases_header(cases)
    harness = build_harness(tc)
    print(f"[elftest] harness 交叉编译完成，nm -u 未定义符号为 0，内嵌用例数={len(cases)}")

    # 确认 list 表与 Python 表完全一致
    lp = subprocess.run([qemu, harness, "list"], capture_output=True, text=True, timeout=10.0)
    assert lp.returncode == 0, lp.stdout + lp.stderr
    listed = sorted(ln.split()[1] for ln in lp.stdout.splitlines() if ln.startswith("CASE "))
    assert listed == sorted(c["name"] for c in cases), "harness list 与生成用例表不一致"

    pos_cases = [c for c in cases if c["expected_err"] == 0 and c["mode"] in (0, 1, 2)
                 and c["name"] not in ("spin", "oob")]
    neg_cases = [c for c in cases if c["mode"] in (3, 6, 7)]
    self_cases = [c for c in cases if c["mode"] in (4, 5, 8, 9, 10)]
    assert len(pos_cases) >= 8 and len(neg_cases) >= 25

    for c in pos_cases:
        _, evidence = check_positive_run(qemu, harness, c, run_trace=True)
        print(f"[elftest] 正向 PASS {c['name']}: expected_rc={c['expected_rc']} "
              f"log={c['log_hex'] or ''} {evidence}")

    for c in self_cases:
        proc = subprocess.run([qemu, harness, c["name"]], capture_output=True, text=True, timeout=10.0)
        assert proc.returncode == 0 and f"CASE_OK {c['name']}" in proc.stdout.splitlines(), proc.stdout
        if c["mode"] == 8:
            assert "FUZZ_OK rounds=103" in proc.stdout, proc.stdout
            r = parse_kv_line([ln for ln in proc.stdout.splitlines() if ln.startswith("RESULT ")][0])
            assert int(r["live"]) == 0 and int(r["canary"]) == 1, r
            fz = next(ln for ln in proc.stdout.splitlines() if ln.startswith("FUZZ_OK "))
            print(f"[elftest] 自检 PASS {c['name']}: {fz}")
        elif c["mode"] == 9:
            assert "LIMITS_INFO stack_custom=1 arg_custom=1 run_forward=1" in proc.stdout, proc.stdout
            r = parse_kv_line([ln for ln in proc.stdout.splitlines() if ln.startswith("RESULT ")][0])
            assert int(r["live"]) == 0 and int(r["canary"]) == 1, r
            print(f"[elftest] 自检 PASS {c['name']}: 自定义 min_stack_free_bytes/max_arg_bytes 与 elfRun 透传生效")
        elif c["mode"] == 10:
            r = parse_kv_line([ln for ln in proc.stdout.splitlines() if ln.startswith("RESULT ")][0])
            assert int(r["live"]) == 0 and int(r["canary"]) == 1, r
            assert "FINDSYM_OK entry_match=1 data_rejected=1 missing_null=1 live=0" in proc.stdout, proc.stdout
            print(f"[elftest] 自检 PASS {c['name']}: elfFindSymbol 入口命中/数据符号过滤/未知名字为空")
        else:
            print(f"[elftest] 自检 PASS {c['name']}")

    deferred_failures: list[str] = []
    for c in neg_cases:
        name = c["name"]
        try:
            proc = subprocess.run([qemu, harness, name], capture_output=True, text=True, timeout=5.0)
            assert proc.returncode == 0, f"负例 {name} 进程异常退出 {proc.returncode}：\n{proc.stdout}\n{proc.stderr}"
            lines = proc.stdout.splitlines()
            assert f"CASE_OK {name}" in lines, f"负例 {name} 未通过 harness 内部核对：\n{proc.stdout}"
            rlines = [ln for ln in lines if ln.startswith("RESULT ")]
            assert len(rlines) == 1, proc.stdout
            r = parse_kv_line(rlines[0])
            assert r["outcome"] == "reject" and int(r["err"]) == c["expected_err"], \
                f"负例 {name} 错误码 {r.get('err')} != 预期 {c['expected_err']}：{r}"
            assert int(r["live"]) == 0 and int(r["canary"]) == 1 and int(r["entry_called"]) == 0, \
                f"负例 {name} 泄漏/canary/误调用异常：{r}"
            if name == "neg_reloc_type":
                assert int(r["aux"]) == 20, f"负例 aux 应为未知重定位类型 20：{r}"
            if name == "neg_relative_addend":
                assert int(r["aux"]) == 5, f"负例 aux 应为 RELATIVE 类型 5：{r}"
            if c["neg_name"]:
                assert c["neg_name"] in r.get("detail", ""), \
                    f"未导出符号负例 detail 不含符号名 {c['neg_name']}：{r}"
        except AssertionError as exc:
            deferred_failures.append(str(exc))
            print(f"[elftest] 负例 FAIL {name}: {exc}")
            continue
        print(f"[elftest] 负例 PASS {name}: err={r['err']} ({r['err_name']}) "
              f"aux={r['aux']} detail={r.get('detail')} live=0 canary=1")

    # all 模式在同一进程连续跑全部非致命用例，检验跨用例槽位复用与无累积泄漏
    ap = subprocess.run([qemu, harness, "all"], capture_output=True, text=True, timeout=20.0)
    expected_nonfatal = len(cases) - 2  # 排除 spin 与 oob
    if ap.returncode != 0 or ap.stdout.count("CASE_PASS ") != expected_nonfatal:
        deferred_failures.append(f"all 模式失败 rc={ap.returncode} CASE_PASS={ap.stdout.count('CASE_PASS ')}")
    else:
        assert "ISOLATED_FATAL spin" in ap.stdout and "ISOLATED_FATAL oob" in ap.stdout
        print(f"[elftest] 单进程 all 模式 PASS：连续 {expected_nonfatal} 个非致命用例全部通过且无泄漏/canary 破坏")

    # 死循环墙钟预算拦截
    spin_case = next(c for c in cases if c["name"] == "spin")
    caught_timeout = False
    timeout_out = ""
    try:
        subprocess.run([qemu, harness, "spin"], capture_output=True, text=True, timeout=3.0)
    except subprocess.TimeoutExpired as e:
        caught_timeout = True
        timeout_out = _to_text(e.stdout) + _to_text(e.stderr)
    assert caught_timeout, "死循环模块未在 3.0s 墙钟预算内被中止"
    assert "ELF_INFO case=spin" in timeout_out, f"超时前未确认加载完成：{timeout_out}"
    assert "CASE_OK" not in timeout_out and "outcome=ran" not in timeout_out, timeout_out

    # exec trace（非仅翻译缓存）证明循环体 TB 被反复执行，排除 QEMU 启动/加载阶段卡死。
    spin_trace = TRACE_DIR / "spin_exec_probe.log"
    try:
        subprocess.run([qemu, "-d", "exec,nochain", "-D", str(spin_trace), harness, "spin"],
                       capture_output=True, text=True, timeout=0.3)
        raise AssertionError("死循环模块在 exec trace 探针中提前退出")
    except subprocess.TimeoutExpired as e:
        so = _to_text(e.stdout)
        sinfos = [parse_kv_line(ln) for ln in so.splitlines() if ln.startswith("ELF_INFO ")]
        assert sinfos, f"死循环探针超时前缺少 ELF_INFO：{so}"
        s_lo, s_hi, s_entry = (int(sinfos[0]["exec_lo"], 16), int(sinfos[0]["exec_hi"], 16),
                               int(sinfos[0]["entry"], 16))
    try:
        spin_exec_text = spin_trace.read_text(encoding="utf-8", errors="replace")
    finally:
        spin_trace.unlink(missing_ok=True)
    spin_exec_pcs = [int(m.group(1), 16) for m in re.finditer(
        r"(?m)^Trace \d+: \S+ \[[0-9a-fA-F]+/([0-9a-fA-F]+)/", spin_exec_text)]
    mod_counts = Counter(pc for pc in spin_exec_pcs if s_lo <= pc < s_hi)
    max_loop_hits = max(mod_counts.values(), default=0)
    assert s_entry in mod_counts and len(mod_counts) >= 2 and max_loop_hits >= 20, \
        f"未证明循环体重复执行：entry={s_entry:#x} hits={dict(mod_counts)}"
    print(f"[elftest] 死循环拦截 PASS：caught=TimeoutExpired timeout_s=3.0 budget_mode=wall_clock "
          f"logical_error=ELF_ERR_BUDGET_EXCEEDED(39) entry_exec_hit=1 loop_tb_max_hits={max_loop_hits}")
    check_positive_run(qemu, harness, next(c for c in cases if c["name"] == "basic"), run_trace=False)
    print("[elftest] 死循环后新 QEMU 进程 basic 复跑 PASS")

    # 越界写未映射地址触发 SIGSEGV，并用最后执行的 TB/PC 证明崩溃点位于模块代码段。
    oob_trace = TRACE_DIR / "oob_exec_cpu.log"
    oob_proc = subprocess.run(
        [qemu, "-d", "exec,cpu,nochain", "-D", str(oob_trace), harness, "oob"],
        capture_output=True, text=True, timeout=5.0)
    try:
        oob_trace_text = oob_trace.read_text(encoding="utf-8", errors="replace")
    finally:
        oob_trace.unlink(missing_ok=True)
    oob_out = oob_proc.stdout + oob_proc.stderr
    assert oob_proc.returncode == -11 or "Segmentation fault" in oob_out, \
        f"越界模块未触发 SIGSEGV：rc={oob_proc.returncode} {oob_out}"
    assert "CASE_OK" not in oob_out and "outcome=ran" not in oob_out, oob_out
    oinfos = [parse_kv_line(ln) for ln in oob_proc.stdout.splitlines() if ln.startswith("ELF_INFO ")]
    assert oinfos, oob_out
    o_lo, o_hi, o_entry = (int(oinfos[0]["exec_lo"], 16), int(oinfos[0]["exec_hi"], 16),
                           int(oinfos[0]["entry"], 16))
    last_exec_pcs = [int(m.group(1), 16) for m in re.finditer(
        r"(?m)^Trace \d+: \S+ \[[0-9a-fA-F]+/([0-9a-fA-F]+)/", oob_trace_text)]
    last_cpu_pcs = [int(m.group(1), 16) for m in re.finditer(r"(?m)^PC=([0-9a-fA-F]+)", oob_trace_text)]
    assert last_exec_pcs and last_cpu_pcs, "越界 trace 缺少 exec 或 cpu PC"
    crash_pc = last_cpu_pcs[-1]
    assert crash_pc == last_exec_pcs[-1] and o_lo <= crash_pc < o_hi and crash_pc >= o_entry, \
        f"崩溃 PC 不在模块可执行代码段：pc={crash_pc:#x} last_exec={last_exec_pcs[-1]:#x} range=[{o_lo:#x},{o_hi:#x})"
    print(f"[elftest] 越界拦截 PASS：qemu_returncode={oob_proc.returncode} crash_pc={crash_pc:#x} "
          f"module_exec_range=[{o_lo:#x},{o_hi:#x}) crash_pc_in_module=1 逻辑分类标签=ELF_ERR_MEMORY_FAULT(38)")
    check_positive_run(qemu, harness, next(c for c in cases if c["name"] == "basic"), run_trace=False)
    print("[elftest] 越界后新 QEMU 进程 basic 复跑 PASS")
    print("[elftest] 真机硬件运行未覆盖（沙箱无 ESP32-S3 真机）；QEMU 防护模式：独立进程 + "
          "墙钟超时(budget_mode=wall_clock) + PROT_NONE guard/unmapped SIGSEGV（非指令计数器/进程内 hook）")
    if deferred_failures:
        raise AssertionError(f"{len(deferred_failures)} 项断言失败：" + " | ".join(deferred_failures))


if __name__ == "__main__":
    try:
        test_elf_loader()
    except Exception as exc:
        print(f"[FAIL] test_elf_loader: {exc}", file=sys.stderr)
        raise
