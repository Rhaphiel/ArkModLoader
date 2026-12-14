#pragma once

#include <climits>
#include <cstdint>
#include <optional>
#include <string_view>

namespace ark::runtime {

struct TimingPolicy {
    bool scale_device_offset = true;
    bool smooth_audio_sync = true;
    int32_t sample_interval_ms = -1;
    int32_t deadband_ms = 12;
    int32_t max_step_ms = 24;
    int32_t hard_sync_ms = 180;
    int32_t reject_drift_ms = 0;
    bool sample_at_unity = false;

    [[nodiscard]] int32_t poll_interval_ms() const noexcept {
        return sample_interval_ms >= 0 ? sample_interval_ms : (smooth_audio_sync ? 32 : 0);
    }

    [[nodiscard]] bool valid() const noexcept {
        return sample_interval_ms >= -1 && deadband_ms >= 0 && max_step_ms > 0 &&
               hard_sync_ms > deadband_ms && reject_drift_ms >= 0;
    }
};

struct TimingPolicyPatch {
    std::optional<bool> scale_device_offset;
    std::optional<bool> smooth_audio_sync;
    std::optional<int32_t> sample_interval_ms;
    std::optional<int32_t> deadband_ms;
    std::optional<int32_t> max_step_ms;
    std::optional<int32_t> hard_sync_ms;
    std::optional<int32_t> reject_drift_ms;
    std::optional<bool> sample_at_unity;
};

struct ClockSample {
    uint64_t sequence = 0;
    int64_t monotonic_ms = 0;
    int32_t chart_ms = 0;
    int32_t audio_ms = 0;
    int32_t audio_origin_ms = 0;
    int64_t drift_ms = 0;
    int32_t correction_ms = 0;
    bool rejected = false;
};

/**
 * Narrow Pure-Virtual Service Port for Chart Clock, BGM Rate & Relaunch Control (`timing`).
 */
class IGameplayTimingPort {
public:
    static constexpr std::string_view kPortName = "IGameplayTimingPort";

    virtual ~IGameplayTimingPort() = default;

    [[nodiscard]] virtual bool clock_hooked() const noexcept = 0;
    [[nodiscard]] virtual bool scroll_speed_hooked() const noexcept = 0;

    virtual void attach_scene(void* scene) = 0;
    virtual void detach_scene(void* scene) = 0;
    virtual void claim_control(std::string_view mod_id) = 0;

    virtual bool set_clock_rate(float rate) = 0;
    [[nodiscard]] virtual float clock_rate() const noexcept = 0;
    virtual bool set_preserve_scroll_speed(bool enabled) = 0;
    [[nodiscard]] virtual bool preserve_scroll_speed() const noexcept = 0;
    virtual bool set_note_hide_before_ms(int32_t cutoff_ms) = 0;
    [[nodiscard]] virtual int32_t note_hide_before_ms() const noexcept = 0;
    virtual bool set_note_hide_after_ms(int32_t cutoff_ms) {
        (void)cutoff_ms;
        return false;
    }
    [[nodiscard]] virtual int32_t note_hide_after_ms() const noexcept { return INT32_MAX; }
    virtual void set_previewing_notes(bool) {}
    virtual void apply_note_cutoff_to_logic_chart(void* logic_chart) const { (void)logic_chart; }
    virtual void apply_note_visibility_cutoff(void*, void*, uint8_t = 255) const {}
    virtual void note_timeline_seeked(int32_t) {}
    [[nodiscard]] virtual int32_t chart_time_ms() const noexcept = 0;
    virtual bool seek_to(int32_t target_ms, bool with_audio = true) = 0;
    virtual bool initialize_music_origin() { return false; }
    virtual bool restart_at(int32_t start_ms) = 0;
    [[nodiscard]] virtual bool is_relaunching() const noexcept = 0;

    virtual bool set_timing_policy(TimingPolicy policy) {
        (void)policy;
        return false;
    }
    virtual bool apply_timing_policy_patch(TimingPolicyPatch patch) {
        TimingPolicy p = timing_policy();
        if (patch.scale_device_offset) p.scale_device_offset = *patch.scale_device_offset;
        if (patch.smooth_audio_sync) p.smooth_audio_sync = *patch.smooth_audio_sync;
        if (patch.sample_interval_ms) p.sample_interval_ms = *patch.sample_interval_ms;
        if (patch.deadband_ms) p.deadband_ms = *patch.deadband_ms;
        if (patch.max_step_ms) p.max_step_ms = *patch.max_step_ms;
        if (patch.hard_sync_ms) p.hard_sync_ms = *patch.hard_sync_ms;
        if (patch.reject_drift_ms) p.reject_drift_ms = *patch.reject_drift_ms;
        if (patch.sample_at_unity) p.sample_at_unity = *patch.sample_at_unity;
        return set_timing_policy(p);
    }
    [[nodiscard]] virtual std::optional<ClockSample> clock_sample() const { return std::nullopt; }
    [[nodiscard]] virtual TimingPolicy timing_policy() const noexcept { return TimingPolicy{}; }
};

} // namespace ark::runtime
