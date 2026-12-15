#include "ark/core/vfs.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <filesystem>
#include <mutex>
#include <set>

#include "ark/core/fs_utf8.hpp"

namespace ark::core {

namespace {

constexpr std::string_view kAndroidAssetPrefix = "///android_asset/";
constexpr std::string_view kAndroidAssetShortPrefix = "android_asset/";
constexpr std::string_view kAssetsPrefix = "assets/";
constexpr std::string_view kVfsScheme = "vfs://";
constexpr size_t kMaxListAssetsLimit = 8192;
constexpr size_t kDirIndexGenCapacity = 2048;
constexpr size_t kResolveGenCapacity = 8192;

bool equals_ci(std::string_view a, std::string_view b) noexcept {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(a[i])) !=
            std::tolower(static_cast<unsigned char>(b[i]))) {
            return false;
        }
    }
    return true;
}

std::string trim_trailing_slashes(std::string s) {
    while (!s.empty() && (s.back() == '/' || s.back() == '\\')) {
        s.pop_back();
    }
    return s;
}

std::string to_lower_ascii(std::string_view sv) {
    std::string out(sv);
    std::transform(out.begin(), out.end(), out.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return out;
}

bool ends_with_ci(std::string_view text, std::string_view suffix) noexcept {
    if (suffix.size() > text.size()) return false;
    const size_t offset = text.size() - suffix.size();
    for (size_t i = 0; i < suffix.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(text[offset + i])) !=
            std::tolower(static_cast<unsigned char>(suffix[i]))) {
            return false;
        }
    }
    return true;
}

bool match_segment(std::string_view pat, std::string_view seg) noexcept {
    size_t pi = 0, si = 0;
    size_t star_p = std::string_view::npos;
    size_t star_s = 0;
    while (si < seg.size()) {
        if (pi < pat.size() && (pat[pi] == '?' || pat[pi] == seg[si])) {
            ++pi;
            ++si;
        } else if (pi < pat.size() && pat[pi] == '*') {
            star_p = pi++;
            star_s = si;
        } else if (star_p != std::string_view::npos) {
            pi = star_p + 1;
            si = ++star_s;
        } else {
            return false;
        }
    }
    while (pi < pat.size() && pat[pi] == '*') ++pi;
    return pi == pat.size();
}

std::vector<std::string_view> split_slash(std::string_view s) {
    std::vector<std::string_view> parts;
    size_t pos = 0;
    while (pos < s.size()) {
        size_t slash = s.find('/', pos);
        if (slash == std::string_view::npos) slash = s.size();
        if (slash > pos) parts.push_back(s.substr(pos, slash - pos));
        pos = (slash == s.size()) ? slash : slash + 1;
    }
    return parts;
}

bool matches_prefix_scope(std::string_view path, std::string_view norm_prefix, bool recursive) noexcept {
    std::string_view rel = path;
    if (!norm_prefix.empty()) {
        if (path.size() <= norm_prefix.size() || !path.starts_with(norm_prefix) ||
            path[norm_prefix.size()] != '/') {
            return false;
        }
        rel = path.substr(norm_prefix.size() + 1);
    }
    if (rel.empty()) return false;
    if (!recursive && rel.find('/') != std::string_view::npos) return false;
    return true;
}

bool matches_extensions(std::string_view path, const std::vector<std::string>& norm_exts) noexcept {
    if (norm_exts.empty()) return true;
    for (const auto& ext : norm_exts) {
        if (ends_with_ci(path, ext)) return true;
    }
    return false;
}

} // namespace

VirtualFileSystem::VirtualFileSystem(const IStorageProvider* storage)
    : storage_(storage) {}

std::optional<std::string> VirtualFileSystem::normalize_virtual_path(std::string_view raw_path) {
    if (raw_path.empty()) return std::nullopt;

    if (raw_path.find('\\') == std::string_view::npos &&
        raw_path.front() != '/' &&
        !raw_path.starts_with(kVfsScheme) &&
        !raw_path.starts_with(kAndroidAssetShortPrefix) &&
        !raw_path.starts_with(kAssetsPrefix) &&
        raw_path.find("//") == std::string_view::npos &&
        raw_path.back() != '/') {
        bool clean = true;
        size_t pos = 0;
        while (pos < raw_path.size()) {
            size_t slash = raw_path.find('/', pos);
            if (slash == std::string_view::npos) slash = raw_path.size();
            const std::string_view seg = raw_path.substr(pos, slash - pos);
            if (seg == "..") return std::nullopt;
            if (seg.empty() || seg == ".") {
                clean = false;
                break;
            }
            pos = (slash == raw_path.size()) ? slash : slash + 1;
        }
        if (clean) return std::string(raw_path);
    }

    std::string work;
    std::string_view view = raw_path;
    if (raw_path.find('\\') != std::string_view::npos) {
        work.reserve(raw_path.size());
        for (char c : raw_path) {
            work.push_back(c == '\\' ? '/' : c);
        }
        view = work;
    }

    if (view.rfind(kVfsScheme, 0) == 0) {
        view.remove_prefix(kVfsScheme.size());
    } else if (view.rfind(kAndroidAssetPrefix, 0) == 0) {
        view.remove_prefix(kAndroidAssetPrefix.size());
    } else if (view.rfind(kAndroidAssetShortPrefix, 0) == 0) {
        view.remove_prefix(kAndroidAssetShortPrefix.size());
    }

    while (!view.empty() && view.front() == '/') {
        view.remove_prefix(1);
    }

    if (view.rfind(kAssetsPrefix, 0) == 0) {
        view.remove_prefix(kAssetsPrefix.size());
    }

    std::string out;
    out.reserve(view.size());
    size_t pos = 0;
    while (pos < view.size()) {
        size_t slash = view.find('/', pos);
        if (slash == std::string_view::npos) slash = view.size();
        std::string_view seg = view.substr(pos, slash - pos);
        pos = (slash == view.size()) ? slash : slash + 1;

        if (seg.empty() || seg == ".") continue;
        if (seg == "..") return std::nullopt;
        if (!out.empty()) out.push_back('/');
        out.append(seg);
    }

    if (out.empty()) return std::nullopt;
    return out;
}

bool VirtualFileSystem::is_protected_rewrite_path(std::string_view canonical_path) noexcept {
    if (canonical_path.empty()) return true;
    if (equals_ci(canonical_path, "songs/songlist") ||
        equals_ci(canonical_path, "songs/packlist") ||
        equals_ci(canonical_path, "songs/unlocks") ||
        equals_ci(canonical_path, "songs/dl_songlist")) {
        return true;
    }
    if (ends_with_ci(canonical_path, ".db") || ends_with_ci(canonical_path, ".sqlite") ||
        ends_with_ci(canonical_path, ".sqlite3") || ends_with_ci(canonical_path, ".db-wal") ||
        ends_with_ci(canonical_path, ".db-shm")) {
        return true;
    }
    return false;
}

bool VirtualFileSystem::glob_match(std::string_view pattern, std::string_view text) noexcept {
    const auto p_segs = split_slash(pattern);
    const auto t_segs = split_slash(text);
    const size_t pn = p_segs.size();
    const size_t tn = t_segs.size();

    std::vector<uint8_t> prev(tn + 1, 0), curr(tn + 1, 0);
    prev[0] = 1;
    for (size_t i = 0; i < pn; ++i) {
        std::fill(curr.begin(), curr.end(), uint8_t{0});
        if (p_segs[i] == "**") {
            uint8_t seen = 0;
            for (size_t j = 0; j <= tn; ++j) {
                seen = static_cast<uint8_t>(seen | prev[j]);
                curr[j] = seen;
            }
        } else {
            for (size_t j = 0; j < tn; ++j) {
                if (prev[j] && match_segment(p_segs[i], t_segs[j])) {
                    curr[j + 1] = 1;
                }
            }
        }
        prev.swap(curr);
    }
    return prev[tn] != 0;
}

bool VirtualFileSystem::entry_beats(const MountEntry& a, const MountEntry& b) noexcept {
    if (a.priority != b.priority) return a.priority > b.priority;
    if (a.is_directory != b.is_directory) return !a.is_directory;
    return a.sequence > b.sequence;
}

void VirtualFileSystem::insert_sorted(std::vector<MountEntry>& bucket, MountEntry entry) {
    auto it = std::lower_bound(bucket.begin(), bucket.end(), entry,
                               [](const MountEntry& a, const MountEntry& b) { return entry_beats(a, b); });
    bucket.insert(it, std::move(entry));
}

bool VirtualFileSystem::rule_matches_path(const RewriteRuleEntry& rule, std::string_view canonical_path) noexcept {
    bool matched = false;
    switch (rule.match_mode) {
        case VfsRewriteMatchMode::Exact:
            matched = (canonical_path == rule.pattern);
            break;
        case VfsRewriteMatchMode::Prefix:
            matched = (canonical_path == rule.pattern) ||
                      (canonical_path.size() > rule.pattern.size() &&
                       canonical_path.starts_with(rule.pattern) &&
                       canonical_path[rule.pattern.size()] == '/');
            break;
        case VfsRewriteMatchMode::Glob:
            if (rule.is_double_star_suffix) {
                const std::string_view suf = rule.suffix_literal;
                matched = (canonical_path == suf) ||
                          (canonical_path.size() > suf.size() &&
                           canonical_path.ends_with(suf) &&
                           canonical_path[canonical_path.size() - suf.size() - 1] == '/');
            } else {
                matched = glob_match(rule.pattern, canonical_path);
            }
            break;
    }
    if (!matched) return false;
    for (const auto& ex : rule.excludes) {
        if (ex == canonical_path || glob_match(ex, canonical_path)) {
            return false;
        }
    }
    return true;
}

bool VirtualFileSystem::owner_matches_scope(std::string_view entry_owner, std::string_view target_owner) noexcept {
    if (entry_owner == target_owner) return true;
    if (target_owner.find(':') == std::string_view::npos &&
        entry_owner.size() > target_owner.size() &&
        entry_owner.starts_with(target_owner) &&
        entry_owner[target_owner.size()] == ':') {
        return true;
    }
    return false;
}

bool VirtualFileSystem::is_valid_scope(std::string_view scope) noexcept {
    if (scope.empty() || scope.size() > 64) return false;
    for (unsigned char c : scope) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                        (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.';
        if (!ok) return false;
    }
    return true;
}

void VirtualFileSystem::set_mutation_callback(std::function<void()> cb) {
    std::lock_guard lock(callback_mutex_);
    on_mutated_ = std::move(cb);
}

void VirtualFileSystem::clear_caches() const {
    std::unique_lock cache_lock(cache_mutex_);
    dir_index_current_.clear();
    dir_index_prev_.clear();
    resolve_cache_rewrites_.clear();
    resolve_cache_direct_.clear();
}

void VirtualFileSystem::invalidate_caches() const {
    clear_caches();
}

bool VirtualFileSystem::dir_mount_has_file(const MountEntry& entry,
                                           std::string_view rel,
                                           std::string& out_candidate) const {
    out_candidate.clear();
    out_candidate.reserve(entry.host_path.size() + 1 + rel.size());
    out_candidate.append(entry.host_path);
    out_candidate.push_back('/');
    out_candidate.append(rel);

    if (!storage_) return true;
    if (entry.dynamic_host_dir || !entry.host_dir_exists_on_disk) {
        return storage_->file_exists(out_candidate);
    }

    const size_t slash = rel.rfind('/');
    std::string host_dir;
    std::string_view filename;
    if (slash == std::string_view::npos) {
        host_dir = entry.host_path;
        filename = rel;
    } else {
        host_dir.reserve(entry.host_path.size() + 1 + slash);
        host_dir.append(entry.host_path);
        host_dir.push_back('/');
        host_dir.append(rel.substr(0, slash));
        filename = rel.substr(slash + 1);
    }

    const std::string filename_key(filename);
    {
        std::shared_lock cache_lock(cache_mutex_);
        if (const auto it = dir_index_current_.find(host_dir); it != dir_index_current_.end()) {
            return it->second.exists && it->second.files.contains(filename_key);
        }
        if (const auto it = dir_index_prev_.find(host_dir); it != dir_index_prev_.end()) {
            return it->second.exists && it->second.files.contains(filename_key);
        }
    }

    // Perform directory enumeration completely outside mount/scene locks (RCU snapshot safety).
    DirIndexEntry idx{};
    std::error_code ec;
    std::filesystem::directory_iterator dit(
        path_from_utf8(host_dir), std::filesystem::directory_options::skip_permission_denied, ec);
    if (!ec) {
        idx.exists = true;
        for (const auto& dirent : dit) {
            std::error_code type_ec;
            if (dirent.is_regular_file(type_ec) && !type_ec) {
                idx.files.insert(path_to_utf8(dirent.path().filename()));
            }
        }
    }
    const bool present = idx.exists && idx.files.contains(filename_key);

    {
        std::unique_lock cache_lock(cache_mutex_);
        if (dir_index_current_.size() >= kDirIndexGenCapacity) {
            dir_index_prev_ = std::move(dir_index_current_);
            dir_index_current_.clear();
        }
        dir_index_current_.insert_or_assign(std::move(host_dir), std::move(idx));
    }
    return present;
}

void VirtualFileSystem::notify_mutated() const {
    std::function<void()> cb;
    {
        std::lock_guard lock(callback_mutex_);
        cb = on_mutated_;
    }
    if (cb) cb();
}

bool VirtualFileSystem::mount_file_scoped(std::string_view mod_id, std::string_view scope, int32_t priority,
                                          std::string_view virtual_path, std::string host_file_path) {
    if (mod_id.empty() || !is_valid_scope(scope)) return false;
    return mount_file(std::string(mod_id) + ":" + std::string(scope), priority, virtual_path, std::move(host_file_path));
}

bool VirtualFileSystem::mount_dir_scoped(std::string_view mod_id, std::string_view scope, int32_t priority,
                                         std::string_view virtual_prefix, std::string host_dir_path) {
    return mount_dir_scoped(mod_id, scope, priority, virtual_prefix, std::move(host_dir_path), VfsMountOptions{});
}

bool VirtualFileSystem::mount_dir_scoped(std::string_view mod_id, std::string_view scope, int32_t priority,
                                         std::string_view virtual_prefix, std::string host_dir_path,
                                         VfsMountOptions opts) {
    if (mod_id.empty() || !is_valid_scope(scope)) return false;
    return mount_directory(std::string(mod_id) + ":" + std::string(scope), priority, virtual_prefix,
                           std::move(host_dir_path), opts);
}

bool VirtualFileSystem::unmount_scoped(std::string_view mod_id, std::string_view scope) {
    if (mod_id.empty() || !is_valid_scope(scope)) return false;
    unmount_mod(std::string(mod_id) + ":" + std::string(scope));
    return true;
}

std::optional<uint64_t> VirtualFileSystem::add_rewrite_rule_scoped(std::string_view mod_id, std::string_view scope,
                                                                   VfsRewriteRuleSpec spec, std::string* out_error) {
    if (mod_id.empty()) {
        if (out_error) *out_error = "VFS service unavailable";
        return std::nullopt;
    }
    if (!is_valid_scope(scope)) {
        if (out_error) *out_error = "Invalid VFS rewrite scope";
        return std::nullopt;
    }
    spec.mod_id = std::string(mod_id) + ":" + std::string(scope);
    const uint64_t id = add_rewrite_rule(std::move(spec), out_error);
    if (id == 0) return std::nullopt;
    return id;
}

size_t VirtualFileSystem::clear_rewrite_scope_for_mod(std::string_view mod_id, std::string_view scope) {
    if (mod_id.empty()) return 0;
    std::string owner(mod_id);
    if (!scope.empty()) {
        if (!is_valid_scope(scope)) return 0;
        owner += ":";
        owner += scope;
    }
    return clear_rewrite_scope(owner);
}

bool VirtualFileSystem::mount_file(std::string mod_id, int32_t priority,
                                   std::string_view virtual_path, std::string host_file_path) {
    if (mod_id.empty() || host_file_path.empty()) return false;
    auto norm = normalize_virtual_path(virtual_path);
    if (!norm) return false;

    bool is_alias = false;
    std::string target_path = std::move(host_file_path);
    if (std::string_view(target_path).starts_with(kVfsScheme)) {
        auto norm_target = normalize_virtual_path(target_path);
        if (!norm_target || *norm_target == *norm) return false;
        target_path = std::move(*norm_target);
        is_alias = true;
    }

    {
        std::unique_lock lock(table_mutex_);
        const std::string key = *norm;
        owner_mounts_[mod_id].push_back(OwnerKey{false, key});
        insert_sorted(exact_files_[key], MountEntry{
            std::move(mod_id),
            priority,
            next_seq_++,
            false,
            is_alias,
            false,
            false,
            std::move(*norm),
            std::move(target_path),
        });
        ++total_mounts_;
        mount_generation_.fetch_add(1, std::memory_order_release);
    }
    notify_mutated();
    return true;
}

bool VirtualFileSystem::mount_directory(std::string mod_id, int32_t priority,
                                        std::string_view virtual_prefix, std::string host_dir_path) {
    return mount_directory(std::move(mod_id), priority, virtual_prefix, std::move(host_dir_path), VfsMountOptions{});
}

bool VirtualFileSystem::mount_directory(std::string mod_id, int32_t priority,
                                        std::string_view virtual_prefix, std::string host_dir_path,
                                        VfsMountOptions opts) {
    if (mod_id.empty() || host_dir_path.empty()) return false;

    std::string norm_prefix;
    if (!virtual_prefix.empty() && virtual_prefix != "/" && virtual_prefix != ".") {
        auto norm = normalize_virtual_path(virtual_prefix);
        if (!norm) return false;
        norm_prefix = std::move(*norm);
    }

    std::string trimmed_host = trim_trailing_slashes(std::move(host_dir_path));
    std::error_code dir_ec;
    const bool dir_exists_on_disk = std::filesystem::is_directory(path_from_utf8(trimmed_host), dir_ec) && !dir_ec;

    {
        std::unique_lock lock(table_mutex_);
        const std::string key = norm_prefix;
        owner_mounts_[mod_id].push_back(OwnerKey{true, key});
        insert_sorted(dir_mounts_[key], MountEntry{
            std::move(mod_id),
            priority,
            next_seq_++,
            true,
            false,
            dir_exists_on_disk,
            opts.dynamic_host_dir,
            std::move(norm_prefix),
            std::move(trimmed_host),
        });
        ++total_mounts_;
        if (opts.dynamic_host_dir) ++dynamic_dir_mount_count_;
        mount_generation_.fetch_add(1, std::memory_order_release);
    }
    notify_mutated();
    return true;
}

bool VirtualFileSystem::unmount_directory(std::string_view mod_id, std::string_view virtual_prefix) {
    if (mod_id.empty()) return false;
    std::string norm_prefix;
    if (!virtual_prefix.empty() && virtual_prefix != "/" && virtual_prefix != ".") {
        auto norm = normalize_virtual_path(virtual_prefix);
        if (!norm) return false;
        norm_prefix = std::move(*norm);
    }

    {
        std::unique_lock lock(table_mutex_);
        auto bit = dir_mounts_.find(norm_prefix);
        if (bit == dir_mounts_.end()) return false;
        auto& bucket = bit->second;
        size_t removed = 0;
        auto new_end = std::remove_if(bucket.begin(), bucket.end(), [&](const MountEntry& e) {
            if (e.mod_id == mod_id) {
                ++removed;
                if (e.dynamic_host_dir && dynamic_dir_mount_count_ > 0) --dynamic_dir_mount_count_;
                return true;
            }
            return false;
        });
        if (removed == 0) return false;
        bucket.erase(new_end, bucket.end());
        total_mounts_ -= removed;
        if (bucket.empty()) dir_mounts_.erase(bit);

        if (auto oit = owner_mounts_.find(std::string(mod_id)); oit != owner_mounts_.end()) {
            auto& keys = oit->second;
            keys.erase(
                std::remove_if(keys.begin(), keys.end(),
                               [&](const OwnerKey& k) { return k.is_directory && k.key == norm_prefix; }),
                keys.end());
            if (keys.empty()) owner_mounts_.erase(oit);
        }
        mount_generation_.fetch_add(1, std::memory_order_release);
    }
    notify_mutated();
    return true;
}

uint64_t VirtualFileSystem::add_rewrite_rule(VfsRewriteRuleSpec spec, std::string* out_error) {
    if (spec.mod_id.empty() || spec.pattern.empty() || spec.target.empty()) {
        if (out_error) *out_error = "Rewrite rule requires non-empty owner, pattern, and target";
        return 0;
    }

    auto norm_pattern = normalize_virtual_path(spec.pattern);
    if (!norm_pattern) {
        if (out_error) *out_error = "Invalid or escaping rewrite pattern";
        return 0;
    }

    if (is_protected_rewrite_path(*norm_pattern)) {
        if (out_error) *out_error = "Rewrite rule cannot target protected catalog or database paths";
        return 0;
    }

    bool is_alias = false;
    std::string target_path = std::move(spec.target);
    if (std::string_view(target_path).starts_with(kVfsScheme)) {
        auto norm_target = normalize_virtual_path(target_path);
        if (!norm_target) {
            if (out_error) *out_error = "Invalid vfs:// rewrite target path";
            return 0;
        }
        if (is_protected_rewrite_path(*norm_target)) {
            if (out_error) *out_error = "Rewrite target cannot reference protected catalog or database paths";
            return 0;
        }
        if (spec.match_mode == VfsRewriteMatchMode::Exact && *norm_target == *norm_pattern) {
            if (out_error) *out_error = "Rewrite rule cannot self-alias identical virtual path";
            return 0;
        }
        target_path = std::move(*norm_target);
        is_alias = true;
    }

    std::vector<std::string> norm_excludes;
    norm_excludes.reserve(spec.excludes.size());
    for (const auto& ex : spec.excludes) {
        if (auto ne = normalize_virtual_path(ex)) {
            norm_excludes.push_back(std::move(*ne));
        }
    }

    std::vector<std::string> scenes;
    scenes.reserve(spec.scene_filters.size());
    for (const auto& sc : spec.scene_filters) {
        if (!sc.empty()) scenes.push_back(sc);
    }

    uint64_t rule_id = 0;
    {
        std::unique_lock lock(table_mutex_);
        RewriteRuleEntry entry;
        entry.id = next_rule_id_++;
        entry.mod_id = std::move(spec.mod_id);
        entry.priority = spec.priority;
        entry.sequence = next_seq_++;
        entry.match_mode = spec.match_mode;
        entry.is_virtual_alias = is_alias;
        entry.pattern = std::move(*norm_pattern);
        if (entry.match_mode == VfsRewriteMatchMode::Glob &&
            entry.pattern.size() > 3 &&
            entry.pattern.starts_with("**/") &&
            entry.pattern.find('*', 3) == std::string::npos &&
            entry.pattern.find('?', 3) == std::string::npos) {
            entry.is_double_star_suffix = true;
            entry.suffix_literal = entry.pattern.substr(3);
        }
        entry.target = std::move(target_path);
        entry.excludes = std::move(norm_excludes);
        entry.scene_filters = std::move(scenes);
        if (!entry.scene_filters.empty()) {
            ++scene_filtered_rule_count_;
            has_scene_filtered_rules_.store(true, std::memory_order_release);
        }

        rule_id = entry.id;
        auto it = std::lower_bound(
            rewrite_rules_.begin(), rewrite_rules_.end(), entry,
            [](const RewriteRuleEntry& a, const RewriteRuleEntry& b) {
                if (a.priority != b.priority) return a.priority > b.priority;
                return a.sequence > b.sequence;
            });
        rewrite_rules_.insert(it, std::move(entry));
        mount_generation_.fetch_add(1, std::memory_order_release);
    }
    notify_mutated();
    return rule_id;
}

bool VirtualFileSystem::remove_rewrite_rule(std::string_view mod_id, uint64_t rule_id) {
    if (mod_id.empty() || rule_id == 0) return false;
    {
        std::unique_lock lock(table_mutex_);
        auto it = std::find_if(rewrite_rules_.begin(), rewrite_rules_.end(),
                               [&](const RewriteRuleEntry& r) {
                                   return r.id == rule_id && owner_matches_scope(r.mod_id, mod_id);
                               });
        if (it == rewrite_rules_.end()) return false;
        if (!it->scene_filters.empty() && scene_filtered_rule_count_ > 0) {
            --scene_filtered_rule_count_;
            has_scene_filtered_rules_.store(scene_filtered_rule_count_ > 0, std::memory_order_release);
        }
        rewrite_rules_.erase(it);
        mount_generation_.fetch_add(1, std::memory_order_release);
    }
    notify_mutated();
    return true;
}

size_t VirtualFileSystem::clear_rewrite_scope(std::string_view owner_or_mod_id) {
    if (owner_or_mod_id.empty()) return 0;
    size_t removed = 0;
    {
        std::unique_lock lock(table_mutex_);
        auto new_end = std::remove_if(rewrite_rules_.begin(), rewrite_rules_.end(), [&](const RewriteRuleEntry& r) {
            if (owner_matches_scope(r.mod_id, owner_or_mod_id)) {
                ++removed;
                if (!r.scene_filters.empty() && scene_filtered_rule_count_ > 0) --scene_filtered_rule_count_;
                return true;
            }
            return false;
        });
        if (removed > 0) {
            rewrite_rules_.erase(new_end, rewrite_rules_.end());
            has_scene_filtered_rules_.store(scene_filtered_rule_count_ > 0, std::memory_order_release);
            mount_generation_.fetch_add(1, std::memory_order_release);
        }
    }
    if (removed > 0) notify_mutated();
    return removed;
}

void VirtualFileSystem::set_active_scene(std::string_view scene_name) {
    {
        std::lock_guard lock(scene_mutex_);
        if (active_scene_ == scene_name) return;
        active_scene_.assign(scene_name);
        scene_generation_.fetch_add(1, std::memory_order_release);
    }
    if (has_scene_filtered_rules_.load(std::memory_order_acquire)) {
        std::unique_lock cache_lock(cache_mutex_);
        resolve_cache_rewrites_.clear();
    }
}

std::string VirtualFileSystem::active_scene() const {
    std::lock_guard lock(scene_mutex_);
    return active_scene_;
}

void VirtualFileSystem::set_apk_asset_lister(VfsApkAssetLister lister) {
    std::lock_guard lock(callback_mutex_);
    apk_asset_lister_ = std::move(lister);
}

std::vector<std::string> VirtualFileSystem::list_assets(std::string_view virtual_prefix,
                                                        const VfsListOptions& opts) const {
    std::string norm_prefix;
    if (!virtual_prefix.empty() && virtual_prefix != "/" && virtual_prefix != ".") {
        auto norm = normalize_virtual_path(virtual_prefix);
        if (!norm) return {};
        norm_prefix = std::move(*norm);
    }

    const size_t cap = std::clamp<size_t>(opts.limit == 0 ? 2048 : opts.limit, 1, kMaxListAssetsLimit);
    std::vector<std::string> norm_exts;
    norm_exts.reserve(opts.extensions.size());
    for (const auto& raw_ext : opts.extensions) {
        if (raw_ext.empty()) continue;
        std::string e = to_lower_ascii(raw_ext);
        if (e.front() != '.') e.insert(e.begin(), '.');
        norm_exts.push_back(std::move(e));
    }

    VfsApkAssetLister apk_lister;
    if (opts.include_apk) {
        std::lock_guard lock(callback_mutex_);
        apk_lister = apk_asset_lister_;
    }

    std::set<std::string> results;
    auto push_candidate = [&](std::string_view raw_vpath) -> bool {
        if (results.size() >= cap) return false;
        auto canon = normalize_virtual_path(raw_vpath);
        if (!canon) return true;
        if (!matches_prefix_scope(*canon, norm_prefix, opts.recursive)) return true;
        if (!matches_extensions(*canon, norm_exts)) return true;
        results.insert(std::move(*canon));
        return results.size() < cap;
    };

    if (opts.include_apk && apk_lister) {
        apk_lister(norm_prefix, opts.recursive, push_candidate);
    }

    if (opts.include_vfs) {
        std::vector<std::string> matching_exact_files;
        std::vector<std::pair<std::string, std::string>> matching_dirs;
        {
            std::shared_lock lock(table_mutex_);
            for (const auto& [vpath, bucket] : exact_files_) {
                if (!bucket.empty() && matches_prefix_scope(vpath, norm_prefix, opts.recursive)) {
                    matching_exact_files.push_back(vpath);
                }
            }
            for (const auto& [mount_prefix, bucket] : dir_mounts_) {
                for (const auto& entry : bucket) {
                    if (!entry.host_path.empty()) {
                        matching_dirs.emplace_back(mount_prefix, entry.host_path);
                    }
                }
            }
        }

        for (const auto& vpath : matching_exact_files) {
            if (!push_candidate(vpath)) break;
        }

        namespace fs = std::filesystem;
        std::error_code ec;
        for (const auto& [mount_prefix, host_path] : matching_dirs) {
            if (results.size() >= cap) break;
            fs::path scan_dir = path_from_utf8(host_path);
            std::string base_vprefix = mount_prefix;

            if (!norm_prefix.empty()) {
                if (mount_prefix.empty()) {
                    scan_dir /= path_from_utf8(norm_prefix);
                    base_vprefix = norm_prefix;
                } else if (norm_prefix == mount_prefix) {
                    // Scan entire mounted directory.
                } else if (norm_prefix.starts_with(mount_prefix) &&
                           norm_prefix.size() > mount_prefix.size() &&
                           norm_prefix[mount_prefix.size()] == '/') {
                    const std::string_view sub = std::string_view(norm_prefix).substr(mount_prefix.size() + 1);
                    scan_dir /= path_from_utf8(sub);
                    base_vprefix = norm_prefix;
                } else if (mount_prefix.starts_with(norm_prefix) &&
                           mount_prefix.size() > norm_prefix.size() &&
                           mount_prefix[norm_prefix.size()] == '/') {
                    if (!opts.recursive) continue;
                } else {
                    continue;
                }
            }

            if (!fs::is_directory(scan_dir, ec)) continue;

            auto emit_file = [&](const fs::path& file_path) -> bool {
                std::error_code rel_ec;
                const fs::path rel = fs::relative(file_path, scan_dir, rel_ec);
                if (rel_ec || rel.empty()) return true;
                std::string rel_str = path_to_generic_utf8(rel);
                std::string full_vpath = base_vprefix.empty() ? std::move(rel_str) : (base_vprefix + "/" + rel_str);
                return push_candidate(full_vpath);
            };

            if (opts.recursive) {
                for (fs::recursive_directory_iterator it(scan_dir, fs::directory_options::skip_permission_denied, ec),
                     end;
                     !ec && it != end; it.increment(ec)) {
                    if (it->is_regular_file(ec) && !emit_file(it->path())) break;
                }
            } else {
                for (fs::directory_iterator it(scan_dir, fs::directory_options::skip_permission_denied, ec), end;
                     !ec && it != end; it.increment(ec)) {
                    if (it->is_regular_file(ec) && !emit_file(it->path())) break;
                }
            }
        }
    }

    return std::vector<std::string>(results.begin(), results.end());
}

void VirtualFileSystem::unmount_mod(std::string_view mod_id) {
    if (mod_id.empty()) return;
    bool mutated = false;
    {
        std::unique_lock lock(table_mutex_);

        auto erase_exact_owner = [&](const std::string& owner_key) {
            auto oit = owner_mounts_.find(owner_key);
            if (oit == owner_mounts_.end()) return;
            auto erase_from = [&](auto& table, const std::string& key, bool is_dir) {
                auto bit = table.find(key);
                if (bit == table.end()) return;
                auto& bucket = bit->second;
                size_t removed = 0;
                auto new_end = std::remove_if(bucket.begin(), bucket.end(), [&](const MountEntry& e) {
                    if (e.mod_id == owner_key) {
                        ++removed;
                        if (is_dir && e.dynamic_host_dir && dynamic_dir_mount_count_ > 0) --dynamic_dir_mount_count_;
                        return true;
                    }
                    return false;
                });
                if (removed > 0) {
                    bucket.erase(new_end, bucket.end());
                    total_mounts_ -= removed;
                    mutated = true;
                }
                if (bucket.empty()) table.erase(bit);
            };
            for (const auto& ok : oit->second) {
                if (ok.is_directory) {
                    erase_from(dir_mounts_, ok.key, true);
                } else {
                    erase_from(exact_files_, ok.key, false);
                }
            }
            owner_mounts_.erase(oit);
        };

        const std::string base(mod_id);
        const std::string scope_prefix = base + ":";
        std::vector<std::string> targets;
        if (owner_mounts_.contains(base)) targets.push_back(base);
        if (base.find(':') == std::string::npos) {
            for (const auto& [k, _] : owner_mounts_) {
                if (k.starts_with(scope_prefix)) targets.push_back(k);
            }
        }
        for (const auto& t : targets) {
            erase_exact_owner(t);
        }

        size_t removed_rules = 0;
        auto new_end = std::remove_if(rewrite_rules_.begin(), rewrite_rules_.end(), [&](const RewriteRuleEntry& r) {
            if (owner_matches_scope(r.mod_id, mod_id)) {
                ++removed_rules;
                if (!r.scene_filters.empty() && scene_filtered_rule_count_ > 0) --scene_filtered_rule_count_;
                return true;
            }
            return false;
        });
        if (removed_rules > 0) {
            rewrite_rules_.erase(new_end, rewrite_rules_.end());
            has_scene_filtered_rules_.store(scene_filtered_rule_count_ > 0, std::memory_order_release);
            mutated = true;
        }
        if (mutated) {
            mount_generation_.fetch_add(1, std::memory_order_release);
        }
    }
    if (mutated) notify_mutated();
}

void VirtualFileSystem::clear() {
    {
        std::unique_lock lock(table_mutex_);
        exact_files_.clear();
        dir_mounts_.clear();
        owner_mounts_.clear();
        rewrite_rules_.clear();
        total_mounts_ = 0;
        scene_filtered_rule_count_ = 0;
        dynamic_dir_mount_count_ = 0;
        has_scene_filtered_rules_.store(false, std::memory_order_release);
        mount_generation_.fetch_add(1, std::memory_order_release);
    }
    clear_caches();
    notify_mutated();
}

std::optional<VfsResolution> VirtualFileSystem::resolve(std::string_view raw_game_path,
                                                        bool allow_rewrite_rules) const {
    const auto norm = normalize_virtual_path(raw_game_path);
    if (!norm) return std::nullopt;
    return resolve_normalized(*norm, allow_rewrite_rules);
}

std::optional<VfsResolution> VirtualFileSystem::resolve_normalized(const std::string& norm,
                                                                   bool allow_rewrite_rules) const {
    if (norm.empty()) return std::nullopt;

    const uint64_t mgen_fast = mount_generation_.load(std::memory_order_acquire);
    const bool scene_sensitive_fast = allow_rewrite_rules && has_scene_filtered_rules_.load(std::memory_order_acquire);
    const uint64_t sgen_fast = scene_sensitive_fast ? scene_generation_.load(std::memory_order_acquire) : 0u;

    auto& resolve_cache = allow_rewrite_rules ? resolve_cache_rewrites_ : resolve_cache_direct_;
    {
        std::shared_lock cache_lock(cache_mutex_);
        if (resolve_cache.mount_gen == mgen_fast && resolve_cache.scene_gen == sgen_fast) {
            if (const auto cit = resolve_cache.current.find(norm); cit != resolve_cache.current.end()) {
                return cit->second;
            }
            if (const auto pit = resolve_cache.prev.find(norm); pit != resolve_cache.prev.end()) {
                return pit->second;
            }
        }
    }

    // Grab scene snapshot BEFORE table_mutex_ so locks are never held across disk I/O or nested.
    std::string scene_snap;
    uint64_t sgen = 0u;
    if (allow_rewrite_rules && has_scene_filtered_rules_.load(std::memory_order_acquire)) {
        std::lock_guard slock(scene_mutex_);
        scene_snap = active_scene_;
        sgen = scene_generation_.load(std::memory_order_acquire);
    }

    struct DirCandidate {
        MountEntry entry;
        size_t rel_offset = 0;
    };

    uint64_t mgen = 0u;
    bool has_dynamic_dir = false;
    std::vector<MountEntry> exact_candidates;
    std::vector<DirCandidate> dir_candidates;
    std::vector<RewriteRuleEntry> rewrite_candidates;

    // Brief pure-RAM candidate gathering (~30ns; ZERO disk I/O under table_mutex_).
    {
        std::shared_lock lock(table_mutex_);
        mgen = mount_generation_.load(std::memory_order_acquire);
        has_dynamic_dir = (dynamic_dir_mount_count_ > 0);
        if (allow_rewrite_rules && scene_filtered_rule_count_ > 0 && sgen == 0u) {
            // Rare race: scene-filtered rule was added between fast check and shared_lock.
            lock.unlock();
            {
                std::lock_guard slock(scene_mutex_);
                scene_snap = active_scene_;
                sgen = scene_generation_.load(std::memory_order_acquire);
            }
            lock.lock();
            mgen = mount_generation_.load(std::memory_order_acquire);
            has_dynamic_dir = (dynamic_dir_mount_count_ > 0);
        }

        if (!exact_files_.empty()) {
            if (auto it = exact_files_.find(norm); it != exact_files_.end()) {
                exact_candidates = it->second;
            }
        }

        if (!dir_mounts_.empty()) {
            auto collect_bucket = [&](const std::string& prefix, size_t rel_offset) {
                auto it = dir_mounts_.find(prefix);
                if (it == dir_mounts_.end()) return;
                for (const auto& e : it->second) {
                    dir_candidates.push_back(DirCandidate{e, rel_offset});
                }
            };
            const bool root_only = (dir_mounts_.size() == 1 && dir_mounts_.contains(""));
            if (!root_only) {
                std::string prefix_buf;
                size_t pos = norm.rfind('/');
                while (pos != std::string::npos) {
                    prefix_buf.assign(norm.data(), pos);
                    collect_bucket(prefix_buf, pos + 1);
                    if (pos == 0) break;
                    pos = norm.rfind('/', pos - 1);
                }
            }
            static const std::string kEmptyPrefix;
            collect_bucket(kEmptyPrefix, 0);
        }

        if (allow_rewrite_rules && !rewrite_rules_.empty() && !is_protected_rewrite_path(norm)) {
            for (const auto& rule : rewrite_rules_) {
                if (!rule.scene_filters.empty()) {
                    if (scene_snap.empty() ||
                        std::find(rule.scene_filters.begin(), rule.scene_filters.end(), scene_snap) ==
                            rule.scene_filters.end()) {
                        continue;
                    }
                }
                if (!rule_matches_path(rule, norm)) continue;
                if (rule.is_virtual_alias && rule.target == norm) continue;
                rewrite_candidates.push_back(rule);
            }
        }
    }

    // All host filesystem I/O executes completely outside table_mutex_ and scene_mutex_.
    const MountEntry* best_entry = nullptr;
    std::string best_host_path;

    for (const auto& e : exact_candidates) {
        if (e.is_virtual_alias || !storage_ || storage_->file_exists(e.host_path)) {
            best_entry = &e;
            best_host_path = e.host_path;
            break;
        }
    }

    std::string candidate;
    for (const auto& dc : dir_candidates) {
        if (best_entry && !entry_beats(dc.entry, *best_entry)) continue;
        const std::string_view rel = std::string_view(norm).substr(dc.rel_offset);
        if (dir_mount_has_file(dc.entry, rel, candidate)) {
            best_entry = &dc.entry;
            best_host_path = std::move(candidate);
        }
    }

    std::optional<VfsResolution> result;
    for (const auto& rule : rewrite_candidates) {
        if (best_entry && rule.priority <= best_entry->priority) break;
        if (!rule.is_virtual_alias && storage_ && !storage_->file_exists(rule.target)) continue;
        result = VfsResolution{rule.target, rule.mod_id, rule.priority, rule.is_virtual_alias};
        break;
    }

    if (!result && best_entry) {
        result = VfsResolution{std::move(best_host_path), best_entry->mod_id, best_entry->priority,
                               best_entry->is_virtual_alias};
    }

    // Never cache positive or negative resolutions when a matching dynamic_host_dir mount
    // is in scope, since files inside dynamic host directories can be created, replaced,
    // or deleted on disk without changing mount_generation_.
    const bool cacheable = !has_dynamic_dir;
    if (cacheable && mount_generation_.load(std::memory_order_acquire) == mgen &&
        (sgen == 0u || scene_generation_.load(std::memory_order_acquire) == sgen)) {
        std::unique_lock cache_lock(cache_mutex_);
        if (resolve_cache.mount_gen != mgen || resolve_cache.scene_gen != sgen) {
            resolve_cache.clear();
            resolve_cache.mount_gen = mgen;
            resolve_cache.scene_gen = sgen;
        } else if (resolve_cache.current.size() >= kResolveGenCapacity) {
            resolve_cache.prev = std::move(resolve_cache.current);
            resolve_cache.current.clear();
        }
        resolve_cache.current.insert_or_assign(norm, result);
    }
    return result;
}

size_t VirtualFileSystem::mount_count() const {
    std::shared_lock lock(table_mutex_);
    return total_mounts_;
}

size_t VirtualFileSystem::rewrite_rule_count() const {
    std::shared_lock lock(table_mutex_);
    return rewrite_rules_.size();
}

bool VirtualFileSystem::owner_matches_scope_public(std::string_view entry_owner,
                                                   std::string_view target_owner) noexcept {
    return owner_matches_scope(entry_owner, target_owner);
}

size_t VirtualFileSystem::invalidate_scope(std::string_view mod_id,
                                           std::string_view scope,
                                           bool unmount,
                                           bool clear_rewrites) {
    size_t removed = 0;
    if (!mod_id.empty()) {
        std::string owner(mod_id);
        if (!scope.empty()) {
            if (!is_valid_scope(scope)) return 0;
            owner += ":";
            owner += scope;
        }
        if (unmount) {
            const size_t before_m = mount_count();
            const size_t before_r = rewrite_rule_count();
            unmount_mod(owner);
            const size_t after_m = mount_count();
            const size_t after_r = rewrite_rule_count();
            if (before_m > after_m) removed += (before_m - after_m);
            if (before_r > after_r) removed += (before_r - after_r);
        } else if (clear_rewrites) {
            removed += clear_rewrite_scope(owner);
        }
    }
    mount_generation_.fetch_add(1, std::memory_order_release);
    clear_caches();
    notify_mutated();
    return removed;
}

VfsAssetDescription VirtualFileSystem::describe_asset(std::string_view raw_game_path,
                                                      bool allow_rewrite_rules) const {
    VfsAssetDescription desc{};
    desc.mount_generation = mount_generation_.load(std::memory_order_acquire);
    const auto norm = normalize_virtual_path(raw_game_path);
    if (!norm) return desc;
    desc.virtual_path = *norm;

    std::string scene_snap;
    {
        std::lock_guard slock(scene_mutex_);
        scene_snap = active_scene_;
    }
    desc.active_scene = scene_snap;

    struct DirCandidate {
        MountEntry entry;
        size_t rel_offset = 0;
    };

    std::vector<MountEntry> exact_candidates;
    std::vector<DirCandidate> dir_candidates;
    std::vector<RewriteRuleEntry> rewrite_candidates;

    {
        std::shared_lock lock(table_mutex_);
        desc.mount_generation = mount_generation_.load(std::memory_order_acquire);
        if (!exact_files_.empty()) {
            if (auto it = exact_files_.find(*norm); it != exact_files_.end()) {
                exact_candidates = it->second;
            }
        }
        if (!dir_mounts_.empty()) {
            auto collect_bucket = [&](const std::string& prefix, size_t rel_offset) {
                auto it = dir_mounts_.find(prefix);
                if (it == dir_mounts_.end()) return;
                for (const auto& e : it->second) {
                    dir_candidates.push_back(DirCandidate{e, rel_offset});
                }
            };
            const bool root_only = (dir_mounts_.size() == 1 && dir_mounts_.contains(""));
            if (!root_only) {
                std::string prefix_buf;
                size_t pos = norm->rfind('/');
                while (pos != std::string::npos) {
                    prefix_buf.assign(norm->data(), pos);
                    collect_bucket(prefix_buf, pos + 1);
                    if (pos == 0) break;
                    pos = norm->rfind('/', pos - 1);
                }
            }
            static const std::string kEmptyPrefix;
            collect_bucket(kEmptyPrefix, 0);
        }
        if (allow_rewrite_rules && !rewrite_rules_.empty() && !is_protected_rewrite_path(*norm)) {
            for (const auto& rule : rewrite_rules_) {
                if (!rule.scene_filters.empty()) {
                    if (scene_snap.empty() ||
                        std::find(rule.scene_filters.begin(), rule.scene_filters.end(), scene_snap) ==
                            rule.scene_filters.end()) {
                        continue;
                    }
                }
                if (!rule_matches_path(rule, *norm)) continue;
                if (rule.is_virtual_alias && rule.target == *norm) continue;
                rewrite_candidates.push_back(rule);
            }
        }
    }

    auto extract_scope = [](std::string_view owner) -> std::string {
        const size_t colon = owner.find(':');
        if (colon == std::string_view::npos || colon + 1 >= owner.size()) return {};
        return std::string(owner.substr(colon + 1));
    };

    const MountEntry* best_entry = nullptr;
    std::string best_host_path;
    uint32_t matching_layers = 0;

    for (const auto& e : exact_candidates) {
        if (e.is_virtual_alias || !storage_ || storage_->file_exists(e.host_path)) {
            ++matching_layers;
            if (!best_entry) {
                best_entry = &e;
                best_host_path = e.host_path;
            }
        }
    }

    std::string candidate;
    for (const auto& dc : dir_candidates) {
        const std::string_view rel = std::string_view(*norm).substr(dc.rel_offset);
        if (dir_mount_has_file(dc.entry, rel, candidate)) {
            ++matching_layers;
            if (!best_entry || entry_beats(dc.entry, *best_entry)) {
                best_entry = &dc.entry;
                best_host_path = candidate;
            }
        }
    }

    const RewriteRuleEntry* winning_rule = nullptr;
    for (const auto& rule : rewrite_candidates) {
        if (!rule.is_virtual_alias && storage_ && !storage_->file_exists(rule.target)) continue;
        ++matching_layers;
        if (!winning_rule && (!best_entry || rule.priority > best_entry->priority)) {
            winning_rule = &rule;
        }
    }

    desc.layer_count = matching_layers;
    if (winning_rule) {
        desc.exists = true;
        desc.is_override = true;
        desc.source = VfsAssetSource::RewriteRule;
        desc.owner_mod_id = winning_rule->mod_id;
        desc.scope = extract_scope(winning_rule->mod_id);
        desc.priority = winning_rule->priority;
        desc.is_virtual_alias = winning_rule->is_virtual_alias;
        if (winning_rule->is_virtual_alias) {
            desc.virtual_target = winning_rule->target;
            if (auto hopped = resolve_normalized(winning_rule->target, false);
                hopped && !hopped->is_virtual_alias) {
                desc.host_path = hopped->host_path;
            }
        } else {
            desc.host_path = winning_rule->target;
        }
    } else if (best_entry) {
        desc.exists = true;
        desc.is_override = true;
        desc.source = best_entry->is_directory ? VfsAssetSource::DirectoryMount : VfsAssetSource::ExactFile;
        desc.owner_mod_id = best_entry->mod_id;
        desc.scope = extract_scope(best_entry->mod_id);
        desc.priority = best_entry->priority;
        desc.is_virtual_alias = best_entry->is_virtual_alias;
        if (best_entry->is_virtual_alias) {
            desc.virtual_target = best_host_path;
            if (auto hopped = resolve_normalized(best_host_path, false);
                hopped && !hopped->is_virtual_alias) {
                desc.host_path = hopped->host_path;
            }
        } else {
            desc.host_path = std::move(best_host_path);
        }
    } else {
        // Check APK/bundle lister if configured.
        VfsApkAssetLister lister;
        {
            std::lock_guard lock(callback_mutex_);
            lister = apk_asset_lister_;
        }
        if (lister) {
            const size_t slash = norm->rfind('/');
            const std::string_view dir_prefix = (slash == std::string::npos) ? std::string_view{} : std::string_view(*norm).substr(0, slash);
            bool found_in_apk = false;
            lister(dir_prefix, false, [&](std::string_view item) -> bool {
                if (auto n = normalize_virtual_path(item); n && *n == *norm) {
                    found_in_apk = true;
                    return false;
                }
                return true;
            });
            if (found_in_apk) {
                desc.exists = true;
                desc.source = VfsAssetSource::ApkOrBase;
            }
        }
    }

    if (!desc.host_path.empty()) {
        std::error_code ec;
        const auto hp = path_from_utf8(desc.host_path);
        if (std::filesystem::is_regular_file(hp, ec) && !ec) {
            const auto fsz = std::filesystem::file_size(hp, ec);
            if (!ec) desc.size_bytes = fsz;
            ec.clear();
            const auto ftime = std::filesystem::last_write_time(hp, ec);
            if (!ec) {
                const auto sys_now = std::chrono::system_clock::now();
                const auto file_now = std::filesystem::file_time_type::clock::now();
                const auto adjusted = std::chrono::time_point_cast<std::chrono::milliseconds>(
                    ftime - file_now + sys_now);
                desc.mtime_ms = adjusted.time_since_epoch().count();
            }
        }
    }
    return desc;
}

} // namespace ark::core
