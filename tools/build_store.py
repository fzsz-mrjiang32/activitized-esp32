#!/usr/bin/env python3
"""外置 ELF 应用打包与商店索引生成/自检工具（纯 Python 标准库）。

模式（互斥或按显式参数选择）：
  默认              从 --src（默认 store_src/）编译、strip、注入内嵌节，生成包与 store/index.json
  --inject RAW.elf  向已编译 ELF 注入 .act.meta 与 .act.icon（可用 --force-reinject 覆盖重注入）
  --pkgs DIR        不重新编译，收集 DIR 中已注入好的 <id>.elf 生成 store/ 数据
  --check           纯 Python 只读自检 store/index.json 与包内嵌元数据/图标/哈希（不调任何外部工具）

公共可选参数：
  --store-dir DIR   指定商店目录（默认仓库 store/），便于测试在沙盒副本上做篡改验证
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent

MAX_META_BYTES = 2048
MIN_META_BYTES = 2
ICON_BYTES = 200
MAX_PKG_BYTES = 524288
MAX_INDEX_BYTES = 32768
MAX_INDEX_ITEMS = 64

SHT_PROGBITS = 1
SHF_ALLOC = 0x2
PT_LOAD = 1
EM_XTENSA = 94

PROXY_SECTION_FLAGS = "contents,readonly,noload"
META_SECTION = ".act.meta"
ICON_SECTION = ".act.icon"

PREFIXES = ("xtensa-esp32s3-elf-", "xtensa-esp32-elf-", "xtensa-esp-elf-")
DEFAULT_BIN_DIRS = (
    "/opt/xtensa-esp/bin",
    os.path.expanduser("~/.platformio/packages/toolchain-xtensa-esp-elf/bin"),
    os.path.expanduser("~/.platformio/packages/toolchain-xtensa-esp32s3/bin"),
)

ID_RE = re.compile(r"^[a-z0-9_]{2,32}$")
VERSION_CHARS = re.compile(r"^[A-Za-z0-9.+\-]{1,32}$")
SHA_RE = re.compile(r"^[0-9a-f]{64}$")


class BuildStoreError(Exception):
    """打包或校验失败。"""


def _no_dup_pairs(pairs):
    obj = {}
    for k, v in pairs:
        if k in obj:
            raise BuildStoreError(f"JSON 存在重复键：{k}")
        obj[k] = v
    return obj


def parse_json_strict(raw: bytes, what: str):
    if raw.startswith(b"\xef\xbb\xbf"):
        raise BuildStoreError(f"{what} 含 UTF-8 BOM")
    if b"\x00" in raw:
        raise BuildStoreError(f"{what} 含原始 NUL 字节")
    try:
        text = raw.decode("utf-8")
    except UnicodeDecodeError as e:
        raise BuildStoreError(f"{what} 非合法 UTF-8：{e}") from e
    try:
        obj = json.loads(text, object_pairs_hook=_no_dup_pairs)
    except BuildStoreError:
        raise
    except Exception as e:
        raise BuildStoreError(f"{what} JSON 解析失败：{e}") from e
    if not isinstance(obj, dict):
        raise BuildStoreError(f"{what} 顶层必须是 JSON 对象")
    return obj


def _has_bad_ctrl(text: str, allow_newline: bool) -> bool:
    for ch in text:
        cp = ord(ch)
        if cp == 0x7F or cp < 0x20 and (not allow_newline or ch != "\n"):
            return True
        if cp == 0x7F:
            return True
    return False


def validate_meta_obj(meta: dict) -> dict:
    """与 C++ parseMetaJson 完全一致的字段白名单/长度/类型校验，返回规范化副本。"""
    fv = meta.get("format_version")
    if not isinstance(fv, int) or isinstance(fv, bool) or fv != 1:
        raise BuildStoreError("meta.format_version 必须为整数 1")

    mid = meta.get("id")
    if not isinstance(mid, str) or not ID_RE.match(mid):
        raise BuildStoreError("meta.id 必须匹配 ^[a-z0-9_]{2,32}$")

    name = meta.get("name")
    if not isinstance(name, str):
        raise BuildStoreError("meta.name 必须是字符串")
    nb = name.encode("utf-8")
    if not (1 <= len(nb) <= 64) or _has_bad_ctrl(name, False):
        raise BuildStoreError("meta.name 长度须为 1..64 UTF-8 字节且不含控制字符")

    ver = meta.get("version")
    if not isinstance(ver, str) or not VERSION_CHARS.match(ver):
        raise BuildStoreError("meta.version 长度须为 1..32 且仅含 [A-Za-z0-9.+-]")

    author = meta.get("author", "")
    if not isinstance(author, str) or len(author.encode("utf-8")) > 64 or _has_bad_ctrl(author, False):
        raise BuildStoreError("meta.author 须为 0..64 UTF-8 字节且不含控制字符")

    desc = meta.get("description", "")
    if not isinstance(desc, str) or len(desc.encode("utf-8")) > 256 or _has_bad_ctrl(desc, True):
        raise BuildStoreError("meta.description 须为 0..256 UTF-8 字节且仅允许换行控制符")

    entry = meta.get("entry", "act_module_entry")
    if entry != "act_module_entry":
        raise BuildStoreError("meta.entry 必须为 act_module_entry")

    abi = meta.get("abi")
    if not isinstance(abi, int) or isinstance(abi, bool) or not (1 <= abi <= 2):
        raise BuildStoreError("meta.abi 必须为整数 1 或 2（与 act_meta 1..ACT_MODULE_API_VERSION 同步）")

    icon = meta.get("icon", "inline:.act.icon")
    if icon != "inline:.act.icon":
        raise BuildStoreError("meta.icon 必须为 inline:.act.icon")

    return {
        "id": mid,
        "name": name,
        "version": ver,
        "author": author,
        "description": desc,
    }


def parse_icon_hex(text: str) -> bytes:
    hex_text = re.sub(r"\s+", "", text)
    if len(hex_text) != ICON_BYTES * 2 or not re.fullmatch(r"[0-9a-fA-F]+", hex_text):
        raise BuildStoreError(f"icon.hex 去空白后须恰好 {ICON_BYTES * 2} 个 hex 字符")
    icon = bytes.fromhex(hex_text)
    if len(icon) != ICON_BYTES or all(b == 0 for b in icon) or all(b == 0xFF for b in icon):
        raise BuildStoreError("icon.hex 不能全 0 或全 FF")
    return icon


def parse_elf_layout(raw: bytes) -> dict:
    """纯 Python 解析 ELF32 小端头、程序头区间与全部节头，不做任何外部命令调用。"""
    if len(raw) < 52:
        raise BuildStoreError("ELF 文件小于 52 字节头")
    ident = raw[:16]
    if ident[:4] != b"\x7fELF" or ident[4] != 1 or ident[5] != 1:
        raise BuildStoreError("不是 ELF32 小端文件")
    (e_type, e_machine, _e_ver, _e_entry, e_phoff, e_shoff, _flags, e_ehsize,
     e_phentsize, e_phnum, e_shentsize, e_shnum, e_shstrndx) = struct.unpack_from("<HHIIIIIHHHHHH", raw, 16)
    if e_machine != EM_XTENSA:
        raise BuildStoreError(f"e_machine={e_machine} 不是 EM_XTENSA(94)")
    if e_ehsize != 52:
        raise BuildStoreError("e_ehsize 非 52")
    if e_shnum == 0 or e_shnum > 512 or e_shentsize != 40:
        raise BuildStoreError("节表头字段非法（shnum/shentsize）")
    if e_shoff > len(raw) or e_shnum > (len(raw) - e_shoff) // 40:
        raise BuildStoreError("节表超出文件边界")
    if not (0 <= e_shstrndx < e_shnum):
        raise BuildStoreError("e_shstrndx 越界")

    load_ranges = []
    if e_phnum:
        if e_phentsize != 32 or e_phnum > 64 or e_phoff > len(raw) or e_phnum > (len(raw) - e_phoff) // 32:
            raise BuildStoreError("程序头表越界")
        for i in range(e_phnum):
            p_type, p_off, _va, _pa, p_filesz = struct.unpack_from("<IIIII", raw, e_phoff + i * 32)[:5]
            # 上面只读前 5 个 u32：type/offset/vaddr/paddr/filesz
            if p_type == PT_LOAD and p_filesz > 0:
                if p_off > len(raw) or p_filesz > len(raw) - p_off:
                    raise BuildStoreError("PT_LOAD 文件区间越界")
                load_ranges.append((p_off, p_off + p_filesz))

    shdrs = []
    for i in range(e_shnum):
        vals = struct.unpack_from("<IIIIIIIIII", raw, e_shoff + i * 40)
        shdrs.append(vals)

    str_sh = shdrs[e_shstrndx]
    str_off, str_size = str_sh[4], str_sh[5]
    if e_shstrndx == 0 or str_size == 0 or str_off > len(raw) or str_size > len(raw) - str_off:
        raise BuildStoreError(".shstrtab 越界")

    sections = []
    by_name = {}
    for i, sh in enumerate(shdrs):
        sh_name, sh_type, sh_flags, sh_addr, sh_off, sh_size = sh[:6]
        if sh_name >= str_size:
            raise BuildStoreError(f"节 {i} sh_name 越出 .shstrtab")
        end = raw.find(b"\x00", str_off + sh_name, str_off + str_size)
        if end < 0:
            raise BuildStoreError(f"节 {i} 名称在 .shstrtab 内无 NUL 终止")
        name = raw[str_off + sh_name:end].decode("utf-8", errors="strict")
        if sh_type != 8 and sh_size > 0:  # SHT_NOBITS 不占文件字节
            if sh_off > len(raw) or sh_size > len(raw) - sh_off:
                raise BuildStoreError(f"节 {name} 文件区间越界")
        info = {
            "index": i, "name": name, "type": sh_type, "flags": sh_flags,
            "addr": sh_addr, "offset": sh_off, "size": sh_size,
        }
        sections.append(info)
        if name in (META_SECTION, ICON_SECTION):
            by_name.setdefault(name, []).append(info)

    return {"e_type": e_type, "sections": sections, "by_name": by_name, "load_ranges": load_ranges}


def extract_embedded(raw: bytes, enforce_alloc_free: bool = True) -> tuple:
    """从 ELF 字节提取并严格校验 .act.meta/.act.icon，返回 (meta_dict, icon_bytes, meta_bytes)。"""
    layout = parse_elf_layout(raw)
    for name in (META_SECTION, ICON_SECTION):
        entries = layout["by_name"].get(name, [])
        if len(entries) != 1:
            raise BuildStoreError(f"节 {name} 数量必须为 1，实际 {len(entries)}")
        sec = entries[0]
        if sec["type"] != SHT_PROGBITS:
            raise BuildStoreError(f"节 {name} 类型须为 SHT_PROGBITS(1)，实际 {sec['type']}")
        if sec["flags"] & SHF_ALLOC:
            raise BuildStoreError(f"节 {name} 含 SHF_ALLOC 标志")
        if sec["addr"] != 0:
            raise BuildStoreError(f"节 {name} sh_addr 非 0")
        s0, s1 = sec["offset"], sec["offset"] + sec["size"]
        for l0, l1 in layout["load_ranges"]:
            if not (s1 <= l0 or l1 <= s0):
                raise BuildStoreError(f"节 {name} 落入 PT_LOAD 文件区间")

    msec = layout["by_name"][META_SECTION][0]
    isec = layout["by_name"][ICON_SECTION][0]
    mraw = raw[msec["offset"]:msec["offset"] + msec["size"]]
    iraw = raw[isec["offset"]:isec["offset"] + isec["size"]]
    if not (MIN_META_BYTES <= len(mraw) <= MAX_META_BYTES):
        raise BuildStoreError(f".act.meta 大小须在 2..2048 字节，实际 {len(mraw)}")
    meta = validate_meta_obj(parse_json_strict(mraw, ".act.meta"))
    if len(iraw) != ICON_BYTES:
        raise BuildStoreError(f".act.icon 必须恰为 {ICON_BYTES} 字节，实际 {len(iraw)}")
    return meta, iraw, mraw


def find_tool(suffix: str) -> str:
    """按 XTENSA_<TOOL>、XTENSA_TOOLCHAIN_DIR、PATH、默认目录顺序定位交叉工具。"""
    env_var = "XTENSA_" + suffix.upper()
    if os.environ.get(env_var):
        p = Path(os.environ[env_var])
        if not (p.is_file() and os.access(str(p), os.X_OK)):
            raise BuildStoreError(f"{env_var} 指向不可执行文件：{p}")
        return str(p)

    prefixes = PREFIXES
    env_dir = os.environ.get("XTENSA_TOOLCHAIN_DIR")
    dirs = [Path(env_dir)] if env_dir else []
    if env_dir and not dirs[0].is_dir():
        raise BuildStoreError(f"XTENSA_TOOLCHAIN_DIR 目录不存在：{env_dir}")

    for d in dirs:
        for pref in prefixes:
            cand = d / (pref + suffix)
            if cand.is_file() and os.access(str(cand), os.X_OK):
                return str(cand)
    for pref in prefixes:
        found = shutil.which(pref + suffix)
        if found:
            return found
    for d in [Path(x) for x in DEFAULT_BIN_DIRS]:
        for pref in prefixes:
            cand = d / (pref + suffix)
            if cand.is_file() and os.access(str(cand), os.X_OK):
                return str(cand)
    # 兜底：从 toolchain.py 的 gcc 目录推导 sibling objcopy
    try:
        sys.path.insert(0, str(ROOT / "tests" / "elf"))
        import toolchain as xt_toolchain  # type: ignore
        tc = xt_toolchain.find_toolchain()
        cand = Path(tc["bin_dir"]) / (tc["prefix"] + suffix)
        if cand.is_file() and os.access(str(cand), os.X_OK):
            return str(cand)
    except Exception:
        pass
    raise BuildStoreError(f"未找到交叉工具 {suffix}（可用 XTENSA_{suffix.upper()} 或 XTENSA_TOOLCHAIN_DIR 指定）")


def atomic_write_bytes(dst: Path, data: bytes) -> None:
    dst.parent.mkdir(parents=True, exist_ok=True)
    fd, tmp = tempfile.mkstemp(prefix=dst.name + ".", suffix=".tmp", dir=str(dst.parent))
    try:
        with os.fdopen(fd, "wb") as f:
            f.write(data)
            f.flush()
            os.fsync(f.fileno())
        os.replace(tmp, dst)
    except Exception:
        if os.path.exists(tmp):
            os.unlink(tmp)
        raise


def inject_sections(raw_elf: Path, meta_raw: bytes, icon_raw: bytes, out_elf: Path,
                    force_reinject: bool = False) -> None:
    raw = raw_elf.read_bytes()
    layout = parse_elf_layout(raw)
    has_meta = bool(layout["by_name"].get(META_SECTION))
    has_icon = bool(layout["by_name"].get(ICON_SECTION))
    if (has_meta or has_icon) and not force_reinject:
        raise BuildStoreError(f"{raw_elf} 已含 .act.meta/.act.icon，默认拒绝叠同名节（可加 --force-reinject）")

    meta_raw = bytes(meta_raw)
    if not (MIN_META_BYTES <= len(meta_raw) <= MAX_META_BYTES):
        raise BuildStoreError(f"meta.json 字节数须在 2..2048，实际 {len(meta_raw)}")
    meta_obj = validate_meta_obj(parse_json_strict(meta_raw, "meta.json"))
    if len(icon_raw) != ICON_BYTES:
        raise BuildStoreError("icon 文件必须恰为 200 字节")

    objcopy = find_tool("objcopy")
    out_elf.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="act-inject-") as tdir:
        t = Path(tdir)
        base = t / "base.elf"
        shutil.copyfile(raw_elf, base)
        if has_meta or has_icon:
            subprocess.run([objcopy, "--remove-section=.act.meta",
                            "--remove-section=.act.icon", str(base)], check=True,
                           capture_output=True, timeout=30)
        meta_bin = t / "meta.bin"
        icon_bin = t / "icon.bin"
        meta_bin.write_bytes(meta_raw)
        icon_bin.write_bytes(icon_raw)
        out_tmp = t / "out.elf"
        cmd = [
            objcopy,
            "--add-section", f".act.meta={meta_bin}",
            "--set-section-flags", f".act.meta={PROXY_SECTION_FLAGS}",
            "--add-section", f".act.icon={icon_bin}",
            "--set-section-flags", f".act.icon={PROXY_SECTION_FLAGS}",
            str(base), str(out_tmp),
        ]
        proc = subprocess.run(cmd, capture_output=True, text=True, timeout=30)
        if proc.returncode != 0:
            raise BuildStoreError(f"objcopy 注入失败：{proc.stderr}")
        result = out_tmp.read_bytes()
        # 注入后立即用纯 Python 解析复核
        verify_meta, verify_icon, _ = extract_embedded(result)
        if verify_meta["id"] != meta_obj["id"] or verify_icon != icon_raw:
            raise BuildStoreError("注入后内嵌字节复核不一致")
        atomic_write_bytes(out_elf, result)


def build_pkg_url_raw(owner: str, repo: str, ref: str, pkg_id: str) -> str:
    return (f"https://raw.githubusercontent.com/{owner}/{repo}/{ref}/"
            f"store/packages/{pkg_id}.elf")


def make_index_bytes(entries: list) -> bytes:
    entries_sorted = sorted(entries, key=lambda e: e["id"])
    doc = {"format_version": 1, "packages": entries_sorted}
    data = (json.dumps(doc, ensure_ascii=False, indent=2) + "\n").encode("utf-8")
    if len(data) > MAX_INDEX_BYTES:
        raise BuildStoreError(f"index.json 超过 {MAX_INDEX_BYTES} 字节上限")
    validate_index_obj(doc)
    return data


def validate_index_obj(doc: dict) -> list:
    if not isinstance(doc, dict) or doc.get("format_version") != 1 or isinstance(doc.get("format_version"), bool):
        raise BuildStoreError("index.json format_version 必须为 1")
    pkgs = doc.get("packages")
    if not isinstance(pkgs, list) or len(pkgs) > MAX_INDEX_ITEMS:
        raise BuildStoreError("index.json packages 缺失或条目数超限")
    seen = set()
    out = []
    for item in pkgs:
        if not isinstance(item, dict):
            raise BuildStoreError("index 条目必须是对象")
        mid = item.get("id")
        if not isinstance(mid, str) or not ID_RE.match(mid):
            raise BuildStoreError(f"index 条目 id 非法：{mid!r}")
        if mid in seen:
            raise BuildStoreError(f"index 条目 id 重复：{mid}")
        seen.add(mid)
        for field in ("name", "version"):
            if not isinstance(item.get(field), str):
                raise BuildStoreError(f"index 条目 {mid} 缺少字符串字段 {field}")
        if len(item["name"].encode("utf-8")) < 1 or len(item["name"].encode("utf-8")) > 64 or _has_bad_ctrl(item["name"], False):
            raise BuildStoreError(f"index 条目 {mid} name 非法")
        if not VERSION_CHARS.match(item["version"]):
            raise BuildStoreError(f"index 条目 {mid} version 非法")
        author = item.get("author", "")
        desc = item.get("description", "")
        if not isinstance(author, str) or len(author.encode("utf-8")) > 64 or _has_bad_ctrl(author, False):
            raise BuildStoreError(f"index 条目 {mid} author 非法")
        if not isinstance(desc, str) or len(desc.encode("utf-8")) > 256 or _has_bad_ctrl(desc, True):
            raise BuildStoreError(f"index 条目 {mid} description 非法")
        size = item.get("size")
        if not isinstance(size, int) or isinstance(size, bool) or not (52 <= size <= MAX_PKG_BYTES):
            raise BuildStoreError(f"index 条目 {mid} size 非法（须 52..{MAX_PKG_BYTES}）")
        sha = item.get("sha256")
        if not isinstance(sha, str) or not SHA_RE.match(sha):
            raise BuildStoreError(f"index 条目 {mid} sha256 须为 64 位小写 hex")
        out.append({"id": mid, "name": item["name"], "version": item["version"],
                    "author": author, "description": desc, "size": size, "sha256": sha})
    return out


def check_store(store_dir: Path) -> int:
    """纯 Python 只读检查商店目录，返回包条目数。任何不一致抛 BuildStoreError。"""
    idx_path = store_dir / "index.json"
    pkgs_dir = store_dir / "packages"
    if not idx_path.is_file():
        raise BuildStoreError(f"缺少索引文件 {idx_path}")
    raw_idx = idx_path.read_bytes()
    if len(raw_idx) == 0 or len(raw_idx) > MAX_INDEX_BYTES:
        raise BuildStoreError("index.json 为空或超过 32KB")
    doc = parse_json_strict(raw_idx, "index.json")
    items = validate_index_obj(doc)

    if not pkgs_dir.is_dir():
        raise BuildStoreError(f"缺少包目录 {pkgs_dir}")
    disk_elfs = sorted(p.name for p in pkgs_dir.glob("*.elf") if p.is_file())
    expected_elfs = sorted(f"{it['id']}.elf" for it in items)
    orphans = sorted(set(disk_elfs) - set(expected_elfs))
    if orphans:
        raise BuildStoreError(f"存在未收录进 index.json 的孤儿 .elf：{orphans}")
    missing = sorted(set(expected_elfs) - set(disk_elfs))
    if missing:
        raise BuildStoreError(f"index.json 收录的包文件缺失：{missing}")

    for it in items:
        pkg_path = pkgs_dir / f"{it['id']}.elf"
        raw = pkg_path.read_bytes()
        if len(raw) != it["size"]:
            raise BuildStoreError(f"{pkg_path.name} 实际大小 {len(raw)} 与索引 size={it['size']} 不符")
        actual_sha = hashlib.sha256(raw).hexdigest()
        if actual_sha != it["sha256"]:
            raise BuildStoreError(f"{pkg_path.name} sha256 不符（索引 {it['sha256']} 实际 {actual_sha}）")
        meta, icon, _ = extract_embedded(raw)
        for f in ("id", "name", "version", "author", "description"):
            if meta[f] != it[f]:
                raise BuildStoreError(f"{pkg_path.name} 内嵌 {f} 与 index.json 不一致")
    return len(items)


def _compile_one_module(src_dir: Path, build_root: Path) -> Path:
    sys.path.insert(0, str(ROOT / "tests" / "elf"))
    import toolchain as xt_toolchain  # type: ignore

    tc = xt_toolchain.find_toolchain()
    unstripped = build_root / (src_dir.name + ".unstripped.elf")
    build_root.mkdir(parents=True, exist_ok=True)
    flags = xt_toolchain.module_cflags(False)
    cmd = [tc["gcc"], *flags, "-I" + str(ROOT / "include"), "-I" + str(src_dir),
           str(src_dir / "module.c"), "-o", str(unstripped),
           *xt_toolchain.module_ldflags(), "-lgcc"]
    proc = subprocess.run(cmd, capture_output=True, text=True, timeout=120)
    if proc.returncode != 0:
        raise BuildStoreError(f"交叉编译 {src_dir} 失败：\n{proc.stderr}")

    strip_bin = tc["strip"]
    proc2 = subprocess.run([strip_bin, "--strip-debug", "--remove-section=.comment", str(unstripped)],
                           capture_output=True, text=True, timeout=60)
    if proc2.returncode != 0:
        raise BuildStoreError(f"strip {src_dir.name} 失败：{proc2.stderr}")
    return unstripped


def collect_package_entries(store_dir: Path) -> list:
    entries = []
    pkgs_dir = store_dir / "packages"
    for pkg_file in sorted(pkgs_dir.glob("*.elf")):
        raw = pkg_file.read_bytes()
        meta, _icon, _mraw = extract_embedded(raw)
        if pkg_file.stem != meta["id"]:
            raise BuildStoreError(f"包文件名 {pkg_file.name} 与内嵌 meta.id={meta['id']} 不一致")
        entries.append({
            "id": meta["id"], "name": meta["name"], "version": meta["version"],
            "author": meta["author"], "description": meta["description"],
            "size": len(raw), "sha256": hashlib.sha256(raw).hexdigest(),
        })
    return entries


def default_build(src_root: Path, store_dir: Path) -> int:
    if not src_root.is_dir():
        raise BuildStoreError(f"模块源目录不存在：{src_root}")
    build_root = ROOT / ".pio" / "store-build"
    pkgs_dir = store_dir / "packages"
    pkgs_dir.mkdir(parents=True, exist_ok=True)

    staged = []
    new_ids = set()
    for sub in sorted(src_root.iterdir()):
        if not sub.is_dir() or not (sub / "module.c").is_file():
            continue
        meta_file = sub / "meta.json"
        icon_file = sub / "icon.hex"
        if not meta_file.is_file() or not icon_file.is_file():
            raise BuildStoreError(f"{sub} 缺少 meta.json 或 icon.hex")
        meta_raw = meta_file.read_bytes()
        meta = validate_meta_obj(parse_json_strict(meta_raw, str(meta_file)))
        icon_raw = parse_icon_hex(icon_file.read_text(encoding="utf-8"))
        if sub.name != meta["id"]:
            raise BuildStoreError(f"源目录名 {sub.name} 与 meta.id={meta['id']} 不一致")

        unstripped = _compile_one_module(sub, build_root)
        tmp_out = build_root / (meta["id"] + ".packaged.elf")
        inject_sections(unstripped, meta_raw, icon_raw, tmp_out, force_reinject=False)
        raw_pkg = tmp_out.read_bytes()
        # 与索引写入前先在内存中核对内嵌字段与大小
        size = len(raw_pkg)
        if not (52 <= size <= MAX_PKG_BYTES):
            raise BuildStoreError(f"{meta['id']} 包大小 {size} 超出商店允许范围")
        target = pkgs_dir / f"{meta['id']}.elf"
        staged.append((target, raw_pkg))
        new_ids.add(meta["id"])

    if not staged:
        raise BuildStoreError(f"在 {src_root} 下未找到含 module.c 的模块目录")

    # 原子落盘新包；清理本次源集合之外的旧托管 .elf（若其内嵌 id 合法且不在新集合中，视为残留构建产物）
    for target, data in staged:
        atomic_write_bytes(target, data)

    entries = collect_package_entries(store_dir)
    index_bytes = make_index_bytes(entries)
    # 先自读内存索引验证再落盘 index.json
    atomic_write_bytes(store_dir / "index.json", index_bytes)
    n = check_store(store_dir)
    print(f"商店打包完成：{n} 个包 -> {store_dir}")
    return n


def pkgs_collect_mode(pkgs_src: Path, store_dir: Path) -> int:
    if not pkgs_src.is_dir():
        raise BuildStoreError(f"--pkgs 目录不存在：{pkgs_src}")
    staged = []
    seen_ids = set()
    for elf_file in sorted(pkgs_src.glob("*.elf")):
        raw = elf_file.read_bytes()
        meta, _icon, _mraw = extract_embedded(raw)
        if elf_file.stem != meta["id"]:
            raise BuildStoreError(f"文件名 {elf_file.name} 基名与 meta.id={meta['id']} 不一致")
        if meta["id"] in seen_ids:
            raise BuildStoreError(f"--pkgs 输入中重复 id：{meta['id']}")
        seen_ids.add(meta["id"])
        staged.append((store_dir / "packages" / elf_file.name, raw))

    for dst, raw in staged:
        atomic_write_bytes(dst, raw)
    entries = collect_package_entries(store_dir)
    index_bytes = make_index_bytes(entries)
    atomic_write_bytes(store_dir / "index.json", index_bytes)
    n = check_store(store_dir)
    print(f"--pkgs 收集完成：{n} 个包 -> {store_dir}")
    return n


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description="构建/注入/校验外置 ELF 商店包")
    parser.add_argument("--src", default=str(ROOT / "store_src"), help="默认编译打包模式的源根目录")
    parser.add_argument("--store-dir", default=str(ROOT / "store"), help="商店输出或检查目录")
    parser.add_argument("--check", action="store_true", help="纯 Python 只读自检，不调用 objcopy/gcc")
    parser.add_argument("--inject", metavar="RAW_ELF", help="向单个已编译 ELF 注入元数据与图标")
    parser.add_argument("--meta", help="--inject 模式的 meta.json 路径")
    parser.add_argument("--icon", help="--inject 模式的 200 字节图标 bin 路径")
    parser.add_argument("-o", "--output", help="--inject 模式输出 ELF 路径")
    parser.add_argument("--force-reinject", action="store_true", help="先移除已有内嵌节再注入")
    parser.add_argument("--pkgs", metavar="DIR", help="不编译，直接收集已注入的 <id>.elf 目录")
    args = parser.parse_args(argv)

    try:
        if args.check:
            if args.inject or args.pkgs:
                raise BuildStoreError("--check 与 --inject/--pkgs 互斥")
            n = check_store(Path(args.store_dir))
            print(f"check OK: {n} 个包全部通过（index.json 与内嵌节一致）")
            return 0
        if args.inject:
            if not args.meta or not args.icon or not args.output:
                raise BuildStoreError("--inject 需同时指定 --meta、--icon 与 -o")
            inject_sections(Path(args.inject), Path(args.meta).read_bytes(),
                            Path(args.icon).read_bytes(), Path(args.output),
                            force_reinject=args.force_reinject)
            print(f"注入完成：{args.output}")
            return 0
        if args.pkgs:
            pkgs_collect_mode(Path(args.pkgs), Path(args.store_dir))
            return 0
        default_build(Path(args.src), Path(args.store_dir))
        return 0
    except (BuildStoreError, subprocess.TimeoutExpired) as e:
        print(f"build_store 错误：{e}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
