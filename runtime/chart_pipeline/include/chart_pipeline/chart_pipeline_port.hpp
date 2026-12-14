#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "ark_chart_pipeline_api.h"

namespace ark::runtime {

// Borrowed strings are valid for this synchronous preprocessing pass only.
struct AffPreprocessContext {
    std::string_view origin = "unknown";
    std::string_view song_id{};
    int32_t difficulty = -1;
    uint64_t scene_generation = 0;
    uint64_t revision = 0;
    std::optional<uint32_t> parse_mode{};
    uint64_t pass_id = 0;
};

/**
 * Narrow Pure-Virtual Service Port for Native Chart Compilation Seams (`chart_pipeline`).
 */
class IChartPipelinePort {
public:
    static constexpr std::string_view kPortName = "IChartPipelinePort";

    virtual ~IChartPipelinePort() = default;

    [[nodiscard]] virtual std::optional<float> authored_arctap_width(const void* logic_arctap) const = 0;
    [[nodiscard]] virtual bool has_aff_preprocessors() const noexcept = 0;
    [[nodiscard]] virtual bool run_aff_preprocessors(std::string_view input, std::string& out_transformed,
                                                     AffPreprocessContext context = {}) const = 0;
    virtual uint64_t register_native_logic_post_build(std::string_view mod_id,
                                                      int32_t priority,
                                                      ArkLogicPostBuildFn fn,
                                                      void* user_data) = 0;
    virtual void apply_render_note_effects(void* render_note, void* logic_note, uint8_t note_kind) = 0;
};

} // namespace ark::runtime
