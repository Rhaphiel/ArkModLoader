#include "gameplay_service/gameplay_context.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <utility>

#include "sandbox_service/isolation_port.hpp"
#include "vfs_service/vfs_port.hpp"
#include "chart_pipeline/chart_pipeline_port.hpp"
#include "chart_service/aff_carrier_lowering.hpp"
#include "cocos312/game_string.hpp"
#include "game/targets.hpp"
#include "registry_service/registry_port.hpp"

namespace ark::runtime {

void GameplayContext::try_auto_compile_custom_aff() {
    if (sandbox_mode() != ARK_SANDBOX_OFFLINE || !vfs_ || !has_hot_rebuild_runtime()) return;
    const bool has_pre = chart_pipeline_ && chart_pipeline_->has_aff_preprocessors();
    const bool has_carriers = note_pipeline_ && note_pipeline_->has_registered_aff_carriers();
    if (!has_pre && !has_carriers) return;

    void* scene = nullptr;
    {
        std::lock_guard lock(mutex_);
        if (auto_custom_aff_checked_ || pending_sandbox_ || !active_scene_) return;
        scene = active_scene_;
    }
    const bindings::GameSceneView sv(scene, bindings_.get());
    if (!sv.game_model()) return;
    GameplayChartIdentity ident;
    uint64_t generation, revision;
    {
        std::lock_guard lock(mutex_);
        if (active_scene_ != scene || auto_custom_aff_checked_) return;
        ident = resolve_chart_identity_locked();
        if (ident.song_id.empty() || ident.difficulty < 0) return;
        generation = scene_generation_;
        revision = chart_revision_;
        auto_custom_aff_checked_ = true;
    }

    if (void* cur_chart = sv.logic_chart().raw();
        cur_chart && note_pipeline_ && note_pipeline_->has_chart_notes(cur_chart)) {
        return;
    }

    const std::string rel = "songs/" + ident.song_id + "/" + std::to_string(ident.difficulty) + ".aff";
    const auto aff_text = vfs_->read_effective_string(rel);
    if (!aff_text || aff_text->empty()) return;

    std::string preprocessed;
    const bool did_preprocess = has_pre && chart_pipeline_->run_aff_preprocessors(
        *aff_text, preprocessed, {.origin = "scene_probe", .song_id = ident.song_id,
                                 .difficulty = ident.difficulty, .scene_generation = generation, .revision = revision});
    const std::string_view effective = did_preprocess ? std::string_view(preprocessed) : std::string_view(*aff_text);
    bool has_custom_carrier = false;
    if (has_carriers) {
        const auto doc = AffDocument::parse(effective);
        has_custom_carrier = std::any_of(doc.events.begin(), doc.events.end(), [&](const AffEvent& ev) {
            return ev.type == AffEventType::Custom &&
                   note_pipeline_->registered_aff_carrier(ev.custom_keyword).has_value();
        });
    }
    if (!did_preprocess && !has_custom_carrier) return;

    if (scene_generation() != generation) return;
    const auto res = apply_chart_aff(*aff_text, std::nullopt, revision, scene);
    if (!res.ok && logger_) {
        logger_->log(ARK_LOG_WARN, "GameplayContext",
                     "Initial offline custom AFF auto-compile failed: " + res.error);
    }
}

void GameplayContext::bind_hot_rebuild_runtime(const core::IBinaryImage& image,
                                               const core::RttiResolver& resolver) {
    bindings_.set_from_image(image);
    core::SignatureResolver sig(image);
    using HR = bindings::GameplayHotRebuildSignatures;
    using RW = bindings::GameplayRewindSignatures;

    std::lock_guard lock(mutex_);
    if (auto tl = resolver.find_class("TrackLayer")) {
        track_layer_vt_ = tl->vtable_vaddr;
    }
    if (!native_op_new_) {
        if (auto p = sig.verify_entry(RW::kOperatorNewPlt)) {
            native_op_new_ = reinterpret_cast<decltype(native_op_new_)>(*p);
        }
    }
    if (auto p = sig.verify_entry(HR::kAffTokenizerParse)) {
        native_aff_tokenize_ = reinterpret_cast<decltype(native_aff_tokenize_)>(*p);
    }
    if (auto p = sig.verify_entry(HR::kLogicChartCreate)) {
        native_logic_chart_create_ = reinterpret_cast<decltype(native_logic_chart_create_)>(*p);
    }
    if (auto p = sig.verify_entry(HR::kGameModelCreate)) {
        native_game_model_create_ = reinterpret_cast<decltype(native_game_model_create_)>(*p);
    }
    if (auto p = sig.verify_entry(HR::kLayerCtor)) {
        native_layer_ctor_ = reinterpret_cast<decltype(native_layer_ctor_)>(*p);
    }
    if (auto p = sig.verify_entry(HR::kTrackLayerInit)) {
        native_track_layer_init_ = reinterpret_cast<decltype(native_track_layer_init_)>(*p);
    }
    if (auto p = sig.verify_entry(HR::kGameSceneSwapModel)) {
        native_gs_swap_model_ = reinterpret_cast<decltype(native_gs_swap_model_)>(*p);
    }
    if (auto p = sig.verify_entry(HR::kSongGetDifficulty)) {
        native_song_get_diff_ = reinterpret_cast<decltype(native_song_get_diff_)>(*p);
    }
    if (auto p = sig.verify_entry(HR::kSongGetChartFlag)) {
        native_song_get_flag_ = reinterpret_cast<decltype(native_song_get_flag_)>(*p);
    }
    if (auto p = sig.verify_entry(HR::kSongGetBpmBase)) {
        native_song_get_bpm_base_ = reinterpret_cast<decltype(native_song_get_bpm_base_)>(*p);
    }
    if (auto p = sig.verify_entry(HR::kRefRetain)) {
        native_ref_retain_ = reinterpret_cast<decltype(native_ref_retain_)>(*p);
    }
    if (auto p = sig.verify_entry(HR::kRefRelease)) {
        native_ref_release_ = reinterpret_cast<decltype(native_ref_release_)>(*p);
    }
    if (auto p = sig.verify_entry(HR::kRefAutorelease)) {
        native_ref_autorelease_ = reinterpret_cast<decltype(native_ref_autorelease_)>(*p);
    }
    if (auto p = sig.verify_entry(HR::kLogicChartGetFloorPosition)) {
        native_floor_position_ = reinterpret_cast<decltype(native_floor_position_)>(*p);
    }
    if (logger_) {
        logger_->log(ARK_LOG_INFO, "GameplayContext",
                     std::string("M2.3 hot-rebuild runtime bound: ready=") +
                     (has_hot_rebuild_runtime_locked() ? "true" : "false"));
    }
}

void GameplayContext::set_hot_swap_callback(ChartHotSwapFn cb) {
    std::lock_guard lock(mutex_);
    hot_swap_cb_ = std::move(cb);
}

bool GameplayContext::has_hot_rebuild_runtime() const noexcept {
    std::lock_guard lock(mutex_);
    return has_hot_rebuild_runtime_locked();
}

bool GameplayContext::has_hot_rebuild_runtime_locked() const noexcept {
    if (hot_swap_cb_) return true;
    return track_layer_vt_ != 0 &&
           native_op_new_ != nullptr &&
           native_aff_tokenize_ != nullptr &&
           native_logic_chart_create_ != nullptr &&
           native_game_model_create_ != nullptr &&
           native_layer_ctor_ != nullptr &&
           native_track_layer_init_ != nullptr &&
           native_gs_swap_model_ != nullptr &&
           native_song_get_diff_ != nullptr &&
           native_song_get_flag_ != nullptr &&
           native_ref_retain_ != nullptr &&
           native_ref_release_ != nullptr &&
           native_ref_autorelease_ != nullptr;
}

uint64_t GameplayContext::chart_revision() const noexcept {
    std::lock_guard lock(mutex_);
    return active_scene_ ? chart_revision_ : 0;
}

float GameplayContext::resolve_catalog_bpm_base(void* scene, void* game) const {
    const auto& b = bindings_.get();
    if (scene && native_song_get_bpm_base_) {
        const bindings::GameSceneView sv(scene, b);
        void* song = sv.song_ptr();
        const int32_t diff = sv.difficulty();
        if (song) {
            const int32_t bpm = native_song_get_bpm_base_(song, diff);
            if (bpm > 0) return static_cast<float>(bpm);
        }
    }
    if (game) {
        if (const auto chart = bindings::GameModelView(game, b).logic_chart()) {
            const float note_speed = chart.note_speed();
            const float scroll_factor = chart.scroll_factor();
            if (note_speed > 0.01f && scroll_factor > 0.0001f) {
                return (note_speed * 180.0f) / scroll_factor;
            }
        }
    }
    return 180.0f;
}

float GameplayContext::compute_effective_speed_for_rebuild(void* scene, void* game) const {
    const auto& b = bindings_.get();
    float base_speed = 4.0f;
    if (scroll_speed_override_.has_value()) {
        base_speed = *scroll_speed_override_;
    } else if (game) {
        if (const auto chart = bindings::GameModelView(game, b).logic_chart()) {
            const float s = chart.note_speed();
            if (s > 0.05f && s < 50.0f) base_speed = s;
        }
    }
    if (bpm_base_override_.has_value() && *bpm_base_override_ > 0.5f) {
        const float cat_bpm = resolve_catalog_bpm_base(scene, game);
        if (cat_bpm > 0.5f) {
            return base_speed * (cat_bpm / *bpm_base_override_);
        }
    }
    return base_speed;
}

LiveScrollTimingState GameplayContext::read_scroll_timing_state() const {
    const auto& b = bindings_.get();
    LiveScrollTimingState out;
    void* scene = nullptr;
    {
        std::lock_guard lock(mutex_);
        scene = active_scene_;
        if (!scene) return out;
        out.active = true;
        out.chart_revision = chart_revision_;
        if (scroll_speed_override_.has_value()) out.scroll_speed = *scroll_speed_override_;
        if (bpm_base_override_.has_value()) {
            out.has_bpm_base_override = true;
            out.bpm_base_override = *bpm_base_override_;
        }
    }
    const auto game = bindings::GameSceneView(scene, b).game_model();
    if (!game) return out;

    out.current_effective_bpm = game.current_effective_bpm();
    out.current_raw_bpm = game.current_raw_bpm();

    if (const auto chart = game.logic_chart()) {
        const float native_speed = chart.note_speed();
        if (out.scroll_speed <= 0.0f && native_speed > 0.0f) {
            out.scroll_speed = native_speed;
        }
        out.scroll_factor = chart.scroll_factor();
        out.audio_offset_ms = chart.audio_offset();
        out.timing_density = chart.timing_density();
        if (out.timing_density <= 0.0f) out.timing_density = 1.0f;
    }
    return out;
}

std::optional<float> GameplayContext::track_depth_at(int32_t time_ms, int32_t group,
                                                     int32_t reference_ms) const {
    const auto& b = bindings_.get();
    std::lock_guard lock(mutex_);
    if (!native_floor_position_ || !active_scene_ || group < 0) return std::nullopt;
    const auto game = bindings::GameSceneView(active_scene_, b).game_model();
    const auto chart = game ? game.logic_chart() : bindings::LogicChartView(nullptr, b);
    if (!chart) return std::nullopt;
    const auto begin = reinterpret_cast<uintptr_t>(chart.timing_vecs_begin());
    const auto end = reinterpret_cast<uintptr_t>(chart.timing_vecs_end());
    if (!begin || end < begin || static_cast<size_t>(group) >= (end - begin) / sizeof(void*)) {
        return std::nullopt;
    }
    // GameModel's native update adds the negated floor position of the frame reference time.
    const float depth = native_floor_position_(chart.raw(), time_ms, group) -
                        native_floor_position_(chart.raw(), reference_ms, group);
    if (!std::isfinite(depth)) return std::nullopt;
    return depth;
}

bool GameplayContext::ensure_live_aff_loaded_locked() {
    if (live_aff_loaded_) return true;
    if (!active_scene_) return false;

    const auto id = resolve_chart_identity_locked();
    if (!id.song_id.empty() && chart_identity_.song_id.empty()) {
        chart_identity_ = id;
    }

    std::string aff_text;
    if (vfs_ && !id.song_id.empty() && id.difficulty >= 0) {
        const std::string rel = "songs/" + id.song_id + "/" +
                                std::to_string(id.difficulty) + ".aff";
        if (auto loaded = vfs_->read_effective_string(rel)) {
            aff_text = std::move(*loaded);
        }
    }
    if (aff_text.empty()) {
        // Minimal valid fallback chart (e.g., blank sandbox or synthetic test scene)
        aff_text = "AudioOffset:0\n-\ntiming(0,120.00,4.00);\n";
    }
    live_aff_doc_ = AffDocument::parse(aff_text);
    live_aff_text_ = live_aff_doc_.serialize();
    live_aff_loaded_ = true;
    return true;
}

std::optional<std::string> GameplayContext::get_live_aff_text() {
    std::lock_guard lock(mutex_);
    if (!active_scene_) return std::nullopt;
    if (!ensure_live_aff_loaded_locked()) return std::nullopt;
    return live_aff_text_;
}

std::optional<LiveChartSnapshot> GameplayContext::live_chart_snapshot() {
    std::lock_guard lock(mutex_);
    if (!active_scene_) return std::nullopt;
    if (!ensure_live_aff_loaded_locked()) return std::nullopt;
    return LiveChartSnapshot{live_aff_doc_, chart_revision_};
}

void GameplayContext::update_live_timing_scroll_factor(void* game, float note_speed, float scroll_factor) {
    if (!game) return;
    const auto& b = bindings_.get();
    const bindings::GameModelView gm(game, b);
    const auto chart = gm.logic_chart();
    if (!chart) return;

    chart.set_note_speed(note_speed);
    chart.set_scroll_factor(scroll_factor);

    // Recompute every LogicTimingEvent's effective_bpm & seconds_per_beat
    // directly from its untouched authored raw_bpm, keeping chart timing decoupled!
    auto* grp_begin = chart.timing_vecs_begin();
    auto* grp_end = chart.timing_vecs_end();
    if (grp_begin && grp_end && grp_end >= grp_begin &&
        static_cast<size_t>(grp_end - grp_begin) <= 4096u) {
        for (auto** grp_it = grp_begin; grp_it != grp_end; ++grp_it) {
            void* vec_ptr = *grp_it;
            if (!vec_ptr) continue;
            auto* ev_begin = bindings::detail::read_mem<void**>(vec_ptr, 0);
            auto* ev_end = bindings::detail::read_mem<void**>(vec_ptr, sizeof(void*));
            if (!ev_begin || !ev_end || ev_end < ev_begin ||
                static_cast<size_t>(ev_end - ev_begin) > 65536u) {
                continue;
            }
            for (auto** ev_it = ev_begin; ev_it != ev_end; ++ev_it) {
                const bindings::LogicTimingEventView ev(*ev_it, b);
                if (!ev) continue;
                const float raw_bpm = ev.raw_bpm();
                const float eff_bpm = raw_bpm * scroll_factor;
                const float spb = (std::fabs(eff_bpm) > 1e-6f) ? (60.0f / eff_bpm) : 0.0f;
                ev.set_eff_bpm(eff_bpm);
                ev.set_sec_per_beat(spb);
            }
        }
    }

    const float cur_raw_bpm = gm.current_raw_bpm();
    if (std::fabs(cur_raw_bpm) > 1e-6f) {
        gm.set_current_effective_bpm(cur_raw_bpm * scroll_factor);
    }
}

// Reserve the writer through commit, but never hold mutex_ across callbacks.
// A detached scene can be recreated at the same address with revision 1.
struct GameplayContext::ChartEdit {
    explicit ChartEdit(GameplayContext& owner) : ctx(owner) {}
    ChartEdit(const ChartEdit&) = delete;
    ChartEdit& operator=(const ChartEdit&) = delete;

    ~ChartEdit() {
        if (!scene) return;
        std::lock_guard lock(ctx.mutex_);
        ctx.chart_edit_active_ = false;
    }

    const char* begin_locked(void* expected_root, uint64_t expected_revision) {
        if (!ctx.active_scene_) return "No active GameScene";
        if (expected_root && expected_root != ctx.active_scene_) return "Stale GameScene root handle";
        if (expected_revision && expected_revision != ctx.chart_revision_) return "Chart revision conflict";
        if (ctx.chart_edit_active_) return "A chart rebuild is already in progress";
        ctx.chart_edit_active_ = true;
        scene = ctx.active_scene_;
        generation = ctx.scene_generation_;
        revision = ctx.chart_revision_;
        return nullptr;
    }

    bool current_locked() const {
        return ctx.active_scene_ == scene && ctx.scene_generation_ == generation &&
               ctx.chart_revision_ == revision && ctx.sandbox_mode() == ARK_SANDBOX_OFFLINE;
    }

    GameplayContext& ctx;
    void* scene = nullptr;
    uint64_t generation = 0;
    uint64_t revision = 0;
};

bool GameplayContext::perform_chart_hot_swap(const ChartEdit& edit,
                                             std::string_view aff_text,
                                             float effective_scroll_speed,
                                             std::string* out_error) {
    if (isolator_ && isolator_->is_playfield_controlled()) {
        if (out_error) *out_error = "A scene controller owns the active chart";
        return false;
    }
    void* scene = edit.scene;
    const auto still_current = [&] {
        std::lock_guard lock(mutex_);
        if (edit.current_locked()) return true;
        if (out_error) *out_error = "GameScene changed during hot-swap";
        return false;
    };
    if (!still_current()) return false;
    ChartHotSwapFn cb;
    uintptr_t tl_vt = 0;
    decltype(native_op_new_) op_new = nullptr;
    decltype(native_aff_tokenize_) tokenize = nullptr;
    decltype(native_logic_chart_create_) chart_create = nullptr;
    decltype(native_game_model_create_) model_create = nullptr;
    decltype(native_layer_ctor_) layer_ctor = nullptr;
    decltype(native_track_layer_init_) track_init = nullptr;
    decltype(native_gs_swap_model_) swap_model = nullptr;
    decltype(native_song_get_diff_) song_get_diff = nullptr;
    decltype(native_song_get_flag_) song_get_flag = nullptr;
    decltype(native_ref_retain_) ref_retain = nullptr;
    decltype(native_ref_release_) ref_release = nullptr;
    decltype(native_ref_autorelease_) ref_autorelease = nullptr;
    {
        std::lock_guard lock(mutex_);
        cb = hot_swap_cb_;
        tl_vt = track_layer_vt_;
        op_new = native_op_new_;
        tokenize = native_aff_tokenize_;
        chart_create = native_logic_chart_create_;
        model_create = native_game_model_create_;
        layer_ctor = native_layer_ctor_;
        track_init = native_track_layer_init_;
        swap_model = native_gs_swap_model_;
        song_get_diff = native_song_get_diff_;
        song_get_flag = native_song_get_flag_;
        ref_retain = native_ref_retain_;
        ref_release = native_ref_release_;
        ref_autorelease = native_ref_autorelease_;
    }

    std::string preprocessed_aff;
    if (chart_pipeline_ && chart_pipeline_->has_aff_preprocessors()) {
        const auto ident = chart_identity();
        const AffPreprocessContext context{
            .origin = "rebuild", .song_id = ident.song_id, .difficulty = ident.difficulty,
            .scene_generation = edit.generation, .revision = edit.revision,
        };
        if (chart_pipeline_->run_aff_preprocessors(aff_text, preprocessed_aff, context)) {
            aff_text = preprocessed_aff;
        }
        if (!still_current()) return false;
    }

    if (cb) {
        if (!cb(scene, aff_text, effective_scroll_speed, out_error)) return false;
        if (!still_current()) return false;
        clear_track_lanes(scene);
        if (note_pipeline_) note_pipeline_->forget_scene_notes(scene);
        track_chart_notes(scene);
        return true;
    }
    if (!tl_vt || !op_new || !tokenize || !chart_create || !model_create || !layer_ctor ||
        !track_init || !swap_model || !song_get_diff || !song_get_flag ||
        !ref_retain || !ref_release || !ref_autorelease) {
        if (out_error) *out_error = "Native chart hot-rebuild signatures unavailable on this host";
        return false;
    }

    PendingAffCarriers pending;
    std::string native_aff;
    if (note_pipeline_ && note_pipeline_->has_registered_aff_carriers()) {
        std::string error;
        if (!lower_custom_aff(*note_pipeline_, aff_text, native_aff, pending, error)) {
            if (out_error) *out_error = std::move(error);
            return false;
        }
    }
    if (!still_current()) return false;
    if (!pending.empty()) aff_text = native_aff;

    const auto& b = bindings_.get();
    const bindings::GameSceneView sv(scene, b);
    void* song = sv.song_ptr();
    const auto old_model = sv.game_model();
    const auto old_chart = sv.logic_chart();
    if (!song || !old_model) {
        if (out_error) *out_error = "Active GameScene lacks native Song or GameModel pointer";
        return false;
    }

    const int32_t diff = sv.difficulty();
    const int32_t gauge_type = sv.gauge_type();
    const int32_t game_mode = sv.game_mode();
    void* partner_skill = sv.character_ability();
    const uint8_t is_beyond = (diff >= 3) ? 1u : 0u;
    const uint8_t is_mirror = (old_chart && old_chart.is_mirror()) ? 1u : 0u;

    bindings::GameStdString aff_gs{};
    bindings::GameStdStringBridge::init_from_view(&aff_gs, aff_text);
    void* tokens = tokenize(&aff_gs, is_beyond);
    bindings::GameStdStringBridge::destroy(&aff_gs);
    if (!tokens) {
        if (out_error) *out_error = "AffTokenizer::parse rejected AFF text";
        return false;
    }

    void* song_diff = song_get_diff(song, diff);
    if (!song_diff) {
        if (out_error) *out_error = "Song::getDifficulty returned null";
        return false;
    }
    const int32_t chart_flag = song_get_flag(song);
    const std::string hash_str = "ark_live_rev_" + std::to_string(edit.revision + 1);
    bindings::GameStdString hash_gs{};
    bindings::GameStdStringBridge::init_from_view(&hash_gs, hash_str);
    void* new_chart = chart_create(song, song_diff, tokens, 0, chart_flag, &hash_gs,
                                   is_mirror, static_cast<int32_t>(is_beyond),
                                   effective_scroll_speed);
    bindings::GameStdStringBridge::destroy(&hash_gs);
    if (!new_chart) {
        if (out_error) *out_error = "LogicChart::create failed to compile chart";
        return false;
    }

    const auto classify_carrier = [this](const void* note) -> std::optional<StockNoteKind> {
        switch (classify_logic_note(note)) {
            case NoteKind::Tap:    return StockNoteKind::Tap;
            case NoteKind::Hold:   return StockNoteKind::Hold;
            case NoteKind::Arc:    return StockNoteKind::Arc;
            case NoteKind::ArcTap: return StockNoteKind::ArcTap;
            default:               return std::nullopt;
        }
    };

    if (!pending.empty() &&
        !match_pending_carriers_in_logic_chart(new_chart, is_mirror != 0, pending, classify_carrier, out_error, &b)) {
        return false;
    }

    const uint8_t flag8 = old_model.flag_13d();
    const uint8_t flag10 = old_model.flag_78() != 0 ? 1u : 0u;
    const int32_t initial_hp = sv.initial_hp();
    void* delegate_ptr = sv.delegate_ptr();
    void* new_model = model_create(10000, delegate_ptr, new_chart, song, diff, gauge_type,
                                   partner_skill, game_mode, flag8, 0, flag10, 100,
                                   initial_hp > 0 ? initial_hp : 100, -1, 0);
    if (!new_model) {
        if (out_error) *out_error = "GameModel::create returned null";
        return false;
    }

    void* new_track = op_new(b.gameplay.track_layer_size_bytes);
    if (!new_track) {
        if (out_error) *out_error = "Failed to allocate TrackLayer";
        return false;
    }
    std::memset(new_track, 0, b.gameplay.track_layer_size_bytes);
    layer_ctor(new_track);
    const bindings::TrackLayerView new_tl(new_track, b);
    new_tl.set_vtable_ptr(tl_vt);
    new_tl.set_tail_3c4(0xffffffff00000000ull);
    const int32_t flag5 = sv.flag_348();
    if (!track_init(new_track, new_model, 10000, song, partner_skill, flag5, 0)) {
        if (out_error) *out_error = "TrackLayer::init returned false";
        return false;
    }
    ref_autorelease(new_track);
    new_tl.set_flag_3c0(0);

    if (!still_current()) return false;
    // Atomically swap into live GameScene (preserves GameTimeline* & ScoreState*)
    clear_track_lanes(scene);
    if (cocos_) cocos_->invalidate_node_tree(track_layer_handle());
    swap_model(scene, new_model, new_track);
    if (!still_current()) return false;

    // Keep GameScene::m_chart & GameSceneVisualControlHandler coherent
    ref_retain(new_chart);
    sv.set_logic_chart(new_chart);
    if (old_chart) {
        ref_release(old_chart.raw());
    }
    if (const auto vh = sv.visual_handler()) {
        vh.set_game_model(new_model);
        vh.set_camera_controller(new_tl.camera_controller().raw());
        vh.set_track_layer(new_track);
        vh.set_logic_chart(new_chart);
    }
    if (note_pipeline_) note_pipeline_->forget_scene_notes(scene);
    {
        std::lock_guard lock(mutex_);
        custom_hold_activated_.clear();
        masked_custom_notes_.clear();
    }
    track_chart_notes(scene);
    if (note_pipeline_ && !pending.empty()) {
        (void)attach_matched_carriers(*note_pipeline_, new_chart, pending, classify_carrier, &b);
    }
    return true;
}

ChartEditResult GameplayContext::apply_chart_aff(std::string_view aff_text,
                                                 std::optional<int32_t> preserve_time_ms,
                                                 uint64_t expected_revision,
                                                 void* expected_root) {
    ChartMutationOp op;
    op.kind = ChartMutationKind::ReplaceAll;
    op.raw_aff = std::string(aff_text);
    return apply_chart_batch({&op, 1}, preserve_time_ms, expected_revision, expected_root);
}

ChartEditResult GameplayContext::apply_chart_batch(std::span<const ChartMutationOp> ops,
                                                   std::optional<int32_t> preserve_time_ms,
                                                   uint64_t expected_revision,
                                                   void* expected_root) {
    if (sandbox_mode_.load(std::memory_order_acquire) != ARK_SANDBOX_OFFLINE) {
        return {false, chart_revision(), "Live chart edits require ARK_SANDBOX_OFFLINE"};
    }
    if (ops.empty()) {
        return {false, chart_revision(), "Empty edit batch"};
    }

    ChartEdit edit(*this);
    AffDocument staged;
    {
        std::lock_guard lock(mutex_);
        if (auto* error = edit.begin_locked(expected_root, expected_revision)) {
            return {false, active_scene_ ? chart_revision_ : 0, error};
        }
        if (!ensure_live_aff_loaded_locked()) {
            return {false, edit.revision, "Unable to load live chart document"};
        }
        staged = live_aff_doc_;
    }

    // Apply all operations atomically to the staged copy before touching live state
    for (size_t i = 0; i < ops.size(); ++i) {
        const auto& op = ops[i];
        switch (op.kind) {
            case ChartMutationKind::ReplaceAll: {
                if (op.raw_aff.empty()) {
                    return {false, edit.revision, "Empty AFF source in ReplaceAll"};
                }
                std::vector<std::string> warnings;
                AffDocument parsed = AffDocument::parse(op.raw_aff, &warnings);
                if (parsed.events.empty()) {
                    return {false, edit.revision, "AFF document contains no valid events"};
                }
                staged = std::move(parsed);
                break;
            }
            case ChartMutationKind::AddEvent: {
                staged.events.push_back(op.event);
                break;
            }
            case ChartMutationKind::UpdateEvent: {
                if (op.index >= staged.events.size()) {
                    return {false, edit.revision, "UpdateEvent index out of range"};
                }
                staged.events[op.index] = op.event;
                break;
            }
            case ChartMutationKind::RemoveEvent: {
                if (op.index >= staged.events.size()) {
                    return {false, edit.revision, "RemoveEvent index out of range"};
                }
                staged.events.erase(staged.events.begin() + static_cast<std::ptrdiff_t>(op.index));
                break;
            }
            case ChartMutationKind::SetHeader: {
                if (op.header_key == "AudioOffset") {
                    try {
                        size_t parsed = 0;
                        staged.audio_offset = std::stoi(op.header_value, &parsed);
                        if (parsed != op.header_value.size()) return {false, edit.revision, "Invalid integer AudioOffset"};
                    } catch (...) {
                        return {false, edit.revision, "Invalid integer AudioOffset"};
                    }
                } else if (op.header_key == "TimingPointDensityFactor") {
                    try {
                        size_t parsed = 0;
                        const float v = std::stof(op.header_value, &parsed);
                        if (parsed != op.header_value.size()) return {false, edit.revision, "Invalid float TimingPointDensityFactor"};
                        if (!(v > 0.0f && std::isfinite(v))) {
                            return {false, edit.revision, "TimingPointDensityFactor must be > 0"};
                        }
                        staged.timing_point_density_factor = v;
                        staged.has_density_factor = true;
                    } catch (...) {
                        return {false, edit.revision, "Invalid float TimingPointDensityFactor"};
                    }
                } else if (!op.header_key.empty()) {
                    bool updated = false;
                    for (auto& kv : staged.extra_headers) {
                        if (kv.first == op.header_key) {
                            kv.second = op.header_value;
                            updated = true;
                            break;
                        }
                    }
                    if (!updated) {
                        staged.extra_headers.emplace_back(op.header_key, op.header_value);
                    }
                } else {
                    return {false, edit.revision, "SetHeader requires non-empty key"};
                }
                break;
            }
        }
    }

    std::string serialized = staged.serialize();
    float eff_speed = 4.0f;
    {
        std::lock_guard lock(mutex_);
        if (!edit.current_locked()) return {false, chart_revision_, "GameScene changed during hot-swap"};
        void* game = bindings::GameSceneView(edit.scene, bindings_.get()).game_model().raw();
        eff_speed = compute_effective_speed_for_rebuild(edit.scene, game);
    }

    std::string swap_err;
    if (!perform_chart_hot_swap(edit, serialized, eff_speed, &swap_err)) {
        return {false, edit.revision, swap_err.empty() ? "Chart hot-swap failed" : swap_err};
    }

    uint64_t new_rev = 0;
    {
        std::lock_guard lock(mutex_);
        if (!edit.current_locked()) return {false, chart_revision_, "GameScene changed during hot-swap"};
        live_aff_doc_ = std::move(staged);
        live_aff_text_ = std::move(serialized);
        live_aff_loaded_ = true;
        chart_revision_ += 1;
        new_rev = chart_revision_;
    }

    if (isolator_) {
        isolator_->mark_session_modified("live_chart_edit");
    }
    if (preserve_time_ms.has_value()) {
        (void)seek_to_ms(*preserve_time_ms, true, false);
    }
    return {true, new_rev, {}};
}

ChartEditResult GameplayContext::set_scroll_speed(float scroll_speed,
                                                  uint64_t expected_revision,
                                                  void* expected_root) {
    if (isolator_ && isolator_->is_playfield_controlled()) return {false, chart_revision(), "A scene controller owns the active chart"};
    if (sandbox_mode_.load(std::memory_order_acquire) != ARK_SANDBOX_OFFLINE) {
        return {false, chart_revision(), "Scroll speed override requires ARK_SANDBOX_OFFLINE"};
    }
    if (!(scroll_speed >= 0.1f && scroll_speed <= 20.0f && std::isfinite(scroll_speed))) {
        return {false, chart_revision(), "scroll_speed must be in [0.1, 20.0]"};
    }

    ChartEdit edit(*this);
    std::string aff_text;
    float eff_speed = scroll_speed;
    float target_bpm_base = 180.0f;
    {
        std::lock_guard lock(mutex_);
        if (auto* error = edit.begin_locked(expected_root, expected_revision)) {
            return {false, active_scene_ ? chart_revision_ : 0, error};
        }
        const auto& b = bindings_.get();
        void* game = bindings::GameSceneView(edit.scene, b).game_model().raw();
        const float cat_bpm = resolve_catalog_bpm_base(edit.scene, game);
        target_bpm_base = bpm_base_override_.value_or(cat_bpm);
        eff_speed = (bpm_base_override_.has_value() && *bpm_base_override_ > 0.5f && cat_bpm > 0.5f)
                        ? scroll_speed * (cat_bpm / *bpm_base_override_)
                        : scroll_speed;
        if (has_hot_rebuild_runtime_locked() && ensure_live_aff_loaded_locked()) {
            aff_text = live_aff_text_;
        }
    }

    if (!aff_text.empty()) {
        std::string err;
        if (!perform_chart_hot_swap(edit, aff_text, eff_speed, &err)) {
            return {false, edit.revision, err.empty() ? "Failed to rebuild chart for scroll_speed" : err};
        }
    }

    uint64_t new_rev = 0;
    {
        std::lock_guard lock(mutex_);
        if (!edit.current_locked()) return {false, chart_revision_, "GameScene changed during hot-swap"};
        if (aff_text.empty()) {
            const auto game = bindings::GameSceneView(edit.scene, bindings_.get()).game_model();
            if (!game || !game.logic_chart()) {
                return {false, edit.revision, "No live LogicChart or hot-rebuild runtime available"};
            }
            update_live_timing_scroll_factor(game.raw(), scroll_speed, (scroll_speed * 180.0f) / std::max(1.0f, target_bpm_base));
        }
        scroll_speed_override_ = scroll_speed;
        chart_revision_ += 1;
        new_rev = chart_revision_;
    }
    if (isolator_) {
        isolator_->mark_session_modified("scroll_speed_override");
    }
    return {true, new_rev, {}};
}

ChartEditResult GameplayContext::set_bpm_base_override(std::optional<float> bpm_base,
                                                       uint64_t expected_revision,
                                                       void* expected_root) {
    if (isolator_ && isolator_->is_playfield_controlled()) return {false, chart_revision(), "A scene controller owns the active chart"};
    if (sandbox_mode_.load(std::memory_order_acquire) != ARK_SANDBOX_OFFLINE) {
        return {false, chart_revision(), "bpm_base override requires ARK_SANDBOX_OFFLINE"};
    }
    if (bpm_base.has_value() && !(*bpm_base >= 1.0f && *bpm_base <= 10000.0f && std::isfinite(*bpm_base))) {
        return {false, chart_revision(), "bpm_base must be in [1.0, 10000.0]"};
    }

    ChartEdit edit(*this);
    std::string aff_text;
    float base_speed = 4.0f;
    float eff_speed = 4.0f;
    float eff_bpm_base = 180.0f;
    {
        std::lock_guard lock(mutex_);
        if (auto* error = edit.begin_locked(expected_root, expected_revision)) {
            return {false, active_scene_ ? chart_revision_ : 0, error};
        }
        const auto& b = bindings_.get();
        const auto game = bindings::GameSceneView(edit.scene, b).game_model();
        const float cat_bpm = resolve_catalog_bpm_base(edit.scene, game.raw());
        if (scroll_speed_override_.has_value()) {
            base_speed = *scroll_speed_override_;
        } else if (game) {
            if (const auto chart = game.logic_chart()) {
                const float s = chart.note_speed();
                if (s > 0.05f && s < 50.0f) base_speed = s;
            }
        }
        eff_bpm_base = bpm_base.value_or(cat_bpm);
        eff_speed = (bpm_base.has_value() && *bpm_base > 0.5f && cat_bpm > 0.5f)
                        ? base_speed * (cat_bpm / *bpm_base)
                        : base_speed;
        if (has_hot_rebuild_runtime_locked() && ensure_live_aff_loaded_locked()) {
            aff_text = live_aff_text_;
        }
    }

    if (!aff_text.empty()) {
        std::string err;
        if (!perform_chart_hot_swap(edit, aff_text, eff_speed, &err)) {
            return {false, edit.revision, err.empty() ? "Failed to rebuild chart for bpm_base" : err};
        }
    }

    uint64_t new_rev = 0;
    {
        std::lock_guard lock(mutex_);
        if (!edit.current_locked()) return {false, chart_revision_, "GameScene changed during hot-swap"};
        if (aff_text.empty()) {
            const auto game = bindings::GameSceneView(edit.scene, bindings_.get()).game_model();
            if (!game || !game.logic_chart()) {
                return {false, edit.revision, "No live LogicChart or hot-rebuild runtime available"};
            }
            update_live_timing_scroll_factor(game.raw(), base_speed, (base_speed * 180.0f) / std::max(1.0f, eff_bpm_base));
        }
        bpm_base_override_ = bpm_base;
        chart_revision_ += 1;
        new_rev = chart_revision_;
    }
    if (isolator_) {
        isolator_->mark_session_modified("bpm_base_override");
    }
    return {true, new_rev, {}};
}

} // namespace ark::runtime
