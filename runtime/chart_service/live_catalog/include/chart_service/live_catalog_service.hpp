#pragma once

#include <atomic>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

#include "ark/core/hal.hpp"
#include "ark/core/mod_bus.hpp"
#include "ark/core/native_hook_registry.hpp"
#include "ark/core/rtti_resolver.hpp"
#include "ark/core/vfs.hpp"
#include "ark_live_catalog_api.h"
#include "game/views/game_system_views.hpp"
#include "host/main_thread_dispatcher.hpp"

namespace ark::runtime {

class ICustomChartPort;
class ICatalogPort;
class ISandboxIsolationPort;

struct LivePackSpec {
    std::string owner_mod_id;
    std::string pack_id;
    std::string pack_json;
    std::string after_pack_id;
    std::string before_pack_id;
    std::string cover_path;
    std::string custom_category;
};

struct LivePackUpdateSpec {
    std::string owner_mod_id;
    std::string pack_id;
    std::string pack_json;
    std::string cover_path;
    std::optional<std::string> custom_category;
    std::string after_pack_id;
    std::string before_pack_id;
};

struct LiveSongSpec {
    std::string owner_mod_id;
    std::string song_id;
    std::string pack_id;
    std::string song_json;
    std::string directory;
    std::string aff_filename;
    std::string jacket_filename;
    std::string small_jacket_filename;
    std::string audio_filename;
    std::string preview_audio_filename;
    std::string background_filename;
    std::map<int32_t, std::string> aff_files;
    std::map<int32_t, std::string> jacket_files;
    std::map<int32_t, std::string> small_jacket_files;
    std::map<int32_t, std::string> audio_files;
    std::map<int32_t, std::string> background_files;
    std::string revision;
    int32_t rating_class = 2;
    uint32_t declared_class_mask = 0; /* 0 = auto from aff_files or 0..2 + rating_class */
    bool keep_local_scores = false;
};

struct CollisionReport {
    std::vector<std::string> collided_ids;
    std::string summary;
};

struct BatchCatalogResult {
    std::vector<std::string> succeeded_ids;
    std::vector<std::pair<std::string, std::string>> failed;
    uint32_t index_swaps = 0;
};

struct LiveCatalogStatus {
    bool hooks_installed = false;
    bool file_utils_hooked = false;
    bool catalogue_ready = false;
    bool has_active_list_view = false;
    uint32_t active_custom_songs = 0;
    uint32_t active_custom_packs = 0;
    uint32_t live_song_count = 0;
    uint32_t live_pack_count = 0;
    uint64_t retired_index_bytes = 0;
    uint32_t collision_count = 0;
    uint32_t index_swaps = 0;
};

/**
 * LiveCatalogService — Live In-Memory SongDatabase/PackList Hot Registration,
 * Custom-Song-Scoped Native Routing, Live SongListLayer Refresh & Startup Collision Recovery.
 *
 * Strictly obeys safety red lines:
 *  - Refuses any official song ID (from pristine songs/songlist or native SongDatabase).
 *  - All path/difficulty/unlock/favorite/cell hooks check the retained custom-song table first
 *    and pass non-registered (official) songs straight through untouched.
 *  - Auto-registers every hot-registered song with OnlineSyncIsolator.
 *  - Uses retired-buffer atomic index swaps on the GL thread so live UI iterators never dangle.
 */
class LiveCatalogService {
public:
    using FavoriteClickCallback =
        std::function<bool(const std::string& song_id, const std::string& pack_id, void* cell_ptr, bool is_active)>;
    using CellUpdateCallback =
        std::function<void(const std::string& song_id, int32_t rating_class, void* cell_ptr)>;
    using CollisionNoticeCallback = std::function<void(const CollisionReport& report)>;

    LiveCatalogService(core::VirtualFileSystem* vfs = nullptr,
                       ICatalogPort* catalog = nullptr,
                       ICustomChartPort* custom_charts = nullptr,
                       ISandboxIsolationPort* online_isolator = nullptr,
                       core::ILogger* logger = nullptr,
                       MainThreadDispatcher* main_thread = nullptr);
    ~LiveCatalogService();

    LiveCatalogService(const LiveCatalogService&) = delete;
    LiveCatalogService& operator=(const LiveCatalogService&) = delete;

    void bind_main_thread(MainThreadDispatcher* main_thread) noexcept;
    void set_bindings(std::shared_ptr<const bindings::ResolvedBindings> bindings) {
        bindings_.set(std::move(bindings));
    }

    /* Installs FileUtils::getStringFromFile VTable hook + all 13 chained native SongDatabase/UserData hooks */
    bool install(const core::IBinaryImage& image,
                 const core::RttiResolver& rtti,
                 core::NativeHookRegistry& registry);
    void uninstall();

    /* Exports pure-C11 ArkLiveCatalogAPI as ("ark", "live_catalog") v1.0 on ModBus */
    bool export_to_mod_bus(core::ModBus& bus);

    /* Per-frame GL maintenance: score purge flush & native SongDatabase rebuild/restore check */
    void on_gl_frame_tick();

    void on_song_select_enter(void* scene);
    void on_song_select_exit(void* scene);

    /* GL-thread-safe hot pack & song registration (runs inline if already on GL thread, or blocks up to 10s) */
    bool hot_register_pack(const LivePackSpec& spec, std::string* out_error = nullptr);
    bool hot_unregister_pack(std::string_view owner_mod_id,
                             std::string_view pack_id,
                             bool cascade_songs = false,
                             std::string* out_error = nullptr);
    bool hot_update_pack(const LivePackUpdateSpec& patch, std::string* out_error = nullptr);
    bool move_custom_song(std::string_view owner_mod_id,
                          std::string_view song_id,
                          std::string_view target_pack_id,
                          std::string* out_error = nullptr);
    bool set_pack_cover(std::string_view owner_mod_id,
                        std::string_view pack_id,
                        std::string_view host_image_path,
                        std::string* out_error = nullptr);
    bool hot_register_song(const LiveSongSpec& spec, std::string* out_error = nullptr);
    BatchCatalogResult hot_register_songs(const std::vector<LiveSongSpec>& specs);
    bool hot_unregister_song(std::string_view song_id, std::string* out_error = nullptr);
    BatchCatalogResult hot_unregister_songs(const std::vector<std::string>& song_ids);
    bool refresh_song_list();

    /* Resolves effective file paths for a registered custom song at a given rating_class (host-testable) */
    [[nodiscard]] std::optional<std::string> resolve_custom_aff_path(std::string_view song_id,
                                                                     int32_t rating_class) const;
    [[nodiscard]] std::optional<std::string> resolve_custom_jacket_path(std::string_view song_id,
                                                                        int32_t rating_class,
                                                                        bool small_img = false) const;
    [[nodiscard]] std::optional<std::string> resolve_custom_audio_path(std::string_view song_id,
                                                                       int32_t rating_class,
                                                                       bool preview = false) const;
    [[nodiscard]] std::optional<std::string> get_custom_song_pack_id(std::string_view song_id) const;

    /* Checks candidate IDs (or all registered custom IDs if empty) against pristine official songlist */
    CollisionReport check_and_purge_collisions(const std::vector<std::string>& candidate_ids = {});

    /* Custom-song-scoped UI callbacks */
    uint64_t on_custom_favorite_click(std::string owner_mod_id, FavoriteClickCallback cb, int32_t priority = 0);
    bool unregister_favorite_click(uint64_t handle);

    uint64_t on_custom_cell_update(std::string owner_mod_id, CellUpdateCallback cb, int32_t priority = 0);
    bool unregister_cell_update(uint64_t handle);

    uint64_t on_collision_notice(std::string owner_mod_id, CollisionNoticeCallback cb);
    bool unregister_collision_notice(uint64_t handle);

    /* Cleans up callbacks & hot-registered songs owned by a mod being unloaded */
    void unregister_mod(std::string_view mod_id);

    [[nodiscard]] LiveCatalogStatus status() const;
    [[nodiscard]] std::vector<std::string> list_live_custom_song_ids() const;
    [[nodiscard]] std::vector<std::string> list_live_custom_pack_ids() const;

    /* Internal native hook entry points (dispatched from static thunks) */
    bool handle_aff_path(void* song, uint32_t rating_class, std::string* out_path) const;
    bool handle_pack_image_path(void* pack, std::string* out_path) const;
    [[nodiscard]] bool is_registered_custom_pack(std::string_view pack_id) const;
    [[nodiscard]] bool native_pack_cover_available() const noexcept;
    [[nodiscard]] bool native_pack_click_fallback_available() const noexcept;
    void set_pack_cover_invalidator(std::function<void()> fn) {
        std::lock_guard lock(listeners_mutex_);
        invalidate_pack_cover_cache_ = std::move(fn);
    }
    bool handle_jacket_path(void* song, uint32_t rating_class, bool small_img, std::string* out_path) const;
    bool handle_audio_path(void* song, uint32_t rating_class, bool preview, std::string* out_path) const;
    bool handle_difficulty(void* song, uint32_t rating_class, void** out_diff) const;
    bool handle_diff_unlocked(void* diff) const;
    bool handle_song_unlocked(void* song) const;
    bool handle_song_download_status(void* song) const;
    bool handle_pack_unlocked(const void* pack_id_str) const;
    bool handle_pack_ptr_unlocked(const void* pack_ptr) const;
    bool handle_song_owned(const void* song_ptr) const;
    bool handle_favorite_click(void* closure) const;
    void handle_cell_update_post(void* cell, void* song, int32_t rating_class) const;
    struct ListRow {
        void* song = nullptr;
        int32_t rating_class = 0;
        int32_t reserved = 0;
    };

    void handle_list_update_pre(void* self);
    bool clamp_list_rows_to_cell_pool(void* self, const void* songs, std::vector<ListRow>& out_rows) const;
    void handle_list_update_post(void* self, void* songs, uint32_t rc, int32_t filter,
                                 uint32_t group, uint32_t sort, int32_t special,
                                 void* pack, bool flag, int32_t order);
    void handle_list_destroy(void* self);

private:
    struct TempCatalogue {
        alignas(8) uint8_t bytes[176]{};
    };

    struct RetainedSong {
        LiveSongSpec spec;
        void* native_song = nullptr;
        void* native_catalogue = nullptr;
        bool active = false;
        bool was_favorite = false;
    };

    struct RetiredIndices;
    struct RetiredIndicesDeleter {
        void operator()(RetiredIndices* p) const noexcept;
    };
    struct DetourSlots;

    struct LastListView {
        void* self = nullptr;
        uint32_t rc = 0;
        int32_t filter = 0;
        uint32_t group = 0;
        uint32_t sort = 0;
        int32_t special = 0;
        bool flag = false;
        int32_t order = 0;
        void* pack = nullptr;
        uint64_t frame = 0;
        std::map<void*, int32_t> rating_class_by_song;
    };

    struct FavoriteListener {
        uint64_t handle = 0;
        std::string owner_mod_id;
        int32_t priority = 0;
        FavoriteClickCallback cb;
    };

    struct CellListener {
        uint64_t handle = 0;
        std::string owner_mod_id;
        int32_t priority = 0;
        CellUpdateCallback cb;
    };

    struct CollisionListener {
        uint64_t handle = 0;
        std::string owner_mod_id;
        CollisionNoticeCallback cb;
    };

    void log(ArkLogLevel level, std::string_view msg) const;
    bool run_on_gl_thread(std::function<bool(std::string*)> fn, std::string* out_error);
    static const std::string*& temp_songlist_override() noexcept;
    static const std::string*& temp_packlist_override() noexcept;
    void invoke_list_update_hook(void* self, void* songs, uint32_t rc, int32_t filter,
                                 uint32_t group, uint32_t sort, void* tags, int32_t special,
                                 void* pack, void* query, bool flag, int32_t order);

    std::unique_ptr<TempCatalogue> parse_native_pack(const LivePackSpec& spec, void*& pack, std::string* out_error);
    std::unordered_set<const void*> forget_pack_locked(const std::string& id);
    bool unregister_mod_gl(std::string_view mod_id, std::string* out_error);
    bool hot_register_pack_gl(const LivePackSpec& spec, std::string* out_error);
    bool commit_pack_gl(const LivePackSpec& spec, const LivePackUpdateSpec* patch, std::string* out_error);
    bool hot_unregister_pack_gl(std::string_view owner_mod_id,
                                std::string_view pack_id,
                                bool cascade_songs,
                                std::string* out_error);
    bool hot_update_pack_gl(const LivePackUpdateSpec& patch, std::string* out_error);
    bool move_custom_song_gl(std::string_view owner_mod_id,
                             std::string_view song_id,
                             std::string_view target_pack_id,
                             std::string* out_error);
    bool set_pack_cover_gl(std::string_view owner_mod_id,
                           std::string_view pack_id,
                           std::string_view host_image_path,
                           std::string* out_error);
    bool hot_register_song_gl(const LiveSongSpec& spec, std::string* out_error);
    BatchCatalogResult hot_register_songs_gl(const std::vector<LiveSongSpec>& specs);
    bool hot_unregister_song_gl(std::string_view song_id, std::string* out_error);
    BatchCatalogResult hot_unregister_songs_gl(const std::vector<std::string>& song_ids);
    bool refresh_song_list_gl();

    void mount_song_vfs(const LiveSongSpec& spec);
    void unmount_song_vfs(std::string_view song_id);
    void mount_pack_cover_vfs(std::string_view pack_id, std::string_view cover_path);
    void unmount_pack_cover_vfs(std::string_view pack_id);
    void notify_pack_cover_changed() const;
    std::set<std::string> fetch_official_song_ids() const;
    bool is_official_song_id(std::string_view song_id) const;
    [[nodiscard]] bool is_reserved_official_pack_id(std::string_view pack_id) const;
    void* current_native_catalogue() const;
    void notify_collisions(const CollisionReport& report) const;
    void refresh_custom_entry_flags_locked() noexcept {
        has_retained_songs_.store(!retained_songs_by_ptr_.empty(), std::memory_order_release);
        has_retained_diffs_.store(!retained_diff_ptrs_.empty(), std::memory_order_release);
        has_custom_packs_.store(
            !custom_pack_ids_.empty() || !created_custom_pack_ptrs_.empty() || !retained_custom_pack_ptrs_.empty(),
            std::memory_order_release);
    }

    core::VirtualFileSystem* vfs_ = nullptr;
    ICatalogPort* catalog_ = nullptr;
    ICustomChartPort* custom_charts_ = nullptr;
    ISandboxIsolationPort* online_isolator_ = nullptr;
    core::ILogger* logger_ = nullptr;
    core::NativeHookRegistry* registry_ = nullptr;
    bindings::BindingsHolder bindings_{};
    std::atomic<MainThreadDispatcher*> main_thread_{nullptr};
    std::string dispatcher_owner_;
    std::shared_ptr<std::atomic<bool>> alive_;

    uintptr_t host_base_ = 0;
    struct NativeHelpers {
        uintptr_t pack_parser = 0;
        uintptr_t catalogue_ctor = 0;
        uintptr_t pack_id_insert = 0;
        uintptr_t song_parser = 0;
        uintptr_t song_id_insert = 0;
        uintptr_t rb_tree_balance = 0;
        uintptr_t favorite_add = 0;
        uintptr_t favorite_remove = 0;
        uintptr_t unlock_ctor = 0;
    } native_helpers_;
    void* (*host_operator_new_)(size_t) = nullptr;
    bool hooks_installed_ = false;
    bool file_utils_hooked_ = false;
    std::vector<uint64_t> hook_handles_;
    std::unique_ptr<DetourSlots> slots_;
    std::function<void()> invalidate_pack_cover_cache_;

    std::atomic<uint64_t> frame_counter_{0};

    mutable std::mutex view_mutex_;
    void* active_song_select_scene_ = nullptr;
    LastListView last_view_{};
    void* selected_pack_ = nullptr;

    mutable std::mutex official_packs_mutex_;
    mutable bool official_pack_ids_loaded_ = false;
    mutable std::unordered_set<std::string> official_pack_ids_;

    mutable std::mutex data_mutex_;
    std::atomic<bool> has_retained_songs_{false};
    std::atomic<bool> has_retained_diffs_{false};
    std::atomic<bool> has_custom_packs_{false};
    std::map<std::string, LivePackSpec> registered_packs_;
    std::set<std::string> custom_pack_ids_;
    std::unordered_set<const void*> created_custom_pack_ptrs_;
    std::unordered_set<const void*> retained_custom_pack_ptrs_;
    std::map<std::string, std::unordered_set<const void*>> custom_pack_ptrs_by_id_;
    std::map<std::string, std::shared_ptr<RetainedSong>> active_songs_;
    std::map<void*, std::shared_ptr<RetainedSong>> retained_songs_by_ptr_;
    std::unordered_set<void*> retained_diff_ptrs_;
    std::vector<std::unique_ptr<TempCatalogue>> retained_catalogues_;
    std::vector<void*> retired_pack_buffers_;
    std::vector<std::unique_ptr<RetiredIndices, RetiredIndicesDeleter>> retired_indices_;
    uint64_t retired_index_bytes_ = 0;
    uint32_t index_swaps_ = 0;
    void* last_native_catalogue_ = nullptr;
    std::deque<LiveSongSpec> restore_queue_;
    size_t stable_catalogue_count_ = 0;
    std::atomic<size_t> stable_catalogue_frames_{0};
    bool startup_collision_checked_ = false;
    uint32_t collision_count_ = 0;

    mutable std::mutex listeners_mutex_;
    uint64_t next_listener_handle_ = 1;
    std::vector<FavoriteListener> favorite_listeners_;
    std::vector<CellListener> cell_listeners_;
    std::vector<CollisionListener> collision_listeners_;

    ArkLiveCatalogAPI c_api_{};
};

} // namespace ark::runtime
