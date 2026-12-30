#!/usr/bin/env python3
"""把 pinyin_data.cpp 的 kPyChars 索引重新映射到扩展后的 kCnCodes。

扩展中文字库（tools/gen_cnfont_ext.py）按 Unicode 升序插入了西里尔/假名/
JIS 一级汉字/拉丁扩展码点，原 GB2312 汉字在 kCnCodes 中的下标整体后移。
本脚本读取 git HEAD 中的原始 kCnCodes 作为旧表，按“码点”而不是“下标”
重建 kPyChars，保证拼音候选字不回归。
"""
import os
import re
import subprocess

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SRC = os.path.join(ROOT, "src")


def parse_codes(text):
    m = re.search(r"const uint16_t kCnCodes\[\] = \{(.*?)\};", text, re.S)
    if not m:
        raise RuntimeError("kCnCodes not found")
    return [int(x, 16) for x in re.findall(r"0x[0-9a-fA-F]+", m.group(1))]


def main():
    old_src = subprocess.check_output(
        ["git", "show", "HEAD:src/cnfont_data.cpp"], cwd=ROOT, text=True
    )
    old_codes = parse_codes(old_src)
    new_codes = parse_codes(open(os.path.join(SRC, "cnfont_data.cpp"), encoding="utf-8").read())
    new_pos = {cp: i for i, cp in enumerate(new_codes)}

    py_path = os.path.join(SRC, "pinyin_data.cpp")
    py = open(py_path, encoding="utf-8").read()
    m = re.search(r"(const uint16_t kPyChars\[\] = \{)(.*?)(\};)", py, re.S)
    if not m:
        raise RuntimeError("kPyChars not found")
    idx = [int(x) for x in re.findall(r"\d+", m.group(2))]

    out = []
    missing = []
    for i in idx:
        cp = old_codes[i]
        ni = new_pos.get(cp)
        if ni is None:
            missing.append(hex(cp))
            ni = 0
        out.append(ni)
    if missing:
        print("WARNING: %d codepoints dropped: %s" % (len(missing), missing[:10]))

    lines = []
    for i in range(0, len(out), 16):
        lines.append("  " + ",".join(str(v) for v in out[i:i + 16]) + ",")
    body = "\n" + "\n".join(lines) + "\n"
    py = py[:m.start(2)] + body + py[m.end(2):]
    open(py_path, "w", encoding="utf-8").write(py)
    print("remapped %d pinyin indices (%d missing)" % (len(out), len(missing)))


if __name__ == "__main__":
    main()
