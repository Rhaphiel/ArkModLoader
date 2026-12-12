#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include "ark/core/code_patch_service.hpp"
#include "ark/core/hal.hpp"
#include "ark/core/host_api_exporter.hpp"
#include "ark/core/manifest.hpp"
#include "ark/core/mod_bus.hpp"
#include "ark/core/native_event_bridge.hpp"
#include "ark/core/native_hook_registry.hpp"
#include "ark/core/native_lua_bridge.hpp"
#include "ark/core/native_mod_context_registry.hpp"
#include "ark/core/rtti_resolver.hpp"
#include "ark/core/scene_handle_table.hpp"
#include "ark/core/trampoline_slot_pool.hpp"
#include "ark/core/vfs.hpp"

namespace ark::core {

class IProfileSource;

struct LoaderDiagnostics {
    std::string build_id;
    size_t total_rtti_classes = 0;
    size_t special_scene_count = 0;
    size_t resolved_p0_targets = 0;
    size_t missing_p0_targets = 0;
    bool healthy = false;
};

/**
 * Cross-platform, game-layout-free ArkModLoader core orchestrator.
 *
 * Composes `NativeModContextRegistry`, `CodePatchService`, `SceneHandleTable`, and
 * `HostApiExporter` around the core RTTI, VFS, hook-registry, and ModBus fabrics.
 *
 * Lifecycle:
 *  1. early_init()       - Called from JNI_OnLoad (Android) or __constructor (iOS).
 *                          Indexes RTTI/VTables, evaluates mod manifests & Sandbox Guard.
 *  2. on_gl_ready()      - Called when Cocos2d-x engine / AppDelegate finishes launching.
 *  3. shutdown()         - Cleanly unmounts VFS overlays and releases hooks.
 */
class ArkLoader {
public:
    ArkLoader(std::unique_ptr<IBinaryImage> image,
              std::unique_ptr<IHookBackend> hook_backend,
              std::unique_ptr<ILogger> logger,
              std::unique_ptr<IStorageProvider> storage);

    ~ArkLoader();

    using BindImageProfile = std::function<void(IBinaryImage&, const RttiResolver&)>;
    using ProbeGameTargets = std::function<CoreTargetProbeResult(const IBinaryImage&, const RttiResolver&)>;

    // Standalone embedders may supply an initial list. RuntimeHost passes
    // none: its HotReloadManager owns discovery, dependency resolution and VFS.
    bool early_init(const std::vector<ModManifest>& discovered_mods = {},
                    const BindImageProfile& bind_profile = {},
                    const ProbeGameTargets& probe_targets = {});
    void on_gl_ready();
    void shutdown();

    /**
     * Initialize a third-party native mod with a host-issued, unforgeable ArkModContext*.
     * Its ModBus export namespace is locked to `manifest.id`.
     */
    bool initialize_native_mod(const ModManifest& manifest, ArkModInitFn init,
                               ArkModShutdownFn shutdown, std::string& error);

    /**
     * Initialize a host-trusted first-party standalone C-ABI extension (e.g. `ark.replay`).
     * Requires `manifest.id` to begin with `"ark."`; grants `"ark"` ModBus export namespace
     * while tracking per-extension registrant ownership for clean unload isolation.
     */
    bool initialize_first_party_extension(const ModManifest& manifest, ArkModInitFn init,
                                          ArkModShutdownFn shutdown, std::string& error);

    bool shutdown_native_mod(std::string_view mod_id);
    [[nodiscard]] bool is_native_mod_active(std::string_view mod_id) const;
    void shutdown_native_mods();

    /**
     * Mint a host-owned ArkModContext* for unit tests or trusted internal callers without
     * going through `initialize_native_mod`. Revoked on `revoke_mod_context()` or `shutdown()`.
     */
    const ArkModContext* issue_test_mod_context(std::string_view mod_id,
                                                uint32_t capabilities = ARK_CAP_NONE,
                                                bool first_party_ark_namespace = false,
                                                std::vector<std::string> extra_capability_ids = {});
    void revoke_mod_context(const ArkModContext* ctx);
    [[nodiscard]] bool has_mod_capability_id(const ArkModContext* ctx, std::string_view capability_id) const;

    [[nodiscard]] const LoaderDiagnostics& diagnostics() const noexcept { return diag_; }
    [[nodiscard]] const IBinaryImage* image() const noexcept { return image_.get(); }
    [[nodiscard]] VirtualFileSystem& vfs() noexcept { return vfs_; }
    [[nodiscard]] const VirtualFileSystem& vfs() const noexcept { return vfs_; }
    [[nodiscard]] const RttiResolver& resolver() const noexcept { return resolver_; }
    [[nodiscard]] NativeHookRegistry& hook_registry() noexcept { return hook_registry_; }
    [[nodiscard]] const NativeHookRegistry& hook_registry() const noexcept { return hook_registry_; }
    [[nodiscard]] ModBus& mod_bus() noexcept { return mod_bus_; }
    [[nodiscard]] const ModBus& mod_bus() const noexcept { return mod_bus_; }
    [[nodiscard]] NativeModContextRegistry& contexts() noexcept { return contexts_; }
    [[nodiscard]] const NativeModContextRegistry& contexts() const noexcept { return contexts_; }
    [[nodiscard]] CodePatchService& code_patches() noexcept { return code_patches_; }
    [[nodiscard]] const CodePatchService& code_patches() const noexcept { return code_patches_; }
    [[nodiscard]] SceneHandleTable& scene_handles() noexcept { return scene_handles_; }
    [[nodiscard]] const SceneHandleTable& scene_handles() const noexcept { return scene_handles_; }
    [[nodiscard]] const HostApiExporter& host_apis() const noexcept { return host_apis_; }
    [[nodiscard]] IHookBackend* hook_backend() noexcept { return hook_backend_.get(); }
    [[nodiscard]] ArkSandboxMode sandbox_mode() const noexcept { return sandbox_mode_.load(); }
    [[nodiscard]] ArkNetworkMode network_mode() const noexcept { return network_mode_.load(std::memory_order_acquire); }
    [[nodiscard]] const std::string& mods_root_dir() const noexcept { return cached_mods_root_; }
    [[nodiscard]] const std::string& cache_dir() const noexcept { return cached_cache_dir_; }
    [[nodiscard]] const std::string& game_build_id() const noexcept { return cached_build_id_; }
    [[nodiscard]] const ArkHostAPI& host_api() const noexcept { return host_apis_.host_api(); }
    [[nodiscard]] const ArkHostHookAPI& host_hook_api() const noexcept { return host_apis_.host_hook_api(); }
    [[nodiscard]] const ArkHostBindingAPI& host_binding_api() const noexcept { return host_apis_.host_binding_api(); }
    [[nodiscard]] const ArkHostLuaBridgeAPI& host_lua_bridge_api() const noexcept {
        return host_apis_.host_lua_bridge_api();
    }
    [[nodiscard]] const ArkCapabilitiesAPI& capabilities_api() const noexcept { return host_apis_.capabilities_api(); }

    void log_message(ArkLogLevel level, std::string_view tag, std::string_view msg) const;

    void set_inline_hooking_enabled(bool enabled) noexcept {
        hook_registry_.set_inline_hooking_enabled(enabled);
    }
    void set_safe_mode_code_patching_enabled(bool enabled) noexcept {
        hook_registry_.set_safe_mode_code_patching_enabled(enabled);
    }
    void set_safe_mode_essential_inline_hooking_enabled(bool enabled) noexcept {
        hook_registry_.set_safe_mode_essential_inline_hooking_enabled(enabled);
    }
    void set_base_files_dir(std::string_view dir);
    void set_safe_mode(bool safe_mode) noexcept { safe_mode_.store(safe_mode, std::memory_order_release); }
    [[nodiscard]] bool is_safe_mode() const noexcept { return safe_mode_.load(std::memory_order_acquire); }

    void set_sandbox_mode(ArkSandboxMode mode);
    void set_network_mode(ArkNetworkMode mode) noexcept { network_mode_.store(mode, std::memory_order_release); }
    void set_native_lua_bridge(INativeLuaBridge* bridge) noexcept {
        native_lua_bridge_.store(bridge, std::memory_order_release);
    }
    [[nodiscard]] INativeLuaBridge* native_lua_bridge() const noexcept {
        return native_lua_bridge_.load(std::memory_order_acquire);
    }
    void set_native_mod_cleanup(std::function<void(std::string_view)> cleanup) {
        native_mod_cleanup_ = std::move(cleanup);
    }
    void set_native_event_bridge(INativeEventBridge* bridge) noexcept {
        native_event_bridge_.store(bridge, std::memory_order_release);
    }
    [[nodiscard]] INativeEventBridge* native_event_bridge() const noexcept {
        return native_event_bridge_.load(std::memory_order_acquire);
    }
    void set_profile_source(const IProfileSource* source) noexcept {
        profile_source_.store(source, std::memory_order_release);
    }
    [[nodiscard]] const IProfileSource* profile_source() const noexcept {
        return profile_source_.load(std::memory_order_acquire);
    }

    /* Generation-checked scene handle validity query */
    [[nodiscard]] bool is_scene_handle_valid(ArkSceneHandle handle) const;

    /* Profile-driven, key-addressed code-patch primitives (require ARK_CAP_NATIVE_HOOK) */
    [[nodiscard]] bool has_binding_code_patch(const ArkModContext* ctx, std::string_view patch_key) const;
    bool apply_binding_code_patch(const ArkModContext* ctx, std::string_view patch_key);
    bool restore_binding_code_patch(const ArkModContext* ctx, std::string_view patch_key);

    static ArkLoader* active_instance() noexcept;

private:
    bool initialize_native_mod_impl(const ModManifest& manifest, ArkModInitFn init,
                                    ArkModShutdownFn shutdown, bool first_party_ark_namespace,
                                    std::string& error);
    void cleanup_mod_resources(uint64_t owner_id,
                               std::string_view mod_id,
                               const std::unordered_set<std::string>& scoped_vfs_owners);

    std::unique_ptr<IBinaryImage> image_;
    std::unique_ptr<IHookBackend> hook_backend_;
    std::unique_ptr<ILogger> logger_;
    std::unique_ptr<IStorageProvider> storage_;

    RttiResolver resolver_;
    VirtualFileSystem vfs_;
    NativeHookRegistry hook_registry_;
    ModBus mod_bus_;
    NativeModContextRegistry contexts_;
    CodePatchService code_patches_;
    SceneHandleTable scene_handles_;
    HostApiExporter host_apis_;

    LoaderDiagnostics diag_;
    std::atomic<ArkSandboxMode> sandbox_mode_{ARK_SANDBOX_STANDARD};
    std::atomic<ArkNetworkMode> network_mode_{ARK_NET_MODE_OFFICIAL};
    std::atomic<INativeLuaBridge*> native_lua_bridge_{nullptr};
    std::atomic<INativeEventBridge*> native_event_bridge_{nullptr};
    std::atomic<const IProfileSource*> profile_source_{nullptr};
    std::atomic<bool> safe_mode_{false};
    std::atomic<bool> initialized_{false};

    std::string cached_mods_root_;
    std::string cached_cache_dir_;
    std::string cached_build_id_;

    struct NativeMod {
        uint64_t owner = 0;
        const ArkModContext* context_token = nullptr;
        std::string id;
        uint32_t capabilities = ARK_CAP_NONE;
        ArkModShutdownFn shutdown = nullptr;
    };
    std::function<void(std::string_view)> native_mod_cleanup_;
    mutable std::mutex native_mods_mutex_;
    std::vector<NativeMod> native_mods_;
    ServiceInstanceSlot<ArkLoader>::Guard active_slot_guard_;
};

} // namespace ark::core
