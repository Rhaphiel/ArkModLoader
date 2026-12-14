#include "chart_pipeline/chart_compilation_service.hpp"
#include "chart_pipeline/chart_compilation_internal.hpp"
#include "host/generated/ark_chart_pipeline_api.generated.hpp"
#include "chart_pipeline/chart_sky_geometry.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <cstring>

#include "ark/core/binding_profile.hpp"
#include "ark/core/signature_resolver.hpp"
#include "cocos312/game_string.hpp"
#include "game/targets.hpp"

namespace ark::runtime {

using chart_pipeline_detail::RawPtrVec;
using chart_pipeline_detail::read_at;
using chart_pipeline_detail::write_at;
using chart_pipeline_detail::safe_ptr_vec_count;
using chart_pipeline_detail::rtti_name_of;

namespace {

struct RawVec24 {
    uintptr_t begin = 0;
    uintptr_t end = 0;
    uintptr_t cap = 0;
};
static_assert(sizeof(RawVec24) == 24, "RawVec24 must match AAPCS64 X8 indirect 24-byte vector return");

using ParseAstFn        = void* (*)(void* tokens, uint32_t mode);
using AffParseFn        = void* (*)(const bindings::GameStdString* text, uint32_t mode);
using DestroyFn         = uintptr_t (*)(void* obj);
using ParseStatementFn  = RawVec24 (*)(void* stream, void* ast, uint32_t mode);
using ParseNoteFn       = void* (*)(void* stream);
using ParseGroupFn      = uintptr_t (*)(void* tokens, void* ast_chart, int32_t allow);
using StringSplitFn     = RawVec24 (*)(const bindings::GameStdString* text, const bindings::GameStdString* delim);
using LogicFactoryFn    = void* (*)(void* logic_chart, void* ast_chart, uint32_t mode);
using GetOrCreateArcGroupFn = void* (*)(void* logic_chart, int32_t color, uint8_t mirror);
using RenderFactoryFn   = void* (*)(void* scene, void* notes, void* scene2);
using RenderArcTapFn    = uintptr_t (*)(void* render, void* logic_arctap, void* chart, uint32_t mode, int32_t arctype, int32_t flag);
using ArcMeshInitFn     = uintptr_t (*)(void* mesh, void* first, void* last, void* arc, void* chart, char head, uintptr_t tail, int32_t mode);
using ArcMaterialFn     = uintptr_t (*)(char style, int32_t type, int32_t height, char head, char solid, uint64_t top, uint32_t bottom);
using ArcTapPosFn       = void (*)(void* render, const float* pos, uintptr_t a2, uintptr_t a3);
using TokenReadIdentFn  = void* (*)(void* stream, const bindings::GameStdString* want);
using TokenReadIntFn    = void* (*)(void* stream, const bindings::GameStdString* want);
using TokenReadFloatFn  = void* (*)(void* stream, const bindings::GameStdString* want);
using TokenExpectFn     = void (*)(void* kind, void* stream);
using TimingCtorFn      = void (*)(void* timing);
using TimingInitFn      = bool (*)(void* timing, int32_t time_ms, float raw_bpm, float beats, float speed);
using TimingPushFn      = void (*)(void* group_vec, void* timing);
using RefAutoreleaseFn  = void (*)(void* ref);
using NotePosResolveFn  = void* (*)(void* ast_num, char mirror);

struct PipelineHookState {
    std::atomic<ChartCompilationService*> instance{nullptr};
    std::atomic<uintptr_t> image_base{0};

    std::atomic<void* const*> next_parse_ast{nullptr};
    std::atomic<void* const*> next_aff_parse{nullptr};
    std::atomic<void* const*> next_ast_destroy{nullptr};
    std::atomic<void* const*> next_chart_destroy{nullptr};
    std::atomic<void* const*> next_parse_statement{nullptr};
    std::atomic<void* const*> next_parse_note{nullptr};
    std::atomic<void* const*> next_parse_group{nullptr};
    std::atomic<void* const*> next_string_split{nullptr};
    std::atomic<void* const*> next_logic_factory{nullptr};
    std::atomic<void* const*> next_get_or_create_arc_group{nullptr};
    std::atomic<void* const*> next_render_factory{nullptr};
    std::atomic<void* const*> next_render_arctap_ctor{nullptr};
    std::atomic<void* const*> next_arc_mesh_init{nullptr};
    std::atomic<void* const*> next_arc_material{nullptr};
    std::atomic<void* const*> next_arctap_pos{nullptr};

    std::atomic<uintptr_t> read_ident_addr{0};
    std::atomic<uintptr_t> read_int_addr{0};
    std::atomic<uintptr_t> read_float_addr{0};
    std::atomic<uintptr_t> expect_addr{0};
};

PipelineHookState& pipeline_hook_state() {
    static PipelineHookState s;
    return s;
}

const bindings::ResolvedBindings& active_bindings() noexcept {
    if (auto* svc = pipeline_hook_state().instance.load(std::memory_order_acquire)) {
        return svc->resolved_bindings();
    }
    return bindings::ResolvedBindings::baseline();
}

template <typename Fn>
Fn load_next(const std::atomic<void* const*>& slot_atomic) noexcept {
    void* const* slot = slot_atomic.load(std::memory_order_acquire);
    if (!slot) return nullptr;
    return reinterpret_cast<Fn>(
        reinterpret_cast<const std::atomic<void*>*>(slot)->load(std::memory_order_acquire));
}


// Per-thread active parsing & coloring contexts
struct ParseAstScope {
    void* active_ast = nullptr;
    std::vector<std::pair<int32_t, ArkTimingGroupProps>> pending_groups;
    ParseAstScope* prev = nullptr;
    static thread_local ParseAstScope* current;
    ParseAstScope() : prev(current) { current = this; }
    ~ParseAstScope() { current = prev; }
};
thread_local ParseAstScope* ParseAstScope::current = nullptr;

struct GroupCaptureScope {
    int32_t group_index = 0;
    std::string raw_attrs;
    bool captured = false;
    GroupCaptureScope* prev = nullptr;
    static thread_local GroupCaptureScope* current;
    explicit GroupCaptureScope(int32_t idx) : group_index(idx), prev(current) { current = this; }
    ~GroupCaptureScope() { current = prev; }
};
thread_local GroupCaptureScope* GroupCaptureScope::current = nullptr;

thread_local const ArkTimingGroupProps* t_active_trace_color = nullptr;
thread_local bool t_has_active_trace_color = false;
thread_local ArkTimingGroupProps t_active_trace_color_storage{};
thread_local bool t_in_synthetic_aff_parse = false;

// Reads the current lookahead token identifier text safely.
// Matches baseline ABI (TIDENT: +0 vtable, +8 GameStdString): verifies RTTI contains "TIDENT"
// before reading offset +8, and only refills *tok_global from stream when allow_refill is true.
bool read_current_token_text(void* token_stream, std::string& out_text, bool allow_refill = false) {
    const uintptr_t base = pipeline_hook_state().image_base.load(std::memory_order_acquire);
    if (!base) return false;
    auto** tok_global = reinterpret_cast<void**>(base + active_bindings().gameplay.token_global_rva);
    void* tok = *tok_global;
    if (!tok) {
        if (!allow_refill || !token_stream) return false;
        auto*** cursor = reinterpret_cast<void***>(token_stream);
        if (!cursor || !*cursor) return false;
        tok = *(*cursor)++;
        *tok_global = tok;
    }
    if (!tok) return false;
    const std::string type_name = rtti_name_of(tok);
    if (type_name.find("TIDENT") == std::string::npos) return false;
    // TIDENT payload (GameStdString) sits at offset +8 right after the 8-byte vtable pointer.
    const auto* gs = reinterpret_cast<const bindings::GameStdString*>(
        static_cast<const uint8_t*>(tok) + 8);
    const std::string_view sv = gs->view();
    if (sv.empty() || sv.size() > 64) return false;
    out_text.assign(sv.data(), sv.size());
    return true;
}

bool make_stack_game_string(bindings::GameStdString& out, std::string_view text) noexcept {
    out = bindings::GameStdString::make_borrowed(text);
    return true;
}

bool ops_peek_token_text(void* stream, char* out_buf, size_t buf_size) {
    if (!out_buf || buf_size == 0) return false;
    std::string txt;
    if (!read_current_token_text(stream, txt, /*allow_refill=*/false)) return false;
    const size_t n = std::min(txt.size(), buf_size - 1);
    std::memcpy(out_buf, txt.data(), n);
    out_buf[n] = '\0';
    return true;
}

bool ops_read_ident(void* stream, const char* label, char* out_buf, size_t buf_size) {
    const uintptr_t fn_addr = pipeline_hook_state().read_ident_addr.load(std::memory_order_acquire);
    if (!fn_addr || !stream) return false;
    bindings::GameStdString want{};
    make_stack_game_string(want, label ? label : "identifier");
    void* res = reinterpret_cast<TokenReadIdentFn>(fn_addr)(stream, &want);
    if (!res) return false;
    if (out_buf && buf_size > 0) {
        // Token object layout: +0 vtable, +8 GameStdString
        const auto* gs = reinterpret_cast<const bindings::GameStdString*>(
            static_cast<const uint8_t*>(res) + 8);
        const std::string_view sv = gs->view();
        const size_t n = std::min(sv.size(), buf_size - 1);
        std::memcpy(out_buf, sv.data(), n);
        out_buf[n] = '\0';
    }
    return true;
}

bool ops_read_int(void* stream, const char* label, int32_t* out_val) {
    const uintptr_t fn_addr = pipeline_hook_state().read_int_addr.load(std::memory_order_acquire);
    if (!fn_addr || !stream) return false;
    bindings::GameStdString want{};
    make_stack_game_string(want, label ? label : "int");
    void* res = reinterpret_cast<TokenReadIntFn>(fn_addr)(stream, &want);
    if (!res) return false;
    // Token object layout: +0 vtable, +8 int32_t
    if (out_val) *out_val = read_at<int32_t>(res, 8);
    return true;
}

bool ops_read_float(void* stream, const char* label, float* out_val) {
    const uintptr_t fn_addr = pipeline_hook_state().read_float_addr.load(std::memory_order_acquire);
    if (!fn_addr || !stream) return false;
    bindings::GameStdString want{};
    make_stack_game_string(want, label ? label : "float");
    void* res = reinterpret_cast<TokenReadFloatFn>(fn_addr)(stream, &want);
    if (!res) return false;
    // Token object layout: +0 vtable, +8 float
    if (out_val) *out_val = read_at<float>(res, 8);
    return true;
}

bool ops_expect_descriptor(void* stream, uintptr_t desc_rva) {
    const uintptr_t base = pipeline_hook_state().image_base.load(std::memory_order_acquire);
    const uintptr_t fn_addr = pipeline_hook_state().expect_addr.load(std::memory_order_acquire);
    if (!base || !fn_addr || !stream) return false;
    reinterpret_cast<TokenExpectFn>(fn_addr)(reinterpret_cast<void*>(base + desc_rva), stream);
    return true;
}

bool ops_expect_lparen(void* stream) {
    return ops_expect_descriptor(stream, active_bindings().gameplay.descriptor_lparen_rva);
}
bool ops_expect_rparen(void* stream) {
    return ops_expect_descriptor(stream, active_bindings().gameplay.descriptor_rparen_rva);
}
bool ops_expect_comma(void* stream) {
    return ops_expect_descriptor(stream, active_bindings().gameplay.descriptor_comma_rva);
}
bool ops_expect_semicolon(void* stream) {
    return ops_expect_descriptor(stream, active_bindings().gameplay.descriptor_semicolon_rva);
}

const ArkTokenStreamOps kNativeTokenOps = {
    &ops_peek_token_text,
    &ops_read_ident,
    &ops_read_int,
    &ops_read_float,
    &ops_expect_lparen,
    &ops_expect_rparen,
    &ops_expect_comma,
    &ops_expect_semicolon
};

/* ---------- Static Detour Thunks (chained via NativeHookRegistry) ---------- */

void* hooked_parse_ast(void* tokens, uint32_t mode) {
    auto* svc = pipeline_hook_state().instance.load(std::memory_order_acquire);
    auto next = load_next<ParseAstFn>(pipeline_hook_state().next_parse_ast);
    if (!next) return nullptr;

    if (t_in_synthetic_aff_parse) {
        return next(tokens, mode);
    }

    const uint32_t eff_mode = (svc && svc->is_extended_ast_mode_active()) ? 1u : mode;
    ParseAstScope scope;
    void* root = next(tokens, eff_mode);
    if (svc && root && !scope.pending_groups.empty()) {
        for (const auto& [gidx, props] : scope.pending_groups) {
            svc->record_ast_group_props(root, gidx, props);
        }
    }
    return root;
}

void* hooked_aff_parse(const bindings::GameStdString* text, uint32_t mode) {
    auto next = load_next<AffParseFn>(pipeline_hook_state().next_aff_parse);
    if (!next) return nullptr;

    auto* svc = pipeline_hook_state().instance.load(std::memory_order_acquire);
    INotePipelinePort* notes = svc ? svc->note_pipeline() : nullptr;
    if (!t_in_synthetic_aff_parse && svc && text &&
        svc->sandbox_mode() == ARK_SANDBOX_OFFLINE &&
        (svc->has_aff_preprocessors() || (notes && notes->has_registered_aff_carriers()))) {
        const std::string_view aff_view = text->view();
        if (!aff_view.empty()) {
            std::string preprocessed_aff;
            const bool preprocessed =
                svc->has_aff_preprocessors() && svc->run_aff_preprocessors(
                    aff_view, preprocessed_aff, {.origin = "native_parse", .parse_mode = mode});
            const std::string_view working_view = preprocessed ? std::string_view(preprocessed_aff) : aff_view;

            std::string lowered_aff;
            PendingAffCarriers pending;
            std::string lower_err;
            bool lowered = false;
            if (notes && notes->has_registered_aff_carriers()) {
                if (!lower_custom_aff(*notes, working_view, lowered_aff, pending, lower_err)) {
                    svc->log(ARK_LOG_WARN, "Initial custom AFF lowering failed: " + lower_err);
                } else if (!pending.empty()) {
                    lowered = true;
                }
            }

            if (preprocessed || lowered) {
                const std::string& final_aff = lowered ? lowered_aff : preprocessed_aff;
                bindings::GameStdString lowered_gs{};
                const bool owned_gs = bindings::GameStdStringBridge::init_from_view(&lowered_gs, final_aff);
                if (!owned_gs) {
                    make_stack_game_string(lowered_gs, final_aff);
                }
                void* ast = nullptr;
                try {
                    ast = next(&lowered_gs, mode);
                } catch (const std::exception& e) {
                    svc->log(ARK_LOG_ERROR, std::string("Native AffParse threw after transform: ") + e.what());
                    if (owned_gs) bindings::GameStdStringBridge::destroy(&lowered_gs);
                    throw;
                } catch (...) {
                    svc->log(ARK_LOG_ERROR, "Native AffParse threw unknown exception after transform");
                    if (owned_gs) bindings::GameStdStringBridge::destroy(&lowered_gs);
                    throw;
                }
                if (owned_gs) bindings::GameStdStringBridge::destroy(&lowered_gs);
                if (ast) {
                    if (preprocessed) {
                        svc->latch_not_saved("chart_pipeline_aff_preprocess");
                    }
                    if (!pending.empty()) {
                        const size_t count = pending.size();
                        svc->record_ast_pending_carriers(ast, std::move(pending));
                        svc->latch_not_saved("chart_pipeline_custom_aff_carriers");
                        svc->log(ARK_LOG_INFO,
                                 "Lowered " + std::to_string(count) +
                                     " custom AFF carrier note(s) during initial chart parse");
                    }
                }
                return ast;
            }
        }
    }
    return next(text, mode);
}

uintptr_t hooked_ast_destroy(void* ast) {
    if (auto* svc = pipeline_hook_state().instance.load(std::memory_order_acquire)) {
        svc->on_ast_destroyed(ast);
    }
    auto next = load_next<DestroyFn>(pipeline_hook_state().next_ast_destroy);
    return next ? next(ast) : 0;
}

uintptr_t hooked_chart_destroy(void* chart) {
    if (auto* svc = pipeline_hook_state().instance.load(std::memory_order_acquire)) {
        svc->on_chart_destroyed(chart);
    }
    auto next = load_next<DestroyFn>(pipeline_hook_state().next_chart_destroy);
    return next ? next(chart) : 0;
}

RawVec24 hooked_parse_statement(void* stream, void* ast, uint32_t mode) {
    auto* svc = pipeline_hook_state().instance.load(std::memory_order_acquire);
    auto next = load_next<ParseStatementFn>(pipeline_hook_state().next_parse_statement);
    if (!t_in_synthetic_aff_parse && svc && stream && ParseAstScope::current && svc->has_any_directive()) {
        std::string kw;
        if (read_current_token_text(stream, kw, /*allow_refill=*/true) && svc->has_directive_keyword(kw)) {
            char ident_buf[128]{};
            ops_read_ident(stream, "identifier", ident_buf, sizeof(ident_buf));
            ops_expect_lparen(stream);
            std::vector<std::string> args;
            std::string peek;
            while (read_current_token_text(stream, peek, /*allow_refill=*/true) && args.size() < 32) {
                char arg_buf[128]{};
                if (!ops_read_ident(stream, "arg", arg_buf, sizeof(arg_buf))) break;
                args.emplace_back(arg_buf);
                // Peek next token: if not an ident (e.g., TRParen or TComma), check if comma vs rparen
                const uintptr_t base = pipeline_hook_state().image_base.load(std::memory_order_acquire);
                const uintptr_t tok_rva = svc->resolved_bindings().gameplay.token_global_rva;
                void* next_tok = base ? *reinterpret_cast<void**>(base + tok_rva) : nullptr;
                if (!next_tok) {
                    auto*** cursor = reinterpret_cast<void***>(stream);
                    if (cursor && *cursor) {
                        next_tok = *(*cursor)++;
                        if (base) *reinterpret_cast<void**>(base + tok_rva) = next_tok;
                    }
                }
                if (next_tok && rtti_name_of(next_tok).find("TCOMMA") != std::string::npos) {
                    ops_expect_comma(stream);
                } else {
                    break;
                }
            }
            ops_expect_rparen(stream);
            ops_expect_semicolon(stream);
            if (svc->dispatch_directive(ast, kw, args)) {
                return RawVec24{};
            }
        }
    }
    return next ? next(stream, ast, mode) : RawVec24{};
}

void* hooked_parse_note(void* stream) {
    auto* svc = pipeline_hook_state().instance.load(std::memory_order_acquire);
    if (!t_in_synthetic_aff_parse && svc && stream && ParseAstScope::current && svc->has_any_note_parser()) {
        std::string kw;
        if (read_current_token_text(stream, kw, /*allow_refill=*/false)) {
            if (void* custom_ast = svc->dispatch_note_parser(stream, kw, &kNativeTokenOps)) {
                return custom_ast;
            }
        }
    }
    auto next = load_next<ParseNoteFn>(pipeline_hook_state().next_parse_note);
    return next ? next(stream) : nullptr;
}

uintptr_t hooked_parse_group(void* tokens, void* ast_chart, int32_t allow) {
    auto* svc = pipeline_hook_state().instance.load(std::memory_order_acquire);
    auto next = load_next<ParseGroupFn>(pipeline_hook_state().next_parse_group);
    if (!next) return 0;
    if (t_in_synthetic_aff_parse || !svc || !ParseAstScope::current || !ast_chart) {
        return next(tokens, ast_chart, allow);
    }

    size_t cur_groups = 0;
    const auto gvec = read_at<RawPtrVec>(ast_chart, svc->resolved_bindings().gameplay.ast_timing_groups_vec_offset);
    (void)safe_ptr_vec_count(gvec, cur_groups);
    const int32_t group_idx = static_cast<int32_t>(cur_groups + 1);

    GroupCaptureScope capture(group_idx);
    const int32_t eff_allow = svc->is_extended_ast_mode_active() ? 1 : allow;
    const uintptr_t res = next(tokens, ast_chart, eff_allow);
    if (capture.captured) {
        ArkTimingGroupProps props = ChartCompilationService::parse_standard_timinggroup_attrs(capture.raw_attrs);
        svc->dispatch_timinggroup_attrs(ast_chart, group_idx, capture.raw_attrs, props);
        if (props.anglex_tenths != 0 || props.angley_tenths != 0 || props.has_trace_color != 0) {
            ParseAstScope::current->pending_groups.emplace_back(group_idx, props);
        }
    }
    return res;
}

RawVec24 hooked_string_split(const bindings::GameStdString* text, const bindings::GameStdString* delim) {
    if (GroupCaptureScope::current && text && delim && delim->view() == "_") {
        const std::string_view raw = text->view();
        GroupCaptureScope::current->raw_attrs.assign(raw.data(), raw.size());
        GroupCaptureScope::current->captured = true;
    }
    auto next = load_next<StringSplitFn>(pipeline_hook_state().next_string_split);
    return next ? next(text, delim) : RawVec24{};
}

void* hooked_logic_factory(void* logic_chart, void* ast_chart, uint32_t mode) {
    auto* svc = pipeline_hook_state().instance.load(std::memory_order_acquire);
    auto next = load_next<LogicFactoryFn>(pipeline_hook_state().next_logic_factory);
    if (!next) return nullptr;
    if (!svc || !logic_chart) return next(logic_chart, ast_chart, mode);

    // RAII rollback of AST notes vector in case any pre-build hook temporarily replaces AST notes
    const size_t ast_notes_off = svc->resolved_bindings().gameplay.ast_notes_vec_offset;
    RawPtrVec orig_ast_notes{};
    bool saved_ast_notes = false;
    if (ast_chart) {
        orig_ast_notes = read_at<RawPtrVec>(ast_chart, ast_notes_off);
        saved_ast_notes = true;
    }
    struct AstGuard {
        void* ast;
        size_t off;
        RawPtrVec orig;
        bool active;
        ~AstGuard() {
            if (active && ast) {
                write_at<RawPtrVec>(ast, off, orig);
            }
        }
    } guard{ast_chart, ast_notes_off, orig_ast_notes, saved_ast_notes};

    try {
        svc->dispatch_logic_pre_build(logic_chart, ast_chart, mode);
    } catch (const std::exception& e) {
        svc->log(ARK_LOG_ERROR, std::string("logic_pre_build threw: ") + e.what());
    } catch (...) {
        svc->log(ARK_LOG_ERROR, "logic_pre_build threw unknown exception");
    }

    void* result = nullptr;
    bool built_ok = false;
    try {
        result = build_with_authored_arctap_spans(*svc, logic_chart, ast_chart, mode, next);
        built_ok = true;
    } catch (const std::exception& e) {
        svc->log(ARK_LOG_ERROR, std::string("build_with_sky_ranges threw: ") + e.what());
    } catch (...) {
        svc->log(ARK_LOG_ERROR, "build_with_sky_ranges threw unknown exception");
    }
    if (!built_ok) {
        if (saved_ast_notes && ast_chart) {
            write_at<RawPtrVec>(ast_chart, ast_notes_off, orig_ast_notes);
        }
        result = next(logic_chart, ast_chart, mode);
    }

    try {
        svc->dispatch_logic_post_build(logic_chart, ast_chart, mode);
    } catch (const std::exception& e) {
        svc->log(ARK_LOG_ERROR, std::string("logic_post_build threw: ") + e.what());
    } catch (...) {
        svc->log(ARK_LOG_ERROR, "logic_post_build threw unknown exception");
    }
    return result;
}

void* hooked_get_or_create_arc_group(void* logic_chart, int32_t color, uint8_t mirror) {
    auto next = load_next<GetOrCreateArcGroupFn>(pipeline_hook_state().next_get_or_create_arc_group);
    if (!next) return nullptr;
    auto* svc = pipeline_hook_state().instance.load(std::memory_order_acquire);
    if (svc && logic_chart && svc->sandbox_mode() == ARK_SANDBOX_OFFLINE &&
        svc->active_extended_chart_rules().extended_arc_colors) {
        const bindings::LogicChartView chart_view(logic_chart, svc->resolved_bindings());
        const uint8_t orig_preserve = chart_view.preserve_extra_arc_color();
        const uint8_t has_mirror_map = chart_view.custom_mirror_map_flag();
        const uint8_t ext_rules = chart_view.sky_input_flip();
        if (orig_preserve == 0 && (has_mirror_map == 0 || ext_rules == 0)) {
            if (color >= 2) {
                svc->latch_not_saved("chart_pipeline_extended_arc_colors");
            }
            struct PreserveGuard {
                bindings::LogicChartView chart;
                uint8_t prev;
                ~PreserveGuard() {
                    chart.set_preserve_extra_arc_color(prev);
                }
            } guard{chart_view, orig_preserve};
            chart_view.set_preserve_extra_arc_color(1);
            return next(logic_chart, color, mirror);
        }
    }
    return next(logic_chart, color, mirror);
}

void* hooked_render_factory(void* scene, void* notes, void* scene2) {
    auto next = load_next<RenderFactoryFn>(pipeline_hook_state().next_render_factory);
    return next ? next(scene, notes, scene2) : nullptr;
}

uintptr_t hooked_render_arctap_ctor(void* render, void* logic_arctap, void* logic_chart,
                                    uint32_t mode, int32_t arctype, int32_t flag) {
    auto next = load_next<RenderArcTapFn>(pipeline_hook_state().next_render_arctap_ctor);
    auto* svc = pipeline_hook_state().instance.load(std::memory_order_acquire);
    if (svc) arctype = svc->note_arctap_visual_type(logic_arctap).value_or(arctype);
    const uintptr_t res = next ? next(render, logic_arctap, logic_chart, mode, arctype, flag) : 0;
    if (svc) {
        svc->on_render_arctap_built(render, logic_arctap, logic_chart);
    }
    return res;
}

uintptr_t hooked_arc_mesh_init(void* mesh, void* first, void* last, void* arc, void* chart,
                               char head, uintptr_t tail, int32_t mode) {
    auto next = load_next<ArcMeshInitFn>(pipeline_hook_state().next_arc_mesh_init);
    if (!next) return 0;

    auto* svc = pipeline_hook_state().instance.load(std::memory_order_acquire);
    const bool prev_has = t_has_active_trace_color;
    const ArkTimingGroupProps prev_props = t_active_trace_color_storage;

    bool apply = false;
    if (svc && arc) {
        if (auto props = svc->note_props_for(arc); props && props->has_trace_color) {
            const int32_t void_type = bindings::LogicArcNoteView(arc, svc->resolved_bindings()).void_type();
            if (void_type == 1 || props->override_solid_arc_color) {
                t_active_trace_color_storage = *props;
                t_active_trace_color = &t_active_trace_color_storage;
                t_has_active_trace_color = true;
                apply = true;
            }
        }
    }

    const uintptr_t res = next(mesh, first, last, arc, chart, head, tail, mode);
    if (apply) {
        t_has_active_trace_color = prev_has;
        t_active_trace_color_storage = prev_props;
        t_active_trace_color = prev_has ? &t_active_trace_color_storage : nullptr;
    }
    return res;
}

uintptr_t hooked_arc_material(char style, int32_t type, int32_t height, char head, char solid,
                              uint64_t top, uint32_t bottom) {
    if (t_has_active_trace_color && t_active_trace_color) {
        const uint32_t rgb = static_cast<uint32_t>(t_active_trace_color->trace_r) |
                             (static_cast<uint32_t>(t_active_trace_color->trace_g) << 8) |
                             (static_cast<uint32_t>(t_active_trace_color->trace_b) << 16);
        top = (top & ~uint64_t{0xFFFFFFu}) | rgb;
        bottom = (bottom & 0xFF000000u) | rgb;
    }
    auto next = load_next<ArcMaterialFn>(pipeline_hook_state().next_arc_material);
    return next ? next(style, type, height, head, solid, top, bottom) : 0;
}

void hooked_arctap_position(void* render, const float* pos, uintptr_t a2, uintptr_t a3) {
    auto next = load_next<ArcTapPosFn>(pipeline_hook_state().next_arctap_pos);
    if (next) next(render, pos, a2, a3);
    auto* svc = pipeline_hook_state().instance.load(std::memory_order_acquire);
    if (!svc || !render || !pos) return;

    const auto& b = svc->resolved_bindings();
    const bindings::RenderNoteView rview(render, b);
    void* logic_note = rview.logic_note();
    if (!logic_note) return;
    auto props = svc->note_props_for(logic_note);
    if (!props || (props->anglex_tenths == 0 && props->angley_tenths == 0)) return;

    const float z = static_cast<float>(bindings::LogicNoteView(logic_note, b).progress_z());
    constexpr double kDegTenthsToRad = 3.14159265358979323846 / 1800.0;
    const float rx = static_cast<float>(static_cast<double>(props->anglex_tenths) * kDegTenthsToRad);
    const float ry = static_cast<float>(static_cast<double>(props->angley_tenths) * kDegTenthsToRad);
    const float sx = std::sin(rx), cx = std::cos(rx), sy = std::sin(ry), cy = std::cos(ry);
    const float dx = sy * cx * z;
    const float dy = -sx * z;
    const float dz = (cy * cx - 1.0f) * z;

    const auto cur_pos = rview.position();
    const bindings::RawVec3 xyz{cur_pos.x + dx, cur_pos.y + dy, rview.position_z_field() + dz};
    if (!std::isfinite(xyz.x) || !std::isfinite(xyz.y) || !std::isfinite(xyz.z)) return;
    rview.set_position_3d(xyz);

    // Compensate vertical offset in floor shadow node so it stays grounded without accumulation
    const auto shadow = rview.arctap_ground_shadow();
    if (shadow) {
        const auto spos = shadow.position();
        shadow.set_position_3d(bindings::RawVec3{spos.x, spos.y - dy, shadow.position_z_field()});
    }
}

} // namespace


namespace chart_pipeline_detail {

ChartCompilationService* active_chart_pipeline_instance() noexcept {
    return pipeline_hook_state().instance.load(std::memory_order_acquire);
}

} // namespace chart_pipeline_detail

bool ChartCompilationService::export_to_mod_bus(core::ModBus& mod_bus) {
    pipeline_hook_state().instance.store(this, std::memory_order_release);
    if (mod_bus_ == &mod_bus) return true;
    mod_bus_ = &mod_bus;
    return idl::export_api(*mod_bus_, exported_api_);
}

bool ChartCompilationService::install(const core::IBinaryImage& image,
                                      core::NativeHookRegistry& registry,
                                      core::ModBus* mod_bus) {
    if (hooks_.installed) return true;

    bindings_.set_from_image(image);
    using S = bindings::ChartCompilationSignatures;
    core::SignatureResolver sig(image);
    host_base_ = image.base_address();
    host_op_new_ = reinterpret_cast<void* (*)(size_t)>(image.find_exported_symbol("_Znwm"));
    auto resolve_opt = [&](const core::VerifiedEntry& e) -> uintptr_t {
        auto hit = sig.verify_entry(e);
        return hit ? *hit : 0;
    };

    aff_parse_addr_           = resolve_opt(S::kAffParse);
    ast_destroy_addr_         = resolve_opt(S::kAstDestroy);
    token_read_int_addr_      = resolve_opt(S::kTokenReadInt);
    token_read_float_addr_    = resolve_opt(S::kTokenReadFloat);
    token_read_ident_addr_    = resolve_opt(S::kTokenReadIdent);
    token_expect_addr_        = resolve_opt(S::kTokenExpect);
    timing_ctor_addr_         = resolve_opt(S::kTimingEventCtor);
    timing_init_addr_         = resolve_opt(S::kTimingEventInit);
    timing_push_addr_         = resolve_opt(S::kTimingVecPush);
    ref_autorelease_addr_     = resolve_opt(S::kRefAutorelease);
    note_pos_resolve_addr_    = resolve_opt(S::kNotePosResolve);
    const auto prof = image.binding_profile();
    auto resolve_gate_patch = [&](const core::VerifiedEntry& e,
                                  std::string_view patch_key,
                                  uintptr_t& out_addr) -> std::optional<core::CodeWordChange> {
        out_addr = 0;
        const auto* patch = prof ? prof->find_code_patch(patch_key) : nullptr;
        if (patch && !patch->disabled && patch->sites.size() == 1u) {
            const auto& site = patch->sites.front();
            const auto* symbol = prof->find_symbol(e.name);
            uint32_t expected_word = 0;
            if (symbol && !symbol->disabled && site.symbol == e.name && site.word_offset == 0u) {
                std::memcpy(&expected_word, symbol->expected_bytes.data(), sizeof(expected_word));
                if (expected_word == site.expected_word) {
                    out_addr = resolve_opt(e);
                    if (out_addr) return core::CodeWordChange{out_addr, site.expected_word, site.replacement_word};
                }
            }
        }
        log(ARK_LOG_WARN, std::string("Unavailable code patch for active profile: ") + std::string(patch_key));
        return std::nullopt;
    };

    authored_arctap_gate_patch_ = resolve_gate_patch(
        S::kAuthoredArcTapGate, "ChartCompile.authored_arctap_gate", authored_arctap_gate_);
    scene_control_gate_patch_ = resolve_gate_patch(
        S::kSceneControlGate, "ChartCompile.scenecontrol_gate", scene_control_gate_);
    camera_control_gate_patch_ = resolve_gate_patch(
        S::kCameraControlGate, "ChartCompile.camera_control_gate", camera_control_gate_);

    auto& st = pipeline_hook_state();
    st.instance.store(this, std::memory_order_release);
    st.image_base.store(host_base_, std::memory_order_release);
    st.read_ident_addr.store(token_read_ident_addr_, std::memory_order_release);
    st.read_int_addr.store(token_read_int_addr_, std::memory_order_release);
    st.read_float_addr.store(token_read_float_addr_, std::memory_order_release);
    st.expect_addr.store(token_expect_addr_, std::memory_order_release);

    if (mod_bus) {
        (void)export_to_mod_bus(*mod_bus);
    }

    if (!registry.is_inline_hooking_available()) {
        return false;
    }

    registry_ = &registry;
    constexpr std::string_view kOwner = "ark:chart_pipeline";
    constexpr int32_t kPrio = 500;

    auto chain = [&](const core::VerifiedEntry& entry, void* detour,
                     std::atomic<void* const*>& next_out) -> bool {
        ArkHookResult res{};
        if (!registry.hook_inline_verified(kOwner, entry, detour, kPrio, &res)) {
            return false;
        }
        next_out.store(res.next_fn_slot, std::memory_order_release);
        hook_handles_.push_back(res.handle);
        return true;
    };

    hooks_.ast_parse_hooked = chain(S::kParseAst, reinterpret_cast<void*>(&hooked_parse_ast), st.next_parse_ast);
    hooks_.aff_parse_hooked = chain(S::kAffParse, reinterpret_cast<void*>(&hooked_aff_parse), st.next_aff_parse);
    const bool h_ast_del   = chain(S::kAstDestroy, reinterpret_cast<void*>(&hooked_ast_destroy), st.next_ast_destroy);
    const bool h_cht_del   = chain(S::kChartDestroy, reinterpret_cast<void*>(&hooked_chart_destroy), st.next_chart_destroy);
    const bool h_stmt      = chain(S::kParseStatement, reinterpret_cast<void*>(&hooked_parse_statement), st.next_parse_statement);
    const bool h_note      = chain(S::kParseNote, reinterpret_cast<void*>(&hooked_parse_note), st.next_parse_note);
    hooks_.parser_stage_hooked = hooks_.ast_parse_hooked && hooks_.aff_parse_hooked &&
                                 h_ast_del && h_cht_del && h_stmt && h_note;

    const bool h_group     = chain(S::kParseGroup, reinterpret_cast<void*>(&hooked_parse_group), st.next_parse_group);
    const bool h_split     = chain(S::kStringSplit, reinterpret_cast<void*>(&hooked_string_split), st.next_string_split);
    hooks_.timinggroup_stage_hooked = h_group && h_split && hooks_.ast_parse_hooked;

    hooks_.logic_stage_hooked = chain(S::kLogicFactory, reinterpret_cast<void*>(&hooked_logic_factory), st.next_logic_factory);
    hooks_.arc_group_hooked = chain(S::kGetOrCreateArcGroup, reinterpret_cast<void*>(&hooked_get_or_create_arc_group),
                                   st.next_get_or_create_arc_group);

    const bool h_rfac      = chain(S::kRenderFactory, reinterpret_cast<void*>(&hooked_render_factory), st.next_render_factory);
    const bool h_atctor    = chain(S::kRenderArcTapCtor, reinterpret_cast<void*>(&hooked_render_arctap_ctor), st.next_render_arctap_ctor);
    hooks_.arc_mesh_hooked = chain(S::kArcMeshInit, reinterpret_cast<void*>(&hooked_arc_mesh_init), st.next_arc_mesh_init);
    hooks_.arc_material_hooked = chain(S::kArcMaterial, reinterpret_cast<void*>(&hooked_arc_material), st.next_arc_material);
    const bool h_atpos     = chain(S::kArcTapPosition, reinterpret_cast<void*>(&hooked_arctap_position), st.next_arctap_pos);
    hooks_.render_stage_hooked = h_rfac && h_atctor && h_atpos &&
                                 hooks_.arc_mesh_hooked && hooks_.arc_material_hooked;

    hooks_.installed = hooks_.parser_stage_hooked || hooks_.timinggroup_stage_hooked ||
                       hooks_.logic_stage_hooked || hooks_.render_stage_hooked;

    log(ARK_LOG_INFO,
        "Installed M5.1 native chart pipeline hooks: parser=" +
            std::string(hooks_.parser_stage_hooked ? "1" : "0") +
            " timinggroup=" + (hooks_.timinggroup_stage_hooked ? "1" : "0") +
            " logic=" + (hooks_.logic_stage_hooked ? "1" : "0") +
            " render=" + (hooks_.render_stage_hooked ? "1" : "0") +
            " total_hooks=" + std::to_string(hook_handles_.size()));
    return hooks_.installed;
}

void ChartCompilationService::uninstall() {
    if (mod_bus_) {
        idl::unexport_api(*mod_bus_, exported_api_);
        mod_bus_ = nullptr;
    }
    if (registry_) {
        for (uint64_t h : hook_handles_) {
            registry_->unhook(h);
        }
        hook_handles_.clear();
        registry_ = nullptr;
    }
    hooks_ = {};
    authored_arctap_gate_ = 0;
    scene_control_gate_ = 0;
    camera_control_gate_ = 0;
    authored_arctap_gate_patch_.reset();
    scene_control_gate_patch_.reset();
    camera_control_gate_patch_.reset();
    {
        std::lock_guard lock(mutex_);
        ast_pending_carriers_.clear();
        saved_opacity_baselines_.clear();
    }

    auto& st = pipeline_hook_state();
    st.instance.store(nullptr, std::memory_order_release);
    st.image_base.store(0, std::memory_order_release);
    st.next_parse_ast.store(nullptr, std::memory_order_release);
    st.next_aff_parse.store(nullptr, std::memory_order_release);
    st.next_ast_destroy.store(nullptr, std::memory_order_release);
    st.next_chart_destroy.store(nullptr, std::memory_order_release);
    st.next_parse_statement.store(nullptr, std::memory_order_release);
    st.next_parse_note.store(nullptr, std::memory_order_release);
    st.next_parse_group.store(nullptr, std::memory_order_release);
    st.next_string_split.store(nullptr, std::memory_order_release);
    st.next_logic_factory.store(nullptr, std::memory_order_release);
    st.next_get_or_create_arc_group.store(nullptr, std::memory_order_release);
    st.next_render_factory.store(nullptr, std::memory_order_release);
    st.next_render_arctap_ctor.store(nullptr, std::memory_order_release);
    st.next_arc_mesh_init.store(nullptr, std::memory_order_release);
    st.next_arc_material.store(nullptr, std::memory_order_release);
    st.next_arctap_pos.store(nullptr, std::memory_order_release);
}


void* ChartCompilationService::parse_synthetic_aff(const char* aff_text, uint32_t parse_mode) const {
    auto fn = load_next<AffParseFn>(pipeline_hook_state().next_aff_parse);
    if (!fn && aff_parse_addr_) fn = reinterpret_cast<AffParseFn>(aff_parse_addr_);
    if (!aff_text || !fn) return nullptr;
    bindings::GameStdString input{};
    make_stack_game_string(input, aff_text);

    // Save/clear/restore the host parser's global lookahead token slot so any
    // leftover token from an outer parse cannot corrupt synthetic AFF parsing.
    void** tok_global = host_base_
        ? reinterpret_cast<void**>(host_base_ + bindings_.get().gameplay.token_global_rva)
        : nullptr;
    void* saved_tok = tok_global ? *tok_global : nullptr;
    if (tok_global) *tok_global = nullptr;

    const bool prev = t_in_synthetic_aff_parse;
    t_in_synthetic_aff_parse = true;
    struct SyntheticGuard {
        bool prev_val;
        void** tok_slot;
        void* tok_val;
        ~SyntheticGuard() {
            t_in_synthetic_aff_parse = prev_val;
            if (tok_slot) *tok_slot = tok_val;
        }
    } guard{prev, tok_global, saved_tok};

    try {
        return fn(&input, parse_mode);
    } catch (const std::exception& e) {
        log(ARK_LOG_ERROR, std::string("parse_synthetic_aff threw: ") + e.what());
        return nullptr;
    } catch (...) {
        log(ARK_LOG_ERROR, "parse_synthetic_aff threw unknown exception");
        return nullptr;
    }
}

void ChartCompilationService::destroy_synthetic_ast(void* ast_chart) const {
    auto fn = load_next<DestroyFn>(pipeline_hook_state().next_ast_destroy);
    if (!fn && ast_destroy_addr_) fn = reinterpret_cast<DestroyFn>(ast_destroy_addr_);
    if (!ast_chart || !fn) return;
    fn(ast_chart);
    if (auto del = bindings::GameStdStringBridge::bound_delete_fn()) {
        del(ast_chart);
    } else {
        ::operator delete(ast_chart);
    }
}

} // namespace ark::runtime
