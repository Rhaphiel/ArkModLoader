#pragma once

#include <atomic>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>

#include "ark/core/hal.hpp"
#include "storage_service/mod_storage_port.hpp"

namespace ark::runtime {

/**
 * Sandboxed per-mod persistent key-value storage.
 */
class ModStorageService : public IModStoragePort {
public:
    explicit ModStorageService(std::string storage_root, core::ILogger* logger = nullptr);
    ~ModStorageService() override = default;

    static bool is_valid_mod_id(std::string_view mod_id) noexcept;
    static bool is_valid_key(std::string_view key) noexcept;

    bool set_string(std::string_view mod_id, std::string_view key, std::string_view value) override;
    [[nodiscard]] std::optional<std::string> get_string(std::string_view mod_id,
                                                        std::string_view key) const override;

    bool set_number(std::string_view mod_id, std::string_view key, double value) override;
    [[nodiscard]] std::optional<double> get_number(std::string_view mod_id,
                                                   std::string_view key) const override;

    bool set_bool(std::string_view mod_id, std::string_view key, bool value) override;
    [[nodiscard]] std::optional<bool> get_bool(std::string_view mod_id,
                                               std::string_view key) const override;

    bool remove_key(std::string_view mod_id, std::string_view key) override;
    bool clear_mod(std::string_view mod_id) override;
    [[nodiscard]] std::unordered_map<std::string, std::string> list_entries(std::string_view mod_id) const override;

    bool save_mod(std::string_view mod_id) override;
    bool load_mod(std::string_view mod_id) override;
    bool save_all() override;
    void invalidate_cache() override;
    void set_writes_paused(bool paused) override;
    [[nodiscard]] bool writes_paused() const override;

    [[nodiscard]] std::string mod_files_root(std::string_view mod_id) const override;
    [[nodiscard]] std::optional<ModStorageDirStats> dir_stats(std::string_view mod_id,
                                                              std::string_view rel_dir = {}) const override;
    [[nodiscard]] std::vector<ModStorageFileEntry> list_files(std::string_view mod_id,
                                                              std::string_view rel_dir = {}) const override;
    [[nodiscard]] std::optional<std::string> read_file(std::string_view mod_id,
                                                       std::string_view rel_path,
                                                       size_t max_bytes = 16u * 1024u * 1024u,
                                                       std::string* out_error = nullptr) const override;
    bool write_file(std::string_view mod_id,
                    std::string_view rel_path,
                    std::string_view data,
                    std::string* out_error = nullptr) override;
    bool delete_file(std::string_view mod_id,
                     std::string_view rel_path,
                     std::string* out_error = nullptr) override;
    bool clear_dir(std::string_view mod_id,
                   std::string_view rel_dir = {},
                   std::string* out_error = nullptr) override;

    [[nodiscard]] std::string file_path_for(std::string_view mod_id) const;

private:
    enum class LoadState { Unloaded, Loaded, Failed };

    struct ModBucket {
        LoadState state = LoadState::Unloaded;
        bool dirty = false;
        std::unordered_map<std::string, std::string> entries;
    };

    [[nodiscard]] bool ensure_loaded_locked(const std::string& mod_id, ModBucket& bucket) const;
    bool flush_bucket_locked(const std::string& mod_id, ModBucket& bucket) const;

    std::string root_;
    core::ILogger* logger_ = nullptr;
    mutable std::mutex mutex_;
    std::atomic<bool> writes_paused_{false};
    mutable std::unordered_map<std::string, ModBucket> buckets_;
};

} // namespace ark::runtime
