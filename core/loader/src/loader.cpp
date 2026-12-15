#include "ark/core/loader.hpp"

#include <filesystem>
#include <sstream>
#include <unordered_set>
#include <utility>

#include "ark/core/crash_breadcrumb.hpp"
#include "ark/core/fs_utf8.hpp"

namespace ark::core {

ArkLoader::ArkLoader(std::unique_ptr<IBinaryImage> image,
                     std::unique_ptr<IHookBackend> hook_backend,
                     std::unique_ptr<ILogger> logger,
                     std::unique_ptr<IStorageProvider> storage)
    : image_(std::move(image)),
      hook_backend_(std::move(hook_backend)),
      logger_(std::move(logger)),
      storage_(std::move(storage)),
      resolver_(*image_),
      vfs_(storage_.get()),
      hook_registry_(image_.get(), hook_backend_.get(), logger_.get()),
      mod_bus_(logger_.get()),
      code_patches_(image_.get(), &hook_registry_) {
    if (storage_) {
        cached_mods_root_ = storage_->mods_root_dir();
        cached_cache_dir_ = storage_->cache_dir();
        if (!cached_mods_root_.empty()) {
            contexts_.set_base_files_dir(
                path_to_generic_utf8(path_from_utf8(cached_mods_root_).parent_path()));
        }
    }
    host_apis_.export_layered_tables(mod_bus_);
}

ArkLoader::~ArkLoader() {
    shutdown();
}

ArkLoader* ArkLoader::active_instance() noexcept {
    return ServiceInstanceSlot<ArkLoader>::get();
}

void ArkLoader::log_message(ArkLogLevel level, std::string_view tag, std::string_view msg) const {
    if (logger_) {
        logger_->log(level, tag, msg);
    }
}

void ArkLoader::set_base_files_dir(std::string_view dir) {
    contexts_.set_base_files_dir(dir);
}

bool ArkLoader::has_mod_capability_id(const ArkModContext* ctx, std::string_view capability_id) const {
    return contexts_.has_capability_id(ctx, capability_id);
}

const ArkModContext* ArkLoader::issue_test_mod_context(std::string_view mod_id,
                                                       uint32_t capabilities,
                                                       bool first_party_ark_namespace,
                                                       std::vector<std::string> extra_capability_ids) {
    auto rec = contexts_.issue_context(
        mod_id, capabilities, first_party_ark_namespace, std::move(extra_capability_ids), 0);
    return rec ? rec->token : nullptr;
}

void ArkLoader::cleanup_mod_resources(uint64_t owner_id,
                                      std::string_view mod_id,
                                      const std::unordered_set<std::string>& scoped_vfs_owners) {
    if (auto* ev_bridge = native_event_bridge_.load(std::memory_order_acquire)) {
        ev_bridge->remove_subscriptions_for_owner(owner_id);
    }
    if (native_mod_cleanup_) native_mod_cleanup_(mod_id);
    code_patches_.release_for_mod(mod_id);
    vfs_.unmount_mod(mod_id);
    for (const auto& scoped : scoped_vfs_owners) {
        vfs_.unmount_mod(scoped);
    }
    hook_registry_.unregister_mod(mod_id);
    mod_bus_.unregister_mod(mod_id);
    if (auto* bridge = native_lua_bridge_.load(std::memory_order_acquire)) {
        bridge->unregister_native_lua_owner(mod_id);
    }
}

void ArkLoader::revoke_mod_context(const ArkModContext* ctx) {
    std::unordered_set<std::string> scoped_owners;
    auto rec = contexts_.revoke(ctx, &scoped_owners);
    if (rec) {
        cleanup_mod_resources(rec->owner_id, rec->mod_id, scoped_owners);
    }
}

bool ArkLoader::initialize_native_mod(const ModManifest& manifest, ArkModInitFn init,
                                      ArkModShutdownFn shutdown, std::string& error) {
    return initialize_native_mod_impl(manifest, init, shutdown, false, error);
}

bool ArkLoader::initialize_first_party_extension(const ModManifest& manifest, ArkModInitFn init,
                                                 ArkModShutdownFn shutdown, std::string& error) {
    if (!manifest.id.starts_with("ark.")) {
        error = "First-party standalone extension ID must start with 'ark.'";
        return false;
    }
    return initialize_native_mod_impl(manifest, init, shutdown, true, error);
}

bool ArkLoader::initialize_native_mod_impl(const ModManifest& manifest, ArkModInitFn init,
                                           ArkModShutdownFn shutdown, bool first_party_ark_namespace,
                                           std::string& error) {
    if (!initialized_.load(std::memory_order_acquire) || !init || !shutdown) {
        error = "Native plugin startup requires an active loader and both entry points";
        return false;
    }
    if (manifest.id.empty()) {
        error = "Native plugin manifest requires a non-empty id";
        return false;
    }
    if (!first_party_ark_namespace && manifest.id == "ark") {
        error = "Third-party native plugin cannot claim reserved 'ark' id";
        return false;
    }

    auto rec = contexts_.issue_context(
        manifest.id, manifest.capabilities, first_party_ark_namespace,
        manifest.effective_capability_ids(), manifest.priority);
    if (!rec || !rec->token) {
        error = "Failed to issue native mod context";
        return false;
    }

    const ArkModContext* ctx_token = rec->token;
    const uint64_t owner = rec->owner_id;

    const ArkModMetadata* metadata = nullptr;
    bool started = false;
    {
        CrashBreadcrumb::Scope bc(manifest.id, "native.init");
        started = init(ctx_token, &host_apis_.host_api(), &metadata);
    }
    const bool matches_manifest = started && metadata && metadata->id && metadata->version &&
        manifest.id == metadata->id &&
        SemVer::parse(metadata->version) == std::optional{manifest.version} &&
        manifest.capabilities == metadata->capabilities;
    if (!matches_manifest) {
        auto scoped_before = contexts_.snapshot_scoped_vfs_owners(ctx_token);
        cleanup_mod_resources(owner, manifest.id, scoped_before);
        {
            CrashBreadcrumb::Scope bc(manifest.id, "native.shutdown");
            shutdown();
        }
        std::unordered_set<std::string> scoped_after;
        (void)contexts_.revoke(ctx_token, &scoped_after);
        cleanup_mod_resources(owner, manifest.id, scoped_after);
        error = started ? "Native plugin metadata disagrees with mod.json"
                        : "ark_mod_init rejected startup";
        return false;
    }

    std::lock_guard lock(native_mods_mutex_);
    native_mods_.push_back({owner, ctx_token, manifest.id, manifest.capabilities, shutdown});
    return true;
}

bool ArkLoader::shutdown_native_mod(std::string_view mod_id) {
    if (mod_id.empty()) return false;
    NativeMod target{};
    bool found = false;
    {
        std::lock_guard lock(native_mods_mutex_);
        for (auto it = native_mods_.begin(); it != native_mods_.end(); ++it) {
            if (it->id == mod_id) {
                target = std::move(*it);
                native_mods_.erase(it);
                found = true;
                break;
            }
        }
    }
    if (!found) return false;

    auto scoped_before = contexts_.snapshot_scoped_vfs_owners(target.context_token);
    cleanup_mod_resources(target.owner, target.id, scoped_before);
    if (target.shutdown) {
        CrashBreadcrumb::Scope bc(target.id, "native.shutdown");
        target.shutdown();
    }
    std::unordered_set<std::string> scoped_after;
    (void)contexts_.revoke(target.context_token, &scoped_after);
    cleanup_mod_resources(target.owner, target.id, scoped_after);
    return true;
}

bool ArkLoader::is_native_mod_active(std::string_view mod_id) const {
    if (mod_id.empty()) return false;
    std::lock_guard lock(native_mods_mutex_);
    for (const auto& mod : native_mods_) {
        if (mod.id == mod_id) return true;
    }
    return false;
}

void ArkLoader::shutdown_native_mods() {
    std::vector<NativeMod> mods;
    {
        std::lock_guard lock(native_mods_mutex_);
        mods.swap(native_mods_);
    }
    for (auto mod = mods.rbegin(); mod != mods.rend(); ++mod) {
        auto scoped_owners = contexts_.snapshot_scoped_vfs_owners(mod->context_token);
        cleanup_mod_resources(mod->owner, mod->id, scoped_owners);
        {
            CrashBreadcrumb::Scope bc(mod->id, "native.shutdown");
            mod->shutdown();
        }
        (void)contexts_.revoke(mod->context_token, &scoped_owners);
        cleanup_mod_resources(mod->owner, mod->id, scoped_owners);
    }
}

void ArkLoader::set_sandbox_mode(ArkSandboxMode mode) {
    sandbox_mode_.store(mode, std::memory_order_release);
    ArkSandboxChangedEvent ev{mode};
    (void)mod_bus_.publish_binary("ark", ARK_EVENT_TOPIC_SANDBOX_CHANGED,
                                  ARK_EVENT_TAG_SANDBOX_CHANGED, &ev, sizeof(ev));
}

bool ArkLoader::is_scene_handle_valid(ArkSceneHandle handle) const {
    return scene_handles_.is_handle_valid(handle);
}

bool ArkLoader::has_binding_code_patch(const ArkModContext* ctx, std::string_view patch_key) const {
    auto rec = contexts_.resolve(ctx);
    if (!rec || patch_key.empty() || (rec->capabilities & ARK_CAP_NATIVE_HOOK) == 0) {
        return false;
    }
    return code_patches_.has_patch(patch_key);
}

bool ArkLoader::apply_binding_code_patch(const ArkModContext* ctx, std::string_view patch_key) {
    auto rec = contexts_.resolve(ctx);
    if (!rec || patch_key.empty() || (rec->capabilities & ARK_CAP_NATIVE_HOOK) == 0) {
        return false;
    }
    return code_patches_.apply_patch(rec->mod_id, patch_key);
}

bool ArkLoader::restore_binding_code_patch(const ArkModContext* ctx, std::string_view patch_key) {
    auto rec = contexts_.resolve(ctx);
    if (!rec || patch_key.empty() || (rec->capabilities & ARK_CAP_NATIVE_HOOK) == 0) {
        return false;
    }
    return code_patches_.restore_patch(rec->mod_id, patch_key);
}

bool ArkLoader::early_init(const std::vector<ModManifest>& discovered_mods,
                           const BindImageProfile& bind_profile,
                           const ProbeGameTargets& probe_targets) {
    if (initialized_.exchange(true)) {
        return diag_.healthy;
    }

    active_slot_guard_.bind(this);
    ArkModApiExport existing_dispatch{};
    if (!mod_bus_.import_native_api("ark", "dispatch", 1u, &existing_dispatch)) {
        host_apis_.export_layered_tables(mod_bus_);
    }

    cached_build_id_ = image_ ? image_->build_id() : "";
    diag_ = LoaderDiagnostics{};
    diag_.build_id = cached_build_id_;

    log_message(ARK_LOG_INFO, "ArkLoader",
                "Starting early_init for image='" + (image_ ? image_->image_name() : "<none>") +
                    "' build_id=" + cached_build_id_);

    // 1. Runtime RTTI & VTable discovery (zero hardcoded game layout in core)
    diag_.total_rtti_classes = resolver_.build_index();
    if (bind_profile && image_) {
        bind_profile(*image_, resolver_);
    }

    if (probe_targets && image_) {
        const CoreTargetProbeResult probed = probe_targets(*image_, resolver_);
        diag_.special_scene_count = probed.special_scene_count;
        diag_.resolved_p0_targets = probed.resolved_p0_targets;
        diag_.missing_p0_targets = probed.missing_p0_targets;
        for (const auto& missing_name : probed.missing_target_names) {
            log_message(ARK_LOG_WARN, "ArkLoader",
                        "Missing P0 RTTI target (graceful degradation active): " + missing_name);
        }
    }

    diag_.healthy = (diag_.total_rtti_classes > 0 && diag_.missing_p0_targets == 0);

    std::ostringstream oss;
    oss << "RTTI index complete: total_classes=" << diag_.total_rtti_classes
        << " special_scenes=" << diag_.special_scene_count
        << " p0_resolved=" << diag_.resolved_p0_targets << "/"
        << (diag_.resolved_p0_targets + diag_.missing_p0_targets);
    log_message(ARK_LOG_INFO, "ArkLoader", oss.str());

    // 2. Resolve mod dependency graph & Offline Sandbox Guard policy
    if (!discovered_mods.empty()) {
        LoadPlan plan = ModResolver::resolve(discovered_mods);
        if (!plan.ok()) {
            for (const auto& err : plan.errors) {
                log_message(ARK_LOG_ERROR, "ModResolver", err);
            }
        } else {
            if (plan.offline_sandbox_required) {
                set_sandbox_mode(ARK_SANDBOX_OFFLINE);
                log_message(ARK_LOG_INFO, "SandboxGuard",
                            "Gameplay/Chart/Practice/Anomaly mod detected -> Offline Sandbox Guard ACTIVE");
            }
            for (const auto& mod : plan.ordered_mods) {
                if (!mod.asset_root.empty()) {
                    vfs_.mount_directory(mod.id, mod.priority, "", mod.asset_root);
                }
            }
        }
    }

    return diag_.healthy;
}

void ArkLoader::on_gl_ready() {
    log_message(ARK_LOG_INFO, "ArkLoader", "GL / Cocos2d-x runtime ready");
}

void ArkLoader::shutdown() {
    if (!initialized_.exchange(false)) return;
    shutdown_native_mods();
    code_patches_.restore_all();
    hook_registry_.shutdown_all();
    mod_bus_.clear();
    vfs_.clear();
    scene_handles_.clear();
    contexts_.clear();
    active_slot_guard_.reset();
    log_message(ARK_LOG_INFO, "ArkLoader", "Shutdown complete");
}

} // namespace ark::core
