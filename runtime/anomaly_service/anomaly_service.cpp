#include "anomaly_service/anomaly_service.hpp"

#include "ark/core/callback_route.hpp"
#include <algorithm>
#include <atomic>
#include <cstring>
#include <mutex>
#include <unordered_map>

#include "ark/core/shadow_vtable_manager.hpp"
#include "game/targets.hpp"

namespace ark::runtime {

namespace {

constexpr std::string_view kHookOwner = "ark:anomaly_service";
// Verified native ARM64 ABI across Android 7.3.1 / 7.3.1c & iOS 7.3.1:
//   slot[161] (+0x508): void performSpecialSongUpdate(SpecialScene* this, GameScene* scene)
//   slot[162] (+0x510): bool performSpecialSongFinish(SpecialScene* this, GameScene* scene, bool is_lost)
// Returning true from slot[162] tells GameScene::finish to skip proceedToResults().
using AnomalyTickFn = void (*)(void* modifier, void* game_scene);
using AnomalyTriggerFn = bool (*)(void* modifier, void* game_scene, bool is_lost);

struct HookedVTableEntry {
    std::string class_name;
    void* const* next_tick = nullptr;
    void* const* next_trigger = nullptr;
    AnomalyTickFn fallback_tick = nullptr;
    AnomalyTriggerFn fallback_trigger = nullptr;
};

} // namespace

struct AnomalyRuntimeState {
    std::atomic<ArkSandboxMode> sandbox_mode{ARK_SANDBOX_STANDARD};
    std::atomic<ISandboxIsolationPort*> isolator{nullptr};
    std::atomic<size_t> tick_slot{bindings::ResolvedBindings::baseline().gameplay.special_scene_anomaly_tick_slot};
    std::atomic<size_t> trigger_slot{
        bindings::ResolvedBindings::baseline().gameplay.special_scene_anomaly_trigger_slot};
    std::atomic<uint64_t> tick_calls{0};
    std::atomic<uint64_t> trigger_calls{0};
    std::atomic<uint64_t> suppressed_calls{0};
    std::atomic<bool> has_active_policies{false};

    struct PolicyEntry {
        std::string pattern;
        AnomalyPolicy policy = AnomalyPolicy::Passthrough;
        std::string owner_mod_id;
    };

    mutable std::mutex mutex;
    std::unordered_map<void**, HookedVTableEntry> vptr_map;
    std::vector<PolicyEntry> policies;
    AnomalyCallback custom_cb;
};

namespace {

// Only the native callback route is process-wide. Subscriptions and cached
// values belong to the service, even before installation and after teardown.
core::CallbackRoute<AnomalyRuntimeState> active_route;

AnomalyPolicy resolve_policy_locked(const AnomalyRuntimeState& st, std::string_view class_name) {
    AnomalyPolicy fallback = AnomalyPolicy::Passthrough;
    bool has_substr = false;
    AnomalyPolicy substr_policy = AnomalyPolicy::Passthrough;

    for (const auto& entry : st.policies) {
        if (entry.pattern == class_name) return entry.policy; // Exact match wins
        if (entry.pattern == "*") {
            fallback = entry.policy;
        } else if (!entry.pattern.empty() && class_name.find(entry.pattern) != std::string_view::npos) {
            has_substr = true;
            substr_policy = entry.policy;
        }
    }
    return has_substr ? substr_policy : fallback;
}

void refresh_active_policies_flag_locked(AnomalyRuntimeState& st) noexcept {
    const bool any_non_passthrough = std::any_of(
        st.policies.begin(), st.policies.end(),
        [](const AnomalyRuntimeState::PolicyEntry& e) { return e.policy != AnomalyPolicy::Passthrough; });
    st.has_active_policies.store(any_non_passthrough, std::memory_order_release);
}

void hooked_anomaly_tick(void* modifier, void* game_scene) {
    auto route = active_route.acquire();
    if (!route) return;
    auto& st = *route;
    st.tick_calls.fetch_add(1, std::memory_order_relaxed);
    if (!modifier) return;

    void** vptr = core::ShadowVTableManager::canonical_vtable(modifier);
    AnomalyTickFn orig = nullptr;
    std::string cname;
    AnomalyPolicy pol = AnomalyPolicy::Passthrough;
    AnomalyCallback cb;
    const bool check_policy =
        st.sandbox_mode.load(std::memory_order_acquire) == ARK_SANDBOX_OFFLINE &&
        st.has_active_policies.load(std::memory_order_acquire);

    {
        std::lock_guard lock(st.mutex);
        auto it = st.vptr_map.find(vptr);
        if (it == st.vptr_map.end()) return;
        orig = core::load_chained_next_slot<AnomalyTickFn>(it->second.next_tick);
        if (!orig) orig = it->second.fallback_tick;
        if (check_policy) {
            pol = resolve_policy_locked(st, it->second.class_name);
            if (pol == AnomalyPolicy::CustomHook) {
                cname = it->second.class_name;
                cb = st.custom_cb;
            }
        }
    }

    if (pol == AnomalyPolicy::Suppress) {
        st.suppressed_calls.fetch_add(1, std::memory_order_relaxed);
        if (auto* iso = st.isolator.load(std::memory_order_acquire)) {
            iso->latch_chart_not_saved("anomaly_suppressed");
        }
        return;
    }
    if (pol == AnomalyPolicy::CustomHook && cb) {
        if (!cb(cname, st.tick_slot.load(std::memory_order_acquire), modifier, 0.0f)) {
            st.suppressed_calls.fetch_add(1, std::memory_order_relaxed);
            if (auto* iso = st.isolator.load(std::memory_order_acquire)) {
                iso->latch_chart_not_saved("anomaly_custom_suppressed");
            }
            return;
        }
    }
    if (orig) orig(modifier, game_scene);
}

bool hooked_anomaly_trigger(void* modifier, void* game_scene, bool is_lost) {
    auto route = active_route.acquire();
    if (!route) return false;
    auto& st = *route;
    st.trigger_calls.fetch_add(1, std::memory_order_relaxed);
    if (!modifier) return false;

    void** vptr = core::ShadowVTableManager::canonical_vtable(modifier);
    AnomalyTriggerFn orig = nullptr;
    std::string cname;
    AnomalyPolicy pol = AnomalyPolicy::Passthrough;
    AnomalyCallback cb;
    const bool check_policy =
        st.sandbox_mode.load(std::memory_order_acquire) == ARK_SANDBOX_OFFLINE &&
        st.has_active_policies.load(std::memory_order_acquire);

    {
        std::lock_guard lock(st.mutex);
        auto it = st.vptr_map.find(vptr);
        if (it == st.vptr_map.end()) return false;
        orig = core::load_chained_next_slot<AnomalyTriggerFn>(it->second.next_trigger);
        if (!orig) orig = it->second.fallback_trigger;
        if (check_policy) {
            pol = resolve_policy_locked(st, it->second.class_name);
            if (pol == AnomalyPolicy::CustomHook) {
                cname = it->second.class_name;
                cb = st.custom_cb;
            }
        }
    }

    if (pol == AnomalyPolicy::Suppress) {
        st.suppressed_calls.fetch_add(1, std::memory_order_relaxed);
        if (auto* iso = st.isolator.load(std::memory_order_acquire)) {
            iso->latch_chart_not_saved("anomaly_trigger_suppressed");
        }
        // Return false so GameScene::finish proceeds normally to proceedToResults().
        return false;
    }
    if (pol == AnomalyPolicy::CustomHook && cb) {
        if (!cb(cname, st.trigger_slot.load(std::memory_order_acquire), modifier, 0.0f)) {
            st.suppressed_calls.fetch_add(1, std::memory_order_relaxed);
            if (auto* iso = st.isolator.load(std::memory_order_acquire)) {
                iso->latch_chart_not_saved("anomaly_trigger_custom_suppressed");
            }
            return false;
        }
    }
    return orig ? orig(modifier, game_scene, is_lost) : false;
}

} // namespace

AnomalyHookService::AnomalyHookService(const core::RttiResolver& resolver,
                                       core::NativeHookRegistry& hook_registry,
                                       core::ILogger* logger)
    : state_(std::make_shared<AnomalyRuntimeState>()),
      resolver_(resolver), hook_registry_(hook_registry), logger_(logger) {
    bindings_.set_from_image(resolver_.image());
}

AnomalyHookService::~AnomalyHookService() {
    uninstall();
}

size_t AnomalyHookService::install_all(ArkSandboxMode sandbox_mode) {
    auto names = resolver_.find_classes_with_prefix(bindings::CoreTargetNames::kSpecialScenePrefix);
    size_t installed_cnt = 0;
    for (const auto& name : names) {
        const auto* rc = resolver_.find_class(name);
        if (!rc) continue;
        if (install_class_vtable(name, reinterpret_cast<void**>(rc->vtable_vaddr),
                                 rc->vfunc_count(), sandbox_mode)) {
            ++installed_cnt;
        }
    }
    if (logger_) {
        logger_->log(ARK_LOG_INFO, "AnomalyService",
                     "Installed runtime anomaly hooks on " + std::to_string(installed_cnt) +
                         " SpecialScene* classes");
    }
    return installed_cnt;
}

bool AnomalyHookService::install_class_vtable(std::string class_name,
                                              void** vtable_base,
                                              size_t slot_count,
                                              ArkSandboxMode sandbox_mode) {
    const auto& gl = bindings_.get().gameplay;
    if (!vtable_base || slot_count < gl.special_scene_modifier_base_slots) {
        return false;
    }
    if (!hook_registry_.is_vtable_hooking_available()) {
        return false;
    }

    auto& st = *state_;
    if (!active_route.claim(state_)) {
        return false;
    }
    st.sandbox_mode.store(sandbox_mode, std::memory_order_release);
    st.tick_slot.store(gl.special_scene_anomaly_tick_slot, std::memory_order_release);
    st.trigger_slot.store(gl.special_scene_anomaly_trigger_slot, std::memory_order_release);

    auto read_slot_fn = [&](size_t slot_idx) -> void* {
        const uintptr_t va = reinterpret_cast<uintptr_t>(&vtable_base[slot_idx]);
        if (auto pristine = resolver_.image().read_relro_pointer(va)) {
            return reinterpret_cast<void*>(*pristine);
        }
        return vtable_base[slot_idx];
    };
    void* orig_tick_ptr = read_slot_fn(gl.special_scene_anomaly_tick_slot);
    void* orig_trig_ptr = read_slot_fn(gl.special_scene_anomaly_trigger_slot);
    {
        std::lock_guard lock(st.mutex);
        if (st.vptr_map.count(vtable_base) > 0) return true;
        st.vptr_map.emplace(
            vtable_base,
            HookedVTableEntry{
                std::move(class_name),
                nullptr,
                nullptr,
                reinterpret_cast<AnomalyTickFn>(orig_tick_ptr),
                reinterpret_cast<AnomalyTriggerFn>(orig_trig_ptr),
            });
    }

    ArkHookResult tick_res{};
    if (!hook_registry_.hook_vtable_slot(
            kHookOwner,
            &vtable_base[gl.special_scene_anomaly_tick_slot],
            reinterpret_cast<void*>(&hooked_anomaly_tick),
            0,
            &tick_res)) {
        std::lock_guard lock(st.mutex);
        st.vptr_map.erase(vtable_base);
        if (st.vptr_map.empty()) active_route.release(state_);
        return false;
    }

    ArkHookResult trig_res{};
    const bool trig_ok = hook_registry_.hook_vtable_slot(
        kHookOwner,
        &vtable_base[gl.special_scene_anomaly_trigger_slot],
        reinterpret_cast<void*>(&hooked_anomaly_trigger),
        0,
        &trig_res);

    handles_.push_back(tick_res.handle);
    if (trig_ok) handles_.push_back(trig_res.handle);

    {
        std::lock_guard lock(st.mutex);
        if (auto it = st.vptr_map.find(vtable_base); it != st.vptr_map.end()) {
            it->second.next_tick = tick_res.next_fn_slot;
            it->second.next_trigger = trig_ok ? trig_res.next_fn_slot : nullptr;
            it->second.fallback_tick = reinterpret_cast<AnomalyTickFn>(tick_res.original_fn);
            it->second.fallback_trigger = trig_ok ? reinterpret_cast<AnomalyTriggerFn>(trig_res.original_fn) : nullptr;
        }
    }
    return true;
}

void AnomalyHookService::uninstall() {
    for (uint64_t h : handles_) {
        hook_registry_.unhook(h, kHookOwner);
    }
    handles_.clear();
    active_route.release(state_);
    auto& st = *state_;
    std::lock_guard lock(st.mutex);
    st.vptr_map.clear();
    st.custom_cb = nullptr;
    st.policies.clear();
    st.has_active_policies.store(false, std::memory_order_release);
    st.isolator.store(nullptr, std::memory_order_release);
}

void AnomalyHookService::set_sandbox_mode(ArkSandboxMode mode) noexcept {
    state_->sandbox_mode.store(mode, std::memory_order_release);
}

void AnomalyHookService::set_isolator(ISandboxIsolationPort* isolator) noexcept {
    state_->isolator.store(isolator, std::memory_order_release);
}

void AnomalyHookService::set_policy(std::string pattern, AnomalyPolicy policy, std::string owner_mod_id) {
    std::lock_guard lock(state_->mutex);
    for (auto& entry : state_->policies) {
        if (entry.pattern == pattern && entry.owner_mod_id == owner_mod_id) {
            entry.policy = policy;
            refresh_active_policies_flag_locked(*state_);
            return;
        }
    }
    state_->policies.push_back(AnomalyRuntimeState::PolicyEntry{
        std::move(pattern), policy, std::move(owner_mod_id)});
    refresh_active_policies_flag_locked(*state_);
}

size_t AnomalyHookService::unregister_mod(std::string_view owner_mod_id) {
    if (owner_mod_id.empty()) return 0;
    std::lock_guard lock(state_->mutex);
    auto& vec = state_->policies;
    const size_t before = vec.size();
    vec.erase(
        std::remove_if(vec.begin(), vec.end(),
                       [&](const AnomalyRuntimeState::PolicyEntry& e) { return e.owner_mod_id == owner_mod_id; }),
        vec.end());
    refresh_active_policies_flag_locked(*state_);
    return before - vec.size();
}

void AnomalyHookService::clear_policies() {
    std::lock_guard lock(state_->mutex);
    state_->policies.clear();
    refresh_active_policies_flag_locked(*state_);
}

void AnomalyHookService::set_custom_callback(AnomalyCallback cb) {
    std::lock_guard lock(state_->mutex);
    state_->custom_cb = std::move(cb);
}

std::string AnomalyHookService::inspect_active_modifier(const void* game_scene) const {
    if (!game_scene) return {};
    void* modifier = bindings::GameSceneView(game_scene, bindings_.get()).special_modifier();
    if (!modifier) return {};

    void** vptr = core::ShadowVTableManager::canonical_vtable(modifier);
    std::lock_guard lock(state_->mutex);
    auto it = state_->vptr_map.find(vptr);
    return it == state_->vptr_map.end() ? "<unregistered>" : it->second.class_name;
}

AnomalyStats AnomalyHookService::stats() const noexcept {
    auto& st = *state_;
    size_t cnt = 0;
    {
        std::lock_guard lock(st.mutex);
        cnt = st.vptr_map.size();
    }
    return AnomalyStats{
        cnt,
        st.tick_calls.load(std::memory_order_relaxed),
        st.trigger_calls.load(std::memory_order_relaxed),
        st.suppressed_calls.load(std::memory_order_relaxed),
    };
}

std::vector<std::string> AnomalyHookService::hooked_class_names() const {
    std::vector<std::string> out;
    std::lock_guard lock(state_->mutex);
    out.reserve(state_->vptr_map.size());
    for (const auto& [_, entry] : state_->vptr_map) {
        out.push_back(entry.class_name);
    }
    std::sort(out.begin(), out.end());
    return out;
}

} // namespace ark::runtime
