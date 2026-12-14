#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace ark::runtime {

struct JsonPatchOp {
    enum class Kind : uint8_t { Set = 0, Delete = 1, Merge = 2 };
    Kind kind = Kind::Set;
    std::vector<std::string> path; // Nested object keys or 0-based array indices; empty = root
    std::string value_json;        // JSON text for Set/Merge (e.g. "null", "120", "{\"en\":\"Hi\"}")
};

struct CatalogValidationIssue {
    std::string code;
    std::string severity = "error"; // "error" | "warning"
    std::string record_kind;        // "song" | "pack" | ""
    std::string record_id;
    std::string field_path;         // JSON pointer e.g. "/difficulties/0/ratingClass"
    std::string message;
    int32_t op_index = -1;          // 1-based transaction op index if applicable
};

/**
 * Defensive JSON normalizers for native SongDatabase::parseSonglist (0x009AAE78) and
 * SongDatabase::parsePacklist (0x00CFCD90) (Build-ID 74c3213a).
 *
 * Native RapidJSON readers invoke `operator[]` followed directly by `strlen(val.GetString())`
 * without `HasMember` / `IsString` guards on fields such as `chartDesigner`, `jacketDesigner`,
 * `purchase`, `bg`, `artist`, `bpm`, `set`, `title_localized`, etc. Missing or null fields
 * otherwise cause an immediate SIGSEGV (`strlen(nullptr)` at 0x009AF270).
 */
std::optional<std::string> normalize_live_song_json(std::string_view raw_json,
                                                    std::string_view expected_song_id,
                                                    std::string_view expected_pack_id,
                                                    std::string* out_error = nullptr);

std::optional<std::string> normalize_live_pack_json(std::string_view raw_json,
                                                    std::string_view expected_pack_id,
                                                    std::string* out_error = nullptr);

std::optional<std::string> rewrite_live_song_pack_json(std::string_view raw_json,
                                                       std::string_view expected_song_id,
                                                       std::string_view new_pack_id,
                                                       std::string* out_error = nullptr);

/**
 * Applies nested JSON patch operations (Set / Delete / Merge) while preserving
 * field order, untouched unknown fields, and explicit JSON `null` distinct from deletion.
 */
std::optional<std::string> apply_json_patch_to_string(std::string_view raw_json,
                                                      const std::vector<JsonPatchOp>& ops,
                                                      std::string* out_error = nullptr,
                                                      std::string* out_field_path = nullptr);

/**
 * Validates and normalizes a live song or pack JSON object, collecting structured
 * issues with exact JSON pointer field paths.
 */
std::optional<std::string> validate_and_normalize_live_song_json(
    std::string_view raw_json,
    std::string_view expected_song_id,
    std::string_view expected_pack_id,
    int32_t op_index,
    std::vector<CatalogValidationIssue>& out_issues);

std::optional<std::string> validate_and_normalize_live_pack_json(
    std::string_view raw_json,
    std::string_view expected_pack_id,
    int32_t op_index,
    std::vector<CatalogValidationIssue>& out_issues);

std::string extract_pack_parent_from_json(std::string_view pack_json);

} // namespace ark::runtime
