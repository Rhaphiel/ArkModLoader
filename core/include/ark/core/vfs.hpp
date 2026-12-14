#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "ark/core/hal.hpp"

namespace ark::core {

struct VfsResolution {
    std::string host_path;
    std::string owner_mod_id;
    int32_t priority = 0;
    bool is_virtual_alias = false;
};

enum class VfsAssetSource : uint8_t {
    Missing = 0,
    ExactFile = 1,
    DirectoryMount = 2,
    RewriteRule = 3,
    ApkOrBase = 4,
};

struct VfsAssetDescription {
    bool exists = false;
    std::string virtual_path;
    VfsAssetSource source = VfsAssetSource::Missing;
    std::string owner_mod_id;
    std::string scope;
    std::string host_path;
    std::string virtual_target;
    int32_t priority = 0;
    uint32_t layer_count = 0;
    uint64_t mount_generation = 0;
    uint64_t size_bytes = 0;
    int64_t mtime_ms = 0;
    bool is_override = false;
    bool is_virtual_alias = false;
    std::string active_scene;
};

struct VfsMountOptions {
    bool dynamic_host_dir = false;
};

enum class VfsRewriteMatchMode : uint8_t {
    Exact  = 0,
    Prefix = 1,
    Glob   = 2,
};

struct VfsRewriteRuleSpec {
    std::string mod_id;
    int32_t priority = 0;
    VfsRewriteMatchMode match_mode = VfsRewriteMatchMode::Glob;
    std::string pattern;
    std::string target;
    std::vector<std::string> excludes;
    std::vector<std::string> scene_filters;
};

struct VfsListOptions {
    bool recursive = false;
    bool include_apk = true;
    bool include_vfs = true;
    std::vector<std::string> extensions;
    size_t limit = 2048;
};

using VfsApkAssetLister = std::function<void(
    std::string_view prefix,
    bool recursive,
    const std::function<bool(std::string_view)>& visitor)>;

/**
 * Thread-safe, priority-layered Virtual File System for asset/texture/chart/audio/locale overlays.
 *
 * Mount/rewrite tables are indexed by virtual path/prefix and owner for O(1) mutation and O(depth)
 * lookup; `resolve()` and `list_assets()` gather only matching candidates under a brief shared lock
 * and perform all host directory/stat I/O completely outside mount and scene locks, paired with
 * two-generation caches to avoid full-clear hit-rate cliffs (WP-2.8.0-C).
 */
class VirtualFileSystem {
public:
    explicit VirtualFileSystem(const IStorageProvider* storage = nullptr);

    [[nodiscard]] static std::optional<std::string> normalize_virtual_path(std::string_view raw_path);
    [[nodiscard]] static bool is_protected_rewrite_path(std::string_view canonical_path) noexcept;
    [[nodiscard]] static bool glob_match(std::string_view pattern, std::string_view text) noexcept;
    [[nodiscard]] static bool is_valid_scope(std::string_view scope) noexcept;

    void set_mutation_callback(std::function<void()> cb);

    bool mount_file(std::string mod_id, int32_t priority,
                    std::string_view virtual_path, std::string host_file_path);

    bool mount_directory(std::string mod_id, int32_t priority,
                         std::string_view virtual_prefix, std::string host_dir_path);
    bool mount_directory(std::string mod_id, int32_t priority,
                         std::string_view virtual_prefix, std::string host_dir_path,
                         VfsMountOptions opts);

    bool mount_file_scoped(std::string_view mod_id, std::string_view scope, int32_t priority,
                           std::string_view virtual_path, std::string host_file_path);
    bool mount_dir_scoped(std::string_view mod_id, std::string_view scope, int32_t priority,
                          std::string_view virtual_prefix, std::string host_dir_path);
    bool mount_dir_scoped(std::string_view mod_id, std::string_view scope, int32_t priority,
                          std::string_view virtual_prefix, std::string host_dir_path,
                          VfsMountOptions opts);
    bool unmount_scoped(std::string_view mod_id, std::string_view scope);

    bool unmount_directory(std::string_view mod_id, std::string_view virtual_prefix);

    uint64_t add_rewrite_rule(VfsRewriteRuleSpec spec, std::string* out_error = nullptr);
    std::optional<uint64_t> add_rewrite_rule_scoped(std::string_view mod_id, std::string_view scope,
                                                    VfsRewriteRuleSpec spec, std::string* out_error = nullptr);
    bool remove_rewrite_rule(std::string_view mod_id, uint64_t rule_id);
    size_t clear_rewrite_scope(std::string_view owner_or_mod_id);
    size_t clear_rewrite_scope_for_mod(std::string_view mod_id, std::string_view scope = {});

    void set_active_scene(std::string_view scene_name);
    [[nodiscard]] std::string active_scene() const;

    void set_apk_asset_lister(VfsApkAssetLister lister);
    [[nodiscard]] std::vector<std::string> list_assets(std::string_view virtual_prefix,
                                                       const VfsListOptions& opts = {}) const;

    void unmount_mod(std::string_view mod_id);
    void clear();
    void invalidate_caches() const;
    size_t invalidate_scope(std::string_view mod_id,
                            std::string_view scope = {},
                            bool unmount = false,
                            bool clear_rewrites = false);

    [[nodiscard]] std::optional<VfsResolution> resolve(std::string_view raw_game_path,
                                                       bool allow_rewrite_rules = true) const;
    [[nodiscard]] std::optional<VfsResolution> resolve_normalized(const std::string& canonical_path,
                                                                  bool allow_rewrite_rules = true) const;
    [[nodiscard]] VfsAssetDescription describe_asset(std::string_view raw_game_path,
                                                     bool allow_rewrite_rules = true) const;
    [[nodiscard]] static bool owner_matches_scope_public(std::string_view entry_owner,
                                                         std::string_view target_owner) noexcept;

    [[nodiscard]] size_t mount_count() const;
    [[nodiscard]] size_t rewrite_rule_count() const;
    [[nodiscard]] uint64_t mount_generation() const noexcept {
        return mount_generation_.load(std::memory_order_acquire);
    }

private:
    struct MountEntry {
        std::string mod_id;
        int32_t priority = 0;
        uint64_t sequence = 0;
        bool is_directory = false;
        bool is_virtual_alias = false;
        bool host_dir_exists_on_disk = false;
        bool dynamic_host_dir = false;
        std::string virtual_path;
        std::string host_path;
    };

    struct RewriteRuleEntry {
        uint64_t id = 0;
        std::string mod_id;
        int32_t priority = 0;
        uint64_t sequence = 0;
        VfsRewriteMatchMode match_mode = VfsRewriteMatchMode::Glob;
        bool is_virtual_alias = false;
        bool is_double_star_suffix = false;
        std::string pattern;
        std::string suffix_literal;
        std::string target;
        std::vector<std::string> excludes;
        std::vector<std::string> scene_filters;
    };

    struct OwnerKey {
        bool is_directory = false;
        std::string key;
    };

    struct DirIndexEntry {
        bool exists = false;
        std::unordered_set<std::string> files;
    };

    struct TwoGenResolveCache {
        uint64_t mount_gen = 0;
        uint64_t scene_gen = 0;
        std::unordered_map<std::string, std::optional<VfsResolution>> current;
        std::unordered_map<std::string, std::optional<VfsResolution>> prev;

        void clear() noexcept {
            current.clear();
            prev.clear();
        }
    };

    static bool entry_beats(const MountEntry& a, const MountEntry& b) noexcept;
    static void insert_sorted(std::vector<MountEntry>& bucket, MountEntry entry);
    static bool rule_matches_path(const RewriteRuleEntry& rule, std::string_view canonical_path) noexcept;
    static bool owner_matches_scope(std::string_view entry_owner, std::string_view target_owner) noexcept;

    bool dir_mount_has_file(const MountEntry& entry, std::string_view rel, std::string& out_candidate) const;
    void clear_caches() const;
    void notify_mutated() const;

    const IStorageProvider* storage_ = nullptr;

    mutable std::shared_mutex table_mutex_;
    std::unordered_map<std::string, std::vector<MountEntry>> exact_files_;
    std::unordered_map<std::string, std::vector<MountEntry>> dir_mounts_;
    std::unordered_map<std::string, std::vector<OwnerKey>> owner_mounts_;
    std::vector<RewriteRuleEntry> rewrite_rules_;
    size_t total_mounts_ = 0;
    size_t scene_filtered_rule_count_ = 0;
    size_t dynamic_dir_mount_count_ = 0;
    std::atomic<uint64_t> mount_generation_{1};
    std::atomic<bool> has_scene_filtered_rules_{false};
    uint64_t next_seq_ = 1;
    uint64_t next_rule_id_ = 1;

    mutable std::mutex scene_mutex_;
    std::string active_scene_;
    std::atomic<uint64_t> scene_generation_{1};

    mutable std::mutex callback_mutex_;
    std::function<void()> on_mutated_;
    VfsApkAssetLister apk_asset_lister_;

    mutable std::shared_mutex cache_mutex_;
    mutable std::unordered_map<std::string, DirIndexEntry> dir_index_current_;
    mutable std::unordered_map<std::string, DirIndexEntry> dir_index_prev_;
    mutable TwoGenResolveCache resolve_cache_rewrites_;
    mutable TwoGenResolveCache resolve_cache_direct_;
};

} // namespace ark::core
