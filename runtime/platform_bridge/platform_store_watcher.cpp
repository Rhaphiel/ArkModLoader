#include "platform_bridge/platform_bridge_service.hpp"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "ark/core/fs_utf8.hpp"

namespace ark::runtime {
namespace {

namespace fs = std::filesystem;

int64_t now_unix_ms() noexcept {
    using namespace std::chrono;
    return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
}

bool is_path_under_base(const fs::path& candidate, const fs::path& base) {
    if (candidate.empty() || base.empty()) return false;
    auto [base_it, cand_it] = std::mismatch(base.begin(), base.end(), candidate.begin(), candidate.end());
    return base_it == base.end();
}

} // namespace

std::optional<uint64_t> PlatformBridgeService::watch_store(std::string owner_mod_id,
                                                           const StoreWatchOptions& opts,
                                                           std::string_view mod_files_root,
                                                           StoreWatchCallback cb,
                                                           std::string* out_error) {
    if (!alive_->load(std::memory_order_acquire)) {
        if (out_error) *out_error = "PlatformBridgeService is shut down";
        return std::nullopt;
    }
    if (owner_mod_id.empty()) {
        if (out_error) *out_error = "Caller mod_id is required";
        return std::nullopt;
    }
    if (!cb) {
        if (out_error) *out_error = "Store watch callback is required";
        return std::nullopt;
    }

    const bool privileged = (owner_mod_id == "ark.mod_manager");
    std::string scope_kind = "asset_store";
    std::string ns = opts.ns.empty() ? owner_mod_id : opts.ns;
    fs::path target_dir;
    std::error_code ec;

    if (opts.path.empty()) {
        if (store_root_.empty()) {
            if (out_error) *out_error = "Asset store root unavailable";
            return std::nullopt;
        }
        if (!is_valid_store_token(ns)) {
            if (out_error) *out_error = "Invalid store watch namespace";
            return std::nullopt;
        }
        if (!privileged && ns != owner_mod_id) {
            if (out_error) *out_error = "Store watch namespace must match active mod id";
            return std::nullopt;
        }
        target_dir = core::path_from_utf8(store_root_) / core::path_from_utf8(ns);
        fs::create_directories(target_dir, ec);
        ec.clear();
        target_dir = fs::weakly_canonical(target_dir, ec);
        if (ec || target_dir.empty()) {
            if (out_error) *out_error = "Failed to resolve asset store directory";
            return std::nullopt;
        }
        scope_kind = "asset_store";
    } else {
        if (!is_confined_import_path(owner_mod_id, opts.path, mod_files_root,
                                     /*allow_store=*/true, /*require_strict_subdir=*/false)) {
            if (out_error) *out_error = "Watch path must stay within authorized asset store, staging, or mod data directory";
            return std::nullopt;
        }
        target_dir = fs::weakly_canonical(core::path_from_utf8(opts.path), ec);
        if (ec || target_dir.empty()) {
            if (out_error) *out_error = "Cannot resolve watch directory";
            return std::nullopt;
        }
        scope_kind = "mod_data";
        if (!store_root_.empty()) {
            const fs::path store_canon = fs::weakly_canonical(core::path_from_utf8(store_root_), ec);
            if (!ec && is_path_under_base(target_dir, store_canon)) scope_kind = "asset_store";
        }
        if (scope_kind == "mod_data" && !staging_root_.empty()) {
            ec.clear();
            const fs::path stage_canon = fs::weakly_canonical(core::path_from_utf8(staging_root_), ec);
            if (!ec && is_path_under_base(target_dir, stage_canon)) scope_kind = "staging";
        }
    }

    const uint32_t interval_ms = std::clamp<uint32_t>(opts.poll_interval_ms, 50u, 60000u);
    const uint32_t max_entries = std::clamp<uint32_t>(opts.max_entries, 16u, 4096u);
    const std::string root_utf8 = core::path_to_generic_utf8(target_dir);
    const std::string dedupe_key = opts.key.empty() ? root_utf8 : opts.key;

    auto scan_snapshot = [&](const fs::path& root_fs, bool recursive, uint32_t cap) {
        std::unordered_map<std::string, StoreWatchFileStamp> snap;
        std::error_code sec;
        if (!fs::is_directory(root_fs, sec) || sec) return snap;
        auto visit = [&](const fs::directory_entry& ent) {
            if (snap.size() >= cap) return;
            std::error_code tec;
            const auto st = ent.symlink_status(tec);
            if (tec || fs::is_symlink(st)) return;
            if (!fs::is_regular_file(st) && !fs::is_directory(st)) return;
            const fs::path rel = fs::relative(ent.path(), root_fs, tec);
            if (tec || rel.empty()) return;
            const std::string rel_s = core::path_to_generic_utf8(rel);
            if (rel_s.empty() || rel_s == "." || rel_s.starts_with("..")) return;
            StoreWatchFileStamp stamp{};
            stamp.is_dir = fs::is_directory(st);
            if (!stamp.is_dir) {
                const auto fsz = fs::file_size(ent.path(), tec);
                if (!tec) stamp.size = fsz;
            }
            tec.clear();
            const auto wt = fs::last_write_time(ent.path(), tec);
            if (!tec) {
                stamp.mtime_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(wt.time_since_epoch()).count();
            }
            snap.emplace(rel_s, stamp);
        };
        if (recursive) {
            for (auto it = fs::recursive_directory_iterator(root_fs, fs::directory_options::skip_permission_denied, sec);
                 !sec && it != fs::recursive_directory_iterator(); it.increment(sec)) {
                if (it.depth() > 10) {
                    it.disable_recursion_pending();
                    continue;
                }
                visit(*it);
                if (snap.size() >= cap) break;
            }
        } else {
            for (auto it = fs::directory_iterator(root_fs, fs::directory_options::skip_permission_denied, sec);
                 !sec && it != fs::directory_iterator(); it.increment(sec)) {
                visit(*it);
                if (snap.size() >= cap) break;
            }
        }
        return snap;
    };

    auto baseline = scan_snapshot(target_dir, opts.recursive, max_entries);

    StoreWatchCallback retired_cb;
    uint64_t watch_id = 0;
    std::optional<StoreWatchEvent> initial_ev;
    StoreWatchCallback initial_cb;
    {
        std::lock_guard lock(mutex_);
        if (!alive_->load(std::memory_order_acquire)) {
            if (out_error) *out_error = "PlatformBridgeService is shut down";
            return std::nullopt;
        }
        // Hot-reload idempotency: replace any prior watch by same owner + dedupe_key.
        for (auto it = store_watches_.begin(); it != store_watches_.end(); ++it) {
            if (it->second.owner_mod_id == owner_mod_id && it->second.dedupe_key == dedupe_key) {
                retired_cb = std::move(it->second.cb);
                store_watches_.erase(it);
                break;
            }
        }
        watch_id = next_watch_id_.fetch_add(1, std::memory_order_relaxed);
        StoreWatchEntry entry{};
        entry.id = watch_id;
        entry.owner_mod_id = owner_mod_id;
        entry.dedupe_key = dedupe_key;
        entry.key = opts.key;
        entry.scope_kind = scope_kind;
        entry.ns = ns;
        entry.root_dir = root_utf8;
        entry.poll_interval_ms = interval_ms;
        entry.max_entries = max_entries;
        entry.recursive = opts.recursive;
        entry.generation = 1;
        entry.snapshot = std::move(baseline);
        entry.cb = std::move(cb);

        if (opts.emit_initial && !entry.snapshot.empty()) {
            StoreWatchEvent ev{};
            ev.watch_id = watch_id;
            ev.key = entry.key;
            ev.scope_kind = entry.scope_kind;
            ev.ns = entry.ns;
            ev.added.reserve(entry.snapshot.size());
            for (const auto& [rel, _] : entry.snapshot) ev.added.push_back(rel);
            std::sort(ev.added.begin(), ev.added.end());
            ev.total_files = static_cast<uint32_t>(entry.snapshot.size());
            ev.generation = entry.generation;
            ev.scanned_at_ms = now_unix_ms();
            initial_ev = std::move(ev);
            initial_cb = entry.cb;
        }
        store_watches_.emplace(watch_id, std::move(entry));
        store_watch_count_.store(static_cast<uint32_t>(store_watches_.size()), std::memory_order_release);
    }

    // Release any replaced callback outside mutex_.
    retired_cb = nullptr;

    if (initial_ev && initial_cb) {
        if (auto* d = active_dispatcher()) {
            const std::string owner_copy = owner_mod_id;
            (void)d->post(
                [alive = alive_, fn = std::move(initial_cb), ev = std::move(*initial_ev)]() {
                    if (alive->load(std::memory_order_acquire) && fn) fn(ev);
                },
                owner_copy);
        }
    }
    return watch_id;
}

bool PlatformBridgeService::unwatch_store(std::string_view owner_mod_id, uint64_t watch_id) {
    if (watch_id == 0) return false;
    StoreWatchCallback retired_cb;
    bool removed = false;
    {
        std::lock_guard lock(mutex_);
        auto it = store_watches_.find(watch_id);
        if (it != store_watches_.end() &&
            (owner_mod_id.empty() || owner_mod_id == "ark.mod_manager" ||
             it->second.owner_mod_id == owner_mod_id)) {
            retired_cb = std::move(it->second.cb);
            store_watches_.erase(it);
            store_watch_count_.store(static_cast<uint32_t>(store_watches_.size()), std::memory_order_release);
            removed = true;
        }
    }
    retired_cb = nullptr;
    return removed;
}

uint32_t PlatformBridgeService::poll_store_watches(std::string_view owner_mod_id, uint64_t watch_id) {
    if (store_watch_count_.load(std::memory_order_acquire) == 0) return 0;

    struct ScanTask {
        uint64_t id = 0;
        std::string root_dir;
        bool recursive = true;
        uint32_t max_entries = 4096;
    };
    std::vector<ScanTask> tasks;
    {
        std::lock_guard lock(mutex_);
        for (const auto& [id, w] : store_watches_) {
            if (watch_id != 0 && id != watch_id) continue;
            if (!owner_mod_id.empty() && owner_mod_id != "ark.mod_manager" && w.owner_mod_id != owner_mod_id) continue;
            tasks.push_back(ScanTask{id, w.root_dir, w.recursive, w.max_entries});
        }
    }
    if (tasks.empty()) return 0;

    struct ScanResult {
        uint64_t id = 0;
        std::unordered_map<std::string, StoreWatchFileStamp> fresh;
    };
    std::vector<ScanResult> scanned;
    scanned.reserve(tasks.size());
    for (const auto& t : tasks) {
        std::unordered_map<std::string, StoreWatchFileStamp> snap;
        std::error_code ec;
        const fs::path root_fs = core::path_from_utf8(t.root_dir);
        if (fs::is_directory(root_fs, ec) && !ec) {
            auto visit = [&](const fs::directory_entry& ent) {
                if (snap.size() >= t.max_entries) return;
                std::error_code tec;
                const auto st = ent.symlink_status(tec);
                if (tec || fs::is_symlink(st)) return;
                if (!fs::is_regular_file(st) && !fs::is_directory(st)) return;
                const fs::path rel = fs::relative(ent.path(), root_fs, tec);
                if (tec || rel.empty()) return;
                const std::string rel_s = core::path_to_generic_utf8(rel);
                if (rel_s.empty() || rel_s == "." || rel_s.starts_with("..")) return;
                StoreWatchFileStamp stamp{};
                stamp.is_dir = fs::is_directory(st);
                if (!stamp.is_dir) {
                    const auto fsz = fs::file_size(ent.path(), tec);
                    if (!tec) stamp.size = fsz;
                }
                tec.clear();
                const auto wt = fs::last_write_time(ent.path(), tec);
                if (!tec) {
                    stamp.mtime_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(wt.time_since_epoch()).count();
                }
                snap.emplace(rel_s, stamp);
            };
            if (t.recursive) {
                for (auto it = fs::recursive_directory_iterator(root_fs, fs::directory_options::skip_permission_denied, ec);
                     !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
                    if (it.depth() > 10) {
                        it.disable_recursion_pending();
                        continue;
                    }
                    visit(*it);
                    if (snap.size() >= t.max_entries) break;
                }
            } else {
                for (auto it = fs::directory_iterator(root_fs, fs::directory_options::skip_permission_denied, ec);
                     !ec && it != fs::directory_iterator(); it.increment(ec)) {
                    visit(*it);
                    if (snap.size() >= t.max_entries) break;
                }
            }
        }
        scanned.push_back(ScanResult{t.id, std::move(snap)});
    }

    struct DispatchItem {
        std::string owner;
        StoreWatchCallback cb;
        StoreWatchEvent ev;
    };
    std::vector<DispatchItem> to_dispatch;
    const int64_t ts = now_unix_ms();
    {
        std::lock_guard lock(mutex_);
        for (auto& sr : scanned) {
            auto it = store_watches_.find(sr.id);
            if (it == store_watches_.end()) continue;
            auto& w = it->second;
            w.accum_ms = 0.0f;

            StoreWatchEvent ev{};
            ev.watch_id = w.id;
            ev.key = w.key;
            ev.scope_kind = w.scope_kind;
            ev.ns = w.ns;
            for (const auto& [rel, stamp] : sr.fresh) {
                auto prev = w.snapshot.find(rel);
                if (prev == w.snapshot.end()) {
                    ev.added.push_back(rel);
                } else if (!(prev->second == stamp)) {
                    ev.modified.push_back(rel);
                }
            }
            for (const auto& [rel, _] : w.snapshot) {
                if (!sr.fresh.contains(rel)) {
                    ev.removed.push_back(rel);
                }
            }
            w.snapshot = std::move(sr.fresh);
            if (ev.added.empty() && ev.modified.empty() && ev.removed.empty()) {
                continue;
            }
            std::sort(ev.added.begin(), ev.added.end());
            std::sort(ev.modified.begin(), ev.modified.end());
            std::sort(ev.removed.begin(), ev.removed.end());
            w.generation += 1;
            ev.generation = w.generation;
            ev.total_files = static_cast<uint32_t>(w.snapshot.size());
            ev.scanned_at_ms = ts;
            if (w.cb) {
                to_dispatch.push_back(DispatchItem{w.owner_mod_id, w.cb, std::move(ev)});
            }
        }
    }

    auto* d = active_dispatcher();
    for (auto& item : to_dispatch) {
        if (d) {
            (void)d->post(
                [alive = alive_, fn = std::move(item.cb), ev = std::move(item.ev)]() {
                    if (alive->load(std::memory_order_acquire) && fn) fn(ev);
                },
                item.owner);
        }
    }
    return static_cast<uint32_t>(to_dispatch.size());
}

void PlatformBridgeService::tick_store_watches(float dt) {
    if (store_watch_count_.load(std::memory_order_relaxed) == 0) return;
    if (!(dt > 0.0f)) return;
    const float dt_ms = std::min(dt * 1000.0f, 5000.0f);
    std::vector<uint64_t> due_ids;
    {
        std::lock_guard lock(mutex_);
        for (auto& [id, w] : store_watches_) {
            w.accum_ms += dt_ms;
            if (w.accum_ms >= static_cast<float>(w.poll_interval_ms)) {
                w.accum_ms = 0.0f;
                due_ids.push_back(id);
            }
        }
    }
    for (uint64_t id : due_ids) {
        (void)poll_store_watches({}, id);
    }
}

size_t PlatformBridgeService::active_store_watch_count(std::string_view owner_mod_id) const {
    std::lock_guard lock(mutex_);
    if (owner_mod_id.empty()) return store_watches_.size();
    size_t n = 0;
    for (const auto& [_, w] : store_watches_) {
        if (w.owner_mod_id == owner_mod_id) ++n;
    }
    return n;
}

} // namespace ark::runtime
