#pragma once

#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "ark/core/hal.hpp"
#include "hook_service/hook_arbitration_port.hpp"
#include "registry_service/registry_port.hpp"

namespace ark::runtime {

/**
 * Unified Extension & Takeover Arbitration Service (`ark.hooks`).
 */
class HookArbitrationService : public IHookArbitrationPort {
public:
    explicit HookArbitrationService(IRegistryPort* registry = nullptr,
                                    core::ILogger* logger = nullptr);
    ~HookArbitrationService() override = default;

    using HighRiskHookCallback = std::function<void(std::string_view mod_id, std::string_view reason)>;
    void set_high_risk_hook_callback(HighRiskHookCallback cb);

    bool register_point(HookPointDescriptor desc, HookDefaultFallbackFn default_fallback = nullptr) override;
    bool set_default_fallback(std::string_view point_id, HookDefaultFallbackFn default_fallback) override;

    HookHandle add_observer(std::string_view point_id,
                            std::string owner_mod_id,
                            int32_t priority,
                            HookObserverFn fn,
                            std::string* out_error = nullptr) override;

    HookHandle add_modifier(std::string_view point_id,
                            std::string owner_mod_id,
                            int32_t priority,
                            HookModifierFn fn,
                            std::string* out_error = nullptr) override;

    ClaimResult claim_replace(std::string_view point_id,
                              std::string owner_mod_id,
                              ClaimOptions opts,
                              HookReplaceFn fn,
                              HookReleaseFn on_release = nullptr) override;

    bool release(HookHandle handle, std::string_view requester_mod_id = {}) override;
    size_t unregister_mod(std::string_view mod_id) override;

    size_t dispatch_observers(std::string_view point_id, const HookPayload& payload) const override;
    size_t run_modifiers(std::string_view point_id, HookPayload& payload) const override;
    bool invoke_replacement(std::string_view point_id, HookPayload& payload) const override;
    [[nodiscard]] bool has_active_claim(std::string_view point_id) const override;

    [[nodiscard]] std::optional<ActiveClaimInfo> active_claim(std::string_view point_id) const override;
    [[nodiscard]] std::optional<HookPointStatus> describe_point(std::string_view point_id) const override;
    [[nodiscard]] std::vector<HookPointStatus> list_points() const override;

private:
    struct ObserverEntry {
        HookHandle handle = kInvalidHookHandle;
        std::string owner_mod_id;
        int32_t priority = 0;
        HookObserverFn fn;
    };
    struct ModifierEntry {
        HookHandle handle = kInvalidHookHandle;
        std::string owner_mod_id;
        int32_t priority = 0;
        HookModifierFn fn;
    };
    struct ClaimEntry {
        HookHandle handle = kInvalidHookHandle;
        std::string owner_mod_id;
        int32_t priority = 0;
        std::string reason;
        HookReplaceFn fn;
        HookReleaseFn on_release;
    };
    struct PointRecord {
        HookPointDescriptor descriptor;
        HookDefaultFallbackFn default_fallback;
        std::vector<ObserverEntry> observers;
        std::vector<ModifierEntry> modifiers;
        std::optional<ClaimEntry> active_claim;
        uint64_t claim_epoch = 0;
    };

    void seed_builtin_points();
    void mirror_point_to_registry(const HookPointDescriptor& desc);
    static bool is_high_risk_edit_point(std::string_view point_id) noexcept;

    IRegistryPort* registry_ = nullptr;
    core::ILogger* logger_ = nullptr;
    mutable std::mutex mutex_;
    HighRiskHookCallback high_risk_cb_;
    HookHandle next_handle_ = 1;
    std::unordered_map<std::string, PointRecord> points_;
};

} // namespace ark::runtime
