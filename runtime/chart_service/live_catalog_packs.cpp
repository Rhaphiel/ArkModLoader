#include "chart_service/live_catalog_internal.hpp"

#include <algorithm>
#include <unordered_map>
#include <unordered_set>

#include "chart_service/catalog_port.hpp"
#include "chart_service/live_catalog_json.hpp"
#include "sandbox_service/isolation_port.hpp"

namespace ark::runtime {

using bindings::CatalogTreeAdapter;
using bindings::HostPointerVector;
using bindings::HostRbTree;
using bindings::HostStringPtrPair;
using live_catalog_detail::kMaxSessionSongs;
using live_catalog_detail::ScopedListOverride;

void LiveCatalogService::notify_pack_cover_changed() const {
    std::function<void()> cb;
    {
        std::lock_guard lock(listeners_mutex_);
        cb = invalidate_pack_cover_cache_;
    }
    if (cb) cb();
}

void LiveCatalogService::notify_catalog_changed(const CatalogInvalidation& inv) const {
    std::function<void(const CatalogInvalidation&)> cb;
    {
        std::lock_guard lock(listeners_mutex_);
        cb = catalog_invalidator_;
    }
    if (cb) cb(inv);
}

namespace {

constexpr size_t kMaxSessionPacks = 128;

bool valid_pack_position(const LivePackSpec& spec, std::string* out_error) {
    if (spec.pack_id != spec.after_pack_id && spec.pack_id != spec.before_pack_id) return true;
    if (out_error) *out_error = "Cannot position a pack relative to itself";
    return false;
}

struct PackSlot {
    size_t count = 0;
    size_t index = 0;
    void* node = nullptr;
    void* pack = nullptr;
};

// An absent pack is valid for registration. An inconsistent pair of indices
// must never be repaired by appending a second entry.
std::optional<PackSlot> find_pack_slot(const HostPointerVector& order, const HostRbTree& by_id,
                                       const bindings::ResolvedBindings& bindings,
                                       const std::string& id, std::string* out_error) {
    PackSlot slot;
    if (!CatalogTreeAdapter::safe_vector_size(order, 4096, &slot.count)) {
        if (out_error) *out_error = "Native packs_order layout mismatch";
        return std::nullopt;
    }
    bool corrupt = false;
    slot.node = CatalogTreeAdapter::rbtree_find_string(by_id, id, &corrupt);
    if (corrupt) {
        if (out_error) *out_error = "Native packs_by_id tree corrupt";
        return std::nullopt;
    }
    slot.pack = CatalogTreeAdapter::rbtree_node_ptr_value(slot.node);
    for (; slot.index < slot.count; ++slot.index) {
        const auto current = bindings::PackView(order.begin[slot.index], bindings).id_view();
        if (current && *current == id) break;
    }
    if (!slot.node && slot.index == slot.count) return slot;
    if (slot.pack && slot.index < slot.count && order.begin[slot.index] == slot.pack) return slot;
    if (out_error) *out_error = "Native pack order and index disagree";
    return std::nullopt;
}

} // namespace

bool LiveCatalogService::hot_register_pack(const LivePackSpec& spec, std::string* out_error) {
    return run_on_gl_thread([this, spec](std::string* err) {
        return hot_register_pack_gl(spec, err);
    }, out_error);
}

std::unique_ptr<LiveCatalogService::TempCatalogue> LiveCatalogService::parse_native_pack(
        const LivePackSpec& spec, void*& pack, std::string* out_error) {
    {
        std::lock_guard lock(data_mutex_);
        if (retained_catalogues_.size() >= kMaxSessionSongs * 2 + kMaxSessionPacks) {
            if (out_error) *out_error = "Session retained native catalogue budget reached";
            return nullptr;
        }
    }
    auto temp = std::make_unique<TempCatalogue>();
    reinterpret_cast<void (*)(void*)>(native_helpers_.catalogue_ctor)(temp->bytes);
    // normalize_live_pack_json always returns exactly one object.
    const std::string doc = "{\"packs\":[" + spec.pack_json + "]}";
    {
        ScopedListOverride override_doc(temp_packlist_override(), doc);
        reinterpret_cast<void (*)(void*)>(native_helpers_.pack_parser)(temp->bytes);
    }
    const auto& tree = CatalogTreeAdapter::packs_by_id(temp->bytes, bindings_.get());
    pack = CatalogTreeAdapter::rbtree_node_ptr_value(CatalogTreeAdapter::rbtree_find_string(tree, spec.pack_id));
    if (!pack) {
        if (out_error) *out_error = "Native pack parser did not produce pack '" + spec.pack_id + "'";
        return nullptr;
    }
    return temp;
}

bool LiveCatalogService::hot_register_pack_gl(const LivePackSpec& spec, std::string* out_error) {
    if (spec.pack_id.empty() || !is_valid_custom_song_id(spec.pack_id)) {
        if (out_error) *out_error = "Invalid pack_id";
        return false;
    }
    if (!valid_pack_position(spec, out_error)) return false;
    if (spec.pack_json.empty()) {
        if (out_error) *out_error = "pack_json is required";
        return false;
    }

    std::string working_json = spec.pack_json;
    if (!run_parser_ext_json("pack", "live_register", spec.pack_id, spec.owner_mod_id,
                             working_json, out_error)) {
        return false;
    }
    auto normalized_pack = normalize_live_pack_json(working_json, spec.pack_id, out_error);
    if (!normalized_pack) {
        return false;
    }
    LivePackSpec safe_spec = spec;
    safe_spec.pack_json = std::move(*normalized_pack);
    return commit_pack_gl(safe_spec, nullptr, out_error);
}

bool LiveCatalogService::hot_update_pack(const LivePackUpdateSpec& patch, std::string* out_error) {
    return run_on_gl_thread([this, patch](std::string* err) {
        return hot_update_pack_gl(patch, err);
    }, out_error);
}

bool LiveCatalogService::hot_update_pack_gl(const LivePackUpdateSpec& patch, std::string* out_error) {
    if (patch.pack_id.empty() || is_reserved_official_pack_id(patch.pack_id)) {
        if (out_error) *out_error = "Refused: cannot update official or reserved pack_id";
        return false;
    }
    LivePackSpec updated;
    {
        std::lock_guard lock(data_mutex_);
        auto pit = registered_packs_.find(patch.pack_id);
        if (pit == registered_packs_.end()) {
            if (out_error) *out_error = "Custom pack '" + patch.pack_id + "' is not hot-registered";
            return false;
        }
        if (!patch.owner_mod_id.empty() && !pit->second.owner_mod_id.empty() &&
            pit->second.owner_mod_id != patch.owner_mod_id) {
            if (out_error) *out_error = "Refused: pack '" + patch.pack_id + "' is owned by another mod";
            return false;
        }
        updated = pit->second;
    }

    if (!patch.pack_json.empty()) {
        std::string working_json = patch.pack_json;
        if (!run_parser_ext_json("pack", "live_update", patch.pack_id, updated.owner_mod_id,
                                 working_json, out_error)) {
            return false;
        }
        auto normalized = normalize_live_pack_json(working_json, patch.pack_id, out_error);
        if (!normalized) return false;
        updated.pack_json = std::move(*normalized);
    }
    if (!patch.cover_path.empty()) updated.cover_path = patch.cover_path;
    if (patch.custom_category) updated.custom_category = *patch.custom_category;
    // A new position supersedes both old anchors, including the opposite one.
    const bool reposition = !patch.after_pack_id.empty() || !patch.before_pack_id.empty();
    if (reposition) {
        updated.after_pack_id = patch.after_pack_id;
        updated.before_pack_id = patch.before_pack_id;
    }
    if (!valid_pack_position(updated, out_error)) return false;
    return commit_pack_gl(updated, &patch, out_error);
}

// Both full registrations and patches must replace a changed native object
// before publishing its JSON. A null patch denotes a full registration.
bool LiveCatalogService::commit_pack_gl(const LivePackSpec& spec, const LivePackUpdateSpec* patch,
                                        std::string* out_error) {
    const bool reserved = !patch && is_reserved_official_pack_id(spec.pack_id);
    const bool reposition = !patch || !patch->after_pack_id.empty() || !patch->before_pack_id.empty();
    void* list = current_native_catalogue();
    const auto& b = bindings_.get();
    {
        std::lock_guard lock(data_mutex_);
        if (detached_hidden_packs_.contains(spec.pack_id)) {
            if (out_error) *out_error = "Cannot modify a hidden pack; unhide it first";
            return false;
        }
    }
    std::optional<PackSlot> slot;
    if (hooks_installed_ && file_utils_hooked_ && list) {
        slot = find_pack_slot(CatalogTreeAdapter::packs_order(list, b),
                              CatalogTreeAdapter::packs_by_id(list, b), b, spec.pack_id, out_error);
        if (!slot) return false;
        // Wait until native PackList has populated at least one official pack before injecting
        // into native memory; otherwise Arcaea's initial PackList parse can overwrite our entry.
        if (slot->count == 0) {
            slot.reset();
        }
    }

    bool replace = false;
    bool cover_changed = false;
    std::optional<std::string> previous_owner;
    {
        std::lock_guard lock(data_mutex_);
        const auto it = registered_packs_.find(spec.pack_id);
        const auto* old = it == registered_packs_.end() ? nullptr : &it->second;
        if (!reserved && old && !old->owner_mod_id.empty() && spec.owner_mod_id != old->owner_mod_id) {
            if (out_error) *out_error = "Refused: pack '" + spec.pack_id + "' is owned by another mod";
            return false;
        }
        if (old) previous_owner = old->owner_mod_id;
        cover_changed = old && old->cover_path != spec.cover_path;
        if (slot && slot->pack && !reserved) {
            const bool owned = created_custom_pack_ptrs_.contains(slot->pack);
            const bool changed = !old || old->pack_json != spec.pack_json;
            if (patch && !owned && (changed || reposition)) {
                if (out_error) *out_error = "Native pack is not owned by the live catalogue";
                return false;
            }
            replace = owned && changed;
        }
    }

    // Parsing calls into the host. Keep the previous registration and all
    // external resources intact until the new native object is available.
    void* pack = slot ? slot->pack : nullptr;
    std::unique_ptr<TempCatalogue> temp;
    if (slot && (!pack || replace)) {
        temp = parse_native_pack(spec, pack, out_error);
        if (!temp) return false;
        if (current_native_catalogue() != list) {
            if (out_error) *out_error = "Native catalogue changed during pack parsing";
            return false;
        }
        auto current = find_pack_slot(CatalogTreeAdapter::packs_order(list, b),
                                      CatalogTreeAdapter::packs_by_id(list, b), b, spec.pack_id, out_error);
        if (!current) return false;
        if (current->pack != slot->pack) {
            if (out_error) *out_error = "Pack changed during native parsing";
            return false;
        }
        slot = current;
    }
    uint64_t committed_rev = 0;
    {
        std::lock_guard lock(data_mutex_);
        const auto it = registered_packs_.find(spec.pack_id);
        if (previous_owner.has_value() != (it != registered_packs_.end()) ||
            (previous_owner && it->second.owner_mod_id != *previous_owner)) {
            if (out_error) *out_error = "Pack registration changed before commit";
            return false;
        }
        if (temp) {
            auto& order = CatalogTreeAdapter::packs_order(list, b);
            auto& by_id = CatalogTreeAdapter::packs_by_id(list, b);
            retained_catalogues_.push_back(std::move(temp));
            if (!reserved) created_custom_pack_ptrs_.insert(pack);
            if (replace) {
                order.begin[slot->index] = pack;
                CatalogTreeAdapter::set_rbtree_node_ptr_value(slot->node, pack);
                for (const auto& [_, song] : active_songs_) {
                    if (song && song->native_song && song->spec.pack_id == spec.pack_id) {
                        bindings::SongView(song->native_song, b).set_pack(pack);
                    }
                }
            } else {
                CatalogTreeAdapter::append_pointer_retiring_old(
                    order, slot->count, pack, host_operator_new_, retired_pack_buffers_);
                HostStringPtrPair pair(spec.pack_id, pack);
                reinterpret_cast<void* (*)(void*, const void*, const void*)>(
                    native_helpers_.pack_id_insert)(&by_id, &pair, &pair);
                ++slot->count;
            }
        }
        const bool newly_inserted = (temp != nullptr && !replace);
        if (slot && (reposition || replace || newly_inserted)) {
            auto& order = CatalogTreeAdapter::packs_order(list, b);
            const bool apply_anchor = reposition || newly_inserted;
            CatalogTreeAdapter::position_pack({order.begin, slot->count}, slot->index,
                apply_anchor ? std::string_view(spec.after_pack_id) : std::string_view{},
                apply_anchor ? std::string_view(spec.before_pack_id) : std::string_view{}, b);
        }
        registered_packs_.insert_or_assign(spec.pack_id, spec);
        if (!reserved && hooks_installed_ && file_utils_hooked_ && !slot) {
            packs_sync_needed_ = true;
        }
        if (!reserved && (!slot || created_custom_pack_ptrs_.contains(pack))) {
            custom_pack_ids_.insert(spec.pack_id);
            if (pack) {
                retained_custom_pack_ptrs_.insert(pack);
                custom_pack_ptrs_by_id_[spec.pack_id].insert(pack);
            }
            refresh_custom_entry_flags_locked();
        }
        committed_rev = ++revision_;
    }
    if (replace) {
        std::lock_guard lock(view_mutex_);
        if (selected_pack_ == slot->pack) selected_pack_ = pack;
        if (last_view_.pack == slot->pack) last_view_.pack = pack;
    }
    if (reserved) return true;
    const bool explicit_cover = patch && !patch->cover_path.empty();
    if (cover_changed || explicit_cover || (!patch && !spec.cover_path.empty())) {
        mount_pack_cover_vfs(spec.pack_id, spec.cover_path);
    }
    if (catalog_) {
        if (!patch || patch->custom_category) {
            catalog_->set_custom_pack_category(spec.pack_id, spec.custom_category);
        }
        catalog_->upsert_live_record(CatalogRecordKind::Pack, spec.pack_id, spec.pack_json,
                                     spec.owner_mod_id, spec.custom_category);
    }
    if (parser_ext_ && !live_catalog_detail::ScopedLiveParserFlags::tls_skip_notify()) {
        (void)parser_ext_->notify_object_published(
            "pack", spec.pack_id, spec.pack_json, committed_rev, spec.owner_mod_id);
    }
    if (cover_changed || explicit_cover) notify_pack_cover_changed();
    notify_catalog_changed(CatalogInvalidation{
        .revision = committed_rev,
        .song_ids = {},
        .pack_ids = {spec.pack_id},
        .metadata = true,
        .covers = cover_changed || explicit_cover,
        .assets = cover_changed || explicit_cover,
        .song_select = true,
    });
    if (slot && (patch || replace)) (void)refresh_song_list_gl();
    return true;
}

void* LiveCatalogService::ensure_registered_pack_in_native_gl(std::string_view pack_id,
                                                               void* list,
                                                               std::string* out_error) {
    if (!list || pack_id.empty()) return nullptr;
    const auto& b = bindings_.get();
    const std::string pid(pack_id);
    bool corrupt = false;
    void* pack_node = CatalogTreeAdapter::rbtree_find_string(CatalogTreeAdapter::packs_by_id(list, b), pid, &corrupt);
    if (corrupt) {
        if (out_error) *out_error = "Native packs_by_id tree corrupt";
        return nullptr;
    }
    if (pack_node) {
        return CatalogTreeAdapter::rbtree_node_ptr_value(pack_node);
    }
    if (!hooks_installed_ || !file_utils_hooked_) return nullptr;

    size_t pack_count = 0;
    if (!CatalogTreeAdapter::safe_vector_size(CatalogTreeAdapter::packs_order(list, b), 4096, &pack_count) ||
        pack_count == 0) {
        if (out_error) *out_error = "Native PackList is not loaded yet";
        return nullptr;
    }

    LivePackSpec spec;
    bool found = false;
    {
        std::lock_guard lock(data_mutex_);
        if (detached_hidden_packs_.contains(pid)) {
            if (out_error) *out_error = "Target pack '" + pid + "' is hidden; unhide it first";
            return nullptr;
        }
        auto it = registered_packs_.find(pid);
        if (it != registered_packs_.end()) {
            spec = it->second;
            found = true;
        }
    }
    if (!found) return nullptr;

    std::string mat_err;
    if (!commit_pack_gl(spec, nullptr, &mat_err)) {
        if (out_error && !mat_err.empty()) *out_error = mat_err;
        return nullptr;
    }

    corrupt = false;
    pack_node = CatalogTreeAdapter::rbtree_find_string(CatalogTreeAdapter::packs_by_id(list, b), pid, &corrupt);
    if (corrupt || !pack_node) {
        if (out_error) {
            *out_error = corrupt ? "Native packs_by_id tree corrupt"
                                 : ("Failed to materialize custom pack '" + pid + "' into live PackList");
        }
        return nullptr;
    }
    return CatalogTreeAdapter::rbtree_node_ptr_value(pack_node);
}

void LiveCatalogService::materialize_registered_packs_gl(void* list) {
    if (!hooks_installed_ || !file_utils_hooked_ || !list) return;
    const auto& b = bindings_.get();
    size_t pack_count = 0;
    if (!CatalogTreeAdapter::safe_vector_size(CatalogTreeAdapter::packs_order(list, b), 4096, &pack_count) ||
        pack_count == 0) {
        return;
    }

    std::vector<std::string> candidate_ids;
    {
        std::lock_guard lock(data_mutex_);
        candidate_ids.reserve(registered_packs_.size());
        for (const auto& [pid, _] : registered_packs_) {
            if (!detached_hidden_packs_.contains(pid)) {
                candidate_ids.push_back(pid);
            }
        }
    }

    bool materialized_any = false;
    bool all_ok = true;
    for (const auto& pid : candidate_ids) {
        if (is_reserved_official_pack_id(pid)) continue;
        bool corrupt = false;
        void* existing = CatalogTreeAdapter::rbtree_find_string(CatalogTreeAdapter::packs_by_id(list, b), pid, &corrupt);
        if (corrupt) {
            all_ok = false;
            continue;
        }
        if (existing) continue;

        std::string err;
        if (ensure_registered_pack_in_native_gl(pid, list, &err) != nullptr) {
            materialized_any = true;
            log(ARK_LOG_INFO, "Materialized deferred custom Pack '" + pid + "' into live PackList");
        } else {
            all_ok = false;
            if (!err.empty()) {
                log(ARK_LOG_WARN, "Failed to materialize custom Pack '" + pid + "': " + err);
            }
        }
    }

    std::lock_guard lock(data_mutex_);
    if (all_ok) {
        materialized_packs_catalogue_ = list;
        packs_sync_needed_ = false;
    }
    if (materialized_any && !custom_pack_order_.empty()) {
        pack_order_sync_needed_ = true;
    }
}

bool LiveCatalogService::hot_unregister_pack(std::string_view owner_mod_id,
                                             std::string_view pack_id,
                                             bool cascade_songs,
                                             std::string* out_error) {
    const std::string owner_copy(owner_mod_id);
    const std::string pid_copy(pack_id);
    return run_on_gl_thread([this, owner_copy, pid_copy, cascade_songs](std::string* err) {
        return hot_unregister_pack_gl(owner_copy, pid_copy, cascade_songs, err);
    }, out_error);
}

std::unordered_set<const void*> LiveCatalogService::forget_pack_locked(const std::string& id) {
    std::unordered_set<const void*> pointers;
    if (auto entry = custom_pack_ptrs_by_id_.extract(id)) {
        pointers = std::move(entry.mapped());
        for (const auto* p : pointers) retained_custom_pack_ptrs_.erase(p);
    }
    custom_pack_ids_.erase(id);
    registered_packs_.erase(id);
    refresh_custom_entry_flags_locked();
    return pointers;
}

bool LiveCatalogService::hot_unregister_pack_gl(std::string_view owner_mod_id,
                                                std::string_view pack_id,
                                                bool cascade_songs,
                                                std::string* out_error) {
    if (pack_id.empty() || is_reserved_official_pack_id(pack_id)) {
        if (out_error) *out_error = "Refused: cannot unregister official or reserved pack_id";
        return false;
    }
    const std::string pid(pack_id);
    std::vector<std::string> pack_songs;
    std::vector<std::string> pending_songs;
    {
        std::lock_guard lock(data_mutex_);
        auto pit = registered_packs_.find(pid);
        if (pit == registered_packs_.end()) {
            if (out_error) *out_error = "Custom pack '" + pid + "' is not hot-registered";
            return false;
        }
        if (!owner_mod_id.empty() && !pit->second.owner_mod_id.empty() &&
            pit->second.owner_mod_id != owner_mod_id) {
            if (out_error) *out_error = "Refused: pack '" + pid + "' is owned by another mod";
            return false;
        }
        for (const auto& [sid, rec] : active_songs_) {
            if (rec && rec->spec.pack_id == pid) pack_songs.push_back(sid);
        }
        for (const auto& song : restore_queue_) {
            if (song.pack_id == pid) pending_songs.push_back(song.song_id);
        }
    }
    if ((!pack_songs.empty() || !pending_songs.empty()) && !cascade_songs) {
        if (out_error) {
            *out_error = "Pack '" + pid + "' still contains custom songs (pass cascade_songs=true to remove them)";
        }
        return false;
    }
    if (!pack_songs.empty()) {
        const auto unreg = hot_unregister_songs_gl(pack_songs);
        if (!unreg.failed.empty()) {
            if (out_error) *out_error = unreg.failed.front().second;
            return false;
        }
    }

    std::unordered_set<const void*> pack_ptrs;
    uint64_t committed_rev = 0;
    {
        std::lock_guard lock(data_mutex_);
        pack_ptrs = forget_pack_locked(pid);
        detached_hidden_packs_.erase(pid);
        for (auto it = hidden_packs_by_mod_.begin(); it != hidden_packs_by_mod_.end();) {
            it->second.erase(pid);
            if (it->second.empty()) it = hidden_packs_by_mod_.erase(it);
            else ++it;
        }
        std::erase_if(restore_queue_, [&](const LiveSongSpec& s) { return s.pack_id == pid; });
        std::erase_if(pending_songs, [&](const auto& id) { return active_songs_.contains(id); });
        committed_rev = ++revision_;
    }
    for (const auto& id : pending_songs) unmount_song_vfs(id);
    unmount_pack_cover_vfs(pid);
    if (catalog_) {
        catalog_->set_custom_pack_category(pid, "");
        catalog_->remove_live_record(CatalogRecordKind::Pack, pid);
    }
    if (parser_ext_) parser_ext_->invalidate_objects("pack", pid);
    notify_catalog_changed(CatalogInvalidation{
        .revision = committed_rev,
        .song_ids = pack_songs,
        .pack_ids = {pid},
        .metadata = true,
        .covers = true,
        .assets = true,
        .song_select = true,
    });

    void* list = current_native_catalogue();
    if (hooks_installed_ && file_utils_hooked_ && list) {
        const auto& b = bindings_.get();
        auto& packs_order = CatalogTreeAdapter::packs_order(list, b);
        auto& packs_by_id = CatalogTreeAdapter::packs_by_id(list, b);
        size_t pack_count = 0;
        if (CatalogTreeAdapter::safe_vector_size(packs_order, 4096, &pack_count)) {
            std::vector<void*> remaining;
            remaining.reserve(pack_count);
            for (size_t i = 0; i < pack_count; ++i) {
                void* p = packs_order.begin[i];
                // After a database rebuild a host pack can reuse a former custom ID.
                if (pack_ptrs.contains(p)) continue;
                remaining.push_back(p);
            }
            if (remaining.size() != pack_count) {
                const HostPointerVector new_vec = CatalogTreeAdapter::alloc_pointer_vector(remaining, host_operator_new_);
                HostRbTree new_pack_tree{};
                for (size_t i = 0; i < remaining.size(); ++i) {
                    bindings::PackView pv(remaining[i], b);
                    pv.set_ordinal(static_cast<uint32_t>(i + 1));
                    std::string rid;
                    if (CatalogTreeAdapter::read_host_string(pv.id_ptr(), &rid)) {
                        HostStringPtrPair pair(rid, remaining[i]);
                        reinterpret_cast<void* (*)(void*, const void*, const void*)>(
                            native_helpers_.pack_id_insert)(&new_pack_tree, &pair, &pair);
                    }
                }
                std::lock_guard lock(data_mutex_);
                auto old = std::unique_ptr<LiveCatalogService::RetiredIndices, LiveCatalogService::RetiredIndicesDeleter>(new RetiredIndices());
                old->indices.order = packs_order;
                CatalogTreeAdapter::move_rbtree(old->indices.ids, packs_by_id);
                packs_order = new_vec;
                CatalogTreeAdapter::move_rbtree(packs_by_id, new_pack_tree);
                retired_indices_.push_back(std::move(old));
                ++index_swaps_;
            }
        }
        {
            std::lock_guard lock(view_mutex_);
            if (selected_pack_ && pack_ptrs.count(selected_pack_) != 0) {
                selected_pack_ = nullptr;
            }
            if (last_view_.pack && pack_ptrs.count(last_view_.pack) != 0) {
                last_view_.pack = nullptr;
            }
        }
        (void)refresh_song_list_gl();
    }
    log(ARK_LOG_INFO, "Hot-unregistered live Pack '" + pid + "'");
    return true;
}

bool LiveCatalogService::move_custom_song(std::string_view owner_mod_id,
                                          std::string_view song_id,
                                          std::string_view target_pack_id,
                                          std::string* out_error) {
    const std::string owner_copy(owner_mod_id);
    const std::string sid_copy(song_id);
    const std::string pid_copy(target_pack_id);
    return run_on_gl_thread([this, owner_copy, sid_copy, pid_copy](std::string* err) {
        return move_custom_song_gl(owner_copy, sid_copy, pid_copy, err);
    }, out_error);
}

bool LiveCatalogService::move_custom_song_gl(std::string_view owner_mod_id,
                                             std::string_view song_id,
                                             std::string_view target_pack_id,
                                             std::string* out_error) {
    if (song_id.empty() || is_official_song_id(song_id)) {
        if (out_error) *out_error = "Refused: cannot move an official song";
        return false;
    }
    if (target_pack_id.empty() || is_reserved_official_pack_id(target_pack_id)) {
        if (out_error) *out_error = "Refused: target pack must be a non-official custom pack";
        return false;
    }

    const std::string sid(song_id);
    const std::string tpid(target_pack_id);
    std::shared_ptr<RetainedSong> rec;
    {
        std::lock_guard lock(data_mutex_);
        auto sit = active_songs_.find(sid);
        if (sit == active_songs_.end() || !sit->second) {
            if (out_error) *out_error = "Song '" + sid + "' is not hot-registered";
            return false;
        }
        if (!owner_mod_id.empty() && !sit->second->spec.owner_mod_id.empty() &&
            sit->second->spec.owner_mod_id != owner_mod_id) {
            if (out_error) *out_error = "Refused: song '" + sid + "' is owned by another mod";
            return false;
        }
        if (registered_packs_.find(tpid) == registered_packs_.end()) {
            if (out_error) *out_error = "Target custom pack '" + tpid + "' is not hot-registered";
            return false;
        }
        rec = sit->second;
    }

    auto rewritten_json = rewrite_live_song_pack_json(rec->spec.song_json, sid, tpid, out_error);
    if (!rewritten_json) return false;

    void* list = current_native_catalogue();
    if (hooks_installed_ && file_utils_hooked_ && list && rec->native_song) {
        const auto& b = bindings_.get();
        std::string pack_err;
        void* target_pack_ptr = ensure_registered_pack_in_native_gl(tpid, list, &pack_err);
        if (!target_pack_ptr) {
            if (out_error) {
                *out_error = !pack_err.empty()
                    ? pack_err
                    : ("Target custom pack '" + tpid + "' not present in live PackList");
            }
            return false;
        }
        bindings::SongView(rec->native_song, b).set_pack(target_pack_ptr);
    }

    std::string old_pack_id;
    std::string owner_copy_for_sync;
    std::string synced_json;
    uint64_t committed_rev = 0;
    {
        std::lock_guard lock(data_mutex_);
        old_pack_id = rec->spec.pack_id;
        rec->spec.pack_id = tpid;
        rec->spec.song_json = std::move(*rewritten_json);
        owner_copy_for_sync = rec->spec.owner_mod_id;
        synced_json = rec->spec.song_json;
        committed_rev = ++revision_;
    }
    if (catalog_) {
        catalog_->upsert_live_record(CatalogRecordKind::Song, sid, synced_json, owner_copy_for_sync);
    }
    std::vector<std::string> affected_packs{tpid};
    if (!old_pack_id.empty() && old_pack_id != tpid) affected_packs.push_back(old_pack_id);
    notify_catalog_changed(CatalogInvalidation{
        .revision = committed_rev,
        .song_ids = {sid},
        .pack_ids = std::move(affected_packs),
        .metadata = true,
        .covers = false,
        .assets = false,
        .song_select = true,
    });
    if (hooks_installed_ && list) {
        (void)refresh_song_list_gl();
    }
    log(ARK_LOG_INFO, "Moved custom Song '" + sid + "' to Pack '" + tpid + "'");
    return true;
}

bool LiveCatalogService::set_pack_cover(std::string_view owner_mod_id,
                                        std::string_view pack_id,
                                        std::string_view host_image_path,
                                        std::string* out_error) {
    const std::string owner_copy(owner_mod_id);
    const std::string pid_copy(pack_id);
    const std::string img_copy(host_image_path);
    return run_on_gl_thread([this, owner_copy, pid_copy, img_copy](std::string* err) {
        return set_pack_cover_gl(owner_copy, pid_copy, img_copy, err);
    }, out_error);
}

bool LiveCatalogService::set_pack_cover_gl(std::string_view owner_mod_id,
                                           std::string_view pack_id,
                                           std::string_view host_image_path,
                                           std::string* out_error) {
    if (pack_id.empty() || is_reserved_official_pack_id(pack_id)) {
        if (out_error) *out_error = "Refused: cannot override cover for official or reserved pack_id";
        return false;
    }
    const std::string pid(pack_id);
    uint64_t committed_rev = 0;
    {
        std::lock_guard lock(data_mutex_);
        auto pit = registered_packs_.find(pid);
        if (pit == registered_packs_.end()) {
            if (out_error) *out_error = "Custom pack '" + pid + "' is not hot-registered";
            return false;
        }
        if (!owner_mod_id.empty() && !pit->second.owner_mod_id.empty() &&
            pit->second.owner_mod_id != owner_mod_id) {
            if (out_error) *out_error = "Refused: pack '" + pid + "' is owned by another mod";
            return false;
        }
        pit->second.cover_path.assign(host_image_path);
        committed_rev = ++revision_;
    }
    mount_pack_cover_vfs(pid, host_image_path);
    notify_pack_cover_changed();
    notify_catalog_changed(CatalogInvalidation{
        .revision = committed_rev,
        .song_ids = {},
        .pack_ids = {pid},
        .metadata = false,
        .covers = true,
        .assets = true,
        .song_select = false,
    });
    return true;
}

bool LiveCatalogService::is_pack_hidden_locked(std::string_view pack_id) const {
    for (const auto& [_, ids] : hidden_packs_by_mod_) {
        if (ids.contains(std::string(pack_id))) return true;
    }
    return false;
}

bool LiveCatalogService::is_pack_hidden(std::string_view pack_id) const {
    if (pack_id.empty()) return false;
    std::lock_guard lock(data_mutex_);
    return is_pack_hidden_locked(pack_id);
}

std::vector<std::string> LiveCatalogService::list_hidden_pack_ids() const {
    std::lock_guard lock(data_mutex_);
    std::set<std::string> merged;
    for (const auto& [_, ids] : hidden_packs_by_mod_) {
        merged.insert(ids.begin(), ids.end());
    }
    return std::vector<std::string>(merged.begin(), merged.end());
}

bool LiveCatalogService::set_pack_hidden(std::string_view owner_mod_id,
                                         std::string_view pack_id,
                                         bool hidden,
                                         std::string* out_error) {
    const std::string owner_copy(owner_mod_id);
    const std::string pid_copy(pack_id);
    return run_on_gl_thread([this, owner_copy, pid_copy, hidden](std::string* err) {
        return set_pack_hidden_gl(owner_copy, pid_copy, hidden, err);
    }, out_error);
}

bool LiveCatalogService::set_pack_hidden_gl(std::string_view owner_mod_id,
                                            std::string_view pack_id,
                                            bool hidden,
                                            std::string* out_error) {
    if (pack_id.empty() || pack_id.find('\0') != std::string_view::npos) {
        if (out_error) *out_error = "Invalid pack_id";
        return false;
    }
    const std::string owner_key = owner_mod_id.empty() ? std::string("_host") : std::string(owner_mod_id);
    const std::string pid(pack_id);

    bool already_in_state = false;
    bool was_globally_hidden = false;
    {
        std::lock_guard lock(data_mutex_);
        was_globally_hidden = is_pack_hidden_locked(pid);
        if (hidden) {
            auto& mod_set = hidden_packs_by_mod_[owner_key];
            if (!mod_set.insert(pid).second) {
                already_in_state = true;
            }
        } else {
            auto it = hidden_packs_by_mod_.find(owner_key);
            if (it == hidden_packs_by_mod_.end() || it->second.erase(pid) == 0) {
                already_in_state = true;
            } else if (it->second.empty()) {
                hidden_packs_by_mod_.erase(it);
            }
        }
        if (!already_in_state) {
            hidden_packs_sync_needed_ = true;
        }
    }

    if (already_in_state) {
        bool need_sync = false;
        {
            std::lock_guard lock(data_mutex_);
            need_sync = hidden_packs_sync_needed_;
        }
        if (need_sync) {
            (void)sync_hidden_packs_to_native_gl(out_error);
        }
        return true;
    }

    std::string sync_err;
    if (!sync_hidden_packs_to_native_gl(&sync_err)) {
        // Roll back visibility mutation when native catalogue refuses (e.g. last visible pack).
        std::lock_guard lock(data_mutex_);
        if (hidden) {
            if (auto it = hidden_packs_by_mod_.find(owner_key); it != hidden_packs_by_mod_.end()) {
                it->second.erase(pid);
                if (it->second.empty()) hidden_packs_by_mod_.erase(it);
            }
        } else {
            hidden_packs_by_mod_[owner_key].insert(pid);
        }
        if (out_error) *out_error = sync_err;
        return false;
    }

    bool now_globally_hidden = false;
    uint64_t committed_rev = 0;
    {
        std::lock_guard lock(data_mutex_);
        now_globally_hidden = is_pack_hidden_locked(pid);
        committed_rev = ++revision_;
    }

    if (now_globally_hidden != was_globally_hidden) {
        notify_catalog_changed(CatalogInvalidation{
            .revision = committed_rev,
            .song_ids = {},
            .pack_ids = {pid},
            .metadata = false,
            .covers = false,
            .assets = false,
            .song_select = true,
        });
        if (hooks_installed_ && current_native_catalogue()) {
            (void)refresh_song_list_gl();
        }
    }
    return true;
}

bool LiveCatalogService::sync_hidden_packs_to_native_gl(std::string* out_error) {
    void* list = current_native_catalogue();
    if (!hooks_installed_ || !list) {
        std::lock_guard lock(data_mutex_);
        hidden_packs_sync_needed_ = !hidden_packs_by_mod_.empty();
        return true;
    }

    const auto& b = bindings_.get();
    auto& packs_order = CatalogTreeAdapter::packs_order(list, b);
    const auto& packs_by_id = CatalogTreeAdapter::packs_by_id(list, b);
    size_t pack_count = 0;
    if (!CatalogTreeAdapter::safe_vector_size(packs_order, 4096, &pack_count) || pack_count == 0) {
        std::lock_guard lock(data_mutex_);
        hidden_packs_sync_needed_ = !hidden_packs_by_mod_.empty();
        return true;
    }

    std::set<std::string> effective_hidden;
    std::vector<HiddenNativePackEntry> to_restore;
    {
        std::lock_guard lock(data_mutex_);
        if (hidden_packs_catalogue_ != list) {
            detached_hidden_packs_.clear();
            hidden_packs_catalogue_ = list;
        }
        for (const auto& [_, ids] : hidden_packs_by_mod_) {
            effective_hidden.insert(ids.begin(), ids.end());
        }
        for (const auto& [pid, entry] : detached_hidden_packs_) {
            if (!effective_hidden.contains(pid)) {
                to_restore.push_back(entry);
            }
        }
    }

    std::vector<void*> working(packs_order.begin, packs_order.begin + pack_count);
    auto pack_id_of = [&](void* p) -> std::string {
        const auto sv = bindings::PackView(p, b).id_view();
        return sv ? std::string(*sv) : std::string{};
    };

    bool changed = false;

    // 1. Restore any detached packs that are no longer hidden, preserving original order.
    if (!to_restore.empty()) {
        std::sort(to_restore.begin(), to_restore.end(),
                  [](const HiddenNativePackEntry& a, const HiddenNativePackEntry& b_entry) {
                      return a.original_index < b_entry.original_index;
                  });
        for (const auto& entry : to_restore) {
            if (!entry.pack_ptr) continue;
            bool corrupt = false;
            void* node = CatalogTreeAdapter::rbtree_find_string(packs_by_id, entry.pack_id, &corrupt);
            if (corrupt || !node || CatalogTreeAdapter::rbtree_node_ptr_value(node) != entry.pack_ptr) {
                continue;
            }
            if (std::find(working.begin(), working.end(), entry.pack_ptr) != working.end()) {
                continue;
            }
            size_t insert_at = std::min(entry.original_index, working.size());
            bool anchored = false;
            if (!entry.prev_pack_id.empty()) {
                for (size_t i = 0; i < working.size(); ++i) {
                    if (pack_id_of(working[i]) == entry.prev_pack_id) {
                        insert_at = i + 1;
                        anchored = true;
                        break;
                    }
                }
            }
            if (!anchored && !entry.next_pack_id.empty()) {
                for (size_t i = 0; i < working.size(); ++i) {
                    if (pack_id_of(working[i]) == entry.next_pack_id) {
                        insert_at = i;
                        break;
                    }
                }
            }
            working.insert(working.begin() + static_cast<ptrdiff_t>(insert_at), entry.pack_ptr);
            changed = true;
        }
    }

    // 2. Detach any visible packs that should now be hidden (never empty packs_order).
    std::vector<std::string> working_ids;
    working_ids.reserve(working.size());
    for (void* p : working) working_ids.push_back(pack_id_of(p));

    std::vector<void*> kept;
    kept.reserve(working.size());
    std::vector<HiddenNativePackEntry> newly_detached;
    std::unordered_set<const void*> newly_detached_ptrs;
    for (size_t i = 0; i < working.size(); ++i) {
        const std::string& pid = working_ids[i];
        if (!pid.empty() && effective_hidden.contains(pid)) {
            HiddenNativePackEntry ent;
            ent.pack_ptr = working[i];
            ent.pack_id = pid;
            ent.original_index = i;
            if (i > 0) ent.prev_pack_id = working_ids[i - 1];
            if (i + 1 < working_ids.size()) ent.next_pack_id = working_ids[i + 1];
            newly_detached.push_back(std::move(ent));
            newly_detached_ptrs.insert(working[i]);
        } else {
            kept.push_back(working[i]);
        }
    }

    if (!newly_detached.empty()) {
        if (kept.empty()) {
            if (out_error) *out_error = "Refused: cannot hide the last visible pack";
            return false;
        }
        working = std::move(kept);
        changed = true;
    }

    if (changed) {
        const HostPointerVector new_vec = CatalogTreeAdapter::alloc_pointer_vector(working, host_operator_new_);
        for (size_t i = 0; i < working.size(); ++i) {
            bindings::PackView(working[i], b).set_ordinal(static_cast<uint32_t>(i + 1));
        }
        {
            std::lock_guard lock(data_mutex_);
            for (const auto& entry : to_restore) {
                detached_hidden_packs_.erase(entry.pack_id);
            }
            for (auto& ent : newly_detached) {
                detached_hidden_packs_.insert_or_assign(ent.pack_id, std::move(ent));
            }
            if (packs_order.begin) {
                retired_pack_buffers_.push_back(packs_order.begin);
            }
            packs_order = new_vec;
            ++index_swaps_;
            hidden_packs_catalogue_ = list;
            hidden_packs_sync_needed_ = false;
        }
        if (!newly_detached_ptrs.empty()) {
            std::lock_guard lock(view_mutex_);
            if (selected_pack_ && newly_detached_ptrs.contains(selected_pack_)) {
                selected_pack_ = nullptr;
            }
            if (last_view_.pack && newly_detached_ptrs.contains(last_view_.pack)) {
                last_view_.pack = nullptr;
            }
        }
    } else {
        std::lock_guard lock(data_mutex_);
        for (const auto& entry : to_restore) {
            detached_hidden_packs_.erase(entry.pack_id);
        }
        hidden_packs_catalogue_ = list;
        hidden_packs_sync_needed_ = false;
    }
    bool reapply_order = false;
    {
        std::lock_guard lock(data_mutex_);
        reapply_order = !custom_pack_order_.empty();
    }
    if (reapply_order) {
        (void)sync_pack_order_to_native_gl();
    }
    return true;
}

bool LiveCatalogService::set_pack_order(std::string_view owner_mod_id,
                                        std::vector<std::string> ordered_pack_ids,
                                        std::string* out_error) {
    const std::string owner_copy(owner_mod_id);
    return run_on_gl_thread(
        [this, owner_copy, ids = std::move(ordered_pack_ids)](std::string* err) mutable {
            return set_pack_order_gl(owner_copy, std::move(ids), err);
        },
        out_error);
}

std::vector<std::string> LiveCatalogService::get_pack_order() const {
    std::lock_guard lock(data_mutex_);
    return custom_pack_order_;
}

bool LiveCatalogService::set_pack_order_gl(std::string_view owner_mod_id,
                                           std::vector<std::string> ordered_pack_ids,
                                           std::string* out_error) {
    std::vector<std::string> dedup;
    dedup.reserve(ordered_pack_ids.size());
    std::unordered_set<std::string> seen;
    for (auto& pid : ordered_pack_ids) {
        if (pid.empty() || !seen.insert(pid).second) continue;
        dedup.push_back(std::move(pid));
    }
    uint64_t committed_rev = 0;
    {
        std::lock_guard lock(data_mutex_);
        pack_order_owner_mod_ = owner_mod_id.empty() ? std::string("__global__") : std::string(owner_mod_id);
        custom_pack_order_ = std::move(dedup);
        pack_order_sync_needed_ = true;
        committed_rev = ++revision_;
    }
    if (!sync_pack_order_to_native_gl(out_error)) {
        return false;
    }
    notify_catalog_changed(CatalogInvalidation{
        .revision = committed_rev,
        .song_ids = {},
        .pack_ids = {},
        .metadata = false,
        .covers = false,
        .assets = false,
        .song_select = true,
    });
    if (hooks_installed_ && current_native_catalogue()) {
        (void)refresh_song_list_gl();
    }
    return true;
}

bool LiveCatalogService::sync_pack_order_to_native_gl(std::string* /*out_error*/) {
    void* list = current_native_catalogue();
    if (!hooks_installed_ || !list) {
        std::lock_guard lock(data_mutex_);
        pack_order_sync_needed_ = !custom_pack_order_.empty();
        return true;
    }

    std::vector<std::string> desired;
    {
        std::lock_guard lock(data_mutex_);
        desired = custom_pack_order_;
        if (desired.empty()) {
            pack_order_catalogue_ = list;
            pack_order_sync_needed_ = false;
            return true;
        }
    }

    const auto& b = bindings_.get();
    auto& packs_order = CatalogTreeAdapter::packs_order(list, b);
    size_t pack_count = 0;
    if (!CatalogTreeAdapter::safe_vector_size(packs_order, 4096, &pack_count) || pack_count == 0) {
        std::lock_guard lock(data_mutex_);
        pack_order_sync_needed_ = true;
        return true;
    }

    std::unordered_map<std::string, size_t> rank_map;
    rank_map.reserve(desired.size() * 2 + 1);
    for (size_t i = 0; i < desired.size(); ++i) {
        rank_map.emplace(desired[i], i);
    }

    std::vector<void*> working(packs_order.begin, packs_order.begin + pack_count);
    std::vector<void*> original = working;
    auto rank_of = [&](void* p) -> size_t {
        const auto sv = bindings::PackView(p, b).id_view();
        if (sv && !sv->empty()) {
            auto it = rank_map.find(std::string(*sv));
            if (it != rank_map.end()) return it->second;
        }
        return desired.size();
    };
    std::stable_sort(working.begin(), working.end(),
                     [&](void* a, void* c) { return rank_of(a) < rank_of(c); });

    if (working != original) {
        const HostPointerVector new_vec = CatalogTreeAdapter::alloc_pointer_vector(working, host_operator_new_);
        for (size_t i = 0; i < working.size(); ++i) {
            bindings::PackView(working[i], b).set_ordinal(static_cast<uint32_t>(i + 1));
        }
        std::lock_guard lock(data_mutex_);
        if (packs_order.begin) {
            retired_pack_buffers_.push_back(packs_order.begin);
        }
        packs_order = new_vec;
        ++index_swaps_;
        pack_order_catalogue_ = list;
        pack_order_sync_needed_ = false;
    } else {
        std::lock_guard lock(data_mutex_);
        pack_order_catalogue_ = list;
        pack_order_sync_needed_ = false;
    }
    return true;
}

} // namespace ark::runtime
