#!/usr/bin/env python3
"""为 cnfont_data.cpp 增补西里尔字母(俄文)、日文假名、拉丁扩展字符的点阵字形。

保留原有 GB2312 字形不变，只把新码点按 Unicode 升序合并进去并重新生成索引表。
可重复运行（已存在的码点会被跳过）。
用法: python3 tools/gen_cnfont_ext.py
"""
import codecs
import os
import re
import sys
from PIL import Image, ImageDraw, ImageFont

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DATA = os.path.join(ROOT, "src", "cnfont_data.cpp")
FONT_SC = "/usr/share/fonts/noto-cjk/NotoSansCJK-Regular.ttc"
FONT_JP = "/usr/share/fonts/noto-cjk/NotoSansCJK-Regular.ttc"
SS = 4


def parse_arr(src, name):
    m = re.search(r"const\s+\w+\s+" + name + r"\[\]\s*=\s*\{(.*?)\};", src, re.S)
    if not m:
        raise RuntimeError("missing " + name)
    return [int(v, 16) if v.lower().startswith("0x") else int(v)
            for v in re.findall(r"0x[0-9a-fA-F]+|\d+", m.group(1))]


def read_existing(src):
    cnt = int(re.search(r"const uint16_t kCnCount\s*=\s*(\d+);", src).group(1))
    codes = parse_arr(src, "kCnCodes")
    g16 = parse_arr(src, "kCnGlyph16")
    g12 = parse_arr(src, "kCnGlyph12")
    assert len(codes) == cnt == len(g16) // 32 == len(g12) // 18, (cnt, len(codes), len(g16), len(g12))
    return dict(zip(codes, [(g16[i * 32:(i + 1) * 32], g12[i * 18:(i + 1) * 18])
                            for i in range(cnt)]))


def render(cp, size, threshold=96, jp=False):
    path = FONT_JP if jp else FONT_SC
    idx = 0 if jp else 2
    font = ImageFont.truetype(path, size * SS, index=idx)
    tmp = Image.new("L", (size * SS * 2, size * SS * 3), 0)
    ImageDraw.Draw(tmp).text((size * SS // 2, size * SS * 2), chr(cp), font=font, fill=255, anchor="ls")
    box = tmp.getbbox()
    if not box:
        return [0] * size
    ink = tmp.crop(box)
    cell = Image.new("L", (size * SS, size * SS), 0)
    cell.paste(ink, ((size * SS - ink.width) // 2, (size * SS - ink.height) // 2))
    small = cell.resize((size, size), Image.Resampling.BOX)
    rows = []
    for y in range(size):
        row = 0
        for x in range(size):
            if small.getpixel((x, y)) >= threshold:
                row |= 1 << (size - 1 - x)
        rows.append(row)
    return rows


def pack16(rows):
    out = []
    for r in rows:
        out.append((r >> 8) & 0xFF)
        out.append(r & 0xFF)
    return out


def pack12(rows):
    out = [0] * 18
    for y in range(12):
        for x in range(12):
            bit = y * 12 + x
            if rows[y] & (1 << (11 - x)):
                out[bit >> 3] = out[bit >> 3] | (0x80 >> (bit & 7))
    return out


def hexlines(vals, per_line):
    return ["  " + ",".join("0x%04x" % v for v in vals[i:i + per_line]) + ","
            for i in range(0, len(vals), per_line)]


def main():
    src = open(DATA, encoding="utf-8").read()
    glyphs = read_existing(src)
    print("existing glyphs:", len(glyphs))

    extra = set()
    # 俄文 / 西里尔常用
    extra.update(range(0x0410, 0x0450))
    extra.update([0x0401, 0x0451, 0x0406, 0x0456, 0x0407, 0x0457,
                  0x0490, 0x0491, 0x04B0, 0x04B1, 0x04C1, 0x04C2])
    # 日文平假名 / 片假名 / 浊音 / 标点
    extra.update(range(0x3041, 0x3097))
    extra.update(range(0x30A1, 0x30FB))
    extra.update([0x30FB, 0x30FC, 0x30FD, 0x30FE,
                  0x300C, 0x300D, 0x300E, 0x300F, 0x301C, 0x303F])
    # JIS X 0208 第一水准汉字（日文歌词常见汉字，约 2965 字）
    for row in range(16, 48):
        for cell in range(1, 95):
            try:
                raw = b"\x1b$B" + bytes((row + 0x20, cell + 0x20)) + b"\x1b(B"
                ch = raw.decode("iso2022_jp")
                if len(ch) == 1 and 0x4E00 <= ord(ch) <= 0x9FFF:
                    extra.add(ord(ch))
            except Exception:
                pass
    # 拉丁扩展（含变音符，便于外文歌词/歌手名）
    extra.update(range(0x00C0, 0x0100))
    extra.update(range(0x0100, 0x0180))

    added = 0
    for cp in sorted(extra):
        if cp in glyphs or cp < 0x80 or cp > 0xFFFF:
            continue
        jp = (0x3040 <= cp <= 0x30FF) or cp in (0x300C, 0x300D, 0x300E, 0x300F, 0x301C, 0x303F)
        rows16 = render(cp, 16, 92, jp)
        rows12 = render(cp, 12, 80, jp)
        glyphs[cp] = (pack16(rows16), pack12(rows12))
        added += 1
    print("added glyphs:", added, "total:", len(glyphs))

    codes = sorted(glyphs)
    g16, g12 = [], []
    for cp in codes:
        a, b = glyphs[cp]
        g16.extend(a)
        g12.extend(b)

    head = src[:src.index("const uint16_t kCnCount")]
    head = head.replace("Noto Sans CJK SC Medium", "Noto Sans CJK SC Regular + 西里尔/假名/拉丁扩展")
    head = re.sub(r"\s*extern\s*$", "", head.rstrip())
    # C++ 的 const 全局数组默认内部链接，必须带 extern 才能被 cnfont.cpp 引用
    out = [head, "extern const uint16_t kCnCount = %d;" % len(codes), "",
           "extern const uint16_t kCnCodes[] = {"]
    out += hexlines(codes, 12)
    out += ["};", "", "extern const uint8_t kCnGlyph16[] = {"]
    for i in range(len(codes)):
        out.append("  " + ",".join("0x%02x" % v for v in g16[i * 32:(i + 1) * 32]) + ",")
    out += ["};", "", "extern const uint8_t kCnGlyph12[] = {"]
    for i in range(len(codes)):
        out.append("  " + ",".join("0x%02x" % v for v in g12[i * 18:(i + 1) * 18]) + ",")
    out += ["};", ""]
    open(DATA, "w", encoding="utf-8").write("\n".join(out))
    print("wrote", DATA, os.path.getsize(DATA), "bytes")


if __name__ == "__main__":
    main()
