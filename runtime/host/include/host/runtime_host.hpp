#pragma once

#include <atomic>
#include <cstddef>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "ark/core/hal.hpp"
#include "ark/core/loader.hpp"
#include "ark/core/loader_facets.hpp"
#include "host/c_abi_event_projection.hpp"
#include "host/main_thread_dispatcher.hpp"
#include "host/module_registry.hpp"
#include "host/net_transport.hpp"
#include "host/reload_summary.hpp"

namespace ark::runtime {

class CrashGuard;
class GameplayCAbiBridge;
class HotReloadManager;
class INodeOps;
class LuaScriptHost;
class WasmHostService;
struct WasmImportBindings;
class NetService;
class OnlineSyncIsolator;
class RegistryService;
class IReflectHostPort;

struct LoadedFirstPartyExtension {
    ArkModApiVersionFn min_api_version = nullptr;
    ArkModInitFn init = nullptr;
    ArkModShutdownFn shutdown = nullptr;
    std::function<void()> close_library;   /* Invoked AFTER ArkLoader::shutdown_native_mods() */
};

enum class EscapeHatchAction : uint8_t {
    SafeModeRestart = 0,
    DisableRecentModAndRestart = 1,
    ExportLogs = 2,
};

struct EscapeHatchResult {
    bool ok = false;
    bool requires_restart = false;
    std::string detail;
    std::string artifact_path;
};

/**
 * Platform-provided HAL handles and optional OS adapters passed into RuntimeHost::start().
 *
 * Keeps all Android JNI/ELF/POSIX/dlopen details inside `platforms/android/` and lets
 * future iOS (`platforms/ios/`) and Windows host unit tests boot the exact same
 * platform-neutral RuntimeHost composition root.
 */
struct RuntimeHostConfig {
    std::string platform = "unknown"; /* "android-arm64", "ios-arm64", "host-test" */
    std::string arch;                 /* Target image architecture, e.g. "arm64-v8a" */
    std::string base_files_dir;
    std::string private_files_dir;    /* App-private internal storage dir for Android 0400 DCL (/data/user/0/<pkg>/files) */
    bool supports_private_native_dcl = false;
    std::string profiles_dir;         /* Optional external BindingProfile override dir */
    std::string bundled_profiles_dir; /* Optional patch-time bundled BindingProfile dir (e.g. iOS Frameworks/ark_profiles) */
    std::function<std::vector<std::pair<std::string, std::string>>()> read_bundled_profiles; /* Optional patch-time bundled BindingProfile reader (e.g. Android APK assets) */
    bool native_bridge = false;
    bool auto_provision_builtin_manager = true;
    bool enforce_binding_coverage = false; /* Force strict required_binding_keys enforcement even on stub images */
    bool defer_phase1_hooks_to_gl_ready = false; /* Opt-in phased boot: install boot_phase>=1 hooks on GL Ready */

    std::unique_ptr<core::IBinaryImage> image;
    std::unique_ptr<core::IHookBackend> hook_backend;
    std::unique_ptr<core::ILogger> logger;
    std::unique_ptr<core::IStorageProvider> storage;
    const core::IProfileSource* profile_source = nullptr; /* Defaults to ark_arcaea_bindings embedded source */

    /* Optional platform-specific adapters (all safe no-ops / portable defaults when null) */
    std::function<void(const std::string& dir)> ensure_dir;
    std::function<void(const std::string& crash_marker_path)> install_crash_signal_handler;
    std::function<bool(core::IHookBackend&, core::ILogger*)> probe_inline_hooks;
    std::function<bool(ModuleRegistry&, std::string&)> register_kernel_modules;
    std::function<bool(ModuleRegistry&, std::string&)> register_extensions;
    std::vector<core::ModManifest> first_party_extensions;
    std::function<bool(const core::ModManifest&, LoadedFirstPartyExtension&, std::string&)>
        open_first_party_extension;
    NetTransport http_transport;
    PlatformAdapters platform_adapters;
    std::function<void()> on_gl_ready_platform;
    std::function<std::function<bool(const core::ModManifest&, std::string&)>(core::ArkLoader&)>
        create_native_plugin_loader;
    std::function<std::function<bool(const core::ModManifest&, std::string_view staged_dcl_path,
                                     std::string_view sha256_hex, std::string&)>(core::ArkLoader&)>
        create_private_dcl_loader;
    std::function<PlatformSecurityStatus()> query_platform_security;
    std::function<std::unique_ptr<INodeOps>(const core::IBinaryImage&,
                                            core::ILogger*,
                                            const core::RttiResolver*)> create_node_ops;
};

/**
 * Platform-Neutral ArkModLoader Composition Root.
 *
 * Orchestrates `ArkLoader`, `ModuleRegistry`, `MainThreadDispatcher`, `LuaScriptHost`, and
 * `HotReloadManager` without owning concrete domain services. Every kernel and extension
 * service is owned by its independent `IRuntimeModule` and shared through the single
 * unified `ModuleRegistry::services()` locator.
 */
class RuntimeHost {
public:
    RuntimeHost();
    ~RuntimeHost();

    RuntimeHost(const RuntimeHost&) = delete;
    RuntimeHost& operator=(const RuntimeHost&) = delete;

    RuntimeHostSummary start(RuntimeHostConfig config);
    void shutdown();
    void handle_director_frame(float dt);
    void notify_gl_ready();

    [[nodiscard]] bool is_started() const noexcept { return started_; }
    [[nodiscard]] RuntimeHostSummary summary() const;
    [[nodiscard]] core::ArkLoader* loader() noexcept { return loader_.get(); }
    [[nodiscard]] const core::ArkLoader* loader() const noexcept { return loader_.get(); }
    [[nodiscard]] ModuleRegistry& module_registry() noexcept { return modules_; }
    [[nodiscard]] const ModuleRegistry& module_registry() const noexcept { return modules_; }
    [[nodiscard]] CAbiEventProjection& c_abi_event_projection() noexcept { return c_abi_events_; }
    [[nodiscard]] const CAbiEventProjection& c_abi_event_projection() const noexcept { return c_abi_events_; }
    [[nodiscard]] MainThreadDispatcher* main_thread() noexcept { return main_thread_.get(); }
    [[nodiscard]] LuaScriptHost* lua_host() noexcept { return lua_host_.get(); }
    [[nodiscard]] HotReloadManager* hot_reload() noexcept { return hot_reload_.get(); }
    [[nodiscard]] CrashGuard* crash_guard() noexcept { return crash_guard_.get(); }

    /* Executes a native view-layer Escape Hatch recovery action (thread-safe). */
    EscapeHatchResult execute_escape_hatch_action(EscapeHatchAction action,
                                                  std::string_view export_dest_path = {});
    /* Notifies runtime that OS openURL/Intent dropped a .amod/.zip file into import/. */
    void notify_external_archive_dropped(std::string staged_path);

    template <typename T>
    [[nodiscard]] T* service() const noexcept {
        return modules_.service<T>();
    }

    /* Convenience forwarding accessors resolved via unified ModuleRegistry::services() */
    [[nodiscard]] NetService* net_service() noexcept { return modules_.service<NetService>(); }
    [[nodiscard]] OnlineSyncIsolator* online_isolator() noexcept { return modules_.service<OnlineSyncIsolator>(); }
    [[nodiscard]] RegistryService* registry_service() noexcept { return modules_.service<RegistryService>(); }
    [[nodiscard]] GameplayCAbiBridge* gameplay_c_abi_bridge() noexcept { return modules_.service<GameplayCAbiBridge>(); }

    [[nodiscard]] std::shared_ptr<const core::BindingProfile> binding_profile() const {
        return image_raw_ ? image_raw_->binding_profile() : nullptr;
    }

    static RuntimeHost* active_instance() noexcept;

private:
    void export_shadow_vtable_api();
    bool can_modify_virtual_calls() const;
    uint64_t register_shadow_hook(const ArkModContext* ctx, uint64_t node, const char* class_name,
                                  const char* slot_name, int32_t priority, ArkVCallCallback callback,
                                  void* user_data, bool whole_class, ArkVCallAroundCallback around = nullptr);

    void wire_script_and_hot_reload();
    void initialize_script_host();
    void bind_platform_ui();
    void initialize_mod_manager();
    void bind_developer_tools();
    void register_manager_operations();
    void bind_runtime_events();
    WasmImportBindings make_wasm_imports();
    void load_first_party_extensions();
    void sync_capability_graph_to_host();
    void unload_first_party_extensions();
    void handle_gl_ready();

    // Core loader declared FIRST so C++ reverse destruction destroys it LAST.
    std::unique_ptr<core::ArkLoader> loader_;
    std::unique_ptr<core::LoaderCoreFacets> loader_facets_;
    core::IBinaryImage* image_raw_ = nullptr;
    core::ILogger* logger_raw_ = nullptr;

    std::string arch_;
    std::string private_files_dir_;
    bool supports_private_native_dcl_ = false;
    std::string mods_root_;
    std::string import_dir_;
    std::string profiles_dir_;
    bool auto_provision_builtin_manager_ = true;

    std::function<void()> on_gl_ready_platform_cb_;
    std::function<bool(const core::ModManifest&, std::string&)> load_native_mod_cb_;
    std::function<bool(const core::ModManifest&, std::string_view, std::string_view, std::string&)>
        load_private_dcl_mod_cb_;
    std::function<PlatformSecurityStatus()> query_platform_security_cb_;
    std::vector<core::ModManifest> first_party_extensions_;
    std::function<bool(const core::ModManifest&, LoadedFirstPartyExtension&, std::string&)>
        open_first_party_extension_cb_;
    std::vector<std::function<void()>> first_party_extension_closers_;

    // Core host infrastructure (all domain services live inside their own IRuntimeModule)
    std::unique_ptr<CrashGuard> crash_guard_;
    std::unique_ptr<MainThreadDispatcher> main_thread_;
    std::unique_ptr<IReflectHostPort> reflect_port_;
    std::unique_ptr<LuaScriptHost> lua_host_;
    std::unique_ptr<WasmHostService> wasm_host_;
    std::unique_ptr<HotReloadManager> hot_reload_;

    RuntimeContext runtime_ctx_{};
    RuntimeHostSummary summary_{};
    std::shared_ptr<CapabilitySnapshot> capability_snapshot_ = std::make_shared<CapabilitySnapshot>();
    std::mutex capability_sync_mutex_;
    bool started_ = false;
    bool boot_marked_stable_ = false;

    // Declared LAST so its destructor runs reverse-topological module shutdown FIRST.
    core::ServiceInstanceSlot<RuntimeHost>::Guard active_slot_guard_;
    ModuleRegistry modules_;
    CAbiEventProjection c_abi_events_;
    EventSubscriptionScope host_subs_;
    TypedEventBus::FastChannel<PreFrameEvent> pre_frame_ch_;
    TypedEventBus::FastChannel<FrameTickEvent> frame_tick_ch_;
    TypedEventBus::FastChannel<PostFrameEvent> post_frame_ch_;
};

} // namespace ark::runtime
