#include "gameplay_service/audio_clock_sync.hpp"

#include <algorithm>
#include <cmath>
#include "audio_service/audio_port.hpp"

namespace ark::runtime {

void AudioClockSync::reset(std::optional<TimingPolicy> policy) {
    std::lock_guard lock(mutex_);
    if (policy) policy_ = *policy;
    ++epoch_;
    last_poll_ms_.reset();
    sample_.reset();
}

TimingPolicy AudioClockSync::policy() const noexcept {
    std::lock_guard lock(mutex_);
    return policy_;
}

std::optional<ClockSample> AudioClockSync::snapshot() const {
    std::lock_guard lock(mutex_);
    return sample_;
}

int32_t AudioClockSync::correction(int32_t drift, int64_t elapsed_ms, const TimingPolicy& policy) noexcept {
    const auto magnitude = std::abs(static_cast<int64_t>(drift));
    if (!policy.smooth_audio_sync) return magnitude > 40 ? drift : 0;
    if (magnitude <= policy.deadband_ms) return 0;
    if (magnitude >= policy.hard_sync_ms) return drift;
    if (elapsed_ms < policy.poll_interval_ms()) return 0;
    int32_t step = static_cast<int32_t>(std::lround(static_cast<double>(drift) * 0.25));
    if (!step) step = drift > 0 ? 1 : -1;
    return std::clamp(step, -policy.max_step_ms, policy.max_step_ms);
}

int32_t AudioClockSync::poll(IAudioPort& audio, int64_t now_ms, int32_t chart_ms,
                             int32_t origin_ms, bool adjust) {
    uint64_t epoch;
    int64_t elapsed = INT64_MAX;
    {
        std::lock_guard lock(mutex_);
        if (last_poll_ms_ && now_ms >= *last_poll_ms_) {
            elapsed = now_ms - *last_poll_ms_;
            if (elapsed < policy_.poll_interval_ms()) return 0;
        }
        last_poll_ms_ = now_ms;
        epoch = ++epoch_;
    }

    // A provider callback may reset the timeline or start a more recent poll.
    const auto position = audio.provider_ready() ? audio.get_bgm_position(0) : 0;
    std::lock_guard lock(mutex_);
    if (epoch != epoch_) return 0;
    if (position <= 0) {
        sample_.reset();
        return 0;
    }

    const auto drift = static_cast<int64_t>(position) + origin_ms - chart_ms;
    const bool rejected = drift < INT32_MIN || drift > INT32_MAX ||
        (policy_.reject_drift_ms > 0 && std::abs(drift) > policy_.reject_drift_ms);
    const int32_t step = adjust && !rejected
        ? correction(static_cast<int32_t>(drift), elapsed, policy_) : 0;
    sample_ = ClockSample{++sequence_, now_ms, chart_ms, position, origin_ms, drift, step, rejected};
    return step;
}

} // namespace ark::runtime
