#pragma once

#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "ark/core/hal.hpp"
#include "chart_service/aff_document.hpp"
#include "chart_service/catalog_port.hpp"
#include "chart_service/custom_chart_service.hpp"
#include "storage_service/mod_storage_port.hpp"

namespace ark::runtime {

struct CustomUnlockRule {
    std::string id;
    std::string owner_mod_id;
    std::string song_id;      /* MUST be a custom/sandbox song (official IDs rejected) */
    std::string title;
    std::string hint;
    std::string condition_type; /* "manual" | "min_score" | "play_count" | "clear_song" */
    std::string target_song_id;
    int32_t min_score = 0;
    int32_t required_plays = 1;
    int32_t rating_class = -1;        // -1 applies to the entire song
    int32_t target_rating_class = -1; // -1 accepts progress on any difficulty
};

struct CustomUnlockState {
    CustomUnlockRule rule;
    bool unlocked = false;
    int32_t progress_plays = 0;
    int32_t best_score = 0;
};

/**
 * Runtime Song/Pack/Custom-Unlock Catalog & AFF Access Service.
 *
 * Parses the effective VFS-layered `songs/packlist` and `songs/songlist` (base + custom charts),
 * provides fast indexed query & filtering for SongSelect takeover mods (Example 1) and chart
 * tooling (Example 7), and manages sandbox-only custom unlock rules.
 */
class CatalogService : public ICatalogPort {
public:
    using AssetReaderFn = std::function<std::optional<std::string>(std::string_view vpath)>;

    CatalogService(CustomChartService* custom_charts = nullptr,
                   IModStoragePort* storage = nullptr,
                   core::ILogger* logger = nullptr);
    ~CatalogService() override = default;

    void set_asset_reader(AssetReaderFn reader);
    void set_original_asset_reader(AssetReaderFn reader);
    void set_sandbox_mode(ArkSandboxMode mode) noexcept;

    /* Reloads and indexes packs & songs from asset reader + CustomChartService entries. */
    bool reload() override;
    [[nodiscard]] bool is_loaded() const override;
    void upsert_live_record(CatalogRecordKind kind,
                            std::string_view id,
                            std::string_view normalized_json,
                            std::string_view owner_mod_id = {},
                            std::string_view custom_category = {}) override;
    void remove_live_record(CatalogRecordKind kind, std::string_view id) override;
    void clear_live_records() override;
    [[nodiscard]] uint64_t catalog_revision() const override;

    /* Pack & Song queries */
    [[nodiscard]] std::vector<CatalogPack> list_packs() const override;
    [[nodiscard]] std::optional<std::string> read_record_json(CatalogRecordKind kind,
                                                             std::string_view id) const override;
    [[nodiscard]] std::optional<CatalogPack> get_pack(std::string_view pack_id) const override;
    [[nodiscard]] std::vector<CatalogSong> list_songs(const CatalogSongFilter& filter = {}) const override;
    [[nodiscard]] std::optional<CatalogSong> get_song(std::string_view song_id) const override;
    [[nodiscard]] std::optional<CatalogSong> get_local_custom_song(std::string_view song_id) const override;
    [[nodiscard]] std::optional<std::set<std::string>> list_original_song_ids() const override;
    [[nodiscard]] std::optional<std::set<std::string>> list_original_pack_ids() const override;

    /* Canonical asset paths honoring jacketOverride / audioOverride / bg metadata */
    [[nodiscard]] std::string get_chart_path(std::string_view song_id, int32_t rating_class) const override;
    [[nodiscard]] std::string get_jacket_path(std::string_view song_id, int32_t rating_class = -1) const override;
    [[nodiscard]] std::string get_audio_path(std::string_view song_id, int32_t rating_class = -1) const override;
    [[nodiscard]] std::optional<std::string> resolve_bg_path(
        std::string_view song_id,
        int32_t rating_class = -1,
        const CatalogBgResolveOptions& opts = {}) const override;

    /* Custom category metadata for custom packs (isolated from official sections) */
    bool define_custom_category(CatalogCustomCategory cat, std::string* out_error = nullptr) override;
    bool remove_custom_category(std::string_view owner_mod_id, std::string_view category_id) override;
    [[nodiscard]] std::vector<CatalogCustomCategory> list_custom_categories() const override;
    bool set_custom_pack_category(std::string_view pack_id, std::string_view category_id) override;

    /* Reads & optionally parses a chart's .aff via asset reader */
    [[nodiscard]] std::optional<std::string> read_aff(std::string_view song_id, int32_t rating_class) const override;
    [[nodiscard]] std::optional<AffDocument> load_aff_document(std::string_view song_id,
                                                               int32_t rating_class,
                                                               std::vector<std::string>* out_warnings = nullptr) const;

    /* Custom/sandbox-only unlock rules (STRICTLY rejects official song IDs) */
    bool register_unlock_rule(CustomUnlockRule rule, std::string* out_error = nullptr);
    void unregister_mod(std::string_view mod_id);
    bool remove_unlock_rule(std::string_view owner, std::string_view rule_id);
    bool set_rule_unlocked(std::string_view rule_id, bool unlocked, std::string_view owner = {});
    bool record_play_progress(std::string_view played_song_id, int32_t score, bool cleared,
                              int32_t difficulty = -1, std::string_view owner = {}) override;
    [[nodiscard]] bool evaluate_chart_unlocked(std::string_view song_id, int32_t difficulty,
                                               std::string* out_hint = nullptr) const override;
    [[nodiscard]] std::vector<CustomUnlockState> list_unlock_rules() const;

private:
    bool is_allowed_custom_song_id_locked(std::string_view song_id) const;
    void ensure_loaded_locked() const;
    void load_locked() const;

    CustomChartService* custom_charts_ = nullptr;
    IModStoragePort* storage_ = nullptr;
    core::ILogger* logger_ = nullptr;

    mutable std::mutex mutex_;
    AssetReaderFn reader_;
    AssetReaderFn original_reader_;
    ArkSandboxMode sandbox_mode_ = ARK_SANDBOX_STANDARD;

    mutable bool loaded_ = false;
    mutable std::vector<CatalogPack> packs_;
    mutable std::vector<CatalogSong> songs_;
    // Keep extension fields out of the frequently copied song and pack view models.
    struct RecordIndex {
        size_t position;
        std::string json;
    };
    mutable std::unordered_map<std::string, RecordIndex> pack_index_;
    mutable std::unordered_map<std::string, RecordIndex> song_index_;
    struct LiveOverlayRecord {
        std::string id;
        std::string json;
        std::string owner_mod_id;
        std::string custom_category;
    };
    std::vector<LiveOverlayRecord> live_packs_;
    std::vector<LiveOverlayRecord> live_songs_;
    mutable uint64_t catalog_revision_ = 0;

    std::vector<CustomUnlockState> unlock_rules_;
    std::vector<CatalogCustomCategory> custom_categories_;
    std::unordered_map<std::string, std::string> custom_pack_categories_;
};

} // namespace ark::runtime
