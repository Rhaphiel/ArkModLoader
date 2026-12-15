#include "chart_service/live_catalog_internal.hpp"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <sstream>
#include <utility>

#include "chart_service/catalog_port.hpp"
#include "chart_service/custom_chart_port.hpp"
#include "cocos312/game_string.hpp"
#include "game/targets.hpp"
#include "sandbox_service/isolation_port.hpp"

namespace ark::runtime {

namespace {

using bindings::CatalogTreeAdapter;
using live_catalog_detail::effective_declared_mask;
using bindings::ScopedGameString;
using ListRow = LiveCatalogService::ListRow;

struct RowVector {
    ListRow* begin = nullptr;
    ListRow* end = nullptr;
    ListRow* capacity = nullptr;
};

static_assert(sizeof(ListRow) == 16, "Native SongListLayer row must be 16 bytes");

bool is_fallback_reserved_pack_id(std::string_view pack_id) noexcept {
    return pack_id.empty() || pack_id == "base" || pack_id == "single" || pack_id == "favorite";
}

} // namespace

void LiveCatalogService::RetiredIndicesDeleter::operator()(RetiredIndices* p) const noexcept {
    delete p;
}

void* LiveCatalogService::current_native_catalogue() const {
    if (host_base_ == 0) return nullptr;
    const auto& b = bindings_.get();
    const auto gm = bindings::GameManagerView::from_catalogue_global(host_base_, b);
    if (!gm) return nullptr;
    return *reinterpret_cast<void* const*>(gm.bytes() + b.live_catalog.game_manager_catalogue_offset);
}

std::set<std::string> LiveCatalogService::fetch_official_song_ids() const {
    if (catalog_) {
        if (auto orig = catalog_->list_original_song_ids()) {
            return *orig;
        }
    }
    return {};
}

bool LiveCatalogService::is_official_song_id(std::string_view song_id) const {
    if (online_isolator_ && online_isolator_->is_official_song(song_id)) {
        return true;
    }
    const auto official = fetch_official_song_ids();
    return official.find(std::string(song_id)) != official.end();
}

bool LiveCatalogService::is_reserved_official_pack_id(std::string_view pack_id) const {
    if (is_fallback_reserved_pack_id(pack_id)) return true;
    {
        std::lock_guard lock(official_packs_mutex_);
        if (official_pack_ids_loaded_) {
            return official_pack_ids_.contains(std::string(pack_id));
        }
    }
    if (!catalog_) return false;
    auto original_packs = catalog_->list_original_pack_ids();
    if (!original_packs) return false;
    std::lock_guard lock(official_packs_mutex_);
    if (!official_pack_ids_loaded_) {
        official_pack_ids_.insert(original_packs->begin(), original_packs->end());
        official_pack_ids_loaded_ = true;
    }
    return official_pack_ids_.contains(std::string(pack_id));
}

void LiveCatalogService::on_song_select_enter(void* scene) {
    if (!scene) return;
    std::lock_guard lock(view_mutex_);
    if (active_song_select_scene_ == scene) return;
    active_song_select_scene_ = scene;
    last_view_ = {};
    selected_pack_ = nullptr;
}

void LiveCatalogService::on_song_select_exit(void* scene) {
    std::lock_guard lock(view_mutex_);
    if (active_song_select_scene_ != scene) return;
    active_song_select_scene_ = nullptr;
    last_view_ = {};
    selected_pack_ = nullptr;
}

bool LiveCatalogService::run_on_gl_thread(std::function<bool(std::string*)> fn, std::string* out_error) {
    auto* mt = main_thread_.load(std::memory_order_acquire);
    if (!mt) {
        return fn(out_error);
    }
    auto alive = alive_;
    return mt->post_and_wait(
        [alive = std::move(alive), fn = std::move(fn)](std::string* err) -> bool {
            if (!alive->load(std::memory_order_acquire)) {
                if (err) *err = "LiveCatalogService shut down before execution";
                return false;
            }
            return fn(err);
        },
        std::chrono::seconds(10),
        dispatcher_owner_,
        out_error);
}

void LiveCatalogService::on_gl_frame_tick() {
    if (auto* mt = main_thread_.load(std::memory_order_acquire)) {
        mt->bind_current_thread_as_main();
        if (!mt->is_main_thread()) return;
    }

    const uint64_t frame = frame_counter_.fetch_add(1, std::memory_order_relaxed) + 1;

    /* 1. Periodically flush durable custom score purges (every 120 frames) */
    if (online_isolator_ && (frame % 120) == 0) {
        online_isolator_->flush_pending_score_purges();
    }

    /* 2. Monitor live native SongDatabase for catalogue rebuilds & stable-frame startup restoration */
    void* list = current_native_catalogue();
    if (!hooks_installed_ || !list) return;

    const auto& b = bindings_.get();
    size_t song_count = 0;
    size_t pack_count = 0;
    if (!CatalogTreeAdapter::safe_vector_size(CatalogTreeAdapter::songs_order(list, b),
                                              32768, &song_count) || song_count == 0 ||
        !CatalogTreeAdapter::safe_vector_size(CatalogTreeAdapter::packs_order(list, b),
                                              4096, &pack_count) || pack_count == 0) {
        stable_catalogue_frames_.store(0, std::memory_order_release);
        return;
    }

    bool rebuilt = false;
    {
        std::lock_guard lock(data_mutex_);
        if (last_native_catalogue_ && last_native_catalogue_ != list) {
            rebuilt = true;
        } else if (!active_songs_.empty()) {
            const auto& first = *active_songs_.begin();
            if (first.second && first.second->native_song) {
                bool corrupt = false;
                void* node = CatalogTreeAdapter::rbtree_find_string(
                    CatalogTreeAdapter::songs_by_id(list, b), first.first, &corrupt);
                if (!corrupt && (!node || CatalogTreeAdapter::rbtree_node_ptr_value(node) != first.second->native_song)) {
                    rebuilt = true;
                }
            }
        }
        if (rebuilt) {
            log(ARK_LOG_INFO, "Detected native SongDatabase rebuild; queueing active custom songs for restore");
            for (auto& kv : active_songs_) {
                if (kv.second) {
                    kv.second->active = false;
                    restore_queue_.push_back(kv.second->spec);
                }
                if (parser_ext_) parser_ext_->invalidate_objects("song", kv.first);
            }
            active_songs_.clear();
            detached_hidden_packs_.clear();
            hidden_packs_catalogue_ = nullptr;
            materialized_packs_catalogue_ = nullptr;
            if (!registered_packs_.empty()) {
                packs_sync_needed_ = true;
            }
            if (!hidden_packs_by_mod_.empty()) {
                hidden_packs_sync_needed_ = true;
            }
            startup_collision_checked_ = false;
            stable_catalogue_frames_.store(0, std::memory_order_release);
        }
        last_native_catalogue_ = list;
    }

    /* Wait for native catalogue count to stabilize (90 frames ~1.5s) before collision check / restore */
    if (song_count != stable_catalogue_count_) {
        stable_catalogue_count_ = song_count;
        stable_catalogue_frames_.store(0, std::memory_order_release);
        return;
    }
    const size_t cur_stable = stable_catalogue_frames_.load(std::memory_order_relaxed);
    if (cur_stable < 90) {
        stable_catalogue_frames_.store(cur_stable + 1, std::memory_order_release);
        return;
    }

    if (!startup_collision_checked_) {
        startup_collision_checked_ = true;
        (void)check_and_purge_collisions({});
    }

    bool need_materialize_packs = false;
    {
        std::lock_guard lock(data_mutex_);
        need_materialize_packs = packs_sync_needed_ ||
                                 (!registered_packs_.empty() && materialized_packs_catalogue_ != list);
    }
    if (need_materialize_packs) {
        materialize_registered_packs_gl(list);
    }

    std::vector<LiveSongSpec> restore_batch;
    {
        std::lock_guard lock(data_mutex_);
        constexpr size_t kRestoreBatchSize = 128;
        while (!restore_queue_.empty() && restore_batch.size() < kRestoreBatchSize) {
            restore_batch.push_back(std::move(restore_queue_.front()));
            restore_queue_.pop_front();
        }
    }
    if (!restore_batch.empty()) {
        /* Ensure every referenced pack is live before committing the song batch */
        std::set<std::string> ensured_packs;
        for (const auto& item : restore_batch) {
            if (!ensured_packs.insert(item.pack_id).second) continue;
            LivePackSpec pack_to_restore;
            bool has_pack = false;
            {
                std::lock_guard lock(data_mutex_);
                auto pit = registered_packs_.find(item.pack_id);
                if (pit != registered_packs_.end()) {
                    pack_to_restore = pit->second;
                    has_pack = true;
                }
            }
            if (has_pack) {
                std::string pack_err;
                (void)hot_register_pack_gl(pack_to_restore, &pack_err);
            }
        }
        const auto res = hot_register_songs_gl(restore_batch);
        for (const auto& [sid, err] : res.failed) {
            log(ARK_LOG_WARN, "Failed to restore hot-registered song '" + sid + "': " + err);
        }
    }

    bool sync_hidden = false;
    bool sync_order = false;
    {
        std::lock_guard lock(data_mutex_);
        sync_hidden = hidden_packs_sync_needed_ ||
                      (!hidden_packs_by_mod_.empty() && hidden_packs_catalogue_ != list);
        sync_order = pack_order_sync_needed_ ||
                     (!custom_pack_order_.empty() && pack_order_catalogue_ != list);
    }
    if (sync_hidden) {
        (void)sync_hidden_packs_to_native_gl();
    } else if (sync_order) {
        (void)sync_pack_order_to_native_gl();
    }
}

bool LiveCatalogService::refresh_song_list() {
    std::string ignored;
    return run_on_gl_thread([this](std::string*) {
        return refresh_song_list_gl();
    }, &ignored);
}

bool LiveCatalogService::refresh_song_list_gl() {
    if (host_base_ == 0) return false;
    LastListView view;
    {
        std::lock_guard lock(view_mutex_);
        // Navigation can retain the list node after the screen has exited.
        if (!active_song_select_scene_) return false;
        view = last_view_;
    }
    if (!view.self) return false;
    const uint64_t now = frame_counter_.load(std::memory_order_relaxed);
    if (now > view.frame && (now - view.frame) > 3600) return false;

    void* list = current_native_catalogue();
    if (!list) return false;

    const auto& b = bindings_.get();
    const auto& live = CatalogTreeAdapter::songs_order(list, b);
    size_t n = 0;
    if (!CatalogTreeAdapter::safe_vector_size(live, 32768, &n)) return false;

    std::vector<ListRow> rows;
    rows.reserve(n);
    const bool has_existing_rows = !view.rating_class_by_song.empty();
    for (size_t i = 0; i < n; ++i) {
        void* song = live.begin[i];
        if (!song) continue;
        const bindings::SongView sview(song, b);
        if (view.pack && sview.pack().raw() != view.pack) {
            continue;
        }
        bool is_retained = false;
        int32_t rc = -1;
        {
            std::lock_guard lock(data_mutex_);
            auto it = retained_songs_by_ptr_.find(song);
            if (it != retained_songs_by_ptr_.end() && it->second) {
                is_retained = true;
                const uint32_t mask = effective_declared_mask(it->second->spec);
                if (view.rc <= 4 && (mask & (1u << view.rc)) != 0) {
                    rc = static_cast<int32_t>(view.rc);
                } else if (view.rc >= 3 && !view.pack) {
                    // In All Songs on BYD/ETR, omit songs that lack that difficulty.
                    continue;
                } else {
                    rc = it->second->spec.rating_class;
                }
            }
        }
        if (!is_retained) {
            auto rem = view.rating_class_by_song.find(song);
            if (rem != view.rating_class_by_song.end()) {
                rc = rem->second;
            } else if (has_existing_rows) {
                // Preserve the active view's filter (e.g. ETR/BYD or non-deleted songs)
                // instead of flooding all songs from SongDatabase::songs_order.
                continue;
            } else if (view.rc <= 4 && sview.difficulty_at(static_cast<size_t>(view.rc)) &&
                       sview.has_difficulty(static_cast<size_t>(view.rc))) {
                rc = static_cast<int32_t>(view.rc);
            } else if (view.rc < 3) {
                for (int32_t c = 0; c < 5; ++c) {
                    if (sview.difficulty_at(static_cast<size_t>(c)) &&
                        sview.has_difficulty(static_cast<size_t>(c))) {
                        rc = c;
                        break;
                    }
                }
            }
        }
        if (rc < 0 || rc > 4) continue;
        rows.push_back(ListRow{song, rc, 0});
    }

    RowVector row_vec{};
    if (!rows.empty()) {
        row_vec.begin = rows.data();
        row_vec.end = rows.data() + rows.size();
        row_vec.capacity = rows.data() + rows.size();
    }
    ScopedGameString empty_query("");
    invoke_list_update_hook(view.self, &row_vec, view.rc, view.filter, view.group, view.sort,
                            nullptr, view.special, view.pack, &empty_query.value, view.flag, view.order);
    return true;
}

CollisionReport LiveCatalogService::check_and_purge_collisions(const std::vector<std::string>& candidate_ids) {
    CollisionReport report;
    const auto official_ids = fetch_official_song_ids();

    std::vector<std::string> to_check = candidate_ids;
    if (to_check.empty()) {
        {
            std::lock_guard lock(data_mutex_);
            for (const auto& kv : active_songs_) to_check.push_back(kv.first);
            for (const auto& r : restore_queue_) to_check.push_back(r.song_id);
        }
        if (custom_charts_) {
            for (const auto& c : custom_charts_->charts()) to_check.push_back(c.song_id);
        }
    }

    std::set<std::string> unique_candidates(to_check.begin(), to_check.end());
    std::set<std::string> collided;

    void* list = current_native_catalogue();
    for (const auto& id : unique_candidates) {
        if (official_ids.count(id) != 0) {
            collided.insert(id);
            continue;
        }
        if (online_isolator_ && online_isolator_->is_official_song(id)) {
            collided.insert(id);
            continue;
        }
        if (list) {
            bool corrupt = false;
            void* node = CatalogTreeAdapter::rbtree_find_string(
                CatalogTreeAdapter::songs_by_id(list, bindings_.get()), id, &corrupt);
            if (node && !corrupt) {
                std::lock_guard lock(data_mutex_);
                auto it = active_songs_.find(id);
                if (it == active_songs_.end() || !it->second ||
                    CatalogTreeAdapter::rbtree_node_ptr_value(node) != it->second->native_song) {
                    collided.insert(id);
                }
            }
        }
    }

    if (collided.empty()) return report;

    report.collided_ids.assign(collided.begin(), collided.end());
    {
        std::lock_guard lock(data_mutex_);
        collision_count_ += static_cast<uint32_t>(collided.size());
        restore_queue_.erase(
            std::remove_if(restore_queue_.begin(), restore_queue_.end(),
                           [&](const LiveSongSpec& s) { return collided.count(s.song_id) != 0; }),
            restore_queue_.end());
    }

    /* Evict colliding custom entries from active live registration & VFS in one batch, preserving official songs */
    std::vector<std::string> active_evictions;
    {
        std::lock_guard lock(data_mutex_);
        for (const auto& id : report.collided_ids) {
            if (active_songs_.count(id) != 0) active_evictions.push_back(id);
        }
    }
    if (!active_evictions.empty()) {
        (void)hot_unregister_songs(active_evictions);
    }
    if (online_isolator_) {
        for (const auto& id : report.collided_ids) {
            online_isolator_->unregister_protected_song(id);
        }
    }

    std::ostringstream oss;
    oss << "Detected " << report.collided_ids.size()
        << " custom song ID collision(s) with official catalog (evicted custom entries): ";
    for (size_t i = 0; i < report.collided_ids.size(); ++i) {
        if (i > 0) oss << ", ";
        oss << report.collided_ids[i];
    }
    report.summary = oss.str();
    log(ARK_LOG_WARN, report.summary);
    notify_collisions(report);
    return report;
}

void LiveCatalogService::notify_collisions(const CollisionReport& report) const {
    std::vector<CollisionNoticeCallback> cbs;
    {
        std::lock_guard lock(listeners_mutex_);
        for (const auto& l : collision_listeners_) cbs.push_back(l.cb);
    }
    for (const auto& cb : cbs) {
        if (cb) cb(report);
    }
}

uint64_t LiveCatalogService::on_custom_favorite_click(std::string owner_mod_id,
                                                      FavoriteClickCallback cb,
                                                      int32_t priority) {
    if (!cb) return 0;
    std::lock_guard lock(listeners_mutex_);
    const uint64_t h = next_listener_handle_++;
    favorite_listeners_.push_back(FavoriteListener{h, std::move(owner_mod_id), priority, std::move(cb)});
    std::stable_sort(favorite_listeners_.begin(), favorite_listeners_.end(),
                     [](const FavoriteListener& a, const FavoriteListener& b) {
                         return a.priority > b.priority;
                     });
    return h;
}

bool LiveCatalogService::unregister_favorite_click(uint64_t handle) {
    std::lock_guard lock(listeners_mutex_);
    const auto before = favorite_listeners_.size();
    favorite_listeners_.erase(
        std::remove_if(favorite_listeners_.begin(), favorite_listeners_.end(),
                       [handle](const FavoriteListener& l) { return l.handle == handle; }),
        favorite_listeners_.end());
    return favorite_listeners_.size() != before;
}

uint64_t LiveCatalogService::on_custom_cell_update(std::string owner_mod_id,
                                                   CellUpdateCallback cb,
                                                   int32_t priority) {
    if (!cb) return 0;
    std::lock_guard lock(listeners_mutex_);
    const uint64_t h = next_listener_handle_++;
    cell_listeners_.push_back(CellListener{h, std::move(owner_mod_id), priority, std::move(cb)});
    std::stable_sort(cell_listeners_.begin(), cell_listeners_.end(),
                     [](const CellListener& a, const CellListener& b) {
                         return a.priority > b.priority;
                     });
    return h;
}

bool LiveCatalogService::unregister_cell_update(uint64_t handle) {
    std::lock_guard lock(listeners_mutex_);
    const auto before = cell_listeners_.size();
    cell_listeners_.erase(
        std::remove_if(cell_listeners_.begin(), cell_listeners_.end(),
                       [handle](const CellListener& l) { return l.handle == handle; }),
        cell_listeners_.end());
    return cell_listeners_.size() != before;
}

uint64_t LiveCatalogService::on_collision_notice(std::string owner_mod_id, CollisionNoticeCallback cb) {
    if (!cb) return 0;
    std::lock_guard lock(listeners_mutex_);
    const uint64_t h = next_listener_handle_++;
    collision_listeners_.push_back(CollisionListener{h, std::move(owner_mod_id), std::move(cb)});
    return h;
}

bool LiveCatalogService::unregister_collision_notice(uint64_t handle) {
    std::lock_guard lock(listeners_mutex_);
    const auto before = collision_listeners_.size();
    collision_listeners_.erase(
        std::remove_if(collision_listeners_.begin(), collision_listeners_.end(),
                       [handle](const CollisionListener& l) { return l.handle == handle; }),
        collision_listeners_.end());
    return collision_listeners_.size() != before;
}

void LiveCatalogService::unregister_mod(std::string_view mod_id) {
    if (mod_id.empty()) return;
    {
        std::lock_guard lock(listeners_mutex_);
        const auto owned = [mod_id](const auto& listener) { return listener.owner_mod_id == mod_id; };
        std::erase_if(favorite_listeners_, owned);
        std::erase_if(cell_listeners_, owned);
        std::erase_if(collision_listeners_, owned);
    }

    // Do not wait for an unbound GL thread at startup, or for an idle
    // dispatcher during shutdown when this mod owns no catalogue entries.
    auto* mt = main_thread_.load(std::memory_order_acquire);
    if (mt && !mt->is_main_thread() && mt->pending_count() == 0) {
        std::lock_guard lock(data_mutex_);
        const auto owns_song = [mod_id](const auto& entry) {
            return entry.second && entry.second->spec.owner_mod_id == mod_id;
        };
        const auto owns_pack = [mod_id](const auto& entry) { return entry.second.owner_mod_id == mod_id; };
        const auto owns_pending = [mod_id](const auto& song) { return song.owner_mod_id == mod_id; };
        if (std::none_of(active_songs_.begin(), active_songs_.end(), owns_song) &&
            std::none_of(registered_packs_.begin(), registered_packs_.end(), owns_pack) &&
            std::none_of(restore_queue_.begin(), restore_queue_.end(), owns_pending) &&
            !hidden_packs_by_mod_.contains(std::string(mod_id))) return;
    }

    std::string error;
    if (!run_on_gl_thread([this, owner = std::string(mod_id)](std::string* err) {
            return unregister_mod_gl(owner, err);
        }, &error)) {
        log(ARK_LOG_WARN, "Failed to remove live catalogue for '" + std::string(mod_id) + "': " + error);
    }
}

bool LiveCatalogService::unregister_mod_gl(std::string_view mod_id, std::string* out_error) {
    std::vector<std::string> owned_songs;
    {
        std::lock_guard lock(data_mutex_);
        for (const auto& [id, song] : active_songs_) {
            if (song && song->spec.owner_mod_id == mod_id) owned_songs.push_back(id);
        }
    }
    if (!owned_songs.empty()) {
        const auto removed = hot_unregister_songs_gl(owned_songs);
        if (!removed.failed.empty()) {
            if (out_error) *out_error = removed.failed.front().second;
            return false;
        }
    }

    std::vector<std::string> owned_packs;
    std::vector<std::string> detached_packs;
    std::vector<std::string> pending_songs;
    {
        std::lock_guard lock(data_mutex_);
        std::erase_if(restore_queue_, [&](const LiveSongSpec& song) {
            if (song.owner_mod_id != mod_id) return false;
            if (!active_songs_.contains(song.song_id)) pending_songs.push_back(song.song_id);
            return true;
        });
        std::erase_if(undo_history_, [&](const UndoRecord& rec) { return rec.owner_mod_id == mod_id; });
        // Never cascade an unload into another mod's songs. A shared or
        // host-provided pack must remain in the native order and lookup tree.
        for (const auto& [id, pack] : registered_packs_) {
            if (pack.owner_mod_id != mod_id) continue;
            const bool shared = std::any_of(active_songs_.begin(), active_songs_.end(), [&](const auto& entry) {
                return entry.second && entry.second->spec.pack_id == id;
            }) || std::any_of(restore_queue_.begin(), restore_queue_.end(), [&](const auto& song) {
                return song.pack_id == id;
            });
            if (shared || !custom_pack_ids_.contains(id)) detached_packs.push_back(id);
            else owned_packs.push_back(id);
        }
        for (const auto& id : detached_packs) forget_pack_locked(id);
    }
    for (const auto& id : pending_songs) unmount_song_vfs(id);
    for (const auto& id : detached_packs) {
        unmount_pack_cover_vfs(id);
        if (catalog_) {
            catalog_->set_custom_pack_category(id, "");
            catalog_->remove_live_record(CatalogRecordKind::Pack, id);
        }
    }
    bool ok = true;
    for (const auto& id : owned_packs) {
        if (!hot_unregister_pack_gl(mod_id, id, false, out_error)) ok = false;
    }

    std::vector<std::string> unhidden_packs;
    uint64_t unhide_rev = 0;
    {
        std::lock_guard lock(data_mutex_);
        if (auto hit = hidden_packs_by_mod_.find(std::string(mod_id)); hit != hidden_packs_by_mod_.end()) {
            unhidden_packs.assign(hit->second.begin(), hit->second.end());
            hidden_packs_by_mod_.erase(hit);
            hidden_packs_sync_needed_ = true;
            unhide_rev = ++revision_;
        }
        if (pack_order_owner_mod_ == mod_id) {
            pack_order_owner_mod_.clear();
            custom_pack_order_.clear();
            pack_order_sync_needed_ = false;
        }
    }
    if (!unhidden_packs.empty()) {
        (void)sync_hidden_packs_to_native_gl();
        notify_catalog_changed(CatalogInvalidation{
            .revision = unhide_rev,
            .song_ids = {},
            .pack_ids = std::move(unhidden_packs),
            .metadata = false,
            .covers = false,
            .assets = false,
            .song_select = true,
        });
    }
    return ok;
}

LiveCatalogStatus LiveCatalogService::status() const {
    LiveCatalogStatus st;
    st.hooks_installed = hooks_installed_;
    st.file_utils_hooked = file_utils_hooked_;
    {
        std::lock_guard lock(view_mutex_);
        st.has_active_list_view = (last_view_.self != nullptr);
    }
    {
        std::lock_guard lock(data_mutex_);
        st.active_custom_songs = static_cast<uint32_t>(active_songs_.size());
        st.active_custom_packs = static_cast<uint32_t>(registered_packs_.size());
        st.retired_index_bytes = retired_index_bytes_;
        st.collision_count = collision_count_;
        st.index_swaps = index_swaps_;
        st.revision = revision_;
    }
    if (void* list = current_native_catalogue()) {
        const auto& b = bindings_.get();
        size_t sc = 0, pc = 0;
        const bool songs_ok = CatalogTreeAdapter::safe_vector_size(
            CatalogTreeAdapter::songs_order(list, b), 32768, &sc);
        const bool packs_ok = CatalogTreeAdapter::safe_vector_size(
            CatalogTreeAdapter::packs_order(list, b), 4096, &pc);
        if (songs_ok) {
            st.live_song_count = static_cast<uint32_t>(sc);
        }
        if (packs_ok) {
            st.live_pack_count = static_cast<uint32_t>(pc);
        }
        st.catalogue_ready = songs_ok && packs_ok && sc > 0 && pc > 0 &&
                             (!hooks_installed_ || stable_catalogue_frames_.load(std::memory_order_acquire) >= 90);
    }
    return st;
}

std::vector<std::string> LiveCatalogService::list_live_custom_song_ids() const {
    std::lock_guard lock(data_mutex_);
    std::vector<std::string> ids;
    ids.reserve(active_songs_.size());
    for (const auto& kv : active_songs_) ids.push_back(kv.first);
    return ids;
}

std::vector<std::string> LiveCatalogService::list_live_custom_pack_ids() const {
    std::lock_guard lock(data_mutex_);
    std::vector<std::string> ids;
    ids.reserve(registered_packs_.size());
    for (const auto& kv : registered_packs_) ids.push_back(kv.first);
    return ids;
}

uint64_t LiveCatalogService::catalog_revision() const {
    std::lock_guard lock(data_mutex_);
    return revision_;
}

bool LiveCatalogService::invalidate_caches(const CatalogInvalidation& scope, bool* out_refreshed_list) {
    if (out_refreshed_list) *out_refreshed_list = false;
    CatalogInvalidation effective = scope;
    const bool any_flag = effective.metadata || effective.covers || effective.assets || effective.song_select;
    if (!any_flag) {
        effective.metadata = true;
        effective.covers = true;
        effective.assets = true;
        effective.song_select = true;
    }

    if (effective.assets) {
        std::vector<LiveSongSpec> remount_songs;
        std::vector<std::pair<std::string, std::string>> remount_packs;
        {
            std::lock_guard lock(data_mutex_);
            if (effective.song_ids.empty()) {
                for (const auto& [_, rec] : active_songs_) {
                    if (rec) remount_songs.push_back(rec->spec);
                }
            } else {
                for (const auto& sid : effective.song_ids) {
                    if (auto it = active_songs_.find(sid); it != active_songs_.end() && it->second) {
                        remount_songs.push_back(it->second->spec);
                    }
                }
            }
            if (effective.pack_ids.empty()) {
                for (const auto& [pid, pspec] : registered_packs_) {
                    remount_packs.emplace_back(pid, pspec.cover_path);
                }
            } else {
                for (const auto& pid : effective.pack_ids) {
                    if (auto it = registered_packs_.find(pid); it != registered_packs_.end()) {
                        remount_packs.emplace_back(pid, it->second.cover_path);
                    }
                }
            }
        }
        for (const auto& s : remount_songs) {
            unmount_song_vfs(s.song_id);
            mount_song_vfs(s);
        }
        for (const auto& [pid, cover] : remount_packs) {
            mount_pack_cover_vfs(pid, cover);
        }
    }

    if (effective.metadata && catalog_) {
        (void)catalog_->reload();
    }
    if (effective.covers) {
        notify_pack_cover_changed();
    }
    effective.revision = catalog_revision();
    notify_catalog_changed(effective);

    if (effective.song_select) {
        const bool refreshed = refresh_song_list();
        if (out_refreshed_list) *out_refreshed_list = refreshed;
    }
    return true;
}

std::optional<std::string> LiveCatalogService::live_record_json(CatalogRecordKind kind, std::string_view id) const {
    std::lock_guard lock(data_mutex_);
    if (kind == CatalogRecordKind::Song) {
        const auto it = active_songs_.find(std::string(id));
        if (it != active_songs_.end() && it->second) return it->second->spec.song_json;
    } else {
        const auto it = registered_packs_.find(std::string(id));
        if (it != registered_packs_.end() && !it->second.pack_json.empty()) return it->second.pack_json;
    }
    return std::nullopt;
}

std::optional<std::string> LiveCatalogService::get_custom_song_pack_id(std::string_view song_id) const {
    std::lock_guard lock(data_mutex_);
    auto it = active_songs_.find(std::string(song_id));
    if (it == active_songs_.end() || !it->second) return std::nullopt;
    return it->second->spec.pack_id;
}

bool LiveCatalogService::is_registered_custom_pack(std::string_view pack_id) const {
    if (!has_custom_packs_.load(std::memory_order_acquire) || is_reserved_official_pack_id(pack_id)) return false;
    std::lock_guard lock(data_mutex_);
    const std::string id(pack_id);
    return custom_pack_ids_.contains(id) && registered_packs_.contains(id);
}

bool LiveCatalogService::handle_difficulty(void* song, uint32_t rating_class, void** out_diff) const {
    if (!song || !out_diff || !has_retained_songs_.load(std::memory_order_acquire)) return false;
    std::lock_guard lock(data_mutex_);
    auto it = retained_songs_by_ptr_.find(song);
    if (it == retained_songs_by_ptr_.end() || !it->second) return false;
    const bindings::SongView sview(song, bindings_.get());
    const uint32_t declared = static_cast<uint32_t>(std::clamp(it->second->spec.rating_class, 0, 4));
    void* fallback = sview.difficulty_at(declared).raw();
    if (rating_class > 4) {
        *out_diff = fallback;
        return true;
    }
    void* want = sview.difficulty_at(rating_class).raw();
    *out_diff = want ? want : fallback;
    return true;
}

bool LiveCatalogService::handle_diff_unlocked(void* diff) const {
    if (!diff || !has_retained_diffs_.load(std::memory_order_acquire)) return false;
    std::lock_guard lock(data_mutex_);
    return retained_diff_ptrs_.find(diff) != retained_diff_ptrs_.end();
}

bool LiveCatalogService::handle_song_unlocked(void* song) const {
    if (!song || !has_retained_songs_.load(std::memory_order_acquire)) return false;
    std::lock_guard lock(data_mutex_);
    return retained_songs_by_ptr_.find(song) != retained_songs_by_ptr_.end();
}

bool LiveCatalogService::handle_song_download_status(void* song) const {
    if (!song || !has_retained_songs_.load(std::memory_order_acquire)) return false;
    std::lock_guard lock(data_mutex_);
    return retained_songs_by_ptr_.find(song) != retained_songs_by_ptr_.end();
}

bool LiveCatalogService::handle_pack_unlocked(const void* pack_id_str) const {
    if (!pack_id_str || !has_custom_packs_.load(std::memory_order_acquire)) return false;
    std::string pack_id;
    if (!CatalogTreeAdapter::read_host_string(pack_id_str, &pack_id) || pack_id.empty()) return false;
    std::lock_guard lock(data_mutex_);
    return custom_pack_ids_.find(pack_id) != custom_pack_ids_.end();
}

bool LiveCatalogService::handle_pack_ptr_unlocked(const void* pack_ptr) const {
    if (!pack_ptr || !has_custom_packs_.load(std::memory_order_acquire)) return false;
    std::lock_guard lock(data_mutex_);
    return retained_custom_pack_ptrs_.find(pack_ptr) != retained_custom_pack_ptrs_.end();
}

bool LiveCatalogService::handle_song_owned(const void* song_ptr) const {
    if (!song_ptr || !has_retained_songs_.load(std::memory_order_acquire)) return false;
    std::lock_guard lock(data_mutex_);
    return retained_songs_by_ptr_.find(const_cast<void*>(song_ptr)) != retained_songs_by_ptr_.end();
}

bool LiveCatalogService::handle_favorite_click(void* closure) const {
    if (!closure || !has_retained_songs_.load(std::memory_order_acquire)) return false;
    void* sel_pack = nullptr;
    {
        std::lock_guard lock(view_mutex_);
        sel_pack = selected_pack_;
        if (last_view_.self) {
            const_cast<LastListView&>(last_view_).frame = frame_counter_.load(std::memory_order_relaxed);
        }
    }
    const auto& b = bindings_.get();
    const auto cell_view = bindings::FavoriteClosureView(closure, b).cell();
    if (!cell_view || cell_view.flag_locked() != 0) {
        return false;
    }
    const auto song_view = cell_view.song();
    if (!song_view) return false;

    std::string song_id;
    std::string active_pack_id;
    bool is_active = false;
    {
        std::lock_guard lock(data_mutex_);
        auto it = retained_songs_by_ptr_.find(song_view.raw());
        if (it == retained_songs_by_ptr_.end() || !it->second) return false;
        song_id = it->second->spec.song_id;
        is_active = it->second->active;
        // Report the currently browsed pack ID (matching legacy `selected_pack == song->pack`),
        // or empty string when browsing "All Songs" / "Favorites" so mods can scope pack-only actions
        // (such as favorite-to-delete inside the custom `"test"` pack) without hijacking global favorites.
        if (sel_pack != nullptr && song_view.pack().raw() == sel_pack) {
            if (!CatalogTreeAdapter::read_host_string(bindings::PackView(sel_pack, b).id_ptr(), &active_pack_id)) {
                active_pack_id = it->second->spec.pack_id;
            }
        }
    }

    std::vector<FavoriteClickCallback> cbs;
    {
        std::lock_guard lock(listeners_mutex_);
        for (const auto& l : favorite_listeners_) cbs.push_back(l.cb);
    }
    for (const auto& cb : cbs) {
        if (cb && cb(song_id, active_pack_id, cell_view.raw(), is_active)) {
            return true; /* Consumed by Mod (e.g., delete confirmation dialog) */
        }
    }
    return false;
}

void LiveCatalogService::handle_cell_update_post(void* cell, void* song, int32_t rating_class) const {
    if (!cell || !song || !has_retained_songs_.load(std::memory_order_acquire)) return;
    std::string song_id;
    std::string song_json;
    {
        std::lock_guard lock(data_mutex_);
        auto it = retained_songs_by_ptr_.find(song);
        if (it == retained_songs_by_ptr_.end() || !it->second) return;
        song_id = it->second->spec.song_id;
        song_json = it->second->spec.song_json;
    }
    if (parser_ext_ && parser_ext_->has_field_appliers("song", "song_cell_update")) {
        parser_ext_->apply_song_cell_update(song_id, rating_class, song_json, cell);
    }
    std::vector<CellUpdateCallback> cbs;
    {
        std::lock_guard lock(listeners_mutex_);
        for (const auto& l : cell_listeners_) cbs.push_back(l.cb);
    }
    for (const auto& cb : cbs) {
        if (cb) cb(song_id, rating_class, cell);
    }
}

void LiveCatalogService::handle_list_update_pre(void* self) {
    if (!self) return;
    std::lock_guard lock(view_mutex_);
    if (active_song_select_scene_) {
        selected_pack_ = bindings::SongListLayerView(self, bindings_.get()).selected_pack().raw();
    }
}

bool LiveCatalogService::clamp_list_rows_to_cell_pool(void* self,
                                                      const void* songs,
                                                      std::vector<ListRow>& out_rows) const {
    if (!self || !songs) return false;
    const size_t pool_cap = bindings::SongListLayerView(self, bindings_.get()).cell_pool_size();
    if (pool_cap == 0) return false;

    const auto& v = CatalogTreeAdapter::raw_vector_at_zero(songs);
    size_t words = 0;
    if (!CatalogTreeAdapter::safe_vector_size(v, 65536, &words) || (words % 2) != 0) return false;
    const size_t row_count = words / 2;
    if (row_count <= pool_cap) return false;

    const auto* src = reinterpret_cast<const ListRow*>(v.begin);
    std::vector<uint8_t> keep(row_count, 0);
    size_t kept = 0;
    {
        // Prioritize hot-registered custom songs so newly imported charts remain visible
        // immediately even before SongSelectScene recreates SongListLayer with a larger pool.
        std::lock_guard lock(data_mutex_);
        for (size_t i = 0; i < row_count && kept < pool_cap; ++i) {
            if (src[i].song && retained_songs_by_ptr_.find(src[i].song) != retained_songs_by_ptr_.end()) {
                keep[i] = 1;
                ++kept;
            }
        }
    }
    for (size_t i = 0; i < row_count && kept < pool_cap; ++i) {
        if (!keep[i]) {
            keep[i] = 1;
            ++kept;
        }
    }
    out_rows.clear();
    out_rows.reserve(kept);
    for (size_t i = 0; i < row_count; ++i) {
        if (keep[i]) out_rows.push_back(src[i]);
    }
    log(ARK_LOG_WARN,
        "Clamped SongListLayer::updateSongList rows from " + std::to_string(row_count) +
            " to preallocated cell pool capacity " + std::to_string(pool_cap) +
            " to prevent OOB crash (re-enter SongSelectScene to expand pool)");
    return true;
}

void LiveCatalogService::handle_list_update_post(void* self, void* songs, uint32_t rc, int32_t filter,
                                                 uint32_t group, uint32_t sort, int32_t special,
                                                 void* /*pack*/, bool flag, int32_t order) {
    if (!self) return;
    std::lock_guard lock(view_mutex_);
    if (!active_song_select_scene_) return;
    void* sel_pack = bindings::SongListLayerView(self, bindings_.get()).selected_pack().raw();
    selected_pack_ = sel_pack;
    last_view_.self = self;
    last_view_.rc = rc;
    last_view_.filter = filter;
    last_view_.group = group;
    last_view_.sort = sort;
    last_view_.special = special;
    last_view_.flag = flag;
    last_view_.order = order;
    last_view_.pack = sel_pack;
    last_view_.frame = frame_counter_.load(std::memory_order_relaxed);
    last_view_.rating_class_by_song.clear();

    if (songs) {
        const auto& v = CatalogTreeAdapter::raw_vector_at_zero(songs);
        size_t words = 0;
        if (CatalogTreeAdapter::safe_vector_size(v, 65536, &words)) {
            const size_t rows = words / 2;
            for (size_t i = 0; i < rows; ++i) {
                void* song = v.begin[2 * i];
                if (song) {
                    const int32_t row_rc = *reinterpret_cast<const int32_t*>(&v.begin[2 * i + 1]);
                    last_view_.rating_class_by_song[song] = row_rc;
                }
            }
        }
    }
}

void LiveCatalogService::handle_list_destroy(void* self) {
    std::lock_guard lock(view_mutex_);
    if (last_view_.self == self) {
        last_view_ = LastListView{};
        selected_pack_ = nullptr;
    }
}

} // namespace ark::runtime
