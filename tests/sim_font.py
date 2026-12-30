"""点阵字体解析（与 bmfont_data.cpp / cnfont_data.cpp 一致），供界面模拟真实绘制文字。"""
import re
import os
from sim_common import SRC


def parse_bmfont(name):
    text = open(os.path.join(SRC, "bmfont_data.cpp"), encoding="utf-8").read()
    # 找到 kFontXX 定义行：{px, ascent, first, count, stride, kFontXX_ADV, kFontXX_BITS}
    m = re.search(r"const BmFont\s+" + name + r"\s*=\s*\{\s*(0x[0-9a-f]+|\d+)\s*,\s*(0x[0-9a-f]+|\d+)\s*,\s*(0x[0-9a-f]+|\d+)\s*,\s*(0x[0-9a-f]+|\d+)\s*,\s*(0x[0-9a-f]+|\d+)\s*,\s*(\w+)\s*,\s*(\w+)\s*\}", text)
    assert m, f"bmfont {name} not found"
    px, ascent, first, count, stride, adv_name, bits_name = m.groups()
    px, ascent, first, count, stride = map(lambda x: int(x, 0), (px, ascent, first, count, stride))

    def u8arr(arr_name):
        mm = re.search(r"\b" + arr_name + r"\[\d*\]\s*=\s*\{([^}]*)\}", text)
        return [int(x) & 0xFF for x in re.findall(r"\b\d+\b", mm.group(1))]

    adv = u8arr(adv_name)
    bits = u8arr(bits_name)
    assert len(adv) == count and len(bits) == count * px * stride, (name, len(adv), len(bits))
    return {"px": px, "ascent": ascent, "first": first, "count": count,
            "stride": stride, "adv": adv, "bits": bits}


def parse_cnfont():
    text = open(os.path.join(SRC, "cnfont_data.cpp"), encoding="utf-8").read()
    text = re.sub(r"//[^\n]*", "", text)
    cnt = int(re.search(r"kCnCount\s*=\s*(\d+)", text).group(1))

    def arr(name):
        a = text.index(name + "[]")
        b = text.index("};", a)
        return [int(x, 16) for x in re.findall(r"0x[0-9a-fA-F]+", text[a:b])]

    codes = arr("kCnCodes")
    g16 = arr("kCnGlyph16")
    g12 = arr("kCnGlyph12")
    assert len(codes) == cnt and len(g16) == cnt * 32 and len(g12) == cnt * 18
    return {"count": cnt, "codes": codes, "g16": g16, "g12": g12}


# text.cpp 的 Face 映射（TF_SMALL..TF_HUGE）
# TF_SMALL: kFont12, cjkSmall=true, cjkW=12
# TF_BODY : kFont16, cjkSmall=false, cjkW=16
# TF_MID  : kFont16b, cjkSmall=false, cjkW=16
# TF_LARGE: kFont24b, cjkSmall=false, cjkW=16
# TF_HUGE : kFont40, cjkSmall=false, cjkW=16
FONTS = {}
CN = None


def init():
    global CN
    FONTS["small"] = parse_bmfont("kFont12")
    FONTS["body"] = parse_bmfont("kFont16")
    FONTS["mid"] = parse_bmfont("kFont16b")
    FONTS["large"] = parse_bmfont("kFont24b")
    FONTS["huge"] = parse_bmfont("kFont40")
    CN = parse_cnfont()


def utf8_decode(s, i):
    c = s[i]
    if c < 0x80:
        return c, 1
    if (c & 0xE0) == 0xC0:
        return ((c & 0x1F) << 6) | (s[i + 1] & 0x3F), 2
    if (c & 0xF0) == 0xE0:
        return ((c & 0x0F) << 12) | ((s[i + 1] & 0x3F) << 6) | (s[i + 2] & 0x3F), 3
    return ord('?'), 1


def face(style):
    if style == "small":
        return FONTS["small"], True, 12, 11
    if style == "mid":
        return FONTS["mid"], False, 16, 15
    if style == "large":
        return FONTS["large"], False, 16, 15
    if style == "huge":
        return FONTS["huge"], False, 16, 15
    return FONTS["body"], False, 16, 15


def char_width(cp, style):
    bm, small, cjk_w, _ = face(style)
    if cp >= 0x80:
        return cjk_w
    idx = cp - bm["first"]
    if 0 <= idx < bm["count"]:
        return bm["adv"][idx]
    return bm["adv"][ord('?') - bm["first"]]


def text_width(s, style="body"):
    b = s.encode("utf-8") if isinstance(s, str) else s
    w, i = 0, 0
    while i < len(b):
        cp, k = utf8_decode(b, i)
        w += char_width(cp, style)
        i += k
    return w


def _bm_glyph(bm, ch):
    idx = ord(ch) - bm["first"]
    if not (0 <= idx < bm["count"]):
        idx = ord('?') - bm["first"]
    off = idx * bm["px"] * bm["stride"]
    return bm["bits"][off:off + bm["px"] * bm["stride"]], bm["adv"][idx]


def _cn_idx(cp):
    codes = CN["codes"]
    lo, hi = 0, len(codes) - 1
    while lo <= hi:
        mid = (lo + hi) >> 1
        v = codes[mid]
        if v == cp:
            return mid
        if v < cp:
            lo = mid + 1
        else:
            hi = mid - 1
    return -1


def draw_text(c, x, baseline, s, style="body", color=1):
    bm, small, cjk_w, cjk_top = face(style)
    top = baseline - bm["ascent"]
    b = s.encode("utf-8") if isinstance(s, str) else s
    i, cx = 0, x
    while i < len(b):
        cp, k = utf8_decode(b, i)
        i += k
        if cp < 0x80:
            bits, adv = _bm_glyph(bm, chr(cp))
            stride = bm["stride"]
            for ry in range(bm["px"]):
                for rx in range(adv):
                    if bits[ry * stride + (rx >> 3)] & (0x80 >> (rx & 7)):
                        c.set(cx + rx, top + ry, color)
            cx += adv
        else:
            idx = _cn_idx(cp)
            if idx >= 0:
                ctop = baseline - cjk_top
                if small:
                    p = CN["g12"][idx * 18:(idx + 1) * 18]
                    for bit in range(144):
                        if p[bit >> 3] & (0x80 >> (bit & 7)):
                            c.set(cx + (bit % 12), ctop + (bit // 12), color)
                else:
                    p = CN["g16"][idx * 32:(idx + 1) * 32]
                    for ry in range(16):
                        row = (p[ry * 2] << 8) | p[ry * 2 + 1]
                        for rx in range(16):
                            if row & (0x8000 >> rx):
                                c.set(cx + rx, ctop + ry, color)
                cx += cjk_w
            else:
                bits, adv = _bm_glyph(bm, '?')
                stride = bm["stride"]
                for ry in range(bm["px"]):
                    for rx in range(adv):
                        if bits[ry * stride + (rx >> 3)] & (0x80 >> (rx & 7)):
                            c.set(cx + rx, top + ry, color)
                cx += adv
    return cx


def draw_center(c, cx, baseline, s, style="body", color=1):
    draw_text(c, cx - text_width(s, style) // 2, baseline, s, style, color)


def draw_right(c, right_x, baseline, s, style="body", color=1):
    draw_text(c, right_x - text_width(s, style), baseline, s, style, color)


def ellipsize(c, s, max_w, style="body"):
    if text_width(s, style) <= max_w:
        return s
    b = s.encode("utf-8") if isinstance(s, str) else s
    out = b""
    i = 0
    while i < len(b):
        cp, k = utf8_decode(b, i)
        cand = out + b[i:i + k]
        if text_width(cand + b"..", style) > max_w:
            break
        out = cand
        i += k
    return out.decode("utf-8", "ignore") + ".."
