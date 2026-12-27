#!/usr/bin/env python3
"""把任意 PNG 转成 200x200 1-bit 点阵的 C 语言数组（供墨水屏屏保/图片使用）。

用法:
  python3 tools/png_to_array.py input.png                 # 打印 C 数组
  python3 tools/png_to_array.py input.png -o ss_data.cpp   # 写 C 文件
  python3 tools/png_to_array.py input.png --bin screensaver.bin  # 同时写 SD 用 bin
  python3 tools/png_to_array.py input.png --name kMyImage --threshold 128 --dither

约定: 200x200，每行 25 字节，MSB 在左，bit=1 为黑（有墨）。
把生成的 screensaver.bin 放到 SD 卡根目录即可被屏保加载。
"""
import argparse
import sys

try:
    from PIL import Image, ImageOps
except Exception as e:
    sys.exit("需要 Pillow: pip install pillow (%s)" % e)


def to_1bit(path, threshold=128, dither=False, invert=False, width=200, height=200):
    im = Image.open(path).convert("L")
    # 保持比例，居中放到白底，避免拉伸变形
    im = ImageOps.contain(im, (width, height))
    canvas = Image.new("L", (width, height), 255)
    canvas.paste(im, ((width - im.width) // 2, (height - im.height) // 2))
    if dither:
        canvas = canvas.convert("1", dither=Image.Dither.FLOYDSTEINBERG)
        px = canvas.load()
        rows = [[(0 if px[x, y] else 1) for x in range(width)] for y in range(height)]
    else:
        px = canvas.load()
        rows = [[(1 if px[x, y] < threshold else 0) for x in range(width)] for y in range(height)]
    if invert:
        rows = [[1 - v for v in r] for r in rows]
    return rows


def pack(rows, width=200):
    stride = (width + 7) // 8
    data = []
    for row in rows:
        for b in range(stride):
            v = 0
            for i in range(8):
                x = b * 8 + i
                if x < width and row[x]:
                    v |= 0x80 >> i
            data.append(v)
    return data


def c_array(data, name):
    lines = ["// 自动生成 by tools/png_to_array.py：200x200 1-bit (MSB left, 1=black)",
             "// 放入 SD 卡根目录作为 screensaver.bin 即可替换内置屏保",
             "#include <stdint.h>",
             "extern const uint8_t %s[5000];" % name,
             "const uint8_t %s[5000] = {" % name]
    for i in range(0, len(data), 25):
        lines.append("  " + ",".join("0x%02X" % b for b in data[i:i + 25]) + ",")
    lines.append("};")
    return "\n".join(lines) + "\n"


def main():
    ap = argparse.ArgumentParser(description="PNG -> 200x200 1-bit C array")
    ap.add_argument("input")
    ap.add_argument("-o", "--output", help="输出 .cpp/.h 文件")
    ap.add_argument("--name", default="kScreensaverImage", help="C 数组变量名")
    ap.add_argument("--threshold", type=int, default=128, help="灰度阈值 0-255")
    ap.add_argument("--dither", action="store_true", help="Floyd-Steinberg 抖动（照片更细腻）")
    ap.add_argument("--invert", action="store_true", help="黑白反转")
    ap.add_argument("--bin", help="同时输出 5000 字节 raw bin（放到 SD /screensaver.bin）")
    args = ap.parse_args()

    rows = to_1bit(args.input, args.threshold, args.dither, args.invert)
    data = pack(rows)
    assert len(data) == 5000
    if args.bin:
        with open(args.bin, "wb") as f:
            f.write(bytes(data))
    text = c_array(data, args.name)
    if args.output:
        with open(args.output, "w", encoding="utf-8") as f:
            f.write(text)
    else:
        sys.stdout.write(text)


if __name__ == "__main__":
    main()
