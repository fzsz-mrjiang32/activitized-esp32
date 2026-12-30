"""VPN 交互真机模拟：模拟触摸点击驱动状态机，逐步渲染 PNG 供目视检查。

运行：python3 tests/test_vpn_interactive.py
输出：tests/out/vpn_step_*.png
"""
import os
from sim_vpn import VpnDevice, VP_X, VP_W, VP_Y0, VP_RH

OUT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "out")
os.makedirs(OUT, exist_ok=True)
NODE_FILE = os.path.join(os.path.dirname(os.path.abspath(__file__)),
                         "fixtures", "v2ray.txt")


def btn_center(i, y0, rh):
    """第 i 行按钮的中心坐标（与 ComponentPanel::hit 命中一致）。"""
    return VP_X + VP_W // 2, y0 + i * rh + rh // 2


def run():
    dev = VpnDevice(node_file=NODE_FILE)
    assert len(dev.nodes) == 3, f"应解析出 3 个节点，实际 {len(dev.nodes)}: {dev.nodes}"
    shots = []

    def snap(tag):
        c = dev.draw()
        p = os.path.join(OUT, f"vpn_step_{len(shots)+1:02d}_{tag}.png")
        c.save_png(p, 3)
        shots.append((tag, p))
        print(f"[{len(shots):02d}] phase={dev.phase} vpn_on={dev.vpn_on} "
              f"sel={dev.sel_node} detail={dev.detail_idx} -> {os.path.basename(p)}")

    # 1) 冷启动：进入 VPN，节点列表页
    snap("list_initial")

    # 2) 点击「全局代理: 关（点击开启）」→ 开启
    x, y = btn_center(0, VP_Y0, VP_RH)
    assert dev.tap(x, y), "toggle 点击未命中"
    assert dev.vpn_on, "全局代理未开启"
    snap("proxy_on")

    # 3) 点击第 2 个节点（长名称截断测试）→ 详情页
    x, y = btn_center(2, VP_Y0, VP_RH)
    assert dev.tap(x, y), "节点按钮未命中"
    assert dev.phase == "VP_DETAIL" and dev.detail_idx == 1
    snap("detail_long_name")

    # 4) 详情页点击「测试连接」→ 测试页
    x, y = btn_center(0, 116, 26)
    assert dev.tap(x, y), "测试连接未命中"
    assert dev.phase == "VP_TEST"
    snap("test_result")

    # 5) 测试页任意点击返回列表
    assert dev.tap(100, 100)
    assert dev.phase == "VP_LIST"
    snap("back_to_list")

    # 6) 再次进入第 2 个节点详情 → 设为当前节点
    x, y = btn_center(2, VP_Y0, VP_RH)
    assert dev.tap(x, y)
    x, y = btn_center(1, 116, 26)
    assert dev.tap(x, y), "设为当前节点未命中"
    assert dev.sel_node == 1 and dev.phase == "VP_LIST"
    snap("sel_node_2")

    # 7) 点击「全局代理: 开（点击关闭）」→ 关闭
    x, y = btn_center(0, VP_Y0, VP_RH)
    assert dev.tap(x, y)
    assert not dev.vpn_on
    snap("proxy_off")

    # 8) 空卡场景：无节点
    dev_empty = VpnDevice(node_text="")
    assert len(dev_empty.nodes) == 0
    dev_empty.draw().save_png(os.path.join(OUT, "vpn_step_08_empty.png"), 3)
    print("[08] phase=VP_LIST nodes=0 (空卡提示) -> vpn_step_08_empty.png")

    # 9) v2rayN JSON 导出格式解析
    json_sample = '''{"outbounds":[
      {"protocol":"vless","tag":"HK-香港","settings":{"vnext":[
        {"address":"hk.example.com","port":443,"users":[{"id":"11223344-5566-7788-99aa-bbccddeeff00"}]}
      ]},"streamSettings":{"network":"ws","security":"tls","wsSettings":{"path":"/ws","headers":{"Host":"hk.example.com"}}}}
    ]}'''
    dev_json = VpnDevice(node_text=json_sample)
    assert len(dev_json.nodes) == 1, f"JSON 解析失败: {dev_json.nodes}"
    dev_json.draw().save_png(os.path.join(OUT, "vpn_step_09_json.png"), 3)
    print(f"[09] JSON 节点解析 -> {dev_json.nodes} -> vpn_step_09_json.png")

    assert not dev.listPanel.rejects, f"列表页有控件被拒绝: {dev.listPanel.rejects}"
    assert not dev.detailPanel.rejects, f"详情页有控件被拒绝: {dev.detailPanel.rejects}"
    print(f"\nPASS: VPN 交互模拟 {len(shots)} 步，节点解析/点击命中/状态切换/布局拒绝均通过")


if __name__ == "__main__":
    run()
