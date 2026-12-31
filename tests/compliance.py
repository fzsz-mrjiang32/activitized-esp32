#!/usr/bin/env python3
"""确定性反模式合规扫描器：双视图词法（code / withStrings）+ 函数体提取 + 14 条规则。

公开接口：
  scan_source_text(text: str, filename: str = "") -> list[str]  # 排序去重 rule_id
  scan_repository(root: str = ROOT) -> dict[str, list[tuple[str, str]]]
  split_views(text) -> (code, withStrings)
  iter_functions(text) -> list[(name, body_code, body_with_strings)]
"""
from __future__ import annotations

import ast
import re
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent

RULE_IDS = [
    "auth_cancel_clears_key",
    "ssh_silent_pass_fallback",
    "adb_code_silent_truncate",
    "cross_app_global",
    "bypass_activity_api",
    "double_reloc",
    "scan_auto_exec",
    "exec_in_psram",
    "unverified_download_commit",
    "part_file_leak",
    "ui_invalid_box",
    "nul_overread",
    "unaligned_elf_deref",
    "plaintext_http_url",
]


def split_views(text: str) -> tuple[str, str]:
    """单次状态机扫描：注释替换为等量空白；code 抹掉字符串内容（留引号），withStrings 保留字符串。"""
    n = len(text)
    code = list(text)
    ws = list(text)
    i = 0
    state = "normal"
    quote = ""

    def blank(pos: int):
        for arr in (code, ws):
            if arr[pos] not in ("\n", "\r"):
                arr[pos] = " "

    while i < n:
        ch = text[i]
        nxt = text[i + 1] if i + 1 < n else ""
        if state == "normal":
            if ch == "/" and nxt == "/":
                blank(i); blank(i + 1)
                i += 2
                state = "line_comment"
                continue
            if ch == "/" and nxt == "*":
                blank(i); blank(i + 1)
                i += 2
                state = "block_comment"
                continue
            if ch == '"' or ch == "'":
                quote = ch
                # 引号外壳保留（code 里写成 "   " 避免相邻字符串跨行拼接歧义）
                code[i] = ch
                ws[i] = ch
                i += 1
                state = "string"
                continue
            i += 1
        elif state == "line_comment":
            if ch == "\n":
                state = "normal"
            else:
                blank(i)
            i += 1
        elif state == "block_comment":
            if ch == "*" and nxt == "/":
                blank(i); blank(i + 1)
                i += 2
                state = "normal"
            else:
                blank(i)
                i += 1
        else:  # string / char literal
            if ch == "\\" and i + 1 < n:
                code[i] = " "
                if text[i + 1] in ("\n", "\r"):
                    code[i + 1] = text[i + 1]
                else:
                    code[i + 1] = " "
                i += 2
                continue
            if ch == quote:
                code[i] = ch
                i += 1
                state = "normal"
                continue
            if ch not in ("\n", "\r"):
                code[i] = " "
            i += 1
    return "".join(code), "".join(ws)


def iter_functions_views(code: str, ws: str):
    """返回 (name, body_start, body_end, body_code, body_withStrings, full_code)。"""
    pat = re.compile(r"\b([A-Za-z_]\w*(?:::\w+)*)\s*\([^;{}]*\)\s*(?:const\s*)?(?:noexcept\s*)?\{")
    skip_names = {"if", "for", "while", "switch", "catch", "else", "do", "return", "sizeof"}
    results = []
    for m in pat.finditer(code):
        name = m.group(1)
        if name in skip_names:
            continue
        open_brace = code.index("{", m.start(), m.end())
        depth = 0
        end = -1
        for j in range(open_brace, len(code)):
            if code[j] == "{":
                depth += 1
            elif code[j] == "}":
                depth -= 1
                if depth == 0:
                    end = j
                    break
        if end < 0:
            continue
        results.append((name, open_brace + 1, end, code[open_brace + 1:end],
                        ws[open_brace + 1:end], code[m.start():end + 1]))
    return results


def iter_functions(text: str):
    code, ws = split_views(text)
    return [(r[0], r[3]) for r in iter_functions_views(code, ws)]


_FORBIDDEN_GLOBALS_RE = re.compile(
    r"\b(?:g_appMgr|g_storePath|g_pendingPkg|g_selectedPkgId|g_importElfPath|g_elfRunResult"
    r"|g_selectedSshKeyPath|g_selectedPkgPath|g_appmgrStore|g_appMgrState|g_elfRunRequest"
    r"|g_storeInstall|g_lastElfSummary|g_appMgrSelectedPath)\b")
_EXTERN_G_RE = re.compile(
    r"\bextern\s+(?!volatile\s+bool\s+g_(?:powerOffReq|deepSleepReq)\b)[^;\n=]*\bg_\w+")


def _safe_int_eval(expr: str):
    cleaned = re.sub(r"(\d)[uUlL]+", r"\1", expr.strip())
    try:
        tree = ast.parse(cleaned, mode="eval")
    except Exception:
        return None

    def ev(node):
        if isinstance(node, ast.Expression):
            return ev(node.body)
        if isinstance(node, ast.Constant) and type(node.value) is int:
            return node.value
        if isinstance(node, ast.UnaryOp) and isinstance(node.op, (ast.UAdd, ast.USub)):
            v = ev(node.operand)
            if v is None:
                return None
            return v if isinstance(node.op, ast.UAdd) else -v
        if isinstance(node, ast.BinOp) and isinstance(node.op, (ast.Add, ast.Sub, ast.Mult, ast.FloorDiv)):
            a, b = ev(node.left), ev(node.right)
            if a is None or b is None:
                return None
            if isinstance(node.op, ast.Add):
                return a + b
            if isinstance(node.op, ast.Sub):
                return a - b
            if isinstance(node.op, ast.Mult):
                return a * b
            if b == 0:
                return None
            return a // b
        return None

    try:
        return ev(tree)
    except Exception:
        return None


def _iter_calls(code: str, names: tuple[str, ...]):
    pat = re.compile(r"\b(" + "|".join(re.escape(n) for n in names) + r")\s*\(")
    for m in pat.finditer(code):
        # 排除函数定义自身（前置类型名等）：由调用参数求值阶段自然过滤
        open_p = code.index("(", m.start(), m.end())
        depth = 0
        close_p = -1
        for j in range(open_p, len(code)):
            if code[j] == "(":
                depth += 1
            elif code[j] == ")":
                depth -= 1
                if depth == 0:
                    close_p = j
                    break
        if close_p < 0:
            continue
        inner = code[open_p + 1:close_p]
        args, cur, d = [], [], 0
        for ch in inner:
            if ch == "(":
                d += 1
            elif ch == ")":
                d -= 1
            if ch == "," and d == 0:
                args.append("".join(cur).strip())
                cur = []
            else:
                cur.append(ch)
        tail = "".join(cur).strip()
        if tail or args:
            args.append(tail)
        yield m.group(1), args


def scan_source_text(text: str, filename: str = "") -> list[str]:
    code, ws = split_views(text)
    hits = set()
    fname_norm = filename.replace("\\", "/")
    base = fname_norm.rsplit("/", 1)[-1]

    # AP-01 认证取消清空 keyPath
    for line in code.splitlines():
        if re.search(r"\bkeyPath\s*=\s*[^;\n]{0,60}\?\s*[^:;\n]{0,60}:\s*", line) and "r.ok" in line:
            hits.add("auth_cancel_clears_key")
    if re.search(r"\bkeyPath\s*=\s*r\.ok\s*\?\s*r\.data\s*:\s*", code):
        hits.add("auth_cancel_clears_key")
    if re.search(r"\bif\s*\(\s*!\s*r\.ok\s*\)\s*(?:\{\s*)?[^;]{0,60}keyPath\s*=\s*", code):
        hits.add("auth_cancel_clears_key")

    # AP-02 私钥条件塌陷到密码回退（函数体级确定性判定，收紧版）
    # 三条件全满足才命中：① if 条件同时含 keyLoaded/key.type 与 keyPath；
    # ② else 分支（或等效短路 ?: 右支）存在调用名含 pass/pwd 的密码路径；
    # ③ 从 else 起到函数结束不含 return/REJECT/写 err/msg/notice/hint 的显式失败路径。
    for fn_name, _s, _e, bc, _bw, _full in iter_functions_views(code, ws):
        hit = False
        if re.search(r"(?:connectWithKey|connectKey)\s*\([^;]{0,60}\)\s*:\s*\w+\.connect\s*\(", bc):
            hit = True
        if not hit and re.search(
                r"\bkeyPath\b[^:?\n]*&&[^:?\n]*(?:\bkeyLoaded\b|\bkey\.type\b)[^\n]*\?[^\n]*:\s*\w*(?:pass|pwd)\w*\s*\(",
                bc, re.I):
            hit = True
        if not hit:
            for m in re.finditer(
                    r"\bif\s*\(([^;{}]*\bkeyPath\b[^;{}]*)\)\s*"
                    r"(?:\{[^{}]*\}\s*|[^;{}]*;\s*)?else\b", bc):
                cond = m.group(1)
                if not re.search(r"\bkeyLoaded\b|\bkey\.type\b|\bkey\.key\.type\b", cond):
                    continue
                tail = bc[m.end():]
                if not re.search(r"\b\w*(?:pass|pwd)\w*\s*\(", tail, re.I):
                    continue
                if re.search(r"\breturn\b|\bREJECT\b|\b(?:err|msg|notice|hint)\s*=", tail):
                    continue
                hit = True
                break
        if hit:
            hits.add("ssh_silent_pass_fallback")
            break

    # AP-03 ADB 配对码 <6 静默清空
    if re.search(r"\b(?:\w+->)?\w*PairCode\.length\(\)\s*<\s*6\s*\)\s*(?:\{\s*)?(?:\w+->)?\w*PairCode\s*=\s*", code):
        hits.add("adb_code_silent_truncate")

    # AP-04 跨 App 全局耦合
    if _FORBIDDEN_GLOBALS_RE.search(code) or _EXTERN_G_RE.search(code):
        hits.add("cross_app_global")

    # AP-05 绕过 Activity API（仅 elf_runner.cpp 放行 elfModuleRunFile 调用点）
    is_runner = base == "elf_runner.cpp"
    if not is_runner:
        for m in re.finditer(r"\belfModuleRunFile\s*\(", code):
            before = code[max(0, m.start() - 24):m.start()]
            line_end = code.find("\n", m.start())
            line = code[m.start():line_end if line_end >= 0 else len(code)]
            if re.search(r"\bbool\s+$", before) or re.search(r"\bbool\s+$", before.lstrip()):
                continue
            if re.match(r"^\s*\([^;{}]*\)\s*;", code[m.end():m.end() + 120]):
                continue
            if re.search(r"\b(?:elfModuleRunFile)\s*\([^)]*\)\s*\{", code[m.start():m.end() + 80]):
                continue
            # 函数声明行（以 bool 开头且结尾 ;）
            full_line = code[code.rfind("\n", 0, m.start()) + 1:line_end if line_end >= 0 else len(code)]
            if re.match(r"^\s*bool\s+\w*elfModuleRunFile", full_line) and "{" not in full_line:
                continue
            hits.add("bypass_activity_api")
            break
    if not is_runner and re.search(r"\b(?:elfRunnerEvent|elfRunnerOnIntent)\s*\(", code):
        # 排除 manager/registry 注册通过 &App 指针而非函数名直接调用的情况
        hits.add("bypass_activity_api")
    for fn_name, _s, _e, _bc, _bw, _full in iter_functions_views(code, ws):
        if fn_name == "bypass" and re.search(r"\bmgr\.pop\s*\(\s*\)", _bc):
            hits.add("bypass_activity_api")
        if base == "apps_appmgr.cpp" and re.search(r"\bmgr\.pop\s*\(\s*\)", _bc):
            hits.add("bypass_activity_api")

    # AP-06 双重重定位（PT_DYNAMIC DT_RELA 与节表 SHT_RELA 同时应用）
    if re.search(r"\bDT_RELA\b", code) and re.search(r"\bSHT_RELA\b", code):
        hits.add("double_reloc")

    # AP-07 扫描/列表刷新/onIntent 中自动执行机器码
    scan_fn_re = re.compile(r"(?:modulesScan|appPkgsScan|appPkgScan|\w*[Ss]can|refreshList|\w*OnIntent|onIntent)$")
    for fn_name, _s, _e, bc, _bw, _full in iter_functions_views(code, ws):
        if scan_fn_re.search(fn_name) and re.search(r"\b(?:elfModuleRunFile|elfCallEntry|elfRun)\s*\(", bc):
            hits.add("scan_auto_exec")
            break

    # AP-08 PSRAM 执行代码
    for fn_name, _s, _e, bc, _bw, _full in iter_functions_views(code, ws):
        if "alloc_exec" in fn_name and "MALLOC_CAP_SPIRAM" in bc:
            hits.add("exec_in_psram")
            break
    if re.search(r"heap_caps_malloc\s*\([^;)]*(?:MALLOC_CAP_SPIRAM[^;)]*MALLOC_CAP_EXEC|MALLOC_CAP_EXEC[^;)]*MALLOC_CAP_SPIRAM)", code):
        hits.add("exec_in_psram")

    # AP-09 未验证下载直接写正式 .elf（withStrings）
    if re.search(r"SD_MMC\.open\([^;\n]*\.elf\"[^;\n]*FILE_WRITE", ws) or \
            re.search(r"fopen\([^;\n]*\.elf\"[^;\n]*\"[wa]", ws):
        hits.add("unverified_download_commit")

    # AP-10 .part 失败裸 return false 不清理（确定性白名单，收紧版）
    # 豁免条件收紧为：(a) 对象前缀清理 fs.remove(/x.unlink(；(b) 清理实参含 part；
    # (c) 同函数存在 rename(... .bak 事务模式。裸全局 remove(/unlink( 不再豁免。
    for fn_name, _s, _e, bc, bw, _full in iter_functions_views(code, ws):
        has_write_open = bool(re.search(r"\bopenWriteTrunc\s*\(", bc) or re.search(r"\b(?:fopen|open)\s*\([^;\n]*\.part", bw))
        if has_write_open and re.search(r"\breturn\s+false\s*;", bc):
            whitelisted = (
                re.search(r"\b[A-Za-z_]\w*\.(?:remove|unlink)\s*\(", bc) or
                re.search(r"\b(?:remove|unlink)\s*\([^)]*\bpart", bc) or
                re.search(r"\brename\s*\([^)]*\.bak", bc)
            )
            if not whitelisted:
                hits.add("part_file_leak")
                break

    # AP-11 非法静态 UI 尺寸/越界框（显式豁免隐藏哨兵 CBox(-100,-100,1,1)）
    for call_name, args in _iter_calls(code, ("uiOutlined", "uiCard", "CBox")):
        if call_name in ("uiOutlined", "uiCard"):
            if len(args) < 5:
                continue
            coords = args[1:5]
        else:
            if len(args) < 4:
                continue
            coords = args[:4]
        vals = [_safe_int_eval(a) for a in coords]
        if any(v is None for v in vals):
            continue
        x, y, w, h = vals
        if (x, y, w, h) == (-100, -100, 1, 1):
            continue  # 生产隐藏禁用按钮哨兵（刻意移出屏幕且禁用交互）
        if not (x >= 0 and y >= 0 and w >= 40 and h >= 20 and x + w <= 200 and y + h <= 200):
            hits.add("ui_invalid_box")
            break

    # AP-12 非 NUL 切片用 strlen/strstr
    if re.search(r"\b(?:strlen|strstr)\s*\(\s*(?:metaRaw|rawMeta|metaSec|metaSecPtr|secMetaRaw)\b", code):
        hits.add("nul_overread")
    elif base == "act_meta.cpp" and re.search(r"\b(?:strlen|strstr)\s*\(", code):
        hits.add("nul_overread")

    # AP-13 非对齐强转解引用
    if re.search(r"\*\s*\(\s*(?:const\s+)?(?:u?int(?:16|32)_t)\s*\*\s*\)\s*\(", code):
        hits.add("unaligned_elf_deref")

    # AP-14 明文 http:// URL 字面量（不匹配纯前缀 "http://"）
    if re.search(r"[\"']http://[^\"'\s]+[\"']", ws):
        hits.add("plaintext_http_url")

    return sorted(hits)


def scan_repository(root: str | Path = ROOT) -> dict[str, list[tuple[str, str]]]:
    root_p = Path(root)
    out: dict[str, list[tuple[str, str]]] = {r: [] for r in RULE_IDS}
    for sub in ("src", "include"):
        base_dir = root_p / sub
        if not base_dir.is_dir():
            continue
        for p in sorted(base_dir.rglob("*")):
            if p.suffix not in (".cpp", ".h", ".c", ".hpp") or not p.is_file():
                continue
            rel = p.relative_to(root_p).as_posix()
            text = p.read_text(encoding="utf-8", errors="replace")
            for rid in scan_source_text(text, rel):
                out.setdefault(rid, []).append((rel, rid))
    return out
