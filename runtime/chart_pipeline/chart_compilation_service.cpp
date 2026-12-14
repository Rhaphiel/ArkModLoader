#include "chart_pipeline/chart_compilation_service.hpp"
#include "chart_pipeline/chart_compilation_internal.hpp"
#include "host/generated/ark_chart_pipeline_api.generated.hpp"
#include "chart_pipeline/chart_sky_geometry.hpp"

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstdlib>
#include <cstring>

#include "ark/core/signature_resolver.hpp"
#include "game/targets.hpp"

namespace ark::runtime {

namespace {

int parse_hex_nibble(char c) noexcept {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

bool parse_i32_prefix(std::string_view sv, int32_t& out) noexcept {
    if (sv.empty() || sv.size() > 32) return false;
    char buf[40]{};
    std::memcpy(buf, sv.data(), sv.size());
    char* end = nullptr;
    errno = 0;
    const long long val = std::strtoll(buf, &end, 10);
    if (end == buf || errno == ERANGE || val < INT32_MIN || val > INT32_MAX) return false;
    out = static_cast<int32_t>(val);
    return true;
}

} // namespace

ArkTimingGroupProps ChartCompilationService::parse_standard_timinggroup_attrs(
    std::string_view raw_attrs) noexcept {
    ArkTimingGroupProps p{};
    bool have_x = false;
    bool have_y = false;
    bool have_col = false;
    for (size_t pos = 0; pos <= raw_attrs.size();) {
        size_t end = raw_attrs.find('_', pos);
        if (end == std::string_view::npos) end = raw_attrs.size();
        const std::string_view tok = raw_attrs.substr(pos, end - pos);
        if (!have_x && tok.size() > 6 && tok.substr(0, 6) == "anglex") {
            have_x = true;
            (void)parse_i32_prefix(tok.substr(6), p.anglex_tenths);
        } else if (!have_y && tok.size() > 6 && tok.substr(0, 6) == "angley") {
            have_y = true;
            (void)parse_i32_prefix(tok.substr(6), p.angley_tenths);
        } else if (!have_col && tok.size() == 14 && tok.substr(0, 8) == "tracecol") {
            have_col = true;
            const int r0 = parse_hex_nibble(tok[8]),  r1 = parse_hex_nibble(tok[9]);
            const int g0 = parse_hex_nibble(tok[10]), g1 = parse_hex_nibble(tok[11]);
            const int b0 = parse_hex_nibble(tok[12]), b1 = parse_hex_nibble(tok[13]);
            if (r0 >= 0 && r1 >= 0 && g0 >= 0 && g1 >= 0 && b0 >= 0 && b1 >= 0) {
                p.has_trace_color = 1;
                p.trace_r = static_cast<uint8_t>((r0 << 4) | r1);
                p.trace_g = static_cast<uint8_t>((g0 << 4) | g1);
                p.trace_b = static_cast<uint8_t>((b0 << 4) | b1);
            }
        }
        if (end == raw_attrs.size()) break;
        pos = end + 1;
    }
    return p;
}

ChartCompilationService::ChartCompilationService(ISandboxIsolationPort* isolator, core::ILogger* logger)
    : isolator_(isolator), logger_(logger) {
    init_exported_api_table();
}

ChartCompilationService::~ChartCompilationService() {
    uninstall();
}

void ChartCompilationService::log(ArkLogLevel level, std::string_view msg) const {
    if (logger_) logger_->log(level, "ChartPipeline", msg);
}

ChartCompilationSignatureStatus ChartCompilationService::verify_host_signatures(
    const core::IBinaryImage& image) const {
    using S = bindings::ChartCompilationSignatures;
    core::SignatureResolver sig(image);
    ChartCompilationSignatureStatus st{};
    st.parse_ast_ok          = sig.verify_entry(S::kParseAst).has_value();
    st.aff_parse_ok          = sig.verify_entry(S::kAffParse).has_value();
    st.ast_destroy_ok        = sig.verify_entry(S::kAstDestroy).has_value();
    st.chart_destroy_ok      = sig.verify_entry(S::kChartDestroy).has_value();
    st.parse_statement_ok    = sig.verify_entry(S::kParseStatement).has_value();
    st.parse_note_ok         = sig.verify_entry(S::kParseNote).has_value();
    st.parse_group_ok        = sig.verify_entry(S::kParseGroup).has_value();
    st.string_split_ok       = sig.verify_entry(S::kStringSplit).has_value();
    st.logic_factory_ok      = sig.verify_entry(S::kLogicFactory).has_value();
    st.render_factory_ok     = sig.verify_entry(S::kRenderFactory).has_value();
    st.render_arctap_ctor_ok = sig.verify_entry(S::kRenderArcTapCtor).has_value();
    st.arc_mesh_init_ok      = sig.verify_entry(S::kArcMeshInit).has_value();
    st.arc_material_ok       = sig.verify_entry(S::kArcMaterial).has_value();
    st.arctap_position_ok    = sig.verify_entry(S::kArcTapPosition).has_value();
    st.helpers_ok = sig.verify_entry(S::kTokenReadInt).has_value() &&
                    sig.verify_entry(S::kTokenReadFloat).has_value() &&
                    sig.verify_entry(S::kTokenReadIdent).has_value() &&
                    sig.verify_entry(S::kTokenExpect).has_value() &&
                    sig.verify_entry(S::kTimingEventCtor).has_value() &&
                    sig.verify_entry(S::kTimingEventInit).has_value() &&
                    sig.verify_entry(S::kTimingVecPush).has_value() &&
                    sig.verify_entry(S::kRefAutorelease).has_value() &&
                    sig.verify_entry(S::kNotePosResolve).has_value();
    return st;
}


void ChartCompilationService::init_exported_api_table() {
    const auto chart_pipeline_is_ready = []() -> bool {
        auto* svc = chart_pipeline_detail::active_chart_pipeline_instance();
        return svc && svc->is_installed();
    };
    const auto chart_pipeline_set_extended_ast_mode = [](const char* mod, bool enabled) -> bool {
        auto* svc = chart_pipeline_detail::active_chart_pipeline_instance();
        return svc && mod && svc->set_extended_ast_mode(mod, enabled);
    };
    const auto chart_pipeline_register_note_parser = [](const char* mod, const char* kw,
                                            ArkNativeNoteParserFn fn, void* ud) -> uint64_t {
        auto* svc = chart_pipeline_detail::active_chart_pipeline_instance();
        return (svc && mod && kw) ? svc->register_native_note_parser(mod, kw, fn, ud) : 0;
    };
    const auto chart_pipeline_register_directive = [](const char* mod, const char* kw,
                                          ArkNativeDirectiveFn fn, void* ud) -> uint64_t {
        auto* svc = chart_pipeline_detail::active_chart_pipeline_instance();
        return (svc && mod && kw) ? svc->register_native_directive(mod, kw, fn, ud) : 0;
    };
    const auto chart_pipeline_register_timinggroup_hook = [](const char* mod,
                                                 ArkTimingGroupAttrFn fn, void* ud) -> uint64_t {
        auto* svc = chart_pipeline_detail::active_chart_pipeline_instance();
        return (svc && mod) ? svc->register_native_timinggroup_hook(mod, fn, ud) : 0;
    };
    const auto chart_pipeline_register_logic_pre_build = [](const char* mod, int32_t prio,
                                                ArkLogicPreBuildFn fn, void* ud) -> uint64_t {
        auto* svc = chart_pipeline_detail::active_chart_pipeline_instance();
        return (svc && mod) ? svc->register_native_logic_pre_build(mod, prio, fn, ud) : 0;
    };
    const auto chart_pipeline_register_logic_post_build = [](const char* mod, int32_t prio,
                                                 ArkLogicPostBuildFn fn, void* ud) -> uint64_t {
        auto* svc = chart_pipeline_detail::active_chart_pipeline_instance();
        return (svc && mod) ? svc->register_native_logic_post_build(mod, prio, fn, ud) : 0;
    };
    const auto chart_pipeline_register_ast_destroy = [](const char* mod,
                                            ArkChartLifetimeFn fn, void* ud) -> uint64_t {
        auto* svc = chart_pipeline_detail::active_chart_pipeline_instance();
        return (svc && mod) ? svc->register_native_ast_destroy(mod, fn, ud) : 0;
    };
    const auto chart_pipeline_register_chart_destroy = [](const char* mod,
                                              ArkChartLifetimeFn fn, void* ud) -> uint64_t {
        auto* svc = chart_pipeline_detail::active_chart_pipeline_instance();
        return (svc && mod) ? svc->register_native_chart_destroy(mod, fn, ud) : 0;
    };
    const auto chart_pipeline_register_render_arctap_hook = [](const char* mod,
                                                   ArkRenderArcTapBuiltFn fn, void* ud) -> uint64_t {
        auto* svc = chart_pipeline_detail::active_chart_pipeline_instance();
        return (svc && mod) ? svc->register_native_render_arctap_hook(mod, fn, ud) : 0;
    };
    const auto chart_pipeline_register_note_opacity_hook = [](const char* mod,
                                                  ArkNoteOpacityFn fn, void* ud) -> uint64_t {
        auto* svc = chart_pipeline_detail::active_chart_pipeline_instance();
        return (svc && mod) ? svc->register_native_note_opacity_hook(mod, fn, ud) : 0;
    };
    const auto chart_pipeline_unregister_callback = [](const char* mod, uint64_t h) -> bool {
        auto* svc = chart_pipeline_detail::active_chart_pipeline_instance();
        return svc && mod && svc->unregister_callback(mod, h);
    };
    const auto chart_pipeline_unregister_mod = [](const char* mod) {
        if (auto* svc = chart_pipeline_detail::active_chart_pipeline_instance(); svc && mod) {
            svc->unregister_mod(mod);
        }
    };
    const auto chart_pipeline_set_ast_flag = [](void* ast, const char* key, bool v) -> bool {
        auto* svc = chart_pipeline_detail::active_chart_pipeline_instance();
        return svc && key && svc->set_ast_flag(ast, key, v);
    };
    const auto chart_pipeline_get_chart_flag = [](void* chart, const char* key) -> bool {
        auto* svc = chart_pipeline_detail::active_chart_pipeline_instance();
        return svc && key && svc->get_chart_flag(chart, key);
    };
    const auto chart_pipeline_set_note_props = [](void* chart, void* note, const ArkTimingGroupProps* props) -> bool {
        auto* svc = chart_pipeline_detail::active_chart_pipeline_instance();
        return svc && props && svc->set_note_props(chart, note, *props);
    };
    const auto chart_pipeline_set_note_maya_hidden = [](void* chart, void* note, bool hidden) -> bool {
        auto* svc = chart_pipeline_detail::active_chart_pipeline_instance();
        return svc && svc->set_note_maya_hidden(chart, note, hidden);
    };
    const auto chart_pipeline_set_note_arctap_scale_x = [](void* chart, void* note, float scale_x) -> bool {
        auto* svc = chart_pipeline_detail::active_chart_pipeline_instance();
        return svc && svc->set_note_arctap_scale_x(chart, note, scale_x);
    };
    const auto chart_pipeline_inject_timing_events = [](void* chart, const ArkTimingInjectionEvent* ev, size_t n) -> bool {
        auto* svc = chart_pipeline_detail::active_chart_pipeline_instance();
        return svc && svc->inject_timing_events(chart, ev, n);
    };
    const auto chart_pipeline_resolve_note_position = [](void* num, bool mirror, float* x, float* y, float* lane) -> bool {
        auto* svc = chart_pipeline_detail::active_chart_pipeline_instance();
        return svc && svc->resolve_note_position(num, mirror, x, y, lane);
    };
    const auto chart_pipeline_parse_synthetic_aff = [](const char* aff, uint32_t mode) -> void* {
        auto* svc = chart_pipeline_detail::active_chart_pipeline_instance();
        return svc ? svc->parse_synthetic_aff(aff, mode) : nullptr;
    };
    const auto chart_pipeline_destroy_synthetic_ast = [](void* ast) {
        if (auto* svc = chart_pipeline_detail::active_chart_pipeline_instance()) {
            svc->destroy_synthetic_ast(ast);
        }
    };
    const auto chart_pipeline_register_aff_preprocessor = [](const char* mod, int32_t priority,
                                                             ArkAffPreprocessFn fn, void* ud) -> uint64_t {
        auto* svc = chart_pipeline_detail::active_chart_pipeline_instance();
        return (svc && mod) ? svc->register_native_aff_preprocessor(mod, priority, fn, ud) : 0;
    };
    const auto chart_pipeline_register_sky_ranges = [](const char* mod,
                                                       ArkSkyRangesFn fn, void* ud) -> uint64_t {
        auto* svc = chart_pipeline_detail::active_chart_pipeline_instance();
        return (svc && mod) ? svc->register_native_sky_ranges(mod, fn, ud) : 0;
    };

    exported_api_ = idl::make_ArkChartPipelineAPI(
        chart_pipeline_is_ready,
        chart_pipeline_set_extended_ast_mode,
        chart_pipeline_register_note_parser,
        chart_pipeline_register_directive,
        chart_pipeline_register_timinggroup_hook,
        chart_pipeline_register_logic_pre_build,
        chart_pipeline_register_logic_post_build,
        chart_pipeline_register_ast_destroy,
        chart_pipeline_register_chart_destroy,
        chart_pipeline_register_render_arctap_hook,
        chart_pipeline_register_note_opacity_hook,
        chart_pipeline_unregister_callback,
        chart_pipeline_unregister_mod,
        chart_pipeline_set_ast_flag,
        chart_pipeline_get_chart_flag,
        chart_pipeline_set_note_props,
        chart_pipeline_set_note_maya_hidden,
        chart_pipeline_set_note_arctap_scale_x,
        chart_pipeline_inject_timing_events,
        chart_pipeline_resolve_note_position,
        chart_pipeline_parse_synthetic_aff,
        chart_pipeline_destroy_synthetic_ast,
        chart_pipeline_register_aff_preprocessor,
        chart_pipeline_register_sky_ranges);
}


ChartCompilationStatus ChartCompilationService::status() const {
    std::lock_guard lock(mutex_);
    ChartCompilationStatus s{hooks_};
    s.extended_ast_mode_active = !extended_ast_requesters_.empty();
    s.scene_control_gate_available = scene_control_gate_patch_.has_value();
    s.camera_control_gate_available = camera_control_gate_patch_.has_value();
    s.authored_arctap_gate_available = authored_arctap_gate_patch_.has_value();
    s.registered_directives = directives_.size();
    s.registered_note_parsers = note_parsers_.size();
    s.registered_timinggroup_hooks = timinggroup_hooks_.size();
    s.registered_logic_hooks = logic_pre_hooks_.size() + logic_post_hooks_.size();
    s.registered_opacity_hooks = opacity_hooks_.size();
    s.registered_aff_preprocessors = aff_preprocess_hooks_.size();
    return s;
}

bool ChartCompilationService::set_extended_ast_mode(std::string_view mod_id, bool enabled) {
    if (mod_id.empty()) return false;
    std::lock_guard lock(mutex_);
    if (enabled) extended_ast_requesters_.emplace(mod_id);
    else extended_ast_requesters_.erase(std::string(mod_id));
    return true;
}

bool ChartCompilationService::is_extended_ast_mode_active() const {
    std::lock_guard lock(mutex_);
    return !extended_ast_requesters_.empty();
}

bool ChartCompilationService::set_authored_arctap_spans(std::string_view mod_id, bool enabled) {
    if (mod_id.empty() || (enabled && (!authored_arctap_gate_ || !hooks_.logic_stage_hooked || !hooks_.render_stage_hooked))) {
        return false;
    }
    std::lock_guard lock(mutex_);
    if (enabled) authored_arctap_requesters_.emplace(mod_id);
    else authored_arctap_requesters_.erase(std::string(mod_id));
    return true;
}

uintptr_t ChartCompilationService::authored_arctap_gate() const {
    if (sandbox_mode() != ARK_SANDBOX_OFFLINE) return 0;
    std::lock_guard lock(mutex_);
    return authored_arctap_requesters_.empty() ? 0 : authored_arctap_gate_;
}

std::optional<core::CodeWordChange> ChartCompilationService::authored_arctap_gate_patch() const {
    if (sandbox_mode() != ARK_SANDBOX_OFFLINE) return std::nullopt;
    std::lock_guard lock(mutex_);
    return authored_arctap_requesters_.empty() ? std::nullopt : authored_arctap_gate_patch_;
}

bool ChartCompilationService::set_extended_chart_rules(std::string_view mod_id,
                                                       const ExtendedChartRulesConfig& cfg) {
    if (mod_id.empty()) return false;
    std::lock_guard lock(mutex_);
    if ((cfg.all_scenecontrol && !scene_control_gate_patch_) ||
        (cfg.all_camera && !camera_control_gate_patch_)) {
        return false;
    }
    if (!cfg.any()) {
        extended_rules_requesters_.erase(std::string(mod_id));
    } else {
        extended_rules_requesters_[std::string(mod_id)] = cfg;
    }
    return true;
}

ExtendedChartRulesConfig ChartCompilationService::active_extended_chart_rules() const {
    ExtendedChartRulesConfig agg{};
    if (sandbox_mode() != ARK_SANDBOX_OFFLINE) return agg;
    std::lock_guard lock(mutex_);
    for (const auto& [_, cfg] : extended_rules_requesters_) {
        agg.all_scenecontrol    = agg.all_scenecontrol || cfg.all_scenecontrol;
        agg.all_camera          = agg.all_camera || cfg.all_camera;
        agg.extended_arc_colors = agg.extended_arc_colors || cfg.extended_arc_colors;
        agg.extended_arc_rules  = agg.extended_arc_rules || cfg.extended_arc_rules;
    }
    return agg;
}

uintptr_t ChartCompilationService::scene_control_gate() const {
    if (sandbox_mode() != ARK_SANDBOX_OFFLINE) return 0;
    return active_extended_chart_rules().all_scenecontrol ? scene_control_gate_ : 0;
}

uintptr_t ChartCompilationService::camera_control_gate() const {
    if (sandbox_mode() != ARK_SANDBOX_OFFLINE) return 0;
    return active_extended_chart_rules().all_camera ? camera_control_gate_ : 0;
}

std::optional<core::CodeWordChange> ChartCompilationService::scene_control_gate_patch() const {
    if (sandbox_mode() != ARK_SANDBOX_OFFLINE) return std::nullopt;
    return active_extended_chart_rules().all_scenecontrol ? scene_control_gate_patch_ : std::nullopt;
}

std::optional<core::CodeWordChange> ChartCompilationService::camera_control_gate_patch() const {
    if (sandbox_mode() != ARK_SANDBOX_OFFLINE) return std::nullopt;
    return active_extended_chart_rules().all_camera ? camera_control_gate_patch_ : std::nullopt;
}

void ChartCompilationService::set_authored_arctap_width(void* chart, void* tap, float width_px) {
    std::lock_guard lock(mutex_);
    chart_owned_notes_[chart].push_back(tap);
    authored_arctap_widths_[tap] = width_px;
    has_authored_arctap_widths_.store(true, std::memory_order_release);
}

std::optional<float> ChartCompilationService::authored_arctap_width(const void* tap) const {
    if (sandbox_mode() != ARK_SANDBOX_OFFLINE) return std::nullopt;
    if (!has_authored_arctap_widths_.load(std::memory_order_acquire)) return std::nullopt;
    std::lock_guard lock(mutex_);
    auto it = authored_arctap_widths_.find(tap);
    if (it == authored_arctap_widths_.end() || authored_arctap_requesters_.empty()) return std::nullopt;
    return it->second;
}

uint64_t ChartCompilationService::register_native_note_parser(std::string_view mod_id,
                                                              std::string_view keyword,
                                                              ArkNativeNoteParserFn fn,
                                                              void* user_data) {
    if (mod_id.empty() || keyword.empty() || !fn) return 0;
    std::lock_guard lock(mutex_);
    const uint64_t h = next_handle_++;
    note_parsers_.push_back({h, std::string(mod_id), std::string(keyword), fn, user_data});
    has_note_parsers_.store(true, std::memory_order_release);
    return h;
}

uint64_t ChartCompilationService::register_native_directive(std::string_view mod_id,
                                                            std::string_view keyword,
                                                            ArkNativeDirectiveFn fn,
                                                            void* user_data) {
    if (mod_id.empty() || keyword.empty() || !fn) return 0;
    std::lock_guard lock(mutex_);
    const uint64_t h = next_handle_++;
    directives_.push_back({h, std::string(mod_id), std::string(keyword), fn, user_data, {}});
    has_directives_.store(true, std::memory_order_release);
    return h;
}

uint64_t ChartCompilationService::register_native_timinggroup_hook(std::string_view mod_id,
                                                                   ArkTimingGroupAttrFn fn,
                                                                   void* user_data) {
    if (mod_id.empty() || !fn) return 0;
    std::lock_guard lock(mutex_);
    const uint64_t h = next_handle_++;
    timinggroup_hooks_.push_back({h, std::string(mod_id), fn, user_data, {}});
    has_timinggroup_hooks_.store(true, std::memory_order_release);
    return h;
}

uint64_t ChartCompilationService::register_native_logic_pre_build(std::string_view mod_id,
                                                                  int32_t priority,
                                                                  ArkLogicPreBuildFn fn,
                                                                  void* user_data) {
    if (mod_id.empty() || !fn) return 0;
    std::lock_guard lock(mutex_);
    const uint64_t h = next_handle_++;
    logic_pre_hooks_.push_back({h, std::string(mod_id), priority, fn, user_data});
    std::stable_sort(logic_pre_hooks_.begin(), logic_pre_hooks_.end(),
                     [](const LogicPreEntry& a, const LogicPreEntry& b) { return a.priority > b.priority; });
    return h;
}

uint64_t ChartCompilationService::register_native_logic_post_build(std::string_view mod_id,
                                                                   int32_t priority,
                                                                   ArkLogicPostBuildFn fn,
                                                                   void* user_data) {
    if (mod_id.empty() || !fn) return 0;
    std::lock_guard lock(mutex_);
    const uint64_t h = next_handle_++;
    logic_post_hooks_.push_back({h, std::string(mod_id), priority, fn, user_data, {}});
    std::stable_sort(logic_post_hooks_.begin(), logic_post_hooks_.end(),
                     [](const LogicPostEntry& a, const LogicPostEntry& b) { return a.priority > b.priority; });
    return h;
}

uint64_t ChartCompilationService::register_native_ast_destroy(std::string_view mod_id,
                                                              ArkChartLifetimeFn fn,
                                                              void* user_data) {
    if (mod_id.empty() || !fn) return 0;
    std::lock_guard lock(mutex_);
    const uint64_t h = next_handle_++;
    ast_destroy_hooks_.push_back({h, std::string(mod_id), fn, user_data});
    return h;
}

uint64_t ChartCompilationService::register_native_chart_destroy(std::string_view mod_id,
                                                                ArkChartLifetimeFn fn,
                                                                void* user_data) {
    if (mod_id.empty() || !fn) return 0;
    std::lock_guard lock(mutex_);
    const uint64_t h = next_handle_++;
    chart_destroy_hooks_.push_back({h, std::string(mod_id), fn, user_data});
    return h;
}

uint64_t ChartCompilationService::register_native_render_arctap_hook(std::string_view mod_id,
                                                                     ArkRenderArcTapBuiltFn fn,
                                                                     void* user_data) {
    if (mod_id.empty() || !fn) return 0;
    std::lock_guard lock(mutex_);
    const uint64_t h = next_handle_++;
    render_arctap_hooks_.push_back({h, std::string(mod_id), fn, user_data});
    has_render_arctap_hooks_.store(true, std::memory_order_release);
    return h;
}

uint64_t ChartCompilationService::register_native_note_opacity_hook(std::string_view mod_id,
                                                                    ArkNoteOpacityFn fn,
                                                                    void* user_data) {
    if (mod_id.empty() || !fn) return 0;
    std::lock_guard lock(mutex_);
    const uint64_t h = next_handle_++;
    opacity_hooks_.push_back({h, std::string(mod_id), fn, user_data});
    has_render_note_effects_.store(true, std::memory_order_release);
    return h;
}

uint64_t ChartCompilationService::register_native_aff_preprocessor(std::string_view mod_id,
                                                                   int32_t priority,
                                                                   ArkAffPreprocessFn fn,
                                                                   void* user_data) {
    if (mod_id.empty() || !fn) return 0;
    return register_aff_preprocess(mod_id, priority, [fn, user_data](
        std::string_view input, const AffPreprocessContext&) -> std::optional<std::string> {
        std::string out;
        bool wrote = false;
        struct WriteCtx {
            std::string* out;
            bool* wrote;
        } ctx{&out, &wrote};
        const auto writer = [](const char* data, size_t len, void* raw_ctx) -> bool {
            auto* w = static_cast<WriteCtx*>(raw_ctx);
            if (!w || !w->out || !w->wrote || !data || len == 0 || len > (16u * 1024u * 1024u)) return false;
            w->out->assign(data, len);
            *w->wrote = true;
            return true;
        };
        if (fn(input.data(), input.size(), writer, &ctx, user_data) && wrote) {
            return out;
        }
        return std::nullopt;
    });
}

uint64_t ChartCompilationService::register_native_sky_ranges(std::string_view mod_id,
                                                             ArkSkyRangesFn fn,
                                                             void* user_data) {
    if (mod_id.empty() || !fn) return 0;
    return register_sky_ranges(mod_id, [fn, user_data](const ChartPrepareSummary& chart) -> std::vector<ChartTimeRange> {
        ArkChartTimeRange buf[64]{};
        const size_t n = std::min<size_t>(
            fn(chart.song_id.c_str(), chart.last_note_ms, buf, 64u, user_data), 64u);
        std::vector<ChartTimeRange> out;
        out.reserve(n);
        for (size_t i = 0; i < n; ++i) {
            out.push_back(ChartTimeRange{buf[i].start_ms, buf[i].end_ms});
        }
        return out;
    });
}

uint64_t ChartCompilationService::register_lua_directive(std::string_view mod_id,
                                                         std::string_view keyword,
                                                         LuaDirectiveFn fn) {
    if (mod_id.empty() || keyword.empty() || !fn) return 0;
    std::lock_guard lock(mutex_);
    const uint64_t h = next_handle_++;
    directives_.push_back({h, std::string(mod_id), std::string(keyword), nullptr, nullptr, std::move(fn)});
    has_directives_.store(true, std::memory_order_release);
    return h;
}

uint64_t ChartCompilationService::register_lua_timinggroup_hook(std::string_view mod_id,
                                                                LuaTimingGroupFn fn) {
    if (mod_id.empty() || !fn) return 0;
    std::lock_guard lock(mutex_);
    const uint64_t h = next_handle_++;
    timinggroup_hooks_.push_back({h, std::string(mod_id), nullptr, nullptr, std::move(fn)});
    has_timinggroup_hooks_.store(true, std::memory_order_release);
    return h;
}

uint64_t ChartCompilationService::register_lua_chart_build_hook(std::string_view mod_id,
                                                                int32_t priority,
                                                                LuaChartBuildFn fn) {
    if (mod_id.empty() || !fn) return 0;
    std::lock_guard lock(mutex_);
    const uint64_t h = next_handle_++;
    logic_post_hooks_.push_back({h, std::string(mod_id), priority, nullptr, nullptr, std::move(fn)});
    std::stable_sort(logic_post_hooks_.begin(), logic_post_hooks_.end(),
                     [](const LogicPostEntry& a, const LogicPostEntry& b) { return a.priority > b.priority; });
    return h;
}

uint64_t ChartCompilationService::register_sky_ranges(std::string_view mod_id, ChartSkyRangesFn fn) {
    if (mod_id.empty() || !fn) return 0;
    std::lock_guard lock(mutex_);
    const uint64_t handle = next_handle_++;
    sky_ranges_hooks_.push_back({handle, std::string(mod_id), std::move(fn)});
    return handle;
}

std::vector<ChartTimeRange> ChartCompilationService::sky_ranges(const ChartPrepareSummary& chart) const {
    std::vector<SkyRangesEntry> snapshot;
    {
        std::lock_guard lock(mutex_);
        snapshot = sky_ranges_hooks_;
    }
    std::vector<ChartTimeRange> ranges;
    for (const auto& entry : snapshot) {
        if (isolator_ && !isolator_->allows_playfield_mutation(entry.owner_mod_id)) continue;
        auto spec = entry.fn(chart);
        ranges.insert(ranges.end(), spec.begin(), spec.end());
    }
    return ranges;
}

bool ChartCompilationService::has_sky_ranges_hooks() const {
    std::lock_guard lock(mutex_);
    return !sky_ranges_hooks_.empty();
}

uint64_t ChartCompilationService::register_aff_preprocess(std::string_view mod_id,
                                                          int32_t priority,
                                                          AffPreprocessFn fn) {
    if (mod_id.empty() || !fn) return 0;
    std::lock_guard lock(mutex_);
    const uint64_t handle = next_handle_++;
    aff_preprocess_hooks_.push_back({handle, std::string(mod_id), priority, std::move(fn)});
    std::stable_sort(aff_preprocess_hooks_.begin(), aff_preprocess_hooks_.end(),
                     [](const AffPreprocessEntry& a, const AffPreprocessEntry& b) {
                         return a.priority > b.priority;
                     });
    has_aff_preprocessors_.store(true, std::memory_order_release);
    return handle;
}

bool ChartCompilationService::run_aff_preprocessors(std::string_view input,
                                                    std::string& out_transformed,
                                                    AffPreprocessContext context) const {
    if (sandbox_mode() != ARK_SANDBOX_OFFLINE || input.empty() || !has_aff_preprocessors()) return false;
    std::vector<AffPreprocessEntry> snapshot;
    {
        std::lock_guard lock(mutex_);
        snapshot = aff_preprocess_hooks_;
        context.pass_id = next_aff_pass_id_++;
    }
    auto* pext = parser_ext_.load(std::memory_order_acquire);
    const bool run_parser_ext = pext && pext->has_hooks_for("aff");
    if (snapshot.empty() && !run_parser_ext) return false;

    std::string current;
    bool modified = false;
    for (const auto& entry : snapshot) {
        if (!entry.fn) continue;
        if (isolator_ && !isolator_->allows_playfield_mutation(entry.owner_mod_id)) continue;
        const std::string_view view = modified ? std::string_view(current) : input;
        auto res = entry.fn(view, context);
        if (res && !res->empty() && *res != view) {
            current = std::move(*res);
            modified = true;
        }
    }
    if (run_parser_ext) {
        ParserSourceContext pctx;
        pctx.target = "aff";
        pctx.origin = context.origin.empty() ? "native_parse" : context.origin;
        pctx.format = "aff";
        pctx.record_id = context.song_id;
        pctx.difficulty = context.difficulty;
        pctx.scene_generation = context.scene_generation;
        pctx.revision = context.revision;
        pctx.parse_mode = context.parse_mode;
        const std::string_view view = modified ? std::string_view(current) : input;
        auto pres = pext->process_source("aff", view, pctx);
        if (pres.ok && pres.modified && !pres.text.empty() && pres.text != view) {
            current = std::move(pres.text);
            modified = true;
        }
    }
    if (modified) {
        if (isolator_) isolator_->latch_chart_not_saved("chart_pipeline_aff_preprocess");
        out_transformed = std::move(current);
    }
    return modified;
}

bool ChartCompilationService::unregister_callback(std::string_view mod_id, uint64_t handle) {
    if (handle == 0) return false;
    std::lock_guard lock(mutex_);
    auto erase_from = [&](auto& vec) -> bool {
        const size_t before = vec.size();
        std::erase_if(vec, [&](const auto& e) {
            return e.handle == handle && (mod_id.empty() || e.owner_mod_id == mod_id);
        });
        return vec.size() != before;
    };
    const bool erased =
        erase_from(note_parsers_) || erase_from(directives_) || erase_from(timinggroup_hooks_) ||
        erase_from(logic_pre_hooks_) || erase_from(logic_post_hooks_) || erase_from(sky_ranges_hooks_) ||
        erase_from(aff_preprocess_hooks_) || erase_from(ast_destroy_hooks_) ||
        erase_from(chart_destroy_hooks_) || erase_from(render_arctap_hooks_) || erase_from(opacity_hooks_);
    has_note_parsers_.store(!note_parsers_.empty(), std::memory_order_release);
    has_directives_.store(!directives_.empty(), std::memory_order_release);
    has_aff_preprocessors_.store(!aff_preprocess_hooks_.empty(), std::memory_order_release);
    has_timinggroup_hooks_.store(!timinggroup_hooks_.empty(), std::memory_order_release);
    has_render_arctap_hooks_.store(!render_arctap_hooks_.empty(), std::memory_order_release);
    has_render_note_effects_.store(
        !note_lower_hidden_rules_.empty() || !opacity_hooks_.empty() || !saved_opacity_baselines_.empty(),
        std::memory_order_release);
    return erased;
}

size_t ChartCompilationService::unregister_mod(std::string_view mod_id) {
    if (mod_id.empty()) return 0;
    std::lock_guard lock(mutex_);
    size_t removed = 0;
    removed += extended_ast_requesters_.erase(std::string(mod_id));
    removed += authored_arctap_requesters_.erase(std::string(mod_id));
    removed += extended_rules_requesters_.erase(std::string(mod_id));
    auto erase_mod = [&](auto& vec) {
        const size_t before = vec.size();
        std::erase_if(vec, [&](const auto& e) { return e.owner_mod_id == mod_id; });
        removed += (before - vec.size());
    };
    erase_mod(note_parsers_);
    erase_mod(directives_);
    erase_mod(timinggroup_hooks_);
    erase_mod(logic_pre_hooks_);
    erase_mod(logic_post_hooks_);
    erase_mod(sky_ranges_hooks_);
    erase_mod(aff_preprocess_hooks_);
    erase_mod(ast_destroy_hooks_);
    erase_mod(chart_destroy_hooks_);
    erase_mod(render_arctap_hooks_);
    erase_mod(opacity_hooks_);
    has_note_parsers_.store(!note_parsers_.empty(), std::memory_order_release);
    has_directives_.store(!directives_.empty(), std::memory_order_release);
    has_aff_preprocessors_.store(!aff_preprocess_hooks_.empty(), std::memory_order_release);
    has_timinggroup_hooks_.store(!timinggroup_hooks_.empty(), std::memory_order_release);
    has_render_arctap_hooks_.store(!render_arctap_hooks_.empty(), std::memory_order_release);
    has_render_note_effects_.store(
        !note_lower_hidden_rules_.empty() || !opacity_hooks_.empty() || !saved_opacity_baselines_.empty(),
        std::memory_order_release);
    return removed;
}

bool ChartCompilationService::set_ast_flag(void* ast_chart, std::string_view flag_key, bool value) {
    if (!ast_chart || flag_key.empty()) return false;
    std::lock_guard lock(mutex_);
    ast_flags_[ast_chart][std::string(flag_key)] = value;
    return true;
}

bool ChartCompilationService::get_chart_flag(void* logic_chart, std::string_view flag_key) const {
    if (!logic_chart || flag_key.empty()) return false;
    std::lock_guard lock(mutex_);
    auto it = chart_flags_.find(logic_chart);
    if (it == chart_flags_.end()) return false;
    auto fit = it->second.find(std::string(flag_key));
    return fit != it->second.end() && fit->second;
}

bool ChartCompilationService::set_note_props(void* logic_chart, void* logic_note,
                                             const ArkTimingGroupProps& props) {
    if (!logic_chart || !logic_note) return false;
    std::lock_guard lock(mutex_);
    chart_owned_notes_[logic_chart].push_back(logic_note);
    note_props_[logic_note] = props;
    has_note_props_.store(true, std::memory_order_release);
    return true;
}

bool ChartCompilationService::set_note_maya_hidden(void* logic_chart, void* logic_note, bool hidden) {
    if (!logic_chart || !logic_note) return false;
    std::lock_guard lock(mutex_);
    chart_owned_notes_[logic_chart].push_back(logic_note);
    note_maya_hidden_[logic_note] = hidden;
    if (hidden) has_maya_hidden_.store(true, std::memory_order_release);
    return true;
}

bool ChartCompilationService::set_note_arctap_scale_x(void* logic_chart, void* logic_arctap, float scale_x) {
    if (!logic_chart || !logic_arctap || !std::isfinite(scale_x) || scale_x <= 0.0f) return false;
    std::lock_guard lock(mutex_);
    chart_owned_notes_[logic_chart].push_back(logic_arctap);
    note_arctap_scale_x_[logic_arctap] = scale_x;
    has_arctap_scale_x_.store(true, std::memory_order_release);
    return true;
}


} // namespace ark::runtime
