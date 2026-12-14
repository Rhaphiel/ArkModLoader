#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ark::runtime {

enum class AffEventType : uint8_t {
    Timing       = 0,
    Tap          = 1,
    Hold         = 2,
    Arc          = 3,
    Camera       = 4,
    SceneControl = 5,
    Custom       = 6,
};

struct AffTimingGroup {
    int32_t id = 0;               /* 0 = root group, 1..N = timinggroup(...) blocks */
    std::string attributes;       /* e.g. "noinput", "fadingholds,anglex300" */
};

struct AffEvent {
    AffEventType type = AffEventType::Custom;
    int32_t timing_group = 0;

    /* Common timing */
    int32_t time_ms = 0;
    int32_t end_time_ms = 0;

    /* Timing event */
    float bpm = 0.0f;
    float beats = 4.0f;

    /* Tap / Hold lane (supports int 0..5 and float/custom lanes) */
    float lane = 1.0f;

    /* Arc event */
    float x1 = 0.0f;
    float x2 = 0.0f;
    float y1 = 0.0f;
    float y2 = 0.0f;
    std::string easing;           /* "s", "b", "si", "so", "sisi", "siso", "sosi", "soso" */
    int32_t color = 0;            /* 0=blue, 1=red, 2=green, 3=gray */
    std::string fx;               /* "none", "full", "incremental", custom */
    std::string arctype;          /* Raw 10th arc token ("false", "true", "designant", or custom mod token) */
    bool is_skyline = false;
    std::vector<int32_t> arctaps; /* [arctap(t1),arctap(t2),...] */

    /* Camera event */
    float cam_tx = 0.0f;
    float cam_ty = 0.0f;
    float cam_tz = 0.0f;
    float cam_rx = 0.0f;
    float cam_ry = 0.0f;
    float cam_rz = 0.0f;
    std::string cam_easing;
    int32_t duration_ms = 0;

    /* SceneControl event */
    std::string sc_type;
    std::vector<std::string> sc_params;

    /* Custom / unknown mod keyword event */
    std::string custom_keyword;
    std::vector<std::string> custom_args;
    std::string raw_line;
    int32_t source_line = 0;
};

// Positions refer only to the original parse input. They must not survive AST edits.
// Byte ranges are inclusive and one-based, matching Lua string.sub.
struct AffSourceRange {
    int32_t line = 0;
    int32_t first = 0;
    int32_t last = 0;
};

struct AffSourceMap {
    AffSourceRange audio_offset;
    AffSourceRange density_factor;
    std::vector<AffSourceRange> extra_headers;
    std::vector<AffSourceRange> timing_groups;
    std::vector<AffSourceRange> events;
};

struct AffStats {
    size_t timing_count = 0;
    size_t tap_count = 0;
    size_t hold_count = 0;
    size_t arc_count = 0;
    size_t skyline_count = 0;
    size_t arctap_count = 0;
    size_t camera_count = 0;
    size_t scenecontrol_count = 0;
    size_t custom_count = 0;
    size_t timing_group_count = 1;
    int32_t max_time_ms = 0;
};

/**
 * Structured Arcaea Chart (`.aff`) AST Document.
 *
 * Parses and round-trip serializes standard & modded `.aff` files:
 *  - Headers (`AudioOffset`, `TimingPointDensityFactor`, arbitrary custom keys)
 *  - `timing(...)`, `(t,lane)`, `hold(...)`, `arc(...)[arctap(...)]`,
 *    `camera(...)`, `scenecontrol(...)`, `timinggroup(...){ ... };`, and custom mod keywords.
 */
struct AffDocument {
    int32_t audio_offset = 0;
    float timing_point_density_factor = 1.0f;
    bool has_density_factor = false;
    std::vector<std::pair<std::string, std::string>> extra_headers;
    std::vector<AffTimingGroup> timing_groups;
    std::vector<AffEvent> events;

    [[nodiscard]] static AffDocument parse(std::string_view aff_text,
                                           std::vector<std::string>* out_warnings = nullptr,
                                           AffSourceMap* source = nullptr);
    [[nodiscard]] std::string serialize() const;
    [[nodiscard]] AffStats compute_stats() const;
};

} // namespace ark::runtime
