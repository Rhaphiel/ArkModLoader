#include "chart_service/live_catalog_internal.hpp"

#include <algorithm>
#include <cstring>
#include <sstream>

#include "chart_service/catalog_port.hpp"
#include "chart_service/live_catalog_json.hpp"
#include "cocos312/game_string.hpp"
#include "game/targets.hpp"
#include "sandbox_service/isolation_port.hpp"

namespace ark::runtime {
namespace {

using bindings::CatalogTreeAdapter;
using bindings::GameStdStringBridge;
using bindings::HostPointerVector;
using bindings::HostStringPtrPair;
using bindings::ScopedGameString;
using live_catalog_detail::effective_declared_mask;
using live_catalog_detail::kMaxSessionSongs;
using live_catalog_detail::ScopedListOverride;

constexpr uint64_t kIndexMemoryBudget = 128ull * 1024ull * 1024ull;
constexpr size_t kMaxLiveSongs = 32768;

} // namespace

bool LiveCatalogService::hot_register_song(const LiveSongSpec& spec, std::string* out_error) {
    return run_on_gl_thread([this, spec](std::string* err) {
        return hot_register_song_gl(spec, err);
    }, out_error);
}

bool LiveCatalogService::hot_update_song(const LiveSongUpdateSpec& patch, std::string* out_error) {
    return run_on_gl_thread([this, patch](std::string* err) {
        return hot_update_song_gl(patch, err);
    }, out_error);
}

BatchCatalogResult LiveCatalogService::hot_register_songs(const std::vector<LiveSongSpec>& specs) {
    BatchCatalogResult out;
    if (specs.empty()) return out;
    std::string gl_err;
    const bool ran = run_on_gl_thread([this, &specs, &out](std::string*) {
        out = hot_register_songs_gl(specs);
        return true;
    }, &gl_err);
    if (!ran) {
        for (const auto& s : specs) {
            out.failed.emplace_back(s.song_id, gl_err.empty() ? "GL thread dispatch failed" : gl_err);
        }
    }
    return out;
}

bool LiveCatalogService::hot_register_song_gl(const LiveSongSpec& spec, std::string* out_error) {
    const auto res = hot_register_songs_gl(std::vector<LiveSongSpec>{spec});
    if (!res.succeeded_ids.empty()) return true;
    if (out_error) {
        *out_error = !res.failed.empty() ? res.failed.front().second : "Failed to hot-register song";
    }
    return false;
}

BatchCatalogResult LiveCatalogService::hot_register_songs_gl(const std::vector<LiveSongSpec>& specs) {
    BatchCatalogResult result;
    if (specs.empty()) return result;

    std::vector<LiveSongSpec> validated;
    validated.reserve(specs.size());
    std::set<std::string> seen_in_batch;

    for (const auto& raw_spec : specs) {
        if (raw_spec.song_id.empty() || !is_valid_custom_song_id(raw_spec.song_id)) {
            result.failed.emplace_back(raw_spec.song_id, "Invalid song_id");
            continue;
        }
        if (raw_spec.pack_id.empty() || raw_spec.song_json.empty()) {
            result.failed.emplace_back(raw_spec.song_id, "pack_id and song_json are required");
            continue;
        }
        if (raw_spec.rating_class < 0 || raw_spec.rating_class > 4) {
            result.failed.emplace_back(raw_spec.song_id, "rating_class must be 0..4");
            continue;
        }
        if (!seen_in_batch.insert(raw_spec.song_id).second) {
            result.failed.emplace_back(raw_spec.song_id, "Duplicate song_id in registration batch");
            continue;
        }
        /* Strict compliance guard: NEVER register or override an official song ID! */
        if (is_official_song_id(raw_spec.song_id)) {
            result.failed.emplace_back(
                raw_spec.song_id, "Refused: song_id '" + raw_spec.song_id + "' belongs to the official catalog");
            continue;
        }
        std::string working_json = raw_spec.song_json;
        std::string parse_err;
        if (!run_parser_ext_json("song", "live_register", raw_spec.song_id, raw_spec.owner_mod_id,
                                 working_json, &parse_err)) {
            result.failed.emplace_back(raw_spec.song_id, parse_err);
            continue;
        }
        std::string norm_err;
        auto normalized = normalize_live_song_json(working_json, raw_spec.song_id, raw_spec.pack_id, &norm_err);
        if (!normalized) {
            result.failed.emplace_back(raw_spec.song_id, norm_err);
            continue;
        }
        LiveSongSpec safe_spec = raw_spec;
        safe_spec.song_json = std::move(*normalized);
        validated.push_back(std::move(safe_spec));
    }
    if (validated.empty()) return result;

    void* list = current_native_catalogue();
    if (!hooks_installed_ || !file_utils_hooked_) {
        /* Host simulation mode */
        std::vector<LiveSongSpec> host_ready;
        host_ready.reserve(validated.size());
        {
            std::lock_guard lock(data_mutex_);
            size_t projected = active_songs_.size();
            for (const auto& spec : validated) {
                if (active_songs_.count(spec.song_id)) {
                    result.failed.emplace_back(spec.song_id, "Song '" + spec.song_id + "' is already hot-registered");
                    continue;
                }
                if (projected >= kMaxSessionSongs) {
                    result.failed.emplace_back(spec.song_id, "Session custom song limit reached");
                    continue;
                }
                ++projected;
                host_ready.push_back(spec);
            }
        }
        std::vector<bool> prot_ok(host_ready.size(), true);
        if (online_isolator_ && !host_ready.empty()) {
            std::vector<std::pair<std::string, bool>> batch_prot;
            batch_prot.reserve(host_ready.size());
            for (const auto& s : host_ready) batch_prot.emplace_back(s.song_id, s.keep_local_scores);
            prot_ok = online_isolator_->register_protected_songs_batch(batch_prot);
        }
        std::vector<LiveSongSpec> mounted_specs;
        mounted_specs.reserve(host_ready.size());
        uint64_t committed_rev = 0;
        {
            std::lock_guard lock(data_mutex_);
            for (size_t i = 0; i < host_ready.size(); ++i) {
                const auto& spec = host_ready[i];
                if (!prot_ok[i]) {
                    result.failed.emplace_back(spec.song_id, "Cannot protect custom song scores");
                    continue;
                }
                if (active_songs_.count(spec.song_id)) {
                    result.failed.emplace_back(spec.song_id, "Song '" + spec.song_id + "' is already hot-registered");
                    continue;
                }
                auto entry = std::make_shared<RetainedSong>();
                entry->spec = spec;
                entry->active = true;
                active_songs_[spec.song_id] = entry;
                mounted_specs.push_back(spec);
                result.succeeded_ids.push_back(spec.song_id);
            }
            if (!result.succeeded_ids.empty()) {
                ++index_swaps_;
                committed_rev = ++revision_;
                result.index_swaps = 1;
            }
        }
        std::vector<std::string> affected_packs;
        for (const auto& spec : mounted_specs) {
            mount_song_vfs(spec);
            if (catalog_) {
                catalog_->upsert_live_record(CatalogRecordKind::Song, spec.song_id, spec.song_json, spec.owner_mod_id);
            }
            if (parser_ext_ && !live_catalog_detail::ScopedLiveParserFlags::tls_skip_notify()) {
                (void)parser_ext_->notify_object_published(
                    "song", spec.song_id, spec.song_json, committed_rev, spec.owner_mod_id);
            }
            if (std::find(affected_packs.begin(), affected_packs.end(), spec.pack_id) == affected_packs.end()) {
                affected_packs.push_back(spec.pack_id);
            }
        }
        if (!mounted_specs.empty()) {
            notify_catalog_changed(CatalogInvalidation{
                .revision = committed_rev,
                .song_ids = result.succeeded_ids,
                .pack_ids = std::move(affected_packs),
                .metadata = true,
                .covers = false,
                .assets = true,
                .song_select = true,
            });
        }
        return result;
    }

    const auto& b = bindings_.get();
    const auto& lc = b.live_catalog;
    size_t current_count = 0;
    const bool native_ready = list != nullptr &&
        CatalogTreeAdapter::safe_vector_size(CatalogTreeAdapter::songs_order(list, b), kMaxLiveSongs, &current_count) &&
        current_count > 0;
    if (!native_ready) {
        // On real Android/iOS startup, mods can restore persisted songs BEFORE Arcaea finishes
        // populating native SongDatabase. Queue them into restore_queue_ and mount VFS/catalog
        // metadata immediately so on_gl_frame_tick() materializes every song as soon as
        // SongDatabase stabilizes (zero lost songs on restart!).
        std::vector<LiveSongSpec> to_queue;
        to_queue.reserve(validated.size());
        {
            std::lock_guard lock(data_mutex_);
            for (const auto& s : validated) {
                if (active_songs_.contains(s.song_id)) {
                    result.failed.emplace_back(s.song_id, "Song '" + s.song_id + "' is already hot-registered");
                    continue;
                }
                std::erase_if(restore_queue_, [&](const LiveSongSpec& q) { return q.song_id == s.song_id; });
                restore_queue_.push_back(s);
                to_queue.push_back(s);
                result.succeeded_ids.push_back(s.song_id);
            }
        }
        if (online_isolator_ && !to_queue.empty()) {
            std::vector<std::pair<std::string, bool>> batch_prot;
            batch_prot.reserve(to_queue.size());
            for (const auto& s : to_queue) batch_prot.emplace_back(s.song_id, s.keep_local_scores);
            (void)online_isolator_->register_protected_songs_batch(batch_prot);
        }
        std::vector<std::string> affected_packs;
        for (const auto& s : to_queue) {
            mount_song_vfs(s);
            if (catalog_) {
                catalog_->upsert_live_record(CatalogRecordKind::Song, s.song_id, s.song_json, s.owner_mod_id);
            }
            if (std::find(affected_packs.begin(), affected_packs.end(), s.pack_id) == affected_packs.end()) {
                affected_packs.push_back(s.pack_id);
            }
        }
        if (!to_queue.empty()) {
            uint64_t rev = 0;
            {
                std::lock_guard lock(data_mutex_);
                rev = ++revision_;
            }
            notify_catalog_changed(CatalogInvalidation{
                .revision = rev,
                .song_ids = result.succeeded_ids,
                .pack_ids = std::move(affected_packs),
                .metadata = true,
                .covers = false,
                .assets = true,
                .song_select = false,
            });
            log(ARK_LOG_INFO, "Deferred " + std::to_string(to_queue.size()) +
                                  " custom song(s) until native SongDatabase finishes loading");
        }
        return result;
    }

    auto& songs_order = CatalogTreeAdapter::songs_order(list, b);
    auto& songs_by_id = CatalogTreeAdapter::songs_by_id(list, b);

    struct ReadySpec {
        LiveSongSpec spec;
        void* pack_ptr = nullptr;
    };
    std::vector<ReadySpec> ready;
    ready.reserve(validated.size());
    std::map<std::string, void*> pack_ptrs;

    for (auto& spec : validated) {
        bool corrupt = false;
        if (CatalogTreeAdapter::rbtree_find_string(songs_by_id, spec.song_id, &corrupt) != nullptr || corrupt) {
            result.failed.emplace_back(spec.song_id, "Song '" + spec.song_id + "' already exists in live SongDatabase");
            continue;
        }
        void* pack_ptr = nullptr;
        auto pit = pack_ptrs.find(spec.pack_id);
        if (pit != pack_ptrs.end()) {
            pack_ptr = pit->second;
        } else {
            std::string pack_err;
            pack_ptr = ensure_registered_pack_in_native_gl(spec.pack_id, list, &pack_err);
            if (!pack_ptr) {
                result.failed.emplace_back(
                    spec.song_id,
                    !pack_err.empty()
                        ? pack_err
                        : ("Target pack '" + spec.pack_id + "' is not registered in live PackList"));
                continue;
            }
            pack_ptrs[spec.pack_id] = pack_ptr;
        }
        ready.push_back(ReadySpec{std::move(spec), pack_ptr});
    }
    if (ready.empty()) return result;

    struct ParsedItem {
        LiveSongSpec spec;
        void* pack_ptr = nullptr;
        void* native_song = nullptr;
        bool was_favorite = false;
    };
    std::vector<ParsedItem> parsed_items;
    parsed_items.reserve(ready.size());
    std::vector<std::unique_ptr<TempCatalogue>> batch_catalogues;

    auto run_native_parse = [&](const std::vector<const ReadySpec*>& chunk,
                                std::unique_ptr<TempCatalogue>& out_temp,
                                std::map<std::string, std::pair<void*, bool>>& out_by_id) -> bool {
        out_temp = std::make_unique<TempCatalogue>();
        reinterpret_cast<void (*)(void*)>(native_helpers_.catalogue_ctor)(out_temp->bytes);
        std::set<std::string> inserted_packs;
        for (const auto* item : chunk) {
            if (!inserted_packs.insert(item->spec.pack_id).second) continue;
            HostStringPtrPair pack_pair(item->spec.pack_id, item->pack_ptr);
            reinterpret_cast<void* (*)(void*, const void*, const void*)>(
                native_helpers_.pack_id_insert)(
                &CatalogTreeAdapter::packs_by_id(out_temp->bytes, b), &pack_pair, &pack_pair);
        }

        std::string doc = "{\"songs\":[";
        for (size_t i = 0; i < chunk.size(); ++i) {
            if (i > 0) doc.push_back(',');
            doc += chunk[i]->spec.song_json;
        }
        doc += "]}";

        {
            ScopedListOverride override_doc(temp_songlist_override(), doc);
            reinterpret_cast<void (*)(void*)>(native_helpers_.song_parser)(out_temp->bytes);
        }

        const auto& parsed_vec = CatalogTreeAdapter::songs_order(out_temp->bytes, b);
        size_t parsed_n = 0;
        if (!CatalogTreeAdapter::safe_vector_size(parsed_vec, chunk.size() + 16, &parsed_n) || parsed_n == 0) {
            return false;
        }
        const auto& fav_tree = CatalogTreeAdapter::favorites_by_id(out_temp->bytes, b);
        for (size_t i = 0; i < parsed_n; ++i) {
            void* song = parsed_vec.begin[i];
            if (!song) continue;
            std::string sid;
            if (!CatalogTreeAdapter::read_host_string(bindings::SongView(song, b).id_ptr(), &sid)) continue;
            bool fav = false;
            if (void* fav_node = CatalogTreeAdapter::rbtree_find_string(fav_tree, sid)) {
                fav = (CatalogTreeAdapter::rbtree_node_ptr_value(fav_node) == song);
            }
            out_by_id[sid] = {song, fav};
        }
        return out_by_id.size() == chunk.size();
    };

    /* 1. Try one batched TempCatalogue parse first (O(1) TempCatalogue); fall back per-song if count mismatches */
    {
        std::vector<const ReadySpec*> all_ptrs;
        all_ptrs.reserve(ready.size());
        for (const auto& item : ready) all_ptrs.push_back(&item);

        std::unique_ptr<TempCatalogue> batch_temp;
        std::map<std::string, std::pair<void*, bool>> parsed_map;
        bool batch_ok = run_native_parse(all_ptrs, batch_temp, parsed_map);
        if (batch_ok) {
            for (const auto& item : ready) {
                auto it = parsed_map.find(item.spec.song_id);
                if (it == parsed_map.end() || !it->second.first ||
                    bindings::SongView(it->second.first, b).pack().raw() != item.pack_ptr) {
                    batch_ok = false;
                    break;
                }
            }
        }

        if (batch_ok) {
            batch_catalogues.push_back(std::move(batch_temp));
            for (auto& item : ready) {
                auto it = parsed_map.find(item.spec.song_id);
                parsed_items.push_back(ParsedItem{std::move(item.spec), item.pack_ptr,
                                                  it->second.first, it->second.second});
            }
        } else {
            /* Per-song fallback isolates any single malformed entry without failing the whole batch */
            for (auto& item : ready) {
                std::unique_ptr<TempCatalogue> single_temp;
                std::map<std::string, std::pair<void*, bool>> single_map;
                std::vector<const ReadySpec*> one{&item};
                if (!run_native_parse(one, single_temp, single_map)) {
                    result.failed.emplace_back(item.spec.song_id,
                                               "Native song parser did not produce a valid Song object");
                    continue;
                }
                auto it = single_map.find(item.spec.song_id);
                if (it == single_map.end() || !it->second.first ||
                    bindings::SongView(it->second.first, b).pack().raw() != item.pack_ptr) {
                    result.failed.emplace_back(item.spec.song_id,
                                               "Parsed Song id/pack mismatch with registration spec");
                    continue;
                }
                batch_catalogues.push_back(std::move(single_temp));
                parsed_items.push_back(ParsedItem{std::move(item.spec), item.pack_ptr,
                                                  it->second.first, it->second.second});
            }
        }
    }
    if (parsed_items.empty()) return result;

    /* 2 & 3. Populate UnlockCondition objects and custom background keys on every parsed Song* */
    for (auto& item : parsed_items) {
        const bindings::SongView sview(item.native_song, b);
        const auto& spec = item.spec;
        const int32_t song_idx = sview.idx();
        const uint32_t decl_mask = effective_declared_mask(spec);
        for (uint32_t rc = 0; rc < 5; ++rc) {
            if ((decl_mask & (1u << rc)) == 0) continue;
            const auto diff = sview.difficulty_at(rc);
            if (!sview.has_difficulty(rc) || !diff) continue;
            if (!diff.unlock_ptr()) {
                void* unlock = host_operator_new_ ? host_operator_new_(lc.unlock_object_size)
                                                  : ::operator new(lc.unlock_object_size);
                std::memset(unlock, 0, lc.unlock_object_size);
                ScopedGameString unlock_key(spec.song_id + "|" + std::to_string(rc));
                ScopedGameString unlock_song_id(spec.song_id);
                HostPointerVector empty_vec{};
                reinterpret_cast<void (*)(void*, uint32_t, const void*, const void*, int32_t, const void*)>(
                    native_helpers_.unlock_ctor)(
                    unlock, static_cast<uint32_t>(song_idx), &unlock_key.value, &unlock_song_id.value,
                    static_cast<int32_t>(rc), &empty_vec);
                diff.set_unlock_ptr(unlock);
            }
        }

        if (!spec.background_filename.empty() || !spec.background_files.empty()) {
            auto set_bg_field = [&](bindings::GameStdString* gs, const std::string& key) {
                GameStdStringBridge::destroy(gs);
                GameStdStringBridge::init_from_view(gs, key);
            };
            if (!spec.background_filename.empty()) {
                const std::string key = "custombg_" + spec.song_id + "_" + spec.revision;
                set_bg_field(sview.bg_ptr(), key);
                std::string inv;
                if (CatalogTreeAdapter::read_host_string(sview.bg_inverse_ptr(), &inv) &&
                    inv.starts_with("custombg_" + spec.song_id)) {
                    set_bg_field(sview.bg_inverse_ptr(), key);
                }
            }
            for (uint32_t rc = 0; rc < 5; ++rc) {
                if (const auto diff = sview.difficulty_at(rc)) {
                    std::string dkey;
                    if (spec.background_files.count(static_cast<int32_t>(rc)) != 0) {
                        dkey = "custombg_" + spec.song_id + "_" + spec.revision + "_d" + std::to_string(rc);
                    } else if (!spec.background_filename.empty()) {
                        dkey = "custombg_" + spec.song_id + "_" + spec.revision;
                    }
                    if (!dkey.empty()) {
                        set_bg_field(diff.bg_ptr(), dkey);
                        std::string dinv;
                        if (CatalogTreeAdapter::read_host_string(diff.bg_inverse_ptr(), &dinv) &&
                            dinv.starts_with("custombg_" + spec.song_id)) {
                            set_bg_field(diff.bg_inverse_ptr(), dkey);
                        }
                    }
                }
            }
        }
    }

    /* Register score isolation protection in ONE batch write before committing to live SongDatabase */
    std::vector<ParsedItem> protected_items;
    protected_items.reserve(parsed_items.size());
    if (online_isolator_) {
        std::vector<std::pair<std::string, bool>> batch_prot;
        batch_prot.reserve(parsed_items.size());
        for (const auto& item : parsed_items) {
            batch_prot.emplace_back(item.spec.song_id, item.spec.keep_local_scores);
        }
        const auto prot_ok = online_isolator_->register_protected_songs_batch(batch_prot);
        for (size_t i = 0; i < parsed_items.size(); ++i) {
            if (!prot_ok[i]) {
                result.failed.emplace_back(parsed_items[i].spec.song_id, "Cannot protect custom song scores");
                continue;
            }
            protected_items.push_back(std::move(parsed_items[i]));
        }
    } else {
        protected_items = std::move(parsed_items);
    }
    if (protected_items.empty()) return result;

    /* 4. Build ONE replacement Indices (order + songs_by_id + songs_by_idx) for the entire batch */
    std::vector<void*> all_songs(songs_order.begin, songs_order.end);
    all_songs.reserve(all_songs.size() + protected_items.size());
    for (const auto& item : protected_items) {
        all_songs.push_back(item.native_song);
    }
    if (all_songs.size() > kMaxLiveSongs) {
        for (const auto& item : protected_items) {
            result.failed.emplace_back(item.spec.song_id, "SongDatabase capacity exceeded");
        }
        return result;
    }

    const uint64_t approx_bytes = static_cast<uint64_t>(all_songs.size()) * (64 + 48 + 8 + 128) + sizeof(RetiredIndices);
    {
        std::lock_guard lock(data_mutex_);
        if (approx_bytes > kIndexMemoryBudget || retired_index_bytes_ > kIndexMemoryBudget - approx_bytes) {
            for (const auto& item : protected_items) {
                result.failed.emplace_back(item.spec.song_id, "Retired index memory budget exhausted; restart required");
            }
            return result;
        }
    }

    auto fresh = std::unique_ptr<LiveCatalogService::RetiredIndices, LiveCatalogService::RetiredIndicesDeleter>(new RetiredIndices());
    fresh->approx_bytes = approx_bytes;
    std::string build_err;
    if (!CatalogTreeAdapter::build_song_indices(
            all_songs,
            b,
            host_operator_new_,
            reinterpret_cast<CatalogTreeAdapter::PairInsertFn>(native_helpers_.song_id_insert),
            reinterpret_cast<CatalogTreeAdapter::RbTreeBalanceFn>(native_helpers_.rb_tree_balance),
            /*reject_corrupt_or_duplicate=*/true,
            fresh->indices,
            &build_err)) {
        for (const auto& item : protected_items) {
            result.failed.emplace_back(item.spec.song_id, build_err);
        }
        return result;
    }

    /* 5. Commit retained records + ONE atomic index swap retiring old buffers */
    {
        std::lock_guard lock(data_mutex_);
        for (auto& temp : batch_catalogues) {
            retained_catalogues_.push_back(std::move(temp));
        }
        for (const auto& item : protected_items) {
            auto retained_song = std::make_shared<RetainedSong>();
            retained_song->spec = item.spec;
            retained_song->native_song = item.native_song;
            retained_song->native_catalogue = list;
            retained_song->active = true;
            retained_song->was_favorite = item.was_favorite;
            retained_songs_by_ptr_[item.native_song] = retained_song;
            const bindings::SongView sview(item.native_song, b);
            for (uint32_t rc = 0; rc < 5; ++rc) {
                if (void* diff = sview.difficulty_at(rc).raw()) {
                    retained_diff_ptrs_.insert(diff);
                }
            }
            active_songs_[item.spec.song_id] = retained_song;
            result.succeeded_ids.push_back(item.spec.song_id);
        }
        refresh_custom_entry_flags_locked();

        auto old = std::unique_ptr<LiveCatalogService::RetiredIndices, LiveCatalogService::RetiredIndicesDeleter>(new RetiredIndices());
        old->approx_bytes = fresh->approx_bytes;
        CatalogTreeAdapter::swap_song_indices(list, b, fresh->indices, old->indices);

        retired_index_bytes_ += old->approx_bytes;
        retired_indices_.push_back(std::move(old));
        ++index_swaps_;
        ++revision_;
        result.index_swaps = 1;
    }

    uint64_t committed_rev = catalog_revision();
    std::vector<std::string> affected_packs;
    for (const auto& item : protected_items) {
        mount_song_vfs(item.spec);
        if (catalog_) {
            catalog_->upsert_live_record(CatalogRecordKind::Song, item.spec.song_id,
                                         item.spec.song_json, item.spec.owner_mod_id);
        }
        if (parser_ext_ && !live_catalog_detail::ScopedLiveParserFlags::tls_skip_notify()) {
            (void)parser_ext_->notify_object_published(
                "song", item.spec.song_id, item.spec.song_json, committed_rev, item.spec.owner_mod_id);
        }
        if (std::find(affected_packs.begin(), affected_packs.end(), item.spec.pack_id) == affected_packs.end()) {
            affected_packs.push_back(item.spec.pack_id);
        }
        if (item.was_favorite) {
            ScopedGameString sid_gs(item.spec.song_id);
            reinterpret_cast<void (*)(void*, const void*)>(
                native_helpers_.favorite_add)(list, &sid_gs.value);
        }
    }

    notify_catalog_changed(CatalogInvalidation{
        .revision = committed_rev,
        .song_ids = result.succeeded_ids,
        .pack_ids = std::move(affected_packs),
        .metadata = true,
        .covers = false,
        .assets = true,
        .song_select = true,
    });
    (void)refresh_song_list_gl();
    {
        std::ostringstream oss;
        if (protected_items.size() == 1) {
            const auto& one = protected_items.front();
            oss << "Hot-registered live Song '" << one.spec.song_id << "' into pack '" << one.spec.pack_id
                << "' (song=" << one.native_song << " pack=" << one.pack_ptr << " rc=" << one.spec.rating_class
                << " total_songs=" << all_songs.size() << ")";
        } else {
            oss << "Hot-registered batch of " << protected_items.size()
                << " live Songs in 1 index swap (total_songs=" << all_songs.size() << ")";
        }
        log(ARK_LOG_INFO, oss.str());
    }
    return result;
}

bool LiveCatalogService::hot_update_song_gl(const LiveSongUpdateSpec& patch, std::string* out_error) {
    if (patch.song_id.empty() || !is_valid_custom_song_id(patch.song_id)) {
        if (out_error) *out_error = "Invalid song_id";
        return false;
    }
    if (is_official_song_id(patch.song_id)) {
        if (out_error) *out_error = "Refused: cannot update an official song";
        return false;
    }

    std::shared_ptr<RetainedSong> old_rec;
    LiveSongSpec updated;
    std::string old_pack_id;
    bool pack_changed = false;
    {
        std::lock_guard lock(data_mutex_);
        auto sit = active_songs_.find(patch.song_id);
        if (sit == active_songs_.end() || !sit->second) {
            if (out_error) *out_error = "Song '" + patch.song_id + "' is not hot-registered";
            return false;
        }
        old_rec = sit->second;
        if (!patch.owner_mod_id.empty() && !old_rec->spec.owner_mod_id.empty() &&
            old_rec->spec.owner_mod_id != patch.owner_mod_id) {
            if (out_error) *out_error = "Refused: song '" + patch.song_id + "' is owned by another mod";
            return false;
        }
        updated = old_rec->spec;
        old_pack_id = old_rec->spec.pack_id;
        if (patch.pack_id && *patch.pack_id != updated.pack_id) {
            pack_changed = true;
            if (patch.pack_id->empty() || is_reserved_official_pack_id(*patch.pack_id)) {
                if (out_error) *out_error = "Refused: target pack must be a non-official custom pack";
                return false;
            }
            if (registered_packs_.find(*patch.pack_id) == registered_packs_.end()) {
                if (out_error) *out_error = "Target custom pack '" + *patch.pack_id + "' is not hot-registered";
                return false;
            }
            updated.pack_id = *patch.pack_id;
        }
    }

    if (patch.directory) updated.directory = *patch.directory;
    if (patch.aff_filename) updated.aff_filename = *patch.aff_filename;
    if (patch.jacket_filename) updated.jacket_filename = *patch.jacket_filename;
    if (patch.small_jacket_filename) updated.small_jacket_filename = *patch.small_jacket_filename;
    if (patch.audio_filename) updated.audio_filename = *patch.audio_filename;
    if (patch.preview_audio_filename) updated.preview_audio_filename = *patch.preview_audio_filename;
    if (patch.background_filename) updated.background_filename = *patch.background_filename;
    if (patch.aff_files) updated.aff_files = *patch.aff_files;
    if (patch.jacket_files) updated.jacket_files = *patch.jacket_files;
    if (patch.small_jacket_files) updated.small_jacket_files = *patch.small_jacket_files;
    if (patch.audio_files) updated.audio_files = *patch.audio_files;
    if (patch.background_files) updated.background_files = *patch.background_files;
    if (patch.revision) updated.revision = *patch.revision;
    if (patch.rating_class) updated.rating_class = *patch.rating_class;
    if (patch.declared_class_mask) updated.declared_class_mask = *patch.declared_class_mask;
    if (patch.keep_local_scores) updated.keep_local_scores = *patch.keep_local_scores;

    if (updated.rating_class < 0 || updated.rating_class > 4) {
        if (out_error) *out_error = "rating_class must be 0..4";
        return false;
    }

    if (patch.song_json && !patch.song_json->empty()) {
        std::string working_json = *patch.song_json;
        if (!run_parser_ext_json("song", "live_update", updated.song_id, updated.owner_mod_id,
                                 working_json, out_error)) {
            return false;
        }
        auto normalized = normalize_live_song_json(working_json, updated.song_id, updated.pack_id, out_error);
        if (!normalized) return false;
        updated.song_json = std::move(*normalized);
    } else if (pack_changed) {
        auto rewritten = rewrite_live_song_pack_json(updated.song_json, updated.song_id, updated.pack_id, out_error);
        if (!rewritten) return false;
        updated.song_json = std::move(*rewritten);
    }

    const bool assets_changed =
        updated.directory != old_rec->spec.directory ||
        updated.aff_filename != old_rec->spec.aff_filename ||
        updated.jacket_filename != old_rec->spec.jacket_filename ||
        updated.small_jacket_filename != old_rec->spec.small_jacket_filename ||
        updated.audio_filename != old_rec->spec.audio_filename ||
        updated.preview_audio_filename != old_rec->spec.preview_audio_filename ||
        updated.background_filename != old_rec->spec.background_filename ||
        updated.aff_files != old_rec->spec.aff_files ||
        updated.jacket_files != old_rec->spec.jacket_files ||
        updated.small_jacket_files != old_rec->spec.small_jacket_files ||
        updated.audio_files != old_rec->spec.audio_files ||
        updated.background_files != old_rec->spec.background_files ||
        updated.revision != old_rec->spec.revision;
    const bool covers_changed =
        updated.jacket_filename != old_rec->spec.jacket_filename ||
        updated.small_jacket_filename != old_rec->spec.small_jacket_filename ||
        updated.jacket_files != old_rec->spec.jacket_files ||
        updated.small_jacket_files != old_rec->spec.small_jacket_files ||
        updated.background_filename != old_rec->spec.background_filename ||
        updated.background_files != old_rec->spec.background_files;

    auto finish_commit_side_effects = [&](uint64_t committed_rev) {
        if (assets_changed) {
            unmount_song_vfs(updated.song_id);
            mount_song_vfs(updated);
        }
        if (catalog_) {
            catalog_->upsert_live_record(CatalogRecordKind::Song, updated.song_id,
                                         updated.song_json, updated.owner_mod_id);
        }
        if (parser_ext_ && !live_catalog_detail::ScopedLiveParserFlags::tls_skip_notify()) {
            (void)parser_ext_->notify_object_published(
                "song", updated.song_id, updated.song_json, committed_rev, updated.owner_mod_id);
        }
        std::vector<std::string> packs{updated.pack_id};
        if (pack_changed && !old_pack_id.empty()) packs.push_back(old_pack_id);
        if (covers_changed) notify_pack_cover_changed();
        notify_catalog_changed(CatalogInvalidation{
            .revision = committed_rev,
            .song_ids = {updated.song_id},
            .pack_ids = std::move(packs),
            .metadata = true,
            .covers = covers_changed,
            .assets = assets_changed,
            .song_select = true,
        });
    };

    void* list = current_native_catalogue();
    if (!hooks_installed_ || !file_utils_hooked_ || !list || !old_rec->native_song) {
        if (online_isolator_ && updated.keep_local_scores != old_rec->spec.keep_local_scores) {
            const auto prot = online_isolator_->register_protected_songs_batch(
                {{updated.song_id, updated.keep_local_scores}});
            if (prot.empty() || !prot[0]) {
                if (out_error) *out_error = "Cannot protect custom song scores";
                return false;
            }
        }
        uint64_t committed_rev = 0;
        {
            std::lock_guard lock(data_mutex_);
            auto sit = active_songs_.find(updated.song_id);
            if (sit == active_songs_.end() || sit->second != old_rec) {
                if (out_error) *out_error = "Song changed concurrently before update commit";
                return false;
            }
            old_rec->active = false;
            auto replacement = std::make_shared<RetainedSong>();
            replacement->spec = updated;
            replacement->active = true;
            replacement->was_favorite = old_rec->was_favorite;
            active_songs_[updated.song_id] = replacement;
            ++index_swaps_;
            committed_rev = ++revision_;
        }
        finish_commit_side_effects(committed_rev);
        return true;
    }

    if (old_rec->native_catalogue != list) {
        if (out_error) *out_error = "Native SongDatabase was rebuilt; retry update";
        return false;
    }

    const auto& b = bindings_.get();
    const auto& lc = b.live_catalog;
    auto& songs_order = CatalogTreeAdapter::songs_order(list, b);

    size_t current_count = 0;
    if (!CatalogTreeAdapter::safe_vector_size(songs_order, kMaxLiveSongs, &current_count) || current_count == 0) {
        if (out_error) *out_error = "Native SongDatabase is not loaded yet";
        return false;
    }

    size_t replace_idx = current_count;
    for (size_t i = 0; i < current_count; ++i) {
        if (songs_order.begin[i] == old_rec->native_song) {
            replace_idx = i;
            break;
        }
    }
    if (replace_idx == current_count) {
        if (out_error) *out_error = "Song pointer not present in live songs_order";
        return false;
    }

    std::string pack_err;
    void* pack_ptr = ensure_registered_pack_in_native_gl(updated.pack_id, list, &pack_err);
    if (!pack_ptr) {
        if (out_error) {
            *out_error = !pack_err.empty()
                ? pack_err
                : ("Target pack '" + updated.pack_id + "' is not registered in live PackList");
        }
        return false;
    }

    auto temp = std::make_unique<TempCatalogue>();
    reinterpret_cast<void (*)(void*)>(native_helpers_.catalogue_ctor)(temp->bytes);
    HostStringPtrPair pack_pair(updated.pack_id, pack_ptr);
    reinterpret_cast<void* (*)(void*, const void*, const void*)>(native_helpers_.pack_id_insert)(
        &CatalogTreeAdapter::packs_by_id(temp->bytes, b), &pack_pair, &pack_pair);
    const std::string doc = "{\"songs\":[" + updated.song_json + "]}";
    {
        ScopedListOverride override_doc(temp_songlist_override(), doc);
        reinterpret_cast<void (*)(void*)>(native_helpers_.song_parser)(temp->bytes);
    }

    const auto& parsed_vec = CatalogTreeAdapter::songs_order(temp->bytes, b);
    size_t parsed_n = 0;
    if (!CatalogTreeAdapter::safe_vector_size(parsed_vec, 16, &parsed_n) || parsed_n != 1 || !parsed_vec.begin[0]) {
        if (out_error) *out_error = "Native song parser did not produce a valid updated Song object";
        return false;
    }
    void* new_song = parsed_vec.begin[0];
    std::string parsed_id;
    if (!CatalogTreeAdapter::read_host_string(bindings::SongView(new_song, b).id_ptr(), &parsed_id) ||
        parsed_id != updated.song_id ||
        bindings::SongView(new_song, b).pack().raw() != pack_ptr) {
        if (out_error) *out_error = "Parsed updated Song id/pack mismatch with update spec";
        return false;
    }

    const bindings::SongView sview(new_song, b);
    const int32_t song_idx = sview.idx();
    const uint32_t decl_mask = effective_declared_mask(updated);
    for (uint32_t rc = 0; rc < 5; ++rc) {
        if ((decl_mask & (1u << rc)) == 0) continue;
        const auto diff = sview.difficulty_at(rc);
        if (!sview.has_difficulty(rc) || !diff) continue;
        if (!diff.unlock_ptr()) {
            void* unlock = host_operator_new_ ? host_operator_new_(lc.unlock_object_size)
                                              : ::operator new(lc.unlock_object_size);
            std::memset(unlock, 0, lc.unlock_object_size);
            ScopedGameString unlock_key(updated.song_id + "|" + std::to_string(rc));
            ScopedGameString unlock_song_id(updated.song_id);
            HostPointerVector empty_vec{};
            reinterpret_cast<void (*)(void*, uint32_t, const void*, const void*, int32_t, const void*)>(
                native_helpers_.unlock_ctor)(
                unlock, static_cast<uint32_t>(song_idx), &unlock_key.value, &unlock_song_id.value,
                static_cast<int32_t>(rc), &empty_vec);
            diff.set_unlock_ptr(unlock);
        }
    }

    if (!updated.background_filename.empty() || !updated.background_files.empty()) {
        auto set_bg_field = [&](bindings::GameStdString* gs, const std::string& key) {
            GameStdStringBridge::destroy(gs);
            GameStdStringBridge::init_from_view(gs, key);
        };
        if (!updated.background_filename.empty()) {
            const std::string key = "custombg_" + updated.song_id + "_" + updated.revision;
            set_bg_field(sview.bg_ptr(), key);
            std::string inv;
            if (CatalogTreeAdapter::read_host_string(sview.bg_inverse_ptr(), &inv) &&
                inv.starts_with("custombg_" + updated.song_id)) {
                set_bg_field(sview.bg_inverse_ptr(), key);
            }
        }
        for (uint32_t rc = 0; rc < 5; ++rc) {
            if (const auto diff = sview.difficulty_at(rc)) {
                std::string dkey;
                if (updated.background_files.count(static_cast<int32_t>(rc)) != 0) {
                    dkey = "custombg_" + updated.song_id + "_" + updated.revision + "_d" + std::to_string(rc);
                } else if (!updated.background_filename.empty()) {
                    dkey = "custombg_" + updated.song_id + "_" + updated.revision;
                }
                if (!dkey.empty()) {
                    set_bg_field(diff.bg_ptr(), dkey);
                    std::string dinv;
                    if (CatalogTreeAdapter::read_host_string(diff.bg_inverse_ptr(), &dinv) &&
                        dinv.starts_with("custombg_" + updated.song_id)) {
                        set_bg_field(diff.bg_inverse_ptr(), dkey);
                    }
                }
            }
        }
    }

    if (online_isolator_ && updated.keep_local_scores != old_rec->spec.keep_local_scores) {
        const auto prot = online_isolator_->register_protected_songs_batch(
            {{updated.song_id, updated.keep_local_scores}});
        if (prot.empty() || !prot[0]) {
            if (out_error) *out_error = "Cannot protect custom song scores";
            return false;
        }
    }

    std::vector<void*> all_songs(songs_order.begin, songs_order.end);
    all_songs[replace_idx] = new_song;
    const uint64_t approx_bytes = static_cast<uint64_t>(all_songs.size()) * (64 + 48 + 8 + 128) + sizeof(RetiredIndices);
    {
        std::lock_guard lock(data_mutex_);
        if (approx_bytes > kIndexMemoryBudget || retired_index_bytes_ > kIndexMemoryBudget - approx_bytes) {
            if (out_error) *out_error = "Retired index memory budget exhausted; restart required";
            return false;
        }
    }

    auto fresh = std::unique_ptr<LiveCatalogService::RetiredIndices, LiveCatalogService::RetiredIndicesDeleter>(
        new RetiredIndices());
    fresh->approx_bytes = approx_bytes;
    std::string build_err;
    if (!CatalogTreeAdapter::build_song_indices(
            all_songs,
            b,
            host_operator_new_,
            reinterpret_cast<CatalogTreeAdapter::PairInsertFn>(native_helpers_.song_id_insert),
            reinterpret_cast<CatalogTreeAdapter::RbTreeBalanceFn>(native_helpers_.rb_tree_balance),
            /*reject_corrupt_or_duplicate=*/true,
            fresh->indices,
            &build_err)) {
        if (out_error) *out_error = build_err;
        return false;
    }

    uint64_t committed_rev = 0;
    {
        std::lock_guard lock(data_mutex_);
        auto sit = active_songs_.find(updated.song_id);
        if (sit == active_songs_.end() || sit->second != old_rec || current_native_catalogue() != list) {
            if (out_error) *out_error = "Live catalogue changed before song update commit";
            return false;
        }
        // Keep old_rec retained in retained_songs_by_ptr_ so any active scene/gameplay pointer never dangles.
        old_rec->active = false;
        retained_catalogues_.push_back(std::move(temp));
        auto new_rec = std::make_shared<RetainedSong>();
        new_rec->spec = updated;
        new_rec->native_song = new_song;
        new_rec->native_catalogue = list;
        new_rec->active = true;
        new_rec->was_favorite = old_rec->was_favorite;
        retained_songs_by_ptr_[new_song] = new_rec;
        for (uint32_t rc = 0; rc < 5; ++rc) {
            if (void* diff = sview.difficulty_at(rc).raw()) {
                retained_diff_ptrs_.insert(diff);
            }
        }
        active_songs_[updated.song_id] = new_rec;
        refresh_custom_entry_flags_locked();

        auto old = std::unique_ptr<LiveCatalogService::RetiredIndices, LiveCatalogService::RetiredIndicesDeleter>(
            new RetiredIndices());
        old->approx_bytes = fresh->approx_bytes;
        CatalogTreeAdapter::swap_song_indices(list, b, fresh->indices, old->indices);
        retired_index_bytes_ += old->approx_bytes;
        retired_indices_.push_back(std::move(old));
        ++index_swaps_;
        committed_rev = ++revision_;
    }

    finish_commit_side_effects(committed_rev);
    (void)refresh_song_list_gl();
    log(ARK_LOG_INFO, "Hot-updated live Song '" + updated.song_id + "' in place (rev=" +
                          std::to_string(committed_rev) + ")");
    return true;
}

bool LiveCatalogService::hot_unregister_song(std::string_view song_id, std::string* out_error) {
    const std::string id_copy(song_id);
    return run_on_gl_thread([this, id_copy](std::string* err) {
        return hot_unregister_song_gl(id_copy, err);
    }, out_error);
}

BatchCatalogResult LiveCatalogService::hot_unregister_songs(const std::vector<std::string>& song_ids) {
    BatchCatalogResult out;
    if (song_ids.empty()) return out;
    std::string gl_err;
    const bool ran = run_on_gl_thread([this, &song_ids, &out](std::string*) {
        out = hot_unregister_songs_gl(song_ids);
        return true;
    }, &gl_err);
    if (!ran) {
        for (const auto& id : song_ids) {
            out.failed.emplace_back(id, gl_err.empty() ? "GL thread dispatch failed" : gl_err);
        }
    }
    return out;
}

bool LiveCatalogService::hot_unregister_song_gl(std::string_view song_id, std::string* out_error) {
    const auto res = hot_unregister_songs_gl(std::vector<std::string>{std::string(song_id)});
    if (!res.succeeded_ids.empty()) return true;
    if (out_error) {
        *out_error = !res.failed.empty() ? res.failed.front().second : "Failed to hot-unregister song";
    }
    return false;
}

BatchCatalogResult LiveCatalogService::hot_unregister_songs_gl(const std::vector<std::string>& song_ids) {
    BatchCatalogResult result;
    if (song_ids.empty()) return result;

    std::vector<std::pair<std::string, std::shared_ptr<RetainedSong>>> targets;
    std::set<std::string> seen;
    {
        std::lock_guard lock(data_mutex_);
        for (const auto& id : song_ids) {
            if (!seen.insert(id).second) continue;
            auto it = active_songs_.find(id);
            if (it == active_songs_.end() || !it->second) {
                result.failed.emplace_back(id, "Song '" + id + "' is not hot-registered");
                continue;
            }
            targets.emplace_back(id, it->second);
        }
    }
    if (targets.empty()) return result;

    void* list = current_native_catalogue();
    std::vector<std::pair<std::string, std::shared_ptr<RetainedSong>>> native_targets;
    std::vector<std::string> unmounted_host_ids;
    std::vector<std::string> unmounted_host_packs;
    uint64_t host_rev = 0;
    {
        std::lock_guard lock(data_mutex_);
        bool host_unregistered = false;
        for (auto& [id, rec] : targets) {
            if (!hooks_installed_ || !list || !rec->native_song) {
                rec->active = false;
                active_songs_.erase(id);
                unmounted_host_ids.push_back(id);
                if (std::find(unmounted_host_packs.begin(), unmounted_host_packs.end(), rec->spec.pack_id) ==
                    unmounted_host_packs.end()) {
                    unmounted_host_packs.push_back(rec->spec.pack_id);
                }
                result.succeeded_ids.push_back(id);
                host_unregistered = true;
            } else {
                native_targets.emplace_back(id, rec);
            }
        }
        if (host_unregistered && native_targets.empty()) {
            ++index_swaps_;
            host_rev = ++revision_;
            result.index_swaps = 1;
        }
    }
    for (const auto& id : unmounted_host_ids) {
        unmount_song_vfs(id);
        if (catalog_) catalog_->remove_live_record(CatalogRecordKind::Song, id);
        if (parser_ext_) parser_ext_->invalidate_objects("song", id);
    }
    if (!unmounted_host_ids.empty() && native_targets.empty()) {
        notify_catalog_changed(CatalogInvalidation{
            .revision = host_rev,
            .song_ids = unmounted_host_ids,
            .pack_ids = std::move(unmounted_host_packs),
            .metadata = true,
            .covers = false,
            .assets = true,
            .song_select = true,
        });
    }
    if (native_targets.empty()) return result;

    std::set<void*> remove_ptrs;
    std::vector<std::pair<std::string, std::shared_ptr<RetainedSong>>> valid_native;
    for (auto& [id, rec] : native_targets) {
        if (rec->native_catalogue != list) {
            result.failed.emplace_back(id, "Native SongDatabase was rebuilt; retry unregister");
            continue;
        }
        remove_ptrs.insert(rec->native_song);
        valid_native.emplace_back(id, rec);
    }
    if (valid_native.empty()) return result;

    const auto& b = bindings_.get();
    auto& songs_order = CatalogTreeAdapter::songs_order(list, b);
    size_t n = 0;
    if (!CatalogTreeAdapter::safe_vector_size(songs_order, kMaxLiveSongs, &n)) {
        for (const auto& [id, _] : valid_native) {
            result.failed.emplace_back(id, "Native songs_order layout mismatch");
        }
        return result;
    }

    std::vector<void*> remaining;
    remaining.reserve(n);
    std::set<void*> actually_removed;
    for (size_t i = 0; i < n; ++i) {
        void* s = songs_order.begin[i];
        if (remove_ptrs.count(s)) {
            actually_removed.insert(s);
            continue;
        }
        remaining.push_back(s);
    }
    if (actually_removed.empty()) {
        for (const auto& [id, _] : valid_native) {
            result.failed.emplace_back(id, "Song pointer not present in live songs_order");
        }
        return result;
    }

    auto fresh = std::unique_ptr<LiveCatalogService::RetiredIndices, LiveCatalogService::RetiredIndicesDeleter>(new RetiredIndices());
    fresh->approx_bytes = static_cast<uint64_t>(remaining.size()) * (64 + 48 + 8 + 128) + sizeof(RetiredIndices);
    (void)CatalogTreeAdapter::build_song_indices(
        remaining,
        b,
        host_operator_new_,
        reinterpret_cast<CatalogTreeAdapter::PairInsertFn>(native_helpers_.song_id_insert),
        reinterpret_cast<CatalogTreeAdapter::RbTreeBalanceFn>(native_helpers_.rb_tree_balance),
        /*reject_corrupt_or_duplicate=*/false,
        fresh->indices);

    for (const auto& [id, rec] : valid_native) {
        if (!actually_removed.count(rec->native_song)) continue;
        if (CatalogTreeAdapter::rbtree_find_string(CatalogTreeAdapter::favorites_by_id(list, b), id)) {
            ScopedGameString sid_gs(id);
            reinterpret_cast<void (*)(void*, const void*)>(
                native_helpers_.favorite_remove)(list, &sid_gs.value);
        }
    }

    std::vector<std::string> unmounted_native_ids;
    std::vector<std::string> unmounted_native_packs;
    uint64_t native_rev = 0;
    {
        std::lock_guard lock(data_mutex_);
        auto old = std::unique_ptr<LiveCatalogService::RetiredIndices, LiveCatalogService::RetiredIndicesDeleter>(new RetiredIndices());
        old->approx_bytes = fresh->approx_bytes;
        CatalogTreeAdapter::swap_song_indices(list, b, fresh->indices, old->indices);

        retired_index_bytes_ += old->approx_bytes;
        retired_indices_.push_back(std::move(old));
        ++index_swaps_;
        native_rev = ++revision_;
        result.index_swaps = 1;

        for (const auto& [id, rec] : valid_native) {
            if (!actually_removed.count(rec->native_song)) {
                result.failed.emplace_back(id, "Song pointer not present in live songs_order");
                continue;
            }
            rec->active = false;
            active_songs_.erase(id);
            unmounted_native_ids.push_back(id);
            if (std::find(unmounted_native_packs.begin(), unmounted_native_packs.end(), rec->spec.pack_id) ==
                unmounted_native_packs.end()) {
                unmounted_native_packs.push_back(rec->spec.pack_id);
            }
            result.succeeded_ids.push_back(id);
        }
    }
    for (const auto& id : unmounted_native_ids) {
        unmount_song_vfs(id);
        if (catalog_) catalog_->remove_live_record(CatalogRecordKind::Song, id);
        if (parser_ext_) parser_ext_->invalidate_objects("song", id);
    }
    if (!unmounted_native_ids.empty()) {
        notify_catalog_changed(CatalogInvalidation{
            .revision = native_rev,
            .song_ids = unmounted_native_ids,
            .pack_ids = std::move(unmounted_native_packs),
            .metadata = true,
            .covers = false,
            .assets = true,
            .song_select = true,
        });
    }

    (void)refresh_song_list_gl();
    if (result.succeeded_ids.size() == 1) {
        log(ARK_LOG_INFO, "Hot-unregistered live Song '" + result.succeeded_ids.front() + "'");
    } else if (!result.succeeded_ids.empty()) {
        log(ARK_LOG_INFO, "Hot-unregistered batch of " + std::to_string(result.succeeded_ids.size()) +
                              " live Songs in 1 index swap");
    }
    return result;
}

} // namespace ark::runtime
