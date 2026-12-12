#pragma once

#include <memory>

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include "ark/core/native_hook_registry.hpp"
#include "ark/core/rtti_resolver.hpp"
#include "game/views/gameplay_views.hpp"
#include "sandbox_service/isolation_port.hpp"

namespace ark::runtime {

struct AnomalyRuntimeState;

enum class AnomalyPolicy : uint8_t {
    Passthrough = 0, /* Run original SpecialSceneModifier behavior */
    Suppress    = 1, /* Block anomaly tick/trigger (e.g. uninterrupted practice) */
    CustomHook  = 2  /* Delegate decision to registered C++/Lua callback */
};

/**
 * Callback invoked for AnomalyPolicy::CustomHook (ONLY in ARK_SANDBOX_OFFLINE).
 * Return true to proceed with original SpecialSceneModifier slot, false to suppress it.
 */
using AnomalyCallback = std::function<bool(std::string_view class_name,
                                           size_t slot_index,
                                           void* modifier_ptr,
                                           float dt)>;

/* TypedEventBus event published when AnomalyHookService delegates a custom hook decision. */
struct AnomalyCustomDispatchEvent {
    std::string_view class_name;
    size_t slot = 0;
    float dt = 0.0f;
    bool* allow_original = nullptr;
};

struct AnomalyStats {
    size_t hooked_classes = 0;
    uint64_t tick_calls = 0;
    uint64_t trigger_calls = 0;
    uint64_t suppressed_calls = 0;
};

/**
 * Runtime Visual Anomaly Controller (SpecialSceneModifier @ GameScene+0x308).
 *
 * Automatically discovers and hooks all SpecialScene* subclasses (23 in clean baseline, 30 in 7.3.1)
 * using a single vptr-indexed universal dispatcher on:
 *  - slot[161] (+0x508) void performSpecialSongUpdate(void* modifier, void* game_scene)
 *  - slot[162] (+0x510) bool performSpecialSongFinish(void* modifier, void* game_scene, bool is_lost)
 *
 * Strictly gated behind ARK_SANDBOX_OFFLINE; in standard mode all calls pass through untouched.
 */
class AnomalyHookService {
public:
    AnomalyHookService(const core::RttiResolver& resolver,
                       core::NativeHookRegistry& hook_registry,
                       core::ILogger* logger = nullptr);
    ~AnomalyHookService();

    AnomalyHookService(const AnomalyHookService&) = delete;
    AnomalyHookService& operator=(const AnomalyHookService&) = delete;

    size_t install_all(ArkSandboxMode sandbox_mode);
    bool install_class_vtable(std::string class_name,
                              void** vtable_base,
                              size_t slot_count,
                              ArkSandboxMode sandbox_mode);
    void uninstall();

    void set_bindings(std::shared_ptr<const bindings::ResolvedBindings> bindings) {
        bindings_.set(std::move(bindings));
    }
    void set_sandbox_mode(ArkSandboxMode mode) noexcept;
    void set_isolator(ISandboxIsolationPort* isolator) noexcept;

    /**
     * Sets policy for a specific class name, substring (e.g. "GrievousLady"), or "*" for all.
     */
    void set_policy(std::string pattern, AnomalyPolicy policy, std::string owner_mod_id = {});
    size_t unregister_mod(std::string_view owner_mod_id);
    void clear_policies();
    void set_custom_callback(AnomalyCallback cb);

    /**
     * Reads [GameScene + 0x308] (SpecialSceneModifier*) and resolves its hooked anomaly class name.
     */
    [[nodiscard]] std::string inspect_active_modifier(const void* game_scene) const;

    [[nodiscard]] AnomalyStats stats() const noexcept;
    [[nodiscard]] std::vector<std::string> hooked_class_names() const;

private:
    std::shared_ptr<AnomalyRuntimeState> state_;
    const core::RttiResolver& resolver_;
    core::NativeHookRegistry& hook_registry_;
    core::ILogger* logger_ = nullptr;
    bindings::BindingsHolder bindings_{};
    std::vector<uint64_t> handles_;
};

} // namespace ark::runtime
