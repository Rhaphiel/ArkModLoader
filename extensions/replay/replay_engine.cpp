/**
 * Standalone Replay Extension — Recording, Playback & Gameplay Event Engine.
 */

#include "replay_engine.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <utility>

namespace ark_replay_ext {
namespace {

int64_t now_unix_sec() noexcept {
    using namespace std::chrono;
    return duration_cast<seconds>(system_clock::now().time_since_epoch()).count();
}

bool is_survival_gauge_mode(int32_t gauge_type) noexcept {
    return gauge_type == 2 || (gauge_type >= 6 && gauge_type <= 13);
}

std::string sanitize_song_slug(std::string_view song_id) {
    std::string out;
    out.reserve(std::min<size_t>(song_id.size(), 32));
    for (unsigned char c : song_id) {
        if (out.size() >= 32) break;
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '_' || c == '-') {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('_');
        }
    }
    return out.empty() ? "song" : out;
}

void count_judgement(JudgementCounts& counts, int32_t type, int32_t direction) {
    // Native judgement codes: MAX PURE, PURE, FAR, LOST. Direction: none, early, late.
    const bool early = direction == 1;
    switch (type) {
        case 0: ++counts[3]; break;
        case 1: ++counts[early ? 4 : direction == 2 ? 2 : 3]; break;
        case 2: ++counts[early ? 5 : 1]; break;
        case 3: ++counts[early ? 6 : 0]; break;
    }
}

} // namespace

bool StandaloneReplayExtension::start_recording(std::string_view song_id,
                                                int32_t difficulty,
                                                uint64_t chart_revision,
                                                std::vector<std::string> active_modifiers,
                                                std::string* out_error) {
    if (!validate_recording_ids(song_id, active_modifiers, out_error)) return false;
    std::vector<ReplayModifierConfig> modifier_config;
    if (const auto* modes = sdk_.import_api<ArkModesAPI>(ARK_MODES_API_MOD_ID, ARK_MODES_API_NAME,
                                                         ARK_MODES_API_MODIFIER_VISITOR_VERSION);
        modes && modes->get_modifier_config) {
        constexpr const char* keys[] = {"ratio", "pure_ms", "far_ms", "lost_ms", "target_delta_ms"};
        for (const auto& id : active_modifiers) {
            for (const char* key : keys) {
                char value[257]{};
                if (modifier_config.size() < 256 && modes->get_modifier_config(id.c_str(), key, value, sizeof(value))) {
                    modifier_config.push_back({id, key, value});
                }
            }
        }
    }
    ArkGameplayGaugeContext gctx{};
    gctx.partner_id = -1;
    gctx.scene_gauge_type = -1;
    gctx.effective_gauge_type = -1;
    gctx.gauge_visual = -1;
    gctx.skill_sealed = -1;
    gctx.skill_active = -1;
    bool have_gctx = false;
    if (gameplay_ &&
        ARK_API_HAS_FIELD(gameplay_, ArkGameplayAPI, get_gauge_context) &&
        gameplay_->get_gauge_context) {
        have_gctx = gameplay_->get_gauge_context(&gctx);
    } else if (gameplay_ &&
               ARK_API_HAS_FIELD(gameplay_, ArkGameplayAPI, get_selected_partner) &&
               gameplay_->get_selected_partner) {
        const int32_t pid = gameplay_->get_selected_partner();
        if (pid >= 0) {
            gctx.partner_id = pid;
            have_gctx = true;
        }
    }

    std::lock_guard lock(mutex_);
    if (playback_active_) {
        return fail(out_error, "cannot record while replay playback is active");
    }
    const int64_t ts = now_unix_sec();
    const uint64_t seq = next_replay_seq_++;
    ReplayData rec{};
    rec.summary.format_version = kFormatVersion;
    rec.summary.replay_id = "rep_" + std::to_string(ts) + "_" + std::to_string(seq) +
                            "_" + sanitize_song_slug(song_id);
    rec.summary.song_id = std::string(song_id);
    rec.summary.difficulty = difficulty;
    rec.summary.recorded_at_unix = ts;
    rec.summary.chart_revision = chart_revision;
    rec.summary.active_modifiers = std::move(active_modifiers);
    rec.summary.modifier_config = std::move(modifier_config);
    if (have_gctx) {
        rec.summary.partner_id = gctx.partner_id;
        rec.summary.skill_sealed = gctx.skill_sealed;
        rec.summary.skill_active = gctx.skill_active;
        rec.summary.scene_gauge_type = gctx.scene_gauge_type;
        rec.summary.effective_gauge_type = gctx.effective_gauge_type;
        rec.summary.gauge_visual = gctx.gauge_visual;
    }
    active_rec_ = std::move(rec);
    recording_ = true;
    return true;
}

std::optional<ReplaySummary> StandaloneReplayExtension::stop_recording(bool save_to_disk,
                                                                       const ArkGameplaySnapshot* final_state,
                                                                       bool has_telemetry,
                                                                       double mean_delta_ms,
                                                                       double unstable_rate,
                                                                       bool not_saved) {
    ReplayData finished;
    std::optional<ReplaySummary> retried;
    {
        std::lock_guard lock(mutex_);
        if (recording_) {
            recording_ = false;
            finished = std::move(active_rec_);
            active_rec_ = ReplayData{};
        } else {
            if (!save_to_disk || pending_saves_.empty()) return std::nullopt;
            const auto& cached = memory_replays_.at(pending_saves_.front());
            if (!save_replay_locked(cached)) return std::nullopt;
            retried = cached.summary;
            pending_saves_.pop_front();
        }
    }
    if (retried) {
        notify_replay_recorded_listeners(*retried);
        return retried;
    }

    finished.summary.not_saved = not_saved;
    if (not_saved && !save_to_disk) return std::nullopt;
    if (final_state) {
        finished.summary.total_score = final_state->score;
        finished.summary.ex_score = compute_ex_score(final_state->max_pure, final_state->pure);
        finished.summary.max_combo = std::max(finished.summary.max_combo, final_state->combo);
        finished.summary.max_pure = final_state->max_pure;
        finished.summary.pure = final_state->pure;
        finished.summary.far = final_state->far;
        finished.summary.lost = final_state->lost;
        finished.summary.final_hp = std::isfinite(final_state->hp) ? final_state->hp : 0.0f;
        const bool survival = is_survival_gauge_mode(finished.summary.effective_gauge_type);
        finished.summary.cleared = (final_state->finished != 0) &&
                                   (survival ? (finished.summary.final_hp > 0.0f)
                                             : (finished.summary.final_hp >= 70.0f));
        finished.summary.duration_ms = std::max(finished.summary.duration_ms, final_state->time_ms);
    }
    if (has_telemetry) {
        finished.summary.mean_delta_ms = static_cast<float>(mean_delta_ms);
        finished.summary.unstable_rate = static_cast<float>(unstable_rate);
    }
    finished.summary.touch_count = finished.touches.size();
    finished.summary.judge_count = finished.judgements.size();

    std::stable_sort(finished.touches.begin(), finished.touches.end(), [](const auto& a, const auto& b) {
        return a.time_ms < b.time_ms;
    });
    std::stable_sort(finished.judgements.begin(), finished.judgements.end(), [](const auto& a, const auto& b) {
        return a.time_ms < b.time_ms;
    });
    std::stable_sort(finished.checkpoints.begin(), finished.checkpoints.end(),
                     [](const ReplayCheckpoint& a, const ReplayCheckpoint& b) {
                         return a.time_ms < b.time_ms;
                     });

    if (save_to_disk) {
        std::lock_guard lock(mutex_);
        const auto& id = finished.summary.replay_id;
        auto& cached = memory_replays_.insert_or_assign(id, finished).first->second;
        if (!save_replay_locked(cached)) {
            pending_saves_.push_back(id);
            return std::nullopt;
        }
    }
    notify_replay_recorded_listeners(finished.summary);
    return finished.summary;
}

bool StandaloneReplayExtension::start_playback(std::string_view owner_mod_id,
                                               std::string_view replay_id,
                                               ReplayPlaybackOptions opts,
                                               std::string* out_error) {
    if (sandbox_mode_.load(std::memory_order_acquire) != ARK_SANDBOX_OFFLINE) {
        return fail(out_error, "replay playback requires ARK_SANDBOX_OFFLINE");
    }
    if (owner_mod_id.empty()) return fail(out_error, "owner_mod_id required");
    {
        std::lock_guard lock(mutex_);
        if (playback_active_ || recording_) return fail(out_error, "a recording or playback is already active");
    }
    auto loaded = load_replay(replay_id, out_error);
    if (!loaded) return false;

    const std::string song_id = loaded->summary.song_id;
    const int32_t diff = loaded->summary.difficulty;
    const auto* modes = sdk_.import_api<ArkModesAPI>(ARK_MODES_API_MOD_ID, ARK_MODES_API_NAME, ARK_MODES_API_VERSION);
    if (!modes || !ARK_API_HAS_FIELD(modes, ArkModesAPI, end_replay_modifiers) ||
        !modes->begin_replay_modifiers || !modes->end_replay_modifiers) {
        return fail(out_error, "recorded modifier playback is unavailable");
    }
    if (!input_pipeline_ || !ARK_API_HAS_FIELD(input_pipeline_, ArkInputPipelineAPI, set_playfield_participants) ||
        !input_pipeline_->start_replay_playback || !input_pipeline_->restore_replay_playback ||
        !input_pipeline_->set_playfield_participants) {
        return fail(out_error, "replay timeline driver is unavailable");
    }
    std::vector<ArkReplayJudgeEvent> judge_events;
    judge_events.reserve(loaded->judgements.size());
    for (const auto& j : loaded->judgements) {
        ArkReplayJudgeEvent ev{};
        ev.time_ms = j.time_ms;
        ev.note_time_ms = j.note_time_ms;
        ev.delta_ms = j.delta_ms;
        ev.judge_type = j.judge_type;
        ev.early_late = j.early_late;
        ev.note_kind = j.note_kind;
        ev.lane = j.lane;
        ev.x = j.x;
        ev.y = j.y;
        judge_events.push_back(ev);
    }
    std::vector<ReplayJudgementPrefix> prefixes(1);
    prefixes.reserve(loaded->judgements.size() + 1);
    for (const auto& j : loaded->judgements) {
        auto prefix = prefixes.back();
        count_judgement(prefix.counts, j.judge_type, j.early_late);
        prefix.max_combo = std::max(prefix.max_combo, j.combo);
        prefixes.push_back(prefix);
    }
    std::vector<const char*> ids;
    for (const auto& id : loaded->summary.active_modifiers) ids.push_back(id.c_str());
    std::vector<ArkReplayModifierConfig> config;
    for (const auto& item : loaded->summary.modifier_config) {
        config.push_back({item.modifier_id.c_str(), item.key.c_str(), item.value.c_str()});
    }
    if (!modes->begin_replay_modifiers(ids.data(), ids.size(), config.data(), config.size())) {
        return fail(out_error, "failed to prepare recorded modifiers");
    }
    if (!input_pipeline_->start_replay_playback(kMetadata.id, judge_events.data(), judge_events.size(), 0)) {
        modes->end_replay_modifiers();
        return fail(out_error, "failed to start the replay driver");
    }
    constexpr const char* participants[] = {"ark.modes"};
    if (!input_pipeline_->set_playfield_participants(kMetadata.id, participants, std::size(participants))) {
        (void)input_pipeline_->stop_replay_playback(kMetadata.id);
        modes->end_replay_modifiers();
        return fail(out_error, "failed to reserve the playback scene");
    }
    ArkGameplayGaugeContext recorded_gauge{};
    recorded_gauge.partner_id = loaded->summary.partner_id;
    recorded_gauge.scene_gauge_type = loaded->summary.scene_gauge_type;
    recorded_gauge.effective_gauge_type = loaded->summary.effective_gauge_type;
    recorded_gauge.gauge_visual = loaded->summary.gauge_visual;
    recorded_gauge.skill_sealed = loaded->summary.skill_sealed;
    recorded_gauge.skill_active = loaded->summary.skill_active;
    recorded_gauge.valid = has_recorded_gauge_context(loaded->summary) ? 1u : 0u;

    {
        std::lock_guard lock(mutex_);
        playback_active_ = true;
        playback_free_camera_ = opts.free_camera;
        playback_applied_driver_ = true;
        playback_applied_modes_ = true;
        playback_applied_gauge_override_ = false;
        free_camera_pose_ = {};
        playback_owner_mod_ = std::string(owner_mod_id);
        playback_data_ = std::move(*loaded);
        playback_prefix_ = std::move(prefixes);
        pending_playback_seek_ms_ = opts.launch_song ? std::max(0, opts.start_ms) : 0;
        touch_cursor_ = 0;
        judge_cursor_ = 0;
        last_playback_time_ms_ = -2147483647;
        playback_active_touches_.clear();

        playback_state_ = ReplayPlaybackState{};
        playback_state_.active = true;
        playback_state_.free_camera = opts.free_camera;
        playback_state_.owner_mod_id = playback_owner_mod_;
        playback_state_.replay_id = playback_data_.summary.replay_id;
        playback_state_.song_id = song_id;
        playback_state_.difficulty = diff;
        playback_state_.duration_ms = playback_data_.summary.duration_ms;

        playback_snap_ = ArkReplayPlaybackSnapshot{};
        playback_snap_.active = true;
        playback_snap_.free_camera = opts.free_camera;
        playback_snap_.difficulty = diff;
        playback_snap_.duration_ms = playback_data_.summary.duration_ms;
        copy_cstr(playback_snap_.replay_id, sizeof(playback_snap_.replay_id), playback_data_.summary.replay_id);
        copy_cstr(playback_snap_.song_id, sizeof(playback_snap_.song_id), song_id);

    }
    destroy_ghost_hud();
    if (services_ && ARK_API_HAS_FIELD(services_, ArkRuntimeServicesAPI, pause_add_timeline_button) &&
        services_->pause_add_timeline_button) {
        pause_timeline_button_ = services_->pause_add_timeline_button(
            kMetadata.id, "playback_timeline", "回放进度",
            [](int32_t* current, int32_t* duration, void* ud) {
                const auto snap = static_cast<StandaloneReplayExtension*>(ud)->playback_state();
                *current = snap.time_ms;
                *duration = snap.duration_ms;
                return snap.active;
            },
            [](int32_t target, void* ud) {
                auto* self = static_cast<StandaloneReplayExtension*>(ud);
                if (self->seek_playback(target)) return true;
                if (self->platform_ && self->platform_->show_toast) {
                    self->platform_->show_toast("无法跳转回放，已保留当前位置", 1);
                }
                return false;
            }, this);
    }

    if (gameplay_ && ARK_API_HAS_FIELD(gameplay_, ArkGameplayAPI, latch_chart_not_saved) &&
        gameplay_->latch_chart_not_saved) {
        (void)gameplay_->latch_chart_not_saved("replay:playback");
    }
    // Reconstruct the exact partner, skill seal state, and gauge mode recorded in this replay
    // (applied temporarily in-memory for the replay GameScene; restored on stop_playback / scene exit).
    // Do NOT call set_game_input_blocked() here — AdvancedInputService suppresses note-playfield
    // touches inside GameModel so Arcaea's native Pause button & Back key remain usable.
    if (recorded_gauge.valid != 0 && gameplay_ &&
        ARK_API_HAS_FIELD(gameplay_, ArkGameplayAPI, set_next_launch_gauge_override) &&
        gameplay_->set_next_launch_gauge_override) {
        if (gameplay_->set_next_launch_gauge_override(&recorded_gauge)) {
            std::lock_guard lock(mutex_);
            playback_applied_gauge_override_ = true;
        }
    }
    if (opts.launch_song) {
        if (!gameplay_ || !gameplay_->launch_song || !gameplay_->launch_song(song_id.c_str(), diff, 0)) {
            stop_playback();
            return fail(out_error, "failed to launch replay chart");
        }
    } else if (opts.start_ms > 0 && !seek_playback(opts.start_ms, out_error)) {
        stop_playback();
        return false;
    }
    return true;
}

void StandaloneReplayExtension::stop_playback() {
    bool undo_driver = false;
    bool clear_gauge_ov = false;
    bool reset_cam = false;
    bool clear_modes = false;
    {
        std::lock_guard lock(mutex_);
        if (!playback_active_) return;
        playback_active_ = false;
        undo_driver = playback_applied_driver_;
        clear_gauge_ov = playback_applied_gauge_override_;
        reset_cam = playback_free_camera_;
        clear_modes = std::exchange(playback_applied_modes_, false);
        playback_applied_driver_ = false;
        playback_applied_gauge_override_ = false;
        playback_free_camera_ = false;
        free_camera_pose_ = {};
        playback_owner_mod_.clear();
        playback_data_ = ReplayData{};
        playback_prefix_.clear();
        pending_playback_seek_ms_ = 0;
        touch_cursor_ = 0;
        judge_cursor_ = 0;
        last_playback_time_ms_ = -2147483647;
        playback_active_touches_.clear();
        playback_state_ = ReplayPlaybackState{};
        playback_snap_ = ArkReplayPlaybackSnapshot{};
    }
    if (pause_timeline_button_ && services_ && services_->pause_remove_timeline_button) {
        services_->pause_remove_timeline_button(kMetadata.id, std::exchange(pause_timeline_button_, 0));
    }
    if (undo_driver && input_pipeline_ &&
        ARK_API_HAS_FIELD(input_pipeline_, ArkInputPipelineAPI, stop_replay_playback) &&
        input_pipeline_->stop_replay_playback) {
        (void)input_pipeline_->stop_replay_playback(kMetadata.id);
    }
    if (clear_gauge_ov && gameplay_ &&
        ARK_API_HAS_FIELD(gameplay_, ArkGameplayAPI, clear_gauge_override) &&
        gameplay_->clear_gauge_override) {
        gameplay_->clear_gauge_override();
    }
    if (clear_modes) {
        if (const auto* modes = sdk_.import_api<ArkModesAPI>(ARK_MODES_API_MOD_ID, ARK_MODES_API_NAME,
                                                             ARK_MODES_API_VERSION);
            modes && modes->end_replay_modifiers) {
            modes->end_replay_modifiers();
        }
    }
    if (reset_cam) {
        apply_free_camera_unlocked(false, FreeCameraPose{});
    }
    update_judgement_hud();
}

bool StandaloneReplayExtension::seek_playback(int32_t target_ms, std::string* out_error) {
    if (sandbox_mode_.load(std::memory_order_acquire) != ARK_SANDBOX_OFFLINE) {
        return fail(out_error, "replay seek requires ARK_SANDBOX_OFFLINE");
    }
    ArkReplaySeekState state{};
    bool have_state = false;
    {
        std::lock_guard lock(mutex_);
        if (!playback_active_) return fail(out_error, "no active replay playback");
        target_ms = std::clamp(target_ms, 0, std::max(0, playback_state_.duration_ms));
        const auto& checkpoints = playback_data_.checkpoints;
        have_state = !checkpoints.empty() && checkpoints.front().time_ms <= target_ms;
        const auto cp = sample_checkpoint_at(checkpoints, target_ms);
        const auto& judgements = playback_data_.judgements;
        const auto cursor = std::upper_bound(judgements.begin(), judgements.end(), target_ms,
            [](int32_t target, const auto& judgement) { return target < judgement.time_ms; });
        const auto& prefix = playback_prefix_[static_cast<size_t>(cursor - judgements.begin())];
        state = {cp.score, cp.combo, prefix.max_combo, cp.max_pure, cp.pure, cp.far, cp.lost, cp.hp,
                 prefix.counts[4], prefix.counts[2], prefix.counts[5], prefix.counts[1]};
    }
    if (!input_pipeline_->restore_replay_playback(kMetadata.id, target_ms, have_state ? &state : nullptr)) {
        return fail(out_error, "could not restore the replay timeline");
    }
    {
        std::lock_guard lock(mutex_);
        if (!playback_active_) return false;
        update_playback_cursors_locked(target_ms, true);
    }
    update_judgement_hud();
    return true;
}

bool StandaloneReplayExtension::set_free_camera(bool enabled, std::string* out_error) {
    FreeCameraPose pose;
    {
        std::lock_guard lock(mutex_);
        if (enabled && !playback_active_) {
            return fail(out_error, "free camera requires active offline replay playback");
        }
        playback_free_camera_ = enabled;
        playback_state_.free_camera = enabled;
        playback_snap_.free_camera = enabled;
        pose = free_camera_pose_;
    }
    apply_free_camera_unlocked(enabled, pose);
    return true;
}

bool StandaloneReplayExtension::set_free_camera_pose(const FreeCameraPose& pose, std::string* out_error) {
    if (!std::isfinite(pose.pos_x) || !std::isfinite(pose.pos_y) || !std::isfinite(pose.pos_z) ||
        !std::isfinite(pose.rot_x) || !std::isfinite(pose.rot_y) || !std::isfinite(pose.rot_z)) {
        return fail(out_error, "free camera pose must have finite coordinates");
    }
    {
        std::lock_guard lock(mutex_);
        if (!playback_active_ || !playback_free_camera_) {
            return fail(out_error, "free camera mode is not active");
        }
        free_camera_pose_ = pose;
    }
    apply_free_camera_unlocked(true, pose);
    return true;
}

bool StandaloneReplayExtension::get_playback_snapshot(ArkReplayPlaybackSnapshot* out) const {
    if (!out) return false;
    std::lock_guard lock(mutex_);
    *out = playback_snap_;
    return true;
}

ReplayPlaybackState StandaloneReplayExtension::playback_state() const {
    std::lock_guard lock(mutex_);
    return playback_state_;
}

void StandaloneReplayExtension::on_scene_enter(const ArkSceneEventInfo& ev) {
    if (!ev.scene_name || std::strcmp(ev.scene_name, "GameScene") != 0) return;
    std::lock_guard lock(mutex_);
    active_scene_handle_ = ev.scene_handle;
    if (ev.root_node_handle != kInvalidNodeHandle) {
        active_game_root_ = ev.root_node_handle;
    }
}

void StandaloneReplayExtension::on_scene_exit(const ArkSceneEventInfo& ev) {
    if (!ev.scene_name || std::strcmp(ev.scene_name, "GameScene") != 0) return;
    std::lock_guard lock(mutex_);
    if (active_scene_handle_ == ev.scene_handle) {
        active_scene_handle_ = ARK_INVALID_SCENE_HANDLE;
    }
}

void StandaloneReplayExtension::on_chart_ready(const ArkGameplayChartReadyEvent& ev) {
    bool start_rec = false;
    std::optional<std::string> pb_to_load;
    bool is_pb_playback = false;
    bool wrong_chart = false;
    const std::string_view song_id(ev.song_id);
    {
        std::lock_guard lock(mutex_);
        active_game_root_ = ev.root_node_handle;
        last_known_time_ms_ = 0;
        live_judgements_ = {};
        is_pb_playback = playback_active_;
        wrong_chart = playback_active_ &&
            (song_id != playback_data_.summary.song_id || ev.difficulty != playback_data_.summary.difficulty);
        if (!playback_active_ && auto_record_.load(std::memory_order_acquire) && !song_id.empty()) {
            start_rec = true;
        }
        if (!playback_active_ && !ghost_active_ && auto_pb_ghost_.load(std::memory_order_acquire) && !song_id.empty()) {
            const auto it = pb_index_.find(pb_key(song_id, ev.difficulty));
            if (it != pb_index_.end()) pb_to_load = it->second.replay_id;
        }
    }
    if (wrong_chart) {
        stop_playback();
        return;
    }
    if (is_pb_playback && gameplay_ &&
        ARK_API_HAS_FIELD(gameplay_, ArkGameplayAPI, latch_chart_not_saved) &&
        gameplay_->latch_chart_not_saved) {
        (void)gameplay_->latch_chart_not_saved("replay:playback");
    }
    if (start_rec) {
        (void)start_recording(song_id, ev.difficulty, ev.chart_revision, snapshot_active_modifiers());
    }
    if (pb_to_load) {
        (void)load_ghost("ark.replay.pb", *pb_to_load, "PB");
    }
    update_judgement_hud();
}

void StandaloneReplayExtension::on_touch_sample(const ArkGameplayTouchSampleEvent& ev) {
    if (!std::isfinite(ev.design_x) || !std::isfinite(ev.design_y)) return;
    std::lock_guard lock(mutex_);
    if (!recording_ || active_rec_.touches.size() >= kMaxTouchSamples) return;
    const int32_t t_ms = (ev.time_ms != 0) ? ev.time_ms : last_known_time_ms_;
    ReplayTouchSample s{};
    s.time_ms = t_ms;
    s.phase = static_cast<uint8_t>(ev.phase);
    s.touch_id = ev.touch_id;
    s.x = ev.design_x;
    s.y = ev.design_y;
    active_rec_.touches.push_back(s);
    active_rec_.summary.duration_ms = std::max(active_rec_.summary.duration_ms, t_ms);
}

void StandaloneReplayExtension::on_note_judged(const ArkGameplayNoteJudgedEvent& ev) {
    const int32_t t_ms = (ev.note.hit_time_ms != 0) ? ev.note.hit_time_ms : ev.snapshot.time_ms;
    std::optional<ArkGhostPaceSnapshot> emit_pace;
    {
        std::lock_guard lock(mutex_);
        last_known_time_ms_ = t_ms;
        if (!playback_active_) count_judgement(live_judgements_, ev.note.judge_type, ev.note.early_late);
        if (recording_ && active_rec_.judgements.size() < kMaxJudgeSamples) {
            ReplayJudgeSample js{};
            js.time_ms = t_ms;
            js.note_time_ms = ev.note.note_time_ms;
            js.delta_ms = ev.note.delta_ms;
            js.judge_type = ev.note.judge_type;
            js.early_late = ev.note.early_late;
            js.note_kind = ev.note.note_kind;
            js.lane = static_cast<int32_t>(std::lround(std::isfinite(ev.note.lane) ? ev.note.lane : -1.0f));
            js.score = ev.snapshot.score;
            js.combo = ev.snapshot.combo;
            js.hp = std::isfinite(ev.snapshot.hp) ? ev.snapshot.hp : 0.0f;
            js.x = std::isfinite(ev.note.x) ? ev.note.x : 0.0f;
            js.y = std::isfinite(ev.note.y) ? ev.note.y : 0.0f;
            active_rec_.judgements.push_back(js);

            ReplayCheckpoint cp{};
            cp.time_ms = t_ms;
            cp.score = ev.snapshot.score;
            cp.ex_score = compute_ex_score(ev.snapshot.max_pure, ev.snapshot.pure);
            cp.combo = ev.snapshot.combo;
            cp.hp = js.hp;
            cp.max_pure = ev.snapshot.max_pure;
            cp.pure = ev.snapshot.pure;
            cp.far = ev.snapshot.far;
            cp.lost = ev.snapshot.lost;
            if (!active_rec_.checkpoints.empty() && active_rec_.checkpoints.back().time_ms == t_ms) {
                active_rec_.checkpoints.back() = cp;
            } else {
                active_rec_.checkpoints.push_back(cp);
            }

            active_rec_.summary.total_score = ev.snapshot.score;
            active_rec_.summary.ex_score = cp.ex_score;
            active_rec_.summary.max_combo = std::max(active_rec_.summary.max_combo, ev.snapshot.combo);
            active_rec_.summary.max_pure = ev.snapshot.max_pure;
            active_rec_.summary.pure = ev.snapshot.pure;
            active_rec_.summary.far = ev.snapshot.far;
            active_rec_.summary.lost = ev.snapshot.lost;
            active_rec_.summary.final_hp = js.hp;
            active_rec_.summary.mean_delta_ms = static_cast<float>(ev.note.mean_delta_ms);
            active_rec_.summary.unstable_rate = static_cast<float>(ev.note.unstable_rate);
            active_rec_.summary.duration_ms = std::max(active_rec_.summary.duration_ms, t_ms);
        }

        if (ghost_active_ && !playback_active_) {
            emit_pace = compute_and_store_ghost_pace_locked(t_ms, ev.snapshot, true);
        }
    }
    if (emit_pace) {
        ensure_and_update_ghost_hud(*emit_pace);
        publish_ghost_pace(*emit_pace);
        notify_ghost_listeners(*emit_pace);
    }
}

void StandaloneReplayExtension::on_gameplay_frame(const ArkGameplaySnapshot& snap) {
    bool need_gauge_capture = false;
    int32_t pending_seek = 0;
    std::optional<ArkGhostPaceSnapshot> emit_pace;
    {
        std::lock_guard lock(mutex_);
        last_known_time_ms_ = snap.time_ms;
        if (recording_ && !has_recorded_gauge_context(active_rec_.summary)) {
            need_gauge_capture = true;
        }
        if (playback_active_) {
            update_playback_cursors_locked(snap.time_ms, false);
            if (snap.active && snap.time_ms >= 0) pending_seek = pending_playback_seek_ms_;
        }
        if (ghost_active_ && !playback_active_) {
            emit_pace = compute_and_store_ghost_pace_locked(snap.time_ms, snap, false);
        }
    }
    if (pending_seek > 0 && seek_playback(pending_seek)) {
        std::lock_guard lock(mutex_);
        pending_playback_seek_ms_ = 0;
    }
    update_judgement_hud();
    if (need_gauge_capture && gameplay_ &&
        ARK_API_HAS_FIELD(gameplay_, ArkGameplayAPI, get_gauge_context) &&
        gameplay_->get_gauge_context) {
        ArkGameplayGaugeContext gctx{};
        if (gameplay_->get_gauge_context(&gctx) && gctx.valid != 0) {
            std::lock_guard lock(mutex_);
            if (recording_ && !has_recorded_gauge_context(active_rec_.summary)) {
                active_rec_.summary.partner_id = gctx.partner_id;
                active_rec_.summary.skill_sealed = gctx.skill_sealed;
                active_rec_.summary.skill_active = gctx.skill_active;
                active_rec_.summary.scene_gauge_type = gctx.scene_gauge_type;
                active_rec_.summary.effective_gauge_type = gctx.effective_gauge_type;
                active_rec_.summary.gauge_visual = gctx.gauge_visual;
            }
        }
    }
    if (emit_pace) {
        ensure_and_update_ghost_hud(*emit_pace);
        publish_ghost_pace(*emit_pace);
        notify_ghost_listeners(*emit_pace);
    }
}

void StandaloneReplayExtension::on_gameplay_exit(const ArkGameplayExitEvent& ev) {
    bool should_stop_rec = false;
    bool should_stop_pb = false;
    bool clear_auto_ghost = false;
    {
        std::lock_guard lock(mutex_);
        const bool matching_root = (active_game_root_ == kInvalidNodeHandle ||
                                    active_game_root_ == ev.root_node_handle);
        if (!matching_root) return;
        active_game_root_ = kInvalidNodeHandle;
        should_stop_rec = recording_;
        should_stop_pb = playback_active_;
        clear_auto_ghost = (ghost_active_ && ghost_owner_mod_ == "ark.replay.pb");
    }

    destroy_ghost_hud();
    destroy_judgement_hud();
    if (should_stop_rec) {
        const bool not_saved = (ev._pad0 & ARK_GAMEPLAY_EXIT_FLAG_NOT_SAVED) != 0;
        const bool save = ev.has_final_state && ev.final_state.finished &&
                          (!not_saved || save_not_saved_.load(std::memory_order_acquire));
        (void)stop_recording(save,
                             ev.has_final_state ? &ev.final_state : nullptr,
                             ev.has_telemetry != 0,
                             ev.mean_delta_ms,
                             ev.unstable_rate,
                             not_saved);
    }
    if (should_stop_pb) stop_playback();
    if (clear_auto_ghost) clear_ghost();
}

void StandaloneReplayExtension::update_playback_cursors_locked(int32_t time_ms, bool force_seek) {
    const bool jumped = force_seek ||
                        (time_ms < last_playback_time_ms_) ||
                        (last_playback_time_ms_ > -2147483000 && (time_ms - last_playback_time_ms_) > 1500);
    if (jumped) {
        playback_active_touches_.clear();
        auto tit = std::upper_bound(
            playback_data_.touches.begin(), playback_data_.touches.end(), time_ms,
            [](int32_t t, const ReplayTouchSample& s) { return t < s.time_ms; });
        touch_cursor_ = static_cast<size_t>(tit - playback_data_.touches.begin());

        for (auto it = playback_data_.touches.begin(); it != tit; ++it) {
            if (it->phase == 0 || it->phase == 1) {
                playback_active_touches_[it->touch_id] = ReplayActiveTouch{it->touch_id, it->x, it->y};
            } else {
                playback_active_touches_.erase(it->touch_id);
            }
        }

        auto jit = std::upper_bound(
            playback_data_.judgements.begin(), playback_data_.judgements.end(), time_ms,
            [](int32_t t, const ReplayJudgeSample& s) { return t < s.time_ms; });
        judge_cursor_ = static_cast<size_t>(jit - playback_data_.judgements.begin());
    } else {
        while (touch_cursor_ < playback_data_.touches.size() &&
               playback_data_.touches[touch_cursor_].time_ms <= time_ms) {
            const auto& t = playback_data_.touches[touch_cursor_];
            if (t.phase == 0 || t.phase == 1) {
                playback_active_touches_[t.touch_id] = ReplayActiveTouch{t.touch_id, t.x, t.y};
            } else {
                playback_active_touches_.erase(t.touch_id);
            }
            ++touch_cursor_;
        }
        while (judge_cursor_ < playback_data_.judgements.size() &&
               playback_data_.judgements[judge_cursor_].time_ms <= time_ms) {
            ++judge_cursor_;
        }
    }

    last_playback_time_ms_ = time_ms;
    const auto cp = sample_checkpoint_at(playback_data_.checkpoints, time_ms);

    playback_state_.active = true;
    playback_state_.free_camera = playback_free_camera_;
    playback_state_.time_ms = time_ms;
    playback_state_.touch_cursor = touch_cursor_;
    playback_state_.judge_cursor = judge_cursor_;
    playback_state_.expected_score = cp.score;
    playback_state_.expected_combo = cp.combo;
    playback_state_.expected_hp = cp.hp;
    playback_state_.active_touches.clear();
    playback_state_.active_touches.reserve(playback_active_touches_.size());
    for (const auto& [_, at] : playback_active_touches_) {
        playback_state_.active_touches.push_back(at);
    }

    playback_snap_.active = true;
    playback_snap_.free_camera = playback_free_camera_;
    playback_snap_.time_ms = time_ms;
    playback_snap_.touch_cursor = touch_cursor_;
    playback_snap_.judge_cursor = judge_cursor_;
    playback_snap_.expected_score = cp.score;
    playback_snap_.expected_combo = cp.combo;
    playback_snap_.expected_hp = cp.hp;
}

void StandaloneReplayExtension::apply_free_camera_unlocked(bool active, const FreeCameraPose& pose) {
    if (!geometry_ && sdk_.bound()) {
        geometry_ = sdk_.import_api<ArkGeometryAPI>(ARK_GEOMETRY_API_MOD_ID, ARK_GEOMETRY_API_NAME,
                                                    ARK_GEOMETRY_API_VERSION);
    }
    if (!geometry_ || !geometry_->get_gameplay_track_node || !geometry_->set_node_transform_3d) return;
    const uint64_t track = geometry_->get_gameplay_track_node();
    if (track == kInvalidNodeHandle) return;
    if (active) {
        const ArkVec3 pos{pose.pos_x, pose.pos_y, pose.pos_z};
        const ArkVec3 rot{pose.rot_x, pose.rot_y, pose.rot_z};
        (void)geometry_->set_node_transform_3d(track, ARK_NODE_POSITION_3D, &pos);
        (void)geometry_->set_node_transform_3d(track, ARK_NODE_ROTATION_3D, &rot);
    } else {
        const ArkVec3 zero{0.0f, 0.0f, 0.0f};
        (void)geometry_->set_node_transform_3d(track, ARK_NODE_POSITION_3D, &zero);
        (void)geometry_->set_node_transform_3d(track, ARK_NODE_ROTATION_3D, &zero);
    }
}

} // namespace ark_replay_ext
