# =============================================================================
# AUTO-GENERATED FROM runtime/**/module.yaml — DO NOT EDIT BY HAND
# Regenerate via: python tools/gen_module_topology.py
# =============================================================================

function(ark_define_infra_libraries)
    ark_add_runtime_library(
        ID data
        CMAKE_TARGET ark_data
        LAYER INFRA
        INCLUDES runtime/data/include
        SOURCES
            runtime/data/amod_package.cpp
            runtime/data/atomic_document_store.cpp
            runtime/data/package_repackager.cpp
            runtime/data/private_native_dcl.cpp
            runtime/data/zip_archive.cpp
        PUBLIC_LINKS ark_fabric
        EXTRA_LINKS ark_miniz
        COMPILE_DEFINITIONS ARK_HAS_MINIZ=1
    )

    ark_add_runtime_library(
        ID host_base
        CMAKE_TARGET ark_host_base
        LAYER INFRA
        INCLUDES runtime/host/base/include
        SOURCES
            runtime/host/c_abi_event_projection.cpp
            runtime/host/main_thread_dispatcher.cpp
            runtime/host/module_registry.cpp
            runtime/host/registry_port.cpp
        PUBLIC_LINKS ark_loader
        POSIX_THREADS_PUBLIC
    )

    ark_add_runtime_library(
        ID safety
        CMAKE_TARGET ark_safety
        LAYER INFRA
        INCLUDES runtime/safety_service/include
        SOURCES
            runtime/safety_service/crash_guard.cpp
        DEPENDS data
        PUBLIC_LINKS ark_fabric
    )

    ark_add_runtime_library(
        ID script_host
        CMAKE_TARGET ark_script_host
        LAYER INFRA
        INCLUDES runtime/script_host/include
        PRIVATE_GENERATED_INCLUDE
        SOURCES
            runtime/script_host/lua_vm_core.cpp
            runtime/script_host/lua_sandbox_env.cpp
            runtime/script_host/lua_event_dispatcher.cpp
            runtime/script_host/lua_scene_registry.cpp
            runtime/script_host/lua_mod_interop_registry.cpp
            runtime/script_host/lua_debug_session.cpp
            runtime/script_host/lua_script_host.cpp
            runtime/script_host/lua_json_codec.cpp
            runtime/script_host/native_lua_bridge.cpp
            runtime/script_host/bindings/lua_bind_root.cpp
            runtime/script_host/bindings/lua_bind_json.cpp
        GENERATED_SOURCES ARK_LUA_STDLIB_BUNDLE_CPP
        CODEGEN_DEPENDENCIES ark_lua_stdlib_bundle
        PUBLIC_DEPENDS host_base
        DEPENDS data
        PUBLIC_LINKS lua54
    )

    ark_add_runtime_library(
        ID wasm_host
        CMAKE_TARGET ark_wasm_host
        LAYER INFRA
        INCLUDES runtime/wasm_host/include
        SOURCES
            runtime/wasm_host/wasm_host_service.cpp
            runtime/wasm_host/wasm_module.cpp
            runtime/wasm_host/wasm_import_context.cpp
        DEPENDS host_base
        EXTRA_LINKS ark_wamr
    )

    ark_add_runtime_library(
        ID mod_discovery
        CMAKE_TARGET ark_mod_discovery
        LAYER INFRA
        INCLUDES runtime/mod_discovery/include
        SOURCES
            runtime/mod_discovery/mod_scanner.cpp
            runtime/mod_discovery/hot_reload_manager.cpp
            runtime/mod_discovery/reload_plan.cpp
            runtime/mod_discovery/install_transaction_engine.cpp
            runtime/mod_discovery/full_backup.cpp
            runtime/mod_discovery/mod_trust_verifier.cpp
            runtime/mod_discovery/system_bundle_provisioner.cpp
        PUBLIC_DEPENDS host_base safety
        DEPENDS data wasm_host
    )
endfunction()

function(ark_define_kernel_modules)
    ark_add_runtime_module(
        ID c_abi_bridge
        KIND KERNEL
        INCLUDES runtime/c_abi_bridge/include
        SOURCES
            runtime/c_abi_bridge/c_abi_bridge_module.cpp
        EXTRA_LINKS ark_arcaea_bindings
    )

    ark_add_runtime_module(
        ID isolation
        KIND KERNEL
        INCLUDES runtime/sandbox_service/include
        SOURCES
            runtime/sandbox_service/online_sync_isolator.cpp
            runtime/sandbox_service/isolation_module.cpp
        PUBLIC_LINKS ark_arcaea_bindings
        EXTRA_LINKS ark_data
    )

    ark_add_runtime_module(
        ID anomaly
        KIND KERNEL
        INCLUDES runtime/anomaly_service/include
        SOURCES
            runtime/anomaly_service/anomaly_service.cpp
            runtime/anomaly_service/specialscene_manifest.cpp
            runtime/anomaly_service/anomaly_module.cpp
        PUBLIC_DEPENDS isolation
        PUBLIC_LINKS ark_arcaea_bindings
        EXTRA_LINKS ark_data
    )

    ark_add_runtime_module(
        ID registry
        KIND KERNEL
        INCLUDES
            runtime/registry_service/include
            runtime/hook_service/include
        SOURCES
            runtime/registry_service/registry_service.cpp
            runtime/registry_service/registry_module.cpp
            runtime/hook_service/hook_arbitration_service.cpp
    )

    ark_add_runtime_module(
        ID note_pipeline
        KIND KERNEL
        INCLUDES runtime/note_pipeline/include
        SOURCES
            runtime/note_pipeline/note_pipeline_service.cpp
            runtime/note_pipeline/note_pipeline_module.cpp
        DEPENDS registry
        PUBLIC_LINKS ark_arcaea_bindings
    )

    ark_add_runtime_module(
        ID storage
        KIND KERNEL
        INCLUDES
            runtime/storage_service/include
            runtime/history_service/include
        SOURCES
            runtime/storage_service/mod_storage_service.cpp
            runtime/storage_service/settings_registry.cpp
            runtime/storage_service/storage_module.cpp
            runtime/history_service/history_service.cpp
        EXTRA_LINKS ark_data ark_arcaea_bindings
    )

    ark_add_runtime_module(
        ID net
        KIND KERNEL
        INCLUDES runtime/net_service/include
        SOURCES
            runtime/net_service/net_service.cpp
            runtime/net_service/net_routing_policy.cpp
            runtime/net_service/net_http_execution.cpp
            runtime/net_service/net_module.cpp
        DEPENDS isolation registry storage
        PUBLIC_LINKS ark_arcaea_bindings
        EXTRA_LINKS ark_data
    )
    if (WIN32)
        target_link_libraries(ark_mod_net PUBLIC ws2_32)
    endif()

    ark_add_runtime_module(
        ID ui_bridge
        KIND KERNEL
        INCLUDES runtime/ui_service/ui_bridge/include
        SOURCES
            runtime/ui_service/cocos_bridge.cpp
            runtime/ui_service/cocos_bridge_nodes.cpp
            runtime/ui_service/cocos_bridge_widgets.cpp
            runtime/ui_service/cocos_node_ops.cpp
            runtime/ui_service/layout_engine.cpp
            runtime/ui_service/ui_tree_service.cpp
            runtime/ui_service/ui_tree_query.cpp
            runtime/ui_service/ui_tree_inspector.cpp
            runtime/ui_service/node_fields_store.cpp
            runtime/ui_service/tween_engine.cpp
            runtime/ui_service/ui_bridge_module.cpp
        ORDER_DEPENDS registry
        PUBLIC_LINKS ark_arcaea_bindings
    )

    ark_add_runtime_module(
        ID director_tick
        KIND KERNEL
        INCLUDES runtime/lifecycle/director_tick/include
        SOURCES
            runtime/lifecycle/director_tick_service.cpp
            runtime/lifecycle/director_tick_module.cpp
        ORDER_DEPENDS ui_bridge
        EXTRA_LINKS ark_arcaea_bindings
    )

    ark_add_runtime_module(
        ID ipc
        KIND KERNEL
        INCLUDES runtime/ipc_service/include
        SOURCES
            runtime/ipc_service/ipc_bridge_service.cpp
            runtime/ipc_service/ipc_jsonrpc.cpp
            runtime/ipc_service/ipc_module.cpp
        ORDER_DEPENDS director_tick
    )

    ark_add_runtime_module(
        ID platform_bridge
        KIND KERNEL
        INCLUDES runtime/platform_bridge/include
        SOURCES
            runtime/platform_bridge/platform_bridge_service.cpp
            runtime/platform_bridge/platform_store_watcher.cpp
            runtime/platform_bridge/platform_bridge_module.cpp
        ORDER_DEPENDS director_tick
        EXTRA_LINKS ark_data
    )

    ark_add_runtime_module(
        ID scene_lifecycle
        KIND KERNEL
        INCLUDES runtime/ui_service/scene_lifecycle/include
        SOURCES
            runtime/ui_service/scene_lifecycle_service.cpp
            runtime/ui_service/scene_lifecycle_module.cpp
        PUBLIC_DEPENDS ui_bridge
        PUBLIC_LINKS ark_arcaea_bindings
    )

    ark_add_runtime_module(
        ID telemetry
        KIND KERNEL
        INCLUDES runtime/gameplay_service/telemetry/include
        SOURCES
            runtime/gameplay_service/gameplay_telemetry.cpp
            runtime/gameplay_service/telemetry_module.cpp
        DEPENDS ui_bridge
        ORDER_DEPENDS director_tick
        PUBLIC_LINKS ark_arcaea_bindings
    )

    ark_add_runtime_module(
        ID touch
        KIND KERNEL
        INCLUDES runtime/ui_service/touch/include
        SOURCES
            runtime/ui_service/touch_router_service.cpp
            runtime/ui_service/touch_module.cpp
        PUBLIC_DEPENDS platform_bridge ui_bridge
        PUBLIC_LINKS ark_arcaea_bindings
    )

    ark_add_runtime_module(
        ID vfs
        KIND KERNEL
        INCLUDES runtime/vfs_service/include
        SOURCES
            runtime/vfs_service/vfs_hook_service.cpp
            runtime/vfs_service/vfs_module.cpp
        DEPENDS isolation
        ORDER_DEPENDS storage
        EXTRA_LINKS ark_data ark_arcaea_bindings
    )

    ark_add_runtime_module(
        ID audio
        KIND KERNEL
        INCLUDES runtime/audio_service/include
        SOURCES
            runtime/audio_service/fmod_audio_service.cpp
            runtime/audio_service/audio_module.cpp
        DEPENDS isolation ui_bridge
        ORDER_DEPENDS vfs
        PUBLIC_LINKS ark_arcaea_bindings
    )

    ark_add_runtime_module(
        ID catalog
        KIND KERNEL
        INCLUDES runtime/chart_service/catalog/include
        SOURCES
            runtime/chart_service/aff_document.cpp
            runtime/chart_service/aff_carrier_lowering.cpp
            runtime/chart_service/catalog_service.cpp
            runtime/chart_service/custom_chart_service.cpp
            runtime/chart_service/parser_extension_service.cpp
            runtime/chart_service/parser_extension_pipeline.cpp
            runtime/chart_service/parser_extension_objects.cpp
            runtime/chart_service/parser_extension_consumers.cpp
            runtime/chart_service/catalog_module.cpp
        PUBLIC_DEPENDS note_pipeline storage
        DEPENDS isolation vfs
        PUBLIC_LINKS ark_arcaea_bindings
        EXTRA_LINKS ark_data
    )

    ark_add_runtime_module(
        ID chart_pipeline
        KIND KERNEL
        INCLUDES runtime/chart_pipeline/include
        SOURCES
            runtime/chart_pipeline/chart_compilation_service.cpp
            runtime/chart_pipeline/chart_compilation_hooks.cpp
            runtime/chart_pipeline/chart_compilation_stages.cpp
            runtime/chart_pipeline/chart_sky_geometry.cpp
            runtime/chart_pipeline/chart_pipeline_module.cpp
        PUBLIC_DEPENDS catalog isolation
        DEPENDS note_pipeline registry
        PUBLIC_LINKS ark_arcaea_bindings
    )

    ark_add_runtime_module(
        ID lifecycle_hooks
        KIND KERNEL
        INCLUDES runtime/lifecycle/lifecycle_hooks/include
        SOURCES
            runtime/lifecycle/lifecycle_hook_service.cpp
            runtime/lifecycle/lifecycle_hooks_module.cpp
        ORDER_DEPENDS audio catalog isolation platform_bridge vfs
        EXTRA_LINKS ark_arcaea_bindings
    )

    ark_add_runtime_module(
        ID live_catalog
        KIND KERNEL
        INCLUDES runtime/chart_service/live_catalog/include
        SOURCES
            runtime/chart_service/live_catalog_hooks.cpp
            runtime/chart_service/live_catalog_json.cpp
            runtime/chart_service/live_catalog_service.cpp
            runtime/chart_service/live_catalog_assets.cpp
            runtime/chart_service/live_catalog_packs.cpp
            runtime/chart_service/live_catalog_songs.cpp
            runtime/chart_service/live_catalog_transactions.cpp
            runtime/chart_service/live_catalog_module.cpp
        DEPENDS catalog isolation scene_lifecycle ui_bridge
        ORDER_DEPENDS vfs
        PUBLIC_LINKS ark_arcaea_bindings
        EXTRA_LINKS ark_data
    )

    ark_add_runtime_module(
        ID timing
        KIND KERNEL
        INCLUDES runtime/gameplay_service/timing/include
        SOURCES
            runtime/gameplay_service/audio_clock_sync.cpp
            runtime/gameplay_service/gameplay_timing_service.cpp
            runtime/gameplay_service/timing_module.cpp
        DEPENDS audio chart_pipeline isolation note_pipeline
        PUBLIC_LINKS ark_arcaea_bindings
    )

    ark_add_runtime_module(
        ID gameplay
        KIND KERNEL
        INCLUDES runtime/gameplay_service/gameplay/include
        SOURCES
            runtime/gameplay_service/gameplay_context.cpp
            runtime/gameplay_service/gameplay_chart.cpp
            runtime/gameplay_service/gameplay_notes.cpp
            runtime/gameplay_service/gameplay_seek.cpp
            runtime/gameplay_service/gameplay_track.cpp
            runtime/gameplay_service/gameplay_c_abi_bridge.cpp
            runtime/gameplay_service/gameplay_module.cpp
        PUBLIC_DEPENDS catalog note_pipeline telemetry ui_bridge
        DEPENDS audio isolation vfs chart_pipeline registry scene_lifecycle timing touch
        PUBLIC_LINKS ark_arcaea_bindings
    )

    ark_add_runtime_module(
        ID gfx
        KIND KERNEL
        INCLUDES runtime/graphics_service/include
        SOURCES
            runtime/graphics_service/graphics_media_service.cpp
            runtime/graphics_service/gfx_module.cpp
        DEPENDS anomaly audio gameplay ui_bridge vfs
        PUBLIC_LINKS ark_arcaea_bindings
    )

    ark_add_runtime_module(
        ID input_pipeline
        KIND KERNEL
        INCLUDES runtime/input_pipeline/include
        SOURCES
            runtime/input_pipeline/advanced_input_service.cpp
            runtime/input_pipeline/input_pipeline_module.cpp
        PUBLIC_DEPENDS gameplay touch
        DEPENDS chart_pipeline isolation registry
        PUBLIC_LINKS ark_arcaea_bindings
    )

    ark_add_runtime_module(
        ID song_select
        KIND KERNEL
        INCLUDES runtime/song_select_service/include
        SOURCES
            runtime/song_select_service/song_select_service.cpp
            runtime/song_select_service/song_select_module.cpp
        PUBLIC_DEPENDS catalog storage
        DEPENDS gameplay registry scene_lifecycle telemetry ui_bridge
        EXTRA_LINKS ark_arcaea_bindings
    )

    ark_add_runtime_module(
        ID i18n_theme
        KIND KERNEL
        INCLUDES runtime/i18n_theme_service/include
        SOURCES
            runtime/i18n_theme_service/i18n_theme_service.cpp
            runtime/i18n_theme_service/i18n_theme_module.cpp
        PUBLIC_DEPENDS ui_bridge
        DEPENDS audio gameplay scene_lifecycle song_select vfs
        PUBLIC_LINKS ark_arcaea_bindings
    )

    ark_add_runtime_module(
        ID webview
        KIND KERNEL
        INCLUDES runtime/webview_service/include
        SOURCES
            runtime/webview_service/webview_service.cpp
            runtime/webview_service/webview_module.cpp
        ORDER_DEPENDS director_tick platform_bridge
    )

    ark_add_runtime_module(
        ID native_menu
        KIND KERNEL
        INCLUDES runtime/ui_service/native_menu/include
        SOURCES
            runtime/ui_service/native_menu_service.cpp
            runtime/ui_service/settings_ui_injector.cpp
            runtime/ui_service/web_settings_renderer.cpp
            runtime/ui_service/native_menu_module.cpp
        PUBLIC_DEPENDS storage touch ui_bridge
        DEPENDS gameplay webview
        PUBLIC_LINKS ark_arcaea_bindings
    )
endfunction()

function(ark_define_presentation_extension_modules)
endfunction()

function(ark_define_play_extension_modules)
endfunction()

function(ark_define_composition_libraries)
    ark_add_runtime_library(
        ID lua_projection
        CMAKE_TARGET ark_lua_projection
        LAYER COMPOSITION
        INCLUDES runtime/lua_projection/include
        SOURCES
            runtime/lua_projection/lua_projection.cpp
            runtime/lua_projection/anomaly_lua_bind.cpp
            runtime/lua_projection/audio_lua_bind.cpp
            runtime/lua_projection/chart_pipeline_lua_bind.cpp
            runtime/lua_projection/charts_lua_bind.cpp
            runtime/lua_projection/gameplay_lua_bind.cpp
            runtime/lua_projection/gfx_lua_bind.cpp
            runtime/lua_projection/history_lua_bind.cpp
            runtime/lua_projection/i18n_theme_lua_bind.cpp
            runtime/lua_projection/import_assets_lua_bind.cpp
            runtime/lua_projection/input_pipeline_lua_bind.cpp
            runtime/lua_projection/ipc_lua_bind.cpp
            runtime/lua_projection/live_catalog_lua_bind.cpp
            runtime/lua_projection/manager_lua_bind.cpp
            runtime/lua_projection/net_lua_bind.cpp
            runtime/lua_projection/note_pipeline_lua_bind.cpp
            runtime/lua_projection/object_lua_bind.cpp
            runtime/lua_projection/parser_lua_bind.cpp
            runtime/lua_projection/pause_ui_lua_bind.cpp
            runtime/lua_projection/platform_lua_bind.cpp
            runtime/lua_projection/reflect_engine.cpp
            runtime/lua_projection/reflect_lua_bind.cpp
            runtime/lua_projection/registry_hooks_lua_bind.cpp
            runtime/lua_projection/scenes_lua_bind.cpp
            runtime/lua_projection/settings_lua_bind.cpp
            runtime/lua_projection/song_select_lua_bind.cpp
            runtime/lua_projection/storage_lua_bind.cpp
            runtime/lua_projection/ui_fx_lua_bind.cpp
            runtime/lua_projection/ui_tree_lua_bind.cpp
            runtime/lua_projection/vfs_lua_bind.cpp
            runtime/lua_projection/wasm_lua_bind.cpp
            runtime/lua_projection/webview_lua_bind.cpp
        PUBLIC_DEPENDS host_base script_host
        DEPENDS data safety mod_discovery wasm_host
        LINK_ALL_KERNEL_MODULES
        EXTRA_LINKS ark_arcaea_bindings
    )

    ark_add_runtime_library(
        ID kernel
        CMAKE_TARGET ark_kernel
        LAYER COMPOSITION
        INCLUDES runtime/host/include
        SOURCES
            runtime/host/builtin_mod_bundle.cpp
            runtime/host/first_party_extension_loader.cpp
            runtime/host/runtime_host.cpp
            runtime/host/wasm_host_imports.cpp
            runtime/kernel_modules.cpp
        GENERATED_SOURCES ARK_BUILTIN_BUNDLE_CPP ARK_BUILTIN_FONT_BLOB_CPP
        CODEGEN_DEPENDENCIES ark_builtin_mods_bundle
        PUBLIC_DEPENDS host_base script_host wasm_host safety mod_discovery lua_projection
        DEPENDS data
        LINK_ALL_KERNEL_MODULES
        EXTRA_LINKS ark_arcaea_bindings ark_miniz
    )

    ark_add_runtime_library(
        ID runtime
        CMAKE_TARGET ark_runtime
        LAYER COMPOSITION
        INCLUDES runtime/extensions/include
        PRIVATE_GENERATED_INCLUDE
        SOURCES
            runtime/extensions/first_party_extensions.cpp
        CODEGEN_DEPENDENCIES ark_first_party_extension_manifests
        PUBLIC_DEPENDS kernel
        PUBLIC_COMPILE_DEFINITIONS
            "ARK_EXT_PRESENTATION=$<BOOL:${ARK_EXT_PRESENTATION}>"
            "ARK_EXT_PLAY=$<BOOL:${ARK_EXT_PLAY}>"
            "ARK_EXT_OPS=$<BOOL:${ARK_EXT_OPS}>"
    )
endfunction()
