#include "chart_pipeline/chart_compilation_service.hpp"
#include "chart_pipeline/chart_compilation_internal.hpp"
#include "chart_pipeline/chart_sky_geometry.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "cocos312/game_string.hpp"
#include "game/targets.hpp"

namespace ark::runtime {

using chart_pipeline_detail::RawPtrVec;
using chart_pipeline_detail::read_at;
using chart_pipeline_detail::write_at;
using chart_pipeline_detail::safe_ptr_vec_count;
using chart_pipeline_detail::rtti_name_of;

namespace {

using TimingCtorFn      = void (*)(void* timing);
using TimingInitFn      = bool (*)(void* timing, int32_t time_ms, float raw_bpm, float beats, float speed);
using TimingPushFn      = void (*)(void* group_vec, void* timing);
using RefAutoreleaseFn  = void (*)(void* ref);
using NotePosResolveFn  = void* (*)(void* ast_num, char mirror);

} // namespace

bool ChartCompilationService::inject_timing_events(void* logic_chart,
                                                   const ArkTimingInjectionEvent* events,
                                                   size_t count) {
    if (sandbox_mode_.load(std::memory_order_acquire) != ARK_SANDBOX_OFFLINE) return false;
    if (!logic_chart || !events || count == 0) return false;
    if (!host_base_ || !timing_ctor_addr_ || !timing_init_addr_ ||
        !timing_push_addr_ || !ref_autorelease_addr_) {
        return false;
    }

    const auto& b = bindings_.get();
    const bindings::LogicChartView chart_view(logic_chart, b);
    const auto groups = read_at<RawPtrVec>(logic_chart, b.gameplay.logic_chart_timing_vecs_begin_offset);
    size_t group_count = 0;
    if (!safe_ptr_vec_count(groups, group_count) || group_count == 0) return false;

    if (isolator_) {
        isolator_->latch_chart_not_saved("chart_pipeline_timing_inject");
    }

    // Preserve each group's native tail boundary (`max_note_ms + 1,000,000`, set at LogicChart::build 0xECB084).
    // Writing 0x7FFFFFFF here causes LogicChart::buildBeatLines (0x11E65C8) to generate ~1.43M beatlines and OOM.
    const int32_t raw_max_note_ms = chart_view.max_note_ms();
    const int32_t default_tail_end_ms =
        (raw_max_note_ms >= 0 && raw_max_note_ms < 0x3F000000) ? (raw_max_note_ms + 1000000) : 1000000;
    std::unordered_map<int32_t, int32_t> saved_tail_end_ms;
    std::unordered_set<int32_t> touched_groups;

    for (size_t i = 0; i < count; ++i) {
        const auto& ev = events[i];
        if (ev.timing_group < 0 || static_cast<size_t>(ev.timing_group) >= group_count) continue;
        // Reject malformed timing events that would divide by zero or create infinite beatlines.
        if (!std::isfinite(ev.raw_bpm) || ev.raw_bpm == 0.0f ||
            !std::isfinite(ev.beats_per_bar) || ev.beats_per_bar <= 0.0f ||
            !std::isfinite(ev.scroll_speed) ||
            ev.time_ms == INT32_MIN || ev.time_ms > 0x3F000000) {
            continue;
        }
        void* group_vec = groups.begin[ev.timing_group];
        if (!group_vec) continue;

        if (saved_tail_end_ms.find(ev.timing_group) == saved_tail_end_ms.end()) {
            int32_t tail_end = default_tail_end_ms;
            const auto existing_tv = read_at<RawPtrVec>(group_vec, 0);
            size_t existing_count = 0;
            if (safe_ptr_vec_count(existing_tv, existing_count) && existing_count > 0 &&
                existing_tv.begin[existing_count - 1]) {
                const int32_t orig_end =
                    bindings::LogicTimingEventView(existing_tv.begin[existing_count - 1], b).end_ms();
                if (orig_end > 0 && orig_end < 0x40000000) {
                    tail_end = orig_end;
                }
            }
            saved_tail_end_ms.emplace(ev.timing_group, tail_end);
        }

        void* timing = host_op_new_ ? host_op_new_(48) : ::operator new(48);
        std::memset(timing, 0, 48);
        reinterpret_cast<TimingCtorFn>(timing_ctor_addr_)(timing);
        const uintptr_t vt = host_base_ + b.gameplay.timing_event_vtable_rva;
        write_at<uintptr_t>(timing, 0, vt);

        const bool ok = reinterpret_cast<TimingInitFn>(timing_init_addr_)(
            timing, ev.time_ms, ev.raw_bpm, ev.beats_per_bar, ev.scroll_speed);
        if (!ok) {
            using DtorFn = void (*)(void*);
            const auto* vtbl = read_at<const uintptr_t*>(timing, 0);
            if (vtbl) reinterpret_cast<DtorFn>(vtbl[1])(timing);
            continue;
        }
        reinterpret_cast<RefAutoreleaseFn>(ref_autorelease_addr_)(timing);
        reinterpret_cast<TimingPushFn>(timing_push_addr_)(group_vec, timing);
        touched_groups.insert(ev.timing_group);
    }

    if (touched_groups.empty()) return false;

    // Sort timing events and recompute end boundaries + note timing pointers for each touched group
    const auto all_notes = read_at<RawPtrVec>(logic_chart, b.gameplay.logic_chart_all_notes_begin_offset);
    size_t note_count = 0;
    const bool have_notes = safe_ptr_vec_count(all_notes, note_count);

    for (int32_t gidx : touched_groups) {
        void* group_vec = groups.begin[gidx];
        auto tv = read_at<RawPtrVec>(group_vec, 0);
        size_t tcount = 0;
        if (!safe_ptr_vec_count(tv, tcount) || tcount == 0) continue;

        std::stable_sort(tv.begin, tv.end, [&b](void* a, void* b_ev) {
            return bindings::LogicTimingEventView(a, b).start_ms() <
                   bindings::LogicTimingEventView(b_ev, b).start_ms();
        });
        const int32_t preserved_tail = saved_tail_end_ms.count(gidx) ? saved_tail_end_ms[gidx] : default_tail_end_ms;
        for (size_t i = 0; i < tcount; ++i) {
            int32_t next_start = preserved_tail;
            if (i + 1 < tcount) {
                next_start = bindings::LogicTimingEventView(tv.begin[i + 1], b).start_ms();
            } else {
                const int32_t last_start = bindings::LogicTimingEventView(tv.begin[i], b).start_ms();
                const int32_t min_tail = (last_start < 0x3F000000) ? (last_start + 10000) : last_start;
                next_start = std::max(preserved_tail, min_tail);
            }
            bindings::LogicTimingEventView(tv.begin[i], b).set_end_ms(next_start);
        }

        if (!have_notes) continue;
        auto assign_note = [&](void* note) {
            if (!note) return;
            const bindings::LogicNoteView nview(note, b);
            if (nview.timing_group_idx() != gidx) return;
            const int32_t note_t = nview.start_time_ms();
            void* active = tv.begin[0];
            for (size_t i = 0; i < tcount; ++i) {
                if (bindings::LogicTimingEventView(tv.begin[i], b).start_ms() <= note_t) {
                    active = tv.begin[i];
                } else {
                    break;
                }
            }
            nview.set_timing_event(active);
        };

        for (size_t i = 0; i < note_count; ++i) {
            void* note = all_notes.begin[i];
            assign_note(note);
            if (note && rtti_name_of(note) == "12LogicArcNote") {
                const auto taps = read_at<RawPtrVec>(note, b.gameplay.logic_arc_arctaps_begin_offset);
                size_t tap_count = 0;
                if (safe_ptr_vec_count(taps, tap_count)) {
                    for (size_t j = 0; j < tap_count; ++j) assign_note(taps.begin[j]);
                }
            }
        }
    }
    return true;
}

bool ChartCompilationService::resolve_note_position(void* ast_lane_num, bool mirror,
                                                    float* out_x, float* out_y, float* out_lane) const {
    if (!ast_lane_num || !note_pos_resolve_addr_) return false;
    void* info = reinterpret_cast<NotePosResolveFn>(note_pos_resolve_addr_)(ast_lane_num, mirror ? 1 : 0);
    if (!info) return false;
    const bindings::NotePositionView pos(info, bindings_.get());
    if (out_x) *out_x = pos.x();
    if (out_y) *out_y = pos.y();
    if (out_lane) *out_lane = pos.lane();
    return true;
}


bool ChartCompilationService::has_directive_keyword(std::string_view keyword) const {
    std::lock_guard lock(mutex_);
    return std::any_of(directives_.begin(), directives_.end(),
                       [&](const DirectiveEntry& d) { return d.keyword == keyword; });
}

bool ChartCompilationService::dispatch_directive(void* ast_chart,
                                                 std::string_view keyword,
                                                 const std::vector<std::string>& args) {
    std::vector<DirectiveEntry> snap;
    {
        std::lock_guard lock(mutex_);
        for (const auto& d : directives_) {
            if (d.keyword == keyword) snap.push_back(d);
        }
    }
    if (snap.empty()) return false;

    std::vector<const char*> c_args;
    c_args.reserve(args.size());
    for (const auto& a : args) c_args.push_back(a.c_str());
    std::string kw_str(keyword);

    bool consumed = false;
    for (const auto& d : snap) {
        if (d.native_fn) {
            if (d.native_fn(ast_chart, kw_str.c_str(),
                            c_args.empty() ? nullptr : c_args.data(),
                            c_args.size(), d.user_data)) {
                consumed = true;
            }
        } else if (d.lua_fn) {
            std::unordered_map<std::string, bool> out_flags;
            d.lua_fn(reinterpret_cast<uintptr_t>(ast_chart), keyword, args, out_flags);
            if (ast_chart && !out_flags.empty()) {
                std::lock_guard lock(mutex_);
                for (const auto& [fk, fv] : out_flags) {
                    ast_flags_[ast_chart][fk] = fv;
                }
            }
            consumed = true;
        }
    }
    return consumed;
}

void* ChartCompilationService::dispatch_note_parser(void* token_stream,
                                                    std::string_view keyword,
                                                    const ArkTokenStreamOps* ops) {
    std::vector<NoteParserEntry> snap;
    {
        std::lock_guard lock(mutex_);
        for (const auto& p : note_parsers_) {
            if (p.keyword == keyword) snap.push_back(p);
        }
    }
    if (snap.empty()) return nullptr;
    std::string kw_str(keyword);
    for (const auto& p : snap) {
        if (p.fn) {
            if (void* ast_note = p.fn(token_stream, kw_str.c_str(), ops, p.user_data)) {
                return ast_note;
            }
        }
    }
    return nullptr;
}

void ChartCompilationService::dispatch_timinggroup_attrs(void* ast_chart,
                                                         int32_t group_index,
                                                         std::string_view raw_attrs,
                                                         ArkTimingGroupProps& io_props) {
    if (!has_timinggroup_hooks_.load(std::memory_order_acquire)) return;
    std::vector<TimingGroupHookEntry> snap;
    {
        std::lock_guard lock(mutex_);
        snap = timinggroup_hooks_;
    }
    if (snap.empty()) return;
    std::string raw_str(raw_attrs);
    for (const auto& h : snap) {
        if (h.native_fn) {
            h.native_fn(ast_chart, group_index, raw_str.c_str(), &io_props, h.user_data);
        } else if (h.lua_fn) {
            h.lua_fn(group_index, raw_attrs, io_props);
        }
    }
}

void ChartCompilationService::record_ast_group_props(void* ast_chart,
                                                     int32_t group_index,
                                                     const ArkTimingGroupProps& props) {
    if (!ast_chart) return;
    std::lock_guard lock(mutex_);
    if (ast_group_props_.size() >= 64 && ast_group_props_.find(ast_chart) == ast_group_props_.end()) {
        ast_group_props_.erase(ast_group_props_.begin());
    }
    ast_group_props_[ast_chart][group_index] = props;
}

void ChartCompilationService::record_ast_pending_carriers(void* ast_chart, PendingAffCarriers pending) {
    if (!ast_chart || pending.empty()) return;
    std::lock_guard lock(mutex_);
    if (ast_pending_carriers_.size() >= 64 &&
        ast_pending_carriers_.find(ast_chart) == ast_pending_carriers_.end()) {
        ast_pending_carriers_.erase(ast_pending_carriers_.begin());
    }
    ast_pending_carriers_[ast_chart] = std::move(pending);
}

void ChartCompilationService::dispatch_logic_pre_build(void* logic_chart,
                                                       void* ast_chart,
                                                       uint32_t parse_mode) {
    if (auto* notes = note_pipeline()) {
        notes->forget_chart(logic_chart);
    }
    std::vector<LogicPreEntry> snap;
    {
        std::lock_guard lock(mutex_);
        forget_chart_locked(logic_chart);
        snap = logic_pre_hooks_;
    }
    if (isolator_ && isolator_->is_playfield_controlled()) snap.clear();
    if (!snap.empty() && isolator_) {
        isolator_->latch_chart_not_saved("chart_pipeline_pre_build");
    }
    for (const auto& h : snap) {
        if (h.fn) h.fn(logic_chart, ast_chart, parse_mode, h.user_data);
    }
}

void ChartCompilationService::dispatch_logic_post_build(void* logic_chart,
                                                        void* ast_chart,
                                                        uint32_t parse_mode) {
    // 1. Propagate AST-scoped flags, TimingGroup properties & lowered custom AFF carriers
    std::unordered_map<std::string, bool> copied_flags;
    std::unordered_map<int32_t, ArkTimingGroupProps> copied_groups;
    std::optional<PendingAffCarriers> pending_carriers;
    std::vector<LogicPostEntry> snap;
    {
        std::lock_guard lock(mutex_);
        if (ast_chart) {
            if (auto it = ast_flags_.find(ast_chart); it != ast_flags_.end()) {
                copied_flags = it->second;
                chart_flags_[logic_chart] = copied_flags;
            }
            if (auto it = ast_group_props_.find(ast_chart); it != ast_group_props_.end()) {
                copied_groups = it->second;
            }
            if (auto it = ast_pending_carriers_.find(ast_chart); it != ast_pending_carriers_.end()) {
                pending_carriers = it->second;
            }
        }
        snap = logic_post_hooks_;
    }
    if (isolator_ && isolator_->is_playfield_controlled()) snap.clear();

    const auto& b = bindings_.get();
    const bindings::LogicChartView chart_view(logic_chart, b);

    if (pending_carriers && !pending_carriers->empty()) {
        if (auto* notes = note_pipeline()) {
            const auto vts = notes->vtables();
            const auto classify = [vts](const void* note) -> std::optional<StockNoteKind> {
                if (!note) return std::nullopt;
                if (vts.logic_tap || vts.logic_hold || vts.logic_arc || vts.logic_arctap) {
                    const uintptr_t vt = read_at<uintptr_t>(note, 0);
                    if (vt == vts.logic_tap)    return StockNoteKind::Tap;
                    if (vt == vts.logic_hold)   return StockNoteKind::Hold;
                    if (vt == vts.logic_arc)    return StockNoteKind::Arc;
                    if (vt == vts.logic_arctap) return StockNoteKind::ArcTap;
                    return std::nullopt;
                }
                const std::string name = rtti_name_of(note);
                if (name == "12LogicTapNote")    return StockNoteKind::Tap;
                if (name == "13LogicHoldNote")   return StockNoteKind::Hold;
                if (name == "12LogicArcNote")    return StockNoteKind::Arc;
                if (name == "15LogicArcTapNote") return StockNoteKind::ArcTap;
                return std::nullopt;
            };
            const bool is_mirror = chart_view.is_mirror();
            std::string match_err;
            if (!match_pending_carriers_in_logic_chart(
                    logic_chart, is_mirror, *pending_carriers, classify, &match_err, &b)) {
                log(ARK_LOG_WARN, "Custom AFF carrier matching warning: " + match_err);
            }
            const size_t attached = attach_matched_carriers(*notes, logic_chart, *pending_carriers, classify, &b);
            if (attached > 0) {
                latch_not_saved("chart_pipeline_custom_aff_carriers");
                log(ARK_LOG_INFO,
                    "Attached " + std::to_string(attached) +
                        " custom AFF carrier note(s) to initial LogicChart");
            }
        }
    }

    const auto all_notes = read_at<RawPtrVec>(logic_chart, b.gameplay.logic_chart_all_notes_begin_offset);
    size_t note_count = 0;
    const bool have_notes = safe_ptr_vec_count(all_notes, note_count);

    if (have_notes && !copied_groups.empty()) {
        std::lock_guard lock(mutex_);
        auto& owned = chart_owned_notes_[logic_chart];
        for (size_t i = 0; i < note_count; ++i) {
            void* note = all_notes.begin[i];
            if (!note) continue;
            const int32_t gidx = bindings::LogicNoteView(note, b).timing_group_idx();
            auto git = copied_groups.find(gidx);
            if (git == copied_groups.end()) continue;
            owned.push_back(note);
            note_props_[note] = git->second;
            if (rtti_name_of(note) == "12LogicArcNote") {
                const auto taps = read_at<RawPtrVec>(note, b.gameplay.logic_arc_arctaps_begin_offset);
                size_t tap_count = 0;
                if (safe_ptr_vec_count(taps, tap_count)) {
                    for (size_t j = 0; j < tap_count; ++j) {
                        if (taps.begin[j]) {
                            owned.push_back(taps.begin[j]);
                            note_props_[taps.begin[j]] = git->second;
                        }
                    }
                }
            }
        }
        has_note_props_.store(!note_props_.empty(), std::memory_order_release);
    }

    // 2. Dispatch native & Lua post-build hooks
    LuaChartBuildSummary summary{};
    bool built_summary = false;
    auto ensure_summary = [&]() {
        if (built_summary) return;
        built_summary = true;
        summary.logic_chart_token = reinterpret_cast<uintptr_t>(logic_chart);
        summary.ast_chart_token = reinterpret_cast<uintptr_t>(ast_chart);
        if (const auto* gs = chart_view.song_id_ptr()) {
            const std::string_view sv = gs->view();
            if (sv.size() <= 128) summary.song_id.assign(sv.data(), sv.size());
        }
        summary.mirror = chart_view.is_mirror();
        summary.scroll_factor = chart_view.scroll_factor();
        summary.note_count = have_notes ? note_count : 0;
        summary.flags = copied_flags;
        const auto groups = read_at<RawPtrVec>(logic_chart, b.gameplay.logic_chart_timing_vecs_begin_offset);
        size_t group_count = 0;
        if (safe_ptr_vec_count(groups, group_count) && group_count > 0 && groups.begin[0]) {
            const auto timing = read_at<RawPtrVec>(groups.begin[0], 0);
            size_t count = 0;
            if (safe_ptr_vec_count(timing, count)) {
                for (size_t i = 0; i < count; ++i) {
                    const void* event = timing.begin[i];
                    if (!event) continue;
                    const bindings::LogicTimingEventView ev_view(event, b);
                    ArkTimingInjectionEvent entry{};
                    entry.time_ms = ev_view.start_ms();
                    entry.raw_bpm = ev_view.raw_bpm();
                    entry.beats_per_bar = ev_view.beats();
                    summary.base_timing.push_back(entry);
                }
            }
        }
        if (have_notes) {
            int32_t max_t = 0;
            for (size_t i = 0; i < note_count; ++i) {
                void* n = all_notes.begin[i];
                if (!n) continue;
                const bindings::LogicNoteView nview(n, b);
                const auto start = nview.start_time_ms();
                const auto end = nview.end_time_ms();
                max_t = std::max({max_t, start, end});
                if (rtti_name_of(n) == "12LogicArcNote") summary.arcs.push_back({start, end});
            }
            summary.duration_ms = max_t;
        }
    };

    for (const auto& h : snap) {
        if (h.native_fn) {
            h.native_fn(logic_chart, ast_chart, parse_mode, h.user_data);
        } else if (h.lua_fn) {
            ensure_summary();
            LuaChartBuildMutations mut{};
            h.lua_fn(summary, mut);
            if (mut.mark_not_saved || !mut.timing_events.empty() || mut.enable_lower_hidden) {
                log(ARK_LOG_INFO,
                    "Lua post-build applied: song='" + summary.song_id +
                        "' notes=" + std::to_string(summary.note_count) +
                        " timing_events=" + std::to_string(mut.timing_events.size()) +
                        " lower_hidden=" + std::string(mut.enable_lower_hidden ? "1" : "0"));
            }
            if (mut.mark_not_saved && isolator_) {
                isolator_->latch_chart_not_saved("chart_pipeline_lua_post_build");
            }
            if (!mut.timing_events.empty()) {
                (void)inject_timing_events(logic_chart, mut.timing_events.data(), mut.timing_events.size());
            }
            if (mut.enable_lower_hidden && have_notes &&
                sandbox_mode_.load(std::memory_order_acquire) == ARK_SANDBOX_OFFLINE) {
                if (isolator_) isolator_->latch_chart_not_saved("chart_pipeline_lower_hidden");
                ChartLowerHiddenRule rule{true, mut.lower_hidden_start_z, mut.lower_hidden_end_z, mut.lower_hidden_arc_floor};
                std::lock_guard lock(mutex_);
                auto& owned = chart_owned_notes_[logic_chart];
                for (size_t i = 0; i < note_count; ++i) {
                    void* note = all_notes.begin[i];
                    if (!note) continue;
                    const int32_t start = bindings::LogicNoteView(note, b).start_time_ms();
                    if (mut.lower_hidden_ranges && std::none_of(
                            mut.lower_hidden_ranges->begin(), mut.lower_hidden_ranges->end(),
                            [start](const ChartTimeRange& range) {
                                return start >= range.start_ms && start <= range.end_ms;
                            })) continue;
                    owned.push_back(note);
                    note_lower_hidden_rules_[note] = rule;
                    if (rtti_name_of(note) == "12LogicArcNote") {
                        const auto taps = read_at<RawPtrVec>(note, b.gameplay.logic_arc_arctaps_begin_offset);
                        size_t tap_count = 0;
                        if (safe_ptr_vec_count(taps, tap_count)) {
                            for (size_t j = 0; j < tap_count; ++j) {
                                if (taps.begin[j]) {
                                    owned.push_back(taps.begin[j]);
                                    note_maya_hidden_[taps.begin[j]] = true;
                                }
                            }
                        }
                    }
                }
                has_render_note_effects_.store(
                    !note_lower_hidden_rules_.empty() || !opacity_hooks_.empty() || !saved_opacity_baselines_.empty(),
                    std::memory_order_release);
                has_maya_hidden_.store(!note_maya_hidden_.empty(), std::memory_order_release);
            }
            if ((mut.widen_color3_arctaps || !mut.maya_groups.empty()) && have_notes &&
                sandbox_mode_.load(std::memory_order_acquire) == ARK_SANDBOX_OFFLINE) {
                bool changed = false;
                const float c3_sx = std::clamp(mut.color3_arctap_scale_x, 0.25f, 8.0f);
                {
                    std::lock_guard lock(mutex_);
                    for (size_t i = 0; i < note_count; ++i) {
                        void* note = all_notes.begin[i];
                        if (!note || rtti_name_of(note) != "12LogicArcNote") continue;
                        const bindings::LogicArcNoteView aview(note, b);
                        const int32_t gidx = aview.timing_group_idx();
                        const int32_t color = aview.color();
                        const bool is_maya_grp = mut.maya_groups.contains(gidx);
                        const bool is_c3 = mut.widen_color3_arctaps && color == 3;
                        if (!is_maya_grp && !is_c3) continue;
                        const auto taps = read_at<RawPtrVec>(note, b.gameplay.logic_arc_arctaps_begin_offset);
                        size_t tap_count = 0;
                        if (!safe_ptr_vec_count(taps, tap_count)) continue;
                        for (size_t j = 0; j < tap_count; ++j) {
                            void* tap = taps.begin[j];
                            if (!tap) continue;
                            chart_owned_notes_[logic_chart].push_back(tap);
                            if (is_maya_grp) note_maya_hidden_[tap] = true;
                            if (is_c3) note_arctap_scale_x_[tap] = c3_sx;
                            changed = true;
                        }
                    }
                    has_maya_hidden_.store(!note_maya_hidden_.empty(), std::memory_order_release);
                    has_arctap_scale_x_.store(!note_arctap_scale_x_.empty(), std::memory_order_release);
                }
                if (changed && isolator_) isolator_->latch_chart_not_saved("chart_pipeline_ext_notes");
            }
            if (mut.enable_extended_arc_rules &&
                sandbox_mode_.load(std::memory_order_acquire) == ARK_SANDBOX_OFFLINE) {
                chart_view.set_sky_input_flip(1);
                if (isolator_) isolator_->latch_chart_not_saved("chart_pipeline_extended_arc_rules");
            }
        }
    }

    if (sandbox_mode_.load(std::memory_order_acquire) == ARK_SANDBOX_OFFLINE &&
        active_extended_chart_rules().extended_arc_rules) {
        if (chart_view.sky_input_flip() == 0) {
            chart_view.set_sky_input_flip(1);
            if (isolator_) isolator_->latch_chart_not_saved("chart_pipeline_extended_arc_rules");
        }
    }

    if (auto* pext = parser_ext_.load(std::memory_order_acquire)) {
        ensure_summary();
        const std::string chart_key = summary.song_id.empty()
                                          ? ("chart@" + std::to_string(reinterpret_cast<uintptr_t>(logic_chart)))
                                          : summary.song_id;
        {
            std::lock_guard lock(mutex_);
            chart_song_ids_[logic_chart] = chart_key;
        }
        (void)pext->notify_object_published("chart", chart_key, "{}", 0, "");
        if (pext->has_field_appliers("song", "chart_build") ||
            pext->has_field_appliers("aff", "chart_build") ||
            pext->has_field_appliers("aff_header", "chart_build")) {
            FieldApplyChartState cs{};
            pext->apply_chart_build(summary.song_id, -1, "{}", "{}", cs);
            if (cs.mark_not_saved && isolator_) {
                isolator_->latch_chart_not_saved("parser_ext_chart_build");
            }
            if (cs.enable_extended_arc_rules &&
                sandbox_mode_.load(std::memory_order_acquire) == ARK_SANDBOX_OFFLINE) {
                chart_view.set_sky_input_flip(1);
                if (isolator_) isolator_->latch_chart_not_saved("parser_ext_extended_arc_rules");
            }
        }
    }
}

void ChartCompilationService::forget_chart_locked(void* logic_chart) {
    chart_song_ids_.erase(logic_chart);
    chart_flags_.erase(logic_chart);
    auto it = chart_owned_notes_.find(logic_chart);
    if (it != chart_owned_notes_.end()) {
        for (void* n : it->second) {
            note_props_.erase(n);
            note_maya_hidden_.erase(n);
            note_arctap_scale_x_.erase(n);
            authored_arctap_widths_.erase(n);
            note_arctap_visual_types_.erase(n);
            note_lower_hidden_rules_.erase(n);
        }
        chart_owned_notes_.erase(it);
    }
    saved_opacity_baselines_.clear();
    has_note_props_.store(!note_props_.empty(), std::memory_order_release);
    has_maya_hidden_.store(!note_maya_hidden_.empty(), std::memory_order_release);
    has_arctap_scale_x_.store(!note_arctap_scale_x_.empty(), std::memory_order_release);
    has_authored_arctap_widths_.store(!authored_arctap_widths_.empty(), std::memory_order_release);
    has_arctap_visual_types_.store(!note_arctap_visual_types_.empty(), std::memory_order_release);
    has_render_note_effects_.store(
        !note_lower_hidden_rules_.empty() || !opacity_hooks_.empty() || !saved_opacity_baselines_.empty(),
        std::memory_order_release);
}

void ChartCompilationService::apply_node_opacity_tracked(void* node,
                                                         float factor,
                                                         bool control_visibility,
                                                         const bindings::ResolvedBindings& b) {
    if (!node) return;
    const bindings::CocosNodeView nview(node, b);
    const uint8_t cur_op = nview.get_opacity();
    const bool cur_vis = nview.visible();

    if (factor >= 0.999f) {
        std::optional<SavedOpacityState> saved;
        {
            std::lock_guard lock(mutex_);
            if (auto it = saved_opacity_baselines_.find(node); it != saved_opacity_baselines_.end()) {
                saved = it->second;
                saved_opacity_baselines_.erase(it);
            }
        }
        if (saved) {
            if (cur_op == saved->last_written_opacity) {
                nview.set_opacity(saved->original_opacity);
            }
            if (control_visibility && cur_vis == saved->last_written_visible) {
                nview.set_visible(saved->original_visible);
            }
        }
        return;
    }

    SavedOpacityState st{};
    {
        std::lock_guard lock(mutex_);
        if (saved_opacity_baselines_.size() > 16384u) {
            saved_opacity_baselines_.clear();
        }
        auto it = saved_opacity_baselines_.find(node);
        if (it == saved_opacity_baselines_.end()) {
            st.original_opacity = cur_op;
            st.original_visible = cur_vis;
        } else {
            st = it->second;
            if (cur_op != st.last_written_opacity) st.original_opacity = cur_op;
            if (control_visibility && cur_vis != st.last_written_visible) st.original_visible = cur_vis;
        }
        const float scaled = std::clamp(static_cast<float>(st.original_opacity) * factor, 0.0f, 255.0f);
        const auto next_op = static_cast<uint8_t>(std::lround(scaled));
        const bool next_vis = control_visibility ? (st.original_visible && next_op > 1u) : cur_vis;
        st.last_written_opacity = next_op;
        st.last_written_visible = next_vis;
        saved_opacity_baselines_[node] = st;
    }

    nview.set_opacity(st.last_written_opacity);
    if (control_visibility) {
        nview.set_visible(st.last_written_visible);
    }
}

void ChartCompilationService::on_ast_destroyed(void* ast_chart) {
    std::vector<LifetimeEntry> snap;
    {
        std::lock_guard lock(mutex_);
        ast_flags_.erase(ast_chart);
        ast_group_props_.erase(ast_chart);
        ast_pending_carriers_.erase(ast_chart);
        snap = ast_destroy_hooks_;
    }
    for (const auto& h : snap) {
        if (h.fn) h.fn(ast_chart, h.user_data);
    }
}

void ChartCompilationService::on_chart_destroyed(void* logic_chart) {
    if (auto* notes = note_pipeline()) {
        notes->forget_chart(logic_chart);
    }
    std::string chart_key;
    std::vector<LifetimeEntry> snap;
    {
        std::lock_guard lock(mutex_);
        if (auto it = chart_song_ids_.find(logic_chart); it != chart_song_ids_.end()) {
            chart_key = it->second;
        }
        forget_chart_locked(logic_chart);
        snap = chart_destroy_hooks_;
    }
    if (!chart_key.empty()) {
        if (auto* pext = parser_ext_.load(std::memory_order_acquire)) {
            pext->invalidate_objects("chart", chart_key);
        }
    }
    for (const auto& h : snap) {
        if (h.fn) h.fn(logic_chart, h.user_data);
    }
}

void ChartCompilationService::on_render_arctap_built(void* render_arctap,
                                                     void* logic_arctap,
                                                     void* logic_chart) {
    if (!render_arctap || !logic_arctap) return;
    const bool any_visual =
        has_maya_hidden_.load(std::memory_order_acquire) ||
        has_authored_arctap_widths_.load(std::memory_order_acquire) ||
        has_arctap_scale_x_.load(std::memory_order_acquire);
    const bool any_hooks = has_render_arctap_hooks_.load(std::memory_order_acquire);
    if (!any_visual && !any_hooks) return;

    if (any_visual) {
        const auto& b = bindings_.get();
        const bindings::RenderNoteView rview(render_arctap, b);
        if (is_note_maya_hidden(logic_arctap)) {
            rview.set_arctap_maya_hidden(1);
        }
        auto scale_x = authored_arctap_width(logic_arctap);
        if (!scale_x) scale_x = note_arctap_scale_x(logic_arctap);
        if (scale_x) {
            const auto model = rview.arctap_model();
            if (model) {
                model.set_scale_x(*scale_x);
            }
        }
    }

    if (!any_hooks) return;
    std::vector<RenderArcTapEntry> snap;
    {
        std::lock_guard lock(mutex_);
        snap = render_arctap_hooks_;
    }
    for (const auto& h : snap) {
        if (h.fn) h.fn(render_arctap, logic_arctap, logic_chart, h.user_data);
    }
}

std::optional<ArkTimingGroupProps> ChartCompilationService::note_props_for(void* logic_note) const {
    if (!logic_note || !has_note_props_.load(std::memory_order_acquire)) return std::nullopt;
    std::lock_guard lock(mutex_);
    auto it = note_props_.find(logic_note);
    if (it == note_props_.end()) return std::nullopt;
    return it->second;
}

bool ChartCompilationService::is_note_maya_hidden(void* logic_note) const {
    if (!logic_note || !has_maya_hidden_.load(std::memory_order_acquire)) return false;
    std::lock_guard lock(mutex_);
    auto it = note_maya_hidden_.find(logic_note);
    return it != note_maya_hidden_.end() && it->second;
}

std::optional<float> ChartCompilationService::note_arctap_scale_x(void* logic_arctap) const {
    if (!logic_arctap || !has_arctap_scale_x_.load(std::memory_order_acquire)) return std::nullopt;
    std::lock_guard lock(mutex_);
    auto it = note_arctap_scale_x_.find(logic_arctap);
    if (it == note_arctap_scale_x_.end()) return std::nullopt;
    return it->second;
}

void ChartCompilationService::set_note_arctap_visual_type(void* logic_chart, void* logic_arctap, int32_t type) {
    std::lock_guard lock(mutex_);
    chart_owned_notes_[logic_chart].push_back(logic_arctap);
    note_arctap_visual_types_[logic_arctap] = type;
    has_arctap_visual_types_.store(true, std::memory_order_release);
}

std::optional<int32_t> ChartCompilationService::note_arctap_visual_type(void* logic_arctap) const {
    if (!logic_arctap || !has_arctap_visual_types_.load(std::memory_order_acquire)) return std::nullopt;
    std::lock_guard lock(mutex_);
    const auto it = note_arctap_visual_types_.find(logic_arctap);
    return it == note_arctap_visual_types_.end() ? std::nullopt : std::optional{it->second};
}

void ChartCompilationService::apply_render_note_effects(void* render_note,
                                                        void* logic_note,
                                                        uint8_t note_kind) {
    if (!render_note || !logic_note || !has_render_note_effects_.load(std::memory_order_acquire)) return;

    ChartLowerHiddenRule rule{};
    std::vector<OpacityHookEntry> snap;
    bool has_saved = false;
    {
        std::lock_guard lock(mutex_);
        if (auto it = note_lower_hidden_rules_.find(logic_note); it != note_lower_hidden_rules_.end()) {
            rule = it->second;
        }
        snap = opacity_hooks_;
        has_saved = !saved_opacity_baselines_.empty();
    }
    if (!rule.enabled && snap.empty() && !has_saved) return;

    const auto& b = bindings_.get();
    const int32_t progress_z = bindings::LogicNoteView(logic_note, b).progress_z();

    float factor = 1.0f;
    if (rule.enabled && rule.end_z != rule.start_z) {
        const float floor_v = (note_kind == 2) ? rule.arc_floor : 0.0f;
        const float t = std::clamp(
            static_cast<float>((static_cast<double>(progress_z) - rule.start_z) /
                               (static_cast<double>(rule.end_z) - rule.start_z)),
            0.0f, 1.0f);
        factor *= std::max(std::clamp(floor_v, 0.0f, 1.0f), t);
    }
    for (const auto& h : snap) {
        if (h.fn) {
            const float f = h.fn(logic_note, progress_z, note_kind, h.user_data);
            if (std::isfinite(f)) factor *= std::clamp(f, 0.0f, 1.0f);
        }
    }
    if (factor >= 0.999f && !has_saved) return;
    if (note_kind == 2) {
        // Solid Arc (voidType == 0): apply tracked opacity/visibility across mesh children + head/cap
        if (bindings::LogicArcNoteView(logic_note, b).void_type() != 0) return;
        const bindings::RenderNoteView rview(render_note, b);
        const bool hide_when_zero = (factor <= 0.01f || factor >= 0.999f);
        if (const auto mesh = rview.arc_mesh_child()) {
            const auto* children = static_cast<const RawPtrVec*>(mesh.get_children_vector());
            size_t child_count = 0;
            if (children && safe_ptr_vec_count(*children, child_count)) {
                for (size_t i = 0; i < child_count; ++i) {
                    apply_node_opacity_tracked(children->begin[i], factor, hide_when_zero, b);
                }
            }
        }
        if (const auto head = rview.arc_head_node()) {
            apply_node_opacity_tracked(head.raw(), factor, hide_when_zero, b);
        }
        if (const auto cap = rview.arc_cap_sprite()) {
            apply_node_opacity_tracked(cap.raw(), factor, hide_when_zero, b);
        }
        return;
    }

    if (note_kind == 3) {
        // ArcTap: fade/hide both root node, 3D model, and floor shadow with clean baseline restore
        const bindings::RenderNoteView rview(render_note, b);
        apply_node_opacity_tracked(render_note, factor, true, b);
        if (const auto model = rview.arctap_model()) {
            apply_node_opacity_tracked(model.raw(), factor, true, b);
        }
        if (const auto shadow = rview.arctap_ground_shadow()) {
            apply_node_opacity_tracked(shadow.raw(), (factor <= 0.05f) ? 0.0f : 1.0f, true, b);
        }
        return;
    }

    apply_node_opacity_tracked(render_note, factor, false, b);
}

} // namespace ark::runtime
