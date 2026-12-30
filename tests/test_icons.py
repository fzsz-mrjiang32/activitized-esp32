"""图标缩放测试 + 状态栏界面模拟：量化 40x40 -> 10x10 缩放的墨迹丢失。"""
import os
from sim_common import Canvas, load_icons, IC, ICON_PX

OUT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "out")
os.makedirs(OUT, exist_ok=True)


def ink(canvas, x, y, size):
    return sum(canvas.px[y + dy][x + dx]
               for dy in range(size) for dx in range(size))


def test_icon_data():
    icons = load_icons()
    assert len(icons) == 42
    # 关键状态栏图标在 40x40 原始墨迹量应合理（非全空）
    for name in ("IC_WIFI", "IC_WIFI_OFF", "IC_BATTERY", "IC_BATTERY_CHG"):
        raw = sum(icon_bit(icons[IC[name]], x, y)
                  for y in range(ICON_PX) for x in range(ICON_PX))
        assert raw > 80, f"{name} 原始墨迹过少: {raw}"


def icon_bit(icon, x, y):
    return (icon[y * 5 + (x >> 3)] >> (7 - (x & 7))) & 1


def render_statusbar_compare():
    """把当前状态栏（10px/1/4阈值）与候选改进并排放大渲染。"""
    icons = load_icons()
    names = ["IC_WIFI", "IC_WIFI_OFF", "IC_BATTERY", "IC_BATTERY_CHG"]
    # 每行一种配置：(标题, size, quarter)
    configs = [
        ("OLD s=10 q=1/4", 10, True),
        ("s=10 q=1/8", 10, False),
        ("s=12 q=1/4", 12, True),
        ("NOW s=12 q=1/8", 12, False),
        ("s=14 q=1/4", 14, True),
        ("s=14 q=1/8", 14, False),
    ]
    c = Canvas(240, len(configs) * 46 + 8)
    c.fill(0)
    for row, (_, size, quarter) in enumerate(configs):
        y = 4 + row * 46
        for col, name in enumerate(names):
            x = 8 + col * 58
            c.uiIconScaled(icons[IC[name]], x, y, size, 1, quarter)
            # 下方画 1px 分隔指示
            c.line_h(x, x + size - 1, y + 34, 1)
    p = os.path.join(OUT, "statusbar_icons_compare.png")
    c.save_png(p, scale=4)
    print("wrote", p)
    for label, size, quarter in configs:
        line = [label]
        for name in names:
            cc = Canvas(40, 40)
            cc.uiIconScaled(icons[IC[name]], 0, 0, size, 1, quarter)
            line.append(f"{name}={ink(cc, 0, 0, size)}")
        print("  " + "  ".join(line))


if __name__ == "__main__":
    test_icon_data()
    render_statusbar_compare()
    print("PASS: 图标数据加载与缩放模拟完成")
