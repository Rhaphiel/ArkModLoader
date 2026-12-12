#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace ark::runtime {

struct ModStorageDirStats {
    uint32_t file_count = 0;
    uint64_t total_bytes = 0;
};

struct ModStorageFileEntry {
    std::string rel_path;
    uint64_t size_bytes = 0;
    bool is_dir = false;
};

/**
 * Narrow Pure-Virtual Service Port for Sandboxed Per-Mod KV & Private File Storage (`storage`).
 */
class IModStoragePort {
public:
    static constexpr std::string_view kPortName = "IModStoragePort";

    virtual ~IModStoragePort() = default;

    virtual bool set_string(std::string_view mod_id, std::string_view key, std::string_view value) = 0;
    [[nodiscard]] virtual std::optional<std::string> get_string(std::string_view mod_id,
                                                                std::string_view key) const = 0;

    virtual bool set_number(std::string_view mod_id, std::string_view key, double value) = 0;
    [[nodiscard]] virtual std::optional<double> get_number(std::string_view mod_id,
                                                           std::string_view key) const = 0;

    virtual bool set_bool(std::string_view mod_id, std::string_view key, bool value) = 0;
    [[nodiscard]] virtual std::optional<bool> get_bool(std::string_view mod_id,
                                                       std::string_view key) const = 0;

    virtual bool remove_key(std::string_view mod_id, std::string_view key) = 0;
    virtual bool clear_mod(std::string_view mod_id) = 0;
    [[nodiscard]] virtual std::unordered_map<std::string, std::string> list_entries(std::string_view mod_id) const = 0;

    virtual bool save_mod(std::string_view mod_id) = 0;
    virtual bool load_mod(std::string_view mod_id) = 0;
    virtual bool save_all() = 0;
    virtual void invalidate_cache() {}
    virtual void set_writes_paused(bool /*paused*/) {}
    [[nodiscard]] virtual bool writes_paused() const { return false; }

    /* Jailed per-mod private file/cache storage (<storage_root>/<mod_id>/files/) */
    [[nodiscard]] virtual std::string mod_files_root(std::string_view mod_id) const = 0;
    [[nodiscard]] virtual std::optional<ModStorageDirStats> dir_stats(std::string_view mod_id,
                                                                      std::string_view rel_dir = {}) const = 0;
    [[nodiscard]] virtual std::vector<ModStorageFileEntry> list_files(std::string_view mod_id,
                                                                      std::string_view rel_dir = {}) const = 0;
    [[nodiscard]] virtual std::optional<std::string> read_file(std::string_view mod_id,
                                                               std::string_view rel_path,
                                                               size_t max_bytes = 16u * 1024u * 1024u,
                                                               std::string* out_error = nullptr) const = 0;
    virtual bool write_file(std::string_view mod_id,
                            std::string_view rel_path,
                            std::string_view data,
                            std::string* out_error = nullptr) = 0;
    virtual bool delete_file(std::string_view mod_id,
                             std::string_view rel_path,
                             std::string* out_error = nullptr) = 0;
    virtual bool clear_dir(std::string_view mod_id,
                           std::string_view rel_dir = {},
                           std::string* out_error = nullptr) = 0;
};

[[nodiscard]] bool is_valid_storage_mod_id(std::string_view mod_id) noexcept;
[[nodiscard]] bool is_valid_storage_key(std::string_view key) noexcept;

} // namespace ark::runtime
