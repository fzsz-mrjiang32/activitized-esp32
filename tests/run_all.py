"""一键运行全部测试：GitHub 解析、图标缩放、界面渲染、静态一致性。"""
import os
import sys
import subprocess

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)

import test_github_parse
import test_icons
import test_ui_render
import test_static
import test_touch_buttons

TESTS = [
    ("GitHub 事件解析", test_github_parse.test_broken_before_fix,
     test_github_parse.test_fixed, test_github_parse.test_empty_and_error),
    ("图标缩放模拟", test_icons.test_icon_data, test_icons.render_statusbar_compare),
    ("触摸判定与按钮命中", test_touch_buttons.test_tap_threshold,
     test_touch_buttons.test_online_buttons, test_touch_buttons.test_source_guard),
    ("界面模拟渲染", test_ui_render.render_all),
    ("静态一致性", test_static.test_cnfont_consistency, test_static.test_icon_enum,
     test_static.test_ui_bounds, test_static.test_no_ble_residual,
     test_static.test_github_fix_present, test_static.test_layout_regressions),
]

if __name__ == "__main__":
    failed = 0
    for name, *fns in TESTS:
        try:
            for fn in fns:
                fn()
            print(f"[PASS] {name}")
        except Exception as e:
            failed += 1
            print(f"[FAIL] {name}: {e}")
            import traceback
            traceback.print_exc()
    print("=" * 50)
    print(f"结果: {len(TESTS) - failed}/{len(TESTS)} 通过")
    sys.exit(1 if failed else 0)
