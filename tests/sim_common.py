"""界面模拟公共工具：解析真实图标数据、1-bit 画布、点阵渲染。"""
import re
import os
from PIL import Image

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SRC = os.path.join(ROOT, "src")

ICON_PX = 40
ICON_STRIDE = 5
ICON_BYTES = ICON_PX * ICON_STRIDE  # 200

ICON_NAMES = [
    "IC_AUTH", "IC_CLOCK", "IC_WEATHER", "IC_MUSIC", "IC_FILES", "IC_NOTES", "IC_READER",
    "IC_CALC", "IC_STOPWATCH", "IC_BATTERY", "IC_WIFI", "IC_SYNC", "IC_SETTINGS",
    "IC_ABOUT", "IC_POWER",
    "IC_SUN", "IC_CLOUD", "IC_RAIN", "IC_SNOW", "IC_FOG", "IC_THUNDER", "IC_MOON",
    "IC_PREV", "IC_NEXT", "IC_PLAY", "IC_PAUSE", "IC_SEARCH", "IC_DISC",
    "IC_GITHUB", "IC_MAIL", "IC_REMOTE", "IC_AI", "IC_VOICE", "IC_BOLT",
    "IC_BATTERY_CHG", "IC_WIFI_OFF", "IC_FOLDER", "IC_FILE", "IC_HEART", "IC_HISTORY",
    "IC_VOL", "IC_VOL_OFF",
]
IC = {name: i for i, name in enumerate(ICON_NAMES)}


def load_icons():
    """解析 src/icons_data.cpp 中的 kIconData[][200] 数组。"""
    text = open(os.path.join(SRC, "icons_data.cpp"), encoding="utf-8").read()
    body = text[text.index("kIconData"):]
    body = re.sub(r"//[^\n]*", "", body)  # 先剥离注释（如 battery-3 中的数字）
    # 每个图标一个 {...} 块
    blocks = re.findall(r"\{([^{}]*)\}", body)
    icons = []
    for blk in blocks:
        nums = [int(x) & 0xFF for x in re.findall(r"\b\d+\b", blk)]
        if len(nums) == ICON_BYTES:
            icons.append(nums)
    assert len(icons) == 42, f"expected 42 icons, got {len(icons)}"
    return icons


def icon_bit(icon, x, y):
    return (icon[y * ICON_STRIDE + (x >> 3)] >> (7 - (x & 7))) & 1


class Canvas:
    """200x200 1-bit 画布，1=黑 0=白（与 src/canvas.cpp 一致）。"""
    def __init__(self, w=200, h=200):
        self.w, self.h = w, h
        self.px = [[0] * w for _ in range(h)]

    def fill(self, v):
        self.px = [[v] * self.w for _ in range(self.h)]

    def set(self, x, y, v=1):
        if 0 <= x < self.w and 0 <= y < self.h:
            self.px[y][x] = v

    def rect(self, x, y, w, h, v=1):
        for yy in range(y, y + h):
            for xx in range(x, x + w):
                self.set(xx, yy, v)

    def line_h(self, x0, x1, y, v=1):
        for xx in range(x0, x1 + 1):
            self.set(xx, y, v)

    def uiIconScaled(self, icon, x, y, size, color=1, quarter=True):
        """精确复现 src/ui.cpp 的 uiIconScaled。quarter=True 用 1/4 墨迹阈值。"""
        for dy in range(size):
            y0 = dy * ICON_PX // size
            y1 = (dy + 1) * ICON_PX // size
            if y1 <= y0:
                y1 = y0 + 1
            for dx in range(size):
                x0 = dx * ICON_PX // size
                x1 = (dx + 1) * ICON_PX // size
                if x1 <= x0:
                    x1 = x0 + 1
                cnt = 0
                for sy in range(y0, y1):
                    for sx in range(x0, x1):
                        cnt += icon_bit(icon, sx, sy)
                tot = (x1 - x0) * (y1 - y0)
                if (cnt * 4 >= tot) if quarter else (cnt * 8 >= tot):
                    self.set(x + dx, y + dy, color)

    def uiIcon(self, icon, cx, cy, color=1):
        x0, y0 = cx - ICON_PX // 2, cy - ICON_PX // 2
        for y in range(ICON_PX):
            for x in range(ICON_PX):
                if icon_bit(icon, x, y):
                    self.set(x0 + x, y0 + y, color)

    def save_png(self, path, scale=3):
        img = Image.new("RGB", (self.w, self.h), "white")
        p = img.load()
        for y in range(self.h):
            for x in range(self.w):
                c = 0 if self.px[y][x] else 255
                p[x, y] = (c, c, c)
        if scale > 1:
            img = img.resize((self.w * scale, self.h * scale), Image.NEAREST)
        img.save(path)
