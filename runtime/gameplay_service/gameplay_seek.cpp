#include "gameplay_service/gameplay_context.hpp"

#include <algorithm>
#include <cmath>
#include <compare>
#include <cstring>
#include <functional>
#include <numbers>
#include <unordered_map>
#include <unordered_set>
#include <limits>
#include <map>
#include <set>
#include <span>
#include <utility>

#include "audio_service/audio_port.hpp"
#include "sandbox_service/isolation_port.hpp"
#include "ark/core/shadow_vtable_manager.hpp"
#include "game/platform_bindings.hpp"
#include "game/targets.hpp"
#include "gameplay_service/timing_port.hpp"
#include "registry_service/registry_port.hpp"
#include "ui_service/touch_port.hpp"

namespace ark::runtime {
/* ========================================================================= */
/* Bidirectional Seek/Rewind, Time Freeze, Blank Sandbox & Side/Meta */
/* ========================================================================= */

void GameplayContext::bind_visual_vtables(const core::RttiResolver& resolver) {
    std::lock_guard lock(mutex_);
    if (const auto* c = resolver.find_class(bindings::CoreTargetNames::kTrackBase)) {
        track_base_vt_ = c->vtable_vaddr;
    }
    if (const auto* c = resolver.find_class(bindings::CoreTargetNames::kBackgroundImage)) {
        bg_image_vt_ = c->vtable_vaddr;
    }
    if (const auto* c = resolver.find_class(bindings::CoreTargetNames::kUILayer)) {
        ui_layer_vt_ = c->vtable_vaddr;
    }
}

void GameplayContext::bind_rewind_runtime(const core::IBinaryImage& image,
                                          const core::RttiResolver& resolver) {
    bindings_.set_from_image(image);
    using S = bindings::GameplayRewindSignatures;
    core::SignatureResolver sig(image);
    std::lock_guard lock(mutex_);
    native_pause_layout_ = bindings::has_baseline_game_layout(image);
    if (const auto* c = resolver.find_class(bindings::CoreTargetNames::kLogicCameraControl)) {
        camera_ctrl_event_vt_ = c->vtable_vaddr;
    }
    if (const auto* c = resolver.find_class(bindings::CoreTargetNames::kLogicSceneControl)) {
        scene_ctrl_event_vt_ = c->vtable_vaddr;
    }
    if (const auto* c = resolver.find_class(bindings::CoreTargetNames::kVisualControlHandler)) {
        visual_handler_vt_ = c->vtable_vaddr;
    }
    if (const auto* c = resolver.find_class(bindings::CoreTargetNames::kScoreState)) {
        score_state_vt_ = c->vtable_vaddr;
    }
    if (auto addr = sig.verify_entry(S::kCameraControllerReset)) {
        native_cam_reset_ = reinterpret_cast<decltype(native_cam_reset_)>(*addr);
    }
    if (auto addr = sig.verify_entry(S::kVisualHandlerApplyCamera)) {
        native_apply_cam_ = reinterpret_cast<decltype(native_apply_cam_)>(*addr);
    }
    if (auto addr = sig.verify_entry(S::kVisualHandlerApplySceneControl)) {
        native_apply_sc_ = reinterpret_cast<decltype(native_apply_sc_)>(*addr);
    }
    if (auto addr = sig.verify_entry(S::kLogicChartSetTimingGroupHidden)) {
        native_set_group_hidden_ = reinterpret_cast<decltype(native_set_group_hidden_)>(*addr);
    }
    if (auto addr = sig.verify_entry(S::kOperatorNewPlt)) {
        native_op_new_ = reinterpret_cast<decltype(native_op_new_)>(*addr);
    }
    if (auto addr = sig.verify_entry(S::kGameSceneCtor)) {
        native_gs_ctor_ = reinterpret_cast<decltype(native_gs_ctor_)>(*addr);
    }
    if (auto addr = sig.verify_entry(S::kGameLoadingSceneCreate)) {
        native_loading_create_ = reinterpret_cast<decltype(native_loading_create_)>(*addr);
    }
    if (auto addr = sig.verify_entry(S::kDirectorGetInstance)) {
        native_director_get_ = reinterpret_cast<decltype(native_director_get_)>(*addr);
    }
    if (auto addr = sig.verify_entry(S::kDirectorReplaceScene)) {
        native_director_replace_ = reinterpret_cast<decltype(native_director_replace_)>(*addr);
    }
    if (auto addr = sig.verify_entry(bindings::CustomSceneFactorySignatures::kDirectorPushScene)) {
        native_director_push_ = reinterpret_cast<decltype(native_director_push_)>(*addr);
    }
    if (auto addr = sig.verify_entry(S::kGameModelSetPaused)) {
        native_game_model_set_paused_ = reinterpret_cast<decltype(native_game_model_set_paused_)>(*addr);
    }
    if (auto addr = sig.verify_entry(S::kGameModelRefreshActiveNotes)) {
        native_refresh_active_notes_ = reinterpret_cast<decltype(native_refresh_active_notes_)>(*addr);
    }
    if (auto addr = sig.verify_entry(S::kLogicColorReleaseTouch)) {
        bind_arc_color_release_touch(reinterpret_cast<ArcColorReleaseTouchFn>(*addr));
    }
}

void GameplayContext::set_rewind_vtables(uintptr_t camera_ctrl_event_vt,
                                         uintptr_t scene_ctrl_event_vt,
                                         uintptr_t visual_handler_vt,
                                         uintptr_t score_state_vt) noexcept {
    std::lock_guard lock(mutex_);
    camera_ctrl_event_vt_ = camera_ctrl_event_vt;
    scene_ctrl_event_vt_ = scene_ctrl_event_vt;
    visual_handler_vt_ = visual_handler_vt;
    score_state_vt_ = score_state_vt;
}

void GameplayContext::set_rewind_callbacks(CameraResetFn cam_reset,
                                           ApplyCameraEventFn apply_cam,
                                           ApplySceneEventFn apply_sc) {
    std::lock_guard lock(mutex_);
    cam_reset_cb_ = std::move(cam_reset);
    apply_cam_cb_ = std::move(apply_cam);
    apply_sc_cb_ = std::move(apply_sc);
}

void GameplayContext::set_sandbox_launcher(SandboxLauncherFn launcher) {
    std::lock_guard lock(mutex_);
    sandbox_launcher_ = std::move(launcher);
}

void GameplayContext::set_blank_sandbox_state_callback(BlankSandboxStateCallback cb) {
    std::lock_guard lock(mutex_);
    blank_sandbox_cb_ = std::move(cb);
}

void GameplayContext::notify_blank_sandbox_state(bool active) {
    BlankSandboxStateCallback cb;
    {
        std::lock_guard lock(mutex_);
        cb = blank_sandbox_cb_;
    }
    if (cb) cb(active);
}

void GameplayContext::bind_auxiliary_services(IAudioPort* audio,
                                              ITelemetryPort* telemetry) noexcept {
    std::lock_guard lock(mutex_);
    audio_ = audio;
    telemetry_ = telemetry;
}

void GameplayContext::rewind_camera_and_scene_controls(void* scene,
                                                       void* game,
                                                       int32_t target_ms,
                                                       const std::vector<void*>& notes) {
    const auto& b = bindings_.get();
    auto valid_stride_range = [](const void* begin, const void* end, size_t stride, size_t max_count) {
        const auto first = reinterpret_cast<uintptr_t>(begin);
        const auto last = reinterpret_cast<uintptr_t>(end);
        return (first != 0 || last == 0) && last >= first && stride > 0 &&
               (last - first) % stride == 0 && (last - first) / stride <= max_count;
    };

    uintptr_t cam_vt = 0;
    uintptr_t sc_vt = 0;
    uintptr_t vh_vt = 0;
    CameraResetFn cam_reset_cb;
    ApplyCameraEventFn apply_cam_cb;
    ApplySceneEventFn apply_sc_cb;
    decltype(native_cam_reset_) native_cam_reset = nullptr;
    decltype(native_apply_cam_) native_apply_cam = nullptr;
    decltype(native_apply_sc_) native_apply_sc = nullptr;
    decltype(native_set_group_hidden_) native_set_group_hidden = nullptr;
    {
        std::lock_guard lock(mutex_);
        cam_vt = camera_ctrl_event_vt_;
        sc_vt = scene_ctrl_event_vt_;
        vh_vt = visual_handler_vt_;
        cam_reset_cb = cam_reset_cb_;
        apply_cam_cb = apply_cam_cb_;
        apply_sc_cb = apply_sc_cb_;
        native_cam_reset = native_cam_reset_;
        native_apply_cam = native_apply_cam_;
        native_apply_sc = native_apply_sc_;
        native_set_group_hidden = native_set_group_hidden_;
    }

    const bindings::GameSceneView sv(scene, b);
    const bindings::GameModelView gm(game, b);
    const auto vh = sv.visual_handler();
    const bool vh_matched =
        vh && (vh_vt == 0 ||
               reinterpret_cast<uintptr_t>(core::ShadowVTableManager::canonical_vtable(vh.raw())) == vh_vt);
    void* cam_ctrl = gm.camera_controller().raw();
    if (!cam_ctrl && vh_matched) {
        cam_ctrl = vh.camera_controller().raw();
    }

    std::vector<void*> cam_events;
    std::vector<void*> sc_events;
    for (void* note : notes) {
        if (!note) continue;
        const auto vt = reinterpret_cast<uintptr_t>(core::ShadowVTableManager::canonical_vtable(note));
        if (cam_vt != 0 && vt == cam_vt) {
            cam_events.push_back(note);
        } else if (sc_vt != 0 && vt == sc_vt) {
            sc_events.push_back(note);
        }
    }

    // 1. Reset CameraController to default pose and replay completed LogicCameraControl events (< target_ms)
    if (cam_ctrl && (!cam_events.empty() || cam_reset_cb || native_cam_reset)) {
        if (cam_reset_cb) cam_reset_cb(cam_ctrl);
        else if (native_cam_reset) native_cam_reset(cam_ctrl);
    }
    if (!cam_events.empty()) {
        std::stable_sort(cam_events.begin(), cam_events.end(), [&](void* lhs, void* rhs) {
            return bindings::LogicNoteView(lhs, b).end_time_ms() <
                   bindings::LogicNoteView(rhs, b).end_time_ms();
        });
        for (void* ev : cam_events) {
            const bindings::LogicCameraControlView cv(ev, b);
            cv.set_missed_flag(0);
            cv.set_judged_flag(0);
            cv.set_judge_result(-1);
            cv.set_active_flag(0);
            const int32_t fire_ms = cv.end_time_ms();
            if (fire_ms < target_ms) {
                cv.set_judged_flag(1);
                if (vh_matched && (apply_cam_cb || native_apply_cam)) {
                    const int32_t orig_dur = cv.duration_ms();
                    cv.set_duration_ms(0);
                    if (apply_cam_cb) apply_cam_cb(vh.raw(), ev);
                    else native_apply_cam(vh.raw(), ev);
                    cv.set_duration_ms(orig_dur);
                }
            }
        }
    }

    // 2. Reset GameModel enwiden camera / lanes state, track alpha, and LogicChart hidegroup flags
    gm.set_enwiden_cam_start_ms(0);
    gm.set_enwiden_cam_enable(0);
    gm.set_enwiden_cam_dur_ms(1.0f);
    gm.set_enwiden_cam_factor(1.0f);
    gm.set_enwiden_cam_prev_factor(1.0f);

    gm.set_enwiden_lane_start_ms(0);
    gm.set_enwiden_lane_enable(0);
    gm.set_enwiden_lane_dur_ms(1.0f);
    gm.set_extra_lanes_alpha(0.0f);

    if (vh_matched && vh_vt != 0) {
        vh.set_track_alpha(255);
    }

    const auto chart = gm.logic_chart();
    auto set_group_hidden = [&](int32_t group_id, bool hidden) {
        if (native_set_group_hidden && chart) {
            native_set_group_hidden(chart.raw(), group_id, hidden);
        } else if (chart && group_id >= 0) {
            auto* tg_begin = chart.timing_groups_begin();
            auto* tg_end = chart.timing_groups_end();
            if (valid_stride_range(tg_begin, tg_end, sizeof(void*), 4096)) {
                const size_t count = static_cast<size_t>(tg_end - tg_begin);
                if (static_cast<size_t>(group_id) < count && tg_begin[group_id]) {
                    bindings::TimingGroupAttrView(tg_begin[group_id], b).set_hidden(hidden);
                }
            }
        }
        for (void* n : notes) {
            const bindings::LogicNoteView nv(n, b);
            if (nv && nv.timing_group_idx() == group_id && classify_logic_note(n) != NoteKind::Unknown) {
                nv.set_group_hidden(hidden ? 1 : 0);
            }
        }
    };

    std::unordered_set<int32_t> animated_groups;
    for (void* ev : sc_events) {
        const bindings::LogicSceneControlView control(ev, b);
        if (control.control_type() == 4 && animated_groups.insert(control.timing_group_idx()).second) {
            set_group_hidden(control.timing_group_idx(), false);
        }
    }

    if (!sc_events.empty()) {
        std::stable_sort(sc_events.begin(), sc_events.end(), [&](void* lhs, void* rhs) {
            return bindings::LogicNoteView(lhs, b).end_time_ms() <
                   bindings::LogicNoteView(rhs, b).end_time_ms();
        });
        for (void* ev : sc_events) {
            const bindings::LogicSceneControlView scv(ev, b);
            scv.set_missed_flag(0);
            scv.set_judged_flag(0);
            scv.set_judge_result(-1);
            scv.set_active_flag(0);

            const int32_t fire_ms = scv.end_time_ms();
            if (fire_ms >= target_ms) continue;
            scv.set_judged_flag(1);

            const int32_t sc_type = scv.control_type();
            const float param1 = scv.param1();
            const int32_t param2 = scv.param2();
            const int32_t start_ms = scv.start_time_ms();

            if (sc_type == 5) {
                // enwidencamera (verified from 0x7e04f0 & 0x1488858..0x14888d8)
                const float dur = param1 > 0.0f ? param1 : 1.0f;
                const int32_t enable = (param2 != 0) ? 1 : 0;
                gm.set_enwiden_cam_start_ms(start_ms);
                gm.set_enwiden_cam_enable(enable);
                gm.set_enwiden_cam_dur_ms(dur);
                const float frac = std::clamp(static_cast<float>(target_ms - start_ms) / dur, 0.0f, 1.0f);
                const float factor = enable ? (1.0f + 0.5f * frac) : (1.5f - 0.5f * frac);
                gm.set_enwiden_cam_factor(factor);
            } else if (sc_type == 6) {
                // enwidenlanes (verified from 0x7e0518 & 0x14888dc..0x1488920)
                const float dur = param1 > 0.0f ? param1 : 1.0f;
                const int32_t enable = (param2 != 0) ? 1 : 0;
                gm.set_enwiden_lane_start_ms(start_ms);
                gm.set_enwiden_lane_enable(enable);
                gm.set_enwiden_lane_dur_ms(dur);
                const float frac = std::clamp(static_cast<float>(target_ms - start_ms) / dur, 0.0f, 1.0f);
                const float alpha = enable ? frac : (1.0f - frac);
                gm.set_extra_lanes_alpha(alpha);
            } else if (sc_type == 4) {
                // hidegroup (verified from 0x7e04d4 & 0x132f40c)
                set_group_hidden(scv.timing_group_idx(), param2 != 0);
            } else if (vh_matched && (apply_sc_cb || native_apply_sc)) {
                scv.set_param1(0.0f);
                if (apply_sc_cb) apply_sc_cb(vh.raw(), ev);
                else native_apply_sc(vh.raw(), ev);
                scv.set_param1(param1);
            }
        }
    }

    // Force TrackLayer to commit the updated 6K camera width projection on the next frame
    // by ensuring prev_factor differs from the newly recomputed factor.
    const float final_cam_factor = gm.enwiden_cam_factor();
    gm.set_enwiden_cam_prev_factor(final_cam_factor > 1.25f ? (final_cam_factor - 0.001f)
                                                            : (final_cam_factor + 0.001f));

    // 3. Rewind timed visual action cursor (verified from 0x1435b68)
    if (const auto rq = sv.replay_queue()) {
        auto* q_begin = rq.vec_begin();
        auto* q_end = rq.vec_end();
        const size_t stride = rq.entry_stride();
        if (valid_stride_range(q_begin, q_end, stride, 8192)) {
            const size_t count = static_cast<size_t>(q_end - q_begin) / stride;
            size_t next_idx = 0;
            while (next_idx < count) {
                if (rq.entry_time_ms(next_idx) > target_ms) break;
                ++next_idx;
            }
            rq.set_cursor(next_idx);
        }
    }
}

namespace {

std::span<void* const> arc_mesh_segments(const bindings::RenderNoteView& render) {
    const auto mesh = render.arc_mesh_child();
    const auto* vector = mesh ? mesh.children_vector() : nullptr;
    if (!vector) return {};
    const auto* first = bindings::detail::read_mem<void* const*>(vector, 0);
    const auto* last = bindings::detail::read_mem<void* const*>(vector, sizeof(void*));
    const auto begin = reinterpret_cast<uintptr_t>(first);
    const auto end = reinterpret_cast<uintptr_t>(last);
    if (!begin || end < begin || (end - begin) % sizeof(void*) != 0 ||
        (end - begin) / sizeof(void*) > 4096) return {};
    return {first, (end - begin) / sizeof(void*)};
}

} // namespace

void GameplayContext::capture_arc_mesh_start(void* render) {
    if (!render || !set_arc_segment_start_ || sandbox_mode() != ARK_SANDBOX_OFFLINE || !is_gameplay_thread()) return;
    const auto& b = bindings_.get();
    const bindings::RenderNoteView view(render, b);
    void* logic = view.logic_note();
    if (!logic) return;
    const auto segments = arc_mesh_segments(view);
    if (segments.empty()) return;
    std::lock_guard lock(mutex_);
    const auto existing = arc_mesh_starts_.find(render);
    if (existing != arc_mesh_starts_.end()) {
        const auto& saved = existing->second;
        if (saved.logic_note == logic && saved.revision == chart_revision_ &&
            std::ranges::equal(segments, saved.segments, {}, std::identity{},
                               [](const auto& entry) { return entry.first; })) return;
    } else if (arc_mesh_starts_.size() >= 32768) {
        return;
    }
    ArcMeshStart start{logic, chart_revision_, {}};
    start.segments.reserve(segments.size());
    for (auto* node : segments) {
        const auto value = bindings::ArcMeshSegmentView(node, b).start_position();
        if (!value || !std::isfinite(value->x) || !std::isfinite(value->y) || !std::isfinite(value->z)) return;
        start.segments.emplace_back(node, *value);
    }
    arc_mesh_starts_.insert_or_assign(render, std::move(start));
}

bool GameplayContext::rewind_arc_mesh(void* render, void* logic) {
    if (!set_arc_segment_start_) return false;
    const auto& b = bindings_.get();
    const auto segments = arc_mesh_segments(bindings::RenderNoteView(render, b));
    if (segments.empty()) return false;
    std::lock_guard lock(mutex_);
    const auto it = arc_mesh_starts_.find(render);
    if (it != arc_mesh_starts_.end() && it->second.logic_note == logic && it->second.revision == chart_revision_ &&
        std::ranges::equal(segments, it->second.segments, {}, std::identity{}, [](const auto& entry) { return entry.first; })) {
        for (const auto& [node, start] : it->second.segments) set_arc_segment_start_(node, &start);
    }
    // RenderArcNote::update can hide a segment without ever calling clipMesh.
    for (auto* node : segments) bindings::CocosNodeView(node, b).set_visible(true);
    return true;
}

bool GameplayContext::refresh_note_render_window(void* scene, void* game, int32_t target_ms) {
    const auto& b = bindings_.get();
    const bindings::GameModelView gm(game, b);
    const auto chart = gm.logic_chart();
    if (!chart || !b.gameplay.timing_group_render_end_ms_offset) return false;
    const auto groups = chart.timing_groups_begin();
    const auto groups_end = chart.timing_groups_end();
    const auto begin_addr = reinterpret_cast<uintptr_t>(groups);
    const auto end_addr = reinterpret_cast<uintptr_t>(groups_end);
    if (!begin_addr || end_addr <= begin_addr || (end_addr - begin_addr) % sizeof(void*) != 0 ||
        (end_addr - begin_addr) / sizeof(void*) > 4096) return false;

    size_t reactivated = 0;
    for (auto it = groups; it != groups_end; ++it) {
        if (bindings::TimingGroupAttrView(*it, b).restore_render_activity(target_ms)) ++reactivated;
    }
    if (logger_ && reactivated) {
        logger_->log(ARK_LOG_DEBUG, "GameplayContext", "Reactivated " + std::to_string(reactivated) +
                     " timing groups at " + std::to_string(target_ms) + " ms");
    }
    bindings::GameSceneView(scene, b).track_layer().set_render_time_ms(target_ms);
    // Update just the native render candidates and their depths. The normal tick also processes input,
    // judgement and camera events, which would change gameplay while the pause preview is open.
    const auto timing_begin = reinterpret_cast<uintptr_t>(chart.timing_vecs_begin());
    const auto timing_end = reinterpret_cast<uintptr_t>(chart.timing_vecs_end());
    if (!native_refresh_active_notes_ || !timing_begin || timing_end <= timing_begin ||
        (timing_end - timing_begin) % sizeof(void*) != 0 || timing_end - timing_begin > end_addr - begin_addr) return false;
    native_refresh_active_notes_(game);
    return true;
}

void GameplayContext::rewind_long_notes_and_arc_groups(void* game,
                                                       int32_t target_ms,
                                                       const std::vector<void*>& notes,
                                                       bool replay_seek) {
    const auto& b = bindings_.get();
    auto valid_stride_range = [](const void* begin, const void* end, size_t stride, size_t max_count) {
        const auto first = reinterpret_cast<uintptr_t>(begin);
        const auto last = reinterpret_cast<uintptr_t>(end);
        return (first != 0 || last == 0) && last >= first && stride > 0 &&
               (last - first) % stride == 0 && (last - first) / stride <= max_count;
    };

    // Restore long-note state and the locks of each connected Arc chain.
    size_t restored_meshes = 0;
    std::unordered_set<void*> reset_arc_chains;
    for (void* note : notes) {
        if (!note) continue;
        const NoteKind kind = classify_logic_note(note);
        if (kind != NoteKind::Hold && kind != NoteKind::Arc) continue;
        const bindings::LogicLongNoteView lnv(note, b);
        const int32_t start = lnv.start_time_ms();
        const int32_t end = std::max(start, lnv.end_time_ms());
        if (kind == NoteKind::Arc) {
            const auto arc = bindings::LogicArcNoteView(note, b);
            if (const auto chain = arc.arc_group(); chain && reset_arc_chains.insert(chain.raw()).second) {
                chain.reset_lock();
            }
        }
        if (kind == NoteKind::Hold) lnv.set_hold_touched_flag(0);
        if (end < target_ms) continue;

        if (kind == NoteKind::Arc) {
            bindings::LogicArcNoteView(note, b).reset_advance_flags();
            if (const auto render = lnv.render_note()) {
                render.clear_arc_force_clip();
                if (rewind_arc_mesh(render.raw(), note)) ++restored_meshes;
            }
        } else {
            lnv.clear_started_flag();
        }

        lnv.set_held_flag0(0);
        lnv.set_held_flag1(0);
        lnv.set_ticked_flag(0);

        auto* jp_begin = lnv.judge_points_begin();
        auto* jp_end = lnv.judge_points_end();
        const size_t stride = lnv.judge_point_stride();
        if (valid_stride_range(jp_begin, jp_end, stride, 4096)) {
            const size_t count = static_cast<size_t>(jp_end - jp_begin) / stride;
            for (size_t idx = 0; idx < count; ++idx) {
                const bool past = lnv.judge_point_time(idx) < target_ms;
                if (replay_seek || !past) {
                    lnv.set_judge_point_judged(idx, past ? 1 : 0);
                }
            }
        }
    }

    if (logger_ && restored_meshes) {
        logger_->log(ARK_LOG_DEBUG, "GameplayContext", "Rewound " + std::to_string(restored_meshes) + " Arc meshes");
    }
    const bindings::GameModelView gm(game, b);
    // LogicChart's color table is separate from the connected LogicArcGroup chains on individual arcs.
    // Release registered owners through the native helper before clearing the per-color cooldown.
    if (const auto chart = gm.logic_chart()) {
        auto* colors = chart.arc_colors_begin();
        auto* colors_end = chart.arc_colors_end();
        if (valid_stride_range(colors, colors_end, sizeof(void*), 4096)) {
            for (auto it = colors; it != colors_end; ++it) {
                const bindings::LogicColorView color(*it, b);
                if (!color) continue;
                const auto touch_owner = color.touch_owner();
                if (touch_owner != -1 && native_arc_color_release_touch_) {
                    native_arc_color_release_touch_(color.raw(), touch_owner, target_ms);
                }
                color.reset_contact_state();
            }
        }
    }

    // 3. Mark active touch entries inactive so GameModel::update drains them cleanly
    auto* t_begin = gm.active_touches_begin();
    auto* t_end = gm.active_touches_end();
    const size_t t_stride = gm.active_touch_stride();
    if (valid_stride_range(t_begin, t_end, t_stride, 256)) {
        const size_t count = static_cast<size_t>(t_end - t_begin) / t_stride;
        for (size_t idx = 0; idx < count; ++idx) {
            gm.active_touch_at(idx).set_alive(0);
        }
    }
}

void GameplayContext::reset_score_state_full(void* score_state) {
    if (!score_state) return;
    const bindings::ScoreStateView ss(score_state, bindings_.get());
    uintptr_t ss_vt = 0;
    {
        std::lock_guard lock(mutex_);
        ss_vt = score_state_vt_;
    }
    const bool native_ss =
        (ss_vt != 0 &&
         reinterpret_cast<uintptr_t>(core::ShadowVTableManager::canonical_vtable(score_state)) == ss_vt);
    const float reset_hp =
        native_ss ? std::clamp(ss.initial_hp(), 0.0f, 100.0f) : 100.0f;

    ss.set_max_combo(0);
    ss.set_score(0);
    ss.set_score_shadow(0);
    ss.set_hp(reset_hp);
    ss.set_combo(0);
    ss.set_max_pure(0);
    ss.set_pure(0);
    ss.set_far(0);
    ss.set_lost(0);
    ss.set_max_pure_shadow(0);
    ss.set_pure_shadow(0);
    ss.set_far_shadow(0);
    ss.set_lost_shadow(0);
    ss.set_far_late(0);
    ss.set_far_early(0);
    ss.set_pure_late(0);
    ss.set_pure_early(0);
    ss.set_partner_combo_triggers(0);
    ss.set_delta_sum(0);
    ss.set_timed_count(0);
}

std::optional<std::vector<void*>> GameplayContext::collect_chart_notes(void* game) const {
    if (!game) return std::nullopt;
    const auto& b = bindings_.get();
    const bindings::GameModelView gm(game, b);
    auto valid_range = [](const void* begin, const void* end, size_t limit) {
        const auto first = reinterpret_cast<uintptr_t>(begin);
        const auto last = reinterpret_cast<uintptr_t>(end);
        return (first != 0 || last == 0) && last >= first &&
               (last - first) % sizeof(void*) == 0 && (last - first) / sizeof(void*) <= limit;
    };
    void* const* begin = nullptr;
    void* const* end = nullptr;
    if (const auto chart = gm.logic_chart()) {
        auto* cb = chart.all_notes_begin();
        auto* ce = chart.all_notes_end();
        if (cb && ce && ce > cb && valid_range(cb, ce, 65536)) {
            begin = cb;
            end = ce;
        }
    }
    if (!begin) {
        begin = gm.notes_begin();
        end = gm.notes_end();
        if (!valid_range(begin, end, 65536)) return std::nullopt;
    }

    std::vector<void*> notes;
    if (begin == end) return notes;
    notes.reserve(static_cast<size_t>(end - begin));
    for (auto it = begin; it != end; ++it) {
        void* note = *it;
        if (!note) continue;
        notes.push_back(note);
        if (classify_logic_note(note) == NoteKind::Arc) {
            const bindings::LogicArcNoteView av(note, b);
            auto* taps_begin = av.arctaps_begin();
            auto* taps_end = av.arctaps_end();
            if (!valid_range(taps_begin, taps_end, 65536)) return std::nullopt;
            for (auto tap = taps_begin; tap != taps_end; ++tap) {
                if (*tap) notes.push_back(*tap);
            }
        }
    }
    return notes;
}

void GameplayContext::track_chart_notes(void* scene) {
    if ((!note_pipeline_ && !set_arc_segment_start_) || active_scene() != scene) return;
    if (auto notes = collect_chart_notes(bindings::GameSceneView(scene, bindings_.get()).game_model().raw())) {
        if (note_pipeline_) note_pipeline_->track_chart_notes(scene, *notes);
        if (set_arc_segment_start_ && sandbox_mode() == ARK_SANDBOX_OFFLINE && is_gameplay_thread()) {
            for (auto* note : *notes) {
                if (classify_logic_note(note) != NoteKind::Arc) continue;
                const auto render = bindings::LogicArcNoteView(note, bindings_.get()).render_note();
                capture_arc_mesh_start(render.raw());
            }
        }
    }
}

bool GameplayContext::seek_to_ms(int32_t target_ms, bool reset_notes, bool reset_score) {
    return seek_to_ms_impl(target_ms, reset_notes, reset_score, false, nullptr);
}

bool GameplayContext::seek_replay_to_ms(int32_t target_ms, const ArkReplaySeekState* state,
                                        std::span<const ArkReplayJudgeEvent> boundary_events) {
    if (!is_gameplay_thread()) return false;
    if (state) {
        const int32_t counts[] = {state->combo, state->max_combo, state->max_pure, state->pure, state->far,
                                 state->lost, state->pure_early, state->pure_late, state->far_early, state->far_late};
        if (state->score < 0 || state->score > 50000000 || !std::isfinite(state->hp) ||
            std::ranges::any_of(counts, [](int32_t n) { return n < 0 || n > 65536; })) return false;
    }
    return seek_to_ms_impl(target_ms, true, true, true, state, boundary_events);
}

bool GameplayContext::seek_to_ms_impl(int32_t target_ms, bool reset_notes, bool reset_score, bool replay_seek,
                                      const ArkReplaySeekState* state,
                                      std::span<const ArkReplayJudgeEvent> boundary_events,
                                      bool restore_scene_controls) {
    if (replay_seek != (isolator_ && isolator_->is_playfield_controlled())) return false;
    if (sandbox_mode_.load(std::memory_order_acquire) != ARK_SANDBOX_OFFLINE) {
        if (logger_) logger_->log(ARK_LOG_WARN, "GameplayContext", "Blocked seek_to_ms(): requires ARK_SANDBOX_OFFLINE");
        return false;
    }

    const auto& b = bindings_.get();
    void* scene = active_scene();
    const bindings::GameSceneView sv(scene, b);
    if (!sv || is_blank_sandbox_mode() || sv.is_finished()) return false;
    const auto gm = sv.game_model();
    if (!gm) return false;
    const auto timeline = gm.timeline();
    if (!timeline || !audio_) return false;
    const bool rewinding = target_ms < timeline.effective_time_ms();

    std::optional<std::vector<void*>> notes;
    if (reset_notes) {
        notes = collect_chart_notes(gm.raw());
        if (!notes) return false;
    }
    void* score_state = reset_score ? gm.score_state().raw() : nullptr;
    if (reset_score && (!score_state || b.gameplay.score_state_lost_shadow_offset == 0)) return false;

    const bool steady_clock = timeline.use_override() != 0;
    const int32_t offset_ms = timeline.audio_offset_ms();
    const int64_t chart_clock = static_cast<int64_t>(target_ms) + offset_ms;
    if (steady_clock && (chart_clock < std::numeric_limits<int32_t>::min() ||
                         chart_clock > std::numeric_limits<int32_t>::max())) return false;
    const bool needs_origin = !timeline.audio_started();
    if (needs_origin && (!timing_ || !timing_->initialize_music_origin())) return false;
    const int32_t start_chart_ms = timeline.audio_start_chart_ms();
    const int32_t old_raw_ms = timeline.raw_audio_ms();
    const int64_t audio_delta = static_cast<int64_t>(target_ms) - start_chart_ms;
    const bool preroll = audio_delta < 0;
    const int64_t audio_ms = std::max<int64_t>(0, audio_delta);
    if (audio_ms > std::numeric_limits<int32_t>::max() ||
        (preroll && !timeline.music_start_offset()) ||
        (!steady_clock && (audio_ms == 0 || start_chart_ms == std::numeric_limits<int32_t>::min())) ||
        !audio_->seek_gameplay_bgm(static_cast<int32_t>(audio_ms))) {
        if (needs_origin) (void)audio_->set_bgm_paused(gm.is_paused(), 0);
        return false;
    }

    // Keep the native clock source. When it uses steady time, rebase its reference
    // by the change to the steady component, with the same 32-bit wrap as the game.
    if (steady_clock) {
        const uint32_t old_clock = static_cast<uint32_t>(timeline.override_ms());
        const uint32_t start_mono = static_cast<uint32_t>(timeline.start_mono_ms());
        const int32_t preroll_delta = (old_raw_ms <= 0 ? 3000 : 0) - (audio_ms == 0 ? 3000 : 0);
        const uint32_t rebased = start_mono + old_clock - static_cast<uint32_t>(chart_clock) +
                                 static_cast<uint32_t>(audio_ms) - static_cast<uint32_t>(old_raw_ms) +
                                 static_cast<uint32_t>(preroll_delta);
        timeline.set_start_mono_ms(static_cast<int32_t>(rebased));
        timeline.set_override_ms(static_cast<int32_t>(chart_clock));
        timeline.set_audio_offset_ms(offset_ms);
    } else {
        timeline.set_audio_offset_ms(static_cast<int32_t>(-static_cast<int64_t>(start_chart_ms)));
    }
    timeline.set_raw_audio_ms(static_cast<int32_t>(audio_ms));
    if (preroll) {
        (void)audio_->set_bgm_paused(true, 0);
        timeline.set_audio_started(0);
    } else if (needs_origin && !gm.is_paused()) {
        (void)audio_->set_bgm_paused(false, 0);
    }
    if (gm.is_paused()) {
        timeline.set_paused_time_base(preroll ? target_ms : start_chart_ms);
    }
    if (rewinding) audio_->clear_gameplay_hit_sfx_history();
    if (timing_) timing_->note_timeline_seeked(target_ms);

    if (notes) {
        bool previewing;
        {
            std::lock_guard lock(mutex_);
            custom_hold_activated_.clear();
            active_fingers_.clear();
            previewing = preview_active_;
        }
        if (!previewing && restore_scene_controls) rewind_camera_and_scene_controls(scene, gm.raw(), target_ms, *notes);
        const int32_t rewind_ms = target_ms + (replay_seek && target_ms < std::numeric_limits<int32_t>::max());
        for (void* note : *notes) {
            const auto kind = classify_logic_note(note);
            if ((replay_seek || tap_vt_ != 0) && kind == NoteKind::Unknown) continue;
            const bindings::LogicNoteView nv(note, b);
            const auto start = nv.start_time_ms();
            const auto end = std::max(start, nv.end_time_ms());
            bool consumed = end < rewind_ms;
            if (replay_seek && (kind == NoteKind::Tap || kind == NoteKind::ArcTap || kind == NoteKind::Flick)) {
                const auto pos = nv.start_pos();
                const auto match = std::ranges::find_if(boundary_events, [&](const auto& ev) {
                    return ev.note_kind == static_cast<uint8_t>(kind) && ev.note_time_ms == start &&
                           (!pos || ev.lane < 0 || std::abs(pos.lane() - ev.lane) < 0.5f) &&
                           (!pos || kind != NoteKind::ArcTap ||
                            (std::abs(pos.x() - ev.x) < 0.01f && std::abs(pos.y() - ev.y) < 0.01f));
                });
                if (match != boundary_events.end()) consumed = match->time_ms <= target_ms;
            }
            if (const auto render_note = nv.render_note()) {
                const bool visible = !consumed && nv.group_hidden() == 0;
                render_note.set_visible_field(visible);

                std::optional<uint8_t> restored_opacity;
                if (kind == NoteKind::Arc && !consumed && target_ms <= start &&
                    bindings::LogicArcNoteView(note, b).void_type() == 0) {
                    // Restore the constructor's opacity because the native update can retain a miss fade.
                    constexpr uint8_t kSolidArcInitialOpacity = 225;
                    restored_opacity = kSolidArcInitialOpacity;
                    if (render_note.opacity() != kSolidArcInitialOpacity) {
                        render_note.set_opacity(kSolidArcInitialOpacity);
                    }
                } else if (kind == NoteKind::Hold && !consumed && target_ms <= start) {
                    // Restore full Hold opacity and rebase any cached render-transform baseline.
                    constexpr uint8_t kHoldInitialOpacity = 220;
                    restored_opacity = kHoldInitialOpacity;
                    if (render_note.opacity() != kHoldInitialOpacity) {
                        render_note.set_opacity(kHoldInitialOpacity);
                    }
                }
                if (note_pipeline_) note_pipeline_->rebase_render_state(render_note.raw(), visible, restored_opacity);
            }
            if (consumed && !replay_seek) continue;
            // Rewind judgement while preserving the chart's input-enable flag.
            nv.set_missed_flag(0);
            nv.set_judged_flag(consumed ? 1 : 0);
            nv.set_judge_result(-1);
        }
        rewind_long_notes_and_arc_groups(gm.raw(), rewind_ms, *notes, replay_seek);
        if (timing_) {
            const auto logic_chart = gm.logic_chart() ? gm.logic_chart() : sv.logic_chart();
            timing_->apply_note_cutoff_to_logic_chart(logic_chart.raw());
        }
        const bool refreshed_native_window = refresh_note_render_window(scene, gm.raw(), target_ms);
        for (void* note : *notes) {
            const auto kind = classify_logic_note(note);
            if (kind == NoteKind::Unknown) continue;
            const bindings::LogicNoteView nv(note, b);
            const auto render = nv.render_note();
            if (!render) continue;
            if (kind == NoteKind::Arc) {
                // The cap lives under TrackLayer, outside the RenderArcNote subtree.
                render.arc_cap_sprite().set_visible(false);
            }
            // RenderNote::update needs the progress Z for the new reference time.
            if (!refreshed_native_window && b.verified_layout && std::max(nv.start_time_ms(), nv.end_time_ms()) >= rewind_ms &&
                nv.judged_flag() == 0 && nv.group_hidden() == 0 &&
                (kind == NoteKind::Arc || kind == NoteKind::ArcTap)) {
                if (const auto depth = track_depth_at(nv.start_time_ms(), nv.timing_group_idx(), target_ms)) {
                    if (*depth > static_cast<float>(INT32_MIN) && *depth < static_cast<float>(INT32_MAX)) {
                        nv.set_progress_z(static_cast<int32_t>(*depth));
                        render.update_vcall(target_ms);
                    }
                }
            }
            if (timing_) timing_->apply_note_visibility_cutoff(render.raw(), note);
        }
    }
    if (score_state) {
        reset_score_state_full(score_state);
        if (state) {
            const bindings::ScoreStateView ss(score_state, b);
            ss.set_score(state->score);
            ss.set_score_shadow(state->score / 3);
            ss.set_combo(state->combo);
            ss.set_max_combo(std::max(state->combo, state->max_combo));
            ss.set_hp(std::clamp(state->hp, 0.0f, 100.0f));
            ss.set_max_pure(state->max_pure);
            ss.set_max_pure_shadow(state->max_pure / 6);
            ss.set_pure(state->pure);
            ss.set_pure_shadow(state->pure / 5);
            ss.set_far(state->far);
            ss.set_far_shadow(state->far * 2);
            ss.set_lost(state->lost);
            ss.set_lost_shadow(state->lost * 6);
            ss.set_pure_early(state->pure_early);
            ss.set_pure_late(state->pure_late);
            ss.set_far_early(state->far_early);
            ss.set_far_late(state->far_late);
        }
        if (telemetry_) telemetry_->reset_telemetry(gm.is_paused());
    }

    if (isolator_) {
        isolator_->mark_session_modified("seek_rewind");
    }
    return true;
}

int32_t GameplayContext::compute_segment_lead_start_ms(int32_t start_ms,
                                                       int32_t lead_real_ms,
                                                       float clock_rate,
                                                       int32_t min_allowed_ms) noexcept {
    const float rate = std::isfinite(clock_rate) ? std::clamp(clock_rate, 0.25f, 2.50f) : 1.0f;
    const int32_t clamped_lead = std::clamp(lead_real_ms, 0, 15000);
    const int64_t lead_chart_ms = static_cast<int64_t>(std::llround(static_cast<double>(clamped_lead) * rate));
    const int64_t raw_target = static_cast<int64_t>(start_ms) - lead_chart_ms;
    const int64_t clamped_target = std::max<int64_t>(min_allowed_ms, raw_target);
    return static_cast<int32_t>(std::clamp<int64_t>(clamped_target, INT32_MIN, INT32_MAX));
}

bool GameplayContext::prepare_segment(int32_t start_ms, PrepareSegmentOptions opts) {
    if (sandbox_mode_.load(std::memory_order_acquire) != ARK_SANDBOX_OFFLINE) {
        if (logger_) logger_->log(ARK_LOG_WARN, "GameplayContext", "Blocked prepare_segment(): requires ARK_SANDBOX_OFFLINE");
        return false;
    }
    if (opts.strict_end_ms.has_value() && *opts.strict_end_ms < start_ms) {
        if (logger_) logger_->log(ARK_LOG_WARN, "GameplayContext", "Blocked prepare_segment(): strict_end_ms < start_ms");
        return false;
    }

    const auto& b = bindings_.get();
    void* scene = active_scene();
    const bindings::GameSceneView sv(scene, b);
    if (!sv || is_blank_sandbox_mode() || sv.is_finished()) return false;
    const auto gm = sv.game_model();
    if (!gm) return false;
    const auto timeline = gm.timeline();
    if (!timeline) return false;

    const float rate = timing_ ? timing_->clock_rate() : 1.0f;
    const int32_t origin = timeline.audio_start_chart_ms();
    // The steady clock can hold BGM at zero while the chart clock runs below -3000.
    // Keep all three real seconds near A=0 even when the chart runs faster than 1x.
    const int32_t min_allowed = timeline.use_override() && timeline.music_start_offset()
        ? std::numeric_limits<int32_t>::min()
        : origin;
    const int32_t seek_target = compute_segment_lead_start_ms(start_ms, opts.lead_real_ms, rate, min_allowed);

    const int32_t old_a = timing_ ? timing_->note_hide_before_ms() : std::numeric_limits<int32_t>::min();
    const int32_t old_b = timing_ ? timing_->note_hide_after_ms() : std::numeric_limits<int32_t>::max();
    if (timing_) {
        (void)timing_->set_note_hide_before_ms(opts.suppress_until_start ? start_ms : std::numeric_limits<int32_t>::min());
        (void)timing_->set_note_hide_after_ms(opts.strict_end_ms.value_or(std::numeric_limits<int32_t>::max()));
    }
    if (!seek_to_ms(seek_target, /*reset_notes=*/true, /*reset_score=*/!opts.keep_combo)) {
        if (timing_) {
            (void)timing_->set_note_hide_before_ms(old_a);
            (void)timing_->set_note_hide_after_ms(old_b);
        }
        return false;
    }

    if (opts.freeze_enwiden) {
        if (auto notes = collect_chart_notes(gm.raw())) {
            uintptr_t sc_vt = 0;
            {
                std::lock_guard lock(mutex_);
                sc_vt = scene_ctrl_event_vt_;
            }
            if (sc_vt != 0) {
                std::vector<void*> sc_events;
                for (void* n : *notes) {
                    if (n &&
                        reinterpret_cast<uintptr_t>(core::ShadowVTableManager::canonical_vtable(n)) == sc_vt) {
                        sc_events.push_back(n);
                    }
                }
                std::stable_sort(sc_events.begin(), sc_events.end(), [&](void* lhs, void* rhs) {
                    return bindings::LogicNoteView(lhs, b).end_time_ms() <
                           bindings::LogicNoteView(rhs, b).end_time_ms();
                });
                bool saw_cam = false;
                bool saw_lane = false;
                float target_cam_factor = 1.0f;
                int32_t target_cam_enable = 0;
                float target_lane_alpha = 0.0f;
                int32_t target_lane_enable = 0;
                for (void* ev : sc_events) {
                    const bindings::LogicSceneControlView scv(ev, b);
                    const int32_t sc_type = scv.control_type();
                    if (sc_type != 5 && sc_type != 6) continue;
                    const int32_t fire_ms = scv.end_time_ms();
                    if (fire_ms > start_ms) continue;
                    const float dur = scv.param1() > 0.0f ? scv.param1() : 1.0f;
                    const int32_t enable = (scv.param2() != 0) ? 1 : 0;
                    const float frac = std::clamp(
                        static_cast<float>(start_ms - scv.start_time_ms()) / dur, 0.0f, 1.0f);
                    if (sc_type == 5) {
                        saw_cam = true;
                        target_cam_enable = enable;
                        target_cam_factor = enable ? (1.0f + 0.5f * frac) : (1.5f - 0.5f * frac);
                    } else {
                        saw_lane = true;
                        target_lane_enable = enable;
                        target_lane_alpha = enable ? frac : (1.0f - frac);
                    }
                    // Suppress intermediate enwiden transitions during lead-in so camera stays frozen at start_ms pose.
                    scv.set_judged_flag(1);
                }
                if (saw_cam) {
                    gm.set_enwiden_cam_start_ms(seek_target);
                    gm.set_enwiden_cam_enable(target_cam_enable);
                    gm.set_enwiden_cam_dur_ms(1.0f);
                    gm.set_enwiden_cam_factor(target_cam_factor);
                    gm.set_enwiden_cam_prev_factor(target_cam_factor > 1.25f ? (target_cam_factor - 0.001f)
                                                                             : (target_cam_factor + 0.001f));
                }
                if (saw_lane) {
                    gm.set_enwiden_lane_start_ms(seek_target);
                    gm.set_enwiden_lane_enable(target_lane_enable);
                    gm.set_enwiden_lane_dur_ms(1.0f);
                    gm.set_extra_lanes_alpha(target_lane_alpha);
                }
            }
        }
    }

    if (opts.pause_after) {
        (void)set_time_frozen(true, seek_target);
    }
    if (isolator_) {
        isolator_->mark_session_modified("prepare_segment");
    }
    if (logger_) {
        logger_->log(ARK_LOG_INFO, "GameplayContext",
                     "Prepared segment: A=" + std::to_string(start_ms) +
                         ", lead_start=" + std::to_string(seek_target) +
                         ", rate=" + std::to_string(rate));
    }
    return true;
}

PreviewSeekResult GameplayContext::execute_preview_transaction(const PreviewSeekRequest& req) {
    PreviewSeekResult res{};
    const auto elig = get_eligibility();
    res.scene_generation = elig.scene_generation;
    res.chart_revision = elig.chart_revision;
    res.preview_id = req.preview_id;

    if (!elig.active) {
        res.error_code = "inactive";
        res.error = "No active GameScene";
        return res;
    }
    if (!elig.offline_sandbox) {
        res.error_code = "not_offline";
        res.error = "Preview transaction requires ARK_SANDBOX_OFFLINE";
        return res;
    }
    if (!elig.preview_eligible) {
        res.error_code = elig.deny_code.empty() ? "ineligible" : elig.deny_code;
        res.error = elig.deny_reason.empty() ? "Session is not eligible for preview" : elig.deny_reason;
        return res;
    }
    if (!is_gameplay_thread()) {
        res.error_code = "wrong_thread";
        res.error = "Preview transaction must run on the gameplay thread";
        return res;
    }

    int32_t prior_settled_ms = current_time_ms();
    uint64_t effective_preview_id = req.preview_id;
    {
        std::lock_guard lock(mutex_);
        if (req.expected_scene_generation != 0 && req.expected_scene_generation != scene_generation_) {
            res.stale_rejected = true;
            res.error_code = "stale_scene_generation";
            res.error = "Preview request targets an outdated GameScene generation";
            res.settled_ms = prior_settled_ms;
            return res;
        }
        if (req.expected_chart_revision != 0 && req.expected_chart_revision != chart_revision_) {
            res.stale_rejected = true;
            res.error_code = "stale_chart_revision";
            res.error = "Preview request targets an outdated chart revision";
            res.settled_ms = prior_settled_ms;
            return res;
        }
        if (req.preview_id != 0 && req.preview_id < preview_latest_id_) {
            res.stale_rejected = true;
            res.error_code = "stale_preview_id";
            res.error = "Superseded by a newer preview request";
            res.settled_ms = preview_active_ ? preview_last_settled_ms_ : prior_settled_ms;
            res.audio_paused = true;
            res.not_saved_latched = isolator_ && isolator_->should_force_result_not_saved();
            return res;
        }
        if (!preview_active_) {
            preview_active_ = true;
            preview_return_ms_ = prior_settled_ms;
            preview_last_settled_ms_ = prior_settled_ms;
            preview_was_frozen_ = is_time_frozen();
        } else {
            prior_settled_ms = preview_last_settled_ms_;
        }
        if (effective_preview_id == 0) {
            effective_preview_id = preview_latest_id_ + 1;
        }
        preview_latest_id_ = effective_preview_id;
    }
    res.preview_id = effective_preview_id;
    if (timing_) timing_->set_previewing_notes(true);

    // Ensure GameModel stays paused and audio stays paused throughout preview.
    const auto& b = bindings_.get();
    void* scene = active_scene();
    const bindings::GameSceneView sv(scene, b);
    const auto gm = sv ? sv.game_model() : bindings::GameModelView(nullptr, b);
    const bool keep_paused = req.keep_audio_paused;
    if (keep_paused && gm) {
        gm.set_is_paused(true);
    }

    const bool seek_ok = seek_to_ms(req.target_ms, req.reset_notes, /*reset_score=*/false);
    if (!seek_ok) {
        // Atomic rollback to prior settled preview position while keeping BGM paused & timeline frozen.
        const bool rb_seek = (prior_settled_ms != current_time_ms())
            ? seek_to_ms(prior_settled_ms, /*reset_notes=*/true, /*reset_score=*/false)
            : true;
        if (keep_paused) {
            if (gm) gm.set_is_paused(true);
            (void)set_time_frozen(true, prior_settled_ms);
            if (audio_) (void)audio_->set_bgm_paused(true, 0);
        }
        res.ok = false;
        res.rolled_back = rb_seek;
        res.settled_ms = current_time_ms();
        res.audio_paused = keep_paused;
        res.not_saved_latched = isolator_ && isolator_->should_force_result_not_saved();
        res.error_code = "seek_failed";
        res.error = "Preview seek failed; rolled back to prior settled timestamp";
        return res;
    }

    if (keep_paused) {
        if (gm) gm.set_is_paused(true);
        (void)set_time_frozen(true, req.target_ms);
        if (audio_) (void)audio_->set_bgm_paused(true, 0);
    }
    if (isolator_) {
        isolator_->latch_chart_not_saved("preview_seek");
        isolator_->mark_session_modified("preview_seek");
    }

    const int32_t settled = current_time_ms();
    {
        std::lock_guard lock(mutex_);
        preview_last_settled_ms_ = settled;
    }
    res.ok = true;
    res.settled_ms = settled;
    res.audio_paused = keep_paused;
    res.not_saved_latched = isolator_ ? isolator_->should_force_result_not_saved() : true;
    return res;
}

PreviewSeekResult GameplayContext::cancel_preview(std::optional<int32_t> restore_ms) {
    PreviewSeekResult res{};
    const auto elig = get_eligibility();
    res.scene_generation = elig.scene_generation;
    res.chart_revision = elig.chart_revision;

    if (!elig.active) {
        res.error_code = "inactive";
        res.error = "No active GameScene";
        return res;
    }
    if (!elig.offline_sandbox) {
        res.error_code = "not_offline";
        res.error = "Preview cancel requires ARK_SANDBOX_OFFLINE";
        return res;
    }

    auto target_restore = restore_ms;
    bool was_frozen = false;
    bool previewing = false;
    {
        std::lock_guard lock(mutex_);
        previewing = preview_active_;
        if (previewing && !target_restore) target_restore = preview_return_ms_;
        was_frozen = preview_was_frozen_;
        res.preview_id = preview_latest_id_;
        preview_active_ = false;
        preview_latest_id_ = 0;
        preview_return_ms_ = 0;
        preview_last_settled_ms_ = 0;
        preview_was_frozen_ = false;
    }
    if (timing_) timing_->set_previewing_notes(false);

    if (!target_restore) {
        res.ok = true;
        res.settled_ms = current_time_ms();
        res.audio_paused = true;
        res.not_saved_latched = isolator_ && isolator_->should_force_result_not_saved();
        return res;
    }

    const auto& b = bindings_.get();
    void* scene = active_scene();
    const bindings::GameSceneView sv(scene, b);
    const auto gm = sv ? sv.game_model() : bindings::GameModelView(nullptr, b);
    const bool keep_paused = sv && sv.is_paused();
    if (gm) gm.set_is_paused(true);

    const bool ok = seek_to_ms_impl(*target_restore, /*reset_notes=*/true, /*reset_score=*/false,
                                   /*replay_seek=*/false, nullptr, {}, /*restore_scene_controls=*/!previewing);
    if (gm) gm.set_is_paused(true);
    if (was_frozen) {
        (void)set_time_frozen(true, *target_restore);
    } else if (is_time_frozen()) {
        (void)set_time_frozen(false);
        if (gm) gm.set_is_paused(true);
    }
    if (!was_frozen && gm) gm.set_is_paused(keep_paused);
    const auto timeline = gm.timeline();
    const bool pause_audio = was_frozen || keep_paused || (timeline && !timeline.audio_started());
    if (audio_) (void)audio_->set_bgm_paused(pause_audio, 0);

    // Irreversible NOT SAVED remains latched even after cancelling preview!
    res.ok = ok;
    res.settled_ms = current_time_ms();
    res.audio_paused = pause_audio;
    res.not_saved_latched = isolator_ && isolator_->should_force_result_not_saved();
    if (!ok) {
        res.error_code = "restore_failed";
        res.error = "Failed to restore preview anchor timestamp";
    }
    return res;
}

bool GameplayContext::set_time_frozen(bool frozen, int32_t frozen_ms) {
    if (frozen && isolator_ && isolator_->is_playfield_controlled()) return false;
    if (sandbox_mode_.load(std::memory_order_acquire) != ARK_SANDBOX_OFFLINE) {
        if (logger_) logger_->log(ARK_LOG_WARN, "GameplayContext", "Blocked set_time_frozen(): requires ARK_SANDBOX_OFFLINE");
        return false;
    }

    const auto& b = bindings_.get();
    void* scene = active_scene();
    const bindings::GameSceneView sv(scene, b);
    if (!sv || !telemetry_ || is_blank_sandbox_mode() || sv.is_finished()) return false;
    const auto gm = sv.game_model();
    if (!gm || !gm.timeline()) return false;
    const bool was_frozen = is_time_frozen();
    const bool was_paused = sv.is_paused();
    if (frozen && !was_paused) {
        // PauseLayer::pause(force=false) (0x1314f3c) refuses re-pausing while a prior unpause
        // fade-out still leaves m_pauseOverlay->getParent() non-null; retry with force=true.
        if (!telemetry_->request_pause_for_scene(scene, true, false) &&
            !telemetry_->request_pause_for_scene(scene, true, true)) return false;
    }
    if (frozen_ms != -1 && current_time_ms() != frozen_ms && !seek_to_ms(frozen_ms, false, false)) {
        if (frozen && !was_paused) telemetry_->request_pause_for_scene(scene, false, false);
        return false;
    }
    if (!frozen && was_frozen && resume_after_freeze_ && was_paused) {
        if (!telemetry_->request_pause_for_scene(scene, false, false)) return false;
    }
    if (!frozen) {
        resume_after_freeze_ = false;
    } else if (!was_frozen || !was_paused) {
        resume_after_freeze_ = !was_paused;
    }
    time_frozen_.store(frozen, std::memory_order_release);
    if (frozen && !was_frozen && isolator_) {
        isolator_->mark_session_modified("time_freeze");
    }
    return true;
}

bool GameplayContext::set_finish_suppressed(bool suppressed) {
    if (suppressed && isolator_ && isolator_->is_playfield_controlled()) return false;
    if (sandbox_mode_.load(std::memory_order_acquire) != ARK_SANDBOX_OFFLINE) {
        if (logger_) logger_->log(ARK_LOG_WARN, "GameplayContext", "Blocked set_finish_suppressed(): requires ARK_SANDBOX_OFFLINE");
        return false;
    }
    if (!telemetry_ || (!suppressed && is_blank_sandbox_mode()) ||
        !telemetry_->set_finish_suppressed(active_scene(), suppressed)) return false;
    if (suppressed && isolator_) {
        isolator_->mark_session_modified("finish_suppressed");
    }
    return true;
}

bool GameplayContext::is_finish_suppressed() const noexcept {
    return telemetry_ && telemetry_->is_finish_suppressed(active_scene());
}

void GameplayContext::install_blank_sandbox_exit_ui(void* scene) {
    if (!scene || !cocos_) return;
    const auto& b = bindings_.get();
    remove_blank_sandbox_exit_ui(scene, true);

    const auto ui_layer = bindings::GameSceneView(scene, b).ui_layer();
    if (!ui_layer) return;

    // Hide & disable the native top-right pause button when UILayer vtable matches.
    uintptr_t ui_vt = 0;
    {
        std::lock_guard lock(mutex_);
        ui_vt = ui_layer_vt_;
    }
    if (ui_vt != 0 &&
        reinterpret_cast<uintptr_t>(core::ShadowVTableManager::canonical_vtable(ui_layer.raw())) == ui_vt) {
        if (const auto pause_btn = ui_layer.pause_button(); pause_btn && native_pause_layout_) {
            pause_btn.set_visible(false);
            pause_btn.set_enabled(false);
            blank_hidden_pause_btn_ = pause_btn.raw();
        }
    }

    const ArkNodeHandle ui_h = ui_layer_handle();
    if (ui_h == kInvalidNodeHandle || !cocos_->is_valid(ui_h)) {
        remove_blank_sandbox_exit_ui(scene, true);
        return;
    }

    const VisibleRect vr = cocos_->get_visible_rect();
    const float btn_w = 112.0f;
    const float btn_h = 44.0f;
    const float bx = vr.origin_x + vr.width - btn_w * 0.5f - 18.0f;
    const float by = vr.origin_y + vr.height - btn_h * 0.5f - 18.0f;

    ArkNodeHandle btn = cocos_->create_native_button(
        "ark:blank_sandbox",
        ui_h,
        "img/1080/ark_mod_manager/btn_danger_solid.png",
        "img/1080/ark_mod_manager/btn_danger_solid_pressed.png",
        120,
        [this]() { (void)exit_sandbox(); });
    if (btn == kInvalidNodeHandle) {
        // Fallback to guaranteed stock pause button texture when built-in manager assets are absent
        btn = cocos_->create_native_button(
            "ark:blank_sandbox",
            ui_h,
            "layouts/1080/pause/button.png",
            "layouts/1080/pause/button.png",
            120,
            [this]() { (void)exit_sandbox(); });
    }
    if (btn == kInvalidNodeHandle) {
        // Never leave the native pause button hidden if no replacement exit control was created
        remove_blank_sandbox_exit_ui(scene, true);
        return;
    }

    cocos_->set_anchor(btn, 0.5f, 0.5f);
    cocos_->size_sprite(btn, btn_w, btn_h);
    cocos_->set_position(btn, bx, by);
    cocos_->set_cascade_opacity(btn, true);
    blank_exit_btn_ = btn;

    ArkNodeHandle lbl = cocos_->create_label("ark:blank_sandbox", ui_h, "退出", 0.62f, 121);
    if (lbl != kInvalidNodeHandle) {
        cocos_->set_anchor(lbl, 0.5f, 0.5f);
        cocos_->set_position(lbl, bx, by);
        cocos_->set_color(lbl, Color3u8{250, 248, 255});
        blank_exit_lbl_ = lbl;
    }

    // Register with TouchRouterService so the sandbox Exit button ALWAYS wins over any
    // non-modal full-screen drag_rect (e.g. HUD calibration drag) without double-firing!
    if (touch_router_) {
        const auto base_sc = cocos_->get_scale(btn).value_or(Vec2f{1.0f, 1.0f});
        blank_exit_touch_id_ = touch_router_->register_button(
            "ark:blank_sandbox",
            scene,
            btn,
            DesignRect{bx, by, btn_w, btn_h},
            false,
            [this]() {
                if (cocos_) cocos_->play_ui_sfx(bindings::AudioConstants::kDefaultClickSfxId);
                (void)exit_sandbox();
            },
            [this, btn, lbl, base_sc](bool pressed) {
                if (!cocos_) return;
                const float k = pressed ? 0.94f : 1.0f;
                if (cocos_->is_valid(btn)) cocos_->set_scale(btn, base_sc.x * k, base_sc.y * k);
                if (lbl != kInvalidNodeHandle && cocos_->is_valid(lbl)) cocos_->set_scale(lbl, 0.62f * k, 0.62f * k);
            });
    }
}

void GameplayContext::remove_blank_sandbox_exit_ui(void* /*scene*/, bool restore_native_pause) {
    if (touch_router_ && blank_exit_touch_id_ != 0) {
        touch_router_->unregister_button(blank_exit_touch_id_);
        blank_exit_touch_id_ = 0;
    }
    if (cocos_) {
        if (blank_exit_lbl_ != kInvalidNodeHandle && cocos_->is_valid(blank_exit_lbl_)) {
            cocos_->remove_node(blank_exit_lbl_);
        }
        if (blank_exit_btn_ != kInvalidNodeHandle && cocos_->is_valid(blank_exit_btn_)) {
            cocos_->remove_node(blank_exit_btn_);
        }
    }
    blank_exit_lbl_ = kInvalidNodeHandle;
    blank_exit_btn_ = kInvalidNodeHandle;

    if (native_pause_layout_ && restore_native_pause && blank_hidden_pause_btn_) {
        const bindings::CocosWidgetView btn(blank_hidden_pause_btn_, bindings_.get());
        btn.set_visible(true);
        btn.set_enabled(true);
    }
    blank_hidden_pause_btn_ = nullptr;
}

bool GameplayContext::exit_sandbox() {
    void* scene = nullptr;
    void* origin = nullptr;
    decltype(native_director_get_) director_get = nullptr;
    decltype(native_ref_release_) ref_release = nullptr;
    {
        std::lock_guard lock(mutex_);
        scene = active_scene_;
        if (pushed_blank_sandbox_ && scene == pushed_blank_sandbox_->game_scene) {
            origin = pushed_blank_sandbox_->origin_scene;
            director_get = native_director_get_;
            ref_release = native_ref_release_;
        }
    }
    if (!scene || !is_blank_sandbox_mode()) return false;
    if (director_get && ref_release) {
        if (void* director = director_get()) {
            const bindings::DirectorView dir(director, bindings_.get());
            // Loading may enter GameScene before it owns the Director stack top.
            if (dir.running_scene() != scene || dir.next_scene()) return false;
            void** begin = dir.scenes_stack_begin();
            void** end = dir.scenes_stack_end();
            if (begin && end && end - begin >= 2 && end[-1] == scene && end[-2] == origin) {
                dir.set_scenes_stack_end(end - 1);
                dir.set_send_cleanup_to_scene(1);
                dir.set_next_scene(end[-2]);
                if (audio_) {
                    // Pause & mute all BGM slots and lift blank-sandbox suppression cleanly so no
                    // carrier track (sayonarahatsukoi) or stale preview leaks after exiting sandbox.
                    audio_->set_native_bgm_suppressed(false);
                    (void)audio_->stop_all_bgm();
                    audio_->clear_gameplay_hit_sfx_history();
                    audio_->forget_song();
                }
                ref_release(scene);
                return true;
            }
        }
    }
    return bindings::GameSceneView(scene, bindings_.get()).try_quit_requested_vcall(false);
}

bool GameplayContext::set_blank_sandbox_mode(bool enabled) {
    if (sandbox_mode_.load(std::memory_order_acquire) != ARK_SANDBOX_OFFLINE) {
        if (logger_) logger_->log(ARK_LOG_WARN, "GameplayContext", "Blocked set_blank_sandbox_mode(): requires ARK_SANDBOX_OFFLINE");
        return false;
    }
    const auto& b = bindings_.get();
    void* scene = active_scene();
    if (!scene || !telemetry_) return false;
    if (enabled == is_blank_sandbox_mode()) return true;
    const auto gm = bindings::GameSceneView(scene, b).game_model();
    const auto timeline = gm ? gm.timeline() : bindings::GameTimelineView(nullptr, b);
    if (!gm || !timeline) return false;
    auto notes = collect_chart_notes(gm.raw());
    if (!notes) {
        if (logger_) logger_->log(ARK_LOG_WARN, "GameplayContext", "Blank sandbox received invalid chart note ranges");
        return false;
    }

    decltype(native_game_model_set_paused_) gm_set_paused = nullptr;
    {
        std::lock_guard lock(mutex_);
        gm_set_paused = native_game_model_set_paused_;
    }

    auto set_silent_timeline_freeze = [&](bool freeze) {
        if (gm_set_paused) {
            gm_set_paused(gm.raw(), freeze ? 1 : 0);
        } else {
            gm.set_is_paused(freeze);
            timeline.set_clock_frozen(freeze ? 1 : 0);
        }
    };

    if (enabled) {
        std::vector<void*> visible_notes;
        for (void* note : *notes) {
            if (tap_vt_ != 0 && classify_logic_note(note) == NoteKind::Unknown) continue;
            if (const auto render_note = bindings::LogicNoteView(note, b).render_note();
                render_note && render_note.visible()) {
                visible_notes.push_back(render_note.raw());
            }
        }
        blank_was_frozen_ = is_time_frozen();
        blank_was_suppressed_ = is_finish_suppressed();
        if (!telemetry_->set_finish_suppressed(scene, true)) {
            if (logger_) logger_->log(ARK_LOG_WARN, "GameplayContext", "Blank sandbox needs the GameScene finish hook");
            return false;
        }

        // Freeze GameModel + GameTimeline silently (NO GameScene::setPaused -> NO PauseOverlay!)
        // and suppress all native BGM playback so the carrier track (e.g. sayonarahatsukoi) stays silent.
        if (audio_) {
            audio_->set_native_bgm_suppressed(true);
            (void)audio_->stop_all_bgm();
        }
        set_silent_timeline_freeze(true);
        time_frozen_.store(true, std::memory_order_release);

        blank_hidden_render_notes_ = std::move(visible_notes);
        for (void* render_note : blank_hidden_render_notes_) {
            bindings::CocosNodeView(render_note, b).set_visible_field(false);
        }
        blank_sandbox_.store(true, std::memory_order_release);
        install_blank_sandbox_exit_ui(scene);
        notify_blank_sandbox_state(true);
        if (isolator_) isolator_->mark_session_modified("blank_sandbox");
    } else {
        remove_blank_sandbox_exit_ui(scene, true);
        std::sort(blank_hidden_render_notes_.begin(), blank_hidden_render_notes_.end(), std::less<void*>{});
        blank_sandbox_.store(false, std::memory_order_release);
        if (audio_) {
            audio_->set_native_bgm_suppressed(false);
            (void)audio_->stop_all_bgm();
        }
        notify_blank_sandbox_state(false);
        if (!blank_was_frozen_) {
            set_silent_timeline_freeze(false);
            time_frozen_.store(false, std::memory_order_release);
        }
        for (void* note : *notes) {
            if (tap_vt_ != 0 && classify_logic_note(note) == NoteKind::Unknown) continue;
            const auto render_note = bindings::LogicNoteView(note, b).render_note();
            if (std::binary_search(blank_hidden_render_notes_.begin(), blank_hidden_render_notes_.end(),
                                   render_note.raw(), std::less<void*>{})) {
                render_note.set_visible_field(true);
            }
        }
        blank_hidden_render_notes_.clear();
        telemetry_->set_finish_suppressed(scene, blank_was_suppressed_);
    }
    return true;
}

bool GameplayContext::launch_native_game_scene(void* song_ptr,
                                               int32_t difficulty,
                                               std::string* out_error,
                                               bool blank) {
    if (!song_ptr) {
        if (out_error) *out_error = "Carrier Song* could not be resolved";
        return false;
    }
    decltype(native_op_new_) op_new = nullptr;
    decltype(native_gs_ctor_) gs_ctor = nullptr;
    decltype(native_loading_create_) loading_create = nullptr;
    decltype(native_director_get_) director_get = nullptr;
    decltype(native_director_replace_) director_replace = nullptr;
    decltype(native_director_push_) director_push = nullptr;
    decltype(native_ref_release_) ref_release = nullptr;
    {
        std::lock_guard lock(mutex_);
        op_new = native_op_new_;
        gs_ctor = native_gs_ctor_;
        loading_create = native_loading_create_;
        director_get = native_director_get_;
        director_replace = native_director_replace_;
        director_push = native_director_push_;
        ref_release = native_ref_release_;
    }
    if (!op_new || !gs_ctor || !loading_create || !director_get || !director_replace) {
        if (out_error) *out_error = "Standalone GameScene native launcher signatures unavailable on this host";
        return false;
    }
    void* director = director_get();
    if (!director) {
        if (out_error) *out_error = "cocos2d::Director instance is null";
        return false;
    }
    void* origin = nullptr;
    if (blank) {
        const bindings::DirectorView dir(director, bindings_.get());
        void** begin = dir.scenes_stack_begin();
        void** end = dir.scenes_stack_end();
        origin = dir.running_scene();
        if (!director_push || !ref_release || !begin || !end || end <= begin ||
            !origin || end[-1] != origin || dir.next_scene()) {
            if (out_error) *out_error = "Cannot preserve the current scene for the blank sandbox";
            return false;
        }
    }
    void* gs_mem = op_new(bindings_.get().gameplay.game_scene_size_bytes);
    if (!gs_mem) {
        if (out_error) *out_error = "Failed to allocate native GameScene";
        return false;
    }
    const int32_t clamped_diff = std::clamp(difficulty, 0, 4);
    gs_ctor(gs_mem, song_ptr, clamped_diff, 0, 0, 0, 0, nullptr, 1, 0, nullptr,
            0, /*seal_skill=*/blank, 100);
    void* transition_scene = loading_create(gs_mem, 0);
    if (!transition_scene) {
        // GameScene's constructor already queued the object in the autorelease pool.
        if (out_error) *out_error = "GameLoadingScene::create returned null";
        return false;
    }
    if (blank) {
        if (audio_) {
            // Silence any active preview BGM and block carrier song (sayonarahatsukoi) before GameLoadingScene enters.
            audio_->release_all_bgm_control();
            audio_->set_native_bgm_suppressed(true);
            (void)audio_->stop_all_bgm();
        }
        {
            std::lock_guard lock(mutex_);
            pushed_blank_sandbox_ = PushedBlankSandbox{gs_mem, transition_scene, origin};
        }
        director_push(director, transition_scene);
    } else {
        director_replace(director, transition_scene);
    }
    return true;
}

bool GameplayContext::apply_sandbox_options_on_active_scene(const SandboxLaunchOptions& opts) {
    if (!is_active()) return false;
    if (isolator_) isolator_->mark_session_modified("spawn_sandbox");
    if (!opts.aff_override.empty()) {
        const auto result = apply_chart_aff(opts.aff_override);
        if (!result.ok && logger_) {
            logger_->log(ARK_LOG_WARN, "GameplayContext", "Launch AFF override rejected: " + result.error);
        }
    }
    if (opts.scroll_speed && *opts.scroll_speed > 0.0f) {
        (void)set_scroll_speed(*opts.scroll_speed);
    }
    if (opts.suppress_finish && !is_blank_sandbox_mode()) {
        (void)set_finish_suppressed(true);
    }
    if (opts.frozen_ms >= 0 && !is_blank_sandbox_mode()) {
        (void)seek_to_ms(opts.frozen_ms, true, true);
    }
    if (opts.blank) {
        if (!set_blank_sandbox_mode(true)) return false;
    }
    if (opts.side >= 0 && opts.side <= 2) {
        (void)set_side(opts.side, opts.track_texture, opts.background_texture);
    } else if (!opts.background_texture.empty()) {
        (void)set_background_texture(opts.background_texture);
    }
    if (!opts.title.empty() || !opts.artist.empty() || !opts.difficulty_text.empty() || !opts.jacket_path.empty()) {
        (void)set_song_metadata(opts.title, opts.artist, opts.difficulty_text, opts.jacket_path);
    }
    return true;
}

bool GameplayContext::queue_pending_launch_options(SandboxLaunchOptions opts, std::string* out_error) {
    if (sandbox_mode_.load(std::memory_order_acquire) != ARK_SANDBOX_OFFLINE) {
        if (out_error) *out_error = "Offline launch overrides (aff_override/scroll_speed/side/meta) require ARK_SANDBOX_OFFLINE";
        return false;
    }
    if (isolator_) isolator_->mark_session_modified("play_launch_override");
    {
        std::lock_guard lock(mutex_);
        pending_sandbox_ = std::move(opts);
    }
    (void)tick_pending_sandbox();
    return true;
}

bool GameplayContext::spawn_sandbox(SandboxLaunchOptions opts, std::string* out_error) {
    if (sandbox_mode_.load(std::memory_order_acquire) != ARK_SANDBOX_OFFLINE) {
        if (out_error) *out_error = "spawn_sandbox requires ARK_SANDBOX_OFFLINE";
        if (logger_) logger_->log(ARK_LOG_WARN, "GameplayContext", "Blocked spawn_sandbox(): requires ARK_SANDBOX_OFFLINE");
        return false;
    }
    if (opts.song_id.empty()) opts.song_id = "sayonarahatsukoi";
    opts.difficulty = std::clamp(opts.difficulty, 0, 4);

    if (is_active()) {
        const bool ok = apply_sandbox_options_on_active_scene(opts);
        if (!ok && out_error) *out_error = "Failed to enter blank sandbox mode on active GameScene";
        return ok;
    }

    SandboxLauncherFn launcher;
    {
        std::lock_guard lock(mutex_);
        if (pushed_blank_sandbox_) {
            if (out_error) *out_error = "A blank sandbox is already loading";
            return false;
        }
        pending_sandbox_ = opts;
        launcher = sandbox_launcher_;
    }
    if (!launcher) {
        std::lock_guard lock(mutex_);
        pending_sandbox_.reset();
        if (out_error) *out_error = "No standalone GameScene launcher is bound";
        return false;
    }

    if (isolator_) isolator_->mark_session_modified("spawn_sandbox");
    if (!launcher(opts.song_id, opts.difficulty, opts.blank, out_error)) {
        std::lock_guard lock(mutex_);
        pending_sandbox_.reset();
        return false;
    }
    // If launcher synchronously attached the scene (e.g. in host tests), apply immediately if layers exist.
    (void)tick_pending_sandbox();
    return true;
}

bool GameplayContext::tick_pending_sandbox() {
    std::optional<SandboxLaunchOptions> opts;
    std::optional<PushedBlankSandbox> launch;
    decltype(native_director_get_) director_get = nullptr;
    void* scene = nullptr;
    {
        std::lock_guard lock(mutex_);
        scene = active_scene_;
        opts = pending_sandbox_;
        if (!scene && pushed_blank_sandbox_) {
            launch = pushed_blank_sandbox_;
            director_get = native_director_get_;
        }
    }
    if (!scene) {
        if (launch && director_get) {
            const bindings::DirectorView dir(director_get(), bindings_.get());
            const auto is_launch_scene = [&](void* candidate) {
                return candidate == launch->loading_scene || candidate == launch->game_scene;
            };
            if (!is_launch_scene(dir.running_scene()) && !is_launch_scene(dir.next_scene())) {
                std::lock_guard lock(mutex_);
                if (pushed_blank_sandbox_ && pushed_blank_sandbox_->game_scene == launch->game_scene) {
                    pushed_blank_sandbox_.reset();
                    pending_sandbox_.reset();
                }
            }
        }
        return false;
    }
    if (!opts) {
        try_auto_compile_custom_aff();
        return false;
    }
    if (sandbox_mode_.load(std::memory_order_acquire) != ARK_SANDBOX_OFFLINE) {
        std::lock_guard lock(mutex_);
        pending_sandbox_.reset();
        return false;
    }
    // Wait for the model and clock, then consume this launch once. Applying
    // the options can run callbacks that enqueue another launch.
    const auto model = bindings::GameSceneView(scene, bindings_.get()).game_model();
    if (!model || (opts->blank && !model.timeline())) return false;
    {
        std::lock_guard lock(mutex_);
        if (scene != active_scene_ || !pending_sandbox_) return false;
        opts = std::exchange(pending_sandbox_, std::nullopt);
    }
    const bool applied = apply_sandbox_options_on_active_scene(*opts);
    if (!applied && logger_) {
        logger_->log(ARK_LOG_WARN, "GameplayContext", "Sandbox launch rejected by active GameScene");
    }
    return applied;
}

bool GameplayContext::has_pending_sandbox() const {
    std::lock_guard lock(mutex_);
    return pending_sandbox_.has_value();
}

void GameplayContext::clear_pending_sandbox() {
    std::lock_guard lock(mutex_);
    pending_sandbox_.reset();
}

bool GameplayContext::set_background_texture(std::string_view texture_path) {
    if (!cocos_ || texture_path.empty()) return false;
    const auto& b = bindings_.get();
    void* scene = active_scene();
    if (!scene) return false;
    void* bg_layer = bindings::GameSceneView(scene, b).background_layer().raw();
    if (!bg_layer) return false;

    const ArkNodeHandle bg_h = cocos_->wrap_borrowed_node(bg_layer, scene);
    bool matched_native_vt = false;
    ArkNodeHandle bg_img_h = kInvalidNodeHandle;
    if (bg_image_vt_ != 0) {
        bg_img_h = cocos_->find_child_by_vtable(bg_h, bg_image_vt_, 4);
        matched_native_vt = (bg_img_h != kInvalidNodeHandle);
    }
    if (bg_img_h == kInvalidNodeHandle) {
        bg_img_h = cocos_->find_child_recursive(bg_h, "BackgroundImage", 4);
    }
    if (bg_img_h == kInvalidNodeHandle) return false;

    if (matched_native_vt) {
        void* bg_img_ptr = cocos_->raw_node_of(bg_img_h);
        if (void* bg_sprite = bindings::BackgroundImageView(bg_img_ptr, b).bg_sprite().raw()) {
            return cocos_->set_sprite_texture(cocos_->wrap_borrowed_node(bg_sprite, scene), texture_path);
        }
    }
    return cocos_->set_sprite_texture(bg_img_h, texture_path);
}

bool GameplayContext::set_side(int32_t side,
                               std::string_view custom_track_tex,
                               std::string_view custom_bg_tex) {
    if (!cocos_ || side < 0 || side > 2) return false;
    const auto& b = bindings_.get();
    void* scene = active_scene();
    if (!scene) return false;

    std::string_view track_tex = custom_track_tex;
    if (track_tex.empty()) {
        if (side == 1)      track_tex = "img/track_dark.png";
        else if (side == 2) track_tex = "img/track_colorless.png";
        else                track_tex = "img/track.png";
    }
    bool track_ok = false;
    if (void* track_layer = bindings::GameSceneView(scene, b).track_layer().raw()) {
        const ArkNodeHandle tl_h = cocos_->wrap_borrowed_node(track_layer, scene);
        bool matched_native_vt = false;
        ArkNodeHandle tb_h = kInvalidNodeHandle;
        if (track_base_vt_ != 0) {
            tb_h = cocos_->find_child_by_vtable(tl_h, track_base_vt_, 4);
            matched_native_vt = (tb_h != kInvalidNodeHandle);
        }
        if (tb_h == kInvalidNodeHandle) {
            tb_h = cocos_->find_child_recursive(tl_h, "TrackBase", 4);
        }
        if (tb_h != kInvalidNodeHandle) {
            if (matched_native_vt) {
                void* tb_ptr = cocos_->raw_node_of(tb_h);
                if (void* track_sprite = bindings::TrackBaseView(tb_ptr, b).track_sprite().raw()) {
                    track_ok = cocos_->set_sprite_texture(cocos_->wrap_borrowed_node(track_sprite, scene), track_tex);
                }
            } else {
                track_ok = cocos_->set_sprite_texture(tb_h, track_tex);
            }
        }
    }

    return track_ok && (custom_bg_tex.empty() || set_background_texture(custom_bg_tex));
}

bool GameplayContext::set_song_metadata(std::string_view title,
                                        std::string_view artist,
                                        std::string_view difficulty_text,
                                        std::string_view jacket_path) {
    if (!cocos_) return false;
    const ArkNodeHandle ui = ui_layer_handle();
    if (ui == kInvalidNodeHandle) return false;

    bool any_ok = false;
    if (!title.empty()) any_ok |= set_hud_text(HudText::Title, title);
    if (!artist.empty()) any_ok |= set_hud_text(HudText::Artist, artist);
    if (!difficulty_text.empty()) any_ok |= set_hud_text(HudText::Difficulty, difficulty_text);
    if (!jacket_path.empty()) any_ok |= set_hud_jacket(jacket_path);
    return any_ok;
}

ArkNodeHandle GameplayContext::hud_text_handle(HudText field) const {
    const auto ui = ui_layer_handle();
    if (ui == kInvalidNodeHandle) return kInvalidNodeHandle;
    switch (field) {
        case HudText::Title:      return cocos_->find_child_recursive(ui, "titleLabel-fullnolocalize", 6);
        case HudText::Artist:     return cocos_->find_child_recursive(ui, "artistLabel-fullnolocalize", 6);
        case HudText::Difficulty: return cocos_->find_child_recursive(ui, "difficultyLabel-fullnolocalize", 6);
    }
    return kInvalidNodeHandle;
}

std::optional<std::string> GameplayContext::get_hud_text(HudText field) const {
    const auto text = hud_text_handle(field);
    return text != kInvalidNodeHandle ? cocos_->get_text(text) : std::nullopt;
}

bool GameplayContext::set_hud_text(HudText field, std::string_view value) {
    const auto text = hud_text_handle(field);
    return text != kInvalidNodeHandle && cocos_->set_text(text, value);
}

bool GameplayContext::set_hud_jacket(std::string_view path) {
    const auto ui = ui_layer_handle();
    if (ui == kInvalidNodeHandle || path.empty()) return false;
    const auto jacket = cocos_->find_child_recursive(ui, "jacketImage", 6);
    if (!cocos_->set_sprite_texture(jacket, path)) return false;
    std::lock_guard lock(mutex_);
    hud_jacket_override_ = path;
    return true;
}

std::string GameplayContext::hud_jacket_override() const {
    std::lock_guard lock(mutex_);
    return hud_jacket_override_;
}

} // namespace ark::runtime
