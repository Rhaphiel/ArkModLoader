#pragma once

/**
 * Standalone First-Party Story Mode & Native VN Engine Extension (`ark.story`).
 *
 * Exports `ArkStoryVnAPI` (`"ark:story_vn"` v1.1) onto ModBus, consumes `ArkLiveArtAPI` v1.1
 * via ModBus (`story -> live_art`), and registers `ark.story.*` (44 Lua functions),
 * `ark.StoryBrowser`, `ark.StoryPlay`, and `"story_script"` hook payload.
 *
 * Compiles strictly against `sdk/c_api/` ONLY (zero `core/`, `runtime/`, `bindings/`, or `lua.h`).
 */

#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "ark_sdk.hpp"
#include "ark_gameplay_api.h"
#include "ark_graphics_media_api.h"
#include "ark_live_art_api.h"
#include "ark_runtime_services_api.h"
#include "ark_story_vn_api.h"
#include "ark_ui_tree_api.h"

namespace ark_story_ext {

constexpr uint64_t kInvalidNodeHandle = 0;

struct Vec2f {
    float x = 0.0f;
    float y = 0.0f;
};

struct StoryCharacterTabSpec {
    std::string id;
    std::string owner_mod_id;
    std::string character_name;
    std::string subtitle;
    std::string icon_path;
    std::string route_id;
    std::vector<std::string> entry_ids;
    int32_t order = 0;
};

struct StoryGraphNodeLayout {
    std::string entry_id;
    std::string owner_mod_id;
    float x = 0.5f;
    float y = 0.5f;
    std::string style = "main";
};

struct MountedVnAssetInfo {
    std::string owner_mod_id;
    std::string kind;
    std::string logical_name;
    std::string virtual_path;
    std::string host_path;
    int32_t priority = 0;
};

struct StoryRouteSpec {
    std::string id;
    std::string owner_mod_id;
    std::string title;
    std::string description;
    std::string banner_path;
    int32_t order = 0;
};

struct StoryActSpec {
    std::string id;
    std::string route_id;
    std::string owner_mod_id;
    std::string title;
    std::string subtitle;
    int32_t order = 0;
};

struct StoryChoiceSpec {
    std::string id;
    std::string label;
    int32_t next_segment_index = -1;
    std::string launch_song_id;
    int32_t launch_difficulty = 2;
};

struct StorySegment {
    int32_t index = 0;
    std::string speaker;
    std::string text;
    std::string background;
    std::string bgm;
    std::string character_sprite;
    std::string command;
    std::vector<std::string> command_args;
    std::vector<StoryChoiceSpec> choices;
};

struct StoryEntrySpec {
    std::string id;
    std::string act_id;
    std::string route_id;
    std::string owner_mod_id;
    std::string title;
    std::string summary;
    std::vector<std::string> prerequisites;
    std::string launch_song_id;
    int32_t launch_difficulty = 2;
    std::string script_text;
    std::vector<StorySegment> segments;
};

struct StoryBrowserState {
    bool active = false;
    std::string route_id;
    std::string act_id;
    std::string entry_id;
};

struct StoryPlaybackState {
    bool active = false;
    std::string entry_id;
    std::string script_path;
    int32_t segment_index = -1;
    int32_t segment_count = 0;
    std::string speaker;
    std::string text;
    std::string background;
    std::string bgm;
    std::string character_sprite;
    std::vector<StoryChoiceSpec> choices;
    bool completed = false;
    bool waiting_choice = false;
    bool native_vn_active = false;
};

struct StoryCommandContext {
    std::string entry_id;
    int32_t segment_index = 0;
    std::string command;
    std::vector<std::string> args;
    StoryPlaybackState* playback = nullptr;
};

struct StoryScriptHookContext {
    std::string entry_id;
    int32_t segment_index = 0;
    std::string speaker;
    std::string text;
    std::string background;
    std::string bgm;
    std::string command;
    std::vector<std::string> args;
    bool skip_segment = false;
};

struct NativeVnCommandInvocation {
    std::string command_type;
    void* vn_scene_ptr = nullptr;
    std::string entry_id;
    std::string text_or_arg;
    int32_t command_index = 0;
    std::optional<std::string> override_text;
};

struct ButtonAction {
    std::function<void()> fn;
};

class StandaloneStoryExtension {
public:
    bool init(const ArkModContext* ctx, const ArkHostAPI* host);
    void shutdown();

    [[nodiscard]] bool installed() const noexcept { return installed_; }
    [[nodiscard]] uint32_t hooked_vn_command_count() const noexcept { return hooked_vn_cmd_count_; }

    static std::vector<StorySegment> parse_vn_script(std::string_view script_text);

    void attach_browser_scene(void* scene_ptr, uint64_t root_handle);
    void detach_browser_scene(void* scene_ptr);
    [[nodiscard]] bool is_browser_active() const;
    [[nodiscard]] uint64_t browser_root_handle() const;

    void attach_vn_scene(void* scene_ptr, uint64_t root_handle);
    void detach_vn_scene(void* scene_ptr);
    [[nodiscard]] bool is_vn_active() const;
    [[nodiscard]] uint64_t vn_root_handle() const;

    bool register_route(StoryRouteSpec spec, std::string* out_error = nullptr);
    bool register_act(StoryActSpec spec, std::string* out_error = nullptr);
    bool register_entry(StoryEntrySpec spec, std::string* out_error = nullptr);
    bool register_lua_command(std::string mod_id,
                              std::string command_name,
                              ArkLuaCallbackRef cb_ref,
                              std::string* out_error = nullptr);
    void unregister_mod(std::string_view mod_id);

    uint64_t register_native_vn_command_interceptor_c(std::string mod_id,
                                                      std::string command_filter,
                                                      ArkNativeVnCommandFn cb,
                                                      void* user_data);
    uint64_t register_native_vn_command_interceptor_lua(std::string mod_id,
                                                        std::string command_filter,
                                                        ArkLuaCallbackRef cb_ref);
    bool unregister_native_vn_command_interceptor(uint64_t handle, std::string_view mod_id = {});
    bool register_dialogue_override(std::string mod_id,
                                    std::string match_key,
                                    std::string replacement_utf8);

    /* Native VN asset/script/override & graph/progress-gate extensions (story_native_extensions.cpp) */
    bool mount_native_vn_asset(std::string_view owner_mod_id,
                               std::string_view asset_name,
                               std::string_view host_file_path,
                               int32_t priority = 10,
                               std::string* out_error = nullptr);
    bool mount_native_vn_audio(std::string_view owner_mod_id,
                               std::string_view audio_key,
                               std::string_view host_file_path,
                               int32_t priority = 10,
                               std::string* out_error = nullptr);
    bool mount_native_vn_script(std::string_view owner_mod_id,
                                std::string_view script_name,
                                std::string_view host_file_path,
                                int32_t priority = 10,
                                std::string* out_error = nullptr);
    bool mount_native_vn_script_text(std::string_view owner_mod_id,
                                     std::string_view script_name,
                                     std::string_view script_text,
                                     int32_t priority = 10,
                                     std::string* out_error = nullptr);
    bool register_native_vn_script_override(std::string_view owner_mod_id,
                                            std::string_view target_script_name,
                                            std::string_view replacement_vfs_path,
                                            std::string* out_error = nullptr);
    [[nodiscard]] std::optional<std::string> resolve_native_vn_script_override(std::string_view raw_path) const;
    [[nodiscard]] std::vector<MountedVnAssetInfo> list_mounted_vn_assets(std::string_view owner_mod_id = {}) const;

    bool register_character_tab(StoryCharacterTabSpec spec, std::string* out_error = nullptr);
    [[nodiscard]] std::vector<StoryCharacterTabSpec> list_character_tabs() const;
    bool select_character_tab(std::string_view tab_id);
    [[nodiscard]] std::string selected_character_tab() const;
    bool set_entry_graph_layout(StoryGraphNodeLayout layout, std::string* out_error = nullptr);
    [[nodiscard]] std::optional<StoryGraphNodeLayout> get_entry_graph_layout(std::string_view entry_id) const;
    bool render_story_graph_overlay(std::string_view owner_mod_id, std::string* out_error = nullptr);
    void clear_story_graph_overlay();
    [[nodiscard]] bool graph_overlay_active() const;

    bool bind_progress_gates();
    bool set_hide_locked_progress_entries(std::string_view owner_mod_id, bool enabled);
    [[nodiscard]] bool hide_locked_progress_entries_active() const;
    [[nodiscard]] bool progress_filter_supported() const noexcept;

    bool set_var(std::string_view key, std::string_view value);
    [[nodiscard]] std::optional<std::string> get_var(std::string_view key) const;
    [[nodiscard]] std::unordered_map<std::string, std::string> list_vars() const;
    [[nodiscard]] bool eval_condition(std::string_view expr) const;

    bool set_post_game_return(std::string_view entry_id, int32_t segment_index = 0);
    void clear_post_game_return();
    void on_gameplay_enter(void* scene, std::string_view song_id, int32_t difficulty);
    void on_gameplay_exit(void* scene, bool finished);
    void cancel_unfinished_gameplay_return();
    bool on_gameplay_returned(uint64_t results_root = kInvalidNodeHandle);
    void detach_results_scene(uint64_t root);

    [[nodiscard]] ArkStoryVnStatus native_vn_status() const;

    [[nodiscard]] std::vector<StoryRouteSpec> list_routes() const;
    [[nodiscard]] std::vector<StoryActSpec> list_acts(std::string_view route_id = {}) const;
    [[nodiscard]] std::vector<StoryEntrySpec> list_entries(std::string_view act_id = {}) const;
    [[nodiscard]] std::optional<StoryEntrySpec> get_entry(std::string_view entry_id) const;

    [[nodiscard]] bool is_entry_completed(std::string_view entry_id) const;
    bool mark_entry_completed(std::string_view entry_id, bool completed = true, std::string* out_error = nullptr);
    [[nodiscard]] bool is_entry_unlocked(std::string_view entry_id, std::string* out_missing_prereq = nullptr) const;

    bool select_route(std::string_view route_id);
    bool select_act(std::string_view act_id);
    bool select_entry(std::string_view entry_id);
    [[nodiscard]] StoryBrowserState browser_state() const;

    bool start_entry(std::string_view entry_id, std::string* out_error = nullptr);
    bool advance_segment(std::string* out_error = nullptr);
    bool choose_branch(std::string_view choice_id, std::string* out_error = nullptr);
    void stop_playback();
    [[nodiscard]] StoryPlaybackState playback_state() const;

    uint64_t add_segment_lua_listener(std::string mod_id, ArkLuaCallbackRef cb_ref);

    void on_native_story_entry_selected(std::string_view entry_id);
    void on_native_vn_init(std::string_view entry_id, std::string_view script_name, void* scene = nullptr);
    void on_native_vn_script_loaded(std::string_view script_path);
    void dispatch_native_vn_command(NativeVnCommandInvocation& inv);

    /* Shared helpers used by story_native_extensions.cpp & hooks */
    [[nodiscard]] const ArkHostAPI* host() const noexcept { return sdk_.host(); }
    [[nodiscard]] const ArkHostLuaBridgeAPI* lua_bridge() const noexcept { return sdk_.lua(); }
    [[nodiscard]] const ArkModContext* ctx() const noexcept { return sdk_.ctx(); }
    [[nodiscard]] const ArkUiTreeAPI* ui_tree() const noexcept { return ui_tree_; }
    [[nodiscard]] const ArkRuntimeServicesAPI* services() const noexcept { return services_; }
    uint64_t add_overlay_button(uint64_t parent, float x, float y, float width, float height, int32_t z,
                                std::function<void()> action,
                                std::vector<std::unique_ptr<ButtonAction>>& action_store);
    void log(ArkLogLevel level, std::string_view msg) const;

    size_t story_entry_id_offset() const noexcept { return story_entry_id_offset_; }
    size_t vn_say_text_offset() const noexcept { return vn_say_text_offset_; }
    size_t vn_play_game_song_id_offset() const noexcept { return vn_play_game_song_id_offset_; }

private:
    struct RegisteredLuaCommand {
        std::string mod_id;
        ArkLuaCallbackRef cb_ref = ARK_INVALID_LUA_CALLBACK_REF;
    };
    struct NativeVnInterceptorEntry {
        uint64_t id = 0;
        std::string mod_id;
        std::string filter;
        ArkNativeVnCommandFn c_cb = nullptr;
        void* c_ud = nullptr;
        ArkLuaCallbackRef lua_cb = ARK_INVALID_LUA_CALLBACK_REF;
    };
    struct DialogueOverrideEntry {
        std::string mod_id;
        std::string replacement;
    };
    struct StoryGameReturn {
        std::string entry_id;
        int32_t segment = 0;
        std::string song_id;
        int32_t difficulty = 0;
        void* scene = nullptr;
        bool finished = false;
    };
    struct SegSub {
        uint64_t id = 0;
        std::string mod_id;
        ArkLuaCallbackRef cb_ref = ARK_INVALID_LUA_CALLBACK_REF;
    };
    struct VnScriptOverrideEntry {
        std::string owner_mod_id;
        std::string replacement_vfs_path;
    };

    bool install_tier1_vtables();
    size_t install_native_vn_commands();
    void uninstall_hooks();
    bool apply_segment_locked(const StoryEntrySpec& entry, int32_t seg_index, std::string* out_error);
    bool start_entry_at(std::string_view entry_id, int32_t index, std::string* out_error);
    bool present_segment(const StoryEntrySpec& entry, int32_t index, std::string* out_error);
    bool execute_builtin_command(const StoryEntrySpec& entry, const StorySegment& seg,
                                 StoryPlaybackState& snap, std::string* out_error);
    bool launch_story_song(std::string_view song_id, int32_t difficulty, std::string* out_error);
    void notify_segment_listeners(const StoryPlaybackState& snap);
    void render_browser_custom_overlay();
    void clear_browser_custom_overlay();
    void render_playback_overlay(const StoryPlaybackState& snap);
    void clear_playback_overlay();
    void clear_playback_media();
    uint64_t playback_parent() const;
    void cleanup_native_extensions_for_mod(std::string_view mod_id);
    void clear_native_extensions();
    void sync_progress_gates_locked();
    const ArkLiveArtAPI* live_art_api();
    std::optional<std::string> storage_get_str(std::string_view bucket, std::string_view key) const;
    static std::string progress_storage_key(std::string_view entry_id);
    void* scene_key_for_handle(uint64_t root_handle) const;

    static void on_scene_enter_cb(const ArkSceneEventInfo* ev, void* ud);
    static void on_scene_exit_cb(const ArkSceneEventInfo* ev, void* ud);
    static void on_mod_unloaded_cb(const ArkModBinaryEvent* ev, void* ud);
    static void on_chart_ready_cb(const ArkModBinaryEvent* ev, void* ud);
    static void on_gameplay_exit_cb(const ArkModBinaryEvent* ev, void* ud);

    ark::sdk::HostClient sdk_;
    ark::sdk::ScopedModApiExport api_export_;
    ark::sdk::SubscriptionBag subs_;
    const ArkGameplayAPI* gameplay_ = nullptr;
    const ArkUiTreeAPI* ui_tree_ = nullptr;
    const ArkGraphicsMediaAPI* gfx_ = nullptr;
    const ArkLiveArtAPI* live_art_ = nullptr;
    const ArkRuntimeServicesAPI* services_ = nullptr;

    std::string vn_script_cache_dir_;
    size_t story_entry_id_offset_ = 8;
    size_t vn_say_text_offset_ = 16;
    size_t vn_play_game_song_id_offset_ = 16;

    ark::sdk::ScopedNativeHook story_select_hook_;
    ark::sdk::ScopedNativeHook vn_init_hook_;
    ark::sdk::ScopedNativeHook vn_script_hook_;
    std::vector<ark::sdk::ScopedNativeHook> vn_cmd_hooks_;
    uint32_t hooked_vn_cmd_count_ = 0;
    bool installed_ = false;

    std::vector<uint64_t> browser_overlay_nodes_;
    std::vector<std::unique_ptr<ButtonAction>> browser_btn_actions_;
    std::vector<uint64_t> playback_overlay_nodes_;
    std::vector<std::unique_ptr<ButtonAction>> playback_btn_actions_;
    uint64_t results_root_ = kInvalidNodeHandle;
    uint64_t video_node_ = kInvalidNodeHandle;
    std::string story_bgm_;
    std::string story_shader_;
    size_t browser_page_ = 0;

    mutable std::mutex mutex_;
    void* active_browser_ = nullptr;
    uint64_t browser_root_ = kInvalidNodeHandle;
    void* active_vn_ = nullptr;
    uint64_t vn_root_ = kInvalidNodeHandle;
    StoryBrowserState browser_{};
    StoryPlaybackState playback_{};
    std::unordered_map<std::string, StoryRouteSpec> routes_;
    std::unordered_map<std::string, StoryActSpec> acts_;
    std::unordered_map<std::string, StoryEntrySpec> entries_;
    std::unordered_map<std::string, RegisteredLuaCommand> commands_;
    std::unordered_set<std::string> completed_cache_;
    std::vector<NativeVnInterceptorEntry> vn_interceptors_;
    std::unordered_map<std::string, std::vector<DialogueOverrideEntry>> dialogue_overrides_;
    std::unordered_map<std::string, std::string> vars_;
    std::unordered_map<std::string, uint64_t> vn_live_art_handles_;
    void* native_command_scene_ = nullptr;
    std::string native_entry_id_;
    int32_t native_cmd_counter_ = 0;
    std::optional<int32_t> next_segment_;
    std::optional<StoryGameReturn> game_return_;
    std::vector<SegSub> seg_subs_;
    uint64_t next_sub_id_ = 1;

    /* Native extension state (story_native_extensions.cpp) */
    mutable std::mutex ext_mutex_;
    std::vector<MountedVnAssetInfo> mounted_assets_;
    std::unordered_map<std::string, std::vector<VnScriptOverrideEntry>> script_overrides_;
    std::unordered_map<std::string, StoryCharacterTabSpec> chara_tabs_;
    std::string selected_tab_id_;
    std::unordered_map<std::string, StoryGraphNodeLayout> graph_layouts_;
    std::string graph_overlay_owner_;
    std::vector<uint64_t> graph_overlay_nodes_;
    std::vector<std::unique_ptr<ButtonAction>> graph_btn_actions_;
    bool progress_gates_bound_ = false;
    bool progress_gates_patched_ = false;
    std::unordered_set<std::string> hide_locked_requesters_;
};

StandaloneStoryExtension* active_extension() noexcept;

/* Shared internal constants & helpers across story translation units */
inline constexpr const char* kStoryProgressBucket = "ark.story_progress";
inline constexpr const char* kStoryVarsBucket = "ark.story_vars";
inline constexpr const char* kStoryOverlayOwner = "__ark.story_vn";
inline constexpr size_t kVnCommandClassCount = 17;

void set_vn_shadow_vtable(const ArkShadowVTableAPI* api) noexcept;
std::string trim_sv(std::string_view sv);
std::optional<int32_t> parse_story_index(std::string_view text);

void push_story_playback_arg(ArkLuaCallContext* call, const ArkHostLuaBridgeAPI* lua, const StoryPlaybackState& pb);
void push_story_command_ctx_arg(ArkLuaCallContext* call, const ArkHostLuaBridgeAPI* lua, const StoryCommandContext& ctx);
void apply_story_command_result(ArkLuaCallContext* call, const ArkHostLuaBridgeAPI* lua, const ArkValue& val, StoryPlaybackState* pb);
void push_native_vn_inv_arg(ArkLuaCallContext* call, const ArkHostLuaBridgeAPI* lua, const NativeVnCommandInvocation& inv);
void apply_native_vn_inv_result(ArkLuaCallContext* call, const ArkHostLuaBridgeAPI* lua, const ArkValue& val, NativeVnCommandInvocation& inv);
bool register_story_lua_bridge(const ArkModContext* ctx, const ArkHostLuaBridgeAPI* lua, StandaloneStoryExtension* ext);
void unregister_story_lua_bridge(const ArkModContext* ctx, const ArkHostLuaBridgeAPI* lua);

} // namespace ark_story_ext
