#pragma once

#include <algorithm>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

#include "chart_service/parser_extension_service.hpp"
#include "data/json.hpp"

namespace ark::runtime::parser_ext_detail {

using json::JsonArray;
using json::JsonObject;
using json::JsonVal;

inline constexpr size_t kMaxFailureHistory = 64;

inline bool matches_target(std::string_view registered, std::string_view target) noexcept {
    return registered == "*" || registered == target;
}

inline JsonVal* find_obj_field(JsonObject& obj, std::string_view key) {
    for (auto& [k, v] : obj) {
        if (k == key) return &v;
    }
    return nullptr;
}

inline const JsonVal* find_obj_field(const JsonObject& obj, std::string_view key) {
    for (const auto& [k, v] : obj) {
        if (k == key) return &v;
    }
    return nullptr;
}

inline JsonVal* upsert_obj_field(JsonObject& obj, std::string_view key, JsonVal val) {
    for (auto& [k, v] : obj) {
        if (k == key) {
            v = std::move(val);
            return &v;
        }
    }
    obj.emplace_back(std::string(key), std::move(val));
    return &obj.back().second;
}

inline void erase_obj_field(JsonObject& obj, std::string_view key) {
    obj.erase(std::remove_if(obj.begin(), obj.end(),
                             [key](const auto& kv) { return kv.first == key; }),
              obj.end());
}

inline bool value_matches_schema_type(const JsonVal& v, std::string_view type_name) {
    if (type_name.empty() || type_name == "any") return true;
    if (type_name == "string")  return v.is_str();
    if (type_name == "boolean") return v.is_bool();
    if (type_name == "number")  return v.is_num();
    if (type_name == "integer") return v.is_int();
    if (type_name == "table" || type_name == "object") return v.is_obj();
    if (type_name == "array")   return v.is_arr();
    return true;
}

inline bool check_field_constraints(const JsonVal& v, const ParserFieldSpec& spec, std::string& out_msg) {
    if (!value_matches_schema_type(v, spec.type)) {
        out_msg = "Field '" + spec.key + "' expected type '" + spec.type + "'";
        return false;
    }
    if (v.is_num()) {
        const double d = v.as_num();
        if (spec.min_val && d < *spec.min_val) {
            out_msg = "Field '" + spec.key + "' is below minimum " + std::to_string(*spec.min_val);
            return false;
        }
        if (spec.max_val && d > *spec.max_val) {
            out_msg = "Field '" + spec.key + "' exceeds maximum " + std::to_string(*spec.max_val);
            return false;
        }
    }
    if (v.is_str() && !spec.enum_values.empty()) {
        const std::string& s = std::get<std::string>(v.v);
        if (std::find(spec.enum_values.begin(), spec.enum_values.end(), s) == spec.enum_values.end()) {
            out_msg = "Field '" + spec.key + "' value '" + s + "' not in allowed enum";
            return false;
        }
    }
    return true;
}

inline const std::unordered_set<std::string_view>& known_song_keys() {
    static const std::unordered_set<std::string_view> kKeys = {
        "idx", "id", "title_localized", "artist", "artist_localized", "bpm", "bpm_base", "set",
        "purchase", "audioPreview", "audioPreviewEnd", "side", "bg", "bg_inverse", "bg_daynight",
        "date", "version", "difficulties", "remote_dl", "world_unlock", "byd_local_unlock",
        "no_stream", "source_localized", "source_copyright", "search_title", "search_artist",
        "jacket_localized", "category", "songlist_hidden", "deleted"
    };
    return kKeys;
}

inline const std::unordered_set<std::string_view>& known_pack_keys() {
    static const std::unordered_set<std::string_view> kKeys = {
        "id", "section", "plus_character", "name_localized", "description_localized",
        "pack_parent", "img", "cutout_pack_image", "custom_banner", "is_extend_pack",
        "custom_category", "small_pack_image", "is_active_extend_pack_slot"
    };
    return kKeys;
}

inline JsonVal build_source_json(const ParserSourceContext& ctx, std::string_view mode_used) {
    JsonObject src;
    src.emplace_back("origin", JsonVal{ctx.origin.empty() ? std::string("direct_parse") : ctx.origin});
    src.emplace_back("format", JsonVal{ctx.format.empty() ? std::string(ctx.target == "aff" ? "aff" : "json") : ctx.format});
    if (!ctx.owner_mod_id.empty()) src.emplace_back("owner_mod_id", JsonVal{ctx.owner_mod_id});
    if (!ctx.record_id.empty()) src.emplace_back("record_id", JsonVal{ctx.record_id});
    if (ctx.difficulty >= 0) src.emplace_back("difficulty", JsonVal{static_cast<double>(ctx.difficulty)});
    if (ctx.scene_generation > 0) src.emplace_back("scene_generation", JsonVal{static_cast<double>(ctx.scene_generation)});
    if (ctx.revision > 0) src.emplace_back("revision", JsonVal{static_cast<double>(ctx.revision)});
    src.emplace_back("pass_id", JsonVal{static_cast<double>(ctx.pass_id)});
    src.emplace_back("mode_used", JsonVal{std::string(mode_used)});
    return JsonVal{std::move(src)};
}

inline JsonVal make_empty_ir(std::string_view target, std::string_view id,
                             const ParserSourceContext& ctx, std::string_view mode_used) {
    JsonObject ir;
    ir.emplace_back("ir_version", JsonVal{1.0});
    ir.emplace_back("kind", JsonVal{std::string(target)});
    ir.emplace_back("id", JsonVal{std::string(id)});
    ir.emplace_back("source", build_source_json(ctx, mode_used));
    ir.emplace_back("fields", JsonVal{JsonObject{}});
    ir.emplace_back("children", JsonVal{JsonArray{}});
    ir.emplace_back("refs", JsonVal{JsonArray{}});
    ir.emplace_back("unknown", JsonVal{JsonArray{}});
    ir.emplace_back("diagnostics", JsonVal{JsonArray{}});
    return JsonVal{std::move(ir)};
}

inline bool is_valid_unified_ir(const JsonVal& v, std::string_view expected_target, std::string& out_err) {
    if (!v.is_obj()) {
        out_err = "Unified IR must be a JSON object";
        return false;
    }
    const auto* kind_v = v.find("kind");
    if (!kind_v || !kind_v->is_str() || kind_v->as_str().empty()) {
        out_err = "Unified IR missing string 'kind'";
        return false;
    }
    if (!expected_target.empty() && expected_target != "*" && kind_v->as_str() != expected_target) {
        out_err = "Unified IR kind '" + kind_v->as_str() + "' does not match target '" + std::string(expected_target) + "'";
        return false;
    }
    const auto* fields_v = v.find("fields");
    if (!fields_v || !fields_v->is_obj()) {
        out_err = "Unified IR missing object 'fields'";
        return false;
    }
    return true;
}

inline bool navigate_path_const(const JsonVal& root, const std::vector<std::string>& path, const JsonVal*& out) {
    const JsonVal* cur = &root;
    for (const auto& seg : path) {
        if (cur->is_obj()) {
            cur = cur->find(seg);
            if (!cur) return false;
        } else if (cur->is_arr()) {
            const auto& arr = *cur->as_arr();
            size_t idx = 0;
            try {
                size_t pos = 0;
                idx = std::stoull(seg, &pos);
                if (pos != seg.size() || idx >= arr.size()) return false;
            } catch (...) {
                return false;
            }
            cur = &arr[idx];
        } else {
            return false;
        }
    }
    out = cur;
    return true;
}

inline bool set_path_mut(JsonVal& root, const std::vector<std::string>& path, JsonVal val, std::string& err) {
    if (path.empty()) {
        if (!val.is_obj()) {
            err = "Root fields value must be a JSON object";
            return false;
        }
        root = std::move(val);
        return true;
    }
    JsonVal* cur = &root;
    for (size_t i = 0; i + 1 < path.size(); ++i) {
        if (!cur->is_obj()) {
            err = "Cannot traverse non-object field at segment '" + path[i] + "'";
            return false;
        }
        auto& obj = std::get<JsonObject>(cur->v);
        JsonVal* next = find_obj_field(obj, path[i]);
        if (!next) next = upsert_obj_field(obj, path[i], JsonVal{JsonObject{}});
        cur = next;
    }
    if (!cur->is_obj()) {
        err = "Cannot assign field on non-object parent";
        return false;
    }
    upsert_obj_field(std::get<JsonObject>(cur->v), path.back(), std::move(val));
    return true;
}

} // namespace ark::runtime::parser_ext_detail
