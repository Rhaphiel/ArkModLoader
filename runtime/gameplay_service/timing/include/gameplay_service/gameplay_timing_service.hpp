#pragma once

#include <atomic>
#include <climits>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>

#include "ark/core/hal.hpp"
#include "ark/core/native_hook_registry.hpp"
#include "game/views/gameplay_views.hpp"
#include "gameplay_service/audio_clock_sync.hpp"

namespace ark::runtime {

class IAudioPort;
class ISandboxIsolationPort;

// Offline-native chart clock, synchronized BGM rate, relaunch and note visibility.
class GameplayTimingService : public IGameplayTimingPort {
public:
    GameplayTimingService(IAudioPort* audio, ISandboxIsolationPort* isolator,
                          core::ILogger* logger = nullptr);
    ~GameplayTimingService() override;

    void set_bindings(std::shared_ptr<const bindings::ResolvedBindings> bindings) {
        bindings_.set(std::move(bindings));
    }
    bool install(const core::IBinaryImage& image, core::NativeHookRegistry& registry);
    void uninstall();
    [[nodiscard]] bool clock_hooked() const noexcept override { return clock_hook_ != 0; }
    [[nodiscard]] bool scroll_speed_hooked() const noexcept override { return logic_chart_create_hook_ != 0; }

    void set_sandbox_mode(ArkSandboxMode mode);
    void attach_scene(void* scene) override;
    void detach_scene(void* scene) override;
    void claim_control(std::string_view mod_id) override;
    void unregister_mod(std::string_view mod_id);

    static constexpr float kMinClockRate = 0.25f;
    static constexpr float kMaxClockRate = 2.50f;

    bool set_clock_rate(float rate) override;
    [[nodiscard]] float clock_rate() const noexcept override { return clock_rate_.load(); }
    bool set_preserve_scroll_speed(bool enabled) override;
    [[nodiscard]] bool preserve_scroll_speed() const noexcept override {
        return preserve_scroll_speed_.load(std::memory_order_acquire);
    }
    bool set_note_hide_before_ms(int32_t cutoff_ms) override;
    [[nodiscard]] int32_t note_hide_before_ms() const noexcept override { return note_hide_before_ms_.load(); }
    bool set_note_hide_after_ms(int32_t cutoff_ms) override;
    [[nodiscard]] int32_t note_hide_after_ms() const noexcept override { return note_hide_after_ms_.load(); }
    [[nodiscard]] int32_t chart_time_ms() const noexcept override { return chart_time_ms_.load(); }
    bool seek_to(int32_t target_ms, bool with_audio = true) override;
    bool initialize_music_origin() override;
    bool restart_at(int32_t start_ms) override;
    [[nodiscard]] bool is_relaunching() const noexcept override;
    bool set_timing_policy(TimingPolicy policy) override;
    [[nodiscard]] TimingPolicy timing_policy() const noexcept override;
    [[nodiscard]] std::optional<ClockSample> clock_sample() const override;
    [[nodiscard]] static int32_t compute_seek_delta(int32_t current_time_ms,
                                                    int32_t current_seek_ms,
                                                    int32_t target_ms) noexcept;
    [[nodiscard]] static int32_t compute_scaled_timeline_offset(int32_t aff_offset_ms,
                                                                int32_t base_total_offset_ms,
                                                                float rate,
                                                                bool scale_device_offset) noexcept;
    [[nodiscard]] static int32_t compute_smooth_sync_correction(int32_t drift_ms,
                                                                int64_t since_last_sync_ms,
                                                                bool smooth_audio_sync) noexcept;
    void apply_note_cutoff_to_logic_chart(void* logic_chart) const override;
    void apply_note_visibility_cutoff(void* render_note, void* logic_note, uint8_t note_kind = 255) const override;
    void set_previewing_notes(bool previewing) override {
        previewing_notes_.store(previewing, std::memory_order_release);
    }
    void note_timeline_seeked(int32_t chart_time_ms) override;

    void handle_clock_update_post(void* clock);
    void handle_relaunch_pre(void* scene, int32_t restart);
    float adjust_chart_scroll_speed(float speed) const;

private:
    void reset_controls();
    void reset_clock_history(bool reset_offsets);
    bool require_offline_and_latch(std::string_view reason);
    void* active_game_model() const;
    void* active_chart_clock() const;
    int32_t read_chart_time_ms(const void* clock) const;
    static int64_t monotonic_ms();

    IAudioPort* audio_;
    ISandboxIsolationPort* isolator_;
    core::ILogger* logger_;
    core::NativeHookRegistry* registry_ = nullptr;
    bindings::BindingsHolder bindings_{};
    uint64_t clock_hook_ = 0;
    uint64_t relaunch_hook_ = 0;
    uint64_t logic_chart_create_hook_ = 0;
    struct DetourSlots;
    std::unique_ptr<DetourSlots> slots_;
    void (*relaunch_)(void*, int32_t) = nullptr;
    void (*native_seek_)(void*, int32_t, int32_t) = nullptr;

    std::atomic<ArkSandboxMode> sandbox_mode_{ARK_SANDBOX_STANDARD};
    std::atomic<void*> active_scene_{nullptr};
    std::atomic<float> clock_rate_{1.0f};
    std::atomic<bool> preserve_scroll_speed_{false};
    std::atomic<int32_t> note_hide_before_ms_{INT32_MIN};
    std::atomic<int32_t> note_hide_after_ms_{INT32_MAX};
    std::atomic<bool> previewing_notes_{false};
    std::atomic<int32_t> chart_time_ms_{-3000};
    std::atomic<int64_t> last_real_ms_{0};
    AudioClockSync sync_;
    std::atomic<int64_t> relaunch_guard_until_{0};
    std::atomic<void*> relaunching_scene_{nullptr};
    bool captured_base_offset_ = false;
    int32_t base_total_offset_ms_ = 0;
    int32_t base_aff_offset_ms_ = 0;
    int32_t last_applied_offset_ms_ = 0;
    mutable std::atomic<int> diag_speed_logs_{0};
    double seek_remainder_ = 0.0;

    mutable std::mutex mutex_;
    std::string owner_;
};

} // namespace ark::runtime
