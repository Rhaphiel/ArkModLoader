#pragma once

/**
 * Standalone First-Party Replay & Ghost Extension — Internal Declarations.
 *
 * Architectural invariant:
 *  - Compiles strictly against public C-ABI headers under `sdk/c_api/` ONLY.
 *  - ZERO includes from `core/`, `runtime/`, `bindings/`, or `lua.h`.
 *  - ZERO link dependencies against `ark_core`, `ark_kernel`, or `ark_runtime`.
 */

#include "ark_sdk.hpp"
#include "ark_gameplay_api.h"
#include "ark_geometry_api.h"
#include "ark_input_pipeline_api.h"
#include "ark_modes_api.h"
#include "ark_platform_bridge_api.h"
#include "ark_replay_api.h"
#include "ark_runtime_services_api.h"
#include "ark_ui_tree_api.h"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace ark_replay_ext {

inline constexpr uint32_t kMinSupportedFormatVersion = 1;
inline constexpr uint32_t kFormatVersion = 3;
inline constexpr size_t kMaxTouchSamples = 250000;
inline constexpr size_t kMaxJudgeSamples = 65536;
inline constexpr uint64_t kInvalidNodeHandle = 0;

inline constexpr ArkModMetadata kMetadata{
    "ark.replay",
    "Ark Replay & Ghost Extension",
    "1.0.0",
    static_cast<uint32_t>(ARK_CAP_HUD_OVERLAY | ARK_CAP_TIMELINE_CONTROL | ARK_CAP_SONG_SELECT),
    0,
};

struct ReplayTouchSample {
    int32_t time_ms = 0;
    uint8_t phase = 0;
    int64_t touch_id = 0;
    float x = 0.0f;
    float y = 0.0f;
};

struct ReplayJudgeSample {
    int32_t time_ms = 0;
    int32_t note_time_ms = 0;
    int32_t delta_ms = 0;
    int32_t judge_type = 0;
    int32_t early_late = 0;
    uint8_t note_kind = 0;
    int32_t lane = -1;
    int32_t score = 0;
    int32_t combo = 0;
    float hp = 0.0f;
    float x = 0.0f;
    float y = 0.0f;
};

struct ReplayCheckpoint {
    int32_t time_ms = 0;
    int32_t score = 0;
    int32_t ex_score = 0;
    int32_t combo = 0;
    float hp = 0.0f;
    int32_t max_pure = 0;
    int32_t pure = 0;
    int32_t far = 0;
    int32_t lost = 0;
};

struct ReplayModifierConfig {
    std::string modifier_id;
    std::string key;
    std::string value;
};

using JudgementCounts = std::array<int32_t, 7>;

struct ReplayJudgementPrefix {
    JudgementCounts counts{};
    int32_t max_combo = 0;
};

struct JudgementCountsSnapshot {
    bool active = false;
    bool playback = false;
    int32_t time_ms = 0;
    int32_t late_lost = 0;
    int32_t late_far = 0;
    int32_t late_pure = 0;
    int32_t pure = 0;
    int32_t early_pure = 0;
    int32_t early_far = 0;
    int32_t early_lost = 0;
};

struct ReplaySummary {
    uint32_t format_version = kFormatVersion;
    std::string replay_id;
    std::string song_id;
    int32_t difficulty = 2;
    int64_t recorded_at_unix = 0;
    int32_t duration_ms = 0;
    uint64_t chart_revision = 0;
    std::vector<std::string> active_modifiers;
    std::vector<ReplayModifierConfig> modifier_config;
    bool not_saved = false;
    int32_t total_score = 0;
    int32_t ex_score = 0;
    int32_t max_combo = 0;
    int32_t max_pure = 0;
    int32_t pure = 0;
    int32_t far = 0;
    int32_t lost = 0;
    float final_hp = 0.0f;
    bool cleared = false;
    float mean_delta_ms = 0.0f;
    float unstable_rate = 0.0f;
    size_t touch_count = 0;
    size_t judge_count = 0;
    int32_t partner_id = -1;
    int8_t skill_sealed = -1;
    int8_t skill_active = -1;
    int32_t scene_gauge_type = -1;
    int32_t effective_gauge_type = -1;
    int32_t gauge_visual = -1;
};

struct ReplayData {
    ReplaySummary summary;
    std::vector<ReplayTouchSample> touches;
    std::vector<ReplayJudgeSample> judgements;
    std::vector<ReplayCheckpoint> checkpoints;
};

struct ReplayActiveTouch {
    int64_t touch_id = 0;
    float x = 0.0f;
    float y = 0.0f;
};

struct ReplayPlaybackOptions {
    bool launch_song = true;
    bool free_camera = false;
    int32_t start_ms = 0;
};

struct FreeCameraPose {
    float pos_x = 0.0f;
    float pos_y = 0.0f;
    float pos_z = 0.0f;
    float rot_x = 0.0f;
    float rot_y = 0.0f;
    float rot_z = 0.0f;
};

struct ReplayPlaybackState {
    bool active = false;
    bool free_camera = false;
    std::string owner_mod_id;
    std::string replay_id;
    std::string song_id;
    int32_t difficulty = 2;
    int32_t time_ms = 0;
    int32_t duration_ms = 0;
    int32_t expected_score = 0;
    int32_t expected_combo = 0;
    float expected_hp = 0.0f;
    size_t touch_cursor = 0;
    size_t judge_cursor = 0;
    std::vector<ReplayActiveTouch> active_touches;
};

struct LuaListenerEntry {
    uint64_t handle = 0;
    std::string owner_mod_id;
    ArkLuaCallbackRef cb_ref = ARK_INVALID_LUA_CALLBACK_REF;
};

class StandaloneReplayExtension {
public:
    bool init(const ArkModContext* ctx, const ArkHostAPI* host);
    void shutdown();

    [[nodiscard]] const ArkModContext* mod_context() const noexcept { return sdk_.ctx(); }
    [[nodiscard]] const ArkHostAPI* host_api() const noexcept { return sdk_.host(); }
    [[nodiscard]] const ArkHostLuaBridgeAPI* lua_bridge() const noexcept { return sdk_.lua(); }

    /* Recording & persistence */
    void set_auto_record(bool en) noexcept;
    [[nodiscard]] bool is_auto_record_enabled() const noexcept;
    [[nodiscard]] bool is_recording() const;
    [[nodiscard]] std::string replays_dir() const;
    [[nodiscard]] std::string default_replays_dir() const;
    bool set_replays_dir(std::string_view dir, std::string* out_error = nullptr);
    [[nodiscard]] std::vector<std::string> snapshot_active_modifiers() const;
    bool start_recording(std::string_view song_id,
                         int32_t difficulty,
                         uint64_t chart_revision,
                         std::vector<std::string> active_modifiers,
                         std::string* out_error = nullptr);
    std::optional<ReplaySummary> stop_recording(bool save_to_disk,
                                                const ArkGameplaySnapshot* final_state = nullptr,
                                                bool has_telemetry = false,
                                                double mean_delta_ms = 0.0,
                                                double unstable_rate = 0.0,
                                                bool not_saved = false);
    [[nodiscard]] std::vector<ReplaySummary> list_replays(std::string_view song_id_filter = {},
                                                          int32_t difficulty_filter = -1) const;
    [[nodiscard]] std::optional<ReplayData> load_replay(std::string_view replay_id,
                                                        std::string* out_error = nullptr) const;
    bool delete_replay(std::string_view replay_id);
    [[nodiscard]] bool get_pb_replay_id(std::string_view song_id,
                                        int32_t difficulty,
                                        char* out,
                                        size_t cap) const;
    [[nodiscard]] std::optional<std::string> get_pb_replay_id_str(std::string_view song_id,
                                                                  int32_t difficulty) const;

    /* Playback, rewind & free camera */
    bool start_playback(std::string_view owner_mod_id,
                        std::string_view replay_id,
                        ReplayPlaybackOptions opts,
                        std::string* out_error = nullptr);
    void stop_playback();
    bool seek_playback(int32_t target_ms, std::string* out_error = nullptr);
    bool set_free_camera(bool enabled, std::string* out_error = nullptr);
    bool set_free_camera_pose(const FreeCameraPose& pose, std::string* out_error = nullptr);
    [[nodiscard]] bool get_playback_snapshot(ArkReplayPlaybackSnapshot* out) const;
    [[nodiscard]] ReplayPlaybackState playback_state() const;
    [[nodiscard]] JudgementCountsSnapshot judgement_counts() const;
    void set_judgement_hud_enabled(bool enabled);
    [[nodiscard]] bool is_judgement_hud_enabled() const noexcept { return judgement_hud_enabled_.load(); }

    /* Ghost / PB pace comparison */
    void set_auto_pb_ghost(bool en) noexcept;
    [[nodiscard]] bool is_auto_pb_ghost_enabled() const noexcept;
    void set_ghost_hud_enabled(bool en);
    [[nodiscard]] bool is_ghost_hud_enabled() const noexcept;
    bool load_ghost(std::string_view owner_mod_id,
                    std::string_view replay_id,
                    std::string_view label,
                    std::string* out_error = nullptr);
    void clear_ghost();
    [[nodiscard]] bool get_ghost_pace(ArkGhostPaceSnapshot* out) const;

    /* Lua v1.1 listener management */
    uint64_t add_ghost_update_listener(std::string_view owner_mod_id, ArkLuaCallbackRef cb_ref);
    bool remove_ghost_update_listener(uint64_t handle);
    uint64_t add_replay_recorded_listener(std::string_view owner_mod_id, ArkLuaCallbackRef cb_ref);
    bool remove_replay_recorded_listener(uint64_t handle);

    void unregister_mod(std::string_view mod_id);

    static const ArkReplayAPI kReplayApiTable;

private:
    struct PbEntry {
        int32_t best_score = 0;
        std::string replay_id;
    };
    struct ReplayRowBinding {
        StandaloneReplayExtension* self = nullptr;
        std::string replay_id;
    };

    bool refresh_domain_apis();
    void load_persisted_config();
    void save_persisted_config();
    void register_mod_settings();
    void populate_replay_list_submenu();
    void populate_replay_detail_submenu(std::string_view replay_id);
    void delete_selected_replay_and_back();
    void on_scene_enter(const ArkSceneEventInfo& ev);
    void on_scene_exit(const ArkSceneEventInfo& ev);
    void on_chart_ready(const ArkGameplayChartReadyEvent& ev);
    void on_touch_sample(const ArkGameplayTouchSampleEvent& ev);
    void on_note_judged(const ArkGameplayNoteJudgedEvent& ev);
    void on_gameplay_frame(const ArkGameplaySnapshot& snap);
    void on_gameplay_exit(const ArkGameplayExitEvent& ev);

    std::optional<ArkGhostPaceSnapshot> compute_and_store_ghost_pace_locked(
        int32_t t_ms, const ArkGameplaySnapshot& live, bool force_emit);
    void publish_ghost_pace(const ArkGhostPaceSnapshot& pace);
    void notify_ghost_listeners(const ArkGhostPaceSnapshot& pace);
    void notify_replay_recorded_listeners(const ReplaySummary& summary);
    void update_playback_cursors_locked(int32_t time_ms, bool force_seek);
    void apply_free_camera_unlocked(bool active, const FreeCameraPose& pose);
    void destroy_ghost_hud();
    void ensure_and_update_ghost_hud(const ArkGhostPaceSnapshot& pace);
    void update_judgement_hud();
    void destroy_judgement_hud();

    [[nodiscard]] bool save_replay_locked(const ReplayData& data);
    void load_pb_index_locked();
    [[nodiscard]] bool save_pb_index_locked(const std::unordered_map<std::string, PbEntry>& index) const;
    [[nodiscard]] bool update_pb_if_better_locked(const ReplaySummary& summary);

    ark::sdk::HostClient sdk_;
    ark::sdk::ScopedModApiExport api_export_;
    ark::sdk::SubscriptionBag subs_;
    const ArkGameplayAPI* gameplay_ = nullptr;
    const ArkInputPipelineAPI* input_pipeline_ = nullptr;
    const ArkUiTreeAPI* ui_tree_ = nullptr;
    const ArkGeometryAPI* geometry_ = nullptr;
    const ArkRuntimeServicesAPI* services_ = nullptr;
    const ArkPlatformBridgeAPI* platform_ = nullptr;

    bool lua_registered_ = false;

    std::atomic<ArkSandboxMode> sandbox_mode_{ARK_SANDBOX_STANDARD};
    std::atomic<bool> auto_record_{false};
    std::atomic<bool> save_not_saved_{false};
    std::atomic<bool> judgement_hud_enabled_{true};
    std::atomic<bool> auto_pb_ghost_{false};
    std::atomic<bool> ghost_hud_enabled_{true};

    mutable std::mutex mutex_;
    std::string default_replays_dir_;
    std::string replays_dir_;
    uint64_t next_replay_seq_ = 1;
    uint64_t next_listener_handle_ = 1;
    ArkSceneHandle active_scene_handle_ = ARK_INVALID_SCENE_HANDLE;
    uint64_t active_game_root_ = kInvalidNodeHandle;
    int32_t last_known_time_ms_ = 0;

    bool recording_ = false;
    ReplayData active_rec_{};
    std::unordered_map<std::string, ReplayData> memory_replays_;
    std::deque<std::string> pending_saves_;
    std::unordered_map<std::string, PbEntry> pb_index_;

    bool playback_active_ = false;
    bool playback_free_camera_ = false;
    bool playback_applied_driver_ = false;
    bool playback_applied_gauge_override_ = false;
    bool playback_applied_modes_ = false;
    int32_t pending_playback_seek_ms_ = 0;
    FreeCameraPose free_camera_pose_{};
    std::string playback_owner_mod_;
    ReplayData playback_data_{};
    size_t touch_cursor_ = 0;
    size_t judge_cursor_ = 0;
    int32_t last_playback_time_ms_ = -2147483647;
    std::unordered_map<int64_t, ReplayActiveTouch> playback_active_touches_;
    ReplayPlaybackState playback_state_{};
    ArkReplayPlaybackSnapshot playback_snap_{};
    std::vector<ReplayJudgementPrefix> playback_prefix_;
    JudgementCounts live_judgements_{};
    uint64_t judgement_hud_ = kInvalidNodeHandle;
    uint64_t judgement_label_ = kInvalidNodeHandle;
    uint64_t pause_timeline_button_ = 0;
    std::optional<JudgementCounts> last_hud_counts_;

    std::string selected_replay_id_;
    std::vector<std::unique_ptr<ReplayRowBinding>> replay_list_bindings_;

    bool ghost_active_ = false;
    std::string ghost_owner_mod_;
    std::string ghost_label_;
    ReplayData ghost_data_{};
    ArkGhostPaceSnapshot last_ghost_pace_{};
    bool has_last_emitted_pace_ = false;
    int32_t last_emitted_score_delta_ = 0;
    int32_t last_emitted_ghost_score_ = -1;
    uint64_t ghost_hud_canvas_ = kInvalidNodeHandle;
    uint64_t ghost_hud_label_ = kInvalidNodeHandle;
    std::string last_hud_text_;

    std::vector<LuaListenerEntry> ghost_listeners_;
    std::vector<LuaListenerEntry> recorded_listeners_;
};

/* Global active extension pointer owned by plugin.cpp */
StandaloneReplayExtension* active_extension() noexcept;

/* Shared internal helpers across replay translation units (implemented in replay_codec.cpp) */
bool fail(std::string* out_error, std::string_view msg);
void copy_cstr(char* dst, size_t cap, std::string_view src) noexcept;
int32_t compute_ex_score(int32_t max_pure, int32_t pure) noexcept;
bool has_recorded_gauge_context(const ReplaySummary& s) noexcept;
std::string pb_key(std::string_view song_id, int32_t difficulty);
bool validate_recording_ids(std::string_view song_id,
                            const std::vector<std::string>& modifiers,
                            std::string* out_error = nullptr);
ReplayCheckpoint sample_checkpoint_at(const std::vector<ReplayCheckpoint>& cps, int32_t time_ms) noexcept;

/* Native-to-Lua Bridge registration & table encoders in replay_lua_bridge.cpp */
bool register_replay_lua_namespace(const ArkModContext* ctx, const ArkHostLuaBridgeAPI* lua);
void unregister_replay_lua_namespace(const ArkModContext* ctx, const ArkHostLuaBridgeAPI* lua);
void push_replay_summary_arg(ArkLuaCallContext* call, const ArkHostLuaBridgeAPI* lua, const ReplaySummary& s);
void push_ghost_pace_arg(ArkLuaCallContext* call, const ArkHostLuaBridgeAPI* lua, const ArkGhostPaceSnapshot& p);

} // namespace ark_replay_ext
