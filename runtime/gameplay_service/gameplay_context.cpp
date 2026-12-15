#include "gameplay_service/gameplay_context.hpp"
#include "gameplay_service/timing_port.hpp"

#include <algorithm>
#include <cmath>
#include <compare>
#include <cstring>
#include <numbers>
#include <unordered_map>
#include <limits>
#include <map>
#include <set>
#include <utility>

#include "audio_service/audio_port.hpp"
#include "sandbox_service/isolation_port.hpp"
#include "ark/core/shadow_vtable_manager.hpp"
#include "registry_service/registry_port.hpp"

namespace ark::runtime {

GameplayContext::GameplayContext(IUiBridgePort* cocos_bridge,
                                 ISandboxIsolationPort* isolator,
                                 core::ILogger* logger)
    : cocos_(cocos_bridge), isolator_(isolator), logger_(logger) {}

void GameplayContext::set_sandbox_mode(ArkSandboxMode mode) {
    if (sandbox_mode() == ARK_SANDBOX_OFFLINE && mode != ARK_SANDBOX_OFFLINE) {
        if (is_blank_sandbox_mode()) set_blank_sandbox_mode(false);
        if (is_time_frozen()) set_time_frozen(false);
        (void)set_no_fail(false);
        clear_gauge_override();
        judgement_gates_.store(0, std::memory_order_release);
        if (telemetry_) telemetry_->set_finish_suppressed(active_scene(), false);
        std::lock_guard lock(mutex_);
        pending_sandbox_.reset();
        preview_active_ = false;
        preview_latest_id_ = 0;
        preview_return_ms_ = 0;
        preview_last_settled_ms_ = 0;
        preview_was_frozen_ = false;
    }
    sandbox_mode_.store(mode, std::memory_order_release);
}

ArkSandboxMode GameplayContext::sandbox_mode() const noexcept {
    return sandbox_mode_.load(std::memory_order_acquire);
}

void GameplayContext::attach_game_scene(void* game_scene, std::string_view song_id, int32_t difficulty) {
    void* previous = active_scene();
    if (previous == game_scene) return;
    if (previous) detach_game_scene(previous);
    {
        std::lock_guard lock(mutex_);
        if (pushed_blank_sandbox_ && pushed_blank_sandbox_->game_scene != game_scene) {
            pushed_blank_sandbox_.reset();
            pending_sandbox_.reset();
        }
        active_scene_ = game_scene;
        scene_init_completed_ = false;
        if (game_scene) {
            ++scene_generation_;
            chart_identity_ = {std::string(song_id), difficulty};
            chart_revision_ = 1;
            preview_active_ = false;
            preview_return_ms_ = 0;
            preview_last_settled_ms_ = 0;
            preview_latest_id_ = 0;
            preview_was_frozen_ = false;
            live_aff_loaded_ = false;
            live_aff_doc_ = {};
            live_aff_text_.clear();
            scroll_speed_override_.reset();
            bpm_base_override_.reset();
            active_fingers_.clear();
            custom_hold_activated_.clear();
            masked_custom_notes_.clear();
            auto_custom_aff_checked_ = false;
        }
    }
    if (isolator_ && game_scene) {
        std::string resolved_song_id(song_id);
        if (resolved_song_id.empty()) {
            resolved_song_id = chart_identity().song_id;
        }
        isolator_->begin_gameplay_session(resolved_song_id, game_scene);
    }
    if (telemetry_) telemetry_->reset_telemetry();
    if (audio_) audio_->forget_song();
    if (game_scene) track_chart_notes(game_scene);
}

void GameplayContext::detach_game_scene(void* game_scene) {
    void* detached = nullptr;
    std::vector<TrackLane> retired_lanes;
    std::vector<TrackMesh3D> retired_meshes_3d;
    {
        std::lock_guard lock(mutex_);
        if (!game_scene || active_scene_ == game_scene) {
            detached = active_scene_;
            active_scene_ = nullptr;
            if (pushed_blank_sandbox_ && detached == pushed_blank_sandbox_->game_scene) {
                pushed_blank_sandbox_.reset();
                pending_sandbox_.reset();
            }
            scene_init_completed_ = false;
            original_no_fail_.reset();
            judgement_gates_.store(0, std::memory_order_release);
            arc_mesh_starts_.clear();
            gameplay_thread_ = {};
            retired_lanes.swap(track_lanes_);
            lanes_track_ = kInvalidNodeHandle;
            retired_meshes_3d.swap(track_meshes_3d_);
            meshes_3d_track_ = kInvalidNodeHandle;
            track_touch_count_ = 0;
            chart_identity_ = {};
            hud_jacket_override_.clear();
            chart_revision_ = 0;
            preview_active_ = false;
            preview_return_ms_ = 0;
            preview_last_settled_ms_ = 0;
            preview_latest_id_ = 0;
            preview_was_frozen_ = false;
            live_aff_loaded_ = false;
            live_aff_doc_ = {};
            live_aff_text_.clear();
            scroll_speed_override_.reset();
            bpm_base_override_.reset();
            active_fingers_.clear();
            custom_hold_activated_.clear();
            masked_custom_notes_.clear();
            auto_custom_aff_checked_ = false;
        }
    }
    remove_track_lane_meshes(retired_lanes);
    if (cocos_) {
        for (const auto& m : retired_meshes_3d) {
            if (m.draw_node) cocos_->remove_node(m.draw_node);
        }
    }
    if (detached) {
        remove_blank_sandbox_exit_ui(detached, false);
        time_frozen_.store(false, std::memory_order_release);
        const bool was_blank = blank_sandbox_.exchange(false, std::memory_order_acq_rel);
        resume_after_freeze_ = false;
        blank_hidden_render_notes_.clear();
        if (was_blank) {
            if (audio_) {
                audio_->set_native_bgm_suppressed(false);
                (void)audio_->stop_all_bgm();
            }
            notify_blank_sandbox_state(false);
        }
        if (note_pipeline_) note_pipeline_->forget_scene_notes(detached);
        if (telemetry_) telemetry_->set_finish_suppressed(detached, false);
        clear_gauge_override();
        if (isolator_) isolator_->end_gameplay_session();
    }
}

bool GameplayContext::is_active() const noexcept {
    std::lock_guard lock(mutex_);
    return active_scene_ != nullptr;
}

void* GameplayContext::active_scene() const noexcept {
    std::lock_guard lock(mutex_);
    return active_scene_;
}

bool GameplayContext::chart_is_mirrored() const {
    const auto chart = bindings::GameSceneView(active_scene(), bindings_.get()).logic_chart();
    return chart && chart.is_mirror();
}

GameplayChartIdentity GameplayContext::resolve_chart_identity_locked() const {
    if (!chart_identity_.song_id.empty()) return chart_identity_;
    const auto& b = bindings_.get();
    const uintptr_t ui_vtable = ui_layer_vt_;
    const auto hud = bindings::GameSceneView(active_scene_, b).ui_layer();
    if (!hud || !ui_vtable ||
        reinterpret_cast<uintptr_t>(core::ShadowVTableManager::canonical_vtable(hud.raw())) != ui_vtable) {
        return {};
    }
    const auto song = bindings::SongView(hud.song_ptr(), b);
    if (!song) return {};

    const auto view = song.song_select_id_view();
    if (!view || view->empty() || view->size() > 128) return {};
    if (!is_valid_custom_song_id(*view)) return {};
    return {std::string(*view), hud.difficulty()};
}

GameplayChartIdentity GameplayContext::chart_identity() const {
    std::lock_guard lock(mutex_);
    return resolve_chart_identity_locked();
}

LiveGameplayState GameplayContext::read_state() const {
    const auto& b = bindings_.get();
    LiveGameplayState st{};

    void* scene = nullptr;
    {
        std::lock_guard lock(mutex_);
        scene = active_scene_;
    }
    if (!scene) return st;

    const bindings::GameSceneView sv(scene, b);
    st.active = true;
    st.finished = sv.is_finished();
    st.paused = sv.is_paused();

    const auto game = sv.game_model();
    if (!game) return st;

    if (game.is_paused()) {
        st.paused = true;
    }

    if (const auto timeline = game.timeline()) {
        st.time_ms = timeline.effective_time_ms();
    }

    if (const auto gs = game.score_state()) {
        st.score     = gs.score();
        st.hp        = gs.hp();
        st.combo     = gs.combo();
        st.max_combo = gs.max_combo();
        st.max_pure  = gs.max_pure();
        st.pure      = gs.pure();
        st.far       = gs.far();
        st.lost      = gs.lost();
    }

    return st;
}

int32_t GameplayContext::current_time_ms() const {
    return read_state().time_ms;
}

float GameplayContext::current_hp() const {
    return read_state().hp;
}

ArkNodeHandle GameplayContext::scene_handle() const {
    void* scene = active_scene();
    return cocos_ ? cocos_->wrap_borrowed_node(scene, scene) : kInvalidNodeHandle;
}

ArkNodeHandle GameplayContext::background_layer_handle() const {
    void* scene = active_scene();
    if (!cocos_ || !scene) return kInvalidNodeHandle;
    void* background = bindings::GameSceneView(scene, bindings_.get()).background_layer().raw();
    return cocos_->wrap_borrowed_node(background, scene);
}

ArkNodeHandle GameplayContext::ui_layer_handle() const {
    if (!cocos_) return kInvalidNodeHandle;
    void* scene = active_scene();
    if (!scene) return kInvalidNodeHandle;
    void* ui_layer = bindings::GameSceneView(scene, bindings_.get()).ui_layer().raw();
    return cocos_->wrap_borrowed_node(ui_layer, scene);
}

ArkNodeHandle GameplayContext::hp_bar_handle() const {
    if (!cocos_) return kInvalidNodeHandle;
    void* scene = active_scene();
    if (!scene) return kInvalidNodeHandle;
    const auto bg_layer = bindings::GameSceneView(scene, bindings_.get()).background_layer();
    if (!bg_layer) return kInvalidNodeHandle;
    void* hp_bar = bg_layer.hp_bar().raw();
    return cocos_->wrap_borrowed_node(hp_bar, scene);
}

ArkNodeHandle GameplayContext::track_layer_handle() const {
    if (!cocos_) return kInvalidNodeHandle;
    void* scene = active_scene();
    if (!scene) return kInvalidNodeHandle;
    void* track_layer = bindings::GameSceneView(scene, bindings_.get()).track_layer().raw();
    return cocos_->wrap_borrowed_node(track_layer, scene);
}

bool GameplayContext::set_hp(float new_hp) {
    if (isolator_ && isolator_->is_playfield_controlled()) return false;
    if (sandbox_mode_.load(std::memory_order_acquire) != ARK_SANDBOX_OFFLINE) {
        if (logger_) {
            logger_->log(ARK_LOG_WARN, "GameplayContext",
                         "Blocked set_hp(): requires ARK_SANDBOX_OFFLINE");
        }
        return false;
    }

    void* scene = active_scene();
    if (!scene) return false;
    const auto game = bindings::GameSceneView(scene, bindings_.get()).game_model();
    if (!game) return false;
    const auto gs = game.score_state();
    if (!gs) return false;

    const float clamped = std::clamp(new_hp, 0.0f, 100.0f);
    gs.set_hp(clamped);
    if (isolator_) {
        isolator_->mark_session_modified("custom_hp");
    }
    return true;
}

bool GameplayContext::add_hp(float delta_hp) {
    if (!is_active()) return false;
    return set_hp(current_hp() + delta_hp);
}

bool GameplayContext::end_game(bool track_lost) {
    if (isolator_ && isolator_->is_playfield_controlled()) return false;
    if (sandbox_mode_.load(std::memory_order_acquire) != ARK_SANDBOX_OFFLINE) {
        if (logger_) {
            logger_->log(ARK_LOG_WARN, "GameplayContext",
                         "Blocked end_game(): requires ARK_SANDBOX_OFFLINE");
        }
        return false;
    }

    void* scene = active_scene();
    if (!scene) return false;

    const bindings::GameSceneView sv(scene, bindings_.get());
    if (sv.is_finished() || is_finish_suppressed()) {
        return false;
    }

    if (!sv.has_finish_vcall()) {
        return false;
    }

    if (isolator_) {
        isolator_->mark_session_modified(track_lost ? "custom_end_game_lost" : "custom_end_game_clear");
    }

    sv.finish_vcall(track_lost);
    return true;
}

bool GameplayContext::set_no_fail(bool enabled) {
    if (enabled && isolator_ && isolator_->is_playfield_controlled()) return false;
    if (sandbox_mode() != ARK_SANDBOX_OFFLINE || !is_gameplay_thread() || !isolator_) return false;
    const bindings::GameSceneView scene(active_scene(), bindings_.get());
    const auto native_flag = scene.no_fail();
    if (!native_flag || scene.is_finished()) return false;
    if (enabled) {
        if (!original_no_fail_) original_no_fail_ = native_flag;
        isolator_->mark_session_modified("no_fail");
        scene.set_no_fail_flag(true);
    } else if (original_no_fail_) {
        scene.set_no_fail_flag(*original_no_fail_);
        original_no_fail_.reset();
    }
    return true;
}

bool GameplayContext::is_no_fail() const {
    if (sandbox_mode() != ARK_SANDBOX_OFFLINE || !is_gameplay_thread()) return false;
    return bindings::GameSceneView(active_scene(), bindings_.get()).no_fail().value_or(false);
}

bool GameplayContext::quit_to_song_select() {
    if (sandbox_mode() != ARK_SANDBOX_OFFLINE || !is_gameplay_thread() || !isolator_) return false;
    const bindings::GameSceneView scene(active_scene(), bindings_.get());
    if (!scene || scene.is_finished() || !bindings_.get().verified_layout) return false;
    isolator_->mark_session_modified("quit_to_song_select");
    return scene.try_quit_requested_vcall(false);
}

bool GameplayContext::set_not_saved(bool force_not_saved) {
    if (!isolator_) return false;
    isolator_->set_force_not_saved(force_not_saved);
    return true;
}

bool GameplayContext::set_judgement_suppressed(bool judge, bool burst, bool hit_sfx) {
    if ((judge || burst || hit_sfx) && isolator_ && isolator_->is_playfield_controlled()) return false;
    if (sandbox_mode() != ARK_SANDBOX_OFFLINE || !is_gameplay_thread() || !isolator_) return false;
    const auto mask = static_cast<uint8_t>(
        (judge ? static_cast<uint8_t>(JudgementGate::Score) : 0) |
        (burst ? static_cast<uint8_t>(JudgementGate::Burst) : 0) |
        (hit_sfx ? static_cast<uint8_t>(JudgementGate::HitSfx) : 0));
    if ((mask & supported_judgement_gates_) != mask) return false;
    if (mask) isolator_->mark_session_modified("judgement_suppression");
    judgement_gates_.store(mask, std::memory_order_release);
    return true;
}

bool GameplayContext::suppresses_judgement(JudgementGate gate, const void* score) const {
    if (sandbox_mode() != ARK_SANDBOX_OFFLINE || !is_gameplay_thread()) return false;
    const bool explicit_gate =
        (judgement_gates_.load(std::memory_order_acquire) & static_cast<uint8_t>(gate)) != 0;
    const bindings::GameSceneView scene(active_scene(), bindings_.get());
    const auto game = scene.game_model();
    bool past_strict_b = false;
    if (!explicit_gate && timing_) {
        const int32_t cutoff_b = timing_->note_hide_after_ms();
        if (cutoff_b != std::numeric_limits<int32_t>::max()) {
            const auto timeline = game.timeline();
            past_strict_b = timeline && timeline.effective_time_ms() > cutoff_b;
        }
    }
    if (!explicit_gate && !past_strict_b) return false;
    if (!score) return true;
    return game.score_state().raw() == score;
}

uint64_t GameplayContext::scene_generation() const noexcept {
    std::lock_guard lock(mutex_);
    return scene_generation_;
}

void GameplayContext::set_session_mode_override_for_test(std::optional<GameplaySessionMode> mode) {
    std::lock_guard lock(mutex_);
    test_session_mode_override_ = mode;
}

GameplayEligibilitySnapshot GameplayContext::get_eligibility() const {
    auto mode_to_str = [](GameplaySessionMode m) -> const char* {
        switch (m) {
            case GameplaySessionMode::NormalSingle: return "normal_single";
            case GameplaySessionMode::World: return "world";
            case GameplaySessionMode::Course: return "course";
            case GameplaySessionMode::LinkPlay: return "linkplay";
            case GameplaySessionMode::SpecialScene: return "special_scene";
            case GameplaySessionMode::Challenge: return "challenge";
            case GameplaySessionMode::Degraded: return "degraded";
            case GameplaySessionMode::Inactive:
            default: return "inactive";
        }
    };

    GameplayEligibilitySnapshot snap{};
    void* scene = nullptr;
    std::optional<GameplaySessionMode> test_mode;
    bool init_completed = false;
    {
        std::lock_guard lock(mutex_);
        scene = active_scene_;
        snap.scene_generation = scene_generation_;
        snap.chart_revision = chart_revision_;
        test_mode = test_session_mode_override_;
        init_completed = scene_init_completed_;
    }

    snap.active = (scene != nullptr);
    snap.offline_sandbox = (sandbox_mode() == ARK_SANDBOX_OFFLINE);
    snap.timeline_ready = (timing_ != nullptr && timing_->clock_hooked());
    if (isolator_) {
        const auto iso = isolator_->runtime_status();
        snap.isolation_ready = (iso.result_builders_hooked >= 5 &&
                                iso.online_eligible_hooked &&
                                iso.normal_submit_hooked) ||
                               isolator_->inline_hooks_installed();
    }

    if (!scene) {
        snap.mode = GameplaySessionMode::Inactive;
        snap.mode_name = mode_to_str(snap.mode);
        snap.deny_code = "inactive";
        snap.deny_reason = "No active GameScene";
        return snap;
    }

    const auto& b = bindings_.get();
    const bindings::GameSceneView sv(scene, b);
    const bool finished = sv.is_finished();
    const bool has_game_model = static_cast<bool>(sv.game_model());
    // Arcaea's GameLoadingScene invokes GameScene::onEnter() before GameScene::init()
    // constructs GameModel, while GameScene::GameScene() has already populated song_ptr_,
    // special_modifier_, and game_mode_. Classify pre-init scenes from those constructor
    // fields so practice mods attaching on on_scene_enter work cleanly, while still
    // requiring a live GameModel for preview_eligible and marking post-init missing
    // GameModel as Degraded.
    const bool pre_init_constructed = !has_game_model && !init_completed && sv.song_ptr() != nullptr;

    if (test_mode.has_value()) {
        snap.mode = *test_mode;
    } else if (!has_game_model && !pre_init_constructed) {
        snap.mode = GameplaySessionMode::Degraded;
    } else if (sv.special_modifier() != nullptr) {
        snap.mode = GameplaySessionMode::SpecialScene;
    } else {
        switch (sv.game_mode()) {
            case 0: snap.mode = GameplaySessionMode::NormalSingle; break;
            case 1: snap.mode = GameplaySessionMode::World; break;
            case 2: snap.mode = GameplaySessionMode::Course; break;
            case 3: snap.mode = GameplaySessionMode::LinkPlay; break;
            case 4: snap.mode = GameplaySessionMode::Challenge; break;
            default: snap.mode = GameplaySessionMode::Degraded; break;
        }
    }
    snap.mode_name = mode_to_str(snap.mode);

    if (isolator_ && isolator_->is_playfield_controlled()) {
        snap.deny_code = "playfield_controlled";
        snap.deny_reason = "A scene controller owns this chart and timeline";
        return snap;
    }
    if (finished) {
        snap.deny_code = "scene_finished";
        snap.deny_reason = "Gameplay session has already finished";
        return snap;
    }
    if (!snap.offline_sandbox) {
        snap.deny_code = "not_offline";
        snap.deny_reason = "Practice & preview require ARK_SANDBOX_OFFLINE";
        return snap;
    }
    if (snap.mode != GameplaySessionMode::NormalSingle) {
        snap.deny_code = std::string("mode_") + snap.mode_name;
        snap.deny_reason = "Practice & preview are only permitted in normal single-player mode (current: " +
                           snap.mode_name + ")";
        return snap;
    }

    snap.preview_eligible = has_game_model || test_mode.has_value();
    if (isolator_ && !snap.isolation_ready) {
        snap.deny_code = "isolation_unavailable";
        snap.deny_reason = "Native result isolation hooks are incomplete";
        return snap;
    }
    snap.practice_eligible = true;
    return snap;
}

void GameplayContext::bind_game_image(const core::IBinaryImage& image) noexcept {
    std::lock_guard lock(mutex_);
    image_base_ = image.base_address();
}

void GameplayContext::set_mock_gauge_context_for_test(std::optional<ArkGameplayGaugeContext> ctx) {
    std::lock_guard lock(mutex_);
    mock_gauge_ctx_ = ctx;
}

std::optional<ArkGameplayGaugeContext> GameplayContext::active_gauge_override_for_test() const {
    std::lock_guard lock(mutex_);
    if (pending_gauge_override_) return pending_gauge_override_;
    return active_gauge_override_;
}

ArkGameplayGaugeContext GameplayContext::read_gauge_context() const {
    ArkGameplayGaugeContext out{};
    out.partner_id = -1;
    out.scene_gauge_type = -1;
    out.effective_gauge_type = -1;
    out.gauge_visual = -1;
    out.skill_sealed = -1;
    out.skill_active = -1;
    out.valid = 0;

    void* scene = nullptr;
    uintptr_t img_base = 0;
    {
        std::lock_guard lock(mutex_);
        if (mock_gauge_ctx_) return *mock_gauge_ctx_;
        scene = active_scene_;
        img_base = image_base_;
    }

    const auto& b = bindings_.get();
    const auto gm = bindings::GameManagerView::from_isolation_global(img_base, b);
    const auto ud = gm ? gm.user_data() : bindings::UserDataView(nullptr, b);
    const auto cm = ud ? ud.character_manager() : bindings::CharacterManagerView(nullptr, b);
    if (ud) {
        out.skill_sealed = ud.is_skill_sealed() ? 1 : 0;
    }

    if (scene) {
        const bindings::GameSceneView sv(scene, b);
        out.scene_gauge_type = sv.gauge_type();
        void* ch_ptr = sv.character_ptr();
        if (!ch_ptr && cm) ch_ptr = cm.selected_character().raw();
        void* ab = sv.character_ability();
        out.skill_active = (ab != nullptr) ? 1 : 0;
        if (ch_ptr) {
            const bindings::CharacterView ch(ch_ptr, b);
            out.partner_id = ch.character_id();
            if (out.skill_sealed < 0) {
                if (ab != nullptr) {
                    out.skill_sealed = 0;
                } else if (ch.character_ability() != nullptr) {
                    out.skill_sealed = 1;
                } else {
                    out.skill_sealed = 0;
                }
            }
        }
        if (ab != nullptr) {
            if (auto gt = sv.ability_gauge_type()) out.effective_gauge_type = *gt;
            if (auto gv = sv.ability_gauge_visual()) out.gauge_visual = *gv;
        }
        if (out.scene_gauge_type > 0) {
            out.effective_gauge_type = out.scene_gauge_type;
        } else if (out.effective_gauge_type < 0) {
            out.effective_gauge_type = std::max<int32_t>(0, out.scene_gauge_type);
        }
        out.valid = 1;
        return out;
    }

    if (cm) {
        const auto ch = cm.selected_character();
        if (ch) {
            out.partner_id = ch.character_id();
            out.scene_gauge_type = 0;
            out.skill_active = (ch.character_ability() != nullptr && out.skill_sealed == 0) ? 1 : 0;
            out.valid = 1;
        }
    }
    return out;
}

bool GameplayContext::apply_native_partner_and_skill_locked(const ArkGameplayGaugeContext& ov) noexcept {
    if (image_base_ == 0) return false;
    const auto& b = bindings_.get();
    const auto gm = bindings::GameManagerView::from_isolation_global(image_base_, b);
    if (!gm) return false;
    const auto ud = gm.user_data();
    if (!ud) return false;
    const auto cm = ud.character_manager();

    if (!has_saved_native_gauge_state_) {
        saved_native_skill_sealed_ = ud.is_skill_sealed();
        saved_native_selected_char_ = cm ? cm.selected_character().raw() : nullptr;
        has_saved_native_gauge_state_ = true;
    }

    bool partner_matched = false;
    if (ov.partner_id >= 0 && cm) {
        const auto target = cm.find_by_id(ov.partner_id);
        if (target) {
            cm.set_selected_character(target.raw());
            partner_matched = true;
        }
    }

    if (ov.partner_id >= 0 && !partner_matched) {
        ud.set_skill_sealed(true);
    } else if (ov.skill_sealed >= 0) {
        const bool want_sealed = (ov.skill_sealed != 0) || (ov.skill_active == 0);
        ud.set_skill_sealed(want_sealed);
    } else if (ov.skill_active >= 0) {
        ud.set_skill_sealed(ov.skill_active == 0);
    }
    return partner_matched;
}

void GameplayContext::restore_native_partner_and_skill_locked() noexcept {
    if (!has_saved_native_gauge_state_) return;
    if (image_base_ != 0) {
        const auto& b = bindings_.get();
        if (const auto gm = bindings::GameManagerView::from_isolation_global(image_base_, b)) {
            if (const auto ud = gm.user_data()) {
                ud.set_skill_sealed(saved_native_skill_sealed_);
                if (const auto cm = ud.character_manager(); cm && saved_native_selected_char_) {
                    cm.set_selected_character(saved_native_selected_char_);
                }
            }
        }
    }
    has_saved_native_gauge_state_ = false;
    saved_native_selected_char_ = nullptr;
    saved_native_skill_sealed_ = false;
}

bool GameplayContext::set_next_launch_gauge_override(const ArkGameplayGaugeContext& override_ctx) {
    if (sandbox_mode() != ARK_SANDBOX_OFFLINE) return false;
    const bool has_any = override_ctx.partner_id >= 0 || override_ctx.skill_sealed >= 0 ||
                         override_ctx.skill_active >= 0 || override_ctx.scene_gauge_type >= 0 ||
                         override_ctx.effective_gauge_type >= 0;
    if (!has_any) return false;

    std::lock_guard lock(mutex_);
    pending_gauge_override_ = override_ctx;
    active_gauge_override_ = override_ctx;
    (void)apply_native_partner_and_skill_locked(override_ctx);
    return true;
}

void GameplayContext::clear_gauge_override() {
    std::lock_guard lock(mutex_);
    pending_gauge_override_.reset();
    active_gauge_override_.reset();
    restore_native_partner_and_skill_locked();
}

void GameplayContext::on_before_game_scene_init(void* game_scene) {
    if (!game_scene || sandbox_mode() != ARK_SANDBOX_OFFLINE) return;
    std::lock_guard lock(mutex_);
    if (!pending_gauge_override_ && !active_gauge_override_) return;
    const ArkGameplayGaugeContext ov = pending_gauge_override_ ? *pending_gauge_override_ : *active_gauge_override_;
    pending_gauge_override_.reset();
    active_gauge_override_ = ov;

    const bool partner_matched = apply_native_partner_and_skill_locked(ov);
    const bindings::GameSceneView sv(game_scene, bindings_.get());
    if (ov.scene_gauge_type > 0) {
        sv.set_gauge_type(ov.scene_gauge_type);
    } else if ((!partner_matched || ov.partner_id < 0) && ov.effective_gauge_type > 0) {
        sv.set_gauge_type(ov.effective_gauge_type);
    } else if (ov.scene_gauge_type == 0) {
        sv.set_gauge_type(0);
    }
}

void GameplayContext::mark_game_scene_initialized(void* game_scene) {
    if (!game_scene) return;
    bool reapply_no_fail = false;
    {
        std::lock_guard lock(mutex_);
        if (active_scene_ != game_scene) return;
        scene_init_completed_ = true;
        reapply_no_fail = original_no_fail_.has_value();
    }
    if (reapply_no_fail && sandbox_mode() == ARK_SANDBOX_OFFLINE) {
        const bindings::GameSceneView sv(game_scene, bindings_.get());
        if (sv && !sv.is_finished()) {
            sv.set_no_fail_flag(true);
        }
    }
}

void GameplayContext::on_after_game_scene_init(void* game_scene) {
    if (!game_scene) return;
    mark_game_scene_initialized(game_scene);
    bool had_override = false;
    {
        std::lock_guard lock(mutex_);
        had_override = active_gauge_override_.has_value();
    }
    if (!had_override || !logger_) return;
    const auto& b = bindings_.get();
    const bindings::GameSceneView sv(game_scene, b);
    const void* ch_ptr = sv.character_ptr();
    const int32_t pid = ch_ptr ? bindings::CharacterView(ch_ptr, b).character_id() : -1;
    const int32_t ab_gt = sv.ability_gauge_type().value_or(-1);
    logger_->log(ARK_LOG_INFO, "GameplayContext",
                 "Reconstructed replay gauge context: partner_id=" + std::to_string(pid) +
                     " ability=" + std::string(sv.character_ability() ? "active" : "none") +
                     " scene_gauge=" + std::to_string(sv.gauge_type()) +
                     " ability_gauge=" + std::to_string(ab_gt));
}

} // namespace ark::runtime
