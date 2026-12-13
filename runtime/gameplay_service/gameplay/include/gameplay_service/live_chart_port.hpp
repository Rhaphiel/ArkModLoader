#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "chart_service/aff_document.hpp"
#include "gameplay_service/gameplay_port.hpp"
#include "note_pipeline/note_pipeline_port.hpp"

namespace ark::runtime {

struct LiveNoteSnapshot {
    int32_t note_id = 0;
    NoteKind kind = NoteKind::Unknown;
    int32_t timing_group = 0;
    int32_t timing_group_index = 0;
    int32_t start_time_ms = 0;
    int32_t end_time_ms = 0;
    float lane = -100.0f;      /* [0..5] ground lane, -100 for sky */
    float sky_x = 0.0f;        /* Normalized AFF sky X [0..1] */
    float sky_y = 0.0f;        /* Normalized AFF sky Y [0..1] */
    float end_sky_x = 0.0f;
    float end_sky_y = 0.0f;
    float world_x = 0.0f;      /* Live 3D world X */
    float world_y = 0.0f;      /* Live 3D world Y */
    float world_z = 0.0f;      /* Live 3D world Z */
    int32_t arc_color = -1;    /* 0=blue, 1=red, 2=green, -1=N/A */
    bool is_skyline = false;   /* true for void/skyline trace */
    bool judged = false;
    bool missed = false;
    bool active_in_window = false;
    bool held = false;
    NoteComponents components;
    std::array<Vec3f, 4> hitbox_world{};
    std::array<Vec2f, 4> hitbox_screen{};
    bool hitbox_visible = false;
};

enum class ChartMutationKind : uint8_t {
    AddEvent = 0,
    UpdateEvent = 1,
    RemoveEvent = 2,
    SetHeader = 3,
    ReplaceAll = 4,
};

struct ChartMutationOp {
    ChartMutationKind kind = ChartMutationKind::AddEvent;
    size_t index = 0;
    AffEvent event;
    std::string header_key;
    std::string header_value;
    std::string raw_aff;
};

// The revision and document are copied under the same lock.
struct LiveChartSnapshot {
    AffDocument document;
    uint64_t revision = 0;
};

class ILiveChartPort {
public:
    static constexpr std::string_view kPortName = "ILiveChartPort";
    virtual ~ILiveChartPort() = default;

    [[nodiscard]] virtual ArkNodeHandle scene_handle() const = 0;
    [[nodiscard]] virtual uint64_t chart_revision() const noexcept = 0;
    [[nodiscard]] virtual bool has_hot_rebuild_runtime() const noexcept = 0;
    [[nodiscard]] virtual std::optional<std::string> get_live_aff_text() = 0;
    [[nodiscard]] virtual std::optional<LiveChartSnapshot> live_chart_snapshot() = 0;
    virtual ChartEditResult apply_chart_batch(std::span<const ChartMutationOp> ops,
                                             std::optional<int32_t> preserve_time_ms,
                                             uint64_t expected_revision, void* expected_root) = 0;

    [[nodiscard]] virtual std::vector<LiveNoteSnapshot> query_active_notes(
        int32_t before_ms, int32_t after_ms, bool include_skylines, bool project_hitboxes) const = 0;
    virtual size_t draw_active_hitboxes(ArkNodeHandle node, int32_t before_ms, int32_t after_ms,
                                       float thickness, bool draw_ground_lanes) const = 0;
    [[nodiscard]] virtual std::optional<float> track_depth_at(int32_t time_ms, int32_t group,
                                                            int32_t reference_ms) const = 0;
};

} // namespace ark::runtime
