#pragma once

/**
 * Standalone First-Party Extended Modes Extension (`ark.modes`).
 *
 * Manages offline Custom Courses / Medley runs and Composable Modifiers,
 * exporting `ArkModesAPI` (`"ark:modes"` v1.1) onto ModBus and registering
 * `ark.modes.*` (33 Lua functions) + `ark.CourseSelect` scene role.
 *
 * Compiles strictly against `sdk/c_api/` ONLY (zero `core/`, `runtime/`, `bindings/`, or `lua.h`).
 */

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "ark_sdk.hpp"
#include "ark_chart_pipeline_api.h"
#include "ark_gameplay_api.h"
#include "ark_input_pipeline_api.h"
#include "ark_modes_api.h"
#include "ark_platform_bridge_api.h"
#include "ark_runtime_services_api.h"
#include "ark_ui_tree_api.h"

namespace ark_modes_ext {

constexpr uint64_t kInvalidNodeHandle = 0;

struct PlayResultInfo {
    std::string song_id;
    int32_t difficulty = 2;
    int32_t score = 0;
    float hp = 0.0f;
    int32_t combo = 0;
    int32_t max_pure = 0;
    int32_t pure = 0;
    int32_t far = 0;
    int32_t lost = 0;
    bool cleared = false;
    bool track_lost = false;
};

struct CoursePoolEntry {
    std::string song_id;
    int32_t difficulty = 2;
};

struct CourseStageSpec {
    std::string song_id;
    int32_t difficulty = 2;
    std::vector<CoursePoolEntry> random_pool;
    std::string title_override;
    std::optional<float> scroll_speed_override;
    std::string aff_override;
};

struct CourseSpec {
    std::string id;
    std::string owner_mod_id;
    std::string title;
    std::string subtitle;
    std::string badge_label;
    std::string banner_path;
    int32_t tier = 1;
    ArkCourseGaugeMode gauge_mode = ARK_COURSE_GAUGE_CARRYOVER;
    float initial_hp = 100.0f;
    float min_hp_clear = 1.0f;
    bool carryover_hp = true;
    int32_t min_total_score = 0;
    std::vector<CourseStageSpec> stages;
};

struct CourseProgressRecord {
    std::string course_id;
    bool cleared = false;
    int32_t attempts = 0;
    int32_t best_total_score = 0;
    float best_remaining_hp = 0.0f;
    std::string best_grade;
    std::string badge_earned;
    int64_t last_played_at = 0;
};

struct CourseStageResult {
    int32_t stage_index = 0;
    std::string song_id;
    int32_t difficulty = 2;
    int32_t score = 0;
    float hp = 0.0f;
    int32_t max_combo = 0;
    int32_t max_pure = 0;
    int32_t pure = 0;
    int32_t far = 0;
    int32_t lost = 0;
    bool cleared = false;
};

struct ResolvedCourseStage {
    std::string song_id;
    int32_t difficulty = 2;
    std::string title_override;
    std::optional<float> scroll_speed_override;
    std::string aff_override;
};

struct ActiveCourseRun {
    bool active = false;
    bool completed = false;
    bool failed = false;
    bool awaiting_next_stage = false;
    uint64_t run_id = 0;
    uint64_t seed = 0;
    std::string course_id;
    std::string owner_mod_id;
    std::string title;
    std::string badge_label;
    ArkCourseGaugeMode gauge_mode = ARK_COURSE_GAUGE_CARRYOVER;
    bool carryover_hp = true;
    float initial_hp = 100.0f;
    float min_hp_clear = 1.0f;
    int32_t min_total_score = 0;
    int32_t stage_index = 0;
    float current_hp = 100.0f;
    int32_t total_score = 0;
    int32_t max_combo = 0;
    int32_t total_max_pure = 0;
    int32_t total_pure = 0;
    int32_t total_far = 0;
    int32_t total_lost = 0;
    std::string grade;
    uint64_t active_root = kInvalidNodeHandle;
    std::vector<ResolvedCourseStage> resolved_stages;
    std::vector<CourseStageResult> stage_results;
};

struct CoursePresentationOptions {
    float width = 840.0f;
    float height = 480.0f;
    int32_t z_order = 85;
    int32_t max_visible_cards = 6;
    bool hide_native_ui = false;
};

struct CoursePresentationState {
    bool active = false;
    bool native_ui_hidden = false;
    size_t visible_course_count = 0;
    std::string selected_course_id;
    uint64_t root_node = kInvalidNodeHandle;
};

struct ModifierSpec {
    std::string id;
    std::string owner_mod_id;
    std::string name;
    std::string description;
    ArkModifierCategory category = ARK_MOD_CAT_CHALLENGE;
    bool affects_gameplay = true;
    bool builtin = false;
    std::string conflict_group;
    std::vector<std::string> conflicts_with;
    std::vector<std::string> requires_ids;
    int32_t priority = 0;
    bool expose_in_settings = false;
    std::unordered_map<std::string, std::string> default_config;
};

struct ModifierState {
    ModifierSpec spec;
    bool enabled = false;
    std::unordered_map<std::string, std::string> config;
};

struct ModifierToggleResult {
    bool ok = false;
    std::string error;
    std::vector<std::string> disabled_conflicts;
    std::vector<std::string> disabled_dependents;
};

class StandaloneModesExtension {
public:
    bool init(const ArkModContext* ctx, const ArkHostAPI* host);
    void shutdown();

    void set_sandbox_mode(ArkSandboxMode mode) noexcept;
    [[nodiscard]] ArkSandboxMode sandbox_mode() const noexcept;

    void attach_course_scene(void* scene_ptr, uint64_t root_handle);
    void detach_course_scene(void* scene_ptr);
    [[nodiscard]] bool is_course_scene_active() const;
    [[nodiscard]] uint64_t active_course_root() const;
    bool select_course(std::string_view course_id);
    [[nodiscard]] std::string selected_course_id() const;

    bool render_course_overlay(std::string_view owner_mod_id,
                               const CoursePresentationOptions& opts = {},
                               std::string* out_error = nullptr);
    void clear_course_overlay();
    bool set_native_course_ui_hidden(bool hidden);
    [[nodiscard]] CoursePresentationState presentation_state() const;

    bool register_course(CourseSpec spec, std::string* out_error = nullptr);
    bool unregister_course(std::string_view owner_mod_id, std::string_view course_id);
    [[nodiscard]] std::vector<CourseSpec> list_courses() const;
    [[nodiscard]] std::optional<CourseSpec> get_course(std::string_view course_id) const;
    [[nodiscard]] std::optional<CourseProgressRecord> get_course_progress(std::string_view course_id) const;
    bool reset_course_progress(std::string_view owner_mod_id,
                               std::string_view course_id,
                               std::string* out_error = nullptr);

    bool start_course(std::string_view course_id,
                      uint64_t seed = 0,
                      bool auto_launch_stage = true,
                      std::string* out_error = nullptr);
    bool advance_next_stage(std::string* out_error = nullptr);
    bool abort_course(std::string_view reason = {});
    [[nodiscard]] std::optional<ActiveCourseRun> active_course_run() const;
    [[nodiscard]] std::optional<ActiveCourseRun> last_course_run() const;

    bool register_modifier(ModifierSpec spec, std::string* out_error = nullptr);
    bool unregister_modifier(std::string_view owner_mod_id, std::string_view modifier_id);
    [[nodiscard]] std::vector<ModifierState> list_modifiers(std::optional<ArkModifierCategory> filter = std::nullopt) const;
    [[nodiscard]] std::optional<ModifierState> get_modifier(std::string_view modifier_id) const;
    [[nodiscard]] std::vector<std::string> active_modifier_ids() const;
    bool begin_replay_modifiers(const char* const* ids, size_t count,
                                const ArkReplayModifierConfig* config, size_t config_count);
    void end_replay_modifiers();
    [[nodiscard]] bool is_modifier_enabled(std::string_view modifier_id) const;
    [[nodiscard]] bool has_gameplay_affecting_modifiers() const;
    [[nodiscard]] std::vector<std::string> list_conflicts_for(std::string_view modifier_id) const;

    ModifierToggleResult set_modifier_enabled(std::string_view modifier_id,
                                              bool enabled,
                                              bool replace_conflicts = false);
    bool set_modifier_config(std::string_view modifier_id,
                             std::string_view key,
                             std::string_view value,
                             std::string* out_error = nullptr);
    [[nodiscard]] std::optional<std::string> get_modifier_config(std::string_view modifier_id,
                                                                 std::string_view key) const;

    void on_gameplay_enter(uint64_t root, std::string_view song_id, int32_t difficulty);
    void on_gameplay_exit(uint64_t root, const PlayResultInfo* result);

    uint64_t add_modifiers_changed_lua_listener(std::string mod_id, ArkLuaCallbackRef cb_ref);
    bool remove_modifiers_changed_lua_listener(uint64_t handle);
    uint64_t add_course_event_lua_listener(std::string mod_id, ArkLuaCallbackRef cb_ref);
    bool remove_course_event_lua_listener(uint64_t handle);

    void unregister_mod(std::string_view mod_id);

    [[nodiscard]] static std::string compute_course_grade(int32_t total_score, int32_t stage_count);
    [[nodiscard]] static std::string_view category_name(ArkModifierCategory cat) noexcept;
    [[nodiscard]] static std::optional<ArkModifierCategory> parse_category(std::string_view s) noexcept;
    [[nodiscard]] static std::string_view gauge_mode_name(ArkCourseGaugeMode mode) noexcept;
    [[nodiscard]] static std::optional<ArkCourseGaugeMode> parse_gauge_mode(std::string_view s) noexcept;

    [[nodiscard]] const ArkHostAPI* host() const noexcept { return sdk_.host(); }
    [[nodiscard]] const ArkHostLuaBridgeAPI* lua_bridge() const noexcept { return sdk_.lua(); }
    [[nodiscard]] const ArkModContext* ctx() const noexcept { return sdk_.ctx(); }

private:
    struct LuaModListener {
        uint64_t id = 0;
        std::string owner_mod_id;
        ArkLuaCallbackRef cb_ref = ARK_INVALID_LUA_CALLBACK_REF;
    };

    struct SettingToggleBinding {
        StandaloneModesExtension* self = nullptr;
        std::string modifier_id;
    };

    struct VisibilityTransformParams {
        std::atomic<bool> active{false};
        std::atomic<bool> want_sudden{false};
        std::atomic<float> cutoff_z{-4785.0f};
        std::atomic<float> fade_start_z{-5220.0f};
        std::atomic<float> fade_end_z{-1066.0f};
        std::atomic<bool> opacity_hook_active{false};
    };

    void seed_builtin_modifiers();
    void register_mod_settings();
    void restore_builtin_modifiers();
    void sync_builtin_toggle_settings();
    void sync_chart_compile_modifiers();
    bool effective_modifier_enabled_locked(std::string_view id) const;
    void clear_chart_compile_modifiers();
    bool modifiers_conflict_locked(const ModifierSpec& a, const ModifierSpec& b) const;
    std::vector<ResolvedCourseStage> resolve_course_stages(const CourseSpec& spec, uint64_t seed) const;
    bool launch_stage_unlocked(const ResolvedCourseStage& stage,
                               const ActiveCourseRun& run,
                               std::string* out_error);
    void apply_builtin_gameplay_modifiers(const std::vector<ModifierState>& active_mods);
    void clear_builtin_gameplay_modifiers();
    void teardown_overlay_handles(std::vector<uint64_t> nodes,
                                  std::vector<std::pair<uint64_t, bool>> restore_native);
    CourseProgressRecord load_progress_locked(std::string_view course_id) const;
    bool save_progress_locked(const CourseProgressRecord& rec) const;
    std::optional<std::string> storage_get_str(std::string_view bucket, std::string_view key) const;
    void notify_modifiers_changed(const std::vector<std::string>& active_ids);
    void notify_course_event(std::string_view event_type, const ActiveCourseRun& run);

    static void on_scene_enter_cb(const ArkSceneEventInfo* ev, void* user_data);
    static void on_scene_exit_cb(const ArkSceneEventInfo* ev, void* user_data);
    static void on_sandbox_changed_cb(const ArkModBinaryEvent* ev, void* ud);
    static void on_mod_unloaded_cb(const ArkModBinaryEvent* ev, void* ud);
    static void on_chart_ready_cb(const ArkModBinaryEvent* ev, void* ud);
    static void on_settle_cb(const ArkModBinaryEvent* ev, void* ud);
    static void on_presentation_fallback_cb(void* ud);
    static void on_setting_toggled_cb(int32_t opt, void* ud);
    static void visibility_render_transform_cb(ArkNoteRenderTransformCtx* ctx, void* ud);
    static float visibility_opacity_hook_cb(void* logic_note, int32_t progress_z, uint8_t note_kind, void* ud);
    static bool chart_aff_preprocess_cb(const char* aff_text, size_t aff_len,
                                        ArkAffWriteFn write_out, void* write_ctx, void* ud);
    static size_t chart_sky_flip_ranges_cb(const char* song_id, int32_t last_note_ms,
                                           ArkChartTimeRange* out_ranges, size_t max_ranges, void* ud);

    ark::sdk::HostClient sdk_;
    ark::sdk::ScopedModApiExport api_export_;
    ark::sdk::SubscriptionBag subs_;
    const ArkChartPipelineAPI* chart_pipeline_ = nullptr;
    const ArkGameplayAPI* gameplay_ = nullptr;
    const ArkInputPipelineAPI* input_pipeline_ = nullptr;
    const ArkUiTreeAPI* ui_tree_ = nullptr;
    const ArkRuntimeServicesAPI* services_ = nullptr;
    const ArkPlatformBridgeAPI* platform_ = nullptr;

    std::atomic<ArkSandboxMode> sandbox_mode_{ARK_SANDBOX_STANDARD};
    std::atomic<bool> syncing_mod_settings_{false};
    VisibilityTransformParams vis_params_{};

    mutable std::mutex mutex_;
    void* active_course_scene_ = nullptr;
    uint64_t active_course_root_ = kInvalidNodeHandle;
    std::string selected_course_id_;
    CoursePresentationState presentation_{};
    std::string presentation_owner_mod_;
    std::vector<uint64_t> overlay_nodes_;
    std::vector<std::pair<uint64_t, bool>> hidden_native_children_;

    std::unordered_map<std::string, CourseSpec> courses_;
    std::unordered_map<std::string, ModifierState> modifiers_;
    std::optional<std::vector<ModifierState>> replay_modifiers_;
    std::unordered_map<std::string, std::unique_ptr<SettingToggleBinding>> setting_bindings_;
    std::vector<std::unique_ptr<SettingToggleBinding>> builtin_setting_bindings_;

    uint64_t next_run_id_ = 1;
    std::optional<ActiveCourseRun> active_run_;
    std::optional<ActiveCourseRun> last_run_;
    bool gameplay_active_ = false;
    uint64_t active_gameplay_root_ = kInvalidNodeHandle;
    uint64_t visibility_render_transform_id_ = 0;
    uint64_t visibility_opacity_hook_id_ = 0;
    uint64_t aff_preprocessor_handle_ = 0;
    uint64_t sky_ranges_handle_ = 0;
    bool applied_autoplay_ = false;
    bool applied_timing_override_ = false;

    uint64_t next_listener_id_ = 1;
    std::vector<LuaModListener> mod_listeners_;
    std::vector<LuaModListener> course_listeners_;
};

StandaloneModesExtension* active_extension() noexcept;

/* Shared internal constants & helpers across modes translation units (implemented in plugin.cpp) */
inline constexpr uint32_t kAccessTierStandard = 0u;
inline constexpr uint32_t kAccessTierOfflineNotSaved = 1u;
inline constexpr uint8_t kNoteKindArc = 2u;
inline constexpr uint8_t kNoteKindArcTap = 3u;
inline constexpr float kLaneFarZ = -8700.0f;
inline constexpr const char* kCallbackOwnerId = "ark.modes";
inline constexpr const char* kPresentationPoint = "ark:modes.course_presentation";

bool fail(std::string* out_error, std::string_view msg);
bool is_safe_id(std::string_view id) noexcept;
uint64_t splitmix64(uint64_t& x) noexcept;
uint64_t hash_fnv1a64(std::string_view s) noexcept;
int64_t now_unix_sec() noexcept;
float parse_finite_float(std::string_view s, float fallback) noexcept;
int32_t parse_i32(std::string_view s, int32_t fallback) noexcept;
std::string setting_id_for_modifier(std::string_view modifier_id);
std::string format_aff_float(float v);

void push_string_array_arg(ArkLuaCallContext* call, const ArkHostLuaBridgeAPI* lua, const std::vector<std::string>& items);
void push_course_run_arg(ArkLuaCallContext* call, const ArkHostLuaBridgeAPI* lua, const ActiveCourseRun& run);
bool register_modes_lua_bridge(const ArkModContext* ctx, const ArkHostLuaBridgeAPI* lua, StandaloneModesExtension* ext);
void unregister_modes_lua_bridge(const ArkModContext* ctx, const ArkHostLuaBridgeAPI* lua);

} // namespace ark_modes_ext
