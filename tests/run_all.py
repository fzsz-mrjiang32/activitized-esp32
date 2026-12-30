"""一键运行全部测试：GitHub/音乐搜索解析、图标缩放、界面渲染、静态一致性。"""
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
import test_music_search
import test_intent
import test_vpn_interactive

TESTS = [
    ("GitHub 事件解析", test_github_parse.test_broken_before_fix,
     test_github_parse.test_fixed, test_github_parse.test_empty_and_error),
    ("音乐搜索解析", test_music_search.test_broken_before_fix,
     test_music_search.test_fixed_song, test_music_search.test_album_artist,
     test_music_search.test_source_guard),
    ("图标缩放模拟", test_icons.test_icon_data, test_icons.render_statusbar_compare),
    ("触摸判定与按钮命中", test_touch_buttons.test_tap_threshold,
     test_touch_buttons.test_online_buttons, test_touch_buttons.test_source_guard),
    ("界面模拟渲染", test_ui_render.render_all),
    ("VPN 交互真机模拟", test_vpn_interactive.run),
    ("架构根治(Intent/UI拒绝/模块/OTA)", test_intent.test_intent_routing_and_result,
     test_intent.test_ui_reject_overlap_and_small, test_intent.test_registry_and_launcher_decoupled,
     test_intent.test_no_global_coupling, test_intent.test_unified_ui,
     test_intent.test_module_abi, test_intent.test_ota_partitions),
    ("静态一致性", test_static.test_cnfont_consistency, test_static.test_icon_enum,
     test_static.test_ui_bounds, test_static.test_no_ble_residual,
     test_static.test_github_fix_present, test_static.test_layout_regressions,
     test_static.test_latest_features, test_static.test_brace_balance,
     test_static.test_cstr_arg_guard, test_static.test_compile_error_guard),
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
