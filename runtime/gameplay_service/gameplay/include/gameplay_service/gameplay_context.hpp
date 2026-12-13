#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <span>
#include <thread>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "ark/core/hal.hpp"
#include "ark/core/rtti_resolver.hpp"
#include "ark/core/signature_resolver.hpp"
#include "ark_gameplay_api.h"
#include "ark_geometry_api.h"
#include "chart_service/aff_document.hpp"
#include "game/views/game_system_views.hpp"
#include "gameplay_service/gameplay_input_delegate.hpp"
#include "gameplay_service/gameplay_port.hpp"
#include "gameplay_service/live_chart_port.hpp"
#include "gameplay_service/telemetry_port.hpp"
#include "host/gameplay_probe.hpp"
#include "note_pipeline/note_pipeline_port.hpp"
#include "ui_service/ui_bridge_port.hpp"

namespace ark::runtime {

class IChartPipelinePort;
class IGameplayTimingPort;
class IAudioPort;
class ISandboxIsolationPort;
class IVfsPort;
class ITouchRouterPort;

/**
 * Live GameScene Introspection & Sandboxed Control Bridge (`GameplayContext`).
 *
 * Uses clean-baseline verified ARM64 offsets (disassembled from GameScene::visit 0xEC8FE4,
 * UILayer::update 0x13C4E00, Game::currentTimeMs 0x1756F70, GameScene::finish 0x93A018):
 *  - Read-only telemetry (time_ms, HP, score, combo, PURE/MAX_PURE/FAR/LOST) works in all modes.
 *  - Managed UI handles (`ui_layer_handle`, `hp_bar_handle`, `track_layer_handle`) allow mods to
 *    anchor custom gauges/overlays right beside HPBar or inside UILayer with automatic scene cleanup.
 *  - Gameplay-altering mutations (`set_hp`, `add_hp`, `end_game`) are STRICTLY gated behind
 *    `ARK_SANDBOX_OFFLINE` and automatically mark `OnlineSyncIsolator` (`NOT SAVED` / offline).
 */
class GameplayContext : public IGameplayActiveProbe, public IGameplayPort,
                        public ILiveChartPort, public IGameplaySandboxPort {
public:
    GameplayContext(IUiBridgePort* cocos_bridge = nullptr,
                    ISandboxIsolationPort* isolator = nullptr,
                    core::ILogger* logger = nullptr);
    ~GameplayContext() override = default;

    void set_bindings(std::shared_ptr<const bindings::ResolvedBindings> bindings) {
        bindings_.set(std::move(bindings));
    }
    [[nodiscard]] const bindings::ResolvedBindings& resolved_bindings() const noexcept {
        return bindings_.get();
    }

    void set_sandbox_mode(ArkSandboxMode mode);
    [[nodiscard]] ArkSandboxMode sandbox_mode() const noexcept;

    /* Lifecycle attachment (called on GameScene enter/exit) */
    void attach_game_scene(void* game_scene, std::string_view song_id = {}, int32_t difficulty = -1);
    void detach_game_scene(void* game_scene = nullptr);
    [[nodiscard]] bool is_active() const noexcept override;
    [[nodiscard]] bool is_gameplay_active() const noexcept override { return is_active(); }
    [[nodiscard]] void* active_scene() const noexcept override;
    [[nodiscard]] GameplayChartIdentity chart_identity() const override;
    [[nodiscard]] bool chart_is_mirrored() const override;
    [[nodiscard]] NoteKind classify_note(const void* note_ptr) const noexcept override { return classify_logic_note(note_ptr); }
    [[nodiscard]] Vec2f win_size() const noexcept override {
        return cocos_ ? cocos_->get_win_size() : Vec2f{1280.0f, 720.0f};
    }

    /* Verified read-only state introspection */
    [[nodiscard]] LiveGameplayState read_state() const override;
    [[nodiscard]] int32_t current_time_ms() const override;
    [[nodiscard]] float current_hp() const override;
    [[nodiscard]] ArkGameplayGaugeContext read_gauge_context() const override;
    bool set_next_launch_gauge_override(const ArkGameplayGaugeContext& override_ctx) override;
    void clear_gauge_override() override;
    void on_before_game_scene_init(void* game_scene);
    void on_after_game_scene_init(void* game_scene);
    void mark_game_scene_initialized(void* game_scene);
    void set_mock_gauge_context_for_test(std::optional<ArkGameplayGaugeContext> ctx);
    [[nodiscard]] std::optional<ArkGameplayGaugeContext> active_gauge_override_for_test() const;
    [[nodiscard]] std::optional<float> track_depth_at(int32_t time_ms, int32_t group,
                                                     int32_t reference_ms) const override;

    /* Verified GameScene child layer pointers wrapped in generation-checked ArkNodeHandles */
    [[nodiscard]] ArkNodeHandle scene_handle() const override;
    [[nodiscard]] ArkNodeHandle background_layer_handle() const override;
    [[nodiscard]] ArkNodeHandle ui_layer_handle() const override;
    [[nodiscard]] ArkNodeHandle hp_bar_handle() const override;
    [[nodiscard]] ArkNodeHandle track_layer_handle() const override;

    /* Live RTTI note/event classification, 3D Camera::project, rewind/launcher & hot-rebuild bindings */
    void bind_game_image(const core::IBinaryImage& image) noexcept;
    void bind_note_vtables(const core::RttiResolver& resolver);
    void bind_visual_vtables(const core::RttiResolver& resolver);
    void bind_rewind_runtime(const core::IBinaryImage& image, const core::RttiResolver& resolver);
    void bind_hot_rebuild_runtime(const core::IBinaryImage& image, const core::RttiResolver& resolver);
    void bind_judgement_runtime(const core::IBinaryImage& image);
    [[nodiscard]] bool has_judgement_runtime() const noexcept;
    void bind_auxiliary_services(IAudioPort* audio, ITelemetryPort* telemetry) noexcept;
    void bind_vfs(IVfsPort* vfs) noexcept { vfs_ = vfs; }
    void bind_note_pipeline(INotePipelinePort* pipeline) noexcept { note_pipeline_ = pipeline; }
    void bind_chart_pipeline(IChartPipelinePort* pipeline) noexcept { chart_pipeline_ = pipeline; }
    void bind_input_delegate(IGameplayInputDelegate* input) noexcept override { input_delegate_ = input; }
    void bind_touch_router(ITouchRouterPort* router) noexcept { touch_router_ = router; }
    void bind_timing(IGameplayTimingPort* timing) noexcept { timing_ = timing; }
    void set_note_vtables(uintptr_t tap_vt,
                          uintptr_t hold_vt,
                          uintptr_t arc_vt,
                          uintptr_t arctap_vt,
                          uintptr_t flick_vt) noexcept;
    void set_rewind_vtables(uintptr_t camera_ctrl_event_vt,
                            uintptr_t scene_ctrl_event_vt,
                            uintptr_t visual_handler_vt,
                            uintptr_t score_state_vt) noexcept;
    using CameraResetFn = std::function<void(void* camera_controller)>;
    using ApplyCameraEventFn = std::function<void(void* visual_handler, void* logic_camera_event)>;
    using ApplySceneEventFn = std::function<void(void* visual_handler, void* logic_scene_event)>;
    using SandboxLauncherFn = IGameplayPort::SandboxLauncherFn;
    using BlankSandboxStateCallback = IGameplayPort::BlankSandboxStateCallback;
    void set_rewind_callbacks(CameraResetFn cam_reset,
                              ApplyCameraEventFn apply_cam,
                              ApplySceneEventFn apply_sc);
    void set_sandbox_launcher(SandboxLauncherFn launcher) override;
    void set_blank_sandbox_state_callback(BlankSandboxStateCallback cb) override;
    bool launch_native_game_scene(void* song_ptr, int32_t difficulty,
                                  std::string* out_error = nullptr, bool blank = false) override;
    bool spawn_sandbox(SandboxLaunchOptions opts = {}, std::string* out_error = nullptr) override;
    bool queue_pending_launch_options(SandboxLaunchOptions opts, std::string* out_error = nullptr) override;
    void clear_pending_sandbox() override;
    bool tick_pending_sandbox();
    [[nodiscard]] bool has_pending_sandbox() const override;
    [[nodiscard]] std::optional<ProjectedPoint> project_world_to_screen(float wx, float wy, float wz) const override;
    [[nodiscard]] std::optional<WorldRay> unproject_screen_ray(float x, float y) const override;
    [[nodiscard]] uint16_t track_camera_mask() const override;
    void mark_gameplay_entered(void* scene);
    [[nodiscard]] bool is_gameplay_thread() const noexcept override;
    uint64_t register_track_lane(ArkNodeHandle track, std::string_view mod, std::string_view id,
                                 const ArkTrackLaneSpec& spec) override;
    bool unregister_track_lane(std::string_view mod, uint64_t lane) override;
    bool set_track_lane_mesh(std::string_view mod, uint64_t lane, std::span<const ArkTrackMeshVertex> vertices) override;
    uint64_t register_track_mesh_3d(ArkNodeHandle track, std::string_view mod, std::string_view id) override;
    bool set_track_mesh_3d(std::string_view mod, uint64_t mesh, std::span<const ArkTrackMesh3DVertex> vertices) override;
    bool unregister_track_mesh_3d(std::string_view mod, uint64_t mesh) override;
    void remove_track_meshes_3d_for_mod(std::string_view mod);
    void refresh_track_lane_meshes();
    void remove_track_lanes_for_mod(std::string_view mod);
    [[nodiscard]] std::optional<ArkTrackLaneHit> pick_track_lane(float x, float y) const override;
    [[nodiscard]] std::optional<std::array<ArkVec3, 4>> track_lane_quad(uint64_t lane) const override;
    void record_track_touch(ArkTrackTouchPhase phase, int64_t id, float x, float y);
    size_t read_track_touches(uint64_t after, ArkTrackTouch* out, size_t capacity) const override;

    /* Unified custom note + tilted-lane candidate selection, scoring & sustained continuation */
    void intercept_gameplay_touches(ArkTrackTouchPhase phase, int count, const int64_t* ids,
                                    const float* design_xs, const float* design_ys,
                                    uint64_t* out_consumed_mask);
    void pre_forward_gameplay_touch(ArkTrackTouchPhase phase);
    void post_forward_gameplay_touch(ArkTrackTouchPhase phase);
    void handle_custom_long_note_continuation(StockNoteKind kind, void* logic_note, int32_t time_ms);
    void tick_custom_note_deadlines();
    [[nodiscard]] std::vector<LiveNoteSnapshot> query_active_notes(int32_t window_before_ms = 200,
                                                                   int32_t window_after_ms = 1200,
                                                                   bool include_skylines = false,
                                                                   bool project_hitboxes = true) const override;
    size_t draw_active_hitboxes(ArkNodeHandle draw_node,
                                int32_t window_before_ms = 150,
                                int32_t window_after_ms = 900,
                                float line_thickness = 2.0f,
                                bool draw_ground_lanes = true) const override;

    /* Gameplay preview controls run on the game thread for the attached scene. */
    [[nodiscard]] uint64_t scene_generation() const noexcept override;
    [[nodiscard]] GameplayEligibilitySnapshot get_eligibility() const override;
    void set_session_mode_override_for_test(std::optional<GameplaySessionMode> mode);
    PreviewSeekResult execute_preview_transaction(const PreviewSeekRequest& req) override;
    PreviewSeekResult cancel_preview(std::optional<int32_t> restore_ms = std::nullopt) override;
    bool seek_to_ms(int32_t target_ms, bool reset_notes = true, bool reset_score = false) override;
    bool seek_replay_to_ms(int32_t target_ms, const ArkReplaySeekState* state,
                           std::span<const ArkReplayJudgeEvent> boundary_events) override;
    bool prepare_segment(int32_t start_ms, PrepareSegmentOptions opts = {}) override;
    [[nodiscard]] static int32_t compute_segment_lead_start_ms(int32_t start_ms,
                                                               int32_t lead_real_ms,
                                                               float clock_rate,
                                                               int32_t min_allowed_ms = -3000) noexcept;
    bool set_time_frozen(bool frozen, int32_t frozen_ms = -1) override;
    [[nodiscard]] bool is_time_frozen() const noexcept override { return time_frozen_.load(std::memory_order_acquire); }
    bool set_finish_suppressed(bool suppressed) override;
    [[nodiscard]] bool is_finish_suppressed() const noexcept override;
    bool set_blank_sandbox_mode(bool enabled) override;
    [[nodiscard]] bool is_blank_sandbox_mode() const noexcept override { return blank_sandbox_.load(std::memory_order_acquire); }
    bool exit_sandbox() override;
    bool set_side(int32_t side,
                  std::string_view custom_track_tex = {},
                  std::string_view custom_bg_tex = {}) override;
    bool set_background_texture(std::string_view texture_path) override;
    bool set_song_metadata(std::string_view title,
                           std::string_view artist,
                           std::string_view difficulty_text = {},
                           std::string_view jacket_path = {}) override;
    [[nodiscard]] std::optional<std::string> get_hud_text(HudText field) const override;
    bool set_hud_text(HudText field, std::string_view value) override;
    bool set_hud_jacket(std::string_view path) override;
    [[nodiscard]] std::string hud_jacket_override() const override;

    /* Offline-sandbox-only mutations (auto-mark OnlineSyncIsolator!) */
    bool set_hp(float new_hp) override;
    bool add_hp(float delta_hp) override;
    bool end_game(bool track_lost) override;
    bool set_no_fail(bool enabled) override;
    [[nodiscard]] bool is_no_fail() const override;
    bool quit_to_song_select() override;
    bool set_judgement_suppressed(bool judge, bool burst, bool hit_sfx) override;
    enum class JudgementGate : uint8_t { Score = 1, Burst = 2, HitSfx = 4 };
    void bind_judgement_gates(uint8_t available) noexcept { supported_judgement_gates_ = available; }
    [[nodiscard]] bool has_judgement_gate(JudgementGate gate) const noexcept {
        return (supported_judgement_gates_ & static_cast<uint8_t>(gate)) != 0;
    }
    [[nodiscard]] bool suppresses_judgement(JudgementGate gate, const void* score = nullptr) const;
    using ArcSegmentSetStartFn = void (*)(void*, const bindings::RawVec3*);
    void bind_arc_segment_set_start(ArcSegmentSetStartFn fn) noexcept { set_arc_segment_start_ = fn; }
    using ArcColorReleaseTouchFn = void (*)(void*, int32_t, int32_t);
    void bind_arc_color_release_touch(ArcColorReleaseTouchFn fn) noexcept { native_arc_color_release_touch_ = fn; }
    void capture_arc_mesh_start(void* render);
    bool set_not_saved(bool force_not_saved) override;

    /* Live in-memory chart mutation, hot-rebuild & decoupled scroll-speed/timing adapters */
    using ChartHotSwapFn = std::function<bool(void* game_scene,
                                              std::string_view aff_text,
                                              float effective_scroll_speed,
                                              std::string* out_error)>;
    void set_hot_swap_callback(ChartHotSwapFn cb);
    [[nodiscard]] bool has_hot_rebuild_runtime() const noexcept override;
    [[nodiscard]] uint64_t chart_revision() const noexcept override;
    [[nodiscard]] LiveScrollTimingState read_scroll_timing_state() const override;
    [[nodiscard]] std::optional<std::string> get_live_aff_text() override;
    [[nodiscard]] std::optional<LiveChartSnapshot> live_chart_snapshot() override;

    ChartEditResult apply_chart_aff(std::string_view aff_text,
                                    std::optional<int32_t> preserve_time_ms = std::nullopt,
                                    uint64_t expected_revision = 0,
                                    void* expected_root = nullptr) override;
    ChartEditResult apply_chart_batch(std::span<const ChartMutationOp> ops,
                                      std::optional<int32_t> preserve_time_ms = std::nullopt,
                                      uint64_t expected_revision = 0,
                                      void* expected_root = nullptr) override;
    ChartEditResult set_scroll_speed(float scroll_speed,
                                     uint64_t expected_revision = 0,
                                     void* expected_root = nullptr) override;
    ChartEditResult set_bpm_base_override(std::optional<float> bpm_base,
                                          uint64_t expected_revision = 0,
                                          void* expected_root = nullptr) override;

private:
    bool ensure_live_aff_loaded_locked();
    [[nodiscard]] bool has_hot_rebuild_runtime_locked() const noexcept;
    [[nodiscard]] GameplayChartIdentity resolve_chart_identity_locked() const;
    struct ChartEdit;
    bool perform_chart_hot_swap(const ChartEdit& edit,
                                std::string_view aff_text,
                                float effective_scroll_speed,
                                std::string* out_error);
    void update_live_timing_scroll_factor(void* game, float note_speed, float scroll_factor);
    [[nodiscard]] float resolve_catalog_bpm_base(void* scene, void* game) const;
    [[nodiscard]] float compute_effective_speed_for_rebuild(void* scene, void* game) const;
    [[nodiscard]] ArkNodeHandle hud_text_handle(HudText field) const;

    bool apply_sandbox_options_on_active_scene(const SandboxLaunchOptions& opts);
    void install_blank_sandbox_exit_ui(void* scene);
    void remove_blank_sandbox_exit_ui(void* scene, bool restore_native_pause);
    void notify_blank_sandbox_state(bool active);
    void rewind_camera_and_scene_controls(void* scene, void* game, int32_t target_ms, const std::vector<void*>& notes);
    bool refresh_note_render_window(void* scene, void* game, int32_t target_ms);
    void rewind_long_notes_and_arc_groups(void* game, int32_t target_ms,
                                         const std::vector<void*>& notes, bool replay_seek = false);
    void reset_score_state_full(void* score_state);
    bool seek_to_ms_impl(int32_t target_ms, bool reset_notes, bool reset_score, bool replay_seek,
                         const ArkReplaySeekState* state,
                         std::span<const ArkReplayJudgeEvent> boundary_events = {},
                         bool restore_scene_controls = true);

    [[nodiscard]] void* resolve_active_camera(void* scene, void* game) const noexcept;
    [[nodiscard]] bool read_view_projection_matrix(void* camera, float out_vp[16]) const noexcept;
    [[nodiscard]] static ProjectedPoint project_with_matrix(const float vp[16],
                                                            const Vec2f& win_size,
                                                            float wx,
                                                            float wy,
                                                            float wz) noexcept;
    [[nodiscard]] NoteKind classify_logic_note(const void* note_ptr) const noexcept;
    [[nodiscard]] std::optional<std::vector<void*>> collect_chart_notes(void* game) const;
    void track_chart_notes(void* scene);
    void clear_track_lanes(void* scene);
    struct TrackLane;
    struct TrackMesh3D;
    void remove_track_lane_meshes(const std::vector<TrackLane>& lanes);
    void clear_track_meshes_3d(void* scene);
    bool render_track_mesh_3d_locked(TrackMesh3D& mesh, const float vp[16], const Vec2f& win);
    bool settle_native_note_judgement(void* game, void* logic_note, int32_t judge_type,
                                      int32_t early_late, int32_t hit_time_ms, int32_t touch_id) const;
    [[nodiscard]] bool match_custom_note_input(const CustomNoteMetadata& meta,
                                               const WorldRay* ray,
                                               const std::optional<ArkTrackLaneHit>& lane_hit,
                                               Vec3f& out_world_hit,
                                               uint64_t& out_lane_handle) const;
    [[nodiscard]] std::optional<int32_t> find_earliest_stock_candidate_ms(
        void* game, void* camera, const WorldRay& ray, int32_t cur_ms) const;
    void try_auto_compile_custom_aff();

    IUiBridgePort* cocos_ = nullptr;
    ISandboxIsolationPort* isolator_ = nullptr;
    IAudioPort* audio_ = nullptr;
    ITelemetryPort* telemetry_ = nullptr;
    IVfsPort* vfs_ = nullptr;
    INotePipelinePort* note_pipeline_ = nullptr;
    IChartPipelinePort* chart_pipeline_ = nullptr;
    IGameplayInputDelegate* input_delegate_ = nullptr;
    ITouchRouterPort* touch_router_ = nullptr;
    IGameplayTimingPort* timing_ = nullptr;
    core::ILogger* logger_ = nullptr;
    bindings::BindingsHolder bindings_{};
    std::atomic<ArkSandboxMode> sandbox_mode_{ARK_SANDBOX_STANDARD};
    std::atomic<bool> time_frozen_{false};
    std::atomic<bool> blank_sandbox_{false};
    bool resume_after_freeze_ = false;
    bool blank_was_frozen_ = false;
    bool blank_was_suppressed_ = false;
    std::vector<void*> blank_hidden_render_notes_;
    ArkNodeHandle blank_exit_btn_ = kInvalidNodeHandle;
    ArkNodeHandle blank_exit_lbl_ = kInvalidNodeHandle;
    uint64_t blank_exit_touch_id_ = 0;
    void* blank_hidden_pause_btn_ = nullptr;
    bool native_pause_layout_ = false;
    BlankSandboxStateCallback blank_sandbox_cb_;
    mutable std::mutex mutex_;
    void* active_scene_ = nullptr;
    bool scene_init_completed_ = false;
    std::optional<bool> original_no_fail_;
    uint8_t supported_judgement_gates_ = 0;
    std::atomic<uint8_t> judgement_gates_{0};
    ArcSegmentSetStartFn set_arc_segment_start_ = nullptr;
    struct ArcMeshStart {
        void* logic_note = nullptr;
        uint64_t revision = 0;
        std::vector<std::pair<void*, bindings::RawVec3>> segments;
    };
    std::unordered_map<void*, ArcMeshStart> arc_mesh_starts_;
    bool rewind_arc_mesh(void* render, void* logic_note);
    void (*native_refresh_active_notes_)(void*) = nullptr;
    ArcColorReleaseTouchFn native_arc_color_release_touch_ = nullptr;
    GameplayChartIdentity chart_identity_;
    std::string hud_jacket_override_;
    std::optional<SandboxLaunchOptions> pending_sandbox_;
    struct PushedBlankSandbox {
        void* game_scene;
        void* loading_scene;
        void* origin_scene;
    };
    std::optional<PushedBlankSandbox> pushed_blank_sandbox_;
    SandboxLauncherFn sandbox_launcher_;

    /* live chart edit & decoupled speed state */
    uint64_t scene_generation_ = 0;
    uint64_t chart_revision_ = 0;
    bool chart_edit_active_ = false;
    std::optional<GameplaySessionMode> test_session_mode_override_;
    bool preview_active_ = false;
    int32_t preview_return_ms_ = 0;
    int32_t preview_last_settled_ms_ = 0;
    uint64_t preview_latest_id_ = 0;
    bool preview_was_frozen_ = false;
    std::thread::id gameplay_thread_;
    struct TrackLane {
        uint64_t handle;
        std::string mod;
        std::string qualified_id;
        ArkTrackLaneSpec spec;
        double cosine;
        double sine;
        std::array<ArkVec3, 4> corners;
        ArkNodeHandle mesh = kInvalidNodeHandle;

        [[nodiscard]] std::array<float, 16> world_matrix() const noexcept;
    };
    std::vector<TrackLane> track_lanes_;
    ArkNodeHandle lanes_track_ = kInvalidNodeHandle;
    uint64_t next_track_lane_ = 1;
    struct TrackMesh3D {
        uint64_t handle = 0;
        std::string mod;
        std::string qualified_id;
        std::vector<ArkTrackMesh3DVertex> vertices;
        ArkNodeHandle draw_node = kInvalidNodeHandle;
    };
    std::vector<TrackMesh3D> track_meshes_3d_;
    ArkNodeHandle meshes_3d_track_ = kInvalidNodeHandle;
    uint64_t next_track_mesh_3d_ = 1;
    std::array<ArkTrackTouch, 64> track_touches_{};
    size_t track_touch_begin_ = 0;
    size_t track_touch_count_ = 0;
    uint64_t next_track_touch_ = 1;
    bool live_aff_loaded_ = false;
    AffDocument live_aff_doc_;
    std::string live_aff_text_;
    std::optional<float> scroll_speed_override_;
    std::optional<float> bpm_base_override_;
    ChartHotSwapFn hot_swap_cb_;
    uintptr_t track_layer_vt_ = 0;

    void* (*native_aff_tokenize_)(const void* game_std_string, uint8_t is_beyond) = nullptr;
    void* (*native_logic_chart_create_)(void* song, void* song_diff, void* tokens,
                                        int32_t flag3, int32_t chart_flag,
                                        const void* hash_str, uint8_t mirror,
                                        int32_t is_beyond, float note_speed) = nullptr;
    void* (*native_game_model_create_)(int32_t lookahead_ms, void* delegate, void* logic_chart,
                                       void* song, int32_t diff, int32_t gauge_type,
                                       void* partner_skill, int32_t game_mode,
                                       uint8_t flag8, int32_t flag9, uint8_t flag10,
                                       int32_t hp_base, int32_t initial_hp,
                                       int32_t course_hp, int32_t extra_flag) = nullptr;
    void (*native_layer_ctor_)(void* layer) = nullptr;
    uint8_t (*native_track_layer_init_)(void* track_layer, void* game_model, int32_t lookahead_ms,
                                        void* song, void* partner_skill, int32_t flag5,
                                        uint8_t flag6) = nullptr;
    void (*native_gs_swap_model_)(void* game_scene, void* new_model, void* new_track) = nullptr;
    void* (*native_song_get_diff_)(void* song, int32_t diff) = nullptr;
    int32_t (*native_song_get_flag_)(void* song) = nullptr;
    int32_t (*native_song_get_bpm_base_)(void* song, int32_t diff) = nullptr;
    void (*native_ref_retain_)(void* ref) = nullptr;
    void (*native_ref_release_)(void* ref) = nullptr;
    void* (*native_ref_autorelease_)(void* ref) = nullptr;
    float (*native_floor_position_)(const void* chart, int32_t time_ms, int32_t group) = nullptr;
    void (*native_register_judge_)(void* score_state, void* logic_note, int32_t judge_type,
                                   int32_t early_late, int32_t current_time_ms, int32_t touch_id) = nullptr;
    void (*native_register_miss_)(void* score_state, void* logic_note, int32_t current_time_ms) = nullptr;

    struct ActiveFingerState {
        float x = 0.0f;
        float y = 0.0f;
        std::optional<WorldRay> ray;
        std::optional<ArkTrackLaneHit> lane_hit;
    };
    std::unordered_map<int64_t, ActiveFingerState> active_fingers_;
    std::unordered_set<const void*> custom_hold_activated_;
    std::vector<std::pair<void*, uint8_t>> masked_custom_notes_;
    bool auto_custom_aff_checked_ = false;

    uintptr_t tap_vt_ = 0;
    uintptr_t hold_vt_ = 0;
    uintptr_t arc_vt_ = 0;
    uintptr_t arctap_vt_ = 0;
    uintptr_t flick_vt_ = 0;
    uintptr_t track_base_vt_ = 0;
    uintptr_t bg_image_vt_ = 0;
    uintptr_t ui_layer_vt_ = 0;
    uintptr_t camera_ctrl_event_vt_ = 0;
    uintptr_t scene_ctrl_event_vt_ = 0;
    uintptr_t visual_handler_vt_ = 0;
    uintptr_t score_state_vt_ = 0;
    uintptr_t image_base_ = 0;

    /* Replay / sandbox partner, skill-seal & gauge mode override state (never persisted to UserDefault) */
    std::optional<ArkGameplayGaugeContext> pending_gauge_override_;
    std::optional<ArkGameplayGaugeContext> active_gauge_override_;
    std::optional<ArkGameplayGaugeContext> mock_gauge_ctx_;
    bool has_saved_native_gauge_state_ = false;
    void* saved_native_selected_char_ = nullptr;
    bool saved_native_skill_sealed_ = false;

    bool apply_native_partner_and_skill_locked(const ArkGameplayGaugeContext& ov) noexcept;
    void restore_native_partner_and_skill_locked() noexcept;

    CameraResetFn cam_reset_cb_;
    ApplyCameraEventFn apply_cam_cb_;
    ApplySceneEventFn apply_sc_cb_;
    void (*native_cam_reset_)(void* camera_ctrl) = nullptr;
    void (*native_apply_cam_)(void* visual_handler, void* cam_event) = nullptr;
    void (*native_apply_sc_)(void* visual_handler, void* sc_event) = nullptr;
    void (*native_set_group_hidden_)(void* logic_chart, int32_t group, bool hidden) = nullptr;
    void* (*native_op_new_)(size_t size) = nullptr;
    void (*native_gs_ctor_)(void*, void*, int32_t, int32_t, int32_t, uint8_t, int32_t, void*,
                           int32_t, int32_t, void*, uint8_t, uint8_t, int32_t) = nullptr;
    void* (*native_loading_create_)(void* game_scene, uint8_t flag) = nullptr;
    void* (*native_director_get_)() = nullptr;
    void (*native_director_replace_)(void* director, void* scene) = nullptr;
    void (*native_director_push_)(void* director, void* scene) = nullptr;
    void (*native_game_model_set_paused_)(void* game_model, uint8_t paused) = nullptr;
};

} // namespace ark::runtime
