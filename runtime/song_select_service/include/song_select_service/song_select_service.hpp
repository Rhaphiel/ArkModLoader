#pragma once

#include <memory>

#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "ark/core/native_hook_registry.hpp"
#include "ark/core/rtti_resolver.hpp"
#include "chart_service/catalog_port.hpp"
#include "chart_service/parser_extension_port.hpp"
#include "history_service/history_port.hpp"
#include "host/node_handle.hpp"
#include "host/runtime_module.hpp"
#include "song_select_service/song_select_port.hpp"

namespace ark::runtime {

class IGameplayPort;
class IHookArbitrationPort;
class IUiBridgePort;
struct PlayResultInfo;
struct SongSelectRuntimeState;

enum class SongSortKey : uint8_t {
    Default = 0,
    Title,
    Artist,
    Rating,
    Date,
    Score,
    ClearLamp,
};

const char* song_sort_key_name(SongSortKey key) noexcept;
SongSortKey parse_song_sort_key(std::string_view name) noexcept;

struct SongSelectFilter {
    std::string pack_id;
    std::string query;
    int32_t side = -1;       /* -1=any, 0=Light, 1=Conflict, 2=Colorless */
    int32_t min_rating = 0;
    int32_t max_rating = 99;
    int32_t difficulty = -1; /* -1=any, 0..4 require that difficulty chart */
    bool custom_only = false;
    bool cleared_only = false;
    bool uncleared_only = false;
};

struct SongViewEntry {
    CatalogSong song;
    std::string display_title;
    std::string display_artist;
    std::string display_jacket;
    int32_t best_score = 0;
    ClearLamp best_lamp = ClearLamp::None;
    std::string best_grade = "D";
    uint32_t play_count = 0;
    bool unlocked = true;
    std::string lock_hint;
};

struct PackViewEntry {
    CatalogPack pack;
    size_t visible_song_count = 0;
    size_t cleared_song_count = 0;
};

struct SongSelectionState {
    bool active = false;
    std::string song_id;
    std::string pack_id;
    int32_t difficulty = 2; /* 0=PST, 1=PRS, 2=FTR, 3=BYD, 4=ETR */
    bool native_ui_hidden = false;
    int32_t partner_id = 0;
};

struct PlayLaunchRequest {
    std::string song_id;
    int32_t difficulty = 2;
    int32_t game_mode = 0;  /* 0=Normal, 1=World, etc. */
    bool programmatic = false;
    int32_t partner_id = 0;
    bool has_aff_override = false;
    float scroll_speed = 0.0f;
};

struct PlayLaunchHookPayload {
    const PlayLaunchRequest* request = nullptr;
    bool allow = true;
    std::string deny_reason;
};

struct IntroCutsceneContext {
    std::string layer_name;
    ArkNodeHandle root = kInvalidNodeHandle;
    std::string song_id;
    int32_t difficulty = 0;
    bool skip = false;
};

struct ResultsBeforeShowContext {
    CompletedRunRecord run;
    bool custom_handled = false;
    std::string custom_return_route;
};

using SelectionChangedListener = std::function<void(const SongSelectionState&)>;
using BeforeLaunchListener     = std::function<bool(const PlayLaunchRequest&)>; /* return false to block launch */
using PlayResultListener       = std::function<void(const PlayResultInfo&)>;
using IntroCutsceneListener    = std::function<bool(const IntroCutsceneContext&)>; /* return false to skip cutscene */

/**
 * SongSelectScene, PackSelect View Model, Launch Pipeline & Independent Results Coordinator.
 *
 * Uses 100% VTable hooks on `SongSelectScene` (slots 172, 188, 189) + signature-verified
 * `SongDatabase::getSongById` (0x07A68A4), working identically on ARM64 devices, x86_64
 * Houdini emulators, and non-jailbreak iOS.
 */
class SongSelectService : public ISongSelectPort {
public:
    using NativeSongLookupFn = std::function<void*(std::string_view song_id)>;
    using RetryLauncherFn = std::function<bool(std::string_view song_id,
                                               int32_t difficulty,
                                               int32_t game_mode,
                                               std::string* out_error)>;

    SongSelectService(const core::IBinaryImage& image,
                      const core::RttiResolver& resolver,
                      core::NativeHookRegistry& hook_registry,
                      IUiBridgePort* bridge = nullptr,
                      ICatalogPort* catalog = nullptr,
                      core::ILogger* logger = nullptr);
    ~SongSelectService() override;

    SongSelectService(const SongSelectService&) = delete;
    SongSelectService& operator=(const SongSelectService&) = delete;

    bool install();
    bool install_on_vtable(void** vtable_base, size_t slot_count);
    void uninstall();
    [[nodiscard]] bool installed() const noexcept override { return installed_; }

    /* Optional companion service bindings */
    void bind_history(IHistoryPort* history) noexcept { history_ = history; }
    void bind_gameplay(IGameplayPort* gameplay) noexcept { gameplay_ = gameplay; }
    void set_retry_launcher(RetryLauncherFn launcher);

    /* Lifecycle hooks invoked from SceneLifecycleService */
    void attach_scene(void* scene_ptr, ArkNodeHandle root_handle, bool initialized = false);
    void detach_scene(void* scene_ptr);
    [[nodiscard]] bool is_scene_active() const override;

    /* Independent Results scene lifecycle (NormalGameResultScene / Course / World) */
    void attach_results_scene(void* scene_ptr, ArkNodeHandle root_handle);
    void detach_results_scene(void* scene_ptr);
    [[nodiscard]] bool is_results_active() const;
    [[nodiscard]] ArkNodeHandle results_root_handle() const;
    void set_results_return_route(std::string route);
    [[nodiscard]] std::string results_return_route() const;

    /* Pre-play cutscene interception (HiddenSongIntroLayer / FinaleSongIntroLayer) */
    bool notify_intro_cutscene(std::string_view layer_name, ArkNodeHandle root);

    /* Native layer discovery (PackListLayer / SongListLayer / SelectedSongLayer) & takeover */
    [[nodiscard]] ArkNodeHandle get_layer_handle(std::string_view layer_name) const;
    bool set_native_ui_visible(bool visible);
    [[nodiscard]] bool is_native_ui_visible() const;
    bool set_pack_list_visible(bool visible);
    [[nodiscard]] bool is_pack_list_visible() const;

    /* Selection inspection & programmatic control */
    void poll_live_selection();
    [[nodiscard]] SongSelectionState current_selection() const;
    bool select_pack(std::string_view pack_id);
    [[nodiscard]] std::string selected_pack() const override;
    bool select_song(std::string_view song_id, int32_t difficulty, bool play_preview = true) override;
    bool set_difficulty(int32_t difficulty) override;
    bool set_partner(int32_t partner_id) override;
    [[nodiscard]] int32_t get_partner() const override;

    /* PackSelect / SongSelect View Model: filter, sort, visible lists & display overrides */
    void set_filter(SongSelectFilter filter);
    [[nodiscard]] SongSelectFilter get_filter() const;
    void clear_filter();
    void set_sort(SongSortKey key, bool ascending = true);
    [[nodiscard]] std::pair<SongSortKey, bool> get_sort() const;
    [[nodiscard]] std::vector<PackViewEntry> get_visible_packs() const;
    [[nodiscard]] std::vector<SongViewEntry> get_visible_songs(std::string_view pack_id_override = {},
                                                               int32_t difficulty_for_score = -1) const;

    void set_display_override(std::string mod_id, std::string song_id, SongDisplayOverride ov) override;
    void clear_display_override(std::string_view mod_id, std::string_view song_id = {}) override;
    [[nodiscard]] std::optional<SongDisplayOverride> get_display_override(std::string_view song_id) const;

    /* Live SelectedSongLayer presentation overrides (`SongSelect.Presentation`) */
    bool set_presentation_text(std::string_view field, std::string_view text);
    [[nodiscard]] std::optional<std::string> get_presentation_text(std::string_view field) const;
    bool set_presentation_jacket(std::string_view path);
    [[nodiscard]] std::string get_presentation_jacket() const;

    /* Programmatic song launch (enforces custom unlock & challenge rules + on_before_launch!) */
    bool launch_song(std::string_view song_id,
                     int32_t difficulty,
                     int32_t game_mode = 0,
                     std::string* out_error = nullptr) override;
    bool launch_song_with_options(std::string_view song_id,
                                  int32_t difficulty,
                                  const PlayLaunchOptions& options,
                                  std::string* out_error = nullptr) override;
    bool retry_last_song(std::string* out_error = nullptr);

    /* Result reporting (records offline history, notifies Results hook & listeners) */
    void notify_play_result(const PlayResultInfo& result, int32_t gauge_type = 0);
    [[nodiscard]] PlayLaunchRequest last_launched_session() const;
    [[nodiscard]] std::optional<CompletedRunRecord> last_completed_run() const;

    /* Test / fallback hook to supply native Song* lookup in host unit tests */
    void set_song_lookup_override(NativeSongLookupFn fn);
    void cache_native_song_ptr(std::string_view song_id, void* song_ptr);
    void invalidate_song_cache(const std::vector<std::string>& song_ids = {});
    [[nodiscard]] void* resolve_native_song(std::string_view song_id) const;

    /* Event subscriptions (auto-cleaned on mod unload) */
    uint64_t add_selection_listener(std::string mod_id, SelectionChangedListener listener);
    uint64_t add_before_launch_listener(std::string mod_id, BeforeLaunchListener listener);
    uint64_t add_result_listener(std::string mod_id, PlayResultListener listener);
    uint64_t add_intro_cutscene_listener(std::string mod_id, IntroCutsceneListener listener);
    void unregister_mod(std::string_view mod_id);

    /* Signature check helper for diagnostics & tests */
    [[nodiscard]] bool has_verified_song_db_lookup() const noexcept { return song_db_get_by_id_ != nullptr; }

    /* Wire unified HookArbitrationPort */
    void bind_hook_arbitration(IHookArbitrationPort* hook_arb);
    void bind_parser_extensions(IParserExtensionPort* parser_ext) noexcept { parser_ext_ = parser_ext; }

    /* Internal gate evaluation (unlocks + on_before_launch listeners + ark.hooks) */
    bool check_launch_gates(const PlayLaunchRequest& req, std::string* out_reason = nullptr);

private:
    std::shared_ptr<SongSelectRuntimeState> state_;
    void discover_native_layers_locked(void* scene_ptr, ArkNodeHandle root_handle);

    const core::IBinaryImage& image_;
    const core::RttiResolver& resolver_;
    core::NativeHookRegistry& hook_registry_;
    IUiBridgePort* bridge_ = nullptr;
    ICatalogPort* catalog_ = nullptr;
    IHistoryPort* history_ = nullptr;
    IGameplayPort* gameplay_ = nullptr;
    IHookArbitrationPort* hook_arb_ = nullptr;
    IParserExtensionPort* parser_ext_ = nullptr;
    core::ILogger* logger_ = nullptr;

    void* (*song_db_get_by_id_)(void* song_db, const void* game_std_string) = nullptr;
    uintptr_t pack_list_vt_ = 0;
    uintptr_t song_list_vt_ = 0;
    uintptr_t selected_song_vt_ = 0;

    uint64_t diff_handle_ = 0;
    uint64_t launch_handle_ = 0;
    uint64_t select_handle_ = 0;
    bool installed_ = false;
};

} // namespace ark::runtime
