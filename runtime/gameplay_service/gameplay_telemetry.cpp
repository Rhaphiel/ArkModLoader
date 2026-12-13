#include "gameplay_service/gameplay_telemetry.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <mutex>
#include <optional>

#include "ark/core/shadow_vtable_manager.hpp"
#include "game/targets.hpp"

namespace ark::runtime {

namespace {

constexpr std::string_view kHookOwner = "ark:gameplay_telemetry";
using GameUpdateFn = void (*)(void* game_scene, float dt);
using GameSetPausedFn = void (*)(void* game_scene, bool paused, bool show_overlay);
using GameNoteJudgedFn = void (*)(void* game_scene, void* logic_note, int judge_type, int early_late);
using GameNoteMissedFn = void (*)(void* model_delegate, void* logic_note);
using GameFinishFn = void (*)(void* game_scene, bool is_early_or_lost);

struct NoteVTableMap {
    uintptr_t tap = 0;
    uintptr_t hold = 0;
    uintptr_t arc = 0;
    uintptr_t arctap = 0;
    uintptr_t flick = 0;
};

struct TelemetryHookState {
    std::atomic<void* const*> next_update{nullptr};
    std::atomic<void* const*> next_set_paused{nullptr};
    std::atomic<void* const*> next_note_judged{nullptr};
    std::atomic<void* const*> next_delegate_judge{nullptr};
    std::atomic<void* const*> next_delegate_miss{nullptr};
    std::atomic<void* const*> next_finish{nullptr};
    std::atomic<void**> hooked_scene_vtable{nullptr};
    std::atomic<void*> active_scene{nullptr};
    std::atomic<ArkSandboxMode> sandbox_mode{ARK_SANDBOX_STANDARD};
    std::atomic<void*> finish_suppressed_scene{nullptr};
    std::atomic<const bindings::ResolvedBindings*> bindings{&bindings::ResolvedBindings::baseline()};

    mutable std::mutex mutex;
    NoteVTableMap note_vtables{};
    GameplayTelemetry stats{};
    double welford_m2 = 0.0;
    struct Sub {
        uint64_t id = 0;
        NoteJudgedListener cb;
        NoteJudgedDetailListener detail_cb;
    };
    std::vector<Sub> judge_subs;
    FrameTickListener tick_cb;
    GameFinishListener finish_cb;
    uint64_t next_sub_id = 1;
};

TelemetryHookState& state() {
    static TelemetryHookState s;
    return s;
}

template <typename T>
T read_mem(const void* base, size_t offset) noexcept {
    T v{};
    if (!base) return v;
    std::memcpy(&v, static_cast<const uint8_t*>(base) + offset, sizeof(T));
    return v;
}

const bindings::ResolvedBindings& active_bindings() noexcept {
    const auto* b = state().bindings.load(std::memory_order_acquire);
    return b ? *b : bindings::ResolvedBindings::baseline();
}

void** find_model_delegate_vtable(const core::IBinaryImage& image,
                                  const core::ResolvedClass& scene,
                                  const bindings::ResolvedBindings& b) {
    using S = bindings::GameplaySeams;
    const auto& gl = b.gameplay;
    const auto base = std::find_if(scene.bases.begin(), scene.bases.end(),
        [](const core::BaseClassLink& link) { return link.name == "GameModelDelegate"; });
    if (base == scene.bases.end() || base->byte_offset != gl.game_model_delegate_offset) return nullptr;

    const auto relro = image.relro_section();
    const uintptr_t header = scene.vtable_vaddr + scene.vfunc_count() * sizeof(uintptr_t);
    if (!relro || !relro->contains_vaddr(header + sizeof(uintptr_t) - 1) ||
        read_mem<int64_t>(relro->vaddr_to_ptr(header), 0) != -static_cast<int64_t>(gl.game_model_delegate_offset) ||
        image.read_relro_pointer(header + sizeof(uintptr_t)) != scene.typeinfo_vaddr) return nullptr;

    const uintptr_t table = header + 2 * sizeof(uintptr_t);
    core::SignatureResolver sig(image);
    const auto missed = sig.verify_entry(S::kModelDelegateNoteMissedThunk);
    const auto judged = sig.verify_entry(S::kModelDelegateNoteJudgedThunk);
    if (!missed || !judged ||
        image.read_relro_pointer(table + gl.model_delegate_note_missed_slot * sizeof(uintptr_t)) != missed ||
        image.read_relro_pointer(table + gl.model_delegate_note_judged_slot * sizeof(uintptr_t)) != judged) {
        return nullptr;
    }
    return reinterpret_cast<void**>(table);
}

std::optional<int32_t> read_game_scene_time_ms(const void* game_scene,
                                               const bindings::ResolvedBindings& b) noexcept {
    if (!game_scene) return std::nullopt;
    const auto game = bindings::GameSceneView(game_scene, b).game_model();
    if (!game) return std::nullopt;
    const auto tl = game.timeline();
    if (!tl) return std::nullopt;
    return tl.effective_time_ms();
}

NoteKind classify_note_kind(const void* logic_note, const NoteVTableMap& vts) noexcept {
    if (!logic_note) return NoteKind::Unknown;
    const uintptr_t vt = read_mem<uintptr_t>(logic_note, 0);
    if (vt != 0) {
        if (vt == vts.tap) return NoteKind::Tap;
        if (vt == vts.hold) return NoteKind::Hold;
        if (vt == vts.arc) return NoteKind::Arc;
        if (vt == vts.arctap) return NoteKind::ArcTap;
        if (vt == vts.flick) return NoteKind::Flick;
    }
    return NoteKind::Unknown;
}

void populate_note_event(const void* game_scene,
                         const void* logic_note,
                         int judge_type,
                         int early_late,
                         const NoteVTableMap& vts,
                         const bindings::ResolvedBindings& b,
                         NoteJudgedEvent& ev) noexcept {
    ev.judge_type = judge_type;
    ev.early_late = early_late;
    if (!logic_note) return;

    const bindings::LogicNoteView nview(logic_note, b);
    ev.note_kind = classify_note_kind(logic_note, vts);
    ev.timing_group = nview.timing_group();
    ev.note_time_ms = nview.start_time_ms();
    ev.note_end_ms  = nview.end_time_ms();
    ev.note_id      = nview.note_id();

    if (const auto pos = nview.start_pos()) {
        ev.x    = pos.x();
        ev.y    = pos.y();
        ev.lane = pos.lane();
    }

    const auto hit_time = read_game_scene_time_ms(game_scene, b);
    ev.hit_time_ms = hit_time.value_or(0);
    using C = bindings::GameplayConstants;
    if (judge_type == C::kJudgeLost && early_late == C::kEarlyLateNone) {
        // The native miss callback carries no direction. ArcTap can miss before its scheduled time.
        ev.early_late = ev.note_kind == NoteKind::ArcTap && hit_time && *hit_time < ev.note_time_ms
            ? C::kEarlyLateEarly : C::kEarlyLateLate;
    }

    // Point notes (Tap / ArcTap / Flick) have note_end_ms == note_time_ms;
    // Hold / Arc ticks have note_end_ms > note_time_ms and carry no single-hit timing delta.
    const bool is_point_note = (ev.note_kind == NoteKind::Tap ||
                                ev.note_kind == NoteKind::ArcTap ||
                                ev.note_kind == NoteKind::Flick ||
                                (ev.note_kind == NoteKind::Unknown && ev.note_end_ms == ev.note_time_ms));
    if (is_point_note && hit_time && (judge_type != C::kJudgeLost || ev.early_late == C::kEarlyLateEarly)) {
        const int32_t raw_delta = ev.hit_time_ms - ev.note_time_ms;
        if (raw_delta >= -500 && raw_delta <= 500) {
            ev.delta_ms = raw_delta;
            ev.has_timing_delta = true;
        }
    }
}

void hooked_game_scene_update(void* game_scene, float dt) {
    auto& st = state();
    st.active_scene.store(game_scene, std::memory_order_release);

    FrameTickListener tick_to_fire;
    {
        std::lock_guard lock(st.mutex);
        tick_to_fire = st.tick_cb;
        if (!st.stats.paused && dt > 0.0f) {
            ++st.stats.ticks;
            st.stats.elapsed_ms += static_cast<double>(dt) * 1000.0;
        }
    }

    if (tick_to_fire) tick_to_fire(dt);
    if (auto orig = core::load_chained_next<GameUpdateFn>(st.next_update)) {
        orig(game_scene, dt);
    }
}

void hooked_game_scene_set_paused(void* game_scene, bool paused, bool show_overlay) {
    auto& st = state();
    st.active_scene.store(game_scene, std::memory_order_release);
    {
        std::lock_guard lock(st.mutex);
        st.stats.paused = paused;
    }
    if (auto orig = core::load_chained_next<GameSetPausedFn>(st.next_set_paused)) {
        orig(game_scene, paused, show_overlay);
    }
}

void record_note_judged(void* game_scene, void* logic_note, int judge_type, int early_late) {
    using C = bindings::GameplayConstants;
    auto& st = state();
    st.active_scene.store(game_scene, std::memory_order_release);
    const auto& b = active_bindings();

    NoteJudgedEvent ev{};
    GameplayTelemetry snapshot{};
    std::vector<NoteJudgedListener> legacy_callbacks;
    std::vector<NoteJudgedDetailListener> detail_callbacks;
    {
        std::lock_guard lock(st.mutex);
        populate_note_event(game_scene, logic_note, judge_type, early_late, st.note_vtables, b, ev);

        // Binary-verified enum (UILayer::showJudge 0x7c5ee8..0x7c6180):
        //   0 = MAX_PURE (shiny pure), 1 = PURE (early/late pure), 2 = FAR, 3 = LOST
        if (judge_type == C::kJudgeMaxPure) {
            ++st.stats.max_pure_count;
            ++st.stats.pure_count;
            ++st.stats.current_combo;
        } else if (judge_type == C::kJudgePure) {
            ++st.stats.pure_count;
            ++st.stats.current_combo;
        } else if (judge_type == C::kJudgeFar) {
            ++st.stats.far_count;
            ++st.stats.current_combo;
        } else {
            ++st.stats.lost_count;
            st.stats.current_combo = 0;
        }
        if (st.stats.current_combo > st.stats.max_combo) {
            st.stats.max_combo = st.stats.current_combo;
        }

        // Binary-verified Early/Late enum (0x7c613c..0x7c6180): 0 = NONE, 1 = EARLY, 2 = LATE
        if (early_late == C::kEarlyLateEarly) {
            ++st.stats.early_count;
        } else if (early_late == C::kEarlyLateLate) {
            ++st.stats.late_count;
        }

        // Online Welford variance for osu-style Unstable Rate (UR = 10 * stddev(delta_ms))
        if (ev.has_timing_delta) {
            st.stats.last_delta_ms = ev.delta_ms;
            ++st.stats.timed_hit_count;
            const double n = static_cast<double>(st.stats.timed_hit_count);
            const double x = static_cast<double>(ev.delta_ms);
            const double d1 = x - st.stats.mean_delta_ms;
            st.stats.mean_delta_ms += d1 / n;
            const double d2 = x - st.stats.mean_delta_ms;
            st.welford_m2 += d1 * d2;
            const double variance = (st.stats.timed_hit_count > 0) ? (st.welford_m2 / n) : 0.0;
            st.stats.unstable_rate = 10.0 * std::sqrt(std::max(0.0, variance));
        }

        snapshot = st.stats;
        legacy_callbacks.reserve(st.judge_subs.size());
        detail_callbacks.reserve(st.judge_subs.size());
        for (const auto& sub : st.judge_subs) {
            if (sub.cb) legacy_callbacks.push_back(sub.cb);
            if (sub.detail_cb) detail_callbacks.push_back(sub.detail_cb);
        }
    }

    for (const auto& cb : legacy_callbacks) {
        cb(judge_type, early_late, snapshot);
    }
    for (const auto& cb : detail_callbacks) {
        cb(ev, snapshot);
    }

}

void hooked_game_scene_note_judged(void* game_scene, void* logic_note, int judge_type, int early_late) {
    record_note_judged(game_scene, logic_note, judge_type, early_late);
    if (auto orig = core::load_chained_next<GameNoteJudgedFn>(state().next_note_judged)) {
        orig(game_scene, logic_note, judge_type, early_late);
    }
}

void hooked_model_delegate_note_judged(void* delegate, void* logic_note, int judge_type, int early_late) {
    auto* scene = static_cast<uint8_t*>(delegate) - active_bindings().gameplay.game_model_delegate_offset;
    record_note_judged(scene, logic_note, judge_type, early_late);
    if (auto orig = core::load_chained_next<GameNoteJudgedFn>(state().next_delegate_judge)) {
        orig(delegate, logic_note, judge_type, early_late);
    }
}

void hooked_model_delegate_note_missed(void* delegate, void* logic_note) {
    using C = bindings::GameplayConstants;
    auto* scene = static_cast<uint8_t*>(delegate) - active_bindings().gameplay.game_model_delegate_offset;
    record_note_judged(scene, logic_note, C::kJudgeLost, C::kEarlyLateNone);
    if (auto orig = core::load_chained_next<GameNoteMissedFn>(state().next_delegate_miss)) {
        orig(delegate, logic_note);
    }
}

void hooked_game_scene_finish(void* game_scene, bool is_early_or_lost) {
    auto& st = state();
    if (st.sandbox_mode.load(std::memory_order_acquire) == ARK_SANDBOX_OFFLINE &&
        st.finish_suppressed_scene.load(std::memory_order_acquire) == game_scene) {
        return;
    }
    if (auto orig = core::load_chained_next<GameFinishFn>(st.next_finish)) {
        orig(game_scene, is_early_or_lost);
    }
    GameFinishListener cb;
    {
        std::lock_guard lock(st.mutex);
        cb = st.finish_cb;
    }
    if (cb) cb(game_scene, is_early_or_lost);
}

} // namespace

GameplayTelemetryService::GameplayTelemetryService(const core::RttiResolver& resolver,
                                                   core::NativeHookRegistry& hook_registry,
                                                   core::ILogger* logger)
    : resolver_(resolver), hook_registry_(hook_registry), logger_(logger) {
    bindings_.set_from_image(resolver_.image());
    state().bindings.store(&bindings_.get(), std::memory_order_release);
}

GameplayTelemetryService::~GameplayTelemetryService() {
    uninstall();
}

void GameplayTelemetryService::set_bindings(std::shared_ptr<const bindings::ResolvedBindings> bindings) {
    bindings_.set(std::move(bindings));
    state().bindings.store(&bindings_.get(), std::memory_order_release);
}

void GameplayTelemetryService::set_note_vtables(uintptr_t tap_vt,
                                             uintptr_t hold_vt,
                                             uintptr_t arc_vt,
                                             uintptr_t arctap_vt,
                                             uintptr_t flick_vt) noexcept {
    std::lock_guard lock(state().mutex);
    state().note_vtables = NoteVTableMap{tap_vt, hold_vt, arc_vt, arctap_vt, flick_vt};
}

bool GameplayTelemetryService::install(ArkSandboxMode sandbox_mode, const core::IBinaryImage* image) {
    if (installed_) return true;
    const core::ResolvedClass* gs = resolver_.find_class(bindings::CoreTargetNames::kGameScene);
    if (!gs) {
        if (logger_) logger_->log(ARK_LOG_ERROR, "GameplayTelemetry", "Failed to resolve GameScene RTTI vtable");
        return false;
    }

    auto vt_of = [&](std::string_view name) -> uintptr_t {
        if (const auto* c = resolver_.find_class(name)) return c->vtable_vaddr;
        return 0;
    };
    set_note_vtables(vt_of("LogicTapNote"),
                     vt_of("LogicHoldNote"),
                     vt_of("LogicArcNote"),
                     vt_of("LogicArcTapNote"),
                     vt_of("LogicFlickNote"));

    if (image) {
        bindings_.set_from_image(*image);
        state().bindings.store(&bindings_.get(), std::memory_order_release);
    }
    void** delegate = image ? find_model_delegate_vtable(*image, *gs, bindings_.get()) : nullptr;
    if (image && !delegate && logger_) {
        logger_->log(ARK_LOG_WARN, "GameplayTelemetry", "GameModelDelegate judgement vtable verification failed");
    }
    return install_on_vtable(reinterpret_cast<void**>(gs->vtable_vaddr), gs->vfunc_count(), sandbox_mode, delegate);
}

bool GameplayTelemetryService::install_on_vtable(void** vtable_base, size_t slot_count, ArkSandboxMode sandbox_mode,
                                              void** model_delegate_vtable) {
    if (installed_) return true;
    const auto& gl = bindings_.get().gameplay;
    state().bindings.store(&bindings_.get(), std::memory_order_release);
    if (!vtable_base || slot_count < gl.game_scene_expected_slots) {
        if (logger_) logger_->log(ARK_LOG_ERROR, "GameplayTelemetry", "GameScene vtable slot count mismatch");
        return false;
    }
    if (!hook_registry_.is_vtable_hooking_available()) {
        return false;
    }

    auto& st = state();
    st.sandbox_mode.store(sandbox_mode, std::memory_order_release);

    ArkHookResult res{};
    if (!hook_registry_.hook_vtable_slot(
            kHookOwner,
            &vtable_base[gl.game_scene_update_slot],
            reinterpret_cast<void*>(&hooked_game_scene_update),
            0,
            &res)) {
        return false;
    }
    update_handle_ = res.handle;
    st.next_update.store(res.next_fn_slot, std::memory_order_release);
    st.hooked_scene_vtable.store(vtable_base, std::memory_order_release);

    if (hook_registry_.hook_vtable_slot(
            kHookOwner,
            &vtable_base[gl.game_scene_set_paused_slot],
            reinterpret_cast<void*>(&hooked_game_scene_set_paused),
            0,
            &res)) {
        pause_handle_ = res.handle;
        st.next_set_paused.store(res.next_fn_slot, std::memory_order_release);
    }

    if (hook_registry_.hook_vtable_slot(
            kHookOwner,
            &vtable_base[gl.game_scene_note_judged_slot],
            reinterpret_cast<void*>(&hooked_game_scene_note_judged),
            0,
            &res)) {
        judge_handle_ = res.handle;
        st.next_note_judged.store(res.next_fn_slot, std::memory_order_release);
    }
    if (model_delegate_vtable) {
        if (hook_registry_.hook_vtable_slot(
                kHookOwner,
                &model_delegate_vtable[gl.model_delegate_note_judged_slot],
                reinterpret_cast<void*>(&hooked_model_delegate_note_judged),
                0,
                &res)) {
            delegate_judge_handle_ = res.handle;
            st.next_delegate_judge.store(res.next_fn_slot, std::memory_order_release);
        }
        if (hook_registry_.hook_vtable_slot(
                kHookOwner,
                &model_delegate_vtable[gl.model_delegate_note_missed_slot],
                reinterpret_cast<void*>(&hooked_model_delegate_note_missed),
                0,
                &res)) {
            delegate_miss_handle_ = res.handle;
            st.next_delegate_miss.store(res.next_fn_slot, std::memory_order_release);
        }
        if (logger_) {
            logger_->log(ARK_LOG_INFO, "GameplayTelemetry",
                "GameModelDelegate hooks: judgement=" + std::to_string(delegate_judge_handle_ != 0) +
                " miss=" + std::to_string(delegate_miss_handle_ != 0));
        }
    }

    if (vtable_base[gl.game_scene_finish_slot] != nullptr) {
        if (hook_registry_.hook_vtable_slot(
                kHookOwner,
                &vtable_base[gl.game_scene_finish_slot],
                reinterpret_cast<void*>(&hooked_game_scene_finish),
                0,
                &res)) {
            finish_handle_ = res.handle;
            st.next_finish.store(res.next_fn_slot, std::memory_order_release);
        }
    }

    installed_ = true;
    if (logger_) {
        logger_->log(ARK_LOG_INFO, "GameplayTelemetry",
                     finish_handle_ != 0
                         ? "Installed GameScene telemetry hooks with finish suppression via NativeHookRegistry"
                         : "Installed GameScene telemetry hooks via NativeHookRegistry");
    }
    return true;
}

void GameplayTelemetryService::uninstall() {
    if (!installed_) return;
    if (update_handle_ != 0) { hook_registry_.unhook(update_handle_, kHookOwner); update_handle_ = 0; }
    if (pause_handle_ != 0)  { hook_registry_.unhook(pause_handle_, kHookOwner);  pause_handle_ = 0; }
    if (judge_handle_ != 0)  { hook_registry_.unhook(judge_handle_, kHookOwner);  judge_handle_ = 0; }
    if (delegate_judge_handle_ != 0) { hook_registry_.unhook(delegate_judge_handle_, kHookOwner); delegate_judge_handle_ = 0; }
    if (delegate_miss_handle_ != 0)  { hook_registry_.unhook(delegate_miss_handle_, kHookOwner);  delegate_miss_handle_ = 0; }
    if (finish_handle_ != 0) { hook_registry_.unhook(finish_handle_, kHookOwner); finish_handle_ = 0; }

    auto& st = state();
    st.next_update.store(nullptr, std::memory_order_release);
    st.next_set_paused.store(nullptr, std::memory_order_release);
    st.next_note_judged.store(nullptr, std::memory_order_release);
    st.next_delegate_judge.store(nullptr, std::memory_order_release);
    st.next_delegate_miss.store(nullptr, std::memory_order_release);
    st.next_finish.store(nullptr, std::memory_order_release);
    st.hooked_scene_vtable.store(nullptr, std::memory_order_release);
    st.finish_suppressed_scene.store(nullptr, std::memory_order_release);
    st.active_scene.store(nullptr, std::memory_order_release);
    installed_ = false;
}

void GameplayTelemetryService::set_sandbox_mode(ArkSandboxMode mode) noexcept {
    state().sandbox_mode.store(mode, std::memory_order_release);
}

void GameplayTelemetryService::reset_telemetry(bool paused) {
    std::lock_guard lock(state().mutex);
    state().stats = GameplayTelemetry{};
    state().stats.paused = paused;
    state().welford_m2 = 0.0;
}

void GameplayTelemetryService::clear_active_scene(void* scene) noexcept {
    auto& st = state();
    if (!scene) {
        st.active_scene.store(nullptr, std::memory_order_release);
        return;
    }
    void* expected = scene;
    st.active_scene.compare_exchange_strong(expected, nullptr, std::memory_order_acq_rel);
}

GameplayTelemetry GameplayTelemetryService::telemetry() const {
    std::lock_guard lock(state().mutex);
    return state().stats;
}

bool GameplayTelemetryService::request_pause(bool paused, bool show_overlay) {
    auto& st = state();
    void* scene = st.active_scene.load(std::memory_order_acquire);
    if (!scene || !core::load_chained_next<GameSetPausedFn>(st.next_set_paused)) return false;
    hooked_game_scene_set_paused(scene, paused, show_overlay);
    return true;
}

bool GameplayTelemetryService::request_pause_for_scene(void* scene, bool paused, bool show_overlay) {
    auto& st = state();
    auto orig = core::load_chained_next<GameSetPausedFn>(st.next_set_paused);
    if (!scene || !orig) return false;
    const auto& b = bindings_.get();
    // A tracked scene can carry a cloned vtable whose entries are static
    // dispatch stubs. Check the registered class rather than the clone address.
    const auto* vtable = core::ShadowVTableManager::canonical_vtable(scene);
    void** hooked_vt = st.hooked_scene_vtable.load(std::memory_order_acquire);
    if (!vtable || (vtable != hooked_vt &&
                    vtable[b.gameplay.game_scene_set_paused_slot] !=
                        reinterpret_cast<void*>(&hooked_game_scene_set_paused))) {
        return false;
    }
    st.active_scene.store(scene, std::memory_order_release);
    orig(scene, paused, show_overlay);
    const bool now_paused = bindings::GameSceneView(scene, b).is_paused();
    std::lock_guard lock(st.mutex);
    st.stats.paused = now_paused;
    return now_paused == paused;
}

bool GameplayTelemetryService::set_finish_suppressed(void* scene, bool suppressed) noexcept {
    if (!scene) return false;
    auto& st = state();
    if (!suppressed) {
        st.finish_suppressed_scene.compare_exchange_strong(scene, nullptr, std::memory_order_acq_rel);
        return true;
    }
    if (finish_handle_ == 0 || st.sandbox_mode.load(std::memory_order_acquire) != ARK_SANDBOX_OFFLINE) return false;
    const auto* vtable = core::ShadowVTableManager::canonical_vtable(scene);
    void** hooked_vt = st.hooked_scene_vtable.load(std::memory_order_acquire);
    if (!vtable || (vtable != hooked_vt &&
                    vtable[bindings_.get().gameplay.game_scene_finish_slot] !=
                        reinterpret_cast<void*>(&hooked_game_scene_finish))) {
        return false;
    }
    st.finish_suppressed_scene.store(scene, std::memory_order_release);
    return true;
}

bool GameplayTelemetryService::is_finish_suppressed(const void* scene) const noexcept {
    auto& st = state();
    return scene && st.sandbox_mode.load(std::memory_order_acquire) == ARK_SANDBOX_OFFLINE &&
           st.finish_suppressed_scene.load(std::memory_order_acquire) == scene;
}

uint64_t GameplayTelemetryService::add_note_judged_listener(NoteJudgedListener listener) {
    std::lock_guard lock(state().mutex);
    const uint64_t id = state().next_sub_id++;
    state().judge_subs.push_back({id, std::move(listener), {}});
    return id;
}

uint64_t GameplayTelemetryService::add_note_judged_detail_listener(NoteJudgedDetailListener listener) {
    std::lock_guard lock(state().mutex);
    const uint64_t id = state().next_sub_id++;
    state().judge_subs.push_back({id, {}, std::move(listener)});
    return id;
}

void GameplayTelemetryService::remove_note_judged_listener(uint64_t id) {
    std::lock_guard lock(state().mutex);
    auto& subs = state().judge_subs;
    subs.erase(std::remove_if(subs.begin(), subs.end(),
                              [&](const auto& s) { return s.id == id; }),
               subs.end());
}

void GameplayTelemetryService::set_frame_tick_listener(FrameTickListener listener) {
    std::lock_guard lock(state().mutex);
    state().tick_cb = std::move(listener);
}

void GameplayTelemetryService::set_finish_listener(GameFinishListener listener) {
    std::lock_guard lock(state().mutex);
    state().finish_cb = std::move(listener);
}

} // namespace ark::runtime
