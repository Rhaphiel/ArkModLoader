#pragma once

#include <cstdint>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace ark::runtime {

enum class CatalogRecordKind { Song, Pack };

struct CatalogDifficulty {
    int32_t rating_class = 0; /* 0=PST, 1=PRS, 2=FTR, 3=BYD, 4=ETR */
    int32_t rating_class_alias = 0; /* 1=INS (Inscribed) when rating_class==3 */
    std::string chart_designer;
    std::string jacket_designer;
    int32_t rating = 0;
    bool rating_plus = false;
    bool jacket_override = false;
    bool audio_override = false;
    std::string title_override;
    std::string bpm_override;
    std::string bg;
    std::string bg_inverse;
    std::unordered_map<std::string, std::string> title_localized;
    std::string artist;
    std::string jacket_night;
    int64_t date = 0;
    std::string version;
    std::string hidden_until;
};

struct CatalogSong {
    std::string id;
    std::unordered_map<std::string, std::string> title_localized;
    std::string artist;
    std::string bpm;
    double bpm_base = 0.0;
    std::string pack_id;      /* JSON field "set" */
    int32_t side = 0;         /* 0=Light, 1=Conflict, 2=Colorless, 3=Lephon, 4=Konzetsu */
    std::string bg;
    std::string bg_inverse;
    std::string bg_day;
    std::string bg_night;
    std::unordered_map<std::string, std::string> source_localized;
    std::unordered_map<std::string, std::vector<std::string>> search_title;
    std::unordered_map<std::string, std::vector<std::string>> search_artist;
    bool remote_dl = false;
    bool world_unlock = false;
    bool byd_local_unlock = false;
    bool no_stream = false;
    int64_t date = 0;
    std::string version;
    int32_t audio_preview = 0;
    int32_t audio_preview_end = 0;
    bool is_custom = false;
    std::vector<CatalogDifficulty> difficulties;

    [[nodiscard]] std::string display_title(std::string_view lang = "en") const;
};

struct CatalogPack {
    std::string id;
    std::unordered_map<std::string, std::string> name_localized;
    std::unordered_map<std::string, std::string> description_localized;
    std::string pack_parent;
    std::string section;
    std::string img;
    bool cutout_pack_image = false;
    bool is_extend_pack = false;
    int32_t plus_character = -1;
    std::string custom_category;
    bool custom_banner = false;
    bool is_custom = false;
    std::vector<std::string> song_ids;

    [[nodiscard]] std::string display_name(std::string_view lang = "en") const;
};

struct CatalogBgResolveOptions {
    bool prefer_inverse = false;
    bool night = false;
    std::string resolution = "1080";
};

struct CatalogCustomCategory {
    std::string id;
    std::string owner_mod_id;
    std::unordered_map<std::string, std::string> title_localized;
    std::string title_fallback;
    int32_t order = 0;
    std::string accent_color;
    std::string icon_path;
};

struct CatalogSongFilter {
    std::string pack_id;
    std::optional<int32_t> side;
    std::optional<int32_t> min_rating;
    std::optional<int32_t> max_rating;
    std::string query;        /* Case-insensitive substring on id, title, artist */
    bool custom_only = false;
};

/**
 * Narrow Pure-Virtual Service Port for Song/Pack Catalog & Custom Unlocks (`catalog`).
 */
class ICatalogPort {
public:
    static constexpr std::string_view kPortName = "ICatalogPort";

    virtual ~ICatalogPort() = default;

    virtual bool reload() = 0;
    [[nodiscard]] virtual std::optional<std::string> read_record_json(CatalogRecordKind kind,
                                                                    std::string_view id) const = 0;
    [[nodiscard]] virtual bool is_loaded() const = 0;
    virtual void upsert_live_record(CatalogRecordKind /*kind*/,
                                    std::string_view /*id*/,
                                    std::string_view /*normalized_json*/,
                                    std::string_view /*owner_mod_id*/ = {},
                                    std::string_view /*custom_category*/ = {}) {}
    virtual void remove_live_record(CatalogRecordKind /*kind*/, std::string_view /*id*/) {}
    virtual void clear_live_records() {}
    [[nodiscard]] virtual uint64_t catalog_revision() const { return 0; }
    [[nodiscard]] virtual std::vector<CatalogPack> list_packs() const = 0;
    [[nodiscard]] virtual std::optional<CatalogPack> get_pack(std::string_view pack_id) const = 0;
    [[nodiscard]] virtual std::vector<CatalogSong> list_songs(const CatalogSongFilter& filter = {}) const = 0;
    [[nodiscard]] virtual std::optional<CatalogSong> get_song(std::string_view song_id) const = 0;
    [[nodiscard]] virtual std::optional<CatalogSong> get_local_custom_song(std::string_view song_id) const = 0;
    [[nodiscard]] virtual std::optional<std::set<std::string>> list_original_song_ids() const = 0;
    [[nodiscard]] virtual std::optional<std::set<std::string>> list_original_pack_ids() const {
        return std::nullopt;
    }

    [[nodiscard]] virtual std::string get_chart_path(std::string_view song_id, int32_t rating_class) const = 0;
    [[nodiscard]] virtual std::string get_jacket_path(std::string_view song_id, int32_t rating_class = -1) const = 0;
    [[nodiscard]] virtual std::string get_audio_path(std::string_view song_id, int32_t rating_class = -1) const = 0;
    [[nodiscard]] virtual std::optional<std::string> resolve_bg_path(
        std::string_view /*song_id*/,
        int32_t /*rating_class*/ = -1,
        const CatalogBgResolveOptions& /*opts*/ = {}) const {
        return std::nullopt;
    }
    [[nodiscard]] virtual std::optional<std::string> read_aff(std::string_view song_id, int32_t rating_class) const = 0;

    virtual bool define_custom_category(CatalogCustomCategory /*cat*/, std::string* /*out_error*/ = nullptr) {
        return false;
    }
    virtual bool remove_custom_category(std::string_view /*owner_mod_id*/, std::string_view /*category_id*/) {
        return false;
    }
    [[nodiscard]] virtual std::vector<CatalogCustomCategory> list_custom_categories() const { return {}; }
    virtual bool set_custom_pack_category(std::string_view /*pack_id*/, std::string_view /*category_id*/) {
        return false;
    }

    virtual bool record_play_progress(std::string_view played_song_id, int32_t score, bool cleared,
                                      int32_t difficulty = -1, std::string_view owner = {}) = 0;
    [[nodiscard]] virtual bool evaluate_chart_unlocked(std::string_view song_id, int32_t difficulty,
                                                       std::string* out_hint = nullptr) const = 0;
    [[nodiscard]] bool evaluate_song_unlocked(std::string_view song_id, std::string* out_hint = nullptr) const {
        return evaluate_chart_unlocked(song_id, -1, out_hint);
    }
};

} // namespace ark::runtime
