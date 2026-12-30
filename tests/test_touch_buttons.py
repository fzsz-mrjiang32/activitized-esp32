"""触摸判定 + 音乐在线页按钮命中单元测试。

复现 touch.cpp 的平滑坐标 + kMoveThreshold 判定，以及
apps_music.cpp 的 onlineButtonHit / 小幅 SWIPE 兜底逻辑，
确保 20px 高的小按钮在手指微抖时仍能点中。
"""
import re
import os
from sim_common import SRC

ROW4_X = [4, 53, 102, 151]
ROW4_W = 45
ROW4_MID = [51, 100, 149]


def touch_gesture(points, threshold):
    """复现 touch.cpp：一阶低通平滑 + 起止位移阈值判定 TAP/SWIPE。

    points: 逐帧 (x, y) 采样；首帧为按下点。
    返回 ('TAP'|'SWIPE', 最终平滑坐标, 位移(dx,dy))
    """
    sx, sy = points[0]
    lx, ly = sx, sy
    moved = False
    for x, y in points[1:]:
        lx = (2 * lx + x) // 3
        ly = (2 * ly + y) // 3
        dx, dy = lx - sx, ly - sy
        if abs(dx) >= threshold or abs(dy) >= threshold:
            moved = True
    dx, dy = lx - sx, ly - sy
    if moved or abs(dx) >= threshold or abs(dy) >= threshold:
        return "SWIPE", (lx, ly), (dx, dy)
    return "TAP", (lx, ly), (dx, dy)


def online_button_hit(x, y):
    """复现 apps_music.cpp 的 onlineButtonHit 命中分派。"""
    if 42 <= y <= 66:
        return "source" if x < 70 else "search"
    if 68 <= y <= 88:
        if x < ROW4_MID[0]:
            return "prev"
        if x < ROW4_MID[1]:
            return "history"
        if x < ROW4_MID[2]:
            return "next"
        return "history"
    return None


def test_tap_threshold():
    # 手指点 45x20 按钮时轻微漂移 18px（持续多帧，平滑后收敛到 ~18px）
    # 旧版 threshold=16 会误判 SWIPE；新版 20 应判 TAP
    jitter = [(26, 78)] + [(44, 78)] * 10
    kind, _, (dx, dy) = touch_gesture(jitter, 16)
    assert kind == "SWIPE", f"旧阈值 16 应复现误判，实际 {kind} d=({dx},{dy})"
    kind, _, (dx, dy) = touch_gesture(jitter, 20)
    assert kind == "TAP", f"新阈值 20 应判定为 TAP，实际 {kind} d=({dx},{dy})"
    # 真正滑动 40px 仍应判 SWIPE
    swipe = [(26, 78)] + [(26, 118)] * 10
    kind, _, (dx, dy) = touch_gesture(swipe, 20)
    assert kind == "SWIPE", f"真正滑动不应被当成点击，实际 {kind} d=({dx},{dy})"


def test_online_buttons():
    # 第一行：音源框 (4..68)、搜索框 (72..196)
    assert online_button_hit(36, 55) == "source"
    assert online_button_hit(130, 55) == "search"
    # 第二行：4 个按钮中心
    centers = [(ROW4_X[i] + ROW4_W // 2, 78) for i in range(4)]
    expected = ["prev", "history", "next", "history"]
    for (x, y), want in zip(centers, expected):
        assert online_button_hit(x, y) == want, f"按钮中心 ({x},{y}) 命中错误"
    # 第二行边界：间隙中点两侧
    assert online_button_hit(50, 78) == "prev"
    assert online_button_hit(52, 78) == "history"
    assert online_button_hit(99, 78) == "history"
    assert online_button_hit(101, 78) == "next"
    assert online_button_hit(148, 78) == "next"
    assert online_button_hit(150, 78) == "history"
    # 列表区不应命中按钮
    assert online_button_hit(100, 105) is None


def test_source_guard():
    """确认源码里 threshold=20、平滑坐标判定、SWIPE 兜底都存在。"""
    t = open(os.path.join(SRC, "touch.cpp"), encoding="utf-8").read()
    assert "kMoveThreshold = 20" in t, "touch.cpp 阈值未放宽"
    assert "int dx = _lx - _sx" in t, "touch.cpp 未用平滑坐标判移动"
    m = open(os.path.join(SRC, "apps_music.cpp"), encoding="utf-8").read()
    assert "onlineButtonHit" in m, "音乐在线页未抽按钮命中"
    assert "abs(e.dx) <= 28 && abs(e.dy) <= 28" in m, "小幅 SWIPE 兜底缺失"


if __name__ == "__main__":
    test_tap_threshold()
    test_online_buttons()
    test_source_guard()
    print("PASS: 触摸判定 + 音乐在线按钮命中")
