#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "ark/core/hal.hpp"
#include "ark/core/mod_bus.hpp"
#include "ark/core/native_hook_registry.hpp"
#include "ark_chart_pipeline_api.h"
#include "chart_pipeline/chart_pipeline_port.hpp"
#include "chart_service/aff_carrier_lowering.hpp"
#include "chart_service/parser_extension_port.hpp"
#include "game/views/gameplay_views.hpp"
#include "sandbox_service/isolation_port.hpp"

namespace ark::runtime {

struct ChartCompilationSignatureStatus {
    bool parse_ast_ok = false;
    bool aff_parse_ok = false;
    bool ast_destroy_ok = false;
    bool chart_destroy_ok = false;
    bool parse_statement_ok = false;
    bool parse_note_ok = false;
    bool parse_group_ok = false;
    bool string_split_ok = false;
    bool logic_factory_ok = false;
    bool render_factory_ok = false;
    bool render_arctap_ctor_ok = false;
    bool arc_mesh_init_ok = false;
    bool arc_material_ok = false;
    bool arctap_position_ok = false;
    bool helpers_ok = false;

    [[nodiscard]] bool all_ok() const noexcept {
        return parse_ast_ok && aff_parse_ok && ast_destroy_ok && chart_destroy_ok &&
               parse_statement_ok && parse_note_ok && parse_group_ok && string_split_ok &&
               logic_factory_ok && render_factory_ok && render_arctap_ctor_ok &&
               arc_mesh_init_ok && arc_material_ok && arctap_position_ok && helpers_ok;
    }
};

struct ChartHookStatus {
    bool installed = false;
    bool parser_stage_hooked = false;
    bool timinggroup_stage_hooked = false;
    bool logic_stage_hooked = false;
    bool render_stage_hooked = false;
    bool arc_group_hooked = false;
    bool aff_parse_hooked = false;
    bool ast_parse_hooked = false;
    bool arc_mesh_hooked = false;
    bool arc_material_hooked = false;
};

struct ChartCompilationStatus : ChartHookStatus {
    bool extended_ast_mode_active = false;
    bool scene_control_gate_available = false;
    bool camera_control_gate_available = false;
    bool authored_arctap_gate_available = false;
    size_t registered_directives = 0;
    size_t registered_note_parsers = 0;
    size_t registered_timinggroup_hooks = 0;
    size_t registered_logic_hooks = 0;
    size_t registered_opacity_hooks = 0;
    size_t registered_aff_preprocessors = 0;
};

struct ExtendedChartRulesConfig {
    bool all_scenecontrol = false;    /* Open LogicChart::build 0xECA2EC for all AFF scenecontrol types */
    bool all_camera = false;          /* Open LogicChart::build 0xECA45C for AFF camera() on all songs */
    bool extended_arc_colors = false; /* Hook 0x11AF64C: keep green(2)/3+ arcs & protect mirror colors */
    bool extended_arc_rules = false;  /* Set [LogicChart+0x110]=1 post-build (bg_darken, flipped Z, etc.) */

    [[nodiscard]] bool any() const noexcept {
        return all_scenecontrol || all_camera || extended_arc_colors || extended_arc_rules;
    }
};

struct ChartTimeRange {
    int32_t start_ms;
    int32_t end_ms;
};

struct ChartPrepareSummary {
    std::string song_id;
    int32_t last_note_ms = 0;
};

struct LuaChartBuildSummary {
    uintptr_t logic_chart_token = 0;
    uintptr_t ast_chart_token = 0;
    std::string song_id;
    bool mirror = false;
    float scroll_factor = 1.0f;
    size_t note_count = 0;
    int32_t duration_ms = 0;
    std::vector<ArkTimingInjectionEvent> base_timing;
    std::vector<ChartTimeRange> arcs;
    std::unordered_map<std::string, bool> flags;
};

struct LuaChartBuildMutations {
    bool mark_not_saved = false;
    std::vector<ArkTimingInjectionEvent> timing_events;
    bool enable_lower_hidden = false;
    std::optional<std::vector<ChartTimeRange>> lower_hidden_ranges;
    int32_t lower_hidden_start_z = 200;
    int32_t lower_hidden_end_z = 600;
    float lower_hidden_arc_floor = 0.2f;
    bool widen_color3_arctaps = false;
    float color3_arctap_scale_x = 1.5f;
    std::unordered_set<int32_t> maya_groups;
    bool enable_extended_arc_rules = false;
};

/**
 * Native Chart Compilation Pipeline Service (`TokenStream` -> `AST` -> `LogicFactory` -> `RenderFactory`).
 *
 * Hooks the native chart compilation chain via `NativeHookRegistry`, exports the full
 * `ArkChartPipelineAPI` C-ABI vtable onto `ModBus` (`"ark:chart_pipeline"` v1.0) for Native C++
 * `.so` Mods, and exposes composable directive / timinggroup / post-build / opacity callbacks to
 * Lua 5.4 Mods (`ark.chart_pipeline.*`).
 *
 * All AST / LogicChart mutations automatically latch `OnlineSyncIsolator::latch_chart_not_saved`.
 */
class ChartCompilationService : public IChartPipelinePort {
public:
    using LuaDirectiveFn = std::function<void(uintptr_t ast_token,
                                              std::string_view keyword,
                                              const std::vector<std::string>& args,
                                              std::unordered_map<std::string, bool>& out_flags)>;
    using LuaTimingGroupFn = std::function<void(int32_t group_index,
                                                std::string_view raw_attrs,
                                                ArkTimingGroupProps& io_props)>;
    using LuaChartBuildFn = std::function<void(const LuaChartBuildSummary& summary,
                                               LuaChartBuildMutations& out_mutations)>;
    using ChartSkyRangesFn = std::function<std::vector<ChartTimeRange>(const ChartPrepareSummary&)>;
    using AffPreprocessFn = std::function<std::optional<std::string>(
        std::string_view aff_text, const AffPreprocessContext& context)>;

    explicit ChartCompilationService(ISandboxIsolationPort* isolator = nullptr,
                                     core::ILogger* logger = nullptr);
    ~ChartCompilationService() override;

    ChartCompilationService(const ChartCompilationService&) = delete;
    ChartCompilationService& operator=(const ChartCompilationService&) = delete;

    [[nodiscard]] ChartCompilationSignatureStatus verify_host_signatures(const core::IBinaryImage& image) const;

    void set_bindings(std::shared_ptr<const bindings::ResolvedBindings> bindings) {
        bindings_.set(std::move(bindings));
    }
    [[nodiscard]] const bindings::ResolvedBindings& resolved_bindings() const noexcept {
        return bindings_.get();
    }
    bool export_to_mod_bus(core::ModBus& mod_bus);
    bool install(const core::IBinaryImage& image,
                 core::NativeHookRegistry& registry,
                 core::ModBus* mod_bus = nullptr);
    void uninstall();

    [[nodiscard]] ChartCompilationStatus status() const;
    [[nodiscard]] bool is_installed() const noexcept { return hooks_.installed; }
    void set_sandbox_mode(ArkSandboxMode mode) noexcept { sandbox_mode_.store(mode, std::memory_order_release); }
    [[nodiscard]] ArkSandboxMode sandbox_mode() const noexcept { return sandbox_mode_.load(std::memory_order_acquire); }
    void set_note_pipeline(INotePipelinePort* notes) noexcept { note_pipeline_.store(notes, std::memory_order_release); }
    [[nodiscard]] INotePipelinePort* note_pipeline() const noexcept { return note_pipeline_.load(std::memory_order_acquire); }
    void set_parser_extensions(IParserExtensionPort* parser_ext) noexcept {
        parser_ext_.store(parser_ext, std::memory_order_release);
    }
    [[nodiscard]] IParserExtensionPort* parser_extensions() const noexcept {
        return parser_ext_.load(std::memory_order_acquire);
    }
    void latch_not_saved(std::string_view reason) const {
        if (isolator_) isolator_->latch_chart_not_saved(reason);
    }

    /* Shared configuration */
    bool set_extended_ast_mode(std::string_view mod_id, bool enabled);
    [[nodiscard]] bool is_extended_ast_mode_active() const;
    bool set_authored_arctap_spans(std::string_view mod_id, bool enabled);
    [[nodiscard]] uintptr_t authored_arctap_gate() const;
    [[nodiscard]] std::optional<core::CodeWordChange> authored_arctap_gate_patch() const;
    [[nodiscard]] core::NativeHookRegistry* code_patching_registry() const noexcept {
        return registry_ && registry_->is_code_patching_available() ? registry_ : nullptr;
    }
    bool set_extended_chart_rules(std::string_view mod_id, const ExtendedChartRulesConfig& cfg);
    [[nodiscard]] ExtendedChartRulesConfig active_extended_chart_rules() const;
    [[nodiscard]] uintptr_t scene_control_gate() const;
    [[nodiscard]] uintptr_t camera_control_gate() const;
    [[nodiscard]] std::optional<core::CodeWordChange> scene_control_gate_patch() const;
    [[nodiscard]] std::optional<core::CodeWordChange> camera_control_gate_patch() const;
    void set_authored_arctap_width(void* logic_chart, void* logic_arctap, float width_px);
    [[nodiscard]] std::optional<float> authored_arctap_width(const void* logic_arctap) const override;

    /* Native C-ABI callback registration (also exposed via ModBus "ark:chart_pipeline") */
    uint64_t register_native_note_parser(std::string_view mod_id,
                                         std::string_view keyword,
                                         ArkNativeNoteParserFn fn,
                                         void* user_data);
    uint64_t register_native_directive(std::string_view mod_id,
                                       std::string_view keyword,
                                       ArkNativeDirectiveFn fn,
                                       void* user_data);
    uint64_t register_native_timinggroup_hook(std::string_view mod_id,
                                              ArkTimingGroupAttrFn fn,
                                              void* user_data);
    uint64_t register_native_logic_pre_build(std::string_view mod_id,
                                             int32_t priority,
                                             ArkLogicPreBuildFn fn,
                                             void* user_data);
    uint64_t register_native_logic_post_build(std::string_view mod_id,
                                              int32_t priority,
                                              ArkLogicPostBuildFn fn,
                                              void* user_data) override;
    uint64_t register_native_ast_destroy(std::string_view mod_id,
                                         ArkChartLifetimeFn fn,
                                         void* user_data);
    uint64_t register_native_chart_destroy(std::string_view mod_id,
                                           ArkChartLifetimeFn fn,
                                           void* user_data);
    uint64_t register_native_render_arctap_hook(std::string_view mod_id,
                                                ArkRenderArcTapBuiltFn fn,
                                                void* user_data);
    uint64_t register_native_note_opacity_hook(std::string_view mod_id,
                                               ArkNoteOpacityFn fn,
                                               void* user_data);
    uint64_t register_native_aff_preprocessor(std::string_view mod_id,
                                              int32_t priority,
                                              ArkAffPreprocessFn fn,
                                              void* user_data);
    uint64_t register_native_sky_ranges(std::string_view mod_id,
                                        ArkSkyRangesFn fn,
                                        void* user_data);

    /* Lua-friendly callback registration */
    uint64_t register_lua_directive(std::string_view mod_id,
                                    std::string_view keyword,
                                    LuaDirectiveFn fn);
    uint64_t register_lua_timinggroup_hook(std::string_view mod_id,
                                           LuaTimingGroupFn fn);
    uint64_t register_lua_chart_build_hook(std::string_view mod_id,
                                           int32_t priority,
                                           LuaChartBuildFn fn);
    uint64_t register_sky_ranges(std::string_view mod_id, ChartSkyRangesFn fn);
    [[nodiscard]] std::vector<ChartTimeRange> sky_ranges(const ChartPrepareSummary& chart) const;
    [[nodiscard]] bool has_sky_ranges_hooks() const;
    uint64_t register_aff_preprocess(std::string_view mod_id, int32_t priority, AffPreprocessFn fn);
    [[nodiscard]] bool has_aff_preprocessors() const noexcept override {
        if (has_aff_preprocessors_.load(std::memory_order_acquire)) return true;
        auto* pext = parser_ext_.load(std::memory_order_acquire);
        return pext && pext->has_hooks_for("aff");
    }
    [[nodiscard]] bool run_aff_preprocessors(std::string_view input, std::string& out_transformed,
                                             AffPreprocessContext context = {}) const override;
    [[nodiscard]] bool can_change_sky() const noexcept {
        return hooks_.logic_stage_hooked && aff_parse_addr_ && ast_destroy_addr_ && note_pos_resolve_addr_;
    }

    bool unregister_callback(std::string_view mod_id, uint64_t handle);
    size_t unregister_mod(std::string_view mod_id);

    /* Composable chart & note metadata / mutation primitives */
    bool set_ast_flag(void* ast_chart, std::string_view flag_key, bool value);
    [[nodiscard]] bool get_chart_flag(void* logic_chart, std::string_view flag_key) const;
    bool set_note_props(void* logic_chart, void* logic_note, const ArkTimingGroupProps& props);
    bool set_note_maya_hidden(void* logic_chart, void* logic_note, bool hidden);
    bool set_note_arctap_scale_x(void* logic_chart, void* logic_arctap, float scale_x);
    void set_note_arctap_visual_type(void* logic_chart, void* logic_arctap, int32_t type);
    [[nodiscard]] std::optional<int32_t> note_arctap_visual_type(void* logic_arctap) const;
    bool inject_timing_events(void* logic_chart,
                              const ArkTimingInjectionEvent* events,
                              size_t count);
    bool resolve_note_position(void* ast_lane_num, bool mirror,
                               float* out_x, float* out_y, float* out_lane) const;
    void* parse_synthetic_aff(const char* aff_text, uint32_t parse_mode) const;
    void destroy_synthetic_ast(void* ast_chart) const;

    /* Per-frame RenderNote multiplicative opacity application (invoked from Render*Note::update) */
    void apply_render_note_effects(void* render_note, void* logic_note, uint8_t note_kind) override;

    /* Utility: parses standard `anglexN_angleyM_tracecolRRGGBB` timinggroup attribute tokens */
    static ArkTimingGroupProps parse_standard_timinggroup_attrs(std::string_view raw_attrs) noexcept;

    /* Internal dispatch methods invoked by static C detour thunks */
    bool dispatch_directive(void* ast_chart,
                            std::string_view keyword,
                            const std::vector<std::string>& args);
    bool has_directive_keyword(std::string_view keyword) const;
    [[nodiscard]] bool has_any_directive() const noexcept {
        return has_directives_.load(std::memory_order_acquire);
    }
    [[nodiscard]] bool has_any_note_parser() const noexcept {
        return has_note_parsers_.load(std::memory_order_acquire);
    }
    void* dispatch_note_parser(void* token_stream, std::string_view keyword, const ArkTokenStreamOps* ops);
    void dispatch_timinggroup_attrs(void* ast_chart, int32_t group_index,
                                    std::string_view raw_attrs, ArkTimingGroupProps& io_props);
    void record_ast_group_props(void* ast_chart, int32_t group_index, const ArkTimingGroupProps& props);
    void record_ast_pending_carriers(void* ast_chart, PendingAffCarriers pending);
    void dispatch_logic_pre_build(void* logic_chart, void* ast_chart, uint32_t parse_mode);
    void dispatch_logic_post_build(void* logic_chart, void* ast_chart, uint32_t parse_mode);
    void on_ast_destroyed(void* ast_chart);
    void on_chart_destroyed(void* logic_chart);
    void on_render_arctap_built(void* render_arctap, void* logic_arctap, void* logic_chart);
    [[nodiscard]] std::optional<ArkTimingGroupProps> note_props_for(void* logic_note) const;
    [[nodiscard]] bool is_note_maya_hidden(void* logic_note) const;
    [[nodiscard]] std::optional<float> note_arctap_scale_x(void* logic_arctap) const;
    void log(ArkLogLevel level, std::string_view msg) const;

private:
    struct NoteParserEntry {
        uint64_t handle = 0;
        std::string owner_mod_id;
        std::string keyword;
        ArkNativeNoteParserFn fn = nullptr;
        void* user_data = nullptr;
    };
    struct DirectiveEntry {
        uint64_t handle = 0;
        std::string owner_mod_id;
        std::string keyword;
        ArkNativeDirectiveFn native_fn = nullptr;
        void* user_data = nullptr;
        LuaDirectiveFn lua_fn;
    };
    struct TimingGroupHookEntry {
        uint64_t handle = 0;
        std::string owner_mod_id;
        ArkTimingGroupAttrFn native_fn = nullptr;
        void* user_data = nullptr;
        LuaTimingGroupFn lua_fn;
    };
    struct LogicPreEntry {
        uint64_t handle = 0;
        std::string owner_mod_id;
        int32_t priority = 0;
        ArkLogicPreBuildFn fn = nullptr;
        void* user_data = nullptr;
    };
    struct LogicPostEntry {
        uint64_t handle = 0;
        std::string owner_mod_id;
        int32_t priority = 0;
        ArkLogicPostBuildFn native_fn = nullptr;
        void* user_data = nullptr;
        LuaChartBuildFn lua_fn;
    };
    struct SkyRangesEntry {
        uint64_t handle = 0;
        std::string owner_mod_id;
        ChartSkyRangesFn fn;
    };
    struct AffPreprocessEntry {
        uint64_t handle = 0;
        std::string owner_mod_id;
        int32_t priority = 0;
        AffPreprocessFn fn;
    };
    struct LifetimeEntry {
        uint64_t handle = 0;
        std::string owner_mod_id;
        ArkChartLifetimeFn fn = nullptr;
        void* user_data = nullptr;
    };
    struct RenderArcTapEntry {
        uint64_t handle = 0;
        std::string owner_mod_id;
        ArkRenderArcTapBuiltFn fn = nullptr;
        void* user_data = nullptr;
    };
    struct OpacityHookEntry {
        uint64_t handle = 0;
        std::string owner_mod_id;
        ArkNoteOpacityFn fn = nullptr;
        void* user_data = nullptr;
    };
    struct ChartLowerHiddenRule {
        bool enabled = false;
        int32_t start_z = 200;
        int32_t end_z = 600;
        float arc_floor = 0.2f;
    };
    struct SavedOpacityState {
        uint8_t original_opacity = 255;
        uint8_t last_written_opacity = 255;
        bool original_visible = true;
        bool last_written_visible = true;
    };

    void init_exported_api_table();
    void forget_chart_locked(void* logic_chart);
    void apply_node_opacity_tracked(void* node, float factor, bool control_visibility,
                                    const bindings::ResolvedBindings& b);

    ISandboxIsolationPort* isolator_ = nullptr;
    core::ILogger* logger_ = nullptr;
    core::NativeHookRegistry* registry_ = nullptr;
    core::ModBus* mod_bus_ = nullptr;
    bindings::BindingsHolder bindings_{};
    std::vector<uint64_t> hook_handles_;

    uintptr_t host_base_ = 0;
    uintptr_t aff_parse_addr_ = 0;
    uintptr_t ast_destroy_addr_ = 0;
    uintptr_t token_read_int_addr_ = 0;
    uintptr_t token_read_float_addr_ = 0;
    uintptr_t token_read_ident_addr_ = 0;
    uintptr_t token_expect_addr_ = 0;
    uintptr_t timing_ctor_addr_ = 0;
    uintptr_t timing_init_addr_ = 0;
    uintptr_t timing_push_addr_ = 0;
    uintptr_t ref_autorelease_addr_ = 0;
    uintptr_t note_pos_resolve_addr_ = 0;
    void* (*host_op_new_)(size_t) = nullptr;
    std::atomic<ArkSandboxMode> sandbox_mode_{ARK_SANDBOX_STANDARD};
    std::atomic<INotePipelinePort*> note_pipeline_{nullptr};
    std::atomic<IParserExtensionPort*> parser_ext_{nullptr};

    ChartHookStatus hooks_{};

    std::atomic<bool> has_directives_{false};
    std::atomic<bool> has_note_parsers_{false};
    std::atomic<bool> has_aff_preprocessors_{false};
    std::atomic<bool> has_timinggroup_hooks_{false};
    std::atomic<bool> has_render_arctap_hooks_{false};
    std::atomic<bool> has_render_note_effects_{false};
    std::atomic<bool> has_note_props_{false};
    std::atomic<bool> has_maya_hidden_{false};
    std::atomic<bool> has_arctap_scale_x_{false};
    std::atomic<bool> has_authored_arctap_widths_{false};
    std::atomic<bool> has_arctap_visual_types_{false};

    ArkChartPipelineAPI exported_api_{};

    mutable std::mutex mutex_;
    uint64_t next_handle_ = 1;
    mutable uint64_t next_aff_pass_id_ = 1;
    std::unordered_set<std::string> extended_ast_requesters_;
    std::vector<NoteParserEntry> note_parsers_;
    std::vector<DirectiveEntry> directives_;
    std::vector<TimingGroupHookEntry> timinggroup_hooks_;
    std::vector<LogicPreEntry> logic_pre_hooks_;
    std::vector<LogicPostEntry> logic_post_hooks_;
    std::vector<SkyRangesEntry> sky_ranges_hooks_;
    std::vector<AffPreprocessEntry> aff_preprocess_hooks_;
    std::vector<LifetimeEntry> ast_destroy_hooks_;
    std::vector<LifetimeEntry> chart_destroy_hooks_;
    std::vector<RenderArcTapEntry> render_arctap_hooks_;
    std::vector<OpacityHookEntry> opacity_hooks_;

    // AST-scoped metadata (cleared automatically on AstDestroy)
    std::unordered_map<void*, std::unordered_map<std::string, bool>> ast_flags_;
    std::unordered_map<void*, std::unordered_map<int32_t, ArkTimingGroupProps>> ast_group_props_;
    std::unordered_map<void*, PendingAffCarriers> ast_pending_carriers_;

    // LogicChart-scoped metadata (cleared automatically on ChartDestroy / rebuild)
    std::unordered_map<void*, std::string> chart_song_ids_;
    std::unordered_map<void*, std::unordered_map<std::string, bool>> chart_flags_;
    std::unordered_map<void*, std::vector<void*>> chart_owned_notes_;
    std::unordered_map<void*, ArkTimingGroupProps> note_props_;
    std::unordered_map<void*, bool> note_maya_hidden_;
    std::unordered_map<void*, float> note_arctap_scale_x_;
    std::unordered_map<const void*, float> authored_arctap_widths_;
    std::unordered_set<std::string> authored_arctap_requesters_;
    std::unordered_map<std::string, ExtendedChartRulesConfig> extended_rules_requesters_;
    uintptr_t authored_arctap_gate_ = 0;
    uintptr_t scene_control_gate_ = 0;
    uintptr_t camera_control_gate_ = 0;
    std::optional<core::CodeWordChange> authored_arctap_gate_patch_;
    std::optional<core::CodeWordChange> scene_control_gate_patch_;
    std::optional<core::CodeWordChange> camera_control_gate_patch_;
    std::unordered_map<void*, int32_t> note_arctap_visual_types_;
    std::unordered_map<void*, ChartLowerHiddenRule> note_lower_hidden_rules_;
    std::unordered_map<void*, SavedOpacityState> saved_opacity_baselines_;
};

} // namespace ark::runtime
