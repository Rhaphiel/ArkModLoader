#include "host/runtime_host.hpp"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <unordered_set>
#include <utility>

#include "ark/core/aot_static_bridge.hpp"
#include "ark/core/binding_profile.hpp"
#include "ark/core/fs_utf8.hpp"
#include "ark/core/trace_marker.hpp"
#include "audio_service/audio_port.hpp"
#include "host/builtin_mod_bundle.hpp"
#include "game/embedded_profile_source.hpp"
#include "generated/reflection_descriptors.generated.hpp"
#include "game/platform_bindings.hpp"
#include "game/resolved_bindings.hpp"
#include "host/kernel_modules.hpp"
#include "host/reflect_host_port.hpp"
#include "host/registry_port.hpp"
#include "host/runtime_services_port.hpp"
#include "host/script_debug_port.hpp"
#include "host/vfs_cache_port.hpp"
#include "host/wasm_host_imports.hpp"
#include "i18n_theme_service/i18n_theme_service.hpp"
#include "ipc_service/ipc_bridge_service.hpp"
#include "lua_projection/lua_projection.hpp"
#include "mod_discovery/hot_reload_manager.hpp"
#include "platform_bridge/platform_bridge_service.hpp"
#include "safety_service/crash_guard.hpp"
#include "sandbox_service/isolation_port.hpp"
#include "script_host/lua_script_host.hpp"
#include "storage_service/mod_storage_port.hpp"
#include "storage_service/settings_port.hpp"
#include "ui_service/layout_engine.hpp"
#include "ui_service/native_menu_service.hpp"
#include "ui_service/settings_ui_injector.hpp"
#include "ui_service/ui_bridge_port.hpp"
#include "wasm_host/wasm_host_service.hpp"
#include "ui_service/ui_tree_port.hpp"

namespace ark::runtime {

namespace {

void default_ensure_dir(const std::string& path) {
    if (path.empty()) return;
    std::error_code ec;
    std::filesystem::create_directories(path, ec);
}

bool has_safe_mode_vfs_mounts(core::ArkLoader& loader) {
    return loader.vfs().mount_count() > 0;
}

class RuntimeReflectHostPort final : public IReflectHostPort {
public:
    RuntimeReflectHostPort(core::IBinaryImage* image,
                           core::ArkLoader* loader,
                           MainThreadDispatcher* main_thread,
                           ModuleRegistry* modules)
        : image_(image), loader_(loader), main_thread_(main_thread), modules_(modules) {}

    std::shared_ptr<const core::BindingProfile> binding_profile() const override {
        return image_ ? image_->binding_profile() : nullptr;
    }

    const core::RttiResolver* rtti_resolver() const override {
        return loader_ ? &loader_->resolver() : nullptr;
    }

    core::ShadowVTableManager* shadow_vtables() const override {
        return loader_ ? &loader_->hook_registry().shadow_vtables() : nullptr;
    }

    bool is_main_thread() const override {
        return main_thread_ && main_thread_->is_main_thread();
    }

    bool is_safe_mode() const override {
        return !loader_ || loader_->is_safe_mode();
    }

    bool supports_native_game_abi() const override {
        return image_ && image_->supports_native_game_abi();
    }

    std::string identify_rtti_class(const void* obj) const override {
        if (!obj || !modules_) return {};
        const auto* ui = modules_->service<IUiTreePort>();
        return ui ? ui->identify_rtti_class(obj) : std::string{};
    }

    bool track_object_lifetime(void* obj,
                               std::string_view expected_rtti,
                               void*** out_orig_vtable,
                               size_t* out_vtable_slots) override {
        if (!obj || !modules_ || !loader_) return false;
        auto* ui = modules_->service<IUiTreePort>();
        const auto profile = binding_profile();
        if (!ui || !profile) return false;
        const auto* resolved = loader_->resolver().find_class(expected_rtti);
        const auto len_it = profile->class_vtable_lengths.find(std::string(expected_rtti));
        if (!resolved || len_it == profile->class_vtable_lengths.end() ||
            len_it->second != resolved->vfunc_count()) {
            return false;
        }
        if (!ui->track_node_lifetime(obj)) return false;
        if (out_orig_vtable) *out_orig_vtable = reinterpret_cast<void**>(resolved->vtable_vaddr);
        if (out_vtable_slots) *out_vtable_slots = len_it->second;
        return true;
    }

    void track_existing_class_objects() override {
        if (modules_) {
            if (auto* ui = modules_->service<IUiTreePort>()) {
                ui->track_existing_class_nodes();
            }
        }
    }

    void on_mod_unloaded(std::string_view mod_id) override {
        if (loader_ && !mod_id.empty()) {
            (void)loader_->hook_registry().shadow_vtables().unregister_mod(mod_id);
        }
    }

private:
    core::IBinaryImage* image_ = nullptr;
    core::ArkLoader* loader_ = nullptr;
    MainThreadDispatcher* main_thread_ = nullptr;
    ModuleRegistry* modules_ = nullptr;
};

HotReloadConfig hot_reload_paths(const std::string& base, const std::string& mods,
                                 const std::string& profiles, const std::string& private_files) {
    HotReloadConfig cfg;
    cfg.base_files_dir = base;
    cfg.mods_root_dir = mods;
    cfg.profiles_dir = profiles;
    cfg.private_files_dir = private_files;
    cfg.state_file_path = base + "/mods_state.dat";
    return cfg;
}

} // namespace

RuntimeHost::RuntimeHost() = default;

RuntimeHost::~RuntimeHost() {
    shutdown();
}

RuntimeHost* RuntimeHost::active_instance() noexcept {
    return core::ServiceInstanceSlot<RuntimeHost>::get();
}

RuntimeHostSummary RuntimeHost::start(RuntimeHostConfig config) {
    if (started_) return summary();

    core::ScopedTraceSection trace_boot("ark.boot");
    const auto boot_t0 = std::chrono::steady_clock::now();
    auto elapsed_us_since = [](std::chrono::steady_clock::time_point t) -> uint64_t {
        return static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - t).count());
    };

    summary_ = {};
    runtime_ctx_ = {};
    capability_snapshot_->publish({});
    if (!config.image || !config.hook_backend || !config.storage) {
        summary_.error = "RuntimeHostConfig requires non-null image, hook_backend, and storage";
        return summary_;
    }

    const bool defer_phase1 = config.defer_phase1_hooks_to_gl_ready;

    const std::string platform = config.platform.empty() ? "unknown" : std::move(config.platform);
    arch_ = config.arch;
    private_files_dir_ = std::move(config.private_files_dir);
    supports_private_native_dcl_ = config.supports_private_native_dcl;
    const auto ensure_dir = config.ensure_dir ? std::move(config.ensure_dir) : default_ensure_dir;
    auto_provision_builtin_manager_ = config.auto_provision_builtin_manager;
    on_gl_ready_platform_cb_ = std::move(config.on_gl_ready_platform);
    first_party_extensions_ = std::move(config.first_party_extensions);
    open_first_party_extension_cb_ = std::move(config.open_first_party_extension);

    mods_root_ = config.storage->mods_root_dir();
    const std::string cache_dir = config.storage->cache_dir();
    std::string base_files_dir = std::move(config.base_files_dir);
    if (base_files_dir.empty()) {
        base_files_dir = core::path_to_generic_utf8(core::path_from_utf8(mods_root_).parent_path());
    }
    profiles_dir_ = config.profiles_dir.empty()
        ? core::path_to_generic_utf8(core::path_from_utf8(base_files_dir) / "profiles")
        : std::move(config.profiles_dir);
    import_dir_ = base_files_dir + "/import";
    const std::string staging_root = base_files_dir + "/cache/platform_staging";

    // A restore may have stopped between moving an old directory and publishing its replacement.
    const auto restore_paths = hot_reload_paths(base_files_dir, mods_root_, profiles_dir_, private_files_dir_);
    if (!HotReloadManager::recover_interrupted_restore(restore_paths, summary_.error)) {
        return summary_;
    }

    for (const std::string& dir : {
             base_files_dir, profiles_dir_, mods_root_, import_dir_,
             base_files_dir + "/mod_data", base_files_dir + "/logs",
             cache_dir, staging_root, staging_root + "/dropzone",
             base_files_dir + "/ark_asset_store"}) {
        ensure_dir(dir);
    }

    image_raw_ = config.image.get();
    logger_raw_ = config.logger.get();

    // 0. CrashGuard boot sentinel + optional platform crash signal handler
    crash_guard_ = std::make_unique<CrashGuard>(cache_dir, logger_raw_);
    const bool safe_mode = crash_guard_->begin_boot().safe_mode;
    if (config.install_crash_signal_handler) {
        config.install_crash_signal_handler(crash_guard_->crash_marker_path());
    }

    bool inline_hooks_ok = false;
    if (!safe_mode) {
        inline_hooks_ok = config.probe_inline_hooks
            ? config.probe_inline_hooks(*config.hook_backend, logger_raw_)
            : config.hook_backend->supports_strategy(core::HookStrategy::InlineCode);
    }
    if (config.native_bridge && logger_raw_) {
        logger_raw_->log(inline_hooks_ok ? ARK_LOG_INFO : ARK_LOG_WARN, "RuntimeHost",
                         inline_hooks_ok
                             ? "x86_64 native bridge detected: inline ARM64 hook probe PASSED; full native hook suite active"
                             : "x86_64 native bridge detected: inline ARM64 hook probe unavailable; VTable/VFS/UI/Lua active");
    }

    // 1. Initialize core ArkLoader, RTTI index & runtime BindingProfile (via injected IProfileSource)
    const core::IProfileSource* profile_source =
        config.profile_source ? config.profile_source : &bindings::arcaea_embedded_profile_source();
    loader_ = std::make_unique<core::ArkLoader>(
        std::move(config.image), std::move(config.hook_backend),
        std::move(config.logger), std::move(config.storage));
    loader_->set_base_files_dir(base_files_dir);
    loader_->set_inline_hooking_enabled(inline_hooks_ok);
    loader_->set_safe_mode_code_patching_enabled(safe_mode);
    loader_->set_safe_mode(safe_mode);
    loader_->set_profile_source(profile_source);

    core::ProfileLoadResult profile_res;
    bool healthy = false;
    {
        core::ScopedTraceSection trace_early("ark.boot.early_init");
        const auto t_early = std::chrono::steady_clock::now();
        healthy = loader_->early_init(
            {},
            [&](core::IBinaryImage& image, const core::RttiResolver& rtti) {
                profile_res = core::BindingProfileLoader::load_for_image(
                    image, platform, config.arch, profiles_dir_, logger_raw_, &rtti, profile_source,
                    config.bundled_profiles_dir, config.read_bundled_profiles);
                image.set_binding_profile(profile_res.profile);
            },
            bindings::probe_arcaea_core_targets);
        summary_.boot_timings.early_init_us = elapsed_us_since(t_early);
    }
    const auto& diag = loader_->diagnostics();

    load_native_mod_cb_ = {};
    load_private_dcl_mod_cb_ = {};
    query_platform_security_cb_ = std::move(config.query_platform_security);
    if (healthy && config.create_native_plugin_loader) {
        load_native_mod_cb_ = config.create_native_plugin_loader(*loader_);
    }
    if (healthy && config.create_private_dcl_loader) {
        load_private_dcl_mod_cb_ = config.create_private_dcl_loader(*loader_);
    }

    summary_.healthy = healthy;
    summary_.safe_mode = safe_mode;
    summary_.native_bridge = config.native_bridge;
    summary_.inline_hooks_ok = inline_hooks_ok;
    summary_.build_id = diag.build_id;
    summary_.binding_profile_id = profile_res.profile->profile_id;
    summary_.binding_profile_source = profile_res.profile->source;

    main_thread_ = std::make_unique<MainThreadDispatcher>(
        MainThreadDispatcher::kDefaultMaxQueueSize, logger_raw_);
    loader_->mod_bus().set_dispatch_thread_check([this] {
        return main_thread_ && main_thread_->is_main_thread();
    });
    loader_facets_ = std::make_unique<core::LoaderCoreFacets>(*loader_);
    modules_.bind_core_facets(loader_facets_->bundle());

    runtime_ctx_.image = image_raw_;
    runtime_ctx_.bindings = bindings::ResolvedBindings::from_profile(profile_res.profile.get(), diag.build_id);
    runtime_ctx_.logger = logger_raw_;
    runtime_ctx_.main_thread = main_thread_.get();
    runtime_ctx_.events = &modules_.events();
    runtime_ctx_.summary = &summary_;
    runtime_ctx_.rtti_class_count = diag.total_rtti_classes;
    runtime_ctx_.safe_mode = safe_mode;
    runtime_ctx_.enforce_binding_coverage = config.enforce_binding_coverage;
    runtime_ctx_.defer_phase1_hooks_to_gl_ready = defer_phase1;
    runtime_ctx_.inline_hooks_available = inline_hooks_ok;
    runtime_ctx_.native_bridge = config.native_bridge;
    runtime_ctx_.native_plugins_available =
        static_cast<bool>(load_native_mod_cb_) || static_cast<bool>(load_private_dcl_mod_cb_);
    runtime_ctx_.platform = platform;
    runtime_ctx_.build_id = diag.build_id;
    runtime_ctx_.base_files_dir = std::move(base_files_dir);
    runtime_ctx_.cache_dir = cache_dir;
    runtime_ctx_.staging_root = staging_root;
    runtime_ctx_.create_node_ops = std::move(config.create_node_ops);
    runtime_ctx_.http_transport = std::move(config.http_transport);
    runtime_ctx_.platform_adapters = std::move(config.platform_adapters);
    runtime_ctx_.on_director_frame = [this](float dt) { handle_director_frame(dt); };
    runtime_ctx_.on_gl_ready = [this]() { handle_gl_ready(); };

    active_slot_guard_.bind(this);
    export_shadow_vtable_api();
    loader_->set_native_mod_cleanup([this](std::string_view mod_id) {
        if (auto* ui = modules_.service<IUiTreePort>()) ui->unregister_mod(mod_id);
    });

    // 1.5. Bind runtime-side C-ABI scene/frame event projection to TypedEventBus.
    c_abi_events_.bind(modules_.events(), &loader_->scene_handles());
    loader_->set_native_event_bridge(&c_abi_events_);

    // 2. Register & start all kernel + optional extension modules in topological DAG order.
    const bool kernel_ok = config.register_kernel_modules
        ? config.register_kernel_modules(modules_, summary_.error)
        : register_default_kernel_modules(modules_, summary_.error);
    if (!kernel_ok || (config.register_extensions && !config.register_extensions(modules_, summary_.error))) {
        summary_.healthy = false;
        shutdown();
        return summary_;
    }

    const auto mod_summary = modules_.start(runtime_ctx_);
    summary_.modules_initialized = mod_summary.initialized;
    summary_.modules_hooked = mod_summary.hooks_installed;
    summary_.modules_degraded_bindings = mod_summary.skipped_missing_bindings;
    summary_.modules_skipped_safe_mode = mod_summary.skipped_safe_mode;
    summary_.boot_timings.binding_coverage_us = mod_summary.binding_coverage_us;
    summary_.boot_timings.module_init_us = mod_summary.module_init_us;
    summary_.boot_timings.phase0_hooks_us = mod_summary.phase0_hooks_us;
    summary_.boot_timings.phase1_hooks_us = mod_summary.phase1_hooks_us;
    summary_.boot_timings.phase2_hooks_us = mod_summary.phase2_hooks_us;
    summary_.boot_timings.phase0_modules = mod_summary.phase0_modules;
    summary_.boot_timings.phase1_modules = mod_summary.phase1_modules;
    summary_.boot_timings.phase2_modules = mod_summary.phase2_modules;
    summary_.boot_timings.phase0_hooked = mod_summary.phase0_hooked;
    summary_.boot_timings.phase1_hooked = mod_summary.phase1_hooked;
    summary_.boot_timings.phase2_hooked = mod_summary.phase2_hooked;
    summary_.boot_timings.phase1_deferred_to_gl_ready = defer_phase1;
    summary_.boot_timings.phase1_hooks_completed = !modules_.has_pending_deferred_hooks();
    if (!mod_summary.ok) {
        summary_.healthy = false;
        summary_.error = mod_summary.error;
        shutdown();
        return summary_;
    }

    // 3. Wire LuaScriptHost (sharing ModuleRegistry's unified ServiceLocator) & HotReloadManager.
    {
        core::ScopedTraceSection trace_lua("ark.boot.script_host");
        const auto t_lua = std::chrono::steady_clock::now();
        wire_script_and_hot_reload();
        summary_.boot_timings.script_host_us = elapsed_us_since(t_lua);
    }

    // 4. Finalize post-boot module readiness (HostProfile, settings.cfg load, C-ABI ModBus exports, events).
    {
        core::ScopedTraceSection trace_ready("ark.boot.runtime_ready");
        const auto t_ready = std::chrono::steady_clock::now();
        modules_.notify_runtime_ready(runtime_ctx_);
        summary_.boot_timings.runtime_ready_us = elapsed_us_since(t_ready);
    }

    // 4.5. Load bundled first-party standalone C-ABI extensions & sync final CapabilityGraph.
    {
        core::ScopedTraceSection trace_ext("ark.boot.extensions");
        const auto t_ext = std::chrono::steady_clock::now();
        sync_capability_graph_to_host();
        load_first_party_extensions();
        // When a safe-mode-required extension mounts VFS assets in Safe Mode (e.g. --no-assets APK),
        // FMOD still requires loadBGM / preloadSFXInternal VFS redirection to read audio from
        // external storage; disabling those hooks in Safe Mode triggers an FMOD crash boot loop.
        if (safe_mode && loader_ && loader_->hook_backend() && has_safe_mode_vfs_mounts(*loader_)) {
            const bool essential_inline_ok = config.probe_inline_hooks
                ? config.probe_inline_hooks(*loader_->hook_backend(), logger_raw_)
                : loader_->hook_backend()->supports_strategy(core::HookStrategy::InlineCode);
            loader_->set_safe_mode_essential_inline_hooking_enabled(essential_inline_ok);
            if (essential_inline_ok) {
                if (auto* audio = modules_.service<IAudioPort>()) {
                    (void)audio->install_essential_vfs_redirect_hooks(loader_->hook_registry());
                }
            }
        }
        sync_capability_graph_to_host();
        summary_.boot_timings.extensions_us = elapsed_us_since(t_ext);
    }

    // 5. Load built-in + enabled user mods.
    {
        core::ScopedTraceSection trace_mods("ark.boot.initial_mods");
        const auto t_mods = std::chrono::steady_clock::now();
        summary_.reload = hot_reload_->load_initial_mods();
        summary_.boot_timings.initial_mods_us = elapsed_us_since(t_mods);
    }
    pre_frame_ch_ = modules_.events().bind_channel<PreFrameEvent>();
    frame_tick_ch_ = modules_.events().bind_channel<FrameTickEvent>();
    post_frame_ch_ = modules_.events().bind_channel<PostFrameEvent>();

    summary_.boot_timings.total_boot_us = elapsed_us_since(boot_t0);
    started_ = true;
    return summary();
}

RuntimeHostSummary RuntimeHost::summary() const {
    auto result = summary_;
    if (const auto graph = capability_snapshot_->load()) {
        result.capability_graph = *graph;
        for (const auto& module : graph->modules) {
            if (!module.is_active()) result.set_health(module.module_id, false);
        }
    }
    return result;
}

void RuntimeHost::shutdown() {
    active_slot_guard_.reset();

    pre_frame_ch_ = {};
    frame_tick_ch_ = {};
    post_frame_ch_ = {};
    host_subs_.clear();
    if (main_thread_) main_thread_->clear();
    if (auto* ipc = modules_.service<IpcBridgeService>()) ipc->rpc_router().bind_developer_tools({});
    if (auto* rs_port = modules_.service<IRuntimeServicesRegistryPort>()) {
        rs_port->register_manager_ops({});
    }
    if (lua_host_) {
        lua_host_->set_mod_error_callback({});
        lua_host_->set_manager_bindings(nullptr, nullptr);
    }
    modules_.provide_service<HotReloadManager>(nullptr);
    hot_reload_.reset();
    modules_.provide_service<WasmHostService>(nullptr);
    wasm_host_.reset();
    if (loader_) loader_->shutdown_native_mods();
    if (loader_) loader_->set_native_event_bridge(nullptr);
    c_abi_events_.unbind();
    unload_first_party_extensions();
    modules_.shutdown();

    if (loader_) {
        loader_->set_native_lua_bridge(nullptr);
        loader_->set_native_mod_cleanup({});
    }
    lua_host_.reset();
    reflect_port_.reset();
    if (loader_) loader_->shutdown();
    modules_.clear();
    loader_facets_.reset();
    if (image_raw_) image_raw_->set_binding_profile(nullptr);
    runtime_ctx_ = {};
    arch_.clear();
    private_files_dir_.clear();
    supports_private_native_dcl_ = false;
    load_native_mod_cb_ = {};
    load_private_dcl_mod_cb_ = {};
    query_platform_security_cb_ = {};
    started_ = false;
    boot_marked_stable_ = false;
}

bool RuntimeHost::can_modify_virtual_calls() const {
    if (!loader_ || !main_thread_ || !main_thread_->is_main_thread() || loader_->is_safe_mode() ||
        loader_->sandbox_mode() != ARK_SANDBOX_OFFLINE) return false;
    const auto* isolation = modules_.service<ISandboxIsolationPort>();
    if (!isolation) return false;
    const auto status = isolation->runtime_status();
    return status.sandbox_mode == ARK_SANDBOX_OFFLINE && status.http_send_guard_hooked &&
           status.normal_submit_hooked && status.result_builders_hooked != 0;
}

uint64_t RuntimeHost::register_shadow_hook(const ArkModContext* ctx, uint64_t node, const char* class_name,
                                           const char* slot_name, int32_t priority, ArkVCallCallback callback,
                                           void* user_data, bool whole_class, ArkVCallAroundCallback around) {
    if (!class_name || !slot_name || (!callback && !around) || !can_modify_virtual_calls()) return 0;
    const auto owner = loader_->contexts().resolve(ctx);
    if (!owner || !(owner->capabilities & ARK_CAP_NATIVE_HOOK)) return 0;
    const auto profile = image_raw_->binding_profile();
    auto* ui = modules_.service<IUiTreePort>();
    auto* bridge = modules_.service<IUiBridgePort>();
    if (!profile || !ui || !bridge || !image_raw_->supports_native_game_abi()) return 0;

    namespace metadata = bindings::reflection;
    const auto cls = std::find_if(metadata::kClasses.begin(), metadata::kClasses.end(),
                                  [&](const auto& entry) { return entry.name == class_name ||
                                                                 entry.rtti == class_name; });
    if (cls == metadata::kClasses.end()) return 0;
    const auto member = std::find_if(cls->slots.begin(), cls->slots.end(),
                                     [&](const auto& entry) { return entry.name == slot_name; });
    if (member == cls->slots.end()) return 0;
    auto* raw = bridge->raw_node_of(node);
    const auto* resolved = loader_->resolver().find_class(cls->rtti);
    if (!raw || !resolved || ui->identify_rtti_class(raw) != cls->rtti) return 0;
    const auto length = profile->class_vtable_lengths.find(std::string(cls->rtti));
    const auto slot = profile->vtable_slots.find(std::string(member->profile_key));
    if (length == profile->class_vtable_lengths.end() || slot == profile->vtable_slots.end() ||
        length->second != resolved->vfunc_count() || slot->second >= length->second) return 0;

    const auto sig = member->vcall_signature;
    if (!ui->track_node_lifetime(raw)) return 0;
    auto& shadow = loader_->hook_registry().shadow_vtables();
    auto handler = [this, callback, user_data](ArkVCallFrame& frame) {
        if (!can_modify_virtual_calls()) return ARK_EVENT_PROPAGATE;
        modules_.service<ISandboxIsolationPort>()->mark_session_modified("shadow_vtable");
        return callback(&frame, user_data);
    };
    const core::ShadowVTableManager::Target target{
        reinterpret_cast<void**>(resolved->vtable_vaddr), length->second, true, resolved->vtable_prefix_slots};
    uint64_t handle;
    if (around) {
        auto wrapper = [this, around, user_data](ArkVCallFrame& frame, ArkVCallProceedFn proceed, void* context) {
            if (can_modify_virtual_calls()) {
                modules_.service<ISandboxIsolationPort>()->mark_session_modified("shadow_vtable");
                around(&frame, proceed, context, user_data);
            } else {
                proceed(&frame, context);
            }
        };
        handle = whole_class
            ? shadow.hook_class_vslot_around(owner->mod_id, target, slot->second, sig, priority, std::move(wrapper))
            : shadow.hook_instance_vslot_around(owner->mod_id, raw, slot->second, sig, priority, std::move(wrapper));
    } else {
        handle = whole_class
            ? shadow.hook_class_vslot(owner->mod_id, target, slot->second, sig, priority, std::move(handler))
            : shadow.hook_instance_vslot(owner->mod_id, raw, slot->second, sig, priority, std::move(handler));
    }
    if (handle) {
        if (whole_class) ui->track_existing_class_nodes();
        modules_.service<ISandboxIsolationPort>()->mark_session_modified("shadow_vtable");
    }
    return handle;
}

void RuntimeHost::export_shadow_vtable_api() {
    static const ArkShadowVTableAPI api{
        .api_version = ARK_SHADOW_VTABLE_API_VERSION,
        .struct_size = sizeof(ArkShadowVTableAPI),
        .hook_instance_vslot = [](const ArkModContext* ctx, uint64_t node, const char* cls,
                                  const char* slot, int32_t priority, ArkVCallCallback callback, void* user) {
            auto* host = active_instance();
            return host ? host->register_shadow_hook(ctx, node, cls, slot, priority, callback, user, false) : 0u;
        },
        .hook_class_vslot = [](const ArkModContext* ctx, uint64_t node, const char* cls,
                               const char* slot, int32_t priority, ArkVCallCallback callback, void* user) {
            auto* host = active_instance();
            return host ? host->register_shadow_hook(ctx, node, cls, slot, priority, callback, user, true) : 0u;
        },
        .unhook = [](const ArkModContext* ctx, uint64_t id) {
            auto* host = active_instance();
            if (!host || !host->main_thread_ || !host->main_thread_->is_main_thread()) return false;
            auto owner = host->loader_->contexts().resolve(ctx);
            return owner && host->loader_->hook_registry().shadow_vtables().unhook(id, owner->mod_id);
        },
        .canonical_vtable_of = [](const void* instance) -> uintptr_t {
            if (!instance) return 0u;
            return reinterpret_cast<uintptr_t>(core::ShadowVTableManager::canonical_vtable(instance));
        },
        .hook_instance_vslot_around = [](const ArkModContext* ctx, uint64_t node, const char* cls,
                                         const char* slot, int32_t priority, ArkVCallAroundCallback callback, void* user) {
            auto* host = active_instance();
            return host ? host->register_shadow_hook(ctx, node, cls, slot, priority, nullptr, user, false, callback) : 0u;
        },
        .hook_class_vslot_around = [](const ArkModContext* ctx, uint64_t node, const char* cls,
                                      const char* slot, int32_t priority, ArkVCallAroundCallback callback, void* user) {
            auto* host = active_instance();
            return host ? host->register_shadow_hook(ctx, node, cls, slot, priority, nullptr, user, true, callback) : 0u;
        },
    };
    (void)loader_->mod_bus().export_native_api("ark", "shadow_vtable", api.api_version, &api, api.struct_size);
}

void RuntimeHost::handle_director_frame(float dt) {
    core::ScopedTraceSection trace_frame("ark.frame");
    if (main_thread_) main_thread_->bind_current_thread_as_main();
    pre_frame_ch_.publish(PreFrameEvent{dt});
    if (main_thread_) {
        core::ScopedTraceSection trace_drain("ark.frame.drain");
        main_thread_->drain();
    }
    frame_tick_ch_.publish(FrameTickEvent{dt});
    post_frame_ch_.publish(PostFrameEvent{dt});
    core::ShadowVTableManager::advance_frame();
}

void RuntimeHost::notify_gl_ready() {
    handle_gl_ready();
}

void RuntimeHost::handle_gl_ready() {
    const auto t0 = std::chrono::steady_clock::now();
    const bool had_deferred = modules_.has_pending_deferred_hooks();
    if (on_gl_ready_platform_cb_) on_gl_ready_platform_cb_();
    if (loader_) loader_->on_gl_ready();
    modules_.notify_gl_ready(runtime_ctx_);
    if (had_deferred) {
        sync_capability_graph_to_host();
    }
    if (lua_host_) lua_host_->dispatch_gl_ready();
    summary_.boot_timings.gl_ready_us = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - t0).count());
}

void RuntimeHost::wire_script_and_hot_reload() {
    initialize_script_host();
    bind_platform_ui();
    initialize_mod_manager();
    bind_developer_tools();
    register_manager_operations();
    bind_runtime_events();
}

void RuntimeHost::initialize_script_host() {
    ScriptHostConfig cfg;
    cfg.mod_bus = &loader_->mod_bus();
    cfg.logger = logger_raw_;
    cfg.services = &modules_.services();
    cfg.sandbox_mode = ARK_SANDBOX_STANDARD;
    cfg.build_id = loader_->diagnostics().build_id;
    cfg.loader_version = ARK_LOADER_VERSION;
    lua_host_ = std::make_unique<LuaScriptHost>(std::move(cfg));
    reflect_port_ = std::make_unique<RuntimeReflectHostPort>(
        image_raw_, loader_.get(), main_thread_.get(), &modules_);
    modules_.provide_port<IReflectHostPort>(reflect_port_.get());
    modules_.provide_service(lua_host_.get());
    modules_.provide_port<IScriptDebugPort>(lua_host_.get());
    if (loader_) {
        loader_->set_native_lua_bridge(lua_host_.get());
    }

    register_kernel_lua_projections(modules_, *lua_host_);
    modules_.register_lua_bindings(*lua_host_);
}

void RuntimeHost::bind_platform_ui() {
    if (auto* pb = modules_.service<PlatformBridgeService>()) {
        if (auto* ui_bridge = modules_.service<IUiBridgePort>()) {
            pb->set_visible_size_provider([ui_bridge]() -> std::pair<float, float> {
                const auto sz = ui_bridge->get_visible_size();
                return {sz.x, sz.y};
            });
        }
        if (auto* layout = modules_.service<LayoutEngine>()) {
            layout->set_safe_area_provider([pb]() -> LayoutSafeAreaInsets {
                const auto ins = pb->get_safe_area_insets();
                return LayoutSafeAreaInsets{ins.top, ins.bottom, ins.left, ins.right};
            });
        }
        if (auto* inj = modules_.service<SettingsUiInjector>()) {
            if (!inj->has_text_input_handler()) {
                inj->set_text_input_handler([pb](const std::string& title, const std::string& hint,
                                                 const std::string& current,
                                                 std::function<void(bool, const std::string&)> done) {
                    (void)pb->show_text_input("__ark.settings_ui", title, hint, current, "OK", "Cancel",
                        [cb = std::move(done)](uint64_t, bool accepted, const std::string& text) {
                            if (cb) cb(accepted, text);
                        });
                });
            }
            if (!inj->has_file_pick_handler()) {
                inj->set_file_pick_handler([pb](const std::string& mime,
                                                std::function<void(bool, const std::string&)> done) {
                    (void)pb->pick_file("__ark.settings_ui", mime.empty() ? std::string("*/*") : mime,
                        [cb = std::move(done)](uint64_t, bool ok, const std::string& staged_path, const std::string&) {
                            if (cb) cb(ok, staged_path);
                        });
                });
            }
        }
    }
    if (auto* inj = modules_.service<SettingsUiInjector>()) {
        if (auto* i18n = modules_.service<I18nThemeService>()) {
            inj->set_locale_provider([i18n]() -> std::string { return i18n->locale(); });
        }
    }
    if (auto* nm = modules_.service<NativeMenuService>()) {
        if (auto* ui_tree = modules_.service<IUiTreePort>()) {
            nm->set_node_id_tagger([ui_tree](void* raw, void* scene, std::string_view id) {
                (void)ui_tree->set_node_id_raw(raw, scene, id);
            });
        }
    }
}

void RuntimeHost::initialize_mod_manager() {
    auto hrc = hot_reload_paths(runtime_ctx_.base_files_dir, mods_root_, profiles_dir_, private_files_dir_);
    hrc.platform = runtime_ctx_.platform;
    hrc.native_abi = arch_;
    hrc.supports_private_native_dcl = supports_private_native_dcl_;
    hrc.import_dir = import_dir_;
    if (auto_provision_builtin_manager_) {
        const auto cache = core::path_from_utf8(private_files_dir_.empty() ? runtime_ctx_.base_files_dir : private_files_dir_) /
                           "cache" / "builtin_mods";
        const auto manager_root = cache / "ark.mod_manager";
        std::string manifest_json;
        if (read_builtin_mod_file("ark.mod_manager/mod.json", manifest_json)) {
            if (auto manager = ModScanner::parse_manifest_json(manifest_json, core::path_to_generic_utf8(manager_root), nullptr)) {
                if (!extract_builtin_mods(core::path_to_generic_utf8(cache), true, true)) manager->manifest.asset_root.clear();
                hrc.embedded_manager = std::move(manager->manifest);
            }
        }
        lua_host_->set_embedded_manager_reader(&read_builtin_mod_file);
        hrc.load_embedded_manager = [this](int32_t priority, std::string& error) {
            std::string script;
            if (!read_builtin_mod_file("ark.mod_manager/main.lua", script)) {
                error = "Embedded Mod Manager entry unavailable";
                return false;
            }
            return lua_host_->execute_script("ark.mod_manager", priority, script, &error);
        };
    }
    if (load_native_mod_cb_) {
        hrc.load_native_mod = load_native_mod_cb_;
    }
    if (load_private_dcl_mod_cb_) {
        hrc.load_private_dcl_native_mod = load_private_dcl_mod_cb_;
    }
    hrc.query_platform_security = [this,
                                   plat = runtime_ctx_.platform,
                                   arch = arch_,
                                   dcl_avail = supports_private_native_dcl_]() {
        PlatformSecurityStatus st{};
        if (query_platform_security_cb_) {
            st = query_platform_security_cb_();
        }
        if (st.platform.empty() || st.platform == "unknown") st.platform = plat;
        if (st.native_abi.empty()) st.native_abi = arch;
        if (dcl_avail) st.private_dcl_available = true;
        const auto* bridge = image_raw_ ? image_raw_->aot_bridge() : nullptr;
        st.aot_static_bridge = bridge && bridge->valid();
        return st;
    };
    if (loader_) {
        hrc.shutdown_native_mod = [this](std::string_view mod_id) {
            return loader_ && loader_->shutdown_native_mod(mod_id);
        };
    }
    hrc.query_host_dependencies = [this]() -> std::vector<core::ProvidedDependency> {
        std::vector<core::ProvidedDependency> out;
        std::unordered_set<std::string> seen;
        const auto& graph = modules_.capability_graph();
        for (const auto& mf : first_party_extensions_) {
            if (mf.id.empty() || !seen.insert(mf.id).second) continue;
            core::ProvidedDependency dep{};
            dep.id = mf.id;
            dep.version = mf.version;
            if (const auto* node = graph.find_module(mf.id)) {
                dep.active = node->is_active();
                dep.unavailable_reason = node->reason;
                if (!dep.active && dep.unavailable_reason.empty()) {
                    dep.unavailable_reason = std::string(module_activation_state_name(node->state));
                }
            } else {
                dep.active = false;
                dep.unavailable_reason = "First-party extension not loaded";
            }
            out.push_back(std::move(dep));
        }
        for (const auto& node : graph.modules) {
            if (node.module_id.empty() || !seen.insert(node.module_id).second) continue;
            core::ProvidedDependency dep{};
            dep.id = node.module_id;
            dep.version = core::ModManifest::current_loader_api_version();
            dep.active = node.is_active();
            dep.unavailable_reason = node.reason;
            if (!dep.active && dep.unavailable_reason.empty()) {
                dep.unavailable_reason = std::string(module_activation_state_name(node.state));
            }
            out.push_back(std::move(dep));
        }
        return out;
    };
    if (auto* vfs_cache = modules_.service<IVfsCachePort>()) {
        hrc.purge_vfs_cache = [vfs_cache]() { vfs_cache->purge_cache(); };
    }
    if (auto* ui_bridge = modules_.service<IUiBridgePort>()) {
        hrc.on_mod_assets_mounted = [ui_bridge](std::string_view mod_id, std::string_view asset_root) {
            (void)ui_bridge->register_mod_spritesheets(mod_id, asset_root);
        };
    }
    hrc.on_mod_discovered = [this](const core::ModManifest& manifest) {
        if (auto* settings = modules_.service<ISettingsPort>()) {
            (void)settings->sync_declarative_mod_settings(manifest);
        }
    };
    hrc.on_mod_deleted = [this](std::string_view mod_id) {
        if (auto* settings = modules_.service<ISettingsPort>()) {
            settings->clear_declarative_mod_settings(mod_id);
        }
    };
    hrc.on_backup_prepare = [this]() -> bool {
        bool ok = true;
        if (auto* settings = modules_.service<ISettingsPort>()) {
            ok = settings->save_persisted() && ok;
        }
        if (auto* mod_storage = modules_.service<IModStoragePort>()) {
            ok = mod_storage->save_all() && ok;
        }
        return ok;
    };
    hrc.set_backup_writes_paused = [this](bool paused) {
        if (auto* settings = modules_.service<ISettingsPort>()) {
            settings->set_writes_paused(paused);
        }
        if (auto* mod_storage = modules_.service<IModStoragePort>()) {
            mod_storage->set_writes_paused(paused);
        }
    };
    hrc.on_backup_restored = [this]() {
        if (auto* settings = modules_.service<ISettingsPort>()) {
            (void)settings->reload_from_disk();
        }
        if (auto* mod_storage = modules_.service<IModStoragePort>()) {
            mod_storage->invalidate_cache();
        }
    };
    hrc.on_capability_graph_changed = [this]() { sync_capability_graph_to_host(); };
    hrc.binding_diagnostics = [this]() {
        using core::json::JsonObject;
        using core::json::JsonVal;
        const auto profile = image_raw_ ? image_raw_->binding_profile() : nullptr;
        const auto* bridge = image_raw_ ? image_raw_->aot_bridge() : nullptr;
        const bool bound = bridge && bridge->valid();
        size_t required = 0;
        size_t covered = 0;
        size_t disabled = 0;
        if (profile) {
            for (const auto& [_, symbol] : profile->symbols) disabled += symbol.disabled;
            for (const auto& [key, kind] : profile->aot_bridge_requirements) {
                if (kind != "inline") continue;
                ++required;
                const auto* symbol = profile->find_symbol(key);
                if (bound && symbol && !symbol->disabled &&
                    bridge->covers_inline(image_raw_->base_address() + symbol->rva)) ++covered;
            }
        }
        const auto source = profile ? std::string_view(profile->source) : std::string_view{};
        const bool known_source = source == "embedded" || source == "external" || source == "bundled" ||
                                  source == "relocated" || source == "unmatched";
        return JsonObject{
            {"aot_bridge", JsonVal{JsonObject{
                {"bound", JsonVal{bound}},
                {"abi_version", JsonVal{static_cast<double>(bound ? bridge->version() : 0)}},
                {"inline_required", JsonVal{static_cast<double>(required)}},
                {"inline_covered", JsonVal{static_cast<double>(covered)}},
                {"inline_hit_rate", required ? JsonVal{static_cast<double>(covered) / required} : JsonVal{nullptr}},
                {"gate_slots", JsonVal{static_cast<double>(bound ? bridge->gate_count() : 0)}},
                {"immediate_slots", JsonVal{static_cast<double>(bound ? bridge->imm_count() : 0)}},
            }}},
            {"arkbind_profile", JsonVal{JsonObject{
                {"source", JsonVal{std::string(known_source ? source : "unavailable")}},
                {"schema_version", JsonVal{static_cast<double>(profile ? profile->schema_version : 0)}},
                {"build_id_matches", JsonVal{profile && source != "unmatched" &&
                    !profile->build_id.empty() && profile->build_id == image_raw_->build_id()}},
                {"symbol_count", JsonVal{static_cast<double>(profile ? profile->symbols.size() : 0)}},
                {"disabled_symbol_count", JsonVal{static_cast<double>(disabled)}},
            }}},
        };
    };
    hrc.vfs = &loader_->vfs();
    hrc.module_registry = &modules_;
    hrc.published_capabilities = capability_snapshot_.get();
    hrc.registry_port = modules_.service<IRegistryPort>();
    hrc.main_thread = main_thread_.get();
    hrc.script_engine = lua_host_.get();
    wasm_host_ = std::make_unique<WasmHostService>(WasmHostService::kDefaultFuel, make_wasm_imports());
    modules_.provide_service(wasm_host_.get());
    hrc.wasm_host = wasm_host_.get();
    hrc.crash_guard = crash_guard_.get();
    hrc.logger = logger_raw_;
    hot_reload_ = std::make_unique<HotReloadManager>(std::move(hrc));
    modules_.provide_service(hot_reload_.get());
}

void RuntimeHost::bind_developer_tools() {
    if (auto* ipc = modules_.service<IpcBridgeService>()) {
        ipc->rpc_router().bind_developer_tools([this, ipc, outline = std::make_shared<ArkNodeHandle>(0)](
            std::string_view method, std::string_view mod_id, const core::json::JsonVal& params) {
            using Router = IpcJsonRpcRouter;
            using core::json::JsonArray;
            using core::json::JsonObject;
            using core::json::JsonVal;
            const auto fail = [](std::string message, int code = Router::kErrInvalidParams) {
                return Router::RpcCallResult{false, JsonVal{nullptr}, code, std::move(message)};
            };
            const auto ok = [](JsonVal result) { return Router::RpcCallResult{true, std::move(result), 0, {}}; };
            if (!main_thread_->is_main_thread()) return fail("GL thread unavailable", Router::kErrInternalError);
            if (method == "dev.sync") {
                if (ipc->owner_mod_id() == mod_id) {
                    return fail("Start IPC from the protected Mod Manager before syncing its target");
                }
                const auto* value = params.find("changes");
                const auto* changes = value ? value->as_arr() : nullptr;
                if (!changes) return fail("Expected a changes array");
                const auto result = hot_reload_->sync_dev_files(mod_id, *changes);
                if (!result.files_committed) return fail(result.error);
                JsonArray reloaded;
                for (const auto& id : result.reloaded_ids) reloaded.emplace_back(JsonVal{id});
                return ok(JsonVal{JsonObject{{"reloaded", JsonVal{std::move(reloaded)}},
                    {"reload_error", JsonVal{result.ok ? std::string{} : result.error}}}});
            }
            if (method == "events.trace_snapshot") {
                const auto* value = params.find("topic");
                JsonArray listeners;
                for (const auto& listener : loader_->mod_bus().event_listeners(mod_id, value ? value->as_str() : "")) {
                    listeners.emplace_back(JsonVal{JsonObject{
                        {"handle", JsonVal{std::to_string(listener.handle)}}, {"topic", JsonVal{listener.topic}},
                        {"priority", JsonVal{static_cast<double>(listener.priority)}},
                        {"topic_prefix", JsonVal{listener.topic_prefix}},
                    }});
                }
                return ok(JsonVal{JsonObject{{"listeners", JsonVal{std::move(listeners)}}}});
            }
            auto* tree = modules_.service<IUiTreePort>();
            auto* ui = modules_.service<IUiBridgePort>();
            if (!tree || !ui) return fail("UI inspector unavailable", Router::kErrInternalError);
            auto root = ui->active_scene_root_handle();
            if (!root) root = tree->get_running_scene_handle();
            if (!root || !ui->is_valid(root)) return fail("No active scene", Router::kErrInternalError);
            const auto bounds_json = [](const NodeBounds& bounds) {
                return JsonVal{JsonObject{{"cx", JsonVal{static_cast<double>(bounds.cx)}},
                    {"cy", JsonVal{static_cast<double>(bounds.cy)}}, {"width", JsonVal{static_cast<double>(bounds.width)}},
                    {"height", JsonVal{static_cast<double>(bounds.height)}}}};
            };
            if (method == "ui.dump_tree") {
                const auto* value = params.find("depth");
                const auto depth = value ? std::clamp(value->as_int(8), int64_t{0}, int64_t{24}) : 8;
                JsonArray nodes;
                for (const auto& node : tree->dump_tree(root, static_cast<int>(depth))) {
                    if (node.handle == *outline) continue;
                    JsonObject item{{"handle", JsonVal{std::to_string(node.handle)}},
                        {"depth", JsonVal{static_cast<double>(node.depth)}}, {"name", JsonVal{node.name.substr(0, 128)}},
                        {"node_id", JsonVal{node.node_id.substr(0, 128)}}, {"rtti", JsonVal{node.rtti_class}},
                        {"visible", JsonVal{node.visible}}};
                    if (const auto bounds = ui->get_design_bounds(node.handle)) item.emplace_back("bounds", bounds_json(*bounds));
                    nodes.emplace_back(JsonVal{std::move(item)});
                }
                return ok(JsonVal{JsonObject{{"nodes", JsonVal{std::move(nodes)}}}});
            }
            if (method == "ui.hit_test") {
                const auto* x = params.find("x");
                const auto* y = params.find("y");
                if (!x || !y || !x->is_num() || !y->is_num() ||
                    std::abs(x->as_num()) > 1e6 || std::abs(y->as_num()) > 1e6) return fail("Expected design coordinates x and y");
                const auto hit = tree->hit_test_node(static_cast<float>(x->as_num()), static_cast<float>(y->as_num()), root);
                if (!hit) return ok(JsonVal{nullptr});
                return ok(JsonVal{JsonObject{{"handle", JsonVal{std::to_string(hit->handle)}},
                    {"name", JsonVal{hit->name}}, {"node_id", JsonVal{hit->node_id}}, {"rtti", JsonVal{hit->rtti_class}},
                    {"bounds", bounds_json({hit->cx, hit->cy, hit->width, hit->height})}}});
            }
            if (*outline && ui->is_valid(*outline)) (void)ui->remove_node(*outline);
            *outline = 0;
            const auto* id = params.find("node_id");
            const auto* handle = params.find("handle");
            if (!id && !handle) return ok(JsonVal{true});
            ArkNodeHandle selected = id ? tree->get_by_id(id->as_str(), root) : kInvalidNodeHandle;
            if (handle && handle->is_str()) {
                const auto text = handle->as_str();
                const auto parsed = std::from_chars(text.data(), text.data() + text.size(), selected);
                if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size()) return fail("Invalid node handle");
            }
            if (!selected || !ui->is_valid(selected) || ui->owner_scene_of(selected) != ui->owner_scene_of(root)) {
                return fail("Node is absent from the active scene");
            }
            const auto bounds = ui->get_design_bounds(selected);
            if (!bounds || bounds->width <= 0 || bounds->height <= 0) return fail("Node has no design bounds");
            *outline = tree->draw_inspector_highlight(root, *bounds);
            if (!*outline) return fail("Could not draw highlight", Router::kErrInternalError);
            return ok(bounds_json(*bounds));
        });
    }
}

void RuntimeHost::register_manager_operations() {
    if (auto* rs_port = modules_.service<IRuntimeServicesRegistryPort>()) {
        RuntimeServicesManagerOps mops{};
        mops.ctx = this;
        mops.get_crash_status = [](void* ctx, ArkCrashStatusSnapshot* out) -> bool {
            if (!ctx || !out) return false;
            auto* self = static_cast<RuntimeHost*>(ctx);
            std::memset(out, 0, sizeof(*out));
            out->struct_size = sizeof(*out);
            const auto st = self->crash_guard_ ? self->crash_guard_->status() : decltype(self->crash_guard_->status()){};
            const size_t q_count = self->crash_guard_ ? self->crash_guard_->quarantined_mods().size() : 0u;
            out->consecutive_crashes = static_cast<int32_t>(st.consecutive_crashes);
            out->last_crash_signal = static_cast<int32_t>(st.last_crash_signal);
            out->quarantined_count = static_cast<uint32_t>(q_count);
            out->safe_mode = st.safe_mode ? 1u : 0u;
            out->safe_mode_exit_scheduled = st.safe_mode_exit_scheduled ? 1u : 0u;
            out->targeted_quarantine_applied = st.targeted_quarantine_applied ? 1u : 0u;
            auto cp = [](char* dst, size_t cap, const std::string& src) {
                if (!dst || cap == 0) return;
                const size_t n = std::min(src.size(), cap - 1);
                if (n > 0) std::memcpy(dst, src.data(), n);
                dst[n] = '\0';
            };
            cp(out->last_culprit_mod, sizeof(out->last_culprit_mod), st.last_culprit_mod);
            cp(out->last_crash_phase, sizeof(out->last_crash_phase), st.last_crash_phase);
            cp(out->safe_mode_reason, sizeof(out->safe_mode_reason), st.safe_mode_reason);
            return true;
        };
        mops.install_profile_package = [](void* ctx, const char* amod_path, char* out_err, size_t out_err_cap) -> bool {
            auto* self = static_cast<RuntimeHost*>(ctx);
            if (!self || !self->hot_reload_ || !amod_path || !amod_path[0]) {
                if (out_err && out_err_cap > 0) std::snprintf(out_err, out_err_cap, "Invalid profile package path");
                return false;
            }
            const auto res = self->hot_reload_->install_profile_package(amod_path);
            if (!res.ok && out_err && out_err_cap > 0) {
                const size_t n = std::min(res.error.size(), out_err_cap - 1);
                if (n > 0) std::memcpy(out_err, res.error.data(), n);
                out_err[n] = '\0';
            }
            return res.ok;
        };
        mops.import_mod_archive = [](void* ctx, const char* archive_path, const char* display_name,
                                     uint32_t* out_imported_count, char* out_err, size_t out_err_cap) -> bool {
            auto* self = static_cast<RuntimeHost*>(ctx);
            if (!self || !self->hot_reload_ || !archive_path || !archive_path[0]) {
                if (out_err && out_err_cap > 0) std::snprintf(out_err, out_err_cap, "Invalid archive path");
                return false;
            }
            const auto res = self->hot_reload_->import_mod_archive(
                archive_path, display_name ? std::string_view(display_name) : std::string_view{});
            if (out_imported_count) *out_imported_count = static_cast<uint32_t>(res.imported_count);
            if (res.imported_count == 0 && out_err && out_err_cap > 0) {
                const size_t n = std::min(res.error.size(), out_err_cap - 1);
                if (n > 0) std::memcpy(out_err, res.error.data(), n);
                out_err[n] = '\0';
            }
            return res.imported_count > 0;
        };
        mops.reload_all = [](void* ctx) -> bool {
            auto* self = static_cast<RuntimeHost*>(ctx);
            if (!self || !self->hot_reload_) return false;
            const auto result = self->hot_reload_->reload_all_mods();
            if (result.busy || result.safe_mode || result.requires_restart || result.quarantined) return false;
            for (const auto& mod : self->hot_reload_->list_mods()) {
                if (mod.enabled && (!mod.loaded || mod.requires_restart)) return false;
            }
            return true;
        };
        rs_port->register_manager_ops(mops);
    }

    runtime_ctx_.effective_sandbox_mode = [this]() -> ArkSandboxMode {
        return hot_reload_ ? hot_reload_->effective_sandbox_mode() : ARK_SANDBOX_STANDARD;
    };

    lua_host_->set_manager_bindings(hot_reload_.get(), crash_guard_.get());
}

void RuntimeHost::bind_runtime_events() {
    // Project TypedEventBus lifecycle, domain & frame events onto LuaScriptHost and ArkLoader.
    host_subs_.clear();
    bind_kernel_lua_event_projections(modules_.events(), *lua_host_, host_subs_);
    host_subs_.subscribe_raw<FrameTickEvent>(
        modules_.events(),
        [](void* ctx, const FrameTickEvent& ev) {
            auto* self = static_cast<RuntimeHost*>(ctx);
            if (!self) return;
            if (self->lua_host_) self->lua_host_->dispatch_frame(ev.dt);
            if (self->wasm_host_ && std::isfinite(ev.dt) && ev.dt >= 0.0f) {
                const auto delta_us = static_cast<uint32_t>(std::min(ev.dt, 1.0f) * 1'000'000.0f);
                self->wasm_host_->dispatch_frame(delta_us);
            }
        },
        this,
        event_priority::kFrameLuaProjection);
    host_subs_.subscribe<SceneInitEvent>(
        modules_.events(),
        [this](const SceneInitEvent& ev) {
            if (lua_host_) {
                const auto* ui = modules_.service<IUiTreePort>();
                lua_host_->dispatch_scene_init(ev.scene.name, ev.scene.root,
                                             ui ? ui->get_node_id(ev.scene.root) : std::string{});
            }
        },
        event_priority::kSceneInitLuaProjection);
    host_subs_.subscribe<PostSceneEnterEvent>(
        modules_.events(),
        [this](const PostSceneEnterEvent& ev) {
            if (lua_host_) {
                const auto* ui = modules_.service<IUiTreePort>();
                lua_host_->dispatch_scene_enter(ev.scene.name, ev.scene.root,
                                             ui ? ui->get_node_id(ev.scene.root) : std::string{});
            }
            if (crash_guard_ && !boot_marked_stable_ && !crash_guard_->in_safe_mode() &&
                (ev.scene.name == "MainMenuScene" || ev.scene.name == "SongSelectScene")) {
                boot_marked_stable_ = true;
                crash_guard_->mark_boot_stable();
            }
        },
        event_priority::kPostSceneEnterLuaProjection);
    host_subs_.subscribe<SceneExitPreEvent>(
        modules_.events(),
        [this](const SceneExitPreEvent& ev) {
            if (lua_host_) {
                const auto* ui = modules_.service<IUiTreePort>();
                lua_host_->dispatch_scene_exit(ev.scene.name, ev.scene.root,
                                             ui ? ui->get_node_id(ev.scene.root) : std::string{});
            }
        },
        event_priority::kSceneExitPreLuaProjection);
    host_subs_.subscribe<SandboxChangedEvent>(
        modules_.events(),
        [this](const SandboxChangedEvent& ev) {
            if (lua_host_) lua_host_->set_sandbox_mode(ev.mode);
            if (loader_) loader_->set_sandbox_mode(ev.mode);
        },
        event_priority::kSandboxHostPropagation);
    host_subs_.subscribe<ServerEnvironmentChangedEvent>(
        modules_.events(),
        [this](const ServerEnvironmentChangedEvent& ev) {
            if (hot_reload_) {
                hot_reload_->set_server_environment(ev.is_official, ev.network_mode, ev.connected_url);
            }
        });
    host_subs_.subscribe<ModHighRiskEditEvent>(
        modules_.events(),
        [this](const ModHighRiskEditEvent& ev) {
            if (hot_reload_) {
                hot_reload_->report_mod_high_risk_edit(ev.mod_id, ev.reason);
            }
        });

    hot_reload_->set_sandbox_changed_callback([this](ArkSandboxMode mode) {
        modules_.notify_sandbox_changed(mode);
    });

    lua_host_->set_mod_error_callback([this](std::string_view mod_id, std::string_view err, bool fatal) {
        if (!crash_guard_ || !hot_reload_) return;
        if (crash_guard_->record_mod_error(mod_id, err, fatal)) {
            hot_reload_->rollback_and_quarantine(mod_id, err);
        }
    });
}

WasmImportBindings RuntimeHost::make_wasm_imports() {
    WasmImportBindings imports;
    imports.handle = make_wasm_domain_handler({
        modules_.service<core::VirtualFileSystem>(),
        modules_.service<CocosBridge>(),
        modules_.service<IUiTreePort>(),
        modules_.service<LayoutEngine>(),
        modules_.service<IAudioPort>(),
        modules_.service<IModStoragePort>(),
    });
    imports.on_main_thread = [this] { return main_thread_ && main_thread_->is_main_thread(); };
    imports.allow_offline = [this](std::string_view owner) {
        auto* isolation = modules_.service<ISandboxIsolationPort>();
        return isolation && isolation->enforce_offline_reflect_guard(
            owner, "wasm.reflect", image_raw_ && image_raw_->supports_native_game_abi());
    };
    imports.on_trap = [this](std::string_view owner, std::string_view message) {
        if (!main_thread_) return;
        (void)main_thread_->post([this, id = std::string(owner), error = std::string(message)] {
            if (crash_guard_ && hot_reload_ && crash_guard_->record_mod_error(id, error, false)) {
                hot_reload_->rollback_and_quarantine(id, error);
            }
        }, owner);
    };
    return imports;
}

EscapeHatchResult RuntimeHost::execute_escape_hatch_action(EscapeHatchAction action,
                                                           std::string_view export_dest_path) {
    EscapeHatchResult res;
    switch (action) {
        case EscapeHatchAction::SafeModeRestart: {
            if (!crash_guard_) {
                res.detail = "CrashGuard is not initialized";
                return res;
            }
            res.ok = crash_guard_->schedule_one_shot_safe_mode("User triggered startup Escape Hatch");
            res.requires_restart = res.ok;
            res.detail = res.ok ? "One-shot Safe Mode scheduled for next launch"
                                : "Failed to persist one-shot Safe Mode flag";
            if (logger_raw_) {
                logger_raw_->log(res.ok ? ARK_LOG_WARN : ARK_LOG_ERROR, "EscapeHatch", res.detail);
            }
            return res;
        }
        case EscapeHatchAction::DisableRecentModAndRestart: {
            if (hot_reload_) {
                std::string disabled_id;
                std::string err;
                if (hot_reload_->disable_most_recent_mod(&disabled_id, &err)) {
                    res.ok = true;
                    res.requires_restart = true;
                    res.detail = "Disabled most recently modified mod: " + disabled_id;
                    if (logger_raw_) {
                        logger_raw_->log(ARK_LOG_WARN, "EscapeHatch", res.detail);
                    }
                    return res;
                }
            }
            if (crash_guard_ && crash_guard_->schedule_disable_recent_mod("User triggered startup Escape Hatch")) {
                res.ok = true;
                res.requires_restart = true;
                res.detail = "Scheduled disabling most recently modified mod on next launch";
                if (logger_raw_) {
                    logger_raw_->log(ARK_LOG_WARN, "EscapeHatch", res.detail);
                }
                return res;
            }
            res.detail = "No enabled user mods to disable";
            return res;
        }
        case EscapeHatchAction::ExportLogs: {
            if (!hot_reload_) {
                res.detail = "HotReloadManager is not initialized";
                return res;
            }
            const auto bres = hot_reload_->export_boot_and_crash_logs(export_dest_path);
            res.ok = bres.ok;
            res.artifact_path = bres.archive_path;
            res.detail = bres.ok
                             ? ("Exported " + std::to_string(bres.file_count) + " diagnostic file(s) to " +
                                bres.archive_path)
                             : bres.error;
            if (logger_raw_) {
                logger_raw_->log(res.ok ? ARK_LOG_INFO : ARK_LOG_ERROR, "EscapeHatch", res.detail);
            }
            return res;
        }
    }
    res.detail = "Unknown Escape Hatch action";
    return res;
}

void RuntimeHost::notify_external_archive_dropped(std::string staged_path) {
    if (staged_path.empty()) return;
    if (logger_raw_) {
        logger_raw_->log(ARK_LOG_INFO, "FileHandoff",
                         "External archive staged into import/: " + staged_path);
    }
    if (!main_thread_ || !hot_reload_) return;
    main_thread_->post([this, path = std::move(staged_path)]() {
        if (!hot_reload_) return;
        std::string err;
        const size_t imported = hot_reload_->import_pending_mods(&err);
        if (logger_raw_) {
            if (imported > 0) {
                logger_raw_->log(ARK_LOG_INFO, "FileHandoff",
                                 "Auto-imported " + std::to_string(imported) +
                                     " mod(s) from OS handoff: " + path);
            } else {
                logger_raw_->log(ARK_LOG_WARN, "FileHandoff",
                                 "External archive queued in import/ (" + path + "): " + err);
            }
        }
    });
}

} // namespace ark::runtime
