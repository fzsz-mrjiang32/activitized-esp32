#!/usr/bin/env python3
"""生成 src/bmfont_data.cpp（ASCII 95 个可打印字符的 1-bit 点阵字体）。

字体方案（更细的 Light 风格，适配 200x200 墨水屏）：
  kFont12   小字   Noto Sans CJK SC Light 13px
  kFont16   正文   Noto Sans CJK SC Light 17px
  kFont16b  强调   Noto Sans CJK SC DemiLight 17px
  kFont24b  大号   Noto Sans CJK SC DemiLight 25px
  kFont40   超大   JetBrains Mono Light 40px（等宽数字/时间）

用法:
  python3 tools/gen_bmfont.py [--preview preview.png]
输出:
  src/bmfont_data.cpp（相对仓库根目录；从任意目录运行都会写到脚本上一级的 src/）
"""
import argparse
import os
import sys

try:
    from PIL import Image, ImageDraw, ImageFont
except ImportError:
    print("需要 Pillow: pip install pillow", file=sys.stderr)
    sys.exit(1)

NOTO_LIGHT = "/usr/share/fonts/noto-cjk/NotoSansCJK-Light.ttc"
NOTO_DEMI = "/usr/share/fonts/noto-cjk/NotoSansCJK-DemiLight.ttc"
MONO_LIGHT = "/usr/share/fonts/TTF/JetBrainsMono-Light.ttf"

FIRST_CHAR = 0x20
COUNT = 95

# name, (font_path, ttc_index, font_size), px, ascent, threshold, description
FACES = [
    ("kFont12", (NOTO_LIGHT, 2, 13), 13, 10, 104, "Noto Sans CJK SC Light 13px"),
    ("kFont16", (NOTO_LIGHT, 2, 17), 17, 13, 104, "Noto Sans CJK SC Light 17px"),
    ("kFont16b", (NOTO_DEMI, 2, 17), 17, 13, 112, "Noto Sans CJK SC DemiLight 17px"),
    ("kFont24b", (NOTO_DEMI, 2, 25), 26, 20, 112, "Noto Sans CJK SC DemiLight 25px"),
    ("kFont40", (MONO_LIGHT, 0, 40), 43, 36, 110, "JetBrains Mono Light 40px"),
]

SUPERSAMPLE = 4


def build_face(name, font_spec, px, ascent, threshold):
    path, index, size = font_spec
    big_font = ImageFont.truetype(path, size * SUPERSAMPLE, index=index)
    small_font = ImageFont.truetype(path, size, index=index)
    advs = []
    glyphs = []
    for cp in range(FIRST_CHAR, FIRST_CHAR + COUNT):
        ch = chr(cp)
        adv = int(round(small_font.getlength(ch)))
        if adv < 1:
            adv = 1
        advs.append(adv)
        if ch == " ":
            glyphs.append((adv, [0] * (px * ((max(advs) + 7) // 8) if False else 0)))
            # 占位，stride 稍后统一补
            glyphs[-1] = (adv, None)
            continue
        big = Image.new("L", (adv * SUPERSAMPLE, px * SUPERSAMPLE), 0)
        d = ImageDraw.Draw(big)
        d.text((0, ascent * SUPERSAMPLE), ch, font=big_font, fill=255, anchor="ls")
        small = big.resize((adv, px), Image.Resampling.BOX)
        pix = [[0] * adv for _ in range(px)]
        for y in range(px):
            for x in range(adv):
                if small.getpixel((x, y)) >= threshold:
                    pix[y][x] = 1
        glyphs.append((adv, pix))
    return advs, glyphs


def pack_face(advs, glyphs, px):
    max_adv = max(advs)
    stride = (max_adv + 7) // 8
    data = []
    for i, (adv, pix) in enumerate(glyphs):
        if pix is None:
            data.extend([0] * (px * stride))
            continue
        for y in range(px):
            row = [0] * stride
            for x in range(adv):
                if pix[y][x]:
                    row[x >> 3] |= 0x80 >> (x & 7)
            data.extend(row)
    return max_adv, stride, data


def c_array(values, per_line=28):
    lines = []
    for i in range(0, len(values), per_line):
        chunk = values[i:i + per_line]
        lines.append("  " + ",".join(str(v) for v in chunk) + ",")
    return "\n".join(lines)


def generate(out_path, preview_path=None):
    out = []
    out.append("// 自动生成：tools/gen_bmfont.py（Noto Sans CJK SC Light/DemiLight + JetBrains Mono Light 1-bit 点阵）")
    out.append("// 不要手改；改字重/字号请改脚本 FACES 后重新生成。")
    out.append('#include "bmfont.h"')
    out.append("")
    preview_faces = []
    for name, spec, px, ascent, threshold, desc in FACES:
        advs, glyphs = build_face(name, spec, px, ascent, threshold)
        max_adv, stride, data = pack_face(advs, glyphs, px)
        out.append("// %s: %d glyphs, %dpx, ascent %d, stride %d, maxAdv %d (%s)"
                   % (name, COUNT, px, ascent, stride, max_adv, desc))
        out.append("static const uint8_t %s_ADV[%d] = {" % (name, COUNT))
        out.append(c_array(advs))
        out.append("};")
        out.append("static const uint8_t %s_BITS[] = {" % name)
        out.append(c_array(data))
        out.append("};")
        out.append("const BmFont %s = {%d, %d, 0x20, %d, %d, %s_ADV, %s_BITS};"
                   % (name, px, ascent, COUNT, stride, name, name))
        out.append("")
        preview_faces.append((name, px, ascent, stride, advs, glyphs, desc))
    os.makedirs(os.path.dirname(out_path), exist_ok=True)
    with open(out_path, "w", encoding="utf-8") as f:
        f.write("\n".join(out))
    print("wrote", out_path)
    if preview_path:
        render_preview(preview_path, preview_faces)
        print("wrote", preview_path)


def render_preview(path, faces):
    # 每种字体渲染示例文本（用生成后的位图逐像素绘制，放大 2 倍便于检查）
    samples = ["Activitized ePaper 0123456789", "GitHub Mail BLE 88% 12:34 @#%&*()"]
    scale = 2
    blocks = []
    total_h = 6
    for name, px, ascent, stride, advs, glyphs, desc in faces:
        h = (px * len(samples) + 6 * (len(samples) - 1) + 10) * scale
        blocks.append((total_h, h, name, px, ascent, stride, advs, glyphs))
        total_h += h
    img = Image.new("L", (840 * scale, total_h + 6), 255)
    for top, h, name, px, ascent, stride, advs, glyphs in blocks:
        y = top + 4 * scale
        for text in samples:
            x = 4 * scale
            for ch in text:
                cp = ord(ch)
                if cp < FIRST_CHAR or cp >= FIRST_CHAR + COUNT:
                    continue
                adv, pix = glyphs[cp - FIRST_CHAR]
                if pix:
                    for yy in range(px):
                        for xx in range(adv):
                            if pix[yy][xx]:
                                for sy in range(scale):
                                    for sx in range(scale):
                                        img.putpixel((x + xx * scale + sx, y + yy * scale + sy), 0)
                x += adv * scale
            y += (px + 6) * scale
    img.save(path)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", default=None, help="输出 C++ 文件")
    ap.add_argument("--preview", default=None, help="输出点阵预览 PNG")
    args = ap.parse_args()
    root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    out_path = args.out or os.path.join(root, "src", "bmfont_data.cpp")
    generate(out_path, args.preview)


if __name__ == "__main__":
    main()
