#include "chart_service/catalog_service.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>

#include "ark/core/crypto.hpp"
#include "data/json.hpp"

namespace ark::runtime {

namespace {

using json::JsonVal;

// Bound the storage key independently of the lengths of the mod and rule IDs.
std::string unlock_key(const CustomUnlockRule& rule) {
    const auto name = rule.owner_mod_id + '\0' + rule.id;
    return "owned:" + core::crypto::sha256_hex(name.data(), name.size());
}

void persist_unlock(IModStoragePort* storage, const CustomUnlockState& st) {
    if (storage && storage->set_bool("__ark_unlocks", unlock_key(st.rule), st.unlocked)) {
        storage->save_mod("__ark_unlocks");
    }
}

void read_localized_map(const JsonVal* obj_val, std::unordered_map<std::string, std::string>& dst) {
    if (!obj_val || !obj_val->is_obj()) return;
    for (const auto& [k, v] : *obj_val->as_obj()) {
        if (v.is_str()) {
            dst[k] = v.as_str();
        }
    }
}

void read_localized_list_map(const JsonVal* obj_val,
                             std::unordered_map<std::string, std::vector<std::string>>& dst) {
    if (!obj_val || !obj_val->is_obj()) return;
    for (const auto& [k, v] : *obj_val->as_obj()) {
        if (v.is_arr()) {
            auto& bucket = dst[k];
            for (const auto& item : *v.as_arr()) {
                if (item.is_str() && !item.as_str().empty()) {
                    bucket.push_back(item.as_str());
                }
            }
        } else if (v.is_str() && !v.as_str().empty()) {
            dst[k].push_back(v.as_str());
        }
    }
}

std::string to_lower_ascii(std::string_view sv) {
    std::string out(sv);
    std::transform(out.begin(), out.end(), out.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return out;
}

std::optional<CatalogPack> parse_pack_object(const JsonVal& v, bool is_custom) {
    if (!v.is_obj()) return std::nullopt;
    const auto* id_v = v.find("id");
    if (!id_v || !id_v->is_str() || id_v->as_str().empty()) return std::nullopt;

    CatalogPack p;
    p.id = id_v->as_str();
    read_localized_map(v.find("name_localized"), p.name_localized);
    read_localized_map(v.find("description_localized"), p.description_localized);
    if (const auto* f = v.find("pack_parent")) p.pack_parent = f->as_str();
    if (const auto* f = v.find("section")) p.section = f->as_str();
    if (const auto* f = v.find("img"); f && f->is_str()) p.img = f->as_str();
    if (const auto* f = v.find("cutout_pack_image")) p.cutout_pack_image = f->as_bool();
    if (const auto* f = v.find("is_extend_pack")) p.is_extend_pack = f->as_bool();
    if (const auto* f = v.find("plus_character"); f && f->is_num()) {
        p.plus_character = static_cast<int32_t>(f->as_num());
    }
    if (const auto* f = v.find("custom_category"); f && f->is_str()) p.custom_category = f->as_str();
    if (const auto* f = v.find("custom_banner")) p.custom_banner = f->as_bool();
    p.is_custom = is_custom;
    return p;
}

std::optional<CatalogSong> parse_song_object(const JsonVal& v, bool is_custom) {
    if (!v.is_obj()) return std::nullopt;
    const auto* id_v = v.find("id");
    if (!id_v || !id_v->is_str() || id_v->as_str().empty()) return std::nullopt;

    CatalogSong s;
    s.id = id_v->as_str();
    read_localized_map(v.find("title_localized"), s.title_localized);
    if (const auto* f = v.find("artist")) s.artist = f->as_str();
    if (const auto* f = v.find("bpm")) s.bpm = f->as_str();
    if (const auto* f = v.find("bpm_base")) s.bpm_base = f->as_num();
    if (const auto* f = v.find("set")) s.pack_id = f->as_str();
    if (const auto* f = v.find("side")) s.side = static_cast<int32_t>(f->as_num());
    if (const auto* f = v.find("bg")) s.bg = f->as_str();
    if (const auto* f = v.find("bg_inverse"); f && f->is_str()) s.bg_inverse = f->as_str();
    if (const auto* dn = v.find("bg_daynight"); dn && dn->is_obj()) {
        if (const auto* d = dn->find("day"); d && d->is_str()) s.bg_day = d->as_str();
        if (const auto* n = dn->find("night"); n && n->is_str()) s.bg_night = n->as_str();
    }
    read_localized_map(v.find("source_localized"), s.source_localized);
    read_localized_list_map(v.find("search_title"), s.search_title);
    read_localized_list_map(v.find("search_artist"), s.search_artist);
    if (const auto* f = v.find("remote_dl")) s.remote_dl = f->as_bool();
    if (const auto* f = v.find("world_unlock")) s.world_unlock = f->as_bool();
    if (const auto* f = v.find("byd_local_unlock")) s.byd_local_unlock = f->as_bool();
    if (const auto* f = v.find("no_stream")) s.no_stream = f->as_bool();
    if (const auto* f = v.find("date")) s.date = static_cast<int64_t>(f->as_num());
    if (const auto* f = v.find("version")) s.version = f->as_str();
    if (const auto* f = v.find("audioPreview")) s.audio_preview = static_cast<int32_t>(f->as_num());
    if (const auto* f = v.find("audioPreviewEnd")) s.audio_preview_end = static_cast<int32_t>(f->as_num());
    s.is_custom = is_custom;

    if (const auto* diffs = v.find("difficulties"); diffs && diffs->is_arr()) {
        for (const auto& dv : *diffs->as_arr()) {
            if (!dv.is_obj()) continue;
            CatalogDifficulty d;
            if (const auto* f = dv.find("ratingClass")) d.rating_class = static_cast<int32_t>(f->as_num());
            if (const auto* f = dv.find("ratingClassAlias")) d.rating_class_alias = static_cast<int32_t>(f->as_num());
            if (const auto* f = dv.find("chartDesigner")) d.chart_designer = f->as_str();
            if (const auto* f = dv.find("jacketDesigner")) d.jacket_designer = f->as_str();
            if (const auto* f = dv.find("rating")) d.rating = static_cast<int32_t>(f->as_num());
            if (const auto* f = dv.find("ratingPlus")) d.rating_plus = f->as_bool();
            if (const auto* f = dv.find("jacketOverride")) d.jacket_override = f->as_bool();
            if (const auto* f = dv.find("audioOverride")) d.audio_override = f->as_bool();
            if (const auto* f = dv.find("bpm")) d.bpm_override = f->as_str();
            if (const auto* f = dv.find("bg"); f && f->is_str()) d.bg = f->as_str();
            if (const auto* f = dv.find("bg_inverse"); f && f->is_str()) d.bg_inverse = f->as_str();
            if (const auto* f = dv.find("artist"); f && f->is_str()) d.artist = f->as_str();
            if (const auto* f = dv.find("jacket_night"); f && f->is_str()) d.jacket_night = f->as_str();
            if (const auto* f = dv.find("date"); f && f->is_num()) d.date = static_cast<int64_t>(f->as_num());
            if (const auto* f = dv.find("version"); f && f->is_str()) d.version = f->as_str();
            if (const auto* f = dv.find("hidden_until"); f && f->is_str()) d.hidden_until = f->as_str();
            if (const auto* tl = dv.find("title_localized"); tl && tl->is_obj()) {
                read_localized_map(tl, d.title_localized);
                if (const auto* en = tl->find("en"); en && en->is_str()) d.title_override = en->as_str();
            }
            s.difficulties.push_back(std::move(d));
        }
    }
    return s;
}

} // namespace

std::string CatalogSong::display_title(std::string_view lang) const {
    if (auto it = title_localized.find(std::string(lang)); it != title_localized.end() && !it->second.empty()) {
        return it->second;
    }
    if (auto it = title_localized.find("en"); it != title_localized.end() && !it->second.empty()) {
        return it->second;
    }
    if (!title_localized.empty()) return title_localized.begin()->second;
    return id;
}

std::string CatalogPack::display_name(std::string_view lang) const {
    if (auto it = name_localized.find(std::string(lang)); it != name_localized.end() && !it->second.empty()) {
        return it->second;
    }
    if (auto it = name_localized.find("en"); it != name_localized.end() && !it->second.empty()) {
        return it->second;
    }
    if (!name_localized.empty()) return name_localized.begin()->second;
    return id;
}

CatalogService::CatalogService(CustomChartService* custom_charts,
                               IModStoragePort* storage,
                               core::ILogger* logger)
    : custom_charts_(custom_charts), storage_(storage), logger_(logger) {}

void CatalogService::set_asset_reader(AssetReaderFn reader) {
    std::lock_guard lock(mutex_);
    reader_ = std::move(reader);
    loaded_ = false;
}

void CatalogService::set_original_asset_reader(AssetReaderFn reader) {
    std::lock_guard lock(mutex_);
    original_reader_ = std::move(reader);
}

void CatalogService::set_sandbox_mode(ArkSandboxMode mode) noexcept {
    std::lock_guard lock(mutex_);
    sandbox_mode_ = mode;
}

bool CatalogService::is_loaded() const {
    std::lock_guard lock(mutex_);
    return loaded_;
}

bool CatalogService::reload() {
    std::lock_guard lock(mutex_);
    load_locked();
    return loaded_;
}

void CatalogService::upsert_live_record(CatalogRecordKind kind,
                                        std::string_view id,
                                        std::string_view normalized_json,
                                        std::string_view owner_mod_id,
                                        std::string_view custom_category) {
    if (id.empty() || normalized_json.empty()) return;
    std::lock_guard lock(mutex_);
    auto& list = kind == CatalogRecordKind::Song ? live_songs_ : live_packs_;
    auto it = std::find_if(list.begin(), list.end(),
                           [&](const LiveOverlayRecord& r) { return r.id == id; });
    if (it != list.end()) {
        it->json.assign(normalized_json);
        if (!owner_mod_id.empty()) it->owner_mod_id.assign(owner_mod_id);
        it->custom_category.assign(custom_category);
    } else {
        list.push_back(LiveOverlayRecord{
            std::string(id),
            std::string(normalized_json),
            std::string(owner_mod_id),
            std::string(custom_category),
        });
    }
    if (loaded_) {
        load_locked();
    } else {
        ++catalog_revision_;
    }
}

void CatalogService::remove_live_record(CatalogRecordKind kind, std::string_view id) {
    if (id.empty()) return;
    std::lock_guard lock(mutex_);
    auto& list = kind == CatalogRecordKind::Song ? live_songs_ : live_packs_;
    const size_t removed = std::erase_if(list, [&](const LiveOverlayRecord& r) { return r.id == id; });
    if (removed == 0) return;
    if (loaded_) {
        load_locked();
    } else {
        ++catalog_revision_;
    }
}

void CatalogService::clear_live_records() {
    std::lock_guard lock(mutex_);
    if (live_packs_.empty() && live_songs_.empty()) return;
    live_packs_.clear();
    live_songs_.clear();
    if (loaded_) {
        load_locked();
    } else {
        ++catalog_revision_;
    }
}

uint64_t CatalogService::catalog_revision() const {
    std::lock_guard lock(mutex_);
    return catalog_revision_;
}

void CatalogService::ensure_loaded_locked() const {
    if (!loaded_) {
        load_locked();
    }
}

void CatalogService::load_locked() const {
    packs_.clear();
    songs_.clear();
    pack_index_.clear();
    song_index_.clear();

    const auto upsert = [](auto& rows, auto& index, auto record, const JsonVal& raw) {
        auto [it, inserted] = index.try_emplace(record.id, RecordIndex{rows.size(), {}});
        it->second.json = json::serialize(raw);
        if (inserted) {
            rows.push_back(std::move(record));
        } else {
            rows[it->second.position] = std::move(record);
        }
    };

    // 1. Parse base / VFS packlist & songlist if reader is available
    if (reader_) {
        if (auto pack_json = reader_("songs/packlist"); pack_json && !pack_json->empty()) {
            if (auto root = json::parse(*pack_json); root && root->is_obj()) {
                if (const auto* arr = root->find("packs"); arr && arr->is_arr()) {
                    for (const auto& item : *arr->as_arr()) {
                        if (auto p = parse_pack_object(item, false)) upsert(packs_, pack_index_, std::move(*p), item);
                    }
                }
            }
        }
        if (auto song_json = reader_("songs/songlist"); song_json && !song_json->empty()) {
            if (auto root = json::parse(*song_json); root && root->is_obj()) {
                if (const auto* arr = root->find("songs"); arr && arr->is_arr()) {
                    for (const auto& item : *arr->as_arr()) {
                        if (auto s = parse_song_object(item, false)) upsert(songs_, song_index_, std::move(*s), item);
                    }
                }
            }
        }
    }

    // 2. Overlay registered CustomChartService entries (marked is_custom = true)
    if (custom_charts_) {
        for (const auto& entry : custom_charts_->charts()) {
            if (!entry.pack_json_object.empty()) {
                if (auto pv = json::parse(entry.pack_json_object)) {
                    if (auto p = parse_pack_object(*pv, true)) upsert(packs_, pack_index_, std::move(*p), *pv);
                }
            }
            if (!entry.song_json_object.empty()) {
                if (auto sv = json::parse(entry.song_json_object)) {
                    if (auto s = parse_song_object(*sv, true)) {
                        if (s->pack_id.empty()) s->pack_id = entry.pack_id;
                        upsert(songs_, song_index_, std::move(*s), *sv);
                    }
                }
            }
        }
    }

    // 2.5. Overlay live hot-registered packs & songs (marked is_custom = true)
    for (const auto& entry : live_packs_) {
        if (auto pv = json::parse(entry.json)) {
            if (auto p = parse_pack_object(*pv, true)) {
                if (!entry.custom_category.empty()) p->custom_category = entry.custom_category;
                upsert(packs_, pack_index_, std::move(*p), *pv);
            }
        }
    }
    for (const auto& entry : live_songs_) {
        if (auto sv = json::parse(entry.json)) {
            if (auto s = parse_song_object(*sv, true)) {
                upsert(songs_, song_index_, std::move(*s), *sv);
            }
        }
    }

    // 3. Populate pack -> song_ids reverse index & apply custom pack category overrides
    for (auto& p : packs_) {
        p.song_ids.clear();
        if (p.is_custom) {
            if (auto cit = custom_pack_categories_.find(p.id); cit != custom_pack_categories_.end()) {
                p.custom_category = cit->second;
            }
        }
    }
    for (const auto& s : songs_) {
        if (auto it = pack_index_.find(s.pack_id); it != pack_index_.end()) {
            packs_[it->second.position].song_ids.push_back(s.id);
        }
    }

    loaded_ = true;
    ++catalog_revision_;
    if (logger_) {
        logger_->log(ARK_LOG_INFO, "CatalogService",
                     "Indexed " + std::to_string(packs_.size()) + " pack(s) and " +
                         std::to_string(songs_.size()) + " song(s)");
    }
}

std::vector<CatalogPack> CatalogService::list_packs() const {
    std::lock_guard lock(mutex_);
    ensure_loaded_locked();
    return packs_;
}

std::optional<std::string> CatalogService::read_record_json(CatalogRecordKind kind, std::string_view id) const {
    std::lock_guard lock(mutex_);
    ensure_loaded_locked();
    const auto& index = kind == CatalogRecordKind::Song ? song_index_ : pack_index_;
    const auto it = index.find(std::string(id));
    if (it == index.end()) return std::nullopt;
    return it->second.json;
}

std::optional<CatalogPack> CatalogService::get_pack(std::string_view pack_id) const {
    std::lock_guard lock(mutex_);
    ensure_loaded_locked();
    auto it = pack_index_.find(std::string(pack_id));
    if (it == pack_index_.end()) return std::nullopt;
    return packs_[it->second.position];
}

std::vector<CatalogSong> CatalogService::list_songs(const CatalogSongFilter& filter) const {
    std::lock_guard lock(mutex_);
    ensure_loaded_locked();
    const std::string q_lower = to_lower_ascii(filter.query);
    std::vector<CatalogSong> out;
    out.reserve(songs_.size());

    for (const auto& s : songs_) {
        if (filter.custom_only && !s.is_custom) continue;
        if (!filter.pack_id.empty() && s.pack_id != filter.pack_id) continue;
        if (filter.side && s.side != *filter.side) continue;

        if (filter.min_rating || filter.max_rating) {
            bool matched_diff = false;
            for (const auto& d : s.difficulties) {
                const bool ge_min = !filter.min_rating || d.rating >= *filter.min_rating;
                const bool le_max = !filter.max_rating || d.rating <= *filter.max_rating;
                if (ge_min && le_max) {
                    matched_diff = true;
                    break;
                }
            }
            if (!matched_diff) continue;
        }

        if (!q_lower.empty()) {
            bool hit = (to_lower_ascii(s.id).find(q_lower) != std::string::npos) ||
                       (to_lower_ascii(s.artist).find(q_lower) != std::string::npos);
            if (!hit) {
                for (const auto& [_, t] : s.title_localized) {
                    if (to_lower_ascii(t).find(q_lower) != std::string::npos) {
                        hit = true;
                        break;
                    }
                }
            }
            if (!hit) {
                for (const auto& [_, aliases] : s.search_title) {
                    for (const auto& alias : aliases) {
                        if (to_lower_ascii(alias).find(q_lower) != std::string::npos) {
                            hit = true;
                            break;
                        }
                    }
                    if (hit) break;
                }
            }
            if (!hit) {
                for (const auto& [_, aliases] : s.search_artist) {
                    for (const auto& alias : aliases) {
                        if (to_lower_ascii(alias).find(q_lower) != std::string::npos) {
                            hit = true;
                            break;
                        }
                    }
                    if (hit) break;
                }
            }
            if (!hit) continue;
        }

        out.push_back(s);
    }
    return out;
}

std::optional<CatalogSong> CatalogService::get_song(std::string_view song_id) const {
    std::lock_guard lock(mutex_);
    ensure_loaded_locked();
    auto it = song_index_.find(std::string(song_id));
    if (it == song_index_.end()) return std::nullopt;
    return songs_[it->second.position];
}

std::optional<CatalogSong> CatalogService::get_local_custom_song(std::string_view song_id) const {
    auto song = get_song(song_id);
    if (!song || !song->is_custom || !custom_charts_) return std::nullopt;
    const auto charts = custom_charts_->charts();
    if (std::none_of(charts.begin(), charts.end(), [song_id](const auto& entry) {
            return entry.song_id == song_id && !entry.chart_host_dir.empty();
        })) return std::nullopt;

    AssetReaderFn reader;
    {
        std::lock_guard lock(mutex_);
        reader = original_reader_;
    }
    const auto json_text = reader ? reader("songs/songlist") : std::nullopt;
    if (!json_text) return std::nullopt;
    const auto root = json::parse(*json_text);
    const auto* entries = root ? root->find("songs") : nullptr;
    if (!entries || !entries->is_arr()) return std::nullopt;
    for (const auto& entry : *entries->as_arr()) {
        const auto* id = entry.find("id");
        if (id && id->is_str() && id->as_str() == song_id) return std::nullopt;
    }
    return song;
}

std::optional<std::set<std::string>> CatalogService::list_original_song_ids() const {
    AssetReaderFn reader;
    {
        std::lock_guard lock(mutex_);
        reader = original_reader_;
    }
    const auto json_text = reader ? reader("songs/songlist") : std::nullopt;
    if (!json_text) return std::nullopt;
    const auto root = json::parse(*json_text);
    const auto* entries = root ? root->find("songs") : nullptr;
    if (!entries || !entries->is_arr()) return std::nullopt;
    std::set<std::string> ids;
    for (const auto& entry : *entries->as_arr()) {
        const auto* id = entry.find("id");
        if (id && id->is_str() && !id->as_str().empty()) {
            ids.insert(id->as_str());
        }
    }
    return ids;
}

std::optional<std::set<std::string>> CatalogService::list_original_pack_ids() const {
    AssetReaderFn reader;
    {
        std::lock_guard lock(mutex_);
        reader = original_reader_;
    }
    const auto json_text = reader ? reader("songs/packlist") : std::nullopt;
    if (!json_text) return std::nullopt;
    const auto root = json::parse(*json_text);
    const auto* entries = root ? root->find("packs") : nullptr;
    if (!entries || !entries->is_arr()) return std::nullopt;
    std::set<std::string> ids;
    for (const auto& entry : *entries->as_arr()) {
        const auto* id = entry.find("id");
        if (id && id->is_str() && !id->as_str().empty()) {
            ids.insert(id->as_str());
        }
    }
    return ids;
}

std::string CatalogService::get_chart_path(std::string_view song_id, int32_t rating_class) const {
    return "songs/" + std::string(song_id) + "/" + std::to_string(std::clamp(rating_class, 0, 4)) + ".aff";
}

std::string CatalogService::get_jacket_path(std::string_view song_id, int32_t rating_class) const {
    if (rating_class >= 0) {
        if (auto s = get_song(song_id)) {
            for (const auto& d : s->difficulties) {
                if (d.rating_class == rating_class && d.jacket_override) {
                    return "songs/" + std::string(song_id) + "/" + std::to_string(rating_class) + ".jpg";
                }
            }
        }
    }
    return "songs/" + std::string(song_id) + "/base.jpg";
}

std::string CatalogService::get_audio_path(std::string_view song_id, int32_t rating_class) const {
    if (rating_class >= 0) {
        if (auto s = get_song(song_id)) {
            for (const auto& d : s->difficulties) {
                if (d.rating_class == rating_class && d.audio_override) {
                    return "songs/" + std::string(song_id) + "/" + std::to_string(rating_class) + ".ogg";
                }
            }
        }
    }
    return "songs/" + std::string(song_id) + "/base.ogg";
}

std::optional<std::string> CatalogService::resolve_bg_path(
    std::string_view song_id,
    int32_t rating_class,
    const CatalogBgResolveOptions& opts) const {
    auto song = get_song(song_id);
    if (!song) return std::nullopt;

    std::string bg_id;
    if (rating_class >= 0) {
        for (const auto& d : song->difficulties) {
            if (d.rating_class == rating_class) {
                if (opts.prefer_inverse && !d.bg_inverse.empty()) {
                    bg_id = d.bg_inverse;
                } else if (!d.bg.empty()) {
                    bg_id = d.bg;
                }
                break;
            }
        }
    }
    if (bg_id.empty()) {
        if (opts.night && !song->bg_night.empty()) {
            bg_id = song->bg_night;
        } else if (!opts.night && !song->bg_day.empty()) {
            bg_id = song->bg_day;
        }
    }
    if (bg_id.empty() && opts.prefer_inverse && !song->bg_inverse.empty()) {
        bg_id = song->bg_inverse;
    }
    if (bg_id.empty()) {
        bg_id = song->bg;
    }
    if (bg_id.empty()) return std::nullopt;

    if (bg_id.find('/') != std::string::npos || bg_id.ends_with(".jpg") || bg_id.ends_with(".png")) {
        return bg_id;
    }
    const std::string res = (opts.resolution == "720") ? "720" : "1080";
    return "img/bg/" + res + "/" + bg_id + ".jpg";
}

bool CatalogService::define_custom_category(CatalogCustomCategory cat, std::string* out_error) {
    if (cat.id.empty() || cat.owner_mod_id.empty()) {
        if (out_error) *out_error = "Custom category requires non-empty id and owner";
        return false;
    }
    if (cat.id.size() > 64) {
        if (out_error) *out_error = "Custom category id too long";
        return false;
    }
    for (unsigned char c : cat.id) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                        (c >= '0' && c <= '9') || c == '_' || c == '-';
        if (!ok) {
            if (out_error) *out_error = "Custom category id contains invalid characters";
            return false;
        }
    }
    if (cat.title_localized.empty() && !cat.title_fallback.empty()) {
        cat.title_localized["en"] = cat.title_fallback;
    }
    std::lock_guard lock(mutex_);
    auto existing = std::find_if(custom_categories_.begin(), custom_categories_.end(),
                                 [&](const auto& item) { return item.id == cat.id; });
    if (existing == custom_categories_.end()) {
        custom_categories_.push_back(std::move(cat));
    } else {
        if (existing->owner_mod_id != cat.owner_mod_id) {
            if (out_error) *out_error = "Custom category id belongs to another mod";
            return false;
        }
        *existing = std::move(cat);
    }
    std::stable_sort(custom_categories_.begin(), custom_categories_.end(),
                     [](const CatalogCustomCategory& a, const CatalogCustomCategory& b) {
                         if (a.order != b.order) return a.order < b.order;
                         return a.id < b.id;
                     });
    return true;
}

bool CatalogService::remove_custom_category(std::string_view owner_mod_id, std::string_view category_id) {
    if (owner_mod_id.empty() || category_id.empty()) return false;
    std::lock_guard lock(mutex_);
    const size_t before = custom_categories_.size();
    custom_categories_.erase(
        std::remove_if(custom_categories_.begin(), custom_categories_.end(),
                       [&](const CatalogCustomCategory& c) {
                           return c.id == category_id && c.owner_mod_id == owner_mod_id;
                       }),
        custom_categories_.end());
    if (custom_categories_.size() == before) return false;
    for (auto it = custom_pack_categories_.begin(); it != custom_pack_categories_.end();) {
        if (it->second == category_id) it = custom_pack_categories_.erase(it);
        else ++it;
    }
    for (auto& p : packs_) {
        if (p.is_custom && p.custom_category == category_id) p.custom_category.clear();
    }
    return true;
}

std::vector<CatalogCustomCategory> CatalogService::list_custom_categories() const {
    std::lock_guard lock(mutex_);
    return custom_categories_;
}

bool CatalogService::set_custom_pack_category(std::string_view pack_id, std::string_view category_id) {
    if (pack_id.empty()) return false;
    std::lock_guard lock(mutex_);
    if (category_id.empty()) {
        custom_pack_categories_.erase(std::string(pack_id));
    } else {
        custom_pack_categories_[std::string(pack_id)] = std::string(category_id);
    }
    if (auto it = pack_index_.find(std::string(pack_id)); it != pack_index_.end() && packs_[it->second.position].is_custom) {
        packs_[it->second.position].custom_category.assign(category_id);
    }
    return true;
}

std::optional<std::string> CatalogService::read_aff(std::string_view song_id, int32_t rating_class) const {
    AssetReaderFn fn;
    {
        std::lock_guard lock(mutex_);
        fn = reader_;
    }
    if (!fn || song_id.empty()) return std::nullopt;
    return fn(get_chart_path(song_id, rating_class));
}

std::optional<AffDocument> CatalogService::load_aff_document(std::string_view song_id,
                                                             int32_t rating_class,
                                                             std::vector<std::string>* out_warnings) const {
    auto raw = read_aff(song_id, rating_class);
    if (!raw) return std::nullopt;
    return AffDocument::parse(*raw, out_warnings);
}

bool CatalogService::is_allowed_custom_song_id_locked(std::string_view song_id) const {
    if (song_id.empty()) return false;
    if (custom_charts_) {
        for (const auto& c : custom_charts_->charts()) {
            if (c.song_id == song_id) return true;
        }
    }
    for (const auto& s : live_songs_) {
        if (s.id == song_id) return true;
    }
    if (auto it = song_index_.find(std::string(song_id)); it != song_index_.end()) {
        return songs_[it->second.position].is_custom;
    }
    return song_id.rfind("custom_", 0) == 0;
}

bool CatalogService::register_unlock_rule(CustomUnlockRule rule, std::string* out_error) {
    if (rule.rating_class < -1 || rule.rating_class > 4 ||
        rule.target_rating_class < -1 || rule.target_rating_class > 4) {
        if (out_error) *out_error = "Difficulty must be -1 or 0..4";
        return false;
    }
    if (rule.id.empty() || rule.song_id.empty()) {
        if (out_error) *out_error = "Unlock rule id and song_id are required";
        return false;
    }

    std::lock_guard lock(mutex_);
    if (!is_allowed_custom_song_id_locked(rule.song_id)) {
        if (out_error) {
            *out_error = "Custom unlock rules are restricted to custom/sandbox songs (official songs refused)";
        }
        return false;
    }

    if (rule.condition_type.empty()) rule.condition_type = "manual";

    for (auto& existing : unlock_rules_) {
        if (existing.rule.id == rule.id) {
            if (existing.rule.owner_mod_id != rule.owner_mod_id) {
                if (out_error) *out_error = "Unlock rule ID belongs to another Mod";
                return false;
            }
            existing.rule = std::move(rule);
            return true;
        }
    }
    bool persisted_unlocked = false;
    if (storage_) {
        const auto key = unlock_key(rule);
        const auto legacy = "rule:" + rule.id;
        if (auto saved = storage_->get_bool("__ark_unlocks", key)) {
            persisted_unlocked = *saved;
        } else if (auto previous = storage_->get_bool("__ark_unlocks", legacy)) {
            persisted_unlocked = *previous;
            if (storage_->set_bool("__ark_unlocks", key, *previous)) {
                storage_->remove_key("__ark_unlocks", legacy);
                storage_->save_mod("__ark_unlocks");
            }
        }
    }
    unlock_rules_.push_back(CustomUnlockState{std::move(rule), persisted_unlocked, 0, 0});
    return true;
}

void CatalogService::unregister_mod(std::string_view mod_id) {
    std::lock_guard lock(mutex_);
    unlock_rules_.erase(
        std::remove_if(unlock_rules_.begin(), unlock_rules_.end(),
                       [&](const CustomUnlockState& st) { return st.rule.owner_mod_id == mod_id; }),
        unlock_rules_.end());
    std::set<std::string> removed_cats;
    custom_categories_.erase(
        std::remove_if(custom_categories_.begin(), custom_categories_.end(),
                       [&](const CatalogCustomCategory& c) {
                           if (c.owner_mod_id == mod_id) {
                               removed_cats.insert(c.id);
                               return true;
                           }
                           return false;
                       }),
        custom_categories_.end());
    if (!removed_cats.empty()) {
        for (auto it = custom_pack_categories_.begin(); it != custom_pack_categories_.end();) {
            if (removed_cats.contains(it->second)) it = custom_pack_categories_.erase(it);
            else ++it;
        }
    }
    loaded_ = false;
}

bool CatalogService::remove_unlock_rule(std::string_view owner, std::string_view rule_id) {
    if (owner.empty()) return false;
    std::lock_guard lock(mutex_);
    return std::erase_if(unlock_rules_, [&](const CustomUnlockState& st) {
        return st.rule.owner_mod_id == owner && st.rule.id == rule_id;
    }) != 0;
}

bool CatalogService::set_rule_unlocked(std::string_view rule_id, bool unlocked, std::string_view owner) {
    std::lock_guard lock(mutex_);
    for (auto& st : unlock_rules_) {
        if (st.rule.id == rule_id && (owner.empty() || owner == st.rule.owner_mod_id)) {
            st.unlocked = unlocked;
            persist_unlock(storage_, st);
            return true;
        }
    }
    return false;
}

bool CatalogService::record_play_progress(std::string_view played_song_id, int32_t score, bool cleared,
                                          int32_t difficulty, std::string_view owner) {
    bool any_unlocked = false;
    std::lock_guard lock(mutex_);
    for (auto& st : unlock_rules_) {
        if (st.unlocked || (!owner.empty() && owner != st.rule.owner_mod_id)) continue;
        if (st.rule.target_rating_class >= 0 && st.rule.target_rating_class != difficulty) continue;
        if (!st.rule.target_song_id.empty() && st.rule.target_song_id != played_song_id) continue;

        ++st.progress_plays;
        st.best_score = std::max(st.best_score, score);

        bool satisfied = false;
        if (st.rule.condition_type == "play_count") {
            satisfied = (st.progress_plays >= std::max(1, st.rule.required_plays));
        } else if (st.rule.condition_type == "min_score") {
            satisfied = (st.best_score >= st.rule.min_score);
        } else if (st.rule.condition_type == "clear_song") {
            satisfied = cleared && (st.best_score >= st.rule.min_score);
        }

        if (satisfied) {
            st.unlocked = true;
            any_unlocked = true;
            persist_unlock(storage_, st);
        }
    }
    return any_unlocked;
}

bool CatalogService::evaluate_chart_unlocked(std::string_view song_id, int32_t difficulty,
                                             std::string* out_hint) const {
    if (difficulty < -1 || difficulty > 4) return false;
    std::lock_guard lock(mutex_);
    for (const auto& st : unlock_rules_) {
        if (st.rule.rating_class >= 0 && st.rule.rating_class != difficulty) continue;
        if (st.rule.song_id == song_id && !st.unlocked) {
            if (out_hint) *out_hint = st.rule.hint;
            return false;
        }
    }
    return true;
}

std::vector<CustomUnlockState> CatalogService::list_unlock_rules() const {
    std::lock_guard lock(mutex_);
    return unlock_rules_;
}

} // namespace ark::runtime
