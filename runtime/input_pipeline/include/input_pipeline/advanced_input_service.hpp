#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "ark/core/hal.hpp"
#include "ark/core/mod_bus.hpp"
#include "ark/core/native_hook_registry.hpp"
#include "ark_input_pipeline_api.h"
#include "game/views/memory_view.hpp"
#include "gameplay_service/gameplay_input_delegate.hpp"
#include "ui_service/touch_port.hpp"

namespace ark::runtime {

class IChartPipelinePort;
class IGameplayPort;
class ISandboxIsolationPort;

struct AdvancedInputSignatureStatus {
    bool touch_start_ok = false;
    bool touch_move_active_ok = false;
    bool continuous_update_ok = false;
    bool arctap_hit_check_ok = false;
    bool tap_settle_ok = false;
    bool score_helpers_ok = false;

    [[nodiscard]] bool all_ok() const noexcept {
        return touch_start_ok && touch_move_active_ok && continuous_update_ok &&
               arctap_hit_check_ok && tap_settle_ok && score_helpers_ok;
    }
};

struct AdvancedInputStatus {
    bool installed = false;
    bool touch_start_hooked = false;
    bool touch_move_hooked = false;
    bool continuous_hooked = false;
    bool arctap_hit_hooked = false;
    bool autoplay_active = false;
    bool replay_playback_active = false;
    bool timing_override_active = false;
    size_t gesture_rule_count = 0;
    size_t dynamic_area_count = 0;
    size_t touch_move_hook_count = 0;
    size_t continuous_hook_count = 0;
};

/**
 * Advanced Input Pipeline, Multi-Touch Gesture State Machines & Dynamic Continuous Hitboxes.
 *
 * Chains verified hooks via `NativeHookRegistry`:
 *  - `TouchMoveActive` (`0x11E5E2C`): reads live 40-byte active touch records (`GameModel+0x120..0x128`),
 *    respects `[GameModel+0x139]` input bypass, resets gestures automatically on rewind (`now < last_clock`),
 *    and drives Flick/Swipe/Drag state machines + active-finger observers.
 *  - `ContinuousUpdate` (`0x0CEA488`): evaluates time-interpolated dynamic area hitboxes (ArcHold,
 *    moving sustained bounds), drives offline Autoplay/Bot injection (auto-latches NOT SAVED),
 *    and dispatches continuous tick callbacks.
 *  - `ArcTapHitCheck` (`0x08B9078`): supports stretched/widened ArcTap horizontal hitboxes without
 *    breaking camera scale or target center alignment.
 *
 * Exports `ArkInputPipelineAPI` (`"ark:input_pipeline"` v1.0) onto `ModBus` for Native C++ Mods
 * and exposes `ark.input_pipeline.*` for Lua 5.4 Mods.
 */
class AdvancedInputService final : public IGameplayInputDelegate {
public:
    using LuaTouchMoveFn = std::function<void(int32_t clock_ms,
                                              const std::vector<ArkActiveFingerSample>& fingers)>;
    using LuaContinuousFn = std::function<void(int32_t clock_ms)>;
    using LuaDynamicAreaFn = std::function<bool(int32_t clock_ms, ArkDynamicAreaBounds& out_bounds)>;
    using LuaGestureTriggerFn = std::function<void(int32_t touch_id, int32_t clock_ms, int32_t delta_ms)>;

    AdvancedInputService(IGameplayPort* gameplay = nullptr,
                         ISandboxIsolationPort* isolator = nullptr,
                         core::ILogger* logger = nullptr);
    ~AdvancedInputService();

    AdvancedInputService(const AdvancedInputService&) = delete;
    AdvancedInputService& operator=(const AdvancedInputService&) = delete;

    [[nodiscard]] AdvancedInputSignatureStatus verify_host_signatures(const core::IBinaryImage& image) const;

    void set_bindings(std::shared_ptr<const bindings::ResolvedBindings> bindings) {
        bindings_.set(std::move(bindings));
    }
    [[nodiscard]] const bindings::ResolvedBindings& resolved_bindings() const noexcept {
        return bindings_.get();
    }
    bool export_to_mod_bus(core::ModBus& mod_bus);
    bool install(const core::IBinaryImage& image,
                 core::NativeHookRegistry& registry,
                 core::ModBus* mod_bus = nullptr);
    void uninstall();

    void set_sandbox_mode(ArkSandboxMode mode) noexcept;
    using HighRiskEditCallback = std::function<void(std::string_view mod_id, std::string_view reason)>;
    void set_high_risk_edit_callback(HighRiskEditCallback cb) {
        std::lock_guard lock(mutex_);
        high_risk_edit_cb_ = std::move(cb);
    }
    void bind_chart_pipeline(IChartPipelinePort* chart) noexcept { chart_pipeline_ = chart; }
    void bind_touch_router(ITouchRouterPort* touch_router) noexcept { touch_router_ = touch_router; }
    bool set_game_input_blocked(std::string_view mod_id, bool blocked, GameInputBlockOptions opts = {});
    [[nodiscard]] bool is_game_input_blocked() const;
    [[nodiscard]] std::optional<float> authored_arctap_pad(const void* tap, uintptr_t caller) const;
    [[nodiscard]] AdvancedInputStatus status() const;
    [[nodiscard]] bool is_installed() const noexcept { return installed_; }
    [[nodiscard]] bool should_suppress_player_gameplay_input() const noexcept {
        return suppress_gameplay_input_.load(std::memory_order_acquire);
    }
    [[nodiscard]] static bool is_input_bypassed(const void* game_model) noexcept;

    /* Native C-ABI registrations */
    uint64_t register_native_touch_move_hook(std::string_view mod_id,
                                             ArkActiveTouchMoveFn fn,
                                             void* user_data);
    uint64_t register_native_continuous_hook(std::string_view mod_id,
                                             ArkContinuousTickFn fn,
                                             void* user_data);
    uint64_t register_native_gesture_rule(std::string_view mod_id,
                                          const ArkGestureRuleSpec& spec,
                                          ArkGestureTriggeredFn on_trigger,
                                          void* user_data);
    uint64_t register_native_dynamic_area(std::string_view mod_id,
                                          void* logic_note,
                                          ArkDynamicAreaEvalFn evaluator,
                                          void* user_data);

    /* Lua registrations */
    uint64_t register_lua_touch_move_hook(std::string_view mod_id, LuaTouchMoveFn fn);
    uint64_t register_lua_continuous_hook(std::string_view mod_id, LuaContinuousFn fn);
    uint64_t register_lua_gesture_rule(std::string_view mod_id,
                                       const ArkGestureRuleSpec& spec,
                                       LuaGestureTriggerFn on_trigger,
                                       std::function<void*()> resolve_note = {});
    uint64_t register_lua_dynamic_area(std::string_view mod_id,
                                       void* logic_note,
                                       LuaDynamicAreaFn evaluator,
                                       std::function<void*()> resolve_note = {});

    /* Widened ArcTap horizontal pad & gameplay rule overrides */
    bool set_arctap_horizontal_span(std::string_view mod_id,
                                    void* logic_arctap,
                                    float center_x,
                                    float half_width_px);
    bool set_autoplay(std::string_view mod_id, bool enabled, int32_t target_delta_ms = 0);
    bool start_replay_playback(std::string_view mod_id,
                               const ArkReplayJudgeEvent* events,
                               size_t count,
                               int32_t start_ms = 0);
    bool seek_replay_playback(std::string_view mod_id, int32_t target_ms);
    bool restore_replay_playback(std::string_view mod_id, int32_t target_ms, const ArkReplaySeekState* state);
    bool set_playfield_participants(std::string_view owner, const char* const* participants, size_t count);
    bool stop_replay_playback(std::string_view mod_id);
    bool set_timing_window_override(std::string_view mod_id, const ArkTimingWindowOverride& win);
    bool clear_timing_window_override(std::string_view mod_id);
    [[nodiscard]] std::optional<ArkTimingWindowOverride> active_timing_window_override() const;

    /* Verified native judgement helpers */
    bool settle_note_judge(void* game_model,
                           void* logic_note,
                           int32_t judge_type,
                           int32_t early_late,
                           int32_t hit_time_ms) const;
    bool settle_note_miss(void* game_model, void* logic_note) const;

    /* Lifecycle cleanup */
    void reset_session_state();
    bool unregister_callback(std::string_view mod_id, uint64_t handle);
    size_t unregister_mod(std::string_view mod_id);

    /* Internal dispatch methods called by chained C detours & GameplayContext via IGameplayInputDelegate */
    void on_touch_begin(void* game_model, int32_t touch_id, float design_x, float design_y) override;
    void on_touch_move_active(void* game_model);
    void on_continuous_update(void* game_model);
    [[nodiscard]] std::vector<ArkActiveFingerSample> active_fingers() const;
    [[nodiscard]] bool has_dynamic_area(const void* logic_note) const override;
    [[nodiscard]] bool evaluate_dynamic_area_for_note(const void* logic_note,
                                                      int32_t now_ms,
                                                      ArkDynamicAreaBounds& out_bounds) const override;
    [[nodiscard]] bool match_widened_arctap_probe(float touch_x, float target_x, float& out_probe_x) const noexcept;
    [[nodiscard]] static float widened_probe_x(float touch_x, float target_x, float center_x, float half_width_px) noexcept;
    [[nodiscard]] static float authored_arctap_half_width(float width_px, float cam_scale = 1.0f) noexcept;
    [[nodiscard]] static float authored_arctap_probe_x(float touch_x, float target_x,
                                                       float authored_pad, bool chart_honors_pad) noexcept;
    [[nodiscard]] static int32_t compute_autoplay_window_ms(int32_t tick_dt_ms, float rate = 1.0f) noexcept;
    std::optional<std::pair<float, float>> arctap_span_for(const void* logic_arctap) const override;

private:
    struct GestureState {
        bool armed = false;
        int32_t finger_id = -1;
        float anchor_x = 0.0f;
        float anchor_y = 0.0f;
        void reset() noexcept { armed = false; finger_id = -1; anchor_x = 0.0f; anchor_y = 0.0f; }
    };

    struct GestureRuleEntry {
        uint64_t handle = 0;
        std::string owner_mod_id;
        ArkGestureRuleSpec spec{};
        GestureState state{};
        ArkGestureTriggeredFn native_cb = nullptr;
        void* user_data = nullptr;
        LuaGestureTriggerFn lua_cb;
        std::function<void*()> resolve_note;
    };

    struct DynamicAreaEntry {
        uint64_t handle = 0;
        std::string owner_mod_id;
        void* logic_note = nullptr;
        ArkDynamicAreaEvalFn native_eval = nullptr;
        void* user_data = nullptr;
        LuaDynamicAreaFn lua_eval;
        std::function<void*()> resolve_note;
    };

    struct TouchMoveEntry {
        uint64_t handle = 0;
        std::string owner_mod_id;
        ArkActiveTouchMoveFn native_fn = nullptr;
        void* user_data = nullptr;
        LuaTouchMoveFn lua_fn;
    };

    struct ContinuousEntry {
        uint64_t handle = 0;
        std::string owner_mod_id;
        ArkContinuousTickFn native_fn = nullptr;
        void* user_data = nullptr;
        LuaContinuousFn lua_fn;
    };

    struct ArcTapSpanEntry {
        std::string owner_mod_id;
        float center_x = 0.0f;
        float half_width_px = 0.0f;
    };

    void init_exported_api_table();
    [[nodiscard]] bool resolve_now_ms(void* game_model, int32_t& out_ms) const noexcept;
    bool settle_note_judge_internal(void* game_model,
                                    void* logic_note,
                                    int32_t judge_type,
                                    int32_t early_late,
                                    int32_t hit_time_ms,
                                    bool allow_inactive_child) const;
    bool settle_note_miss_internal(void* game_model,
                                   void* logic_note,
                                   bool allow_inactive_child,
                                   int32_t direction = 0) const;
    void collect_active_fingers(void* game_model, std::vector<ArkActiveFingerSample>& out) const;
    void evaluate_gestures(void* game_model, int32_t now_ms,
                           const std::vector<ArkActiveFingerSample>& fingers);
    void evaluate_dynamic_areas(void* game_model, int32_t now_ms,
                                const std::vector<ArkActiveFingerSample>& fingers);
    void tick_autoplay(void* game_model, int32_t now_ms);
    void tick_replay_playback(void* game_model, int32_t now_ms);
    void resync_replay_cursors_locked(int32_t target_ms);
    void refresh_gameplay_input_suppression_locked() noexcept {
        suppress_gameplay_input_.store(
            sandbox_mode_ == ARK_SANDBOX_OFFLINE && replay_playback_active_,
            std::memory_order_release);
    }
    void log(ArkLogLevel level, std::string_view msg) const;

    IGameplayPort* gameplay_ = nullptr;
    ISandboxIsolationPort* isolator_ = nullptr;
    core::ILogger* logger_ = nullptr;
    HighRiskEditCallback high_risk_edit_cb_;
    core::NativeHookRegistry* registry_ = nullptr;
    IChartPipelinePort* chart_pipeline_ = nullptr;
    ITouchRouterPort* touch_router_ = nullptr;
    bindings::BindingsHolder bindings_{};
    uintptr_t arctap_judge_return_ = 0;
    core::ModBus* mod_bus_ = nullptr;
    std::vector<uint64_t> hook_handles_;

    uintptr_t register_judge_addr_ = 0;
    uintptr_t register_miss_addr_ = 0;

    bool installed_ = false;
    bool touch_start_hooked_ = false;
    bool touch_move_hooked_ = false;
    bool continuous_hooked_ = false;
    bool arctap_hit_hooked_ = false;
    ArkSandboxMode sandbox_mode_ = ARK_SANDBOX_STANDARD;
    std::atomic<bool> suppress_gameplay_input_{false};

    ArkInputPipelineAPI exported_api_{};

    mutable std::mutex mutex_;
    uint64_t next_handle_ = 1;
    int32_t last_clock_ms_ = 0;
    bool have_clock_ = false;
    int32_t last_autoplay_clock_ms_ = 0;
    bool have_autoplay_clock_ = false;
    bool autoplay_session_latched_ = false;
    std::vector<ArkActiveFingerSample> last_fingers_;

    std::vector<TouchMoveEntry> touch_move_hooks_;
    std::vector<ContinuousEntry> continuous_hooks_;
    std::vector<GestureRuleEntry> gesture_rules_;
    std::vector<DynamicAreaEntry> dynamic_areas_;
    std::atomic<bool> has_dynamic_areas_{false};
    std::unordered_map<const void*, ArcTapSpanEntry> arctap_spans_;
    std::atomic<bool> has_arctap_spans_{false};

    std::unordered_map<std::string, int32_t> autoplay_mods_; /* mod_id -> target_delta_ms */
    std::unordered_map<std::string, ArkTimingWindowOverride> timing_overrides_;

    /* Faithful recorded replay playback state (exclusively supersedes autoplay while active) */
    bool replay_playback_active_ = false;
    bool replay_session_latched_ = false;
    bool have_replay_clock_ = false;
    int32_t last_replay_clock_ms_ = 0;
    int32_t replay_start_ms_ = 0;
    std::string replay_owner_mod_;
    std::vector<ArkReplayJudgeEvent> replay_point_events_;
    std::vector<uint8_t> replay_point_consumed_;
    std::vector<ArkReplayJudgeEvent> replay_long_events_;
};

} // namespace ark::runtime
