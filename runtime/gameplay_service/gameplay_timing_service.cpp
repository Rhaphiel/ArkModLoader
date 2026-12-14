#include "gameplay_service/gameplay_timing_service.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string_view>

#include "ark/core/shadow_vtable_manager.hpp"
#include "ark/core/trampoline_slot_pool.hpp"
#include "audio_service/audio_port.hpp"
#include "cocos312/node_abi.hpp"
#include "game/platform_bindings.hpp"
#include "game/targets.hpp"
#include "sandbox_service/isolation_port.hpp"

namespace ark::runtime {

namespace {

using bindings::GameplayTimelineSignatures;
using ClockUpdateFn      = void (*)(void* clock_obj);
using RelaunchFn         = void (*)(void* scene, int32_t restart);
using LogicChartCreateFn = uintptr_t (*)(void*, void*, void*, int, int, void*, int, int, float);

constexpr int64_t kRelaunchGuardMs = 2000;

struct ClockUpdateTag {
    using Service = GameplayTimingService;
    static void invoke(GameplayTimingService* svc, ClockUpdateFn next, void* clock_obj) {
        if (next) next(clock_obj);
        if (svc) svc->handle_clock_update_post(clock_obj);
    }
};

struct RelaunchTag {
    using Service = GameplayTimingService;
    static void invoke(GameplayTimingService* svc, RelaunchFn next, void* scene, int32_t restart) {
        if (svc) svc->handle_relaunch_pre(scene, restart);
        if (next) next(scene, restart);
    }
};

struct LogicChartCreateTag {
    using Service = GameplayTimingService;
    static uintptr_t invoke(GameplayTimingService* svc, LogicChartCreateFn next,
                            void* a0, void* a1, void* a2, int a3, int a4,
                            void* a5, int a6, int a7, float speed) {
        if (svc) speed = svc->adjust_chart_scroll_speed(speed);
        return next ? next(a0, a1, a2, a3, a4, a5, a6, a7, speed) : 0;
    }
};

using ClockUpdatePool      = core::TrampolineSlotPool<ClockUpdateTag, void(void*), 8>;
using RelaunchPool         = core::TrampolineSlotPool<RelaunchTag, void(void*, int32_t), 8>;
using LogicChartCreatePool = core::TrampolineSlotPool<LogicChartCreateTag,
                                                      uintptr_t(void*, void*, void*, int, int, void*, int, int, float),
                                                      8>;

template <typename T>
T read_mem(const void* p, size_t off) noexcept {
    T v{};
    std::memcpy(&v, static_cast<const uint8_t*>(p) + off, sizeof(T));
    return v;
}

struct PtrVecRaw {
    void** begin = nullptr;
    void** end = nullptr;
    void** cap = nullptr;
};

bool valid_ptr_vec(const PtrVecRaw& v, size_t& out_count) noexcept {
    const uintptr_t b = reinterpret_cast<uintptr_t>(v.begin);
    const uintptr_t e = reinterpret_cast<uintptr_t>(v.end);
    const uintptr_t c = reinterpret_cast<uintptr_t>(v.cap);
    if (b == 0 && e == 0) {
        out_count = 0;
        return true;
    }
    if (b > e || e > c || ((e - b) % sizeof(void*)) != 0) return false;
    const size_t n = static_cast<size_t>((e - b) / sizeof(void*));
    if (n > 250000u) return false;
    out_count = n;
    return true;
}

std::string_view rtti_name_of(const void* obj) {
    if (!obj) return {};
    const auto* vt = reinterpret_cast<const uintptr_t*>(core::ShadowVTableManager::canonical_vtable(obj));
    if (!vt) return {};
    const uintptr_t ti = vt[-1];
    if (!ti) return {};
    uintptr_t raw_name = read_mem<uintptr_t>(reinterpret_cast<const void*>(ti), 8);
    if constexpr (sizeof(uintptr_t) == 8) {
        raw_name &= ~(uintptr_t{1} << 63); /* Strip Apple ARM64 _LIBCXXABI_NON_UNIQUE_RTTI_BIT */
    }
    const char* name = reinterpret_cast<const char*>(raw_name);
    if (!name) return {};
    size_t len = 0;
    while (len < 96 && name[len] != '\0') ++len;
    return std::string_view(name, len);
}

void mark_judge_points_outside(void* long_note,
                               int32_t min_ms,
                               int32_t max_ms,
                               bool force_all,
                               const bindings::ResolvedBindings& b) {
    const bindings::LogicLongNoteView ln(long_note, b);
    const size_t count = ln.judge_point_count();
    if (count == 0 || count > 20000u) return;
    for (size_t i = 0; i < count; ++i) {
        const int32_t t = ln.judge_point_time(i);
        const bool before_a = (min_ms != INT32_MIN && t < min_ms);
        const bool after_b = (max_ms != INT32_MAX && t > max_ms);
        if (force_all || before_a || after_b) {
            ln.set_judge_point_judged(i, 1);
        }
    }
}

void suppress_single_logic_note(void* logic_note, const bindings::ResolvedBindings& b) {
    if (!logic_note) return;
    const bindings::LogicNoteView nv(logic_note, b);
    // Leave authored timing-group visibility and input flags intact.
    nv.set_missed_flag(0);
    nv.set_judged_flag(1);
}

void set_node_visible_raw(void* node, bool visible, const bindings::ResolvedBindings& b) {
    if (!node) return;
    bindings::CocosNodeView(node, b).set_visible(visible);
}

} // namespace

struct GameplayTimingService::DetourSlots {
    ClockUpdatePool::Lease clock_update;
    RelaunchPool::Lease relaunch;
    LogicChartCreatePool::Lease logic_chart_create;
};

GameplayTimingService::GameplayTimingService(IAudioPort* audio,
                                               ISandboxIsolationPort* isolator,
                                               core::ILogger* logger)
    : audio_(audio), isolator_(isolator), logger_(logger) {}

GameplayTimingService::~GameplayTimingService() {
    uninstall();
}

bool GameplayTimingService::install(const core::IBinaryImage& image, core::NativeHookRegistry& registry) {
    if (clock_hook_) return true;
    bindings_.set_from_image(image);
    if (!bindings::has_baseline_game_layout(image) || !registry.is_inline_hooking_available()) return false;

    using Signatures = GameplayTimelineSignatures;
    const auto relaunch_addr = registry.resolve_verified_entry(Signatures::kGameRelaunch);
    if (!relaunch_addr) {
        if (logger_) logger_->log(ARK_LOG_WARN, "GameplayTiming", "GameScene relaunch signature mismatch");
        return false;
    }

    const auto seek_addr = registry.resolve_verified_entry(Signatures::kGameModelSeek);

    auto slots = std::make_unique<DetourSlots>();
    slots->clock_update = ClockUpdatePool::acquire(this);
    if (!slots->clock_update) return false;

    ArkHookResult result{};
    if (!registry.hook_inline_verified("ark:gameplay_timing", Signatures::kClockUpdate,
                                       slots->clock_update.fn_ptr(), 10, &result, slots->clock_update.next_slot_sink())) {
        return false;
    }

    registry_ = &registry;
    clock_hook_ = result.handle;
    relaunch_ = reinterpret_cast<decltype(relaunch_)>(*relaunch_addr);
    native_seek_ = seek_addr ? reinterpret_cast<decltype(native_seek_)>(*seek_addr) : nullptr;

    slots->relaunch = RelaunchPool::acquire(this);
    if (slots->relaunch) {
        ArkHookResult rel_res{};
        if (registry.hook_inline_verified("ark:gameplay_timing", Signatures::kGameRelaunch,
                                          slots->relaunch.fn_ptr(), 10, &rel_res, slots->relaunch.next_slot_sink())) {
            relaunch_hook_ = rel_res.handle;
        } else {
            slots->relaunch.release();
        }
    }

    slots->logic_chart_create = LogicChartCreatePool::acquire(this);
    if (slots->logic_chart_create) {
        ArkHookResult spd_res{};
        if (registry.hook_inline_verified("ark:gameplay_timing", Signatures::kLogicChartCreate,
                                          slots->logic_chart_create.fn_ptr(), 10, &spd_res, slots->logic_chart_create.next_slot_sink())) {
            logic_chart_create_hook_ = spd_res.handle;
        } else {
            slots->logic_chart_create.release();
        }
    }

    slots_ = std::move(slots);

    if (logger_) {
        logger_->log(ARK_LOG_INFO, "GameplayTiming",
                     "Installed timeline hooks: clock=1 relaunch=" +
                         std::string(relaunch_hook_ ? "1" : "0") +
                         " native_seek=" + (native_seek_ ? "1" : "0") +
                         " scroll_speed=" + (logic_chart_create_hook_ ? "1" : "0"));
    }
    return true;
}

void GameplayTimingService::uninstall() {
    if (registry_) {
        if (clock_hook_) registry_->unhook(clock_hook_, "ark:gameplay_timing");
        if (relaunch_hook_) registry_->unhook(relaunch_hook_, "ark:gameplay_timing");
        if (logic_chart_create_hook_) registry_->unhook(logic_chart_create_hook_, "ark:gameplay_timing");
    }
    clock_hook_ = 0;
    relaunch_hook_ = 0;
    logic_chart_create_hook_ = 0;
    relaunch_ = nullptr;
    native_seek_ = nullptr;
    registry_ = nullptr;
    relaunching_scene_.store(nullptr, std::memory_order_release);
    relaunch_guard_until_.store(0, std::memory_order_release);
    slots_.reset();
}

void GameplayTimingService::set_sandbox_mode(ArkSandboxMode mode) {
    sandbox_mode_.store(mode, std::memory_order_release);
    if (mode != ARK_SANDBOX_OFFLINE) {
        std::lock_guard lock(mutex_);
        reset_controls();
    }
}

void GameplayTimingService::attach_scene(void* scene) {
    active_scene_.store(scene, std::memory_order_release);
    set_previewing_notes(false);
    if (scene && scene != relaunching_scene_.load(std::memory_order_acquire)) {
        relaunching_scene_.store(nullptr, std::memory_order_release);
    }
    reset_clock_history(true);
    if (audio_) {
        audio_->set_desired_song_rate(
            sandbox_mode_.load(std::memory_order_acquire) == ARK_SANDBOX_OFFLINE ? clock_rate() : 1.0f);
    }
    if (scene && (clock_rate() != 1.0f || note_hide_before_ms() != INT32_MIN ||
                  note_hide_after_ms() != INT32_MAX || preserve_scroll_speed())) {
        (void)require_offline_and_latch("timeline_control");
    }
}

void GameplayTimingService::detach_scene(void* scene) {
    if (!scene || !active_scene_.compare_exchange_strong(scene, nullptr)) return;
    set_previewing_notes(false);
    reset_clock_history(true);
    chart_time_ms_.store(-3000, std::memory_order_release);
    if (audio_ && !is_relaunching()) {
        audio_->set_desired_song_rate(1.0f);
    }
}

bool GameplayTimingService::is_relaunching() const noexcept {
    return relaunching_scene_.load(std::memory_order_acquire) != nullptr &&
           monotonic_ms() < relaunch_guard_until_.load(std::memory_order_acquire);
}

void GameplayTimingService::handle_relaunch_pre(void* scene, int32_t /*restart*/) {
    if (scene) {
        active_scene_.store(scene, std::memory_order_release);
        relaunching_scene_.store(scene, std::memory_order_release);
    }
    relaunch_guard_until_.store(monotonic_ms() + kRelaunchGuardMs, std::memory_order_release);
    reset_clock_history(true);
}

float GameplayTimingService::adjust_chart_scroll_speed(float speed) const {
    if (sandbox_mode_.load(std::memory_order_acquire) != ARK_SANDBOX_OFFLINE) return speed;
    if (!preserve_scroll_speed_.load(std::memory_order_acquire)) return speed;
    const float rate = clock_rate_.load(std::memory_order_acquire);
    if (rate <= 0.01f || std::fabs(rate - 1.0f) <= 1e-3f || speed <= 0.0f) return speed;
    const float adjusted = speed / rate;
    if (logger_ && diag_speed_logs_.fetch_add(1, std::memory_order_relaxed) < 24) {
        char buf[128];
        std::snprintf(buf, sizeof(buf), "LogicChart::create speed held: %.4f / %.2f = %.4f",
                      speed, rate, adjusted);
        logger_->log(ARK_LOG_INFO, "GameplayTiming", buf);
    }
    return adjusted;
}

void GameplayTimingService::claim_control(std::string_view mod_id) {
    std::lock_guard lock(mutex_);
    owner_ = mod_id;
}

void GameplayTimingService::unregister_mod(std::string_view mod_id) {
    if (mod_id.empty()) return;
    std::lock_guard lock(mutex_);
    if (owner_ != mod_id) return;
    reset_controls();
}

void GameplayTimingService::reset_clock_history(bool reset_offsets) {
    last_real_ms_.store(0, std::memory_order_relaxed);
    seek_remainder_ = 0.0;
    sync_.reset();
    if (reset_offsets) {
        captured_base_offset_ = false;
        base_total_offset_ms_ = 0;
        base_aff_offset_ms_ = 0;
        last_applied_offset_ms_ = 0;
    }
}

void GameplayTimingService::reset_controls() {
    sync_.reset(TimingPolicy{});
    last_real_ms_.store(0, std::memory_order_relaxed);
    seek_remainder_ = 0.0;
    clock_rate_.store(1.0f, std::memory_order_release);
    preserve_scroll_speed_.store(false, std::memory_order_release);
    if (audio_) {
        audio_->set_desired_song_rate(1.0f);
    }
    note_hide_before_ms_.store(INT32_MIN, std::memory_order_release);
    note_hide_after_ms_.store(INT32_MAX, std::memory_order_release);
    set_previewing_notes(false);
    relaunching_scene_.store(nullptr, std::memory_order_release);
    owner_.clear();
}

bool GameplayTimingService::require_offline_and_latch(std::string_view reason) {
    if (sandbox_mode_.load(std::memory_order_acquire) != ARK_SANDBOX_OFFLINE) {
        if (logger_) logger_->log(ARK_LOG_WARN, "GameplayTiming",
                                  "Refused timeline mutation outside ARK_SANDBOX_OFFLINE: " + std::string(reason));
        return false;
    }
    if (isolator_) {
        isolator_->latch_chart_not_saved(reason);
    }
    return true;
}

int64_t GameplayTimingService::monotonic_ms() {
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    return std::chrono::duration_cast<std::chrono::milliseconds>(now).count();
}

void* GameplayTimingService::active_game_model() const {
    if (!registry_) return nullptr;
    void* scene = active_scene_.load(std::memory_order_acquire);
    if (!scene) return nullptr;
    return bindings::GameSceneView(scene, bindings_.get()).game_model().raw();
}

void* GameplayTimingService::active_chart_clock() const {
    void* gm = active_game_model();
    if (!gm) return nullptr;
    return bindings::GameModelView(gm, bindings_.get()).timeline().raw();
}

int32_t GameplayTimingService::read_chart_time_ms(const void* clock_obj) const {
    if (!clock_obj) return -3000;
    const bindings::GameTimelineView tl(clock_obj, bindings_.get());
    const uint8_t arrived = tl.clock_arrived();
    const int32_t offset  = tl.clock_offset();
    if (arrived != 0) {
        return tl.clock_current() - offset;
    }
    const int32_t seek = tl.clock_seek();
    return seek - offset + (seek <= 0 ? -3000 : 0);
}

int32_t GameplayTimingService::compute_seek_delta(int32_t current_time_ms,
                                                  int32_t current_seek_ms,
                                                  int32_t target_ms) noexcept {
    // Verified in GameTimeline::update (0x165b3ac..0x165b490) and GameModel::seek (0x13685a4..0x1368628):
    // chart_time = (elapsed - offset) + (seek <= 0 ? -3000 : 0) + seek.
    // Crossing seek == 0 adds/removes 3000ms, so compensate when computing the native delta.
    const int64_t old_bias = (current_seek_ms <= 0) ? -3000 : 0;
    const int64_t raw_delta = static_cast<int64_t>(target_ms) - static_cast<int64_t>(current_time_ms);
    const int64_t delta_pos = raw_delta + old_bias;
    if (static_cast<int64_t>(current_seek_ms) + delta_pos > 0) {
        return static_cast<int32_t>(std::clamp<int64_t>(delta_pos, INT32_MIN, INT32_MAX));
    }
    const int64_t delta_neg = raw_delta + (old_bias + 3000);
    if (static_cast<int64_t>(current_seek_ms) + delta_neg <= 0) {
        return static_cast<int32_t>(std::clamp<int64_t>(delta_neg, INT32_MIN, INT32_MAX));
    }
    const int64_t fallback = (target_ms > 0) ? (1 - static_cast<int64_t>(current_seek_ms))
                                             : (-static_cast<int64_t>(current_seek_ms));
    return static_cast<int32_t>(std::clamp<int64_t>(fallback, INT32_MIN, INT32_MAX));
}

bool GameplayTimingService::seek_to(int32_t target_ms, bool with_audio) {
    if (!registry_) return false;
    if (!require_offline_and_latch("timeline_seek")) return false;
    void* gm = active_game_model();
    void* clk = active_chart_clock();
    if (!gm || !clk || !native_seek_) return false;
    const int32_t current = read_chart_time_ms(clk);
    const int32_t cur_seek = bindings::GameTimelineView(clk, bindings_.get()).clock_seek();
    const int32_t delta = compute_seek_delta(current, cur_seek, target_ms);
    native_seek_(gm, delta, with_audio ? 1 : 0);
    if (with_audio && audio_ && target_ms < current) audio_->clear_gameplay_hit_sfx_history();
    note_timeline_seeked(read_chart_time_ms(clk));
    if (logger_) {
        logger_->log(ARK_LOG_INFO, "GameplayTiming",
                     "native seek: " + std::to_string(current) + " -> " + std::to_string(target_ms) +
                         " (seek=" + std::to_string(cur_seek) + ", delta=" + std::to_string(delta) +
                         ", audio=" + (with_audio ? "1" : "0") + ")");
    }
    return true;
}

void GameplayTimingService::note_timeline_seeked(int32_t chart_time_ms) {
    chart_time_ms_.store(chart_time_ms, std::memory_order_release);
    reset_clock_history(false);
}

bool GameplayTimingService::initialize_music_origin() {
    const auto update = slots_ ? slots_->clock_update.load_next() : nullptr;
    const bindings::GameTimelineView clock(active_chart_clock(), bindings_.get());
    if (!update || !clock || !clock.clock_arrived() || !audio_) return false;
    if (clock.audio_started()) return true;
    const auto start_offset = clock.music_start_offset();
    if (!start_offset || !require_offline_and_latch("seek_music_origin")) return false;

    update(clock.raw());
    if (clock.audio_started()) return true;
    const auto frozen = clock.clock_frozen();
    const auto previous_offset = clock.clock_offset();
    const int64_t prime_offset = static_cast<int64_t>(clock.clock_current()) + *start_offset - 1;
    if (prime_offset < INT32_MIN || prime_offset > INT32_MAX) return false;
    clock.set_clock_frozen(0);
    clock.set_clock_offset(static_cast<int32_t>(prime_offset));
    update(clock.raw());
    clock.set_clock_frozen(frozen);
    if (clock.audio_started()) return audio_->set_bgm_paused(true, 0);
    clock.set_clock_offset(previous_offset);
    return false;
}

bool GameplayTimingService::restart_at(int32_t start_ms) {
    if (!registry_) return false;
    void* scene = active_scene_.load(std::memory_order_acquire);
    if (!scene || !relaunch_ || !require_offline_and_latch("timeline_restart")) return false;
    const int64_t now = monotonic_ms();
    if (relaunching_scene_.load(std::memory_order_acquire) == scene &&
        now < relaunch_guard_until_.load(std::memory_order_acquire)) {
        if (logger_) {
            logger_->log(ARK_LOG_DEBUG, "GameplayTiming",
                         "Skipped relaunch(" + std::to_string(start_ms) + "): previous relaunch still settling");
        }
        return false;
    }

    auto orig_relaunch = slots_ ? slots_->relaunch.load_next() : nullptr;
    if (!orig_relaunch) orig_relaunch = relaunch_;

    const bool mid_start = (start_ms > -3000);
    if (mid_start) {
        // The new scene copies the model's current time as its native start time.
        if (!seek_to(start_ms, /*with_audio=*/true)) {
            if (logger_) {
                logger_->log(ARK_LOG_WARN, "GameplayTiming",
                             "restart_at(" + std::to_string(start_ms) + "): native seek unavailable");
            }
            return false;
        }
        // Native seek can leave the cached steady time at the paused frame until the next tick.
        const bindings::GameTimelineView clock(active_chart_clock(), bindings_.get());
        if (clock && clock.use_override()) {
            const int64_t start_clock = static_cast<int64_t>(start_ms) + clock.audio_offset_ms();
            if (start_clock >= INT32_MIN && start_clock <= INT32_MAX) {
                clock.set_override_ms(static_cast<int32_t>(start_clock));
            }
        }
    }

    relaunching_scene_.store(scene, std::memory_order_release);
    relaunch_guard_until_.store(now + kRelaunchGuardMs, std::memory_order_release);
    reset_clock_history(true);
    if (audio_) {
        audio_->set_desired_song_rate(clock_rate());
    }
    if (logger_) {
        logger_->log(ARK_LOG_INFO, "GameplayTiming",
                     "relaunch(" + std::to_string(start_ms) + ", mid_start=" +
                         (mid_start ? "1" : "0") + ", rate=" + std::to_string(clock_rate()) + ")");
    }
    orig_relaunch(scene, mid_start ? 1 : 0);
    return true;
}

int32_t GameplayTimingService::compute_scaled_timeline_offset(int32_t aff_offset_ms,
                                                              int32_t base_total_offset_ms,
                                                              float rate,
                                                              bool scale_device_offset) noexcept {
    if (!scale_device_offset || !std::isfinite(rate)) return base_total_offset_ms;
    const float clamped = std::clamp(rate, kMinClockRate, kMaxClockRate);
    if (std::fabs(clamped - 1.0f) < 1e-4f) return base_total_offset_ms;
    const int64_t device_offset = static_cast<int64_t>(base_total_offset_ms) - static_cast<int64_t>(aff_offset_ms);
    const int64_t scaled_device = static_cast<int64_t>(std::llround(static_cast<double>(device_offset) * clamped));
    return static_cast<int32_t>(std::clamp<int64_t>(
        static_cast<int64_t>(aff_offset_ms) + scaled_device, INT32_MIN, INT32_MAX));
}

int32_t GameplayTimingService::compute_smooth_sync_correction(int32_t drift_ms,
                                                              int64_t since_last_sync_ms,
                                                              bool smooth_audio_sync) noexcept {
    TimingPolicy policy;
    policy.smooth_audio_sync = smooth_audio_sync;
    return AudioClockSync::correction(drift_ms, since_last_sync_ms, policy);
}

bool GameplayTimingService::set_timing_policy(TimingPolicy policy) {
    if (!policy.valid() || (isolator_ && isolator_->is_playfield_controlled())) return false;
    if (!require_offline_and_latch("timeline_policy")) return false;
    sync_.reset(policy);
    return true;
}

TimingPolicy GameplayTimingService::timing_policy() const noexcept {
    return sync_.policy();
}

std::optional<ClockSample> GameplayTimingService::clock_sample() const {
    return sync_.snapshot();
}

void GameplayTimingService::handle_clock_update_post(void* clock_obj) {
    if (!clock_obj) return;
    void* gm_raw = active_game_model();
    if (!gm_raw) return;
    const auto& b = bindings_.get();
    const bindings::GameModelView gm(gm_raw, b);
    void* chart_clk = gm.timeline().raw();
    if (!chart_clk) return;

    const bindings::GameTimelineView tl(chart_clk, b);
    const bool offline = sandbox_mode_.load(std::memory_order_acquire) == ARK_SANDBOX_OFFLINE;
    const float rate = offline ? clock_rate() : 1.0f;
    const bool arrived = tl.clock_arrived() != 0;
    const bool frozen = tl.clock_frozen() != 0;

    if (!captured_base_offset_) {
        base_total_offset_ms_ = tl.clock_offset();
        const auto chart = gm.logic_chart();
        base_aff_offset_ms_ = chart ? chart.audio_offset() : 0;
        last_applied_offset_ms_ = base_total_offset_ms_;
        captured_base_offset_ = true;
    }
    const auto policy = offline ? timing_policy() : TimingPolicy{};
    if (offline) {
        const bool scale_dev = policy.scale_device_offset;
        const int32_t desired_offset = compute_scaled_timeline_offset(
            base_aff_offset_ms_, base_total_offset_ms_, rate, scale_dev);
        if (desired_offset != last_applied_offset_ms_) {
            tl.set_clock_offset(desired_offset);
            last_applied_offset_ms_ = desired_offset;
        }
    }

    if (offline && arrived && !frozen && (rate != 1.0f || policy.sample_at_unity)) {
        const int64_t now_ms = monotonic_ms();
        const int64_t prev_ms = last_real_ms_.exchange(now_ms, std::memory_order_relaxed);
        const int64_t elapsed = prev_ms > 0 ? std::min<int64_t>(now_ms - prev_ms, 100) : 0;
        if (elapsed > 0) {
            seek_remainder_ += static_cast<double>(elapsed) * (static_cast<double>(rate) - 1.0);
            const int32_t whole = static_cast<int32_t>(seek_remainder_);
            if (whole != 0) {
                seek_remainder_ -= static_cast<double>(whole);
                tl.set_clock_origin(tl.clock_origin() - whole);
            }
        }
        const auto correction = audio_ ? sync_.poll(*audio_, now_ms, read_chart_time_ms(chart_clk),
                                                     tl.audio_start_chart_ms(), rate != 1.0f) : 0;
        if (correction) {
            const auto origin = static_cast<uint32_t>(tl.clock_origin()) - static_cast<uint32_t>(correction);
            tl.set_clock_origin(static_cast<int32_t>(origin));
        }
    } else if (last_real_ms_.load(std::memory_order_relaxed) != 0) {
        reset_clock_history(false);
    }

    if (audio_) {
        audio_->set_desired_song_rate(rate);
    }

    const int32_t chart_time = read_chart_time_ms(chart_clk);
    chart_time_ms_.store(chart_time, std::memory_order_release);
}

void GameplayTimingService::apply_note_cutoff_to_logic_chart(void* logic_chart) const {
    if (!logic_chart) return;
    if (previewing_notes_.load(std::memory_order_acquire)) return;
    if (isolator_ && isolator_->is_playfield_controlled()) return;
    if (sandbox_mode_.load(std::memory_order_acquire) != ARK_SANDBOX_OFFLINE) return;
    const int32_t cutoff_a = note_hide_before_ms_.load(std::memory_order_acquire);
    const int32_t cutoff_b = note_hide_after_ms_.load(std::memory_order_acquire);
    if (cutoff_a == INT32_MIN && cutoff_b == INT32_MAX) return;

    const auto& b = bindings_.get();
    const auto all_notes = read_mem<PtrVecRaw>(logic_chart, b.gameplay.logic_chart_all_notes_begin_offset);
    size_t note_count = 0;
    if (!valid_ptr_vec(all_notes, note_count) || note_count == 0) return;

    size_t suppressed_full = 0;
    size_t suppressed_partial = 0;
    for (size_t i = 0; i < note_count; ++i) {
        void* note = all_notes.begin[i];
        const std::string_view rtti = rtti_name_of(note);
        const bool is_arc = (rtti == "12LogicArcNote");
        const bool is_hold = (rtti == "13LogicHoldNote");
        if (!is_arc && !is_hold && rtti != "12LogicTapNote" && rtti != "15LogicArcTapNote" &&
            rtti != "14LogicFlickNote") continue;

        const bindings::LogicNoteView nview(note, b);
        const int32_t start_ms = nview.start_time_ms();
        const int32_t raw_end_ms = nview.end_time_ms();
        const int32_t end_ms = (raw_end_ms >= start_ms) ? raw_end_ms : start_ms;

        const bool entirely_before_a = (cutoff_a != INT32_MIN && end_ms < cutoff_a);
        const bool entirely_after_b = (cutoff_b != INT32_MAX && start_ms > cutoff_b);
        const bool spans_a = (cutoff_a != INT32_MIN && start_ms < cutoff_a && end_ms >= cutoff_a);
        const bool spans_b = (cutoff_b != INT32_MAX && start_ms <= cutoff_b && end_ms > cutoff_b);
        if (!entirely_before_a && !entirely_after_b && !spans_a && !spans_b) continue;

        if (entirely_before_a || entirely_after_b) {
            suppress_single_logic_note(note, b);
            if (is_arc || is_hold) {
                mark_judge_points_outside(note, cutoff_a, cutoff_b, /*force_all=*/true, b);
            }
            ++suppressed_full;
        } else if (is_arc || is_hold) {
            // Long note spanning across cutoff A and/or strict cutoff B:
            // suppress judge points strictly outside [A, B] (keeping t == A and t == B active).
            mark_judge_points_outside(note, cutoff_a, cutoff_b, /*force_all=*/false, b);
            ++suppressed_partial;
        }
        if (is_arc) {
            const auto taps = read_mem<PtrVecRaw>(note, b.gameplay.logic_arc_arctaps_begin_offset);
            size_t tap_count = 0;
            if (valid_ptr_vec(taps, tap_count)) {
                for (size_t j = 0; j < tap_count; ++j) {
                    const bindings::LogicNoteView tap(taps.begin[j], b);
                    if (tap && (tap.start_time_ms() < cutoff_a || tap.start_time_ms() > cutoff_b)) {
                        suppress_single_logic_note(tap.raw(), b);
                    }
                }
            }
        }
    }
    if (logger_) {
        logger_->log(ARK_LOG_INFO, "GameplayTiming",
                     "Suppressed logic notes outside [" +
                         (cutoff_a == INT32_MIN ? std::string("-inf") : std::to_string(cutoff_a)) + ", " +
                         (cutoff_b == INT32_MAX ? std::string("+inf") : std::to_string(cutoff_b)) +
                         "] ms: full=" + std::to_string(suppressed_full) +
                         " partial=" + std::to_string(suppressed_partial));
    }
}

void GameplayTimingService::apply_note_visibility_cutoff(void* render_note,
                                                         void* logic_note,
                                                         uint8_t note_kind) const {
    if (!render_note || !logic_note) return;
    if (previewing_notes_.load(std::memory_order_acquire)) return;
    if (isolator_ && isolator_->is_playfield_controlled()) return;
    if (sandbox_mode_.load(std::memory_order_relaxed) != ARK_SANDBOX_OFFLINE) return;
    const int32_t cutoff_a = note_hide_before_ms_.load(std::memory_order_relaxed);
    const int32_t cutoff_b = note_hide_after_ms_.load(std::memory_order_relaxed);
    if (cutoff_a == INT32_MIN && cutoff_b == INT32_MAX) return;

    const auto& b = bindings_.get();
    const bindings::LogicNoteView nview(logic_note, b);
    const int32_t start_ms = nview.start_time_ms();
    const int32_t raw_end_ms = nview.end_time_ms();
    const int32_t end_ms = (raw_end_ms >= start_ms) ? raw_end_ms : start_ms;

    const bool entirely_before_a = (cutoff_a != INT32_MIN && end_ms < cutoff_a);
    const bool entirely_after_b = (cutoff_b != INT32_MAX && start_ms > cutoff_b);
    const bool spans_a = (cutoff_a != INT32_MIN && start_ms < cutoff_a && end_ms >= cutoff_a);
    const bool spans_b = (cutoff_b != INT32_MAX && start_ms <= cutoff_b && end_ms > cutoff_b);
    if (!entirely_before_a && !entirely_after_b && !spans_a && !spans_b) return;

    const bool is_arc = (note_kind == 2) || (note_kind == 255 && rtti_name_of(render_note) == "13RenderArcNote");
    const bool is_hold = (note_kind == 1) || (note_kind == 255 && rtti_name_of(render_note) == "14RenderHoldNote");
    const bindings::RenderNoteView rview(render_note, b);

    if (entirely_before_a || entirely_after_b) {
        // Re-assert LogicNote suppression every frame so GameModel::seek/fast-forward cannot re-arm Losts.
        suppress_single_logic_note(logic_note, b);
        if (is_arc || is_hold) {
            mark_judge_points_outside(logic_note, cutoff_a, cutoff_b, /*force_all=*/true, b);
        }
        set_node_visible_raw(render_note, false, b);
        if (is_arc) {
            // RenderArcNote's floor/head helper dot (`img/1080/arc_cap.png` at +0x2D0) is attached
            // directly to TrackLayer rather than as a child of RenderArcNote, so hide it explicitly!
            if (const auto arc_cap = rview.arc_cap_sprite()) {
                arc_cap.set_visible(false);
            }
        }
    } else if (is_arc || is_hold) {
        mark_judge_points_outside(logic_note, cutoff_a, cutoff_b, /*force_all=*/false, b);
    }
}

bool GameplayTimingService::set_clock_rate(float rate) {
    if (!std::isfinite(rate)) return false;
    const float clamped = std::clamp(rate, kMinClockRate, kMaxClockRate);
    if (clamped != 1.0f) {
        if (isolator_ && isolator_->is_playfield_controlled()) return false;
        if (!require_offline_and_latch("timeline_rate")) return false;
    }
    if (clock_rate_.exchange(clamped, std::memory_order_acq_rel) != clamped) reset_clock_history(false);
    if (audio_) {
        audio_->set_desired_song_rate(clamped);
        const auto st = audio_->rate_status();
        if (st.fallback_active && st.applied_rate > 0.0f && st.applied_rate < clamped - 1e-4f) {
            // Keep chart clock locked to audio's rolled-back rate (e.g. 2.00x on Stage-2 DSP failure).
            clock_rate_.store(st.applied_rate, std::memory_order_release);
        }
    }
    return true;
}

bool GameplayTimingService::set_preserve_scroll_speed(bool enabled) {
    if (enabled && isolator_ && isolator_->is_playfield_controlled()) return false;
    if (enabled && !require_offline_and_latch("timeline_scroll_speed_hold")) {
        return false;
    }
    preserve_scroll_speed_.store(enabled, std::memory_order_release);
    return true;
}

bool GameplayTimingService::set_note_hide_before_ms(int32_t cutoff_ms) {
    if (cutoff_ms != INT32_MIN && isolator_ && isolator_->is_playfield_controlled()) return false;
    if (cutoff_ms != INT32_MIN) {
        if (!require_offline_and_latch("timeline_note_visibility")) return false;
    }
    note_hide_before_ms_.store(cutoff_ms, std::memory_order_release);
    return true;
}

bool GameplayTimingService::set_note_hide_after_ms(int32_t cutoff_ms) {
    if (cutoff_ms != INT32_MAX && isolator_ && isolator_->is_playfield_controlled()) return false;
    if (cutoff_ms != INT32_MAX) {
        if (!require_offline_and_latch("timeline_note_visibility_end")) return false;
    }
    note_hide_after_ms_.store(cutoff_ms, std::memory_order_release);
    return true;
}

} // namespace ark::runtime
