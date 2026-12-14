#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace ark::runtime {

enum class ParserMode : uint8_t {
    Observe = 0,
    Transform = 1,
    Extend = 2,
    Replace = 3,
};

[[nodiscard]] inline const char* parser_mode_name(ParserMode mode) noexcept {
    switch (mode) {
        case ParserMode::Observe:   return "observe";
        case ParserMode::Transform: return "transform";
        case ParserMode::Extend:    return "extend";
        case ParserMode::Replace:   return "replace";
    }
    return "observe";
}

[[nodiscard]] inline std::optional<ParserMode> parse_parser_mode(std::string_view name) noexcept {
    if (name == "observe")   return ParserMode::Observe;
    if (name == "transform") return ParserMode::Transform;
    if (name == "extend")    return ParserMode::Extend;
    if (name == "replace")   return ParserMode::Replace;
    return std::nullopt;
}

enum class ManagedObjectState : uint8_t {
    Draft = 0,
    Constructed = 1,
    Published = 2,
    Invalidated = 3,
    Released = 4,
};

[[nodiscard]] inline const char* managed_object_state_name(ManagedObjectState state) noexcept {
    switch (state) {
        case ManagedObjectState::Draft:       return "draft";
        case ManagedObjectState::Constructed: return "constructed";
        case ManagedObjectState::Published:   return "published";
        case ManagedObjectState::Invalidated: return "invalidated";
        case ManagedObjectState::Released:    return "released";
    }
    return "unknown";
}

struct ParserSourceContext {
    std::string target;       // "song" | "pack" | "aff" | "unlocks"
    std::string origin;       // "direct_parse" | "live_register" | "live_update" | "live_transaction" | "native_parse" | "scene_probe" | "rebuild" | "catalog_load"
    std::string format;       // "json" | "aff" | "xml" | custom format name
    std::string record_id;    // song_id / pack_id / rule_id when known
    std::string owner_mod_id; // caller/owner mod id when known
    int32_t difficulty = -1;
    uint64_t scene_generation = 0;
    uint64_t revision = 0;
    std::optional<uint32_t> parse_mode;
    uint64_t pass_id = 0;
};

struct ParserDiagnosticItem {
    std::string code;
    std::string severity = "error"; // "error" | "warning"
    std::string stage;              // "decode" | "before_parse" | "tokenize" | "statement" | "unknown" | "replace" | "field_migrate" | "after_parse" | "validate" | "construct" | "publish" | "field_apply"
    std::string target;
    std::string record_id;
    std::string path;               // JSON pointer or key path
    std::string owner_mod_id;
    std::string message;
    int32_t line = 0;
    int32_t start_byte = 0;
    int32_t end_byte = 0;
    uint64_t pass_id = 0;
    uint64_t sequence = 0;
};

struct ParserRecordProcessResult {
    bool ok = true;
    bool modified = false;
    bool replaced_native = false;
    std::string text;               // Normalized / transformed text (JSON or AFF)
    std::string ir_json;            // Canonical Unified IR JSON
    std::string error;
    std::vector<ParserDiagnosticItem> diagnostics;
};

struct FieldApplyDisplayState {
    std::string title;
    std::string artist;
    std::string jacket;
    bool unlocked = true;
    std::string lock_hint;
    bool changed = false;
};

struct FieldApplyLaunchState {
    bool allow = true;
    std::string deny_reason;
    std::optional<float> scroll_speed;
    std::optional<std::string> title;
    std::optional<std::string> artist;
    std::optional<std::string> jacket_path;
    std::optional<std::string> aff_override;
    bool changed = false;
};

struct FieldApplyChartState {
    bool mark_not_saved = false;
    bool enable_extended_arc_rules = false;
    bool enable_lower_hidden = false;
    bool changed = false;
};

/**
 * Narrow pure-virtual port for Parser Replacement, Unified IR, Extension Fields,
 * Controlled Managed Object Handles, and Real Consumer Field Application.
 */
class IParserExtensionPort {
public:
    static constexpr std::string_view kPortName = "IParserExtensionPort";

    virtual ~IParserExtensionPort() = default;

    [[nodiscard]] virtual bool has_hooks_for(std::string_view target) const noexcept = 0;
    [[nodiscard]] virtual bool has_field_appliers(std::string_view target,
                                                  std::string_view consumer_stage) const noexcept = 0;

    /* Record-level parse/transform/migrate/validate pipeline invoked by catalog & AFF entry points */
    virtual ParserRecordProcessResult process_source(std::string_view target,
                                                     std::string_view input,
                                                     const ParserSourceContext& ctx) = 0;

    /* Managed object lifecycle notifications (invalidates old handles on rebuild/re-publish/destroy) */
    virtual uint64_t notify_object_published(std::string_view kind,
                                             std::string_view object_id,
                                             std::string_view fields_json,
                                             uint64_t revision,
                                             std::string_view owner_mod_id,
                                             uint64_t existing_handle = 0) = 0;
    virtual void invalidate_objects(std::string_view kind, std::string_view object_id) = 0;
    [[nodiscard]] virtual uint64_t active_object_handle(std::string_view kind,
                                                        std::string_view object_id) const = 0;

    /* Real consumer field application hooks (always safe-fallback on error or mod unload) */
    virtual void apply_song_select_display(std::string_view song_id,
                                           int32_t difficulty,
                                           std::string_view record_json,
                                           FieldApplyDisplayState& io_state) = 0;
    virtual void apply_before_launch(std::string_view song_id,
                                     int32_t difficulty,
                                     int32_t game_mode,
                                     std::string_view record_json,
                                     FieldApplyLaunchState& io_state) = 0;
    virtual void apply_song_cell_update(std::string_view song_id,
                                        int32_t rating_class,
                                        std::string_view record_json,
                                        void* cell_ptr) = 0;
    virtual void apply_chart_build(std::string_view song_id,
                                   int32_t difficulty,
                                   std::string_view record_json,
                                   std::string_view aff_headers_json,
                                   FieldApplyChartState& io_state) = 0;

    virtual void record_native_parse_call(std::string_view target) noexcept = 0;
    virtual void unregister_mod(std::string_view mod_id) = 0;
};

} // namespace ark::runtime
