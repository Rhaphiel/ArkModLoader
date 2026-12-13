/**
 * Standalone Extended Modes Extension — AFF Transforms, Visibility & Gameplay Modifiers.
 */

#include "modes_engine.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <unordered_set>

namespace ark_modes_ext {

std::string format_aff_float(float v) {
    if (!std::isfinite(v)) return "0.00";
    if (std::fabs(v) < 1e-5f) v = 0.0f;
    char buf[48]{};
    const float scaled100 = v * 100.0f;
    const bool exact_2dp = std::fabs(scaled100 - std::round(scaled100)) < 1e-3f;
    const int n = std::snprintf(buf, sizeof(buf), exact_2dp ? "%.2f" : "%.4f", static_cast<double>(v));
    if (n <= 0) return "0.00";
    for (int i = 0; i < n; ++i) {
        if (buf[i] == ',') buf[i] = '.';
    }
    return std::string(buf, static_cast<size_t>(n));
}

namespace {

bool is_ident_char(char c) noexcept {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9') || c == '_';
}

bool is_ws_char(char c) noexcept {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

struct AffTokenSpan {
    size_t pos = 0;
    size_t len = 0;
    [[nodiscard]] std::string_view slice(std::string_view src) const noexcept {
        return (pos <= src.size() && pos + len <= src.size()) ? src.substr(pos, len) : std::string_view{};
    }
};

struct AffBytePatch {
    size_t pos = 0;
    size_t len = 0;
    std::string replacement;
};

struct AffGroundNoteSpan {
    int32_t start_ms = 0;
    int32_t end_ms = 0;
    size_t lane_pos = 0;
    size_t lane_len = 0;
    size_t orig_order = 0;
    int32_t lane_int = -1;
    float lane_float = 0.0f;
    bool is_int = false;
};

bool parse_strict_i32(std::string_view sv, int32_t& out) noexcept {
    if (sv.empty()) return false;
    std::string tmp(sv);
    char* end = nullptr;
    const long v = std::strtol(tmp.c_str(), &end, 10);
    if (end != tmp.c_str() + tmp.size()) return false;
    out = static_cast<int32_t>(v);
    return true;
}

bool parse_strict_f32(std::string_view sv, float& out) noexcept {
    if (sv.empty()) return false;
    std::string tmp(sv);
    char* end = nullptr;
    const float v = std::strtof(tmp.c_str(), &end);
    if (end != tmp.c_str() + tmp.size() || !std::isfinite(v)) return false;
    out = v;
    return true;
}

/* Parses balanced `(...)` argument list starting at `open_paren`, splitting top-level comma args. */
bool parse_paren_args(std::string_view src,
                      size_t open_paren,
                      std::vector<AffTokenSpan>& out_args,
                      size_t& out_after_close) {
    out_args.clear();
    if (open_paren >= src.size() || src[open_paren] != '(') return false;
    size_t i = open_paren + 1;
    int depth = 1;
    size_t tok_start = i;
    auto flush_arg = [&](size_t end_pos) {
        size_t s = tok_start;
        size_t e = end_pos;
        while (s < e && is_ws_char(src[s])) ++s;
        while (e > s && is_ws_char(src[e - 1])) --e;
        out_args.push_back(AffTokenSpan{s, e - s});
    };
    while (i < src.size()) {
        const char c = src[i];
        if (c == '(') {
            ++depth;
        } else if (c == ')') {
            --depth;
            if (depth == 0) {
                flush_arg(i);
                out_after_close = i + 1;
                return true;
            }
        } else if (c == ',' && depth == 1) {
            flush_arg(i);
            tok_start = i + 1;
        }
        ++i;
    }
    return false;
}

std::optional<std::string> transform_aff_for_modifiers(std::string_view aff,
                                                       bool want_mirror,
                                                       bool want_random,
                                                       bool want_s_random) {
    if (aff.empty() || (!want_mirror && !want_random && !want_s_random)) return std::nullopt;

    // Locate the `-` header/body separator line.
    size_t body_pos = 0;
    bool found_sep = false;
    size_t line_start = 0;
    while (line_start < aff.size()) {
        size_t nl = aff.find('\n', line_start);
        const size_t line_end = (nl == std::string_view::npos) ? aff.size() : nl;
        size_t s = line_start;
        size_t e = line_end;
        while (s < e && is_ws_char(aff[s])) ++s;
        while (e > s && is_ws_char(aff[e - 1])) --e;
        if (e - s == 1 && aff[s] == '-') {
            body_pos = (nl == std::string_view::npos) ? aff.size() : (nl + 1);
            found_sep = true;
            break;
        }
        if (nl == std::string_view::npos) break;
        line_start = nl + 1;
    }
    if (!found_sep || body_pos >= aff.size()) return std::nullopt;

    std::vector<AffGroundNoteSpan> ground_notes;
    std::vector<AffBytePatch> patches;
    std::vector<AffTokenSpan> args;
    size_t i = body_pos;
    size_t order_counter = 0;

    while (i < aff.size()) {
        const char c = aff[i];
        if (is_ws_char(c) || c == ';' || c == '{' || c == '}' || c == '[' || c == ']' || c == ',') {
            ++i;
            continue;
        }
        if (c == '/' && i + 1 < aff.size() && aff[i + 1] == '/') {
            const size_t nl = aff.find('\n', i + 2);
            i = (nl == std::string_view::npos) ? aff.size() : (nl + 1);
            continue;
        }
        if (c == '(') {
            size_t after = i + 1;
            if (parse_paren_args(aff, i, args, after) && args.size() == 2) {
                int32_t t_ms = 0;
                int32_t lane_i = -1;
                float lane_f = 0.0f;
                const std::string_view lane_sv = args[1].slice(aff);
                if (parse_strict_i32(args[0].slice(aff), t_ms)) {
                    if (parse_strict_i32(lane_sv, lane_i)) {
                        ground_notes.push_back(AffGroundNoteSpan{
                            t_ms, t_ms, args[1].pos, args[1].len, order_counter++, lane_i,
                            static_cast<float>(lane_i), true});
                    } else if (parse_strict_f32(lane_sv, lane_f)) {
                        ground_notes.push_back(AffGroundNoteSpan{
                            t_ms, t_ms, args[1].pos, args[1].len, order_counter++, -1, lane_f, false});
                    }
                }
            }
            i = after;
            continue;
        }
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_') {
            const size_t kw_start = i;
            while (i < aff.size() && is_ident_char(aff[i])) ++i;
            const std::string_view kw = aff.substr(kw_start, i - kw_start);
            while (i < aff.size() && (aff[i] == ' ' || aff[i] == '\t')) ++i;
            if (i < aff.size() && aff[i] == '(') {
                size_t after = i + 1;
                if (parse_paren_args(aff, i, args, after)) {
                    if (kw == "hold" && args.size() == 3) {
                        int32_t t1 = 0, t2 = 0, lane_i = -1;
                        float lane_f = 0.0f;
                        const std::string_view lane_sv = args[2].slice(aff);
                        if (parse_strict_i32(args[0].slice(aff), t1) &&
                            parse_strict_i32(args[1].slice(aff), t2)) {
                            if (parse_strict_i32(lane_sv, lane_i)) {
                                ground_notes.push_back(AffGroundNoteSpan{
                                    t1, std::max(t1, t2), args[2].pos, args[2].len, order_counter++,
                                    lane_i, static_cast<float>(lane_i), true});
                            } else if (parse_strict_f32(lane_sv, lane_f)) {
                                ground_notes.push_back(AffGroundNoteSpan{
                                    t1, std::max(t1, t2), args[2].pos, args[2].len, order_counter++,
                                    -1, lane_f, false});
                            }
                        }
                    } else if (want_mirror && kw == "arc" && args.size() >= 10) {
                        float x1 = 0.0f, x2 = 0.0f;
                        int32_t color = 0;
                        if (parse_strict_f32(args[2].slice(aff), x1) &&
                            parse_strict_f32(args[3].slice(aff), x2)) {
                            patches.push_back(AffBytePatch{args[2].pos, args[2].len, format_aff_float(1.0f - x1)});
                            patches.push_back(AffBytePatch{args[3].pos, args[3].len, format_aff_float(1.0f - x2)});
                        }
                        const std::string_view sky = args[9].slice(aff);
                        const bool is_solid = (sky == "false" || sky == "0");
                        if (is_solid && parse_strict_i32(args[7].slice(aff), color) &&
                            (color == 0 || color == 1)) {
                            patches.push_back(AffBytePatch{args[7].pos, args[7].len, color == 0 ? "1" : "0"});
                        }
                    } else if (want_mirror && kw == "flick" && args.size() >= 5) {
                        float x = 0.0f, vx = 0.0f;
                        if (parse_strict_f32(args[1].slice(aff), x)) {
                            patches.push_back(AffBytePatch{args[1].pos, args[1].len, format_aff_float(1.0f - x)});
                        }
                        if (parse_strict_f32(args[3].slice(aff), vx)) {
                            patches.push_back(AffBytePatch{args[3].pos, args[3].len, format_aff_float(-vx)});
                        }
                    }
                }
                i = after;
                continue;
            }
            continue;
        }
        ++i;
    }

    if (want_mirror) {
        for (const auto& g : ground_notes) {
            if (g.is_int && g.lane_int >= 0 && g.lane_int <= 5) {
                patches.push_back(AffBytePatch{g.lane_pos, g.lane_len, std::to_string(5 - g.lane_int)});
            } else if (!g.is_int) {
                patches.push_back(AffBytePatch{g.lane_pos, g.lane_len, format_aff_float(5.0f - g.lane_float)});
            }
        }
    } else if (want_random) {
        // Pick deterministically from the 23 non-identity permutations of lanes {1, 2, 3, 4}.
        std::array<int32_t, 4> p{1, 2, 3, 4};
        std::vector<std::array<int32_t, 4>> perms;
        perms.reserve(23);
        while (std::next_permutation(p.begin(), p.end())) {
            perms.push_back(p);
        }
        const auto& chosen = perms[static_cast<size_t>(hash_fnv1a64(aff) % perms.size())];
        for (const auto& g : ground_notes) {
            if (g.is_int && g.lane_int >= 1 && g.lane_int <= 4) {
                patches.push_back(AffBytePatch{
                    g.lane_pos, g.lane_len, std::to_string(chosen[static_cast<size_t>(g.lane_int - 1)])});
            }
        }
    } else if (want_s_random) {
        std::vector<size_t> idxs;
        idxs.reserve(ground_notes.size());
        for (size_t k = 0; k < ground_notes.size(); ++k) {
            if (ground_notes[k].is_int && ground_notes[k].lane_int >= 1 && ground_notes[k].lane_int <= 4) {
                idxs.push_back(k);
            }
        }
        std::sort(idxs.begin(), idxs.end(), [&](size_t a, size_t b) {
            const auto& na = ground_notes[a];
            const auto& nb = ground_notes[b];
            if (na.start_ms != nb.start_ms) return na.start_ms < nb.start_ms;
            if (na.end_ms != nb.end_ms) return na.end_ms < nb.end_ms;
            return na.orig_order < nb.orig_order;
        });

        uint64_t rng = hash_fnv1a64(aff) ^ 0x5352414E444F4D55ULL;
        std::array<int32_t, 4> busy_until{-1000000, -1000000, -1000000, -1000000};
        size_t pos = 0;
        while (pos < idxs.size()) {
            const int32_t chord_t = ground_notes[idxs[pos]].start_ms;
            size_t end_grp = pos + 1;
            while (end_grp < idxs.size() && (ground_notes[idxs[end_grp]].start_ms - chord_t) <= 2) {
                ++end_grp;
            }
            uint8_t used_mask = 0;
            for (size_t k = pos; k < end_grp; ++k) {
                const auto& n = ground_notes[idxs[k]];
                std::vector<int32_t> tier1;
                std::vector<int32_t> tier2;
                std::vector<int32_t> tier3;
                int32_t min_busy = std::numeric_limits<int32_t>::max();
                for (int32_t l = 0; l < 4; ++l) {
                    if ((used_mask & (1u << l)) != 0) continue;
                    if (n.start_ms >= busy_until[static_cast<size_t>(l)] + 160) {
                        tier1.push_back(l);
                    } else if (n.start_ms >= busy_until[static_cast<size_t>(l)] + 20) {
                        tier2.push_back(l);
                    }
                    min_busy = std::min(min_busy, busy_until[static_cast<size_t>(l)]);
                }
                for (int32_t l = 0; l < 4; ++l) {
                    if ((used_mask & (1u << l)) == 0 && busy_until[static_cast<size_t>(l)] == min_busy) {
                        tier3.push_back(l);
                    }
                }
                const auto& pool = !tier1.empty() ? tier1 : (!tier2.empty() ? tier2 : tier3);
                int32_t lane0 = n.lane_int - 1;
                if (!pool.empty()) {
                    lane0 = pool[static_cast<size_t>(splitmix64(rng) % pool.size())];
                }
                used_mask |= static_cast<uint8_t>(1u << lane0);
                busy_until[static_cast<size_t>(lane0)] =
                    std::max(busy_until[static_cast<size_t>(lane0)], n.end_ms);
                patches.push_back(AffBytePatch{n.lane_pos, n.lane_len, std::to_string(lane0 + 1)});
            }
            pos = end_grp;
        }
    }

    if (patches.empty()) return std::nullopt;
    std::sort(patches.begin(), patches.end(), [](const AffBytePatch& a, const AffBytePatch& b) {
        return a.pos < b.pos;
    });

    std::string out;
    out.reserve(aff.size() + patches.size() * 4);
    size_t cursor = 0;
    for (const auto& p : patches) {
        if (p.pos < cursor || p.pos + p.len > aff.size()) continue;
        out.append(aff.data() + cursor, p.pos - cursor);
        out.append(p.replacement);
        cursor = p.pos + p.len;
    }
    out.append(aff.data() + cursor, aff.size() - cursor);
    if (out == aff) return std::nullopt;
    return out;
}

float evaluate_visibility_factor(bool want_sudden,
                                 float cutoff_z,
                                 float fade_start_z,
                                 float fade_end_z,
                                 float z,
                                 uint8_t kind) noexcept {
    if (want_sudden) {
        const float hide_edge = cutoff_z - 150.0f;
        const float show_edge = cutoff_z + 250.0f;
        if (z <= hide_edge) return 0.0f;
        if (z >= show_edge) return 1.0f;
        return std::clamp((z - hide_edge) / (show_edge - hide_edge), 0.0f, 1.0f);
    }
    // Hidden+: notes fade from fade_start_z (more negative) down to fade_end_z (closer to 0).
    const float min_a = (kind == kNoteKindArc) ? 0.20f : 0.0f;
    if (z <= fade_start_z) return 1.0f;
    if (z >= fade_end_z) return min_a;
    const float denom = std::max(1.0f, fade_end_z - fade_start_z);
    const float t = std::clamp((z - fade_start_z) / denom, 0.0f, 1.0f);
    return std::max(min_a, 1.0f - t);
}

} // namespace

void StandaloneModesExtension::visibility_render_transform_cb(ArkNoteRenderTransformCtx* ctx, void* ud) {
    auto* params = static_cast<VisibilityTransformParams*>(ud);
    if (!ctx || !params || !params->active.load(std::memory_order_acquire)) return;
    if (params->opacity_hook_active.load(std::memory_order_acquire) &&
        (ctx->kind == kNoteKindArc || ctx->kind == kNoteKindArcTap)) {
        return;
    }
    const bool want_sudden = params->want_sudden.load(std::memory_order_acquire);
    const float cutoff_z = params->cutoff_z.load(std::memory_order_acquire);
    const float fade_start_z = params->fade_start_z.load(std::memory_order_acquire);
    const float fade_end_z = params->fade_end_z.load(std::memory_order_acquire);
    const float factor = evaluate_visibility_factor(
        want_sudden, cutoff_z, fade_start_z, fade_end_z, ctx->pos_z, ctx->kind);
    if (factor < 0.999f) {
        ctx->alpha *= factor;
        if (ctx->alpha <= 0.01f) {
            ctx->alpha = 0.0f;
            ctx->hidden = 1;
        }
    }
}

float StandaloneModesExtension::visibility_opacity_hook_cb(void* /*logic_note*/,
                                                           int32_t progress_z,
                                                           uint8_t note_kind,
                                                           void* ud) {
    auto* params = static_cast<VisibilityTransformParams*>(ud);
    if (!params || !params->active.load(std::memory_order_acquire)) return 1.0f;
    if (note_kind != kNoteKindArc && note_kind != kNoteKindArcTap) return 1.0f;
    const bool want_sudden = params->want_sudden.load(std::memory_order_acquire);
    const float cutoff_z = params->cutoff_z.load(std::memory_order_acquire);
    const float fade_start_z = params->fade_start_z.load(std::memory_order_acquire);
    const float fade_end_z = params->fade_end_z.load(std::memory_order_acquire);
    return evaluate_visibility_factor(
        want_sudden, cutoff_z, fade_start_z, fade_end_z, static_cast<float>(progress_z), note_kind);
}

bool StandaloneModesExtension::chart_aff_preprocess_cb(const char* aff_text,
                                                       size_t aff_len,
                                                       ArkAffWriteFn write_out,
                                                       void* write_ctx,
                                                       void* ud) {
    auto* self = static_cast<StandaloneModesExtension*>(ud);
    if (!self || !aff_text || aff_len == 0 || !write_out) return false;
    if (self->sandbox_mode_.load(std::memory_order_acquire) != ARK_SANDBOX_OFFLINE) return false;

    bool want_mirror = false;
    bool want_random = false;
    bool want_s_random = false;
    {
        std::lock_guard lock(self->mutex_);
        want_mirror = self->effective_modifier_enabled_locked("ark:mirror");
        want_random = self->effective_modifier_enabled_locked("ark:random_lanes");
        want_s_random = self->effective_modifier_enabled_locked("ark:s_random");
    }
    if (!want_mirror && !want_random && !want_s_random) return false;

    const auto transformed = transform_aff_for_modifiers(
        std::string_view(aff_text, aff_len), want_mirror, want_random, want_s_random);
    if (!transformed || transformed->empty()) return false;
    return write_out(transformed->data(), transformed->size(), write_ctx);
}

size_t StandaloneModesExtension::chart_sky_flip_ranges_cb(const char* /*song_id*/,
                                                          int32_t /*last_note_ms*/,
                                                          ArkChartTimeRange* out_ranges,
                                                          size_t max_ranges,
                                                          void* ud) {
    auto* self = static_cast<StandaloneModesExtension*>(ud);
    if (!self || !out_ranges || max_ranges == 0) return 0;
    if (self->sandbox_mode_.load(std::memory_order_acquire) != ARK_SANDBOX_OFFLINE) return 0;
    std::lock_guard lock(self->mutex_);
    if (!self->effective_modifier_enabled_locked("ark:sky_flip")) return 0;
    out_ranges[0] = ArkChartTimeRange{0, std::numeric_limits<int32_t>::max()};
    return 1;
}

void StandaloneModesExtension::sync_chart_compile_modifiers() {
    if (!chart_pipeline_) return;
    const bool offline = (sandbox_mode_.load(std::memory_order_acquire) == ARK_SANDBOX_OFFLINE);
    bool want_aff = false;
    bool want_sky = false;
    uint64_t cur_aff = 0;
    uint64_t cur_sky = 0;
    {
        std::lock_guard lock(mutex_);
        auto is_on = [&](const char* id) { return effective_modifier_enabled_locked(id); };
        want_aff = offline && (is_on("ark:mirror") || is_on("ark:random_lanes") || is_on("ark:s_random"));
        want_sky = offline && is_on("ark:sky_flip");
        cur_aff = aff_preprocessor_handle_;
        cur_sky = sky_ranges_handle_;
    }

    if (want_aff && cur_aff == 0 &&
        ARK_API_HAS_FIELD(chart_pipeline_, ArkChartPipelineAPI, register_aff_preprocessor) &&
        chart_pipeline_->register_aff_preprocessor) {
        const uint64_t h = chart_pipeline_->register_aff_preprocessor(
            kCallbackOwnerId, 100, &StandaloneModesExtension::chart_aff_preprocess_cb, this);
        std::lock_guard lock(mutex_);
        aff_preprocessor_handle_ = h;
    } else if (!want_aff && cur_aff != 0 && chart_pipeline_->unregister_callback) {
        (void)chart_pipeline_->unregister_callback(kCallbackOwnerId, cur_aff);
        std::lock_guard lock(mutex_);
        if (aff_preprocessor_handle_ == cur_aff) aff_preprocessor_handle_ = 0;
    }

    if (want_sky && cur_sky == 0 &&
        ARK_API_HAS_FIELD(chart_pipeline_, ArkChartPipelineAPI, register_sky_ranges) &&
        chart_pipeline_->register_sky_ranges) {
        const uint64_t h = chart_pipeline_->register_sky_ranges(
            kCallbackOwnerId, &StandaloneModesExtension::chart_sky_flip_ranges_cb, this);
        std::lock_guard lock(mutex_);
        sky_ranges_handle_ = h;
    } else if (!want_sky && cur_sky != 0 && chart_pipeline_->unregister_callback) {
        (void)chart_pipeline_->unregister_callback(kCallbackOwnerId, cur_sky);
        std::lock_guard lock(mutex_);
        if (sky_ranges_handle_ == cur_sky) sky_ranges_handle_ = 0;
    }
}

void StandaloneModesExtension::clear_chart_compile_modifiers() {
    uint64_t cur_aff = 0;
    uint64_t cur_sky = 0;
    {
        std::lock_guard lock(mutex_);
        cur_aff = aff_preprocessor_handle_;
        cur_sky = sky_ranges_handle_;
        aff_preprocessor_handle_ = 0;
        sky_ranges_handle_ = 0;
    }
    if (chart_pipeline_ && chart_pipeline_->unregister_callback) {
        if (cur_aff != 0) (void)chart_pipeline_->unregister_callback(kCallbackOwnerId, cur_aff);
        if (cur_sky != 0) (void)chart_pipeline_->unregister_callback(kCallbackOwnerId, cur_sky);
    }
}

// ============================================================================
// Gameplay Lifecycle Integration
// ============================================================================

void StandaloneModesExtension::apply_builtin_gameplay_modifiers(const std::vector<ModifierState>& active_mods) {
    bool want_autoplay = false;
    int32_t autoplay_delta = 0;
    bool want_timing = false;
    ArkTimingWindowOverride timing_ov{};
    bool want_sudden = false;
    bool want_hidden = false;
    float vis_ratio = 0.40f;
    bool any_gameplay = false;

    for (const auto& st : active_mods) {
        if (!st.enabled) continue;
        if (st.spec.affects_gameplay) any_gameplay = true;
        if (st.spec.id == "ark:autoplay") {
            want_autoplay = true;
            if (auto it = st.config.find("target_delta_ms"); it != st.config.end()) {
                autoplay_delta = std::clamp(parse_i32(it->second, 0), -100, 100);
            }
        } else if (st.spec.id == "ark:strict_timing") {
            want_timing = true;
            timing_ov.max_pure_ms = 18;
            timing_ov.pure_ms = 35;
            timing_ov.far_ms = 75;
            timing_ov.lost_ms = 100;
            if (auto it = st.config.find("pure_ms"); it != st.config.end()) {
                timing_ov.pure_ms = std::clamp(parse_i32(it->second, 35), 10, 120);
                timing_ov.max_pure_ms = std::max<int32_t>(5, timing_ov.pure_ms / 2);
            }
            if (auto it = st.config.find("far_ms"); it != st.config.end()) {
                timing_ov.far_ms = std::clamp(parse_i32(it->second, 75), timing_ov.pure_ms, 200);
            }
            if (auto it = st.config.find("lost_ms"); it != st.config.end()) {
                timing_ov.lost_ms = std::clamp(parse_i32(it->second, 100), timing_ov.far_ms, 250);
            }
        } else if (st.spec.id == "ark:sudden_plus") {
            want_sudden = true;
            if (auto it = st.config.find("ratio"); it != st.config.end()) {
                vis_ratio = std::clamp(parse_finite_float(it->second, 0.40f), 0.05f, 0.90f);
            }
        } else if (st.spec.id == "ark:hidden_plus") {
            want_hidden = true;
            if (auto it = st.config.find("ratio"); it != st.config.end()) {
                vis_ratio = std::clamp(parse_finite_float(it->second, 0.35f), 0.05f, 0.90f);
            }
        }
    }

    if (want_autoplay && gameplay_ && gameplay_->latch_chart_not_saved) {
        (void)gameplay_->latch_chart_not_saved("modes:autoplay");
    }
    if (any_gameplay && gameplay_ && gameplay_->latch_chart_not_saved) {
        (void)gameplay_->latch_chart_not_saved("modes:modifier");
    }

    if (want_autoplay && input_pipeline_ && input_pipeline_->set_autoplay &&
        sandbox_mode_.load(std::memory_order_acquire) == ARK_SANDBOX_OFFLINE) {
        if (input_pipeline_->set_autoplay(kCallbackOwnerId, true, autoplay_delta)) {
            std::lock_guard lock(mutex_);
            applied_autoplay_ = true;
        }
    }

    if (want_timing && input_pipeline_ && input_pipeline_->set_timing_window_override &&
        sandbox_mode_.load(std::memory_order_acquire) == ARK_SANDBOX_OFFLINE) {
        if (input_pipeline_->set_timing_window_override(kCallbackOwnerId, &timing_ov)) {
            std::lock_guard lock(mutex_);
            applied_timing_override_ = true;
        }
    }

    // Defensively remove any previously registered visibility hooks before installing new ones
    // so repeated apply calls can never orphan render-transform or opacity-hook handles.
    {
        uint64_t stale_tid = 0;
        uint64_t stale_oh = 0;
        {
            std::lock_guard lock(mutex_);
            stale_tid = visibility_render_transform_id_;
            stale_oh = visibility_opacity_hook_id_;
            visibility_render_transform_id_ = 0;
            visibility_opacity_hook_id_ = 0;
        }
        vis_params_.active.store(false, std::memory_order_release);
        vis_params_.opacity_hook_active.store(false, std::memory_order_release);
        if (stale_tid != 0 && gameplay_ && gameplay_->remove_note_render_transform) {
            (void)gameplay_->remove_note_render_transform(kCallbackOwnerId, stale_tid);
        }
        if (stale_oh != 0 && chart_pipeline_ && chart_pipeline_->unregister_callback) {
            (void)chart_pipeline_->unregister_callback(kCallbackOwnerId, stale_oh);
        }
    }

    if ((want_sudden || want_hidden) && gameplay_ && gameplay_->add_note_render_transform &&
        sandbox_mode_.load(std::memory_order_acquire) == ARK_SANDBOX_OFFLINE) {
        const float cutoff_z = kLaneFarZ * (1.0f - vis_ratio);
        const float fade_start_z = kLaneFarZ * std::clamp(vis_ratio + 0.25f, 0.30f, 0.95f);
        const float fade_end_z = kLaneFarZ * std::clamp(vis_ratio * 0.35f, 0.05f, 0.50f);
        vis_params_.want_sudden.store(want_sudden, std::memory_order_release);
        vis_params_.cutoff_z.store(cutoff_z, std::memory_order_release);
        vis_params_.fade_start_z.store(fade_start_z, std::memory_order_release);
        vis_params_.fade_end_z.store(fade_end_z, std::memory_order_release);

        uint64_t oh = 0;
        if (chart_pipeline_ && chart_pipeline_->is_ready && chart_pipeline_->is_ready() &&
            chart_pipeline_->register_note_opacity_hook) {
            oh = chart_pipeline_->register_note_opacity_hook(
                kCallbackOwnerId, &StandaloneModesExtension::visibility_opacity_hook_cb, &vis_params_);
        }
        vis_params_.opacity_hook_active.store(oh != 0, std::memory_order_release);

        const uint64_t tid = gameplay_->add_note_render_transform(
            kCallbackOwnerId, 50, &StandaloneModesExtension::visibility_render_transform_cb, &vis_params_);
        vis_params_.active.store(tid != 0 || oh != 0, std::memory_order_release);
        std::lock_guard lock(mutex_);
        visibility_render_transform_id_ = tid;
        visibility_opacity_hook_id_ = oh;
    }
}

void StandaloneModesExtension::clear_builtin_gameplay_modifiers() {
    bool undo_autoplay = false;
    bool undo_timing = false;
    uint64_t tid = 0;
    uint64_t oh = 0;
    {
        std::lock_guard lock(mutex_);
        undo_autoplay = applied_autoplay_;
        undo_timing = applied_timing_override_;
        tid = visibility_render_transform_id_;
        oh = visibility_opacity_hook_id_;
        applied_autoplay_ = false;
        applied_timing_override_ = false;
        visibility_render_transform_id_ = 0;
        visibility_opacity_hook_id_ = 0;
    }
    vis_params_.active.store(false, std::memory_order_release);
    vis_params_.opacity_hook_active.store(false, std::memory_order_release);
    if (undo_autoplay && input_pipeline_ && input_pipeline_->set_autoplay) {
        (void)input_pipeline_->set_autoplay(kCallbackOwnerId, false, 0);
    }
    if (undo_timing && input_pipeline_ && input_pipeline_->clear_timing_window_override) {
        (void)input_pipeline_->clear_timing_window_override(kCallbackOwnerId);
    }
    if (tid != 0 && gameplay_ && gameplay_->remove_note_render_transform) {
        (void)gameplay_->remove_note_render_transform(kCallbackOwnerId, tid);
    }
    if (oh != 0 && chart_pipeline_ && chart_pipeline_->unregister_callback) {
        (void)chart_pipeline_->unregister_callback(kCallbackOwnerId, oh);
    }
}

} // namespace ark_modes_ext
