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
import test_elf_loader
import test_ext_unit
import test_store_build
import test_appmgr_intent
import test_ext_integration
import test_antipatterns
import test_readme_style
import test_audit_fixes
import test_launcher_ext
import test_elfapp_resident
import test_softf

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
     test_static.test_cstr_arg_guard, test_static.test_compile_error_guard,
     test_static.test_elf_apps_removal),
    ("Xtensa ELF 加载模拟", test_elf_loader.test_elf_loader),
    # 第 10 组（索引 9）：纯 C++ 单元双跑 + 打包脚本自洽
    ("外置应用纯逻辑单元与商店构建", test_ext_unit.test_native_unit,
     test_ext_unit.test_qemu_unit, test_store_build.test_store_build_and_check),
    # 第 11 组（索引 10）：QEMU/POSIX 集成、Intent 路由、反模式双向与 README 文风
    ("外置商店集成合规与文档文风", test_ext_integration.test_elf_embed_qemu,
     test_ext_integration.test_posix_txn_and_store_faults,
     test_appmgr_intent.test_appmgr_intent_routing,
     test_appmgr_intent.test_appmgr_source_contracts,
     test_antipatterns.test_antipatterns_bidirectional,
     test_audit_fixes.test_a1_spotify_token_real_save,
     test_audit_fixes.test_a2_ai_asr_config_real_save,
     test_audit_fixes.test_h1_wifi_saved_credential_hint,
     test_audit_fixes.test_h2_settings_startactivity_checked,
     test_audit_fixes.test_h3_files_startactivity_checked,
     test_audit_fixes.test_m1_launcher_startactivity_checked,
     test_audit_fixes.test_m2_touchcal_standard_finish,
     test_audit_fixes.test_m3_mail_port_explicit_error,
     test_audit_fixes.test_m4_ssh_key_dead_write_removed,
     test_audit_fixes.test_m5_auth_hint_direction,
     test_audit_fixes.test_m6_reader_hint_direction,
     test_audit_fixes.test_readme_special_key_table,
     test_audit_fixes.test_store_proto_dedup_meta_gate,
     test_audit_fixes.test_compliance_rules_tightened,
     test_readme_style.test_readme_style),
    # 第 12 组（索引 11）：ELF 驻留应用集成（QEMU 真跑）+ 组合渲染模型 + ABI v2 兼容矩阵
    ("ELF 驻留应用集成", test_elfapp_resident.test_resident_qemu,
     test_elfapp_resident.test_abi_v1_compat,
     test_launcher_ext.test_launcher_ext_model,
     test_launcher_ext.test_launcher_source_contract,
     test_launcher_ext.test_registry_and_ui_synced_with_removal),
    # 第 13 组（索引 12）：SoftF 软浮点对照 fuzz（QA 第 1 轮 harness 固化，含 B1-B4 回归）
    ("SoftF 软浮点对照 fuzz", test_softf.test_softf_fuzz),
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
