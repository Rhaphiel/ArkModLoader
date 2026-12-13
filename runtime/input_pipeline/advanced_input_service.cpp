#include "input_pipeline/advanced_input_service.hpp"
#include "host/generated/ark_input_pipeline_api.generated.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <unordered_set>

#include "ark/core/signature_resolver.hpp"
#include "chart_pipeline/chart_pipeline_port.hpp"
#include "game/arctap_entry.hpp"
#include "game/targets.hpp"
#include "gameplay_service/gameplay_port.hpp"
#include "sandbox_service/isolation_port.hpp"
#include "ui_service/touch_port.hpp"

namespace ark::runtime {

namespace {

using TouchStartFn       = void (*)(void* game_model, void* touch, void* event);
using TouchMoveActiveFn  = void* (*)(void* game_model);
using ContinuousUpdateFn = void (*)(void* game_model, void* unused);
using ArcTapHitCheckFn   = bool (*)(void* game_model, float* touch_pos, float* target_pos, int32_t is_arctap, float pad);
using RegisterJudgeFn    = uintptr_t (*)(void* score_state, void* logic_note,
                                         uint32_t judge_type, uint32_t early_late,
                                         int32_t hit_time_ms, int32_t extra);
using RegisterMissFn     = void (*)(void* score_state, void* logic_note);

struct InputHookState {
    std::atomic<AdvancedInputService*> instance{nullptr};
    std::atomic<void* const*> next_touch_start{nullptr};
    std::atomic<void* const*> next_touch_move{nullptr};
    std::atomic<void* const*> next_continuous{nullptr};
    std::atomic<void* const*> next_arctap_hit{nullptr};
};

InputHookState& input_hook_state() {
    static InputHookState s;
    return s;
}

template <typename Fn>
Fn load_next(const std::atomic<void* const*>& slot_atomic) noexcept {
    void* const* slot = slot_atomic.load(std::memory_order_acquire);
    if (!slot) return nullptr;
    return reinterpret_cast<Fn>(
        reinterpret_cast<const std::atomic<void*>*>(slot)->load(std::memory_order_acquire));
}

const bindings::ResolvedBindings& active_bindings() noexcept {
    if (auto* svc = input_hook_state().instance.load(std::memory_order_acquire)) {
        return svc->resolved_bindings();
    }
    return bindings::ResolvedBindings::baseline();
}

bool is_note_live_and_unjudged(const void* logic_note, const bindings::ResolvedBindings& b) noexcept {
    if (!logic_note) return false;
    const bindings::LogicNoteView nv(logic_note, b);
    return nv.active_flag() != 0 && nv.group_hidden() == 0 && nv.missed_flag() == 0 && nv.judged_flag() == 0;
}

bool is_note_unjudged_unhidden(const void* logic_note, const bindings::ResolvedBindings& b) noexcept {
    if (!logic_note) return false;
    const bindings::LogicNoteView nv(logic_note, b);
    return nv.group_hidden() == 0 && nv.missed_flag() == 0 && nv.judged_flag() == 0;
}

bool is_child_arctap_unjudged(const void* arctap,
                              const bindings::LogicArcNoteView& parent,
                              const bindings::ResolvedBindings& b) noexcept {
    if (!arctap || !parent || parent.group_hidden() != 0) return false;
    const bindings::LogicNoteView nv(arctap, b);
    if (nv.group_hidden() != 0 || nv.missed_flag() != 0 || nv.judged_flag() != 0) return false;
    return parent.active_flag() != 0 || nv.active_flag() != 0;
}

bool has_unjudged_long_note_points(const bindings::LogicLongNoteView& lnv) noexcept {
    const size_t n = lnv.judge_point_count();
    if (n == 0 || n > 4096u) return false;
    for (size_t i = 0; i < n; ++i) {
        if (lnv.judge_point_judged(i) == 0) return true;
    }
    return false;
}

void hooked_touch_start(void* game_model, void* touch, void* event) {
    if (auto* svc = input_hook_state().instance.load(std::memory_order_acquire)) {
        if (svc->should_suppress_player_gameplay_input()) {
            // Suppress only note-playfield hits during replay playback; native Cocos2d-x UI
            // (Pause button, Pause menu, Android Back key) remains completely responsive.
            return;
        }
    }
    if (auto next = load_next<TouchStartFn>(input_hook_state().next_touch_start)) {
        next(game_model, touch, event);
    }
}

void* hooked_touch_move_active(void* game_model) {
    if (auto* svc = input_hook_state().instance.load(std::memory_order_acquire)) {
        if (svc->should_suppress_player_gameplay_input()) {
            return nullptr;
        }
    }
    auto next = load_next<TouchMoveActiveFn>(input_hook_state().next_touch_move);
    void* result = next ? next(game_model) : nullptr;
    if (auto* svc = input_hook_state().instance.load(std::memory_order_acquire)) {
        svc->on_touch_move_active(game_model);
    }
    return result;
}

void hooked_continuous_update(void* game_model, void* unused) {
    if (auto* svc = input_hook_state().instance.load(std::memory_order_acquire)) {
        svc->on_continuous_update(game_model);
    }
    auto next = load_next<ContinuousUpdateFn>(input_hook_state().next_continuous);
    if (next) next(game_model, unused);
}

} // namespace

extern "C" bool ark_dispatch_arctap_hit_check(
    void* game_model, float* touch_pos, float* target_pos, int32_t is_arctap, float pad,
    const void* tap, uintptr_t caller) {
    auto next = load_next<ArcTapHitCheckFn>(input_hook_state().next_arctap_hit);
    if (!next) return false;
    if ((is_arctap & 1) != 0 && touch_pos && target_pos) {
        if (auto* svc = input_hook_state().instance.load(std::memory_order_acquire)) {
            if (auto authored = svc->authored_arctap_pad(tap, caller)) {
                const auto& b = svc->resolved_bindings();
                const auto logic_chart = game_model
                    ? bindings::GameModelView(game_model, b).logic_chart()
                    : bindings::LogicChartView(nullptr, b);
                const bool chart_honors_pad = logic_chart && logic_chart.sky_input_flip() != 0;
                if (!chart_honors_pad) {
                    float synth_touch[3] = {
                        AdvancedInputService::authored_arctap_probe_x(
                            touch_pos[0], target_pos[0], *authored, false),
                        touch_pos[1], touch_pos[2]};
                    return next(game_model, synth_touch, target_pos, is_arctap, *authored);
                }
                return next(game_model, touch_pos, target_pos, is_arctap, *authored);
            }
            float probe_x = touch_pos[0];
            if (svc->match_widened_arctap_probe(touch_pos[0], target_pos[0], probe_x)) {
                float synth_touch[3] = {probe_x, touch_pos[1], touch_pos[2]};
                return next(game_model, synth_touch, target_pos, is_arctap, pad);
            }
        }
    }
    return next(game_model, touch_pos, target_pos, is_arctap, pad);
}

AdvancedInputService::AdvancedInputService(IGameplayPort* gameplay,
                                           ISandboxIsolationPort* isolator,
                                           core::ILogger* logger)
    : gameplay_(gameplay), isolator_(isolator), logger_(logger) {
    init_exported_api_table();
}

AdvancedInputService::~AdvancedInputService() {
    uninstall();
}

void AdvancedInputService::log(ArkLogLevel level, std::string_view msg) const {
    if (logger_) logger_->log(level, "InputPipeline", msg);
}

bool AdvancedInputService::is_input_bypassed(const void* game_model) noexcept {
    if (!game_model) return true;
    return bindings::GameModelView(game_model, active_bindings()).input_bypass() != 0;
}

AdvancedInputSignatureStatus AdvancedInputService::verify_host_signatures(
    const core::IBinaryImage& image) const {
    using S = bindings::AdvancedInputSignatures;
    using NP = bindings::NotePipelineSignatures;
    core::SignatureResolver sig(image);
    AdvancedInputSignatureStatus st{};
    st.touch_start_ok       = sig.verify_entry(S::kTouchStart).has_value();
    st.touch_move_active_ok = sig.verify_entry(S::kTouchMoveActive).has_value();
    st.continuous_update_ok = sig.verify_entry(S::kContinuousUpdate).has_value();
    st.arctap_hit_check_ok  = sig.verify_entry(S::kArcTapHitCheck).has_value();
    st.tap_settle_ok        = sig.verify_entry(S::kTapSettle).has_value();
    st.score_helpers_ok     = sig.verify_entry(NP::kScoreStateRegisterJudge).has_value() &&
                              sig.verify_entry(NP::kScoreStateRegisterMiss).has_value();
    return st;
}

void AdvancedInputService::init_exported_api_table() {
    const auto input_pipeline_is_ready = []() -> bool {
        auto* svc = input_hook_state().instance.load(std::memory_order_acquire);
        return svc && svc->is_installed();
    };
    const auto input_pipeline_is_input_bypassed = [](void* gm) -> bool {
        return AdvancedInputService::is_input_bypassed(gm);
    };
    const auto input_pipeline_register_touch_move_hook = [](const char* mod, ArkActiveTouchMoveFn fn, void* ud) -> uint64_t {
        auto* svc = input_hook_state().instance.load(std::memory_order_acquire);
        return (svc && mod) ? svc->register_native_touch_move_hook(mod, fn, ud) : 0;
    };
    const auto input_pipeline_register_continuous_hook = [](const char* mod, ArkContinuousTickFn fn, void* ud) -> uint64_t {
        auto* svc = input_hook_state().instance.load(std::memory_order_acquire);
        return (svc && mod) ? svc->register_native_continuous_hook(mod, fn, ud) : 0;
    };
    const auto input_pipeline_register_gesture_rule = [](const char* mod, const ArkGestureRuleSpec* spec,
                                             ArkGestureTriggeredFn cb, void* ud) -> uint64_t {
        auto* svc = input_hook_state().instance.load(std::memory_order_acquire);
        return (svc && mod && spec) ? svc->register_native_gesture_rule(mod, *spec, cb, ud) : 0;
    };
    const auto input_pipeline_register_dynamic_area = [](const char* mod, void* note,
                                             ArkDynamicAreaEvalFn eval, void* ud) -> uint64_t {
        auto* svc = input_hook_state().instance.load(std::memory_order_acquire);
        return (svc && mod) ? svc->register_native_dynamic_area(mod, note, eval, ud) : 0;
    };
    const auto input_pipeline_set_arctap_horizontal_span = [](const char* mod, void* note, float cx, float hw) -> bool {
        auto* svc = input_hook_state().instance.load(std::memory_order_acquire);
        return svc && mod && svc->set_arctap_horizontal_span(mod, note, cx, hw);
    };
    const auto input_pipeline_set_autoplay = [](const char* mod, bool enabled, int32_t delta) -> bool {
        auto* svc = input_hook_state().instance.load(std::memory_order_acquire);
        return svc && mod && svc->set_autoplay(mod, enabled, delta);
    };
    const auto input_pipeline_set_timing_window_override = [](const char* mod, const ArkTimingWindowOverride* win) -> bool {
        auto* svc = input_hook_state().instance.load(std::memory_order_acquire);
        return svc && mod && win && svc->set_timing_window_override(mod, *win);
    };
    const auto input_pipeline_clear_timing_window_override = [](const char* mod) -> bool {
        auto* svc = input_hook_state().instance.load(std::memory_order_acquire);
        return svc && mod && svc->clear_timing_window_override(mod);
    };
    const auto input_pipeline_settle_note_judge = [](void* gm, void* note, int32_t jt, int32_t el, int32_t t) -> bool {
        auto* svc = input_hook_state().instance.load(std::memory_order_acquire);
        return svc && svc->settle_note_judge(gm, note, jt, el, t);
    };
    const auto input_pipeline_settle_note_miss = [](void* gm, void* note) -> bool {
        auto* svc = input_hook_state().instance.load(std::memory_order_acquire);
        return svc && svc->settle_note_miss(gm, note);
    };
    const auto input_pipeline_unregister_callback = [](const char* mod, uint64_t h) -> bool {
        auto* svc = input_hook_state().instance.load(std::memory_order_acquire);
        return svc && mod && svc->unregister_callback(mod, h);
    };
    const auto input_pipeline_unregister_mod = [](const char* mod) {
        if (auto* svc = input_hook_state().instance.load(std::memory_order_acquire); svc && mod) {
            svc->unregister_mod(mod);
        }
    };
    const auto input_pipeline_set_game_input_blocked = [](const char* mod, bool blocked, bool allow_ui_overlays) -> bool {
        auto* svc = input_hook_state().instance.load(std::memory_order_acquire);
        if (!svc || !mod || !mod[0]) return false;
        GameInputBlockOptions opts{};
        opts.allow_ui_overlays = allow_ui_overlays;
        return svc->set_game_input_blocked(mod, blocked, opts);
    };
    const auto input_pipeline_start_replay_playback = [](const char* mod, const ArkReplayJudgeEvent* events,
                                                         size_t count, int32_t start_ms) -> bool {
        auto* svc = input_hook_state().instance.load(std::memory_order_acquire);
        return svc && mod && svc->start_replay_playback(mod, events, count, start_ms);
    };
    const auto input_pipeline_seek_replay_playback = [](const char* mod, int32_t target_ms) -> bool {
        auto* svc = input_hook_state().instance.load(std::memory_order_acquire);
        return svc && mod && svc->seek_replay_playback(mod, target_ms);
    };
    const auto input_pipeline_stop_replay_playback = [](const char* mod) -> bool {
        auto* svc = input_hook_state().instance.load(std::memory_order_acquire);
        return svc && mod && svc->stop_replay_playback(mod);
    };

    const auto input_pipeline_restore_replay_playback = [](const char* mod, int32_t target,
                                                           const ArkReplaySeekState* state) -> bool {
        auto* svc = input_hook_state().instance.load(std::memory_order_acquire);
        return svc && mod && svc->restore_replay_playback(mod, target, state);
    };
    const auto input_pipeline_set_playfield_participants = [](const char* owner, const char* const* participants,
                                                             size_t count) -> bool {
        auto* svc = input_hook_state().instance.load(std::memory_order_acquire);
        return svc && owner && svc->set_playfield_participants(owner, participants, count);
    };
    exported_api_ = idl::make_ArkInputPipelineAPI(
        input_pipeline_is_ready,
        input_pipeline_is_input_bypassed,
        input_pipeline_register_touch_move_hook,
        input_pipeline_register_continuous_hook,
        input_pipeline_register_gesture_rule,
        input_pipeline_register_dynamic_area,
        input_pipeline_set_arctap_horizontal_span,
        input_pipeline_set_autoplay,
        input_pipeline_set_timing_window_override,
        input_pipeline_clear_timing_window_override,
        input_pipeline_settle_note_judge,
        input_pipeline_settle_note_miss,
        input_pipeline_unregister_callback,
        input_pipeline_unregister_mod,
        input_pipeline_set_game_input_blocked,
        input_pipeline_start_replay_playback,
        input_pipeline_seek_replay_playback,
        input_pipeline_stop_replay_playback,
        input_pipeline_restore_replay_playback,
        input_pipeline_set_playfield_participants);
}

bool AdvancedInputService::export_to_mod_bus(core::ModBus& mod_bus) {
    input_hook_state().instance.store(this, std::memory_order_release);
    mod_bus_ = &mod_bus;
    return idl::export_api(*mod_bus_, exported_api_);
}

bool AdvancedInputService::install(const core::IBinaryImage& image,
                                   core::NativeHookRegistry& registry,
                                   core::ModBus* mod_bus) {
    if (installed_) return true;

    bindings_.set_from_image(image);
    using S = bindings::AdvancedInputSignatures;
    using NP = bindings::NotePipelineSignatures;
    core::SignatureResolver sig(image);
    auto resolve_entry = [&](const core::VerifiedEntry& entry) -> std::optional<uintptr_t> {
        if (auto a = registry.resolve_verified_entry(entry)) return a;
        return sig.verify_entry(entry);
    };
    if (auto a = resolve_entry(NP::kScoreStateRegisterJudge)) register_judge_addr_ = *a;
    if (auto a = resolve_entry(NP::kScoreStateRegisterMiss)) register_miss_addr_ = *a;
    if (auto a = resolve_entry(S::kArcTapJudgeCallSite)) arctap_judge_return_ = *a + 16;

    auto& st = input_hook_state();
    st.instance.store(this, std::memory_order_release);

    if (mod_bus) {
        (void)export_to_mod_bus(*mod_bus);
    }

    if (!registry.is_inline_hooking_available()) {
        return false;
    }

    registry_ = &registry;
    constexpr std::string_view kOwner = "ark:input_pipeline";
    constexpr int32_t kPrio = 400;

    ArkHookResult res{};
    if (registry.hook_inline_verified(kOwner, S::kTouchStart,
                                      reinterpret_cast<void*>(&hooked_touch_start),
                                      kPrio, &res)) {
        st.next_touch_start.store(res.next_fn_slot, std::memory_order_release);
        hook_handles_.push_back(res.handle);
        touch_start_hooked_ = true;
    }
    if (registry.hook_inline_verified(kOwner, S::kTouchMoveActive,
                                      reinterpret_cast<void*>(&hooked_touch_move_active),
                                      kPrio, &res)) {
        st.next_touch_move.store(res.next_fn_slot, std::memory_order_release);
        hook_handles_.push_back(res.handle);
        touch_move_hooked_ = true;
    }
    if (registry.hook_inline_verified(kOwner, S::kContinuousUpdate,
                                      reinterpret_cast<void*>(&hooked_continuous_update),
                                      kPrio, &res)) {
        st.next_continuous.store(res.next_fn_slot, std::memory_order_release);
        hook_handles_.push_back(res.handle);
        continuous_hooked_ = true;
    }
    if (registry.hook_inline_verified(kOwner, S::kArcTapHitCheck,
                                      reinterpret_cast<void*>(&bindings::arctap_hit_check_entry),
                                      kPrio, &res)) {
        st.next_arctap_hit.store(res.next_fn_slot, std::memory_order_release);
        hook_handles_.push_back(res.handle);
        arctap_hit_hooked_ = true;
    }

    installed_ = touch_start_hooked_ || touch_move_hooked_ || continuous_hooked_ || arctap_hit_hooked_;
    log(ARK_LOG_INFO,
        "Installed M5.2 advanced input pipeline: touch_start=" +
            std::string(touch_start_hooked_ ? "1" : "0") +
            " touch_move=" + (touch_move_hooked_ ? "1" : "0") +
            " continuous=" + (continuous_hooked_ ? "1" : "0") +
            " arctap_hit=" + (arctap_hit_hooked_ ? "1" : "0") +
            " judge_fn=" + (register_judge_addr_ != 0 ? "1" : "0") +
            " miss_fn=" + (register_miss_addr_ != 0 ? "1" : "0"));
    return installed_;
}

void AdvancedInputService::uninstall() {
    if (mod_bus_) {
        idl::unexport_api(*mod_bus_, exported_api_);
        mod_bus_ = nullptr;
    }
    if (registry_) {
        for (uint64_t h : hook_handles_) {
            registry_->unhook(h);
        }
        hook_handles_.clear();
        registry_ = nullptr;
    }
    installed_ = false;
    touch_start_hooked_ = false;
    touch_move_hooked_ = false;
    continuous_hooked_ = false;
    arctap_hit_hooked_ = false;

    auto& st = input_hook_state();
    AdvancedInputService* expected = this;
    if (st.instance.compare_exchange_strong(expected, nullptr, std::memory_order_acq_rel)) {
        st.next_touch_start.store(nullptr, std::memory_order_release);
        st.next_touch_move.store(nullptr, std::memory_order_release);
        st.next_continuous.store(nullptr, std::memory_order_release);
        st.next_arctap_hit.store(nullptr, std::memory_order_release);
    }
}

void AdvancedInputService::set_sandbox_mode(ArkSandboxMode mode) noexcept {
    std::lock_guard lock(mutex_);
    sandbox_mode_ = mode;
    if (isolator_) isolator_->set_playfield_controlled(mode == ARK_SANDBOX_OFFLINE && replay_playback_active_);
    refresh_gameplay_input_suppression_locked();
}

bool AdvancedInputService::set_game_input_blocked(std::string_view mod_id,
                                                  bool blocked,
                                                  GameInputBlockOptions opts) {
    if (mod_id.empty() || !touch_router_ || (blocked && isolator_ && isolator_->is_playfield_controlled())) return false;
    return touch_router_->set_game_input_blocked(mod_id, blocked, opts);
}

bool AdvancedInputService::is_game_input_blocked() const {
    return touch_router_ && touch_router_->is_game_input_blocked();
}

AdvancedInputStatus AdvancedInputService::status() const {
    std::lock_guard lock(mutex_);
    AdvancedInputStatus st{};
    st.installed = installed_;
    st.touch_start_hooked = touch_start_hooked_;
    st.touch_move_hooked = touch_move_hooked_;
    st.continuous_hooked = continuous_hooked_;
    st.arctap_hit_hooked = arctap_hit_hooked_;
    st.autoplay_active = !autoplay_mods_.empty();
    st.replay_playback_active = replay_playback_active_;
    st.timing_override_active = !timing_overrides_.empty();
    st.gesture_rule_count = gesture_rules_.size();
    st.dynamic_area_count = dynamic_areas_.size();
    st.touch_move_hook_count = touch_move_hooks_.size();
    st.continuous_hook_count = continuous_hooks_.size();
    return st;
}

uint64_t AdvancedInputService::register_native_touch_move_hook(std::string_view mod_id,
                                                               ArkActiveTouchMoveFn fn,
                                                               void* user_data) {
    if (mod_id.empty() || !fn) return 0;
    std::lock_guard lock(mutex_);
    const uint64_t h = next_handle_++;
    touch_move_hooks_.push_back({h, std::string(mod_id), fn, user_data, {}});
    return h;
}

uint64_t AdvancedInputService::register_native_continuous_hook(std::string_view mod_id,
                                                               ArkContinuousTickFn fn,
                                                               void* user_data) {
    if (mod_id.empty() || !fn) return 0;
    std::lock_guard lock(mutex_);
    const uint64_t h = next_handle_++;
    continuous_hooks_.push_back({h, std::string(mod_id), fn, user_data, {}});
    return h;
}

uint64_t AdvancedInputService::register_native_gesture_rule(std::string_view mod_id,
                                                            const ArkGestureRuleSpec& spec,
                                                            ArkGestureTriggeredFn on_trigger,
                                                            void* user_data) {
    if (mod_id.empty()) return 0;
    std::lock_guard lock(mutex_);
    const uint64_t h = next_handle_++;
    gesture_rules_.push_back({h, std::string(mod_id), spec, {}, on_trigger, user_data, {}, {}});
    return h;
}

uint64_t AdvancedInputService::register_native_dynamic_area(std::string_view mod_id,
                                                            void* logic_note,
                                                            ArkDynamicAreaEvalFn evaluator,
                                                            void* user_data) {
    if (mod_id.empty() || !logic_note || !evaluator) return 0;
    std::lock_guard lock(mutex_);
    if (sandbox_mode_ != ARK_SANDBOX_OFFLINE) return 0;
    if (isolator_) isolator_->latch_chart_not_saved("input_pipeline_dynamic_area");
    const uint64_t h = next_handle_++;
    dynamic_areas_.push_back({h, std::string(mod_id), logic_note, evaluator, user_data, {}, {}});
    has_dynamic_areas_.store(true, std::memory_order_release);
    return h;
}

uint64_t AdvancedInputService::register_lua_touch_move_hook(std::string_view mod_id,
                                                            LuaTouchMoveFn fn) {
    if (mod_id.empty() || !fn) return 0;
    std::lock_guard lock(mutex_);
    const uint64_t h = next_handle_++;
    touch_move_hooks_.push_back({h, std::string(mod_id), nullptr, nullptr, std::move(fn)});
    return h;
}

uint64_t AdvancedInputService::register_lua_continuous_hook(std::string_view mod_id,
                                                            LuaContinuousFn fn) {
    if (mod_id.empty() || !fn) return 0;
    std::lock_guard lock(mutex_);
    const uint64_t h = next_handle_++;
    continuous_hooks_.push_back({h, std::string(mod_id), nullptr, nullptr, std::move(fn)});
    return h;
}

uint64_t AdvancedInputService::register_lua_gesture_rule(std::string_view mod_id,
                                                         const ArkGestureRuleSpec& spec,
                                                         LuaGestureTriggerFn on_trigger,
                                                         std::function<void*()> resolve_note) {
    if (mod_id.empty()) return 0;
    std::lock_guard lock(mutex_);
    const uint64_t h = next_handle_++;
    gesture_rules_.push_back({h, std::string(mod_id), spec, {}, nullptr, nullptr,
                              std::move(on_trigger), std::move(resolve_note)});
    return h;
}

uint64_t AdvancedInputService::register_lua_dynamic_area(std::string_view mod_id,
                                                         void* logic_note,
                                                         LuaDynamicAreaFn evaluator,
                                                         std::function<void*()> resolve_note) {
    if (mod_id.empty() || (!logic_note && !resolve_note) || !evaluator) return 0;
    std::lock_guard lock(mutex_);
    if (sandbox_mode_ != ARK_SANDBOX_OFFLINE) return 0;
    if (isolator_) isolator_->latch_chart_not_saved("input_pipeline_dynamic_area");
    const uint64_t h = next_handle_++;
    dynamic_areas_.push_back({h, std::string(mod_id), logic_note, nullptr, nullptr,
                              std::move(evaluator), std::move(resolve_note)});
    has_dynamic_areas_.store(true, std::memory_order_release);
    return h;
}

bool AdvancedInputService::set_arctap_horizontal_span(std::string_view mod_id,
                                                      void* logic_arctap,
                                                      float center_x,
                                                      float half_width_px) {
    if (mod_id.empty() || !logic_arctap || !std::isfinite(center_x) ||
        !std::isfinite(half_width_px) || half_width_px < 0.0f) {
        return false;
    }
    HighRiskEditCallback hr_cb;
    {
        std::lock_guard lock(mutex_);
        hr_cb = high_risk_edit_cb_;
    }
    if (hr_cb) hr_cb(mod_id, "修改 ArcTap 判定宽度 (EDIT)");
    std::lock_guard lock(mutex_);
    if (sandbox_mode_ != ARK_SANDBOX_OFFLINE) return false;
    if (isolator_) isolator_->latch_chart_not_saved("input_pipeline_arctap_span");
    arctap_spans_[logic_arctap] = ArcTapSpanEntry{std::string(mod_id), center_x, half_width_px};
    has_arctap_spans_.store(true, std::memory_order_release);
    return true;
}

std::optional<float> AdvancedInputService::authored_arctap_pad(const void* tap, uintptr_t caller) const {
    if (!tap || caller != arctap_judge_return_ || !chart_pipeline_) return std::nullopt;
    const auto width = chart_pipeline_->authored_arctap_width(tap);
    if (!width) return std::nullopt;
    return *width * (212.0f / 446.25f);
}

float AdvancedInputService::widened_probe_x(float touch_x, float target_x,
                                            float center_x, float half_width_px) noexcept {
    if (!std::isfinite(touch_x) || !std::isfinite(target_x) ||
        !std::isfinite(center_x) || !std::isfinite(half_width_px) || half_width_px <= 0.0f) {
        return touch_x;
    }
    const float clamped = std::clamp(touch_x, center_x - half_width_px, center_x + half_width_px);
    return target_x + (touch_x - clamped);
}

float AdvancedInputService::authored_arctap_half_width(float width_px, float cam_scale) noexcept {
    return IGameplayInputDelegate::authored_arctap_half_width(width_px, cam_scale);
}

float AdvancedInputService::authored_arctap_probe_x(float touch_x, float target_x,
                                                    float authored_pad,
                                                    bool chart_honors_pad) noexcept {
    if (chart_honors_pad || !std::isfinite(touch_x) || !std::isfinite(target_x) ||
        !std::isfinite(authored_pad) || authored_pad < 0.0f) {
        return touch_x;
    }
    // When [LogicChart+0x110]==0, native 0x8B9078 ignores `pad` (s0) and hardcodes w24=212
    // (half-width = 302 * cam_scale). Scaling (touch_x - target_x) by 302 / (90 + trunc(pad))
    // reproduces the exact authored half-width for any cam_scale (widening and narrowing alike).
    const float desired_half = 90.0f + std::trunc(authored_pad);
    const float stock_half = bindings::GameplayConstants::kWorldArcTapHalfWidth;
    return target_x + (touch_x - target_x) * (stock_half / desired_half);
}

bool AdvancedInputService::match_widened_arctap_probe(float touch_x, float target_x,
                                                      float& out_probe_x) const noexcept {
    if (!has_arctap_spans_.load(std::memory_order_acquire)) return false;
    std::lock_guard lock(mutex_);
    if (arctap_spans_.empty()) return false;
    bool matched = false;
    float best_center = target_x;
    float best_half = 0.0f;
    for (const auto& [_, entry] : arctap_spans_) {
        if (std::fabs(target_x - entry.center_x) <= 2.0f && entry.half_width_px > best_half) {
            matched = true;
            best_center = entry.center_x;
            best_half = entry.half_width_px;
        }
    }
    if (!matched) return false;
    out_probe_x = widened_probe_x(touch_x, target_x, best_center, best_half);
    return true;
}

std::optional<std::pair<float, float>> AdvancedInputService::arctap_span_for(
    const void* logic_arctap) const {
    if (!logic_arctap) return std::nullopt;
    std::lock_guard lock(mutex_);
    auto it = arctap_spans_.find(logic_arctap);
    if (it == arctap_spans_.end()) return std::nullopt;
    return std::make_pair(it->second.center_x, it->second.half_width_px);
}

bool AdvancedInputService::set_autoplay(std::string_view mod_id, bool enabled, int32_t target_delta_ms) {
    if (mod_id.empty()) return false;
    if (enabled) {
        HighRiskEditCallback hr_cb;
        {
            std::lock_guard lock(mutex_);
            hr_cb = high_risk_edit_cb_;
        }
        if (hr_cb) hr_cb(mod_id, "启用自动游玩/判定注入 (EDIT)");
    }
    std::lock_guard lock(mutex_);
    if (enabled) {
        if (sandbox_mode_ != ARK_SANDBOX_OFFLINE) return false;
        autoplay_mods_[std::string(mod_id)] = std::clamp(target_delta_ms, -100, 100);
        if (isolator_) isolator_->latch_chart_not_saved("input_pipeline_autoplay");
    } else {
        autoplay_mods_.erase(std::string(mod_id));
    }
    return true;
}

void AdvancedInputService::resync_replay_cursors_locked(int32_t target_ms) {
    replay_point_consumed_.assign(replay_point_events_.size(), 0u);
    if (target_ms > 0) {
        for (size_t i = 0; i < replay_point_events_.size(); ++i) {
            if (replay_point_events_[i].time_ms < target_ms) {
                replay_point_consumed_[i] = 1u;
            }
        }
    }
    have_replay_clock_ = false;
    last_replay_clock_ms_ = target_ms;
}

bool AdvancedInputService::start_replay_playback(std::string_view mod_id,
                                                 const ArkReplayJudgeEvent* events,
                                                 size_t count,
                                                 int32_t start_ms) {
    if (mod_id.empty() || (count > 0 && !events) || count > 200000u) return false;
    std::lock_guard lock(mutex_);
    if (sandbox_mode_ != ARK_SANDBOX_OFFLINE || replay_playback_active_) return false;
    if (isolator_) {
        isolator_->set_playfield_participants({std::string(mod_id)});
        isolator_->latch_chart_not_saved("input_pipeline_controller");
    }

    replay_point_events_.clear();
    replay_long_events_.clear();
    replay_point_events_.reserve(count);
    replay_long_events_.reserve(count / 2u);
    for (size_t i = 0; i < count; ++i) {
        const auto& ev = events[i];
        if (ev.note_kind == static_cast<uint8_t>(NoteKind::Hold) ||
            ev.note_kind == static_cast<uint8_t>(NoteKind::Arc)) {
            replay_long_events_.push_back(ev);
        } else {
            replay_point_events_.push_back(ev);
        }
    }
    std::stable_sort(replay_point_events_.begin(), replay_point_events_.end(),
                     [](const ArkReplayJudgeEvent& a, const ArkReplayJudgeEvent& b) {
                         if (a.time_ms != b.time_ms) return a.time_ms < b.time_ms;
                         return a.note_time_ms < b.note_time_ms;
                     });
    std::stable_sort(replay_long_events_.begin(), replay_long_events_.end(),
                     [](const ArkReplayJudgeEvent& a, const ArkReplayJudgeEvent& b) {
                         if (a.note_time_ms != b.note_time_ms) return a.note_time_ms < b.note_time_ms;
                         return a.time_ms < b.time_ms;
                     });

    replay_playback_active_ = true;
    if (isolator_) isolator_->set_playfield_controlled(true);
    replay_session_latched_ = true;
    replay_owner_mod_ = std::string(mod_id);
    replay_start_ms_ = start_ms;
    resync_replay_cursors_locked(start_ms);
    refresh_gameplay_input_suppression_locked();
    return true;
}

bool AdvancedInputService::seek_replay_playback(std::string_view mod_id, int32_t target_ms) {
    if (mod_id.empty()) return false;
    std::lock_guard lock(mutex_);
    if (!replay_playback_active_ || replay_owner_mod_ != mod_id) return false;
    replay_start_ms_ = target_ms;
    resync_replay_cursors_locked(target_ms);
    return true;
}

bool AdvancedInputService::restore_replay_playback(std::string_view mod_id, int32_t target_ms,
                                                   const ArkReplaySeekState* state) {
    std::vector<ArkReplayJudgeEvent> boundary;
    {
        std::lock_guard lock(mutex_);
        if (sandbox_mode_ != ARK_SANDBOX_OFFLINE || !replay_playback_active_ ||
            replay_owner_mod_ != mod_id || target_ms < 0) return false;
        for (const auto& ev : replay_point_events_) {
            if ((ev.time_ms <= target_ms) != (ev.note_time_ms <= target_ms)) boundary.push_back(ev);
        }
    }
    if (gameplay_ && gameplay_->is_active() && !gameplay_->seek_replay_to_ms(target_ms, state, boundary)) {
        return false;
    }
    const int32_t next_ms = target_ms < std::numeric_limits<int32_t>::max() ? target_ms + 1 : target_ms;
    return seek_replay_playback(mod_id, next_ms);
}

bool AdvancedInputService::set_playfield_participants(std::string_view owner,
                                                      const char* const* participants, size_t count) {
    if (!isolator_ || count > 32 || (count && !participants)) return false;
    std::lock_guard lock(mutex_);
    if (!replay_playback_active_ || replay_owner_mod_ != owner) return false;
    std::vector<std::string> allowed{std::string(owner)};
    for (size_t i = 0; i < count; ++i) {
        if (!participants[i] || !participants[i][0]) return false;
        allowed.emplace_back(participants[i]);
    }
    isolator_->set_playfield_participants(std::move(allowed));
    return true;
}

bool AdvancedInputService::stop_replay_playback(std::string_view mod_id) {
    if (mod_id.empty()) return false;
    std::lock_guard lock(mutex_);
    if (!replay_playback_active_ || replay_owner_mod_ != mod_id) return false;
    replay_playback_active_ = false;
    if (isolator_) isolator_->set_playfield_controlled(false);
    replay_session_latched_ = false;
    have_replay_clock_ = false;
    last_replay_clock_ms_ = 0;
    replay_start_ms_ = 0;
    replay_owner_mod_.clear();
    replay_point_events_.clear();
    replay_point_consumed_.clear();
    replay_long_events_.clear();
    refresh_gameplay_input_suppression_locked();
    return true;
}

bool AdvancedInputService::set_timing_window_override(std::string_view mod_id,
                                                      const ArkTimingWindowOverride& win) {
    if (mod_id.empty() || win.max_pure_ms < 0 || win.pure_ms < win.max_pure_ms ||
        win.far_ms < win.pure_ms || win.lost_ms < win.far_ms) {
        return false;
    }
    HighRiskEditCallback hr_cb;
    {
        std::lock_guard lock(mutex_);
        hr_cb = high_risk_edit_cb_;
    }
    if (hr_cb) hr_cb(mod_id, "修改音符判定窗口 (EDIT)");
    std::lock_guard lock(mutex_);
    if (sandbox_mode_ != ARK_SANDBOX_OFFLINE) return false;
    timing_overrides_[std::string(mod_id)] = win;
    if (isolator_) isolator_->latch_chart_not_saved("input_pipeline_timing_windows");
    return true;
}

bool AdvancedInputService::clear_timing_window_override(std::string_view mod_id) {
    if (mod_id.empty()) return false;
    std::lock_guard lock(mutex_);
    return timing_overrides_.erase(std::string(mod_id)) > 0;
}

std::optional<ArkTimingWindowOverride> AdvancedInputService::active_timing_window_override() const {
    std::lock_guard lock(mutex_);
    if (replay_playback_active_) {
        for (const auto& [owner, timing] : timing_overrides_) {
            if (isolator_ && isolator_->allows_playfield_mutation(owner)) return timing;
        }
        return std::nullopt;
    }
    if (timing_overrides_.empty()) return std::nullopt;
    return timing_overrides_.begin()->second;
}

bool AdvancedInputService::resolve_now_ms(void* game_model, int32_t& out_ms) const noexcept {
    if (game_model) {
        if (const auto tl = bindings::GameModelView(game_model, bindings_.get()).timeline()) {
            out_ms = tl.effective_time_ms();
            return true;
        }
    }
    if (gameplay_ && gameplay_->is_active()) {
        out_ms = gameplay_->current_time_ms();
        return true;
    }
    return false;
}

bool AdvancedInputService::settle_note_judge_internal(void* game_model,
                                                      void* logic_note,
                                                      int32_t judge_type,
                                                      int32_t early_late,
                                                      int32_t hit_time_ms,
                                                      bool allow_inactive_child) const {
    if (!game_model || !logic_note || !register_judge_addr_) return false;
    {
        std::lock_guard lock(mutex_);
        if (sandbox_mode_ != ARK_SANDBOX_OFFLINE) return false;
    }
    const auto& b = bindings_.get();
    const bool eligible = allow_inactive_child
        ? is_note_unjudged_unhidden(logic_note, b)
        : is_note_live_and_unjudged(logic_note, b);
    if (is_input_bypassed(game_model) || !eligible) return false;
    if (isolator_) isolator_->latch_chart_not_saved("input_pipeline_settle_judge");

    const bindings::GameModelView gm(game_model, b);
    void* score_state = gm.score_state().raw();
    void* delegate = gm.delegate();
    if (!score_state || !delegate) return false;

    reinterpret_cast<RegisterJudgeFn>(register_judge_addr_)(
        score_state, logic_note,
        static_cast<uint32_t>(std::clamp(judge_type, 0, 3)),
        static_cast<uint32_t>(std::clamp(early_late, 0, 2)),
        hit_time_ms, -1);

    const bindings::LogicNoteView nview(logic_note, b);
    const uint8_t done = nview.missed_flag() | nview.judged_flag();
    if (!done) return false;

    using OnJudgedFn = void (*)(void*, void*, uint32_t, uint32_t);
    if (auto fn = bindings::detail::vslot_fn<OnJudgedFn>(delegate, b.gameplay.model_delegate_note_judged_slot)) {
        fn(delegate, logic_note,
           static_cast<uint32_t>(std::clamp(judge_type, 0, 3)),
           static_cast<uint32_t>(std::clamp(early_late, 0, 2)));
    }
    return true;
}

bool AdvancedInputService::settle_note_judge(void* game_model,
                                             void* logic_note,
                                             int32_t judge_type,
                                             int32_t early_late,
                                             int32_t hit_time_ms) const {
    if (isolator_ && isolator_->is_playfield_controlled()) return false;
    return settle_note_judge_internal(game_model, logic_note, judge_type, early_late, hit_time_ms, false);
}

bool AdvancedInputService::settle_note_miss_internal(void* game_model,
                                                     void* logic_note,
                                                     bool allow_inactive_child,
                                                     int32_t direction) const {
    if (!game_model || !logic_note || !register_miss_addr_) return false;
    {
        std::lock_guard lock(mutex_);
        if (sandbox_mode_ != ARK_SANDBOX_OFFLINE) return false;
    }
    const auto& b = bindings_.get();
    const bool eligible = allow_inactive_child
        ? is_note_unjudged_unhidden(logic_note, b)
        : is_note_live_and_unjudged(logic_note, b);
    if (is_input_bypassed(game_model) || !eligible) return false;
    if (isolator_) isolator_->latch_chart_not_saved("input_pipeline_settle_miss");

    const bindings::GameModelView gm(game_model, b);
    void* score_state = gm.score_state().raw();
    void* delegate = gm.delegate();
    if (!score_state || !delegate) return false;

    reinterpret_cast<RegisterMissFn>(register_miss_addr_)(score_state, logic_note);
    using C = bindings::GameplayConstants;
    if (direction == C::kEarlyLateEarly) {
        using OnJudgedFn = void (*)(void*, void*, uint32_t, uint32_t);
        if (auto fn = bindings::detail::vslot_fn<OnJudgedFn>(delegate, b.gameplay.model_delegate_note_judged_slot)) {
            fn(delegate, logic_note, C::kJudgeLost, C::kEarlyLateEarly);
            return true;
        }
    }
    using OnMissedFn = void (*)(void*, void*);
    if (auto fn = bindings::detail::vslot_fn<OnMissedFn>(delegate, b.gameplay.model_delegate_note_missed_slot)) {
        fn(delegate, logic_note);
    }
    return true;
}

bool AdvancedInputService::settle_note_miss(void* game_model, void* logic_note) const {
    if (isolator_ && isolator_->is_playfield_controlled()) return false;
    return settle_note_miss_internal(game_model, logic_note, false);
}

void AdvancedInputService::reset_session_state() {
    std::lock_guard lock(mutex_);
    have_clock_ = false;
    last_clock_ms_ = 0;
    have_autoplay_clock_ = false;
    last_autoplay_clock_ms_ = 0;
    autoplay_session_latched_ = false;
    replay_session_latched_ = false;
    if (replay_playback_active_) {
        resync_replay_cursors_locked(replay_start_ms_);
    }
    last_fingers_.clear();
    for (auto& g : gesture_rules_) g.state.reset();
    dynamic_areas_.clear();
    has_dynamic_areas_.store(false, std::memory_order_release);
    arctap_spans_.clear();
    has_arctap_spans_.store(false, std::memory_order_release);
}

bool AdvancedInputService::unregister_callback(std::string_view mod_id, uint64_t handle) {
    if (handle == 0) return false;
    std::lock_guard lock(mutex_);
    auto erase_from = [&](auto& vec) -> bool {
        const size_t before = vec.size();
        std::erase_if(vec, [&](const auto& e) {
            return e.handle == handle && (mod_id.empty() || e.owner_mod_id == mod_id);
        });
        return vec.size() != before;
    };
    const bool erased = erase_from(touch_move_hooks_) || erase_from(continuous_hooks_) ||
                        erase_from(gesture_rules_) || erase_from(dynamic_areas_);
    has_dynamic_areas_.store(!dynamic_areas_.empty(), std::memory_order_release);
    return erased;
}

size_t AdvancedInputService::unregister_mod(std::string_view mod_id) {
    if (mod_id.empty()) return 0;
    std::lock_guard lock(mutex_);
    size_t removed = 0;
    auto erase_mod = [&](auto& vec) {
        const size_t before = vec.size();
        std::erase_if(vec, [&](const auto& e) { return e.owner_mod_id == mod_id; });
        removed += (before - vec.size());
    };
    erase_mod(touch_move_hooks_);
    erase_mod(continuous_hooks_);
    erase_mod(gesture_rules_);
    erase_mod(dynamic_areas_);
    has_dynamic_areas_.store(!dynamic_areas_.empty(), std::memory_order_release);
    removed += autoplay_mods_.erase(std::string(mod_id));
    removed += timing_overrides_.erase(std::string(mod_id));
    if (replay_playback_active_ && replay_owner_mod_ == mod_id) {
        replay_playback_active_ = false;
        if (isolator_) isolator_->set_playfield_controlled(false);
        replay_session_latched_ = false;
        have_replay_clock_ = false;
        last_replay_clock_ms_ = 0;
        replay_start_ms_ = 0;
        replay_owner_mod_.clear();
        replay_point_events_.clear();
        replay_point_consumed_.clear();
        replay_long_events_.clear();
        refresh_gameplay_input_suppression_locked();
        ++removed;
    }
    for (auto it = arctap_spans_.begin(); it != arctap_spans_.end();) {
        if (it->second.owner_mod_id == mod_id) {
            it = arctap_spans_.erase(it);
            ++removed;
        } else {
            ++it;
        }
    }
    has_arctap_spans_.store(!arctap_spans_.empty(), std::memory_order_release);
    if (touch_router_) {
        (void)touch_router_->set_game_input_blocked(mod_id, false);
    }
    return removed;
}

void AdvancedInputService::collect_active_fingers(void* game_model,
                                                  std::vector<ArkActiveFingerSample>& out) const {
    out.clear();
    if (!game_model) return;
    const auto& b = bindings_.get();
    const bindings::GameModelView gm(game_model, b);
    const auto* begin = gm.active_touches_begin();
    const auto* end = gm.active_touches_end();
    const size_t stride = gm.active_touch_stride();
    if (!begin || !end || end <= begin || stride == 0) return;

    const size_t bytes = static_cast<size_t>(end - begin);
    if ((bytes % stride) != 0 || bytes > stride * 64u) return;

    const float win_h = gameplay_ ? gameplay_->win_size().y : 720.0f;
    const size_t count = bytes / stride;
    for (size_t i = 0; i < count; ++i) {
        const auto touch = gm.active_touch_at(i).touch();
        if (!touch) continue;
        ArkActiveFingerSample s{};
        s.touch_id = touch.id();
        s.native_touch = touch.raw();
        // cocos2d::Touch::_point (+0x1C/+0x20, Touch::getLocationInView 0x170536C) is top-down
        // design points; Camera::unproject (0x1333F60) flips Y via (win.height - y) to GL space.
        s.screen_x = touch.point_x();
        s.screen_y = touch.point_y();
        if (gameplay_ && std::isfinite(s.screen_x) && std::isfinite(s.screen_y)) {
            const float gl_y = win_h - s.screen_y;
            if (auto ray = gameplay_->unproject_screen_ray(s.screen_x, gl_y)) {
                if (std::fabs(ray->direction.z) > 1e-6f) {
                    const float tz = -ray->origin.z / ray->direction.z;
                    s.sky_x = ray->origin.x + tz * ray->direction.x;
                    s.sky_y = ray->origin.y + tz * ray->direction.y;
                    s.has_sky = (std::isfinite(s.sky_x) && std::isfinite(s.sky_y)) ? 1 : 0;
                }
                if (std::fabs(ray->direction.y) > 1e-6f) {
                    const float ty = -ray->origin.y / ray->direction.y;
                    s.ground_x = ray->origin.x + ty * ray->direction.x;
                    s.ground_z = ray->origin.z + ty * ray->direction.z;
                    s.has_ground = (std::isfinite(s.ground_x) && std::isfinite(s.ground_z)) ? 1 : 0;
                }
            }
        }
        out.push_back(s);
    }
}

std::vector<ArkActiveFingerSample> AdvancedInputService::active_fingers() const {
    std::lock_guard lock(mutex_);
    return last_fingers_;
}

void AdvancedInputService::on_touch_begin(void* game_model, int32_t touch_id, float design_x, float design_y) {
    if (!game_model || is_input_bypassed(game_model) || should_suppress_player_gameplay_input() || !gameplay_) return;
    if (!std::isfinite(design_x) || !std::isfinite(design_y)) return;

    {
        std::lock_guard lock(mutex_);
        if (gesture_rules_.empty()) return;
    }

    int32_t now_ms = 0;
    if (!resolve_now_ms(game_model, now_ms)) {
        now_ms = gameplay_->current_time_ms();
    }

    float sky_x = 0.0f, sky_y = 0.0f;
    bool has_sky = false;
    if (auto ray = gameplay_->unproject_screen_ray(design_x, design_y)) {
        if (std::fabs(ray->direction.z) > 1e-6f) {
            const float tz = -ray->origin.z / ray->direction.z;
            sky_x = ray->origin.x + tz * ray->direction.x;
            sky_y = ray->origin.y + tz * ray->direction.y;
            has_sky = std::isfinite(sky_x) && std::isfinite(sky_y);
        }
    }

    std::lock_guard lock(mutex_);
    if (have_clock_ && now_ms < last_clock_ms_) {
        for (auto& g : gesture_rules_) g.state.reset();
    }
    last_clock_ms_ = now_ms;
    have_clock_ = true;

    // Reset any rule previously armed by a recycled pointer id, then arm matching unarmed rules at touchdown.
    for (auto& g : gesture_rules_) {
        if (g.state.armed && g.state.finger_id == touch_id) {
            g.state.reset();
        }
        if (!has_sky || g.state.armed) continue;
        void* target = g.resolve_note ? g.resolve_note() : g.spec.logic_note;
        if ((g.resolve_note || target) && !is_note_live_and_unjudged(target, bindings_.get())) continue;
        const int64_t delta = static_cast<int64_t>(now_ms) - g.spec.timing_ms;
        if (delta < -g.spec.early_ms || delta > g.spec.late_ms) continue;
        if (sky_x >= g.spec.min_x && sky_x <= g.spec.max_x &&
            sky_y >= g.spec.min_y && sky_y <= g.spec.max_y) {
            g.state.armed = true;
            g.state.finger_id = touch_id;
            g.state.anchor_x = sky_x;
            g.state.anchor_y = sky_y;
        }
    }
}

void AdvancedInputService::evaluate_gestures(void* game_model, int32_t now_ms,
                                             const std::vector<ArkActiveFingerSample>& fingers) {
    struct FiredGesture {
        void* logic_note = nullptr;
        int32_t touch_id = -1;
        int32_t delta_ms = 0;
        bool auto_settle = false;
        uint8_t judge_type = 0;
        ArkGestureTriggeredFn native_cb = nullptr;
        void* user_data = nullptr;
        LuaGestureTriggerFn lua_cb;
    };
    std::vector<FiredGesture> fired;

    std::unordered_set<int32_t> present_ids;
    present_ids.reserve(fingers.size());
    for (const auto& f : fingers) present_ids.insert(f.touch_id);

    {
        std::lock_guard lock(mutex_);
        if (have_clock_ && now_ms < last_clock_ms_) {
            for (auto& g : gesture_rules_) g.state.reset();
        }
        last_clock_ms_ = now_ms;
        have_clock_ = true;

        for (auto& g : gesture_rules_) {
            void* target = g.resolve_note ? g.resolve_note() : g.spec.logic_note;
            if ((g.resolve_note || target) && !is_note_live_and_unjudged(target, bindings_.get())) {
                g.state.reset();
                continue;
            }
            if (g.state.armed && present_ids.find(g.state.finger_id) == present_ids.end()) {
                g.state.reset();
            }

            const int64_t delta = static_cast<int64_t>(now_ms) - g.spec.timing_ms;
            if (delta < -g.spec.early_ms || delta > g.spec.late_ms) continue;

            for (const auto& f : fingers) {
                if (!f.has_sky) continue;
                const bool in_box = (f.sky_x >= g.spec.min_x && f.sky_x <= g.spec.max_x &&
                                     f.sky_y >= g.spec.min_y && f.sky_y <= g.spec.max_y);
                if (!g.state.armed) {
                    if (in_box) {
                        g.state.armed = true;
                        g.state.finger_id = f.touch_id;
                        g.state.anchor_x = f.sky_x;
                        g.state.anchor_y = f.sky_y;
                    }
                    continue;
                }
                if (g.state.finger_id != f.touch_id) continue;

                const float dx = f.sky_x - g.state.anchor_x;
                const float dy = f.sky_y - g.state.anchor_y;
                const float dist = std::hypot(dx, dy);
                if (g.resolve_note ? dist <= g.spec.min_displacement : dist < g.spec.min_displacement) continue;

                bool dir_ok = true;
                const float dir_len = std::hypot(g.spec.dir_x, g.spec.dir_y);
                if (dir_len > 1e-4f && g.spec.max_angle_deg > 0.0f && g.spec.max_angle_deg < 180.0f) {
                    const float cos_a = (dx * g.spec.dir_x + dy * g.spec.dir_y) / (dist * dir_len);
                    const float min_cos = std::cos(g.spec.max_angle_deg * 3.14159265358979323846f / 180.0f);
                    dir_ok = g.resolve_note ? cos_a > min_cos : cos_a >= min_cos;
                }
                if (dir_ok) {
                    fired.push_back({target, f.touch_id, static_cast<int32_t>(delta),
                                     g.spec.auto_settle != 0, g.spec.judge_type,
                                     g.native_cb, g.user_data, g.lua_cb});
                    g.state.reset();
                    break;
                }
            }
        }
    }

    for (const auto& f : fired) {
        if (f.auto_settle && f.logic_note) {
            const int32_t el = (f.delta_ms < 0) ? 1 : (f.delta_ms > 0 ? 2 : 0);
            (void)settle_note_judge(game_model, f.logic_note, f.judge_type, el, now_ms);
        }
        if (f.native_cb) f.native_cb(game_model, f.logic_note, f.touch_id, now_ms, f.delta_ms, f.user_data);
        if (f.lua_cb) f.lua_cb(f.touch_id, now_ms, f.delta_ms);
    }
}

bool AdvancedInputService::has_dynamic_area(const void* logic_note) const {
    if (!logic_note || !has_dynamic_areas_.load(std::memory_order_acquire)) return false;
    std::vector<DynamicAreaEntry> snap;
    {
        std::lock_guard lock(mutex_);
        snap = dynamic_areas_;
    }
    for (const auto& area : snap) {
        void* resolved = area.resolve_note ? area.resolve_note() : area.logic_note;
        if (resolved == logic_note) return true;
    }
    return false;
}

bool AdvancedInputService::evaluate_dynamic_area_for_note(const void* logic_note,
                                                          int32_t now_ms,
                                                          ArkDynamicAreaBounds& out_bounds) const {
    out_bounds = {};
    if (!logic_note || !has_dynamic_areas_.load(std::memory_order_acquire)) return false;
    std::vector<DynamicAreaEntry> snap;
    {
        std::lock_guard lock(mutex_);
        snap = dynamic_areas_;
    }
    bool found_active = false;
    for (const auto& area : snap) {
        void* resolved = area.resolve_note ? area.resolve_note() : area.logic_note;
        if (resolved != logic_note) continue;
        ArkDynamicAreaBounds b{};
        bool ok = false;
        if (area.native_eval) ok = area.native_eval(resolved, now_ms, &b, area.user_data);
        else if (area.lua_eval) ok = area.lua_eval(now_ms, b);
        if (!ok || !b.active) continue;
        if (!found_active) {
            out_bounds = b;
            found_active = true;
        } else if (b.plane == out_bounds.plane) {
            out_bounds.min_x = std::min(out_bounds.min_x, b.min_x);
            out_bounds.max_x = std::max(out_bounds.max_x, b.max_x);
            out_bounds.min_v = std::min(out_bounds.min_v, b.min_v);
            out_bounds.max_v = std::max(out_bounds.max_v, b.max_v);
        }
    }
    return found_active;
}

void AdvancedInputService::evaluate_dynamic_areas(void* game_model, int32_t now_ms,
                                                  const std::vector<ArkActiveFingerSample>& fingers) {
    (void)game_model;
    if (!has_dynamic_areas_.load(std::memory_order_acquire)) return;
    std::vector<DynamicAreaEntry> snap;
    {
        std::lock_guard lock(mutex_);
        snap = dynamic_areas_;
    }
    if (snap.empty()) return;

    const auto& b = bindings_.get();
    std::unordered_map<void*, bool> note_held;
    for (const auto& area : snap) {
        void* note = area.resolve_note ? area.resolve_note() : area.logic_note;
        if (!note) continue;
        ArkDynamicAreaBounds bounds{};
        bool ok = false;
        if (area.native_eval) ok = area.native_eval(note, now_ms, &bounds, area.user_data);
        else if (area.lua_eval) ok = area.lua_eval(now_ms, bounds);
        if (!ok || !bounds.active) continue;

        auto& held = note_held[note];
        if (held) continue;
        for (const auto& f : fingers) {
            if (bounds.plane == 1) {
                if (f.has_sky && f.sky_x >= bounds.min_x && f.sky_x <= bounds.max_x &&
                    f.sky_y >= bounds.min_v && f.sky_y <= bounds.max_v) {
                    held = true;
                    break;
                }
            } else {
                if (f.has_ground && f.ground_x >= bounds.min_x && f.ground_x <= bounds.max_x &&
                    f.ground_z >= bounds.min_v && f.ground_z <= bounds.max_v) {
                    held = true;
                    break;
                }
            }
        }
    }
    for (const auto& [note, held] : note_held) {
        // Only write LogicLongNoteBase fields (+0x5C/+0x5D/+0xA0) on Hold/Arc notes
        // (dynamic_area can also supply mirrored bounds for Tap notes without long-note flags).
        const NoteKind nk = gameplay_ ? gameplay_->classify_note(note) : NoteKind::Hold;
        if (nk == NoteKind::Tap || nk == NoteKind::ArcTap || nk == NoteKind::Flick) continue;

        const bindings::LogicLongNoteView ln(note, b);
        const uint8_t flag = held ? 1 : 0;
        if (nk == NoteKind::Hold && held) {
            const uint8_t prev_touched = ln.hold_touched_flag();
            ln.set_hold_touched_flag(1);
            if (prev_touched == 0 && installed_) {
                (void)ln.try_on_held_vcall(0, now_ms);
            }
        }
        // Authoritatively drive LogicLongNoteBase held flags through ContinuousUpdate (0xCEA488),
        // clearing any false ground-carrier hold when the finger leaves the dynamic area or lifts.
        ln.set_held_flag0(flag);
        ln.set_held_flag1(flag);
    }
}

int32_t AdvancedInputService::compute_autoplay_window_ms(int32_t tick_dt_ms, float rate) noexcept {
    const float safe_rate = std::isfinite(rate) ? std::clamp(rate, 0.25f, 2.0f) : 1.0f;
    const int32_t safe_dt = std::clamp(tick_dt_ms, 8, 120);
    const int32_t dynamic = static_cast<int32_t>(std::ceil(static_cast<double>(safe_dt) * safe_rate * 1.5));
    return std::clamp(std::max(35, dynamic), 35, 160);
}

void AdvancedInputService::tick_autoplay(void* game_model, int32_t now_ms) {
    bool active = false;
    bool need_latch = false;
    int32_t target_delta = 0;
    int32_t tick_dt_ms = 17;
    {
        std::lock_guard lock(mutex_);
        if (sandbox_mode_ == ARK_SANDBOX_OFFLINE && !autoplay_mods_.empty()) {
            active = true;
            target_delta = autoplay_mods_.begin()->second;
            if (have_autoplay_clock_ && now_ms >= last_autoplay_clock_ms_) {
                tick_dt_ms = std::clamp(now_ms - last_autoplay_clock_ms_, 8, 120);
            }
            last_autoplay_clock_ms_ = now_ms;
            have_autoplay_clock_ = true;
            if (!autoplay_session_latched_) {
                autoplay_session_latched_ = true;
                need_latch = true;
            }
        }
    }
    if (!active || !game_model || is_input_bypassed(game_model)) return;
    if (need_latch && isolator_) {
        isolator_->latch_chart_not_saved("input_pipeline_autoplay");
    }

    // now_ms advance already reflects playback rate; widen tolerance dynamically on high rates or frame drops.
    const int32_t hit_window_ms = compute_autoplay_window_ms(tick_dt_ms, 1.0f);
    const int32_t tail_grace_ms = std::max<int32_t>(16, hit_window_ms);

    const auto& b = bindings_.get();
    using C = bindings::GameplayConstants;
    const bindings::GameModelView gm(game_model, b);
    auto** begin = gm.notes_begin();
    auto** end = gm.notes_end();
    if (!begin || !end || end <= begin) return;
    const size_t count = static_cast<size_t>(end - begin);
    if (count > 20000u) return;

    // Require GameplayContext RTTI note classification to avoid corrupting LogicCameraControl /
    // LogicSceneControl entries in GameModel->notes (offset +0x5c collides with SceneControl::type!).
    if (!gameplay_) return;

    std::unordered_set<void*> all_arc_groups;
    std::unordered_set<void*> active_arc_groups;

    for (size_t i = 0; i < count; ++i) {
        void* note = begin[i];
        if (!note) continue;
        const NoteKind kind = gameplay_->classify_note(note);
        if (kind == NoteKind::Unknown) continue;

        // Always settle child LogicArcTapNotes carried by both solid arcs and void skylines.
        // Arcaea's continuous_update checks active_flag only on the parent arc, never on child arctaps.
        if (kind == NoteKind::Arc) {
            const bindings::LogicArcNoteView aview(note, b);
            auto* at_begin = aview.arctaps_begin();
            auto* at_end = aview.arctaps_end();
            if (at_begin && at_end && at_end > at_begin && static_cast<size_t>(at_end - at_begin) <= 4096u) {
                for (auto* it = at_begin; it != at_end; ++it) {
                    void* arctap = *it;
                    if (!is_child_arctap_unjudged(arctap, aview, b)) continue;
                    const int32_t t_ms = bindings::LogicNoteView(arctap, b).start_time_ms();
                    if (now_ms >= t_ms + target_delta && now_ms <= t_ms + target_delta + hit_window_ms) {
                        (void)settle_note_judge_internal(
                            game_model, arctap, C::kJudgeMaxPure, C::kEarlyLateNone, now_ms, true);
                    }
                }
            }
            // Skip void/skyline traces (only solid arcs carry held-state flags and clip meshes).
            if (aview.void_type() != 0) continue;
        }

        if (!is_note_live_and_unjudged(note, b)) continue;
        const bindings::LogicLongNoteView lnv(note, b);
        const int32_t start_ms = lnv.start_time_ms();
        const int32_t end_ms = lnv.end_time_ms();
        if (kind == NoteKind::Hold) {
            const bool within_body = (now_ms >= start_ms + target_delta - 10) &&
                                     (now_ms <= end_ms ||
                                      (now_ms <= end_ms + tail_grace_ms && has_unjudged_long_note_points(lnv)));
            if (within_body) {
                const uint8_t prev_touched = lnv.hold_touched_flag();
                // RenderHoldNote::update clamps the head at Z=0 (judgement line) only once hold_touched_flag != 0.
                lnv.set_hold_touched_flag(1);
                if (prev_touched == 0 && installed_) {
                    (void)lnv.try_on_held_vcall(0, now_ms);
                }
                lnv.set_held_flag0(1);
                lnv.set_held_flag1(1);
            } else if (now_ms > end_ms && now_ms <= end_ms + tail_grace_ms && lnv.hold_touched_flag() == 0) {
                lnv.set_hold_touched_flag(1);
            }
        } else if (kind == NoteKind::Arc) {
            const bindings::LogicArcNoteView aview(note, b);
            const auto grp = aview.arc_group();
            if (grp) all_arc_groups.insert(grp.raw());

            const bool is_slam = (end_ms <= start_ms);
            const int32_t active_start = start_ms + target_delta - 10;
            const bool active_arc = is_slam
                ? (now_ms >= active_start && now_ms <= start_ms + target_delta + tail_grace_ms)
                : (now_ms >= active_start &&
                   (now_ms <= end_ms + 10 ||
                    (now_ms <= end_ms + tail_grace_ms && has_unjudged_long_note_points(aview))));

            if (active_arc) {
                aview.set_held_flag0(1);
                aview.set_held_flag1(1);
                // Enable RenderArcNote::clipMesh (vtable slot 166) so the arc clips cleanly at the judgement line.
                if (installed_) {
                    if (const auto rn = aview.render_note()) {
                        (void)rn.try_enable_arc_clip_vcall();
                    }
                }
                aview.clear_color_red_tint();
                // Drive the shared LogicArcGroup so all connected segments light up as one unified chain.
                if (grp) {
                    active_arc_groups.insert(grp.raw());
                    grp.set_lock_flag0(1);
                    grp.set_lock_flag2(1);
                    grp.set_lock_expire_ms_f(static_cast<float>(now_ms) + 500.0f);
                }
            } else if (now_ms > end_ms + 10 && installed_) {
                if (const auto rn = aview.render_note()) {
                    (void)rn.try_enable_arc_clip_vcall();
                }
            }
        } else if (kind == NoteKind::Tap || kind == NoteKind::ArcTap || kind == NoteKind::Flick) {
            if (now_ms >= start_ms + target_delta && now_ms <= start_ms + target_delta + hit_window_ms) {
                (void)settle_note_judge_internal(
                    game_model, note, C::kJudgeMaxPure, C::kEarlyLateNone, now_ms, false);
            }
        }
    }

    for (void* grp_ptr : all_arc_groups) {
        if (active_arc_groups.find(grp_ptr) == active_arc_groups.end()) {
            bindings::LogicArcGroupView(grp_ptr, b).set_lock_flag2(0);
        }
    }
}

void AdvancedInputService::tick_replay_playback(void* game_model, int32_t now_ms) {
    bool active = false;
    bool need_latch = false;
    int32_t tick_dt_ms = 17;
    std::vector<ArkReplayJudgeEvent> point_events;
    std::vector<uint8_t> point_consumed;
    std::vector<ArkReplayJudgeEvent> long_events;
    {
        std::lock_guard lock(mutex_);
        if (sandbox_mode_ == ARK_SANDBOX_OFFLINE && replay_playback_active_) {
            active = true;
            if (have_replay_clock_) {
                if (now_ms + 250 < last_replay_clock_ms_) {
                    resync_replay_cursors_locked(now_ms);
                } else if (now_ms >= last_replay_clock_ms_) {
                    tick_dt_ms = std::clamp(now_ms - last_replay_clock_ms_, 8, 120);
                }
            }
            last_replay_clock_ms_ = now_ms;
            have_replay_clock_ = true;
            if (!replay_session_latched_) {
                replay_session_latched_ = true;
                need_latch = true;
            }
            point_events = replay_point_events_;
            point_consumed = replay_point_consumed_;
            long_events = replay_long_events_;
        }
    }
    if (!active || !game_model || is_input_bypassed(game_model) || !gameplay_) return;
    if (need_latch && isolator_) {
        isolator_->latch_chart_not_saved("input_pipeline_controller");
    }

    const int32_t tail_grace_ms = std::max<int32_t>(24, compute_autoplay_window_ms(tick_dt_ms, 1.0f));
    const auto& b = bindings_.get();
    using C = bindings::GameplayConstants;
    const bindings::GameModelView gm(game_model, b);
    auto** begin = gm.notes_begin();
    auto** end = gm.notes_end();
    if (!begin || !end || end <= begin) return;
    const size_t count = static_cast<size_t>(end - begin);
    if (count > 20000u) return;

    auto read_note_lane = [&](void* note_ptr) noexcept -> int32_t {
        if (const auto pos = bindings::LogicNoteView(note_ptr, b).start_pos()) {
            const float l = pos.lane();
            return std::isfinite(l) ? static_cast<int32_t>(std::lround(l)) : -1;
        }
        return -1;
    };

    struct PointCandidate {
        void* ptr = nullptr;
        NoteKind kind = NoteKind::Unknown;
        int32_t start_ms = 0;
        int32_t lane = -1;
        bool is_child_arctap = false;
        bool used = false;
    };
    std::vector<PointCandidate> point_cands;
    std::unordered_set<void*> all_arc_groups;
    std::unordered_set<void*> active_arc_groups;

    // Helper: decide whether a recorded Hold or solid Arc should be held right now.
    auto should_hold_recorded_long = [&](NoteKind kind,
                                         const bindings::LogicLongNoteView& lnv,
                                         int32_t start_ms,
                                         int32_t end_ms,
                                         int32_t note_lane) -> bool {
        if (long_events.empty()) return false;
        const uint8_t kind_u8 = static_cast<uint8_t>(kind);
        // Binary search into sorted long_events by note_time_ms in [start_ms - 5, start_ms + 5].
        auto it = std::lower_bound(long_events.begin(), long_events.end(), start_ms - 5,
                                   [](const ArkReplayJudgeEvent& e, int32_t t) { return e.note_time_ms < t; });
        std::vector<const ArkReplayJudgeEvent*> exact_lane_evs;
        std::vector<const ArkReplayJudgeEvent*> any_lane_evs;
        for (; it != long_events.end() && it->note_time_ms <= start_ms + 5; ++it) {
            if (it->note_kind != kind_u8) continue;
            any_lane_evs.push_back(&(*it));
            if (it->lane == note_lane) exact_lane_evs.push_back(&(*it));
        }
        const auto& matched = !exact_lane_evs.empty() ? exact_lane_evs : any_lane_evs;
        if (matched.empty()) return false;

        const size_t jp_count = lnv.judge_point_count();
        if (jp_count > 0 && jp_count <= 4096u) {
            size_t next_k = jp_count;
            for (size_t k = 0; k < jp_count; ++k) {
                if (lnv.judge_point_judged(k) == 0) {
                    next_k = k;
                    break;
                }
            }
            if (next_k >= jp_count) return false;
            const int32_t jp_time = lnv.judge_point_time(next_k);
            const int32_t engage_at = std::min(start_ms, jp_time) - 25;
            if (now_ms < engage_at || now_ms > std::max(end_ms, jp_time) + tail_grace_ms) return false;

            if (matched.size() == jp_count) {
                return matched[next_k]->judge_type != C::kJudgeLost;
            }
            const ArkReplayJudgeEvent* best = nullptr;
            int32_t best_score = 1000000;
            for (const auto* ev : matched) {
                const int32_t diff = ev->time_ms - jp_time;
                if (diff < -90 || diff > 260) continue;
                const int32_t penalty = (diff < -15) ? (std::abs(diff) + 40) : std::abs(diff);
                if (penalty < best_score) {
                    best_score = penalty;
                    best = ev;
                }
            }
            if (best) return best->judge_type != C::kJudgeLost;
            // Fallback: if we have an exact index match within matched bounds, use it.
            if (next_k < matched.size()) {
                return matched[next_k]->judge_type != C::kJudgeLost;
            }
            return false;
        }

        // Slam arc (0ms duration) or long note without judge_points vector:
        if (now_ms < start_ms - 25 || now_ms > std::max(end_ms, start_ms) + tail_grace_ms) return false;
        for (const auto* ev : matched) {
            if (ev->judge_type != C::kJudgeLost) return true;
        }
        return false;
    };

    for (size_t i = 0; i < count; ++i) {
        void* note = begin[i];
        if (!note) continue;
        const NoteKind kind = gameplay_->classify_note(note);
        if (kind == NoteKind::Unknown) continue;

        if (kind == NoteKind::Arc) {
            const bindings::LogicArcNoteView aview(note, b);
            auto* at_begin = aview.arctaps_begin();
            auto* at_end = aview.arctaps_end();
            if (at_begin && at_end && at_end > at_begin && static_cast<size_t>(at_end - at_begin) <= 4096u) {
                for (auto* it = at_begin; it != at_end; ++it) {
                    void* arctap = *it;
                    if (!is_child_arctap_unjudged(arctap, aview, b)) continue;
                    const int32_t t_ms = bindings::LogicNoteView(arctap, b).start_time_ms();
                    point_cands.push_back(PointCandidate{
                        arctap, NoteKind::ArcTap, t_ms, read_note_lane(arctap), true, false});
                }
            }
            if (aview.void_type() != 0) continue;
        }

        if (!is_note_live_and_unjudged(note, b)) continue;
        const bindings::LogicLongNoteView lnv(note, b);
        const int32_t start_ms = lnv.start_time_ms();
        const int32_t end_ms = lnv.end_time_ms();

        if (kind == NoteKind::Hold) {
            const bool hold_now = should_hold_recorded_long(kind, lnv, start_ms, end_ms, read_note_lane(note));
            if (hold_now) {
                const uint8_t prev_touched = lnv.hold_touched_flag();
                lnv.set_hold_touched_flag(1);
                if (prev_touched == 0 && installed_) {
                    (void)lnv.try_on_held_vcall(0, now_ms);
                }
                lnv.set_held_flag0(1);
                lnv.set_held_flag1(1);
            } else {
                lnv.set_held_flag0(0);
                lnv.set_held_flag1(0);
            }
        } else if (kind == NoteKind::Arc) {
            const bindings::LogicArcNoteView aview(note, b);
            const auto grp = aview.arc_group();
            if (grp) all_arc_groups.insert(grp.raw());

            const bool hold_now = should_hold_recorded_long(kind, aview, start_ms, end_ms, read_note_lane(note));
            if (hold_now) {
                aview.set_held_flag0(1);
                aview.set_held_flag1(1);
                if (installed_) {
                    if (const auto rn = aview.render_note()) {
                        (void)rn.try_enable_arc_clip_vcall();
                    }
                }
                aview.clear_color_red_tint();
                if (grp) {
                    active_arc_groups.insert(grp.raw());
                    grp.set_lock_flag0(1);
                    grp.set_lock_flag2(1);
                    grp.set_lock_expire_ms_f(static_cast<float>(now_ms) + 500.0f);
                }
            } else {
                aview.set_held_flag0(0);
                aview.set_held_flag1(0);
            }
        } else if (kind == NoteKind::Tap || kind == NoteKind::ArcTap || kind == NoteKind::Flick) {
            point_cands.push_back(PointCandidate{
                note, kind, start_ms, read_note_lane(note), false, false});
        }
    }

    for (void* grp_ptr : all_arc_groups) {
        if (active_arc_groups.find(grp_ptr) == active_arc_groups.end()) {
            bindings::LogicArcGroupView(grp_ptr, b).set_lock_flag2(0);
        }
    }

    // Settle due recorded point-note judgements (Tap / ArcTap / Flick) with exact recorded judge_type & early_late.
    bool consumed_dirty = false;
    for (size_t idx = 0; idx < point_events.size(); ++idx) {
        if (point_consumed[idx] != 0) continue;
        const auto& ev = point_events[idx];
        if (ev.time_ms > now_ms) break; // point_events is sorted by time_ms ascending

        if (now_ms > ev.time_ms + 500) {
            point_consumed[idx] = 1u;
            consumed_dirty = true;
            continue;
        }

        // For recorded Lost: let native Arcaea miss it naturally at ev.time_ms; only settle explicitly
        // after a 25ms grace (covers headless tests / non-native cases without double-missing live notes).
        if (ev.judge_type == C::kJudgeLost && ev.early_late != C::kEarlyLateEarly && now_ms < ev.time_ms + 25) {
            continue;
        }

        size_t best_ci = point_cands.size();
        int32_t best_rank = -1;
        for (size_t ci = 0; ci < point_cands.size(); ++ci) {
            const auto& cand = point_cands[ci];
            if (cand.used) continue;
            if (static_cast<uint8_t>(cand.kind) != ev.note_kind) continue;
            const int32_t t_diff = std::abs(cand.start_ms - ev.note_time_ms);
            if (t_diff > 16) continue;
            int32_t rank = 100 - t_diff;
            if (t_diff == 0) rank += 1000;
            if (ev.lane >= 0 && cand.lane == ev.lane) rank += 500;
            if (cand.kind == NoteKind::ArcTap) {
                const auto pos = bindings::LogicNoteView(cand.ptr, b).start_pos();
                if (pos && std::abs(pos.x() - ev.x) < 0.01f && std::abs(pos.y() - ev.y) < 0.01f) rank += 2000;
            }
            if (rank > best_rank) {
                best_rank = rank;
                best_ci = ci;
            }
        }

        if (best_ci < point_cands.size()) {
            auto& cand = point_cands[best_ci];
            bool settled = false;
            if (ev.judge_type == C::kJudgeLost) {
                settled = settle_note_miss_internal(game_model, cand.ptr, cand.is_child_arctap, ev.early_late);
            } else {
                settled = settle_note_judge_internal(
                    game_model, cand.ptr, ev.judge_type, ev.early_late, ev.time_ms, cand.is_child_arctap);
            }
            if (settled) {
                cand.used = true;
                point_consumed[idx] = 1u;
                consumed_dirty = true;
            }
        } else if (ev.judge_type == C::kJudgeLost && ev.early_late != C::kEarlyLateEarly) {
            // Native already missed the note on time; mark the Lost event consumed.
            point_consumed[idx] = 1u;
            consumed_dirty = true;
        }
    }

    if (consumed_dirty) {
        std::lock_guard lock(mutex_);
        if (replay_playback_active_ && replay_point_consumed_.size() == point_consumed.size()) {
            for (size_t i = 0; i < point_consumed.size(); ++i) {
                if (point_consumed[i] != 0) replay_point_consumed_[i] = 1u;
            }
        }
    }
}

void AdvancedInputService::on_touch_move_active(void* game_model) {
    if (!game_model || is_input_bypassed(game_model) ||
        (isolator_ && isolator_->is_playfield_controlled())) return;

    std::vector<TouchMoveEntry> hooks_snap;
    bool has_work = false;
    {
        std::lock_guard lock(mutex_);
        hooks_snap = touch_move_hooks_;
        has_work = !hooks_snap.empty() || !gesture_rules_.empty() || !dynamic_areas_.empty();
    }
    if (!has_work) return;

    int32_t now_ms = 0;
    if (!resolve_now_ms(game_model, now_ms)) return;
    std::vector<ArkActiveFingerSample> fingers;
    collect_active_fingers(game_model, fingers);
    {
        std::lock_guard lock(mutex_);
        last_fingers_ = fingers;
    }

    evaluate_gestures(game_model, now_ms, fingers);
    for (const auto& h : hooks_snap) {
        if (h.native_fn) {
            h.native_fn(game_model, now_ms,
                        fingers.empty() ? nullptr : fingers.data(),
                        fingers.size(), h.user_data);
        } else if (h.lua_fn) {
            h.lua_fn(now_ms, fingers);
        }
    }
}

void AdvancedInputService::on_continuous_update(void* game_model) {
    if (!game_model) return;

    std::vector<ContinuousEntry> hooks_snap;
    std::vector<ArkActiveFingerSample> fingers_snap;
    bool has_work = false;
    bool need_fingers = false;
    bool replay_active = false;
    {
        std::lock_guard lock(mutex_);
        hooks_snap = continuous_hooks_;
        fingers_snap = last_fingers_;
        need_fingers = !dynamic_areas_.empty() || !gesture_rules_.empty();
        replay_active = replay_playback_active_;
        has_work = !hooks_snap.empty() || need_fingers || !autoplay_mods_.empty() || replay_active;
    }
    if (!has_work) return;

    int32_t now_ms = 0;
    if (!resolve_now_ms(game_model, now_ms)) return;

    if (replay_active) {
        tick_replay_playback(game_model, now_ms);
        return;
    }
    if (need_fingers) {
        const bindings::GameModelView gm(game_model, bindings_.get());
        const auto* t_begin = gm.active_touches_begin();
        const auto* t_end = gm.active_touches_end();
        if (t_begin != nullptr || t_end != nullptr) {
            // Refresh live fingers directly from GameModel::m_activeTouches so stationary holds
            // sustain continuously and lifted fingers release immediately without waiting for move.
            collect_active_fingers(game_model, fingers_snap);
            std::lock_guard lock(mutex_);
            last_fingers_ = fingers_snap;
        }
    }

    if (!is_input_bypassed(game_model)) {
        if (!gesture_rules_.empty()) {
            evaluate_gestures(game_model, now_ms, fingers_snap);
        }
        evaluate_dynamic_areas(game_model, now_ms, fingers_snap);
        tick_autoplay(game_model, now_ms);
    }
    for (const auto& h : hooks_snap) {
        if (h.native_fn) h.native_fn(game_model, now_ms, h.user_data);
        else if (h.lua_fn) h.lua_fn(now_ms);
    }
}

} // namespace ark::runtime
