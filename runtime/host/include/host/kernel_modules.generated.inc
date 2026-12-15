// =============================================================================
// AUTO-GENERATED FROM runtime/**/module.yaml — DO NOT EDIT BY HAND (M9.1)
// Regenerate via: python tools/gen_module_topology.py
// =============================================================================

std::unique_ptr<IRuntimeModule> create_c_abi_bridge_module();
std::unique_ptr<IRuntimeModule> create_isolation_module();
std::unique_ptr<IRuntimeModule> create_anomaly_module();
std::unique_ptr<IRuntimeModule> create_registry_module();
std::unique_ptr<IRuntimeModule> create_note_pipeline_module();
std::unique_ptr<IRuntimeModule> create_storage_module();
std::unique_ptr<IRuntimeModule> create_net_module();
std::unique_ptr<IRuntimeModule> create_ui_bridge_module();
std::unique_ptr<IRuntimeModule> create_director_tick_module();
std::unique_ptr<IRuntimeModule> create_ipc_module();
std::unique_ptr<IRuntimeModule> create_platform_bridge_module();
std::unique_ptr<IRuntimeModule> create_scene_lifecycle_module();
std::unique_ptr<IRuntimeModule> create_telemetry_module();
std::unique_ptr<IRuntimeModule> create_touch_module();
std::unique_ptr<IRuntimeModule> create_vfs_module();
std::unique_ptr<IRuntimeModule> create_audio_module();
std::unique_ptr<IRuntimeModule> create_catalog_module();
std::unique_ptr<IRuntimeModule> create_chart_pipeline_module();
std::unique_ptr<IRuntimeModule> create_lifecycle_hooks_module();
std::unique_ptr<IRuntimeModule> create_live_catalog_module();
std::unique_ptr<IRuntimeModule> create_timing_module();
std::unique_ptr<IRuntimeModule> create_gameplay_module();
std::unique_ptr<IRuntimeModule> create_gfx_module();
std::unique_ptr<IRuntimeModule> create_input_pipeline_module();
std::unique_ptr<IRuntimeModule> create_song_select_module();
std::unique_ptr<IRuntimeModule> create_i18n_theme_module();
std::unique_ptr<IRuntimeModule> create_webview_module();
std::unique_ptr<IRuntimeModule> create_native_menu_module();

using GeneratedModuleFactory = std::unique_ptr<IRuntimeModule> (*)();
inline constexpr GeneratedModuleFactory kKernelModuleFactories[] = {
    &create_c_abi_bridge_module,
    &create_isolation_module,
    &create_anomaly_module,
    &create_registry_module,
    &create_note_pipeline_module,
    &create_storage_module,
    &create_net_module,
    &create_ui_bridge_module,
    &create_director_tick_module,
    &create_ipc_module,
    &create_platform_bridge_module,
    &create_scene_lifecycle_module,
    &create_telemetry_module,
    &create_touch_module,
    &create_vfs_module,
    &create_audio_module,
    &create_catalog_module,
    &create_chart_pipeline_module,
    &create_lifecycle_hooks_module,
    &create_live_catalog_module,
    &create_timing_module,
    &create_gameplay_module,
    &create_gfx_module,
    &create_input_pipeline_module,
    &create_song_select_module,
    &create_i18n_theme_module,
    &create_webview_module,
    &create_native_menu_module,
};
