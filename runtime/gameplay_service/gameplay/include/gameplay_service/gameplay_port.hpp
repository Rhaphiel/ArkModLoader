#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include "ark_gameplay_api.h"
#include "ark_geometry_api.h"
#include "ark_input_pipeline_api.h"
#include "gameplay_service/telemetry_port.hpp"
#include "host/node_handle.hpp"
#include "ui_service/ui_bridge_port.hpp"

namespace ark::runtime {

class IGameplayInputDelegate;

struct Vec3f {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
};

struct ProjectedPoint {
    float x = 0.0f;       /* Design-space X (matching UILayer / DrawNode coordinates) */
    float y = 0.0f;       /* Design-space Y */
    float ndc_z = 0.0f;   /* OpenGL NDC depth [-1..1] */
    float clip_w = 0.0f;  /* Clip-space W (> 0 in front of camera) */
    bool visible = false;
};

struct WorldRay {
    Vec3f origin;
    Vec3f direction;
};

struct LiveGameplayState {
    bool active = false;
    int32_t time_ms = 0;
    float hp = 0.0f;          /* Recollection rate [0.0f..100.0f], 70.0f clear threshold */
    int32_t score = 0;        /* Live score [0..10,000,000+] */
    int32_t combo = 0;
    int32_t max_combo = 0;
    int32_t max_pure = 0;     /* Shiny pure count */
    int32_t pure = 0;         /* Total pure count */
    int32_t far = 0;
    int32_t lost = 0;
    bool paused = false;
    bool finished = false;
};

enum class HudText { Title, Artist, Difficulty };

struct GameplayChartIdentity {
    std::string song_id;
    int32_t difficulty = -1;
};

struct ChartEditResult {
    bool ok = false;
    uint64_t revision = 0;
    std::string error;
};

struct LiveScrollTimingState {
    bool active = false;
    float scroll_speed = 0.0f;
    float scroll_factor = 0.0f;
    float current_raw_bpm = 0.0f;
    float current_effective_bpm = 0.0f;
    float bpm_base_override = 0.0f;
    bool has_bpm_base_override = false;
    int32_t audio_offset_ms = 0;
    float timing_density = 1.0f;
    uint64_t chart_revision = 0;
};

struct SandboxLaunchOptions {
    std::string song_id = "sayonarahatsukoi";
    int32_t difficulty = 0;
    int32_t side = -1;            /* -1 = unchanged, 0=Light, 1=Conflict, 2=Colorless */
    std::string track_texture;
    std::string background_texture;
    std::string title;
    std::string artist;
    std::string difficulty_text;
    std::string jacket_path;
    std::string aff_override;     /* Optional in-memory AFF buffer hot-swapped on attach (offline only) */
    std::optional<float> scroll_speed; /* Optional decoupled scroll speed override on attach (offline only) */
    bool blank = true;            /* Auto-enter frozen blank calibration/editor mode */
    bool suppress_finish = true;
    int32_t frozen_ms = -1;       /* Optional target chart ms when blank/frozen (-1 = hold current) */
};

struct GameplayLaunchRequest {
    int32_t game_mode = 0;
    std::optional<float> scroll_speed;
    std::string aff_override;
    std::string title_override;
};

struct PrepareSegmentOptions {
    int32_t lead_real_ms = 1500;
    bool freeze_enwiden = true;
    bool suppress_until_start = true;
    bool pause_after = false;
    bool keep_combo = false;
    std::optional<int32_t> strict_end_ms; /* Optional strict B cutoff: suppress notes/judgements strictly > B */
};

enum class GameplaySessionMode : int32_t {
    Inactive = 0,
    NormalSingle = 1,
    World = 2,
    Course = 3,
    LinkPlay = 4,
    SpecialScene = 5,
    Challenge = 6,
    Degraded = 7,
};

struct GameplayEligibilitySnapshot {
    bool active = false;
    GameplaySessionMode mode = GameplaySessionMode::Inactive;
    std::string mode_name = "inactive";
    bool offline_sandbox = false;
    bool isolation_ready = false;
    bool timeline_ready = false;
    bool practice_eligible = false;
    bool preview_eligible = false;
    uint64_t scene_generation = 0;
    uint64_t chart_revision = 0;
    std::string deny_code;
    std::string deny_reason;
};

struct PreviewSeekRequest {
    uint64_t preview_id = 0;
    int32_t target_ms = 0;
    uint64_t expected_scene_generation = 0;
    uint64_t expected_chart_revision = 0;
    bool keep_audio_paused = true;
    bool reset_notes = true;
};

struct PreviewSeekResult {
    bool ok = false;
    bool stale_rejected = false;
    bool rolled_back = false;
    bool audio_paused = false;
    bool not_saved_latched = false;
    uint64_t preview_id = 0;
    int32_t settled_ms = 0;
    uint64_t scene_generation = 0;
    uint64_t chart_revision = 0;
    std::string error_code;
    std::string error;
};

struct JudgementSuppressionOptions {
    std::optional<bool> judge;
    std::optional<bool> burst;
    std::optional<bool> hit_sfx;
};

/**
 * Narrow Pure-Virtual Port implemented by `song_select` and queried by `gameplay`
 * to inspect and trigger song launches without creating a `gameplay -> song_select` cycle.
 */
class IGameplayLaunchSourcePort {
public:
    static constexpr std::string_view kPortName = "IGameplayLaunchSourcePort";

    virtual ~IGameplayLaunchSourcePort() = default;
    [[nodiscard]] virtual std::pair<std::string, int32_t> last_launched_song() const = 0;
    virtual bool launch_song(std::string_view song_id,
                             int32_t difficulty,
                             int32_t game_mode = 0,
                             std::string* out_error = nullptr) = 0;
    virtual bool launch_song_with_options(std::string_view song_id,
                                          int32_t difficulty,
                                          const GameplayLaunchRequest& request,
                                          std::string* out_error = nullptr) = 0;
    [[nodiscard]] virtual int32_t selected_partner() const = 0;
};

class IGameplaySandboxPort {
public:
    static constexpr std::string_view kPortName = "IGameplaySandboxPort";
    virtual ~IGameplaySandboxPort() = default;

    virtual bool spawn_sandbox(SandboxLaunchOptions opts, std::string* out_error) = 0;
    [[nodiscard]] virtual bool has_pending_sandbox() const = 0;
    virtual bool exit_sandbox() = 0;
    virtual bool set_blank_sandbox_mode(bool enabled) = 0;
    [[nodiscard]] virtual bool is_blank_sandbox_mode() const noexcept = 0;
    virtual bool set_time_frozen(bool frozen, int32_t frozen_ms) = 0;
    [[nodiscard]] virtual bool is_time_frozen() const noexcept = 0;
    virtual bool set_finish_suppressed(bool suppressed) = 0;
    [[nodiscard]] virtual bool is_finish_suppressed() const noexcept = 0;
};

/**
 * Narrow Pure-Virtual Service Port for Live Gameplay Context (`gameplay`).
 */
class IGameplayPort {
public:
    static constexpr std::string_view kPortName = "IGameplayPort";

    using BlankSandboxStateCallback = std::function<void(bool active)>;
    using SandboxLauncherFn = std::function<bool(std::string_view song_id, int32_t difficulty,
                                                 bool blank, std::string* out_error)>;

    virtual ~IGameplayPort() = default;

    [[nodiscard]] virtual bool is_active() const noexcept = 0;
    [[nodiscard]] virtual void* active_scene() const noexcept = 0;
    [[nodiscard]] virtual bool is_gameplay_thread() const noexcept = 0;
    [[nodiscard]] virtual GameplayChartIdentity chart_identity() const = 0;
    [[nodiscard]] virtual bool chart_is_mirrored() const = 0;
    [[nodiscard]] virtual NoteKind classify_note(const void* note_ptr) const noexcept = 0;
    [[nodiscard]] virtual Vec2f win_size() const noexcept = 0;
    [[nodiscard]] virtual LiveGameplayState read_state() const = 0;
    [[nodiscard]] virtual int32_t current_time_ms() const = 0;
    [[nodiscard]] virtual float current_hp() const = 0;
    [[nodiscard]] virtual ArkGameplayGaugeContext read_gauge_context() const {
        ArkGameplayGaugeContext empty{};
        empty.partner_id = -1;
        empty.scene_gauge_type = -1;
        empty.effective_gauge_type = -1;
        empty.gauge_visual = -1;
        empty.skill_sealed = -1;
        empty.skill_active = -1;
        return empty;
    }
    virtual bool set_next_launch_gauge_override(const ArkGameplayGaugeContext& override_ctx) {
        (void)override_ctx;
        return false;
    }
    virtual void clear_gauge_override() {}

    [[nodiscard]] virtual ArkNodeHandle scene_handle() const = 0;
    [[nodiscard]] virtual ArkNodeHandle background_layer_handle() const = 0;
    [[nodiscard]] virtual ArkNodeHandle ui_layer_handle() const = 0;
    [[nodiscard]] virtual ArkNodeHandle hp_bar_handle() const = 0;
    [[nodiscard]] virtual ArkNodeHandle track_layer_handle() const = 0;

    [[nodiscard]] virtual std::optional<ProjectedPoint> project_world_to_screen(float wx, float wy, float wz) const = 0;
    [[nodiscard]] virtual std::optional<WorldRay> unproject_screen_ray(float x, float y) const = 0;
    [[nodiscard]] virtual uint16_t track_camera_mask() const = 0;

    virtual uint64_t register_track_lane(ArkNodeHandle track, std::string_view mod, std::string_view id,
                                         const ArkTrackLaneSpec& spec) = 0;
    virtual bool unregister_track_lane(std::string_view mod, uint64_t lane) = 0;
    virtual bool set_track_lane_mesh(std::string_view mod, uint64_t lane,
                                     std::span<const ArkTrackMeshVertex> vertices) = 0;
    [[nodiscard]] virtual std::optional<ArkTrackLaneHit> pick_track_lane(float x, float y) const = 0;
    [[nodiscard]] virtual std::optional<std::array<ArkVec3, 4>> track_lane_quad(uint64_t lane) const = 0;
    virtual size_t read_track_touches(uint64_t after, ArkTrackTouch* out, size_t capacity) const = 0;
    virtual uint64_t register_track_mesh_3d(ArkNodeHandle track, std::string_view mod, std::string_view id) = 0;
    virtual bool set_track_mesh_3d(std::string_view mod, uint64_t mesh,
                                   std::span<const ArkTrackMesh3DVertex> vertices) = 0;
    virtual bool unregister_track_mesh_3d(std::string_view mod, uint64_t mesh) = 0;

    [[nodiscard]] virtual uint64_t chart_revision() const noexcept = 0;
    [[nodiscard]] virtual uint64_t scene_generation() const noexcept { return 0; }
    [[nodiscard]] virtual GameplayEligibilitySnapshot get_eligibility() const { return {}; }
    virtual PreviewSeekResult execute_preview_transaction(const PreviewSeekRequest& req) {
        (void)req;
        return {};
    }
    virtual PreviewSeekResult cancel_preview(std::optional<int32_t> restore_ms = std::nullopt) {
        (void)restore_ms;
        return {};
    }
    virtual ChartEditResult apply_chart_aff(std::string_view aff_text,
                                            std::optional<int32_t> preserve_time_ms = std::nullopt,
                                            uint64_t expected_revision = 0,
                                            void* expected_root = nullptr) = 0;
    virtual bool seek_to_ms(int32_t target_ms, bool reset_notes = true, bool reset_score = false) = 0;
    virtual bool seek_replay_to_ms(int32_t, const ArkReplaySeekState*,
                                   std::span<const ArkReplayJudgeEvent>) { return false; }
    virtual bool prepare_segment(int32_t start_ms, PrepareSegmentOptions opts = {}) {
        (void)start_ms; (void)opts;
        return false;
    }
    virtual bool set_hp(float new_hp) = 0;
    virtual bool add_hp(float delta_hp) = 0;
    virtual bool end_game(bool track_lost) = 0;
    virtual bool set_no_fail(bool enabled) = 0;
    [[nodiscard]] virtual bool is_no_fail() const = 0;
    virtual bool quit_to_song_select() = 0;
    virtual bool set_judgement_suppressed(bool judge, bool burst, bool hit_sfx) = 0;
    bool apply_judgement_suppression(bool enabled, const JudgementSuppressionOptions& options) {
        return set_judgement_suppressed(options.judge.value_or(enabled), options.burst.value_or(enabled),
                                        options.hit_sfx.value_or(enabled));
    }
    virtual bool set_not_saved(bool force_not_saved) = 0;
    virtual bool set_side(int32_t side,
                          std::string_view custom_track_tex = {},
                          std::string_view custom_bg_tex = {}) = 0;
    virtual bool set_background_texture(std::string_view texture_path) = 0;
    virtual bool set_song_metadata(std::string_view title,
                                   std::string_view artist,
                                   std::string_view difficulty_text = {},
                                   std::string_view jacket_path = {}) = 0;
    [[nodiscard]] virtual std::optional<std::string> get_hud_text(HudText field) const = 0;
    virtual bool set_hud_text(HudText field, std::string_view value) = 0;
    virtual bool set_hud_jacket(std::string_view path) = 0;
    [[nodiscard]] virtual std::string hud_jacket_override() const = 0;
    [[nodiscard]] virtual LiveScrollTimingState read_scroll_timing_state() const = 0;
    virtual ChartEditResult set_scroll_speed(float scroll_speed,
                                             uint64_t expected_revision = 0,
                                             void* expected_root = nullptr) = 0;
    virtual ChartEditResult set_bpm_base_override(std::optional<float> bpm_base,
                                                  uint64_t expected_revision = 0,
                                                  void* expected_root = nullptr) = 0;

    virtual void bind_input_delegate(IGameplayInputDelegate* input) noexcept = 0;
    virtual void set_sandbox_launcher(SandboxLauncherFn launcher) = 0;
    virtual void set_blank_sandbox_state_callback(BlankSandboxStateCallback cb) = 0;
    virtual bool queue_pending_launch_options(SandboxLaunchOptions opts, std::string* out_error = nullptr) = 0;
    virtual void clear_pending_sandbox() = 0;
    virtual bool launch_native_game_scene(void* song_ptr,
                                          int32_t difficulty,
                                          std::string* out_error = nullptr,
                                          bool blank = false) = 0;
};

} // namespace ark::runtime
