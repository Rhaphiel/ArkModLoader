# ArkModLoader Dual SDK Parity Report (Lua ↔ C-ABI)

> **Auto-generated** from `sdk/idl/*.yaml` via `python tools/sdk_idl.py` (M8.6).
> Every `lua_equiv` and `c_equiv` link below is statically verified in Tier-1 CI — zero dangling references allowed.

## Summary

- **C-ABI Contract Version**: `v2.2` (FROZEN)
- **Total C-ABI Table Methods**: `528` (`231` mapped to Lua = **43.8%**; `297` native-only ABI/hook/binary-event primitives)
- **Total Lua SDK Functions**: `846` (`199` mapped directly to C-ABI = **23.5%**; `647` Lua-only ergonomics & kernel services)

## Per-Domain Parity Matrix

| Domain | C-ABI Table | C Methods | C→Lua Mapped | Lua Functions | Lua→C Mapped |
|---|---|---:|---:|---:|---:|
| [`core`](../sdk/idl/core.yaml) | `ArkEventV2API` | 30 | 3 | 81 | 18 |
| [`host_vfs`](../sdk/idl/host_vfs.yaml) | `ArkHostVfsAPI` | 11 | 10 | 0 | 0 |
| [`host_lifecycle`](../sdk/idl/host_lifecycle.yaml) | `ArkHostLifecycleAPI` | 9 | 4 | 0 | 0 |
| [`host_hook`](../sdk/idl/host_hook.yaml) | `ArkHostHookAPI` | 16 | 0 | 0 | 0 |
| [`host_binding`](../sdk/idl/host_binding.yaml) | `ArkHostBindingAPI` | 8 | 0 | 0 | 0 |
| [`host_binding_meta`](../sdk/idl/host_binding_meta.yaml) | `ArkHostBindingMetaAPI` | 2 | 0 | 0 | 0 |
| [`host_lua_bridge`](../sdk/idl/host_lua_bridge.yaml) | `ArkHostLuaBridgeAPI` | 19 | 0 | 0 | 0 |
| [`host_json`](../sdk/idl/host_json.yaml) | `ArkHostJsonAPI` | 12 | 0 | 0 | 0 |
| [`capabilities`](../sdk/idl/capabilities.yaml) | `ArkCapabilitiesAPI` | 8 | 0 | 0 | 0 |
| [`gameplay`](../sdk/idl/gameplay.yaml) | `ArkGameplayAPI` | 32 | 23 | 87 | 19 |
| [`geometry`](../sdk/idl/geometry.yaml) | `ArkGeometryAPI` | 16 | 8 | 0 | 0 |
| [`chart_pipeline`](../sdk/idl/chart_pipeline.yaml) | `ArkChartPipelineAPI` | 24 | 5 | 54 | 3 |
| [`live_catalog`](../sdk/idl/live_catalog.yaml) | `ArkLiveCatalogAPI` | 19 | 11 | 47 | 11 |
| [`input_pipeline`](../sdk/idl/input_pipeline.yaml) | `ArkInputPipelineAPI` | 20 | 6 | 14 | 6 |
| [`ui_tree`](../sdk/idl/ui_tree.yaml) | `ArkUiTreeAPI` | 70 | 42 | 163 | 31 |
| [`graphics_media`](../sdk/idl/graphics_media.yaml) | `ArkGraphicsMediaAPI` | 25 | 8 | 21 | 7 |
| [`platform_bridge`](../sdk/idl/platform_bridge.yaml) | `ArkPlatformBridgeAPI` | 26 | 16 | 45 | 16 |
| [`webview`](../sdk/idl/webview.yaml) | `ArkWebViewAPI` | 11 | 9 | 12 | 9 |
| [`i18n_theme`](../sdk/idl/i18n_theme.yaml) | `ArkI18nThemeAPI` | 11 | 6 | 21 | 6 |
| [`runtime_services`](../sdk/idl/runtime_services.yaml) | `ArkRuntimeServicesAPI` | 60 | 8 | 0 | 0 |
| [`live_art`](../sdk/idl/live_art.yaml) | `ArkLiveArtAPI` | 11 | 7 | 15 | 3 |
| [`partners`](../sdk/idl/partners.yaml) | `ArkPartnerSkillAPI` | 14 | 9 | 19 | 9 |
| [`story_vn`](../sdk/idl/story_vn.yaml) | `ArkStoryVnAPI` | 12 | 5 | 62 | 5 |
| [`modes`](../sdk/idl/modes.yaml) | `ArkModesAPI` | 16 | 7 | 33 | 7 |
| [`replay`](../sdk/idl/replay.yaml) | `ArkReplayAPI` | 18 | 17 | 30 | 17 |
| [`net`](../sdk/idl/net.yaml) | `ArkNetAPI` | 12 | 11 | 19 | 12 |
| [`diagnostics`](../sdk/idl/diagnostics.yaml) | `ArkDiagnosticsAPI` | 9 | 9 | 9 | 8 |
| [`updater`](../sdk/idl/updater.yaml) | `ArkUpdaterAPI` | 7 | 7 | 7 | 7 |
| [`reflect`](../sdk/idl/reflect.yaml) | - | 0 | 0 | 5 | 0 |
| [`lua_services`](../sdk/idl/lua_services.yaml) | - | 0 | 0 | 102 | 5 |

## Domain Breakdown

### Domain: `core` — Core Kernel Host API, Mod Lifecycle, VFS, Registry, Hooks & Event Bus

- **C-ABI Table**: `ArkEventV2API` (3/30 methods mapped to Lua)
  - Native/C-only (27): `hook_instance_vslot`, `hook_class_vslot`, `unhook`, `canonical_vtable_of`, `hook_instance_vslot_around`, `hook_class_vslot_around`, `get_mod_id`, `get_mod_data_dir`, `get_mods_root_dir`, `get_cache_dir`, `get_game_build_id`, `is_safe_mode`, `export_mod_api`, `import_mod_api`, `unexport_mod_api`, `publish_mod_event`, `subscribe_mod_event`, `unsubscribe_mod_event`, `publish_binary_event`, `subscribe_binary_event`, `unsubscribe_binary_event`, `register_handler`, `unregister_handler`, `call`, `subscribe`, `unsubscribe`, `publish`
- **Lua Functions**: 18/81 mapped directly to C-ABI methods

### Domain: `host_vfs` — Layered Host Virtual File System Overlay Service (ark:vfs)

- **C-ABI Table**: `ArkHostVfsAPI` (10/11 methods mapped to Lua)
  - Native/C-only (1): `unmount_mod`

### Domain: `host_lifecycle` — Layered Host Scene & Frame Lifecycle Subscription Service (ark:lifecycle)

- **C-ABI Table**: `ArkHostLifecycleAPI` (4/9 methods mapped to Lua)
  - Native/C-only (5): `unsubscribe_scene_enter`, `unsubscribe_scene_exit`, `is_scene_handle_valid`, `unsubscribe_frame_tick`, `unsubscribe_scene_init`

### Domain: `host_hook` — Layered Host Native Hooking, RTTI Discovery & Module Introspection Service (ark:hook)

- **C-ABI Table**: `ArkHostHookAPI` (0/16 methods mapped to Lua)
  - Native/C-only (16): `get_host_image_base`, `get_module_base`, `find_module_symbol`, `resolve_rtti_class`, `get_rtti_class_count`, `find_rtti_classes_with_prefix`, `is_rtti_derived_from`, `read_pristine_bytes`, `hook_vtable_slot`, `hook_inline_verified`, `unhook_native`, `unhook_mod_all`, `is_vtable_hooking_available`, `is_inline_hooking_available`, `is_code_patching_available`, `get_aot_bridge_status`

### Domain: `host_binding` — Layered Host Binding Profile Queries & Key-Addressed Code Patches Service (ark:binding)

- **C-ABI Table**: `ArkHostBindingAPI` (0/8 methods mapped to Lua)
  - Native/C-only (8): `has_verified_binding_profile`, `query_symbol`, `query_vtable_slot`, `query_struct_offset`, `has_code_patch`, `apply_code_patch`, `restore_code_patch`, `query_class_metadata`

### Domain: `host_binding_meta` — Read-only binding class and static bridge metadata (ark:binding_meta)

- **C-ABI Table**: `ArkHostBindingMetaAPI` (0/2 methods mapped to Lua)
  - Native/C-only (2): `get_aot_bridge_status`, `query_class_metadata`

### Domain: `host_lua_bridge` — Layered Host Native-to-Lua Marshalling Bridge Service (ark:lua_bridge)

- **C-ABI Table**: `ArkHostLuaBridgeAPI` (0/19 methods mapped to Lua)
  - Native/C-only (19): `register_lua_namespace`, `unregister_lua_namespace`, `lua_create_table`, `lua_table_get_field`, `lua_table_set_field`, `lua_table_get_index`, `lua_table_set_index`, `lua_table_length`, `lua_table_foreach`, `lua_push_result`, `lua_set_error`, `lua_retain_callback`, `lua_invoke_callback`, `lua_invoke_callback_ex`, `lua_release_callback`, `register_lua_scene_role`, `unregister_lua_scene_role`, `register_lua_hook_payload`, `unregister_lua_hook_payload`

### Domain: `host_json` — Layered Host RFC 8259 UTF-8 JSON Parser & String Escaper Service (ark:json)

- **C-ABI Table**: `ArkHostJsonAPI` (0/12 methods mapped to Lua)
  - Native/C-only (12): `parse`, `destroy`, `root`, `node_kind`, `size`, `at_index`, `find_key`, `as_bool`, `as_i64`, `as_f64`, `as_string_view`, `escape_string`

### Domain: `capabilities` — Extensible String Capability IDs & 32-bit Legacy Bitmask Projection Service (ark:capabilities)

- **C-ABI Table**: `ArkCapabilitiesAPI` (0/8 methods mapped to Lua)
  - Native/C-only (8): `has_mod_capability_id`, `list_mod_capability_ids`, `get_legacy_capability_mask`, `normalize_capability_id`, `capability_id_to_legacy_flag`, `legacy_flag_to_capability_id`, `is_high_risk_capability_id`, `is_offline_sandbox_capability_id`

### Domain: `gameplay` — Gameplay State Snapshot, Telemetry, Timing, Custom Note Pipeline & Anomalies

- **C-ABI Table**: `ArkGameplayAPI` (23/32 methods mapped to Lua)
  - Native/C-only (9): `unsubscribe_note_judged`, `latch_chart_not_saved`, `get_telemetry_elapsed_ms`, `is_isolation_inline_hooks_installed`, `launch_song_ex`, `get_selected_partner`, `get_gauge_context`, `set_next_launch_gauge_override`, `clear_gauge_override`
- **Lua Functions**: 19/87 mapped directly to C-ABI methods

### Domain: `geometry` — 3D Camera Projection, Tilted Track Lanes, Meshes & Custom Note Types

- **C-ABI Table**: `ArkGeometryAPI` (8/16 methods mapped to Lua)
  - Native/C-only (8): `unproject_screen_ray`, `get_gameplay_track_node`, `set_node_transform_3d`, `register_custom_note_type`, `unregister_mod_note_types`, `register_track_mesh_3d`, `set_track_mesh_3d`, `unregister_track_mesh_3d`

### Domain: `chart_pipeline` — 4-Stage Native Chart Compilation Pipeline, AFF AST & Unlocks

- **C-ABI Table**: `ArkChartPipelineAPI` (5/24 methods mapped to Lua)
  - Native/C-only (19): `register_note_parser`, `register_timinggroup_hook`, `register_logic_pre_build`, `register_logic_post_build`, `register_ast_destroy`, `register_chart_destroy`, `register_render_arctap_hook`, `register_note_opacity_hook`, `unregister_callback`, `unregister_mod`, `set_ast_flag`, `get_chart_flag`, `set_note_props`, `set_note_maya_hidden`, `set_note_arctap_scale_x`, `inject_timing_events`, `resolve_note_position`, `parse_synthetic_aff`, `destroy_synthetic_ast`
- **Lua Functions**: 3/54 mapped directly to C-ABI methods

### Domain: `live_catalog` — Live SongDatabase & PackList Hot Registration

- **C-ABI Table**: `ArkLiveCatalogAPI` (11/19 methods mapped to Lua)
  - Native/C-only (8): `get_status`, `check_and_purge_collisions`, `on_custom_favorite_click`, `unregister_favorite_click`, `unregister_cell_update`, `unregister_mod`, `hot_register_songs_batch`, `hot_unregister_songs_batch`
- **Lua Functions**: 11/47 mapped directly to C-ABI methods

### Domain: `input_pipeline` — Multi-Touch Gestures, Dynamic Hitboxes & Input Arbitration

- **C-ABI Table**: `ArkInputPipelineAPI` (6/20 methods mapped to Lua)
  - Native/C-only (14): `is_input_bypassed`, `register_touch_move_hook`, `register_continuous_hook`, `set_timing_window_override`, `clear_timing_window_override`, `settle_note_judge`, `settle_note_miss`, `unregister_callback`, `unregister_mod`, `start_replay_playback`, `seek_replay_playback`, `stop_replay_playback`, `restore_replay_playback`, `set_playfield_participants`
- **Lua Functions**: 6/14 mapped directly to C-ABI methods

### Domain: `ui_tree` — Cocos2d-x UI Tree Inspector, .csb Patcher, Overlay HUD, FX & Native Settings

- **C-ABI Table**: `ArkUiTreeAPI` (42/70 methods mapped to Lua)
  - Native/C-only (28): `is_csb_hook_installed`, `get_running_scene`, `inspect_node`, `find_by_path`, `find_by_tag`, `find_by_rtti`, `reparent_node`, `create_node`, `unregister_csb_callback`, `unregister_mod`, `set_handle_position`, `create_container_handle`, `is_handle_visible`, `set_handle_skew`, `set_handle_transform_3d`, `get_handle_children`, `raw_node_of`, `owner_scene_of`, `wrap_mod_node`, `wrap_borrowed_node`, `add_child_raw`, `start_tween`, `cancel_tween`, `fx_fade`, `fx_move`, `get_or_create_field_blob`, `erase_field_blob`, `get_handle_text`
- **Lua Functions**: 31/163 mapped directly to C-ABI methods

### Domain: `graphics_media` — GLSL Shaders, Framebuffer Passes, Video & SpecialScene Timeline

- **C-ABI Table**: `ArkGraphicsMediaAPI` (8/25 methods mapped to Lua)
  - Native/C-only (17): `compile_shader_source`, `apply_shader_to_node`, `set_node_uniform_float`, `set_node_uniform_vec2`, `set_node_uniform_vec4`, `set_node_uniform_texture`, `set_screen_uniform_float`, `set_screen_uniform_vec2`, `set_screen_uniform_vec4`, `set_screen_uniform_texture`, `set_sprite_quad_vertices`, `get_sprite_quad_vertices`, `register_render_pass`, `unregister_render_pass`, `unregister_mod`, `play_video_on_node`, `get_capabilities_status`
- **Lua Functions**: 7/21 mapped directly to C-ABI methods

### Domain: `platform_bridge` — Native OS Dialogs, SAF Pickers, Asset Import & Key-Value Storage

- **C-ABI Table**: `ArkPlatformBridgeAPI` (16/26 methods mapped to Lua)
  - Native/C-only (10): `get_status`, `show_text_input`, `unregister_mod`, `ed25519_verify_hex`, `get_host_app_info`, `copy_text_to_clipboard`, `share_file`, `open_url`, `collect_platform_diagnostics`, `repackage_and_install_update`
- **Lua Functions**: 16/45 mapped directly to C-ABI methods

### Domain: `webview` — Sandboxed Offline OS WebView Surfaces for Mod Popups, Config UIs & Custom Scenes

- **C-ABI Table**: `ArkWebViewAPI` (9/11 methods mapped to Lua)
  - Native/C-only (2): `mount_virtual_file`, `unregister_mod`
- **Lua Functions**: 9/12 mapped directly to C-ABI methods

### Domain: `i18n_theme` — .mo Localization, Translation Overrides, Fonts & Themes

- **C-ABI Table**: `ArkI18nThemeAPI` (6/11 methods mapped to Lua)
  - Native/C-only (5): `is_mo_hooked`, `is_bin_loc_hooked`, `lookup_translation`, `register_font_override`, `unregister_mod`
- **Lua Functions**: 6/21 mapped directly to C-ABI methods

### Domain: `runtime_services` — Kernel Storage, Descriptor Registry, Hook Arbitration, Settings, Catalog, Audio & Game String Services

- **C-ABI Table**: `ArkRuntimeServicesAPI` (8/60 methods mapped to Lua)
  - Native/C-only (52): `storage_get_string`, `storage_set_string`, `storage_remove_key`, `storage_save`, `storage_list_entries`, `storage_get_bool`, `storage_set_bool`, `registry_register_descriptor`, `registry_unregister_descriptor`, `registry_add_host_capabilities`, `hooks_set_default_fallback`, `hooks_dispatch_observers`, `hooks_run_modifiers`, `hooks_invoke_replacement`, `settings_register_category`, `settings_register_toggle`, `settings_unregister_item`, `settings_unregister_callback_owner`, `catalog_get_local_custom_song`, `audio_play_sfx_file`, `audio_stop_sfx_file`, `vfs_purge_game_path_cache`, `read_game_std_string`, `init_game_std_string`, `destroy_game_std_string`, `registry_has_capability`, `registry_is_module_active`, `registry_get_binding_coverage`, `registry_list_capabilities`, `binding_has_code_patch`, `binding_apply_code_patch`, `binding_restore_code_patch`, `settings_register_slider`, `settings_register_action`, `settings_register_text`, `settings_register_submenu`, `settings_mod_register_category`, `settings_mod_register_toggle`, `settings_mod_register_slider`, `settings_mod_register_action`, `settings_mod_register_text`, `settings_mod_register_submenu`, `settings_mod_remove_item`, `settings_mod_clear_items`, `settings_ui_refresh`, `settings_ui_go_back`, `settings_ui_close`, `pause_add_timeline_button`, `pause_remove_timeline_button`, `settings_mod_get_option`, `settings_mod_get_float`, `settings_mod_set_option`

### Domain: `live_art` — Multi-Backend Live-Art Engine & Animation Controllers

- **C-ABI Table**: `ArkLiveArtAPI` (7/11 methods mapped to Lua)
  - Native/C-only (4): `create_sprite_3d`, `register_backend`, `unregister_backend`, `unregister_mod`
- **Lua Functions**: 3/15 mapped directly to C-ABI methods

### Domain: `partners` — Custom Partners & Polymorphic CharacterAbility Skill Engine

- **C-ABI Table**: `ArkPartnerSkillAPI` (9/14 methods mapped to Lua)
  - Native/C-only (5): `register_custom_partner`, `unregister_custom_partner`, `unregister_mod`, `get_display_override`, `get_selected_custom_display`
- **Lua Functions**: 9/19 mapped directly to C-ABI methods

### Domain: `story_vn` — Story Mode, VNScene Extensions & Offline World Mode

- **C-ABI Table**: `ArkStoryVnAPI` (5/12 methods mapped to Lua)
  - Native/C-only (7): `register_vn_command_interceptor`, `unregister_vn_command_interceptor`, `clear_mod_story_extensions`, `set_post_game_return_entry`, `get_status`, `mount_native_vn_asset`, `mount_native_vn_script`
- **Lua Functions**: 5/62 mapped directly to C-ABI methods

### Domain: `modes` — Custom Courses, Composable Gameplay Modifiers & Skill Trials

- **C-ABI Table**: `ArkModesAPI` (7/16 methods mapped to Lua)
  - Native/C-only (9): `is_course_scene_active`, `active_modifier_count`, `has_gameplay_affecting_modifiers`, `course_count`, `get_active_course_run`, `unregister_mod`, `visit_active_modifiers`, `begin_replay_modifiers`, `end_replay_modifiers`
- **Lua Functions**: 7/33 mapped directly to C-ABI methods

### Domain: `replay` — Deterministic Replay Recorder, Offline Playback & Ghost Pace Delta

- **C-ABI Table**: `ArkReplayAPI` (17/18 methods mapped to Lua)
  - Native/C-only (1): `unregister_mod`
- **Lua Functions**: 17/30 mapped directly to C-ABI methods

### Domain: `net` — Sandboxed HTTP Client, Streaming Downloads, Community Server Routing & Server Classification (ark:net)

- **C-ABI Table**: `ArkNetAPI` (11/12 methods mapped to Lua)
  - Native/C-only (1): `unregister_mod`
- **Lua Functions**: 12/19 mapped directly to C-ABI methods

### Domain: `diagnostics` — First-Party Launch Diagnostics, OS Crash Collection & Resumable Report Uploader

- **C-ABI Table**: `ArkDiagnosticsAPI` (9/9 methods mapped to Lua)
- **Lua Functions**: 8/9 mapped directly to C-ABI methods

### Domain: `updater` — First-Party Community Signed Updater (L1 Hot-Update + L2 Android APK / iOS IPA Repackager)

- **C-ABI Table**: `ArkUpdaterAPI` (7/7 methods mapped to Lua)
- **Lua Functions**: 7/7 mapped directly to C-ABI methods

### Domain: `reflect` — Whitelist-Driven Controlled Engine Reflection & Shadow VTable Hooks (ark.reflect)

- **C-ABI Table**: *(Lua-primary kernel services — no C-ABI ModBus table yet)*
- **Lua Functions**: 0/5 mapped directly to C-ABI methods

### Domain: `lua_services` — Lua-Primary Kernel Services (Audio, IPC, Song Select, Scenes, History)

- **C-ABI Table**: *(Lua-primary kernel services — no C-ABI ModBus table yet)*
- **Lua Functions**: 5/102 mapped directly to C-ABI methods
