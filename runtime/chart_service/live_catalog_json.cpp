#include "chart_service/live_catalog_json.hpp"

#include <algorithm>
#include <array>
#include <cmath>

#include "data/json.hpp"

namespace ark::runtime {
namespace {

using json::JsonArray;
using json::JsonObject;
using json::JsonVal;

JsonVal* upsert_field(JsonObject& obj, std::string_view key, JsonVal val) {
    for (auto& [k, v] : obj) {
        if (k == key) {
            v = std::move(val);
            return &v;
        }
    }
    obj.emplace_back(std::string(key), std::move(val));
    return &obj.back().second;
}

void erase_field(JsonObject& obj, std::string_view key) {
    obj.erase(std::remove_if(obj.begin(), obj.end(),
                             [key](const auto& kv) { return kv.first == key; }),
              obj.end());
}

JsonVal* find_field(JsonObject& obj, std::string_view key) {
    for (auto& [k, v] : obj) {
        if (k == key) return &v;
    }
    return nullptr;
}

void ensure_string(JsonObject& obj, std::string_view key, std::string_view def_val) {
    if (auto* v = find_field(obj, key)) {
        if (v->is_str()) return;
        v->v = std::string(def_val);
        return;
    }
    obj.emplace_back(std::string(key), JsonVal{std::string(def_val)});
}

void ensure_int(JsonObject& obj, std::string_view key, int64_t def_val,
                int64_t min_val = INT64_MIN, int64_t max_val = INT64_MAX) {
    if (auto* v = find_field(obj, key)) {
        if (v->is_num()) {
            const double d = std::get<double>(v->v);
            if (std::isfinite(d) && d >= static_cast<double>(min_val) && d <= static_cast<double>(max_val)) {
                v->v = std::trunc(d);
                return;
            }
        }
        v->v = static_cast<double>(def_val);
        return;
    }
    obj.emplace_back(std::string(key), JsonVal{static_cast<double>(def_val)});
}

void ensure_bool(JsonObject& obj, std::string_view key, bool def_val) {
    if (auto* v = find_field(obj, key)) {
        if (v->is_bool()) return;
        v->v = def_val;
        return;
    }
    obj.emplace_back(std::string(key), JsonVal{def_val});
}

void sanitize_optional_string(JsonObject& obj, std::string_view key) {
    if (auto* v = find_field(obj, key)) {
        if (!v->is_str()) erase_field(obj, key);
    }
}

void sanitize_localized_string_map(JsonObject& obj, std::string_view key,
                                   std::string_view fallback_en, bool required) {
    auto* v = find_field(obj, key);
    if (!v || !v->is_obj()) {
        if (required) {
            JsonObject loc;
            loc.emplace_back("en", JsonVal{std::string(fallback_en)});
            upsert_field(obj, key, JsonVal{std::move(loc)});
        } else if (v) {
            erase_field(obj, key);
        }
        return;
    }
    auto& map = std::get<JsonObject>(v->v);
    map.erase(std::remove_if(map.begin(), map.end(),
                             [](const auto& kv) { return !kv.second.is_str(); }),
              map.end());
    if (map.empty()) {
        if (required) {
            map.emplace_back("en", JsonVal{std::string(fallback_en)});
        } else {
            erase_field(obj, key);
        }
    }
}

void sanitize_optional_bool_map(JsonObject& obj, std::string_view key) {
    auto* v = find_field(obj, key);
    if (!v) return;
    if (!v->is_obj()) {
        erase_field(obj, key);
        return;
    }
    auto& map = std::get<JsonObject>(v->v);
    map.erase(std::remove_if(map.begin(), map.end(),
                             [](const auto& kv) { return !kv.second.is_bool(); }),
              map.end());
    if (map.empty()) erase_field(obj, key);
}

} // namespace

std::optional<std::string> normalize_live_song_json(std::string_view raw_json,
                                                    std::string_view expected_song_id,
                                                    std::string_view expected_pack_id,
                                                    std::string* out_error) {
    if (raw_json.empty()) {
        if (out_error) *out_error = "song_json is empty";
        return std::nullopt;
    }

    JsonVal root;
    std::string parse_err;
    json::MiniJsonParser parser(raw_json);
    if (!parser.parse(root, &parse_err) || !root.is_obj()) {
        if (out_error) *out_error = "Invalid song_json: " + (parse_err.empty() ? "expected JSON object" : parse_err);
        return std::nullopt;
    }

    // Unwrap optional {"songs":[{...}]} container
    JsonVal song_val = std::move(root);
    if (auto* songs_field = song_val.find_mut("songs")) {
        if (!songs_field->is_arr()) {
            if (out_error) *out_error = "song_json 'songs' field must be an array";
            return std::nullopt;
        }
        auto& arr = std::get<JsonArray>(songs_field->v);
        if (arr.size() != 1 || !arr[0].is_obj()) {
            if (out_error) *out_error = "song_json 'songs' array must contain exactly 1 object";
            return std::nullopt;
        }
        JsonVal inner = std::move(arr[0]);
        song_val = std::move(inner);
    }

    auto& song = std::get<JsonObject>(song_val.v);

    // Enforce id & set matching caller spec
    if (auto* id_v = find_field(song, "id")) {
        if (!id_v->is_str() || std::get<std::string>(id_v->v) != expected_song_id) {
            if (out_error) *out_error = "song_json id does not match song_id";
            return std::nullopt;
        }
    } else {
        upsert_field(song, "id", JsonVal{std::string(expected_song_id)});
    }

    if (auto* set_v = find_field(song, "set")) {
        if (!set_v->is_str()) {
            set_v->v = std::string(expected_pack_id);
        } else if (std::get<std::string>(set_v->v) != expected_pack_id) {
            if (out_error) *out_error = "song_json set does not match pack_id";
            return std::nullopt;
        }
    } else {
        upsert_field(song, "set", JsonVal{std::string(expected_pack_id)});
    }

    // All unconditional top-level SongDatabase::parseSonglist (0x009AAE78) fields
    sanitize_localized_string_map(song, "title_localized", expected_song_id, /*required=*/true);
    ensure_string(song, "artist", "");
    ensure_string(song, "bpm", "120");
    if (auto* bb = find_field(song, "bpm_base")) {
        if (!bb->is_num() || !std::isfinite(std::get<double>(bb->v)) || std::get<double>(bb->v) <= 0.0) {
            bb->v = 120.0;
        }
    } else {
        song.emplace_back("bpm_base", JsonVal{120.0});
    }
    ensure_string(song, "purchase", "");
    ensure_string(song, "bg", "");
    ensure_int(song, "side", 0, 0, 3);
    ensure_int(song, "audioPreview", 0, 0, INT32_MAX);
    ensure_int(song, "audioPreviewEnd", 0, 0, INT32_MAX);
    ensure_int(song, "date", 0, 0, INT64_MAX);
    ensure_string(song, "version", "");

    // Optional fields that crash if present as null / wrong type
    sanitize_optional_string(song, "bg_inverse");
    sanitize_optional_string(song, "source_copyright");
    sanitize_optional_string(song, "category");
    sanitize_localized_string_map(song, "artist_localized", "", /*required=*/false);
    sanitize_localized_string_map(song, "source_localized", "", /*required=*/false);
    sanitize_optional_bool_map(song, "jacket_localized");
    if (auto* dn = find_field(song, "bg_daynight")) {
        if (!dn->is_obj() || !dn->find("day") || !dn->find("day")->is_str() ||
            !dn->find("night") || !dn->find("night")->is_str()) {
            erase_field(song, "bg_daynight");
        }
    }

    // Validate & normalize difficulties array (prevents 0x009AF270 strlen(NULL) on chartDesigner/jacketDesigner)
    auto* diffs_v = find_field(song, "difficulties");
    if (!diffs_v || !diffs_v->is_arr()) {
        if (out_error) *out_error = "song_json requires a non-empty 'difficulties' array";
        return std::nullopt;
    }
    auto& diffs = std::get<JsonArray>(diffs_v->v);
    if (diffs.empty() || diffs.size() > 5) {
        if (out_error) *out_error = "song_json 'difficulties' must contain 1 to 5 entries";
        return std::nullopt;
    }

    std::array<bool, 5> seen_rc{};
    for (auto& dval : diffs) {
        if (!dval.is_obj()) {
            if (out_error) *out_error = "song_json difficulty entry must be an object";
            return std::nullopt;
        }
        auto& dobj = std::get<JsonObject>(dval.v);
        auto* rc_v = find_field(dobj, "ratingClass");
        if (!rc_v || !rc_v->is_num()) {
            if (out_error) *out_error = "song_json difficulty missing integer ratingClass";
            return std::nullopt;
        }
        const double rc_d = std::get<double>(rc_v->v);
        if (!std::isfinite(rc_d) || std::trunc(rc_d) != rc_d || rc_d < 0.0 || rc_d > 4.0) {
            if (out_error) *out_error = "song_json difficulty ratingClass must be 0..4";
            return std::nullopt;
        }
        const size_t rc = static_cast<size_t>(rc_d);
        if (seen_rc[rc]) {
            if (out_error) *out_error = "song_json duplicate difficulty ratingClass";
            return std::nullopt;
        }
        seen_rc[rc] = true;

        ensure_string(dobj, "chartDesigner", "");
        ensure_string(dobj, "jacketDesigner", "");
        ensure_int(dobj, "rating", -1, INT32_MIN, INT32_MAX);
        ensure_bool(dobj, "ratingPlus", false);
        ensure_bool(dobj, "audioOverride", false);
        ensure_bool(dobj, "jacketOverride", false);
        ensure_bool(dobj, "world_unlock", false);
        ensure_string(dobj, "hidden_until", "");

        sanitize_optional_string(dobj, "bg");
        sanitize_optional_string(dobj, "bg_inverse");
        sanitize_optional_string(dobj, "jacket_night");
        sanitize_optional_string(dobj, "version");
        sanitize_optional_string(dobj, "artist");
        sanitize_optional_string(dobj, "bpm");
        sanitize_localized_string_map(dobj, "title_localized", "", /*required=*/false);
    }

    return json::serialize(song_val);
}

std::optional<std::string> normalize_live_pack_json(std::string_view raw_json,
                                                    std::string_view expected_pack_id,
                                                    std::string* out_error) {
    if (raw_json.empty()) {
        if (out_error) *out_error = "pack_json is empty";
        return std::nullopt;
    }

    JsonVal root;
    std::string parse_err;
    json::MiniJsonParser parser(raw_json);
    if (!parser.parse(root, &parse_err) || !root.is_obj()) {
        if (out_error) *out_error = "Invalid pack_json: " + (parse_err.empty() ? "expected JSON object" : parse_err);
        return std::nullopt;
    }

    JsonVal pack_val = std::move(root);
    if (auto* packs_field = pack_val.find_mut("packs")) {
        if (!packs_field->is_arr()) {
            if (out_error) *out_error = "pack_json 'packs' field must be an array";
            return std::nullopt;
        }
        auto& arr = std::get<JsonArray>(packs_field->v);
        if (arr.size() != 1 || !arr[0].is_obj()) {
            if (out_error) *out_error = "pack_json 'packs' array must contain exactly 1 object";
            return std::nullopt;
        }
        JsonVal inner = std::move(arr[0]);
        pack_val = std::move(inner);
    }

    auto& pack = std::get<JsonObject>(pack_val.v);
    if (auto* id_v = find_field(pack, "id")) {
        if (!id_v->is_str() || std::get<std::string>(id_v->v) != expected_pack_id) {
            if (out_error) *out_error = "pack_json id does not match pack_id";
            return std::nullopt;
        }
    } else {
        upsert_field(pack, "id", JsonVal{std::string(expected_pack_id)});
    }

    ensure_string(pack, "section", "arcaea");
    ensure_int(pack, "plus_character", -1, INT32_MIN, INT32_MAX);
    sanitize_localized_string_map(pack, "name_localized", expected_pack_id, /*required=*/true);
    sanitize_localized_string_map(pack, "description_localized", "", /*required=*/true);
    ensure_bool(pack, "custom_banner", true);
    ensure_bool(pack, "is_extend_pack", false);
    sanitize_optional_string(pack, "pack_parent");

    return json::serialize(pack_val);
}

std::optional<std::string> rewrite_live_song_pack_json(std::string_view raw_json,
                                                       std::string_view expected_song_id,
                                                       std::string_view new_pack_id,
                                                       std::string* out_error) {
    JsonVal root;
    std::string parse_err;
    json::MiniJsonParser parser(raw_json);
    if (!parser.parse(root, &parse_err) || !root.is_obj()) {
        if (out_error) *out_error = "Invalid song_json: " + (parse_err.empty() ? "expected JSON object" : parse_err);
        return std::nullopt;
    }
    JsonVal song_val = std::move(root);
    if (auto* songs_field = song_val.find_mut("songs"); songs_field && songs_field->is_arr()) {
        auto& arr = std::get<JsonArray>(songs_field->v);
        if (arr.size() == 1 && arr[0].is_obj()) {
            JsonVal inner = std::move(arr[0]);
            song_val = std::move(inner);
        }
    }
    auto& song = std::get<JsonObject>(song_val.v);
    upsert_field(song, "set", JsonVal{std::string(new_pack_id)});
    return normalize_live_song_json(json::serialize(song_val), expected_song_id, new_pack_id, out_error);
}

namespace {

std::string format_json_pointer(const std::vector<std::string>& segments, size_t count) {
    if (count == 0) return "/";
    std::string out;
    for (size_t i = 0; i < count && i < segments.size(); ++i) {
        out.push_back('/');
        for (char c : segments[i]) {
            if (c == '~') out += "~0";
            else if (c == '/') out += "~1";
            else out.push_back(c);
        }
    }
    return out;
}

bool parse_array_index(std::string_view seg, size_t& out) {
    if (seg.empty()) return false;
    size_t v = 0;
    for (char c : seg) {
        if (c < '0' || c > '9') return false;
        const size_t digit = static_cast<size_t>(c - '0');
        if (v > (SIZE_MAX - digit) / 10u) return false;
        v = v * 10u + digit;
    }
    out = v;
    return true;
}

void merge_json_objects(JsonObject& dst, const JsonObject& src) {
    for (const auto& [k, v] : src) {
        if (auto* existing = find_field(dst, k)) {
            if (existing->is_obj() && v.is_obj()) {
                merge_json_objects(std::get<JsonObject>(existing->v), std::get<JsonObject>(v.v));
            } else {
                *existing = v;
            }
        } else {
            dst.emplace_back(k, v);
        }
    }
}

void push_issue(std::vector<CatalogValidationIssue>& out,
                std::string code,
                std::string record_kind,
                std::string_view record_id,
                std::string field_path,
                std::string message,
                int32_t op_index,
                std::string severity = "error") {
    out.push_back(CatalogValidationIssue{
        .code = std::move(code),
        .severity = std::move(severity),
        .record_kind = std::move(record_kind),
        .record_id = std::string(record_id),
        .field_path = std::move(field_path),
        .message = std::move(message),
        .op_index = op_index,
    });
}

} // namespace

std::optional<std::string> apply_json_patch_to_string(std::string_view raw_json,
                                                      const std::vector<JsonPatchOp>& ops,
                                                      std::string* out_error,
                                                      std::string* out_field_path) {
    JsonVal root;
    std::string parse_err;
    if (!json::MiniJsonParser(raw_json).parse(root, &parse_err) || !root.is_obj()) {
        if (out_error) *out_error = "Invalid target JSON: " + (parse_err.empty() ? "expected object" : parse_err);
        if (out_field_path) *out_field_path = "/";
        return std::nullopt;
    }

    for (const auto& op : ops) {
        if (op.path.empty()) {
            if (op.kind == JsonPatchOp::Kind::Delete) {
                if (out_error) *out_error = "Cannot delete root JSON object";
                if (out_field_path) *out_field_path = "/";
                return std::nullopt;
            }
            JsonVal val;
            std::string verr;
            if (!json::MiniJsonParser(op.value_json).parse(val, &verr) || !val.is_obj()) {
                if (out_error) *out_error = "Root patch value must be a JSON object: " + verr;
                if (out_field_path) *out_field_path = "/";
                return std::nullopt;
            }
            if (op.kind == JsonPatchOp::Kind::Set) {
                root = std::move(val);
            } else {
                merge_json_objects(std::get<JsonObject>(root.v), std::get<JsonObject>(val.v));
            }
            continue;
        }

        JsonVal* cur = &root;
        for (size_t i = 0; i + 1 < op.path.size(); ++i) {
            const std::string& seg = op.path[i];
            if (cur->is_obj()) {
                auto& obj = std::get<JsonObject>(cur->v);
                JsonVal* next = find_field(obj, seg);
                if (!next) {
                    if (op.kind == JsonPatchOp::Kind::Delete) {
                        cur = nullptr;
                        break;
                    }
                    next = upsert_field(obj, seg, JsonVal{JsonObject{}});
                }
                cur = next;
            } else if (cur->is_arr()) {
                size_t idx = 0;
                auto& arr = std::get<JsonArray>(cur->v);
                if (!parse_array_index(seg, idx) || idx >= arr.size()) {
                    if (op.kind == JsonPatchOp::Kind::Delete) {
                        cur = nullptr;
                        break;
                    }
                    if (out_error) *out_error = "Array index out of range in patch path";
                    if (out_field_path) *out_field_path = format_json_pointer(op.path, i + 1);
                    return std::nullopt;
                }
                cur = &arr[idx];
            } else {
                if (out_error) *out_error = "Cannot traverse non-container JSON field";
                if (out_field_path) *out_field_path = format_json_pointer(op.path, i);
                return std::nullopt;
            }
        }
        if (!cur) continue; // Deleting an already-absent nested path is a safe no-op

        const std::string& leaf = op.path.back();
        if (op.kind == JsonPatchOp::Kind::Delete) {
            if (cur->is_obj()) {
                erase_field(std::get<JsonObject>(cur->v), leaf);
            } else if (cur->is_arr()) {
                size_t idx = 0;
                auto& arr = std::get<JsonArray>(cur->v);
                if (!parse_array_index(leaf, idx) || idx >= arr.size()) {
                    if (out_error) *out_error = "Array index out of range for delete";
                    if (out_field_path) *out_field_path = format_json_pointer(op.path, op.path.size());
                    return std::nullopt;
                }
                arr.erase(arr.begin() + static_cast<ptrdiff_t>(idx));
            } else {
                if (out_error) *out_error = "Cannot delete field on non-container JSON value";
                if (out_field_path) *out_field_path = format_json_pointer(op.path, op.path.size() - 1);
                return std::nullopt;
            }
            continue;
        }

        JsonVal val;
        std::string verr;
        if (!json::MiniJsonParser(op.value_json).parse(val, &verr)) {
            if (out_error) *out_error = "Invalid patch value JSON: " + verr;
            if (out_field_path) *out_field_path = format_json_pointer(op.path, op.path.size());
            return std::nullopt;
        }

        if (cur->is_obj()) {
            auto& obj = std::get<JsonObject>(cur->v);
            if (op.kind == JsonPatchOp::Kind::Merge) {
                if (!val.is_obj()) {
                    if (out_error) *out_error = "Merge patch value must be a JSON object";
                    if (out_field_path) *out_field_path = format_json_pointer(op.path, op.path.size());
                    return std::nullopt;
                }
                if (auto* existing = find_field(obj, leaf); existing && existing->is_obj()) {
                    merge_json_objects(std::get<JsonObject>(existing->v), std::get<JsonObject>(val.v));
                } else {
                    upsert_field(obj, leaf, std::move(val));
                }
            } else {
                upsert_field(obj, leaf, std::move(val));
            }
        } else if (cur->is_arr()) {
            auto& arr = std::get<JsonArray>(cur->v);
            size_t idx = 0;
            if (leaf == "-") {
                arr.push_back(std::move(val));
            } else if (parse_array_index(leaf, idx) && idx <= arr.size()) {
                if (idx == arr.size()) {
                    arr.push_back(std::move(val));
                } else if (op.kind == JsonPatchOp::Kind::Merge && arr[idx].is_obj() && val.is_obj()) {
                    merge_json_objects(std::get<JsonObject>(arr[idx].v), std::get<JsonObject>(val.v));
                } else {
                    arr[idx] = std::move(val);
                }
            } else {
                if (out_error) *out_error = "Invalid array index in patch path";
                if (out_field_path) *out_field_path = format_json_pointer(op.path, op.path.size());
                return std::nullopt;
            }
        } else {
            if (out_error) *out_error = "Cannot set field on non-container JSON value";
            if (out_field_path) *out_field_path = format_json_pointer(op.path, op.path.size() - 1);
            return std::nullopt;
        }
    }

    return json::serialize(root);
}

std::optional<std::string> validate_and_normalize_live_song_json(
    std::string_view raw_json,
    std::string_view expected_song_id,
    std::string_view expected_pack_id,
    int32_t op_index,
    std::vector<CatalogValidationIssue>& out_issues) {
    if (raw_json.empty()) {
        push_issue(out_issues, "invalid_field", "song", expected_song_id, "/", "song_json is empty", op_index);
        return std::nullopt;
    }

    JsonVal root;
    std::string parse_err;
    if (!json::MiniJsonParser(raw_json).parse(root, &parse_err) || !root.is_obj()) {
        push_issue(out_issues, "invalid_json", "song", expected_song_id, "/",
                   "Invalid song_json: " + (parse_err.empty() ? "expected JSON object" : parse_err), op_index);
        return std::nullopt;
    }

    JsonVal song_val = std::move(root);
    if (auto* songs_field = song_val.find_mut("songs")) {
        if (!songs_field->is_arr() || songs_field->as_arr()->size() != 1 || !(*songs_field->as_arr())[0].is_obj()) {
            push_issue(out_issues, "invalid_field", "song", expected_song_id, "/songs",
                       "song_json 'songs' must be a 1-element object array", op_index);
            return std::nullopt;
        }
        JsonVal inner = std::move(std::get<JsonArray>(songs_field->v)[0]);
        song_val = std::move(inner);
    }

    const size_t before_errors = out_issues.size();
    auto& song = std::get<JsonObject>(song_val.v);
    if (auto* id_v = find_field(song, "id")) {
        if (!id_v->is_str() || std::get<std::string>(id_v->v) != expected_song_id) {
            push_issue(out_issues, "id_mismatch", "song", expected_song_id, "/id",
                       "song_json id does not match song_id", op_index);
        }
    }
    if (auto* set_v = find_field(song, "set")) {
        if (set_v->is_str() && std::get<std::string>(set_v->v) != expected_pack_id) {
            push_issue(out_issues, "pack_mismatch", "song", expected_song_id, "/set",
                       "song_json set does not match pack_id", op_index);
        }
    }
    if (auto* bb = find_field(song, "bpm_base")) {
        if (!bb->is_num() || !std::isfinite(std::get<double>(bb->v)) || std::get<double>(bb->v) <= 0.0) {
            push_issue(out_issues, "invalid_field", "song", expected_song_id, "/bpm_base",
                       "bpm_base must be a positive finite number", op_index);
        }
    }
    if (auto* side_v = find_field(song, "side")) {
        if (!side_v->is_num() || !std::isfinite(side_v->as_num()) ||
            std::trunc(side_v->as_num()) != side_v->as_num() ||
            side_v->as_num() < 0.0 || side_v->as_num() > 3.0) {
            push_issue(out_issues, "invalid_field", "song", expected_song_id, "/side",
                       "side must be an integer in 0..3", op_index);
        }
    }

    auto* diffs_v = find_field(song, "difficulties");
    if (!diffs_v || !diffs_v->is_arr() || diffs_v->as_arr()->empty() || diffs_v->as_arr()->size() > 5) {
        push_issue(out_issues, "invalid_difficulty", "song", expected_song_id, "/difficulties",
                   "song_json 'difficulties' must contain 1 to 5 entries", op_index);
    } else {
        std::array<bool, 5> seen_rc{};
        const auto& diffs = *diffs_v->as_arr();
        for (size_t i = 0; i < diffs.size(); ++i) {
            const std::string dpath = "/difficulties/" + std::to_string(i);
            if (!diffs[i].is_obj()) {
                push_issue(out_issues, "invalid_difficulty", "song", expected_song_id, dpath,
                           "difficulty entry must be an object", op_index);
                continue;
            }
            const auto* rc_v = diffs[i].find("ratingClass");
            if (!rc_v || !rc_v->is_num() || !std::isfinite(rc_v->as_num()) ||
                std::trunc(rc_v->as_num()) != rc_v->as_num() ||
                rc_v->as_num() < 0.0 || rc_v->as_num() > 4.0) {
                push_issue(out_issues, "invalid_difficulty", "song", expected_song_id, dpath + "/ratingClass",
                           "difficulty ratingClass must be an integer in 0..4", op_index);
                continue;
            }
            const size_t rc = static_cast<size_t>(rc_v->as_num());
            if (seen_rc[rc]) {
                push_issue(out_issues, "duplicate_difficulty", "song", expected_song_id, dpath + "/ratingClass",
                           "duplicate difficulty ratingClass " + std::to_string(rc), op_index);
                continue;
            }
            seen_rc[rc] = true;
        }
    }

    if (out_issues.size() != before_errors) {
        return std::nullopt;
    }

    std::string err;
    auto normalized = normalize_live_song_json(json::serialize(song_val), expected_song_id, expected_pack_id, &err);
    if (!normalized) {
        push_issue(out_issues, "invalid_field", "song", expected_song_id, "/", err, op_index);
        return std::nullopt;
    }
    return normalized;
}

std::optional<std::string> validate_and_normalize_live_pack_json(
    std::string_view raw_json,
    std::string_view expected_pack_id,
    int32_t op_index,
    std::vector<CatalogValidationIssue>& out_issues) {
    if (raw_json.empty()) {
        push_issue(out_issues, "invalid_field", "pack", expected_pack_id, "/", "pack_json is empty", op_index);
        return std::nullopt;
    }

    JsonVal root;
    std::string parse_err;
    if (!json::MiniJsonParser(raw_json).parse(root, &parse_err) || !root.is_obj()) {
        push_issue(out_issues, "invalid_json", "pack", expected_pack_id, "/",
                   "Invalid pack_json: " + (parse_err.empty() ? "expected JSON object" : parse_err), op_index);
        return std::nullopt;
    }

    JsonVal pack_val = std::move(root);
    if (auto* packs_field = pack_val.find_mut("packs")) {
        if (!packs_field->is_arr() || packs_field->as_arr()->size() != 1 || !(*packs_field->as_arr())[0].is_obj()) {
            push_issue(out_issues, "invalid_field", "pack", expected_pack_id, "/packs",
                       "pack_json 'packs' must be a 1-element object array", op_index);
            return std::nullopt;
        }
        JsonVal inner = std::move(std::get<JsonArray>(packs_field->v)[0]);
        pack_val = std::move(inner);
    }

    const size_t before_errors = out_issues.size();
    auto& pack = std::get<JsonObject>(pack_val.v);
    if (auto* id_v = find_field(pack, "id")) {
        if (!id_v->is_str() || std::get<std::string>(id_v->v) != expected_pack_id) {
            push_issue(out_issues, "id_mismatch", "pack", expected_pack_id, "/id",
                       "pack_json id does not match pack_id", op_index);
        }
    }
    if (auto* parent_v = find_field(pack, "pack_parent")) {
        if (!parent_v->is_null() && !parent_v->is_str()) {
            push_issue(out_issues, "invalid_field", "pack", expected_pack_id, "/pack_parent",
                       "pack_parent must be a string or null", op_index);
        } else if (parent_v->is_str() && parent_v->as_str() == expected_pack_id) {
            push_issue(out_issues, "pack_parent_cycle", "pack", expected_pack_id, "/pack_parent",
                       "Pack cannot be its own parent", op_index);
        }
    }

    if (out_issues.size() != before_errors) {
        return std::nullopt;
    }

    std::string err;
    auto normalized = normalize_live_pack_json(json::serialize(pack_val), expected_pack_id, &err);
    if (!normalized) {
        push_issue(out_issues, "invalid_field", "pack", expected_pack_id, "/", err, op_index);
        return std::nullopt;
    }
    return normalized;
}

std::string extract_pack_parent_from_json(std::string_view pack_json) {
    auto root = json::parse(pack_json);
    if (!root || !root->is_obj()) return {};
    if (const auto* pp = root->find("pack_parent"); pp && pp->is_str()) {
        return pp->as_str();
    }
    return {};
}

} // namespace ark::runtime
