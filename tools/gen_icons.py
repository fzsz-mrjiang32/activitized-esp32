#!/usr/bin/env python3
"""从 Tabler Icons (MIT) 下载线性 SVG，生成 40x40 1-bit 点阵：
  - src/icons_data.cpp（内置兜底图标，顺序与 ui.h 的 IconKind 一致）
  - tools/iconpack/icons.bin（网络下发的图标包，42*2000 字节）
  - tools/iconpack/icons.txt（每行一个图标文件名，供固件校验版本）

图标一律来自网络下载的正版线性 SVG，禁止手绘。
"""
import os
import subprocess
import sys
import subprocess

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUT_DIR = os.path.join(ROOT, "tools", "iconpack")
SVG_DIR = os.path.join(OUT_DIR, "svg")
BASE = "https://cdn.jsdelivr.net/gh/tabler/tabler-icons@latest/icons/"

# 与 ui.h 枚举严格一致
ICONS = [
    ("IC_AUTH", "outline/shield-lock"),
    ("IC_CLOCK", "outline/clock"),
    ("IC_WEATHER", "outline/cloud"),
    ("IC_MUSIC", "outline/music"),
    ("IC_FILES", "outline/folder"),
    ("IC_NOTES", "outline/notebook"),
    ("IC_READER", "outline/book-2"),
    ("IC_CALC", "outline/calculator"),
    ("IC_STOPWATCH", "outline/stopwatch"),
    ("IC_BATTERY", "outline/battery-3"),
    ("IC_WIFI", "outline/wifi"),
    ("IC_SYNC", "outline/refresh"),
    ("IC_SETTINGS", "outline/settings"),
    ("IC_ABOUT", "outline/info-circle"),
    ("IC_POWER", "outline/power"),
    ("IC_SUN", "outline/sun"),
    ("IC_CLOUD", "outline/cloud"),
    ("IC_RAIN", "outline/cloud-rain"),
    ("IC_SNOW", "outline/cloud-snow"),
    ("IC_FOG", "outline/cloud-fog"),
    ("IC_THUNDER", "outline/cloud-storm"),
    ("IC_MOON", "outline/moon"),
    ("IC_PREV", "outline/player-skip-back"),
    ("IC_NEXT", "outline/player-skip-forward"),
    ("IC_PLAY", "outline/player-play"),
    ("IC_PAUSE", "outline/player-pause"),
    ("IC_SEARCH", "outline/search"),
    ("IC_DISC", "outline/disc"),
    ("IC_GITHUB", "brand/github"),
    ("IC_MAIL", "outline/mail"),
    ("IC_REMOTE", "outline/terminal-2"),
    ("IC_AI", "outline/sparkles"),
    ("IC_VOICE", "outline/microphone"),
    ("IC_BOLT", "outline/bolt"),
    ("IC_BATTERY_CHG", "outline/battery-charging"),
    ("IC_WIFI_OFF", "outline/wifi-off"),
    ("IC_FOLDER", "outline/folder"),
    ("IC_FILE", "outline/file-text"),
    ("IC_HEART", "outline/heart"),
    ("IC_HISTORY", "outline/history"),
    ("IC_VOL", "outline/volume"),
    ("IC_VOL_OFF", "outline/volume-off"),
]

PX, STRIDE, BYTES = 40, 5, 200


def fetch(name):
    os.makedirs(SVG_DIR, exist_ok=True)
    local = os.path.join(SVG_DIR, name.replace("/", "_") + ".svg")
    if not os.path.exists(local) or os.path.getsize(local) < 100:
        urls = [BASE + name + ".svg",
                "https://raw.githubusercontent.com/tabler/tabler-icons/main/icons/" + name + ".svg"]
        ok = False
        for url in urls:
            rc = subprocess.call(["curl", "-fsSL", "-A", "Mozilla/5.0", url, "-o", local])
            if rc == 0 and os.path.exists(local) and os.path.getsize(local) > 100:
                ok = True
                break
        if not ok:
            raise RuntimeError("download icon failed: " + name)
    return local


def raster(svg_path):
    png = svg_path + ".png"
    subprocess.check_call(["rsvg-convert", "-w", str(PX), "-h", str(PX), svg_path, "-o", png])
    from PIL import Image
    im = Image.open(png).convert("RGBA")
    rows = []
    for y in range(PX):
        vals = []
        for b in range(STRIDE):
            byte = 0
            for bit in range(8):
                x = b * 8 + bit
                r, g, bl, a = im.getpixel((x, y))
                if a > 100 and (r + g + bl) < 400:
                    byte |= 0x80 >> bit
            vals.append(byte)
        rows.extend(vals)
    return rows


def main():
    os.makedirs(OUT_DIR, exist_ok=True)
    pack = bytearray()
    lines = ["// 自动生成：tools/gen_icons.py（Tabler Icons MIT，40x40 1-bit，MSB left，1=黑）",
             "// 图标从网络 SVG 光栅化生成，禁止手绘；顺序与 ui.h 的 IconKind 一致。",
             '#include "icons.h"', "", "const uint8_t kIconData[][ICON_BYTES] = {"]
    for ename, src in ICONS:
        cached_bin = os.path.join(SVG_DIR, src.replace("/", "_") + ".bin")
        if os.path.exists(cached_bin):
            rows = list(open(cached_bin, "rb").read())
        else:
            rows = raster(fetch(src))
        assert len(rows) == BYTES, (ename, len(rows))
        pack.extend(rows)
        lines.append("  { // %s: %s" % (ename, src))
        for i in range(0, BYTES, 25):
            lines.append("    " + ",".join(str(v) for v in rows[i:i + 25]) + ",")
        lines.append("  },")
    lines.append("};")
    lines.append("")
    open(os.path.join(ROOT, "src", "icons_data.cpp"), "w", encoding="utf-8").write("\n".join(lines))
    open(os.path.join(OUT_DIR, "icons.bin"), "wb").write(pack)
    open(os.path.join(OUT_DIR, "icons.txt"), "w", encoding="utf-8").write("\n".join(src for _, src in ICONS) + "\n")
    print("generated %d icons, pack=%d bytes" % (len(ICONS), len(pack)))


if __name__ == "__main__":
    main()
