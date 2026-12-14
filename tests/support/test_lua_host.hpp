#pragma once

#include <cstddef>
#include <optional>
#include <string>

#include "anomaly_service/anomaly_service.hpp"
#include "anomaly_service/specialscene_manifest.hpp"
#include "ark/core/hal.hpp"
#include "ark/core/mod_bus.hpp"
#include "ark/core/vfs.hpp"
#include "audio_service/fmod_audio_service.hpp"
#include "chart_pipeline/chart_compilation_service.hpp"
#include "chart_service/aff_document.hpp"
#include "chart_service/catalog_service.hpp"
#include "chart_service/custom_chart_service.hpp"
#include "chart_service/live_catalog_service.hpp"
#include "chart_service/parser_extension_service.hpp"
#include "gameplay_service/gameplay_context.hpp"
#include "gameplay_service/gameplay_telemetry.hpp"
#include "gameplay_service/gameplay_timing_service.hpp"
#include "graphics_service/graphics_media_service.hpp"
#include "history_service/history_service.hpp"
#include "host/reflect_host_port.hpp"
#include "hook_service/hook_arbitration_service.hpp"
#include "i18n_theme_service/i18n_theme_service.hpp"
#include "input_pipeline/advanced_input_service.hpp"
#include "ipc_service/ipc_bridge_service.hpp"
#include "net_service/net_service.hpp"
#include "note_pipeline/note_pipeline_service.hpp"
#include "platform_bridge/platform_bridge_service.hpp"
#include "registry_service/registry_service.hpp"
#include "sandbox_service/online_sync_isolator.hpp"
#include "script_host/bindings/lua_bindings.hpp"
#include "script_host/lua_script_host.hpp"
#include "song_select_service/song_select_service.hpp"
#include "storage_service/mod_storage_service.hpp"
#include "ui_service/cocos_bridge.hpp"
#include "ui_service/native_menu_service.hpp"
#include "ui_service/scene_lifecycle_service.hpp"
#include "storage_service/settings_registry.hpp"
#include "ui_service/settings_ui_injector.hpp"
#include "ui_service/touch_router_service.hpp"
#include "ui_service/tween_engine.hpp"
#include "ui_service/ui_tree_service.hpp"
#include "vfs_service/vfs_hook_service.hpp"

namespace ark::tests {

/**
 * Test-only convenience aggregate for standalone LuaScriptHost unit tests.
 *
 * Production code wires services exclusively through `IRuntimeModule::register_lua`
 * on `ILuaBindingRegistrar`; this fixture exists strictly under `tests/support/`
 * so unit tests can stand up a partial service graph without spinning up a full
 * `RuntimeHost`.
 */
struct TestLuaBindings {
    ark::core::VirtualFileSystem* vfs = nullptr;
    ark::runtime::VfsHookService* vfs_hooks = nullptr;
    ark::runtime::CustomChartService* charts = nullptr;
    ark::runtime::ChartCompilationService* chart_pipeline = nullptr;
    ark::runtime::AdvancedInputService* input_pipeline = nullptr;
    ark::runtime::CatalogService* catalog = nullptr;
    ark::runtime::LiveCatalogService* live_catalog = nullptr;
    ark::runtime::ParserExtensionService* parser_ext = nullptr;
    ark::runtime::SongSelectService* song_select = nullptr;
    ark::runtime::GameplayTelemetryService* telemetry = nullptr;
    ark::runtime::NativeMenuService* native_menu = nullptr;
    ark::runtime::GameplayTimingService* timing = nullptr;
    ark::runtime::AnomalyHookService* anomaly = nullptr;
    ark::runtime::SpecialSceneTimelineEngine* specialscene = nullptr;
    ark::runtime::CocosBridge* ui = nullptr;
    ark::runtime::UiTreeService* ui_tree = nullptr;
    ark::runtime::GraphicsMediaService* gfx = nullptr;
    ark::runtime::I18nThemeService* i18n_theme = nullptr;
    ark::runtime::SceneLifecycleService* scenes = nullptr;
    ark::runtime::TweenEngine* fx = nullptr;
    ark::runtime::TouchRouterService* touch = nullptr;
    ark::runtime::SettingsRegistry* settings = nullptr;
    ark::runtime::SettingsUiInjector* settings_ui = nullptr;
    ark::runtime::GameplayContext* gameplay = nullptr;
    ark::runtime::IGameplayPort* gameplay_port = nullptr;
    ark::runtime::ILiveChartPort* live_chart_port = nullptr;
    ark::runtime::IGameplaySandboxPort* gameplay_sandbox_port = nullptr;
    bool gameplay_camera_available = true;
    bool track_lanes_available = false;
    std::optional<bool> track_mesh_3d_available;
    ark::runtime::FmodAudioService* audio = nullptr;
    ark::runtime::ModStorageService* storage = nullptr;
    ark::runtime::HistoryService* history = nullptr;
    ark::runtime::OnlineSyncIsolator* isolator = nullptr;
    ark::runtime::NotePipelineService* notes = nullptr;
    ark::runtime::RegistryService* registry = nullptr;
    ark::runtime::HookArbitrationService* hooks = nullptr;
    ark::core::ModBus* mod_bus = nullptr;
    ark::runtime::IpcBridgeService* ipc = nullptr;
    ark::runtime::PlatformBridgeService* platform_bridge = nullptr;
    ark::runtime::NetService* net = nullptr;
    ark::runtime::HotReloadManager* manager = nullptr;
    ark::runtime::CrashGuard* crash_guard = nullptr;
    ark::runtime::IReflectHostPort* reflect_host = nullptr;
    ark::core::ILogger* logger = nullptr;
    ArkSandboxMode sandbox_mode = ARK_SANDBOX_STANDARD;
    size_t max_vm_memory_bytes = 64u * 1024u * 1024u;
    std::string build_id;
    std::string loader_version;
};

class TestLuaHostBase {
protected:
    ark::core::ModBus owned_mod_bus_;
};

class TestLuaHost final : private TestLuaHostBase, public ark::runtime::LuaScriptHost {
public:
    explicit TestLuaHost(const TestLuaBindings& b = {})
        : LuaScriptHost(make_config(b, &owned_mod_bus_)) {
        if (b.vfs) provide_service(b.vfs);
        if (b.vfs_hooks) {
            provide_service(b.vfs_hooks);
            provide_service<ark::runtime::IVfsPort>(b.vfs_hooks);
        }
        if (b.charts) {
            provide_service(b.charts);
            provide_service<ark::runtime::ICustomChartPort>(b.charts);
        }
        if (b.chart_pipeline) {
            provide_service(b.chart_pipeline);
            provide_service<ark::runtime::IChartPipelinePort>(b.chart_pipeline);
        }
        if (b.input_pipeline) provide_service(b.input_pipeline);
        if (b.catalog) {
            provide_service(b.catalog);
            provide_service<ark::runtime::ICatalogPort>(b.catalog);
        }
        if (b.live_catalog) provide_service(b.live_catalog);
        if (b.parser_ext) {
            provide_service(b.parser_ext);
            provide_service<ark::runtime::IParserExtensionPort>(b.parser_ext);
            if (b.live_catalog) b.live_catalog->set_parser_extensions(b.parser_ext);
            if (b.song_select) b.song_select->bind_parser_extensions(b.parser_ext);
            if (b.chart_pipeline) b.chart_pipeline->set_parser_extensions(b.parser_ext);
        }
        if (b.song_select) {
            provide_service(b.song_select);
            provide_service<ark::runtime::ISongSelectPort>(b.song_select);
        }
        if (b.telemetry) {
            provide_service(b.telemetry);
            provide_service<ark::runtime::ITelemetryPort>(b.telemetry);
        }
        if (b.native_menu) provide_service(b.native_menu);
        if (b.timing) {
            provide_service(b.timing);
            provide_service<ark::runtime::IGameplayTimingPort>(b.timing);
        }
        if (b.anomaly) provide_service(b.anomaly);
        if (b.specialscene) {
            provide_service(b.specialscene);
            provide_service<ark::runtime::ISpecialSceneTimelinePort>(b.specialscene);
        }
        if (b.ui) {
            provide_service(b.ui);
            provide_service<ark::runtime::IUiBridgePort>(b.ui);
        }
        if (b.ui_tree) {
            provide_service(b.ui_tree);
            provide_service<ark::runtime::IUiTreePort>(b.ui_tree);
        }
        if (b.gfx) provide_service(b.gfx);
        if (b.i18n_theme) provide_service(b.i18n_theme);
        if (b.scenes) {
            provide_service(b.scenes);
            provide_service<ark::runtime::ISceneLifecyclePort>(b.scenes);
        }
        if (b.fx) {
            provide_service(b.fx);
            provide_service<ark::runtime::ITweenPort>(b.fx);
        }
        if (b.touch) {
            provide_service(b.touch);
            provide_service<ark::runtime::ITouchRouterPort>(b.touch);
        }
        if (b.settings) {
            provide_service(b.settings);
            provide_service<ark::runtime::ISettingsPort>(b.settings);
        }
        if (b.settings_ui) provide_service(b.settings_ui);
        if (b.gameplay) {
            provide_service<ark::runtime::ILiveChartPort>(b.gameplay);
            provide_service<ark::runtime::IGameplaySandboxPort>(b.gameplay);
            provide_service<ark::runtime::IGameplayPort>(b.gameplay);
            provide_service(static_cast<ark::runtime::IGameplayActiveProbe*>(b.gameplay));
        } else {
            if (b.gameplay_port) provide_service<ark::runtime::IGameplayPort>(b.gameplay_port);
            if (b.live_chart_port) provide_service<ark::runtime::ILiveChartPort>(b.live_chart_port);
            if (b.gameplay_sandbox_port) provide_service<ark::runtime::IGameplaySandboxPort>(b.gameplay_sandbox_port);
        }
        if (b.audio) {
            provide_service(b.audio);
            provide_service<ark::runtime::IAudioPort>(b.audio);
        }
        if (b.storage) {
            provide_service(b.storage);
            provide_service<ark::runtime::IModStoragePort>(b.storage);
        }
        if (b.history) {
            provide_service(b.history);
            provide_service<ark::runtime::IHistoryPort>(b.history);
        }
        if (b.isolator) {
            provide_service(b.isolator);
            provide_service<ark::runtime::ISandboxIsolationPort>(b.isolator);
        }
        if (b.notes) {
            provide_service(b.notes);
            provide_service<ark::runtime::INotePipelinePort>(b.notes);
        }
        if (b.registry) {
            provide_service(b.registry);
            provide_service<ark::runtime::IRegistryPort>(b.registry);
        }
        if (b.hooks) {
            provide_service(b.hooks);
            provide_service<ark::runtime::IHookArbitrationPort>(b.hooks);
        }
        if (b.ipc) provide_service(b.ipc);
        if (b.platform_bridge) provide_service(b.platform_bridge);
        if (b.net) provide_service(b.net);
        if (b.reflect_host) provide_service<ark::runtime::IReflectHostPort>(b.reflect_host);
        set_flag("gameplay_camera_available", b.gameplay_camera_available);
        set_flag("track_lanes_available", b.track_lanes_available);
        set_flag("track_mesh_3d_available", b.track_mesh_3d_available.value_or(b.track_lanes_available));
        if (b.manager || b.crash_guard) set_manager_bindings(b.manager, b.crash_guard);

        using namespace ark::runtime::lua_bind;
        register_kernel_bindings(*this);
    }

    void dispatch_note_judged(int judge_type,
                              int early_late,
                              const ark::runtime::GameplayTelemetry& stats,
                              const ark::runtime::NoteJudgedEvent* detail = nullptr) {
        const ark::runtime::NoteJudgedLuaPayload payload{judge_type, early_late, &stats, detail};
        (void)dispatch_event_payload(ark::runtime::idl::LuaEventSlot::NoteJudged, &payload);
    }

private:
    static ark::runtime::ScriptHostConfig make_config(const TestLuaBindings& b,
                                                      ark::core::ModBus* fallback_bus) {
        ark::runtime::ScriptHostConfig cfg;
        cfg.mod_bus = b.mod_bus ? b.mod_bus : fallback_bus;
        cfg.logger = b.logger;
        cfg.sandbox_mode = b.sandbox_mode;
        cfg.max_vm_memory_bytes = b.max_vm_memory_bytes;
        cfg.build_id = b.build_id;
        cfg.loader_version = b.loader_version;
        return cfg;
    }
};

} // namespace ark::tests
