#include "gameplay_service/gameplay_context.hpp"

#include <algorithm>
#include <cmath>
#include <compare>
#include <cstring>
#include <numbers>
#include <unordered_map>
#include <limits>
#include <map>
#include <set>
#include <utility>

#include "sandbox_service/isolation_port.hpp"
#include "chart_pipeline/chart_pipeline_port.hpp"
#include "game/targets.hpp"
#include "registry_service/registry_port.hpp"

namespace ark::runtime {
namespace {

std::optional<NoteHitbox> ground_lane_hitbox(int native_lane, float widen_shift = 0.0f) {
    if (native_lane < 1 || native_lane > 6) return std::nullopt;
    using GC = bindings::GameplayConstants;
    const float left = static_cast<float>(native_lane - 4) * GC::kWorldLaneWidth;
    const float pad = (std::isfinite(widen_shift) && widen_shift > 0.0f) ? widen_shift : 0.0f;
    return NoteHitbox{NoteHitboxPlane::GroundXZ, left - pad, left + GC::kWorldLaneWidth + pad,
                      GC::kWorldGroundTouchZMin, GC::kWorldGroundTouchZMax, 0.0f};
}

int32_t native_ground_lane_for_x(float gx, float extra_lanes_alpha) noexcept {
    using GC = bindings::GameplayConstants;
    // Verified in 0xAE00FC..0xAE0168: outer lanes extend unbounded beyond ±425 (4K) / ±850 (6K).
    if (extra_lanes_alpha > 0.0f) {
        if (gx < -GC::kWorldTrackHalfWidth) return 1;
        if (gx >= GC::kWorldTrackHalfWidth) return 6;
    }
    const int32_t idx = static_cast<int32_t>(std::floor((gx + GC::kWorldTrackHalfWidth) / GC::kWorldLaneWidth));
    return std::clamp(idx + 2, 2, 5);
}

std::array<Vec3f, 4> hitbox_corners(const NoteHitbox& box) {
    if (box.plane == NoteHitboxPlane::GroundXZ) {
        return {{{box.min_x, box.depth, box.min_v}, {box.max_x, box.depth, box.min_v},
                 {box.max_x, box.depth, box.max_v}, {box.min_x, box.depth, box.max_v}}};
    }
    return {{{box.min_x, box.min_v, box.depth}, {box.max_x, box.min_v, box.depth},
             {box.max_x, box.max_v, box.depth}, {box.min_x, box.max_v, box.depth}}};
}

} // namespace

void GameplayContext::bind_judgement_runtime(const core::IBinaryImage& image) {
    bindings_.set_from_image(image);
    core::SignatureResolver sig(image);
    using NP = bindings::NotePipelineSignatures;
    std::lock_guard lock(mutex_);
    if (auto p = sig.verify_entry(NP::kScoreStateRegisterJudge)) {
        native_register_judge_ = reinterpret_cast<decltype(native_register_judge_)>(*p);
    }
    if (auto p = sig.verify_entry(NP::kScoreStateRegisterMiss)) {
        native_register_miss_ = reinterpret_cast<decltype(native_register_miss_)>(*p);
    }
}

bool GameplayContext::has_judgement_runtime() const noexcept {
    std::lock_guard lock(mutex_);
    return native_register_judge_ != nullptr && native_register_miss_ != nullptr;
}

bool GameplayContext::settle_native_note_judgement(void* game,
                                                   void* logic_note,
                                                   int32_t judge_type,
                                                   int32_t early_late,
                                                   int32_t hit_time_ms,
                                                   int32_t touch_id) const {
    if (!game || !logic_note) return false;
    const auto& b = bindings_.get();
    using GC = bindings::GameplayConstants;
    const bindings::LogicNoteView nv(logic_note, b);
    if (nv.judged_flag() != 0 || nv.missed_flag() != 0) {
        return false;
    }

    decltype(native_register_judge_) reg_judge = nullptr;
    decltype(native_register_miss_) reg_miss = nullptr;
    {
        std::lock_guard lock(mutex_);
        reg_judge = native_register_judge_;
        reg_miss = native_register_miss_;
    }

    const bindings::GameModelView gm(game, b);
    void* score_state = gm.score_state().raw();
    if (!score_state) return false;

    if (judge_type >= 0 && judge_type <= 2) {
        if (!reg_judge) return false;
        const int32_t score_el = (judge_type == GC::kJudgeMaxPure) ? GC::kEarlyLateNone : early_late;
        reg_judge(score_state, logic_note, judge_type, score_el, hit_time_ms, touch_id);
        gm.notify_note_judged(logic_note, judge_type, early_late);
        return true;
    }

    if (judge_type == GC::kJudgeLost) {
        if (!reg_miss) return false;
        reg_miss(score_state, logic_note, hit_time_ms);
        gm.notify_note_missed(logic_note);
        return true;
    }
    return false;
}

bool GameplayContext::match_custom_note_input(const CustomNoteMetadata& meta,
                                              const WorldRay* ray,
                                              const std::optional<ArkTrackLaneHit>& lane_hit,
                                              Vec3f& out_world_hit,
                                              uint64_t& out_lane_handle) const {
    out_lane_handle = 0;
    // 1. Registered tilted 3D TrackLane binding (> bridge)
    if (!meta.track_lane_id.empty()) {
        if (!lane_hit || lane_hit->lane == 0) return false;
        bool lane_matched = false;
        {
            std::lock_guard lock(mutex_);
            for (const auto& lane : track_lanes_) {
                if (lane.handle != lane_hit->lane) continue;
                const bool exact = (lane.qualified_id == meta.track_lane_id);
                const bool owned_local =
                    !meta.owner_mod_id.empty() &&
                    lane.qualified_id == (meta.owner_mod_id + ":" + meta.track_lane_id);
                if (exact || owned_local) {
                    lane_matched = true;
                    break;
                }
            }
        }
        if (!lane_matched) return false;
        if (meta.lane_min_x && lane_hit->lane_x < *meta.lane_min_x) return false;
        if (meta.lane_max_x && lane_hit->lane_x > *meta.lane_max_x) return false;
        if (meta.lane_min_z && lane_hit->lane_z < *meta.lane_min_z) return false;
        if (meta.lane_max_z && lane_hit->lane_z > *meta.lane_max_z) return false;
        out_lane_handle = lane_hit->lane;
        out_world_hit = {lane_hit->world.x, lane_hit->world.y, lane_hit->world.z};
        return true;
    }

    // 2. Ray-plane intersection against custom NoteHitbox (GroundXZ or SkyXY)
    if (!meta.hitbox || !meta.hitbox->valid() || !ray) return false;
    const NoteHitbox& box = *meta.hitbox;
    if (box.plane == NoteHitboxPlane::GroundXZ) {
        if (std::fabs(ray->direction.y) < 1e-6f) return false;
        const float t = (box.depth - ray->origin.y) / ray->direction.y;
        if (t < 0.0f) return false;
        const float hx = ray->origin.x + t * ray->direction.x;
        const float hz = ray->origin.z + t * ray->direction.z;
        if (!box.contains(hx, hz)) return false;
        out_world_hit = {hx, box.depth, hz};
        return true;
    }
    if (std::fabs(ray->direction.z) < 1e-6f) return false;
    const float t = (box.depth - ray->origin.z) / ray->direction.z;
    if (t < 0.0f) return false;
    const float hx = ray->origin.x + t * ray->direction.x;
    const float hy = ray->origin.y + t * ray->direction.y;
    if (!box.contains(hx, hy)) return false;
    out_world_hit = {hx, hy, box.depth};
    return true;
}

std::optional<int32_t> GameplayContext::find_earliest_stock_candidate_ms(
    void* game, void* camera, const WorldRay& ray, int32_t cur_ms) const {
    if (!game) return std::nullopt;
    const auto& b = bindings_.get();
    using GC = bindings::GameplayConstants;
    const bindings::GameModelView gm(game, b);

    auto* vec_begin = gm.notes_begin();
    auto* vec_end = gm.notes_end();
    if (!vec_begin || !vec_end || vec_end < vec_begin) return std::nullopt;
    const size_t total = static_cast<size_t>(vec_end - vec_begin);
    if (total == 0 || total > 65536) return std::nullopt;

    float cam_scale = 1.0f;
    float cam_z = 0.0f;
    if (camera) {
        cam_z = bindings::CocosNodeView(camera, b).position_z_field();
        const float visible_h = cocos_ ? cocos_->get_visible_rect().height : 720.0f;
        const float z_reference = 900.0f - std::clamp(visible_h - 720.0f, 0.0f, 240.0f) * (100.0f / 240.0f);
        if (cam_z < 0.0f) cam_scale = 2.0f;
        else if (cam_z > z_reference) cam_scale = cam_z / z_reference;
    }
    const auto logic_chart = gm.logic_chart();
    const bool extended_rules = logic_chart && logic_chart.sky_input_flip() != 0;
    const bool flipped_sky_plane = extended_rules && cam_z < 0.0f;
    const bool expanded_ground_z = extended_rules && (cam_z < 0.0f || cam_z > 900.0f);
    const float extra_lanes_alpha = gm.extra_lanes_alpha();
    const float enwiden_cam = gm.enwiden_cam_factor();
    const float widen_shift = (std::isfinite(enwiden_cam) && enwiden_cam > 1.0f)
                                  ? (enwiden_cam - 1.0f) * GC::kWorldLaneWidth * 0.5f
                                  : 0.0f;

    // Intersect ray with ground plane y=0 and sky plane z=0
    bool has_ground = false;
    float gx = 0.0f, gz = 0.0f;
    if (std::fabs(ray.direction.y) >= 1e-6f) {
        const float t = (0.0f - ray.origin.y) / ray.direction.y;
        if (t >= 0.0f) {
            gx = ray.origin.x + t * ray.direction.x;
            gz = ray.origin.z + t * ray.direction.z;
            has_ground = expanded_ground_z
                             ? (gz > -1000.0f)
                             : (gz > GC::kWorldGroundTouchZMin && gz < GC::kWorldGroundTouchZMax);
        }
    }
    bool has_sky = false;
    float sx = 0.0f, sy = 0.0f;
    if (flipped_sky_plane) {
        has_sky = has_ground;
        sx = gx;
        sy = gz;
    } else if (std::fabs(ray.direction.z) >= 1e-6f) {
        const float t = (0.0f - ray.origin.z) / ray.direction.z;
        if (t >= 0.0f) {
            sx = ray.origin.x + t * ray.direction.x;
            sy = ray.origin.y + t * ray.direction.y;
            has_sky = true;
        }
    }

    int32_t ground_lane_a = 0;
    int32_t ground_lane_b = 0;
    if (has_ground) {
        if (widen_shift > 0.0f) {
            ground_lane_a = native_ground_lane_for_x(gx - widen_shift, extra_lanes_alpha);
            ground_lane_b = native_ground_lane_for_x(gx + widen_shift, extra_lanes_alpha);
        } else {
            ground_lane_a = native_ground_lane_for_x(gx, extra_lanes_alpha);
            ground_lane_b = ground_lane_a;
        }
    }
    const auto matches_ground_lane = [&](int32_t lane) noexcept {
        return lane != 0 && (lane == ground_lane_a || lane == ground_lane_b);
    };

    const auto sky_offset = [](const bindings::NotePositionView& pos) {
        return pos ? std::trunc(850.0f * pos.sky_touch() - 425.0f) : 0.0f;
    };

    std::optional<int32_t> earliest;
    auto consider = [&](int32_t t_ms) {
        if (!earliest || t_ms < *earliest) earliest = t_ms;
    };

    for (size_t i = 0; i < total; ++i) {
        const void* note = vec_begin[i];
        const bindings::LogicNoteView nv(note, b);
        if (!nv || nv.active_flag() == 0) continue;
        if (note_pipeline_ && note_pipeline_->find_logic_note(note).has_value()) continue;
        const NoteKind kind = classify_logic_note(note);
        if (kind == NoteKind::Tap) {
            if (ground_lane_a == 0) continue;
            if (nv.judged_flag() != 0 || nv.missed_flag() != 0) continue;
            const auto sp = nv.start_pos();
            if (!sp || !matches_ground_lane(sp.touch_lane())) continue;
            const int32_t start_ms = nv.start_time_ms();
            if (std::abs(cur_ms - start_ms) <= 120) consider(start_ms);
        } else if (kind == NoteKind::Hold) {
            if (ground_lane_a == 0) continue;
            const auto sp = nv.start_pos();
            if (!sp || !matches_ground_lane(sp.touch_lane())) continue;
            const int32_t start_ms = nv.start_time_ms();
            const int32_t end_ms = nv.end_time_ms();
            if (cur_ms + 100 > start_ms && cur_ms < end_ms) consider(start_ms);
        } else if (kind == NoteKind::Arc && has_sky) {
            const bindings::LogicArcNoteView av(note, b);
            auto* at_begin = av.arctaps_begin();
            auto* at_end = av.arctaps_end();
            if (!at_begin || !at_end || at_end < at_begin) continue;
            const size_t at_count = static_cast<size_t>(at_end - at_begin);
            if (at_count > 1024) continue;
            const float x_off = sky_offset(av.start_pos());
            for (size_t k = 0; k < at_count; ++k) {
                const void* at = at_begin[k];
                const bindings::LogicArcTapNoteView atv(at, b);
                if (!atv) continue;
                if (note_pipeline_ && note_pipeline_->find_logic_note(at).has_value()) continue;
                if (atv.judged_flag() != 0 || atv.missed_flag() != 0) continue;
                const int32_t start_ms = atv.start_time_ms();
                if (std::abs(cur_ms - start_ms) > 120) continue;
                const auto wp = atv.world_pos();
                float ax = wp.x + x_off;
                const float ay = wp.y;
                float hw = GC::kWorldArcTapHalfWidth * cam_scale;
                if (chart_pipeline_) {
                    if (auto authored_w = chart_pipeline_->authored_arctap_width(at)) {
                        hw = IGameplayInputDelegate::authored_arctap_half_width(*authored_w, cam_scale);
                    }
                }
                if (input_delegate_) {
                    if (auto span = input_delegate_->arctap_span_for(at)) {
                        ax = span->first;
                        hw = std::max(hw, span->second);
                    }
                }
                bool hit = false;
                if (flipped_sky_plane) {
                    hit = (sx >= ax - hw && sx < ax + hw);
                } else {
                    hit = (sx >= ax - hw && sx < ax + hw &&
                           sy > ay - GC::kWorldArcTapDownHeight * cam_scale &&
                           sy < ay + GC::kWorldArcTapUpHeight * cam_scale);
                }
                if (hit) consider(start_ms);
            }
        }
    }
    return earliest;
}

void GameplayContext::intercept_gameplay_touches(ArkTrackTouchPhase phase, int count,
                                                 const int64_t* ids,
                                                 const float* design_xs, const float* design_ys,
                                                 uint64_t* out_consumed_mask) {
    if (out_consumed_mask) *out_consumed_mask = 0;
    if (isolator_ && isolator_->is_playfield_controlled()) return;
    if (count <= 0 || !ids || !design_xs || !design_ys || !is_gameplay_thread()) return;
    const bool has_custom = note_pipeline_ && note_pipeline_->has_custom_judgement_notes();
    if (!has_custom && !input_delegate_) return;
    if (sandbox_mode() != ARK_SANDBOX_OFFLINE) return;

    const auto& b = bindings_.get();
    void* scene = active_scene();
    const bindings::GameSceneView sv(scene, b);
    if (!sv || is_blank_sandbox_mode() || sv.is_finished()) return;
    const auto gm = sv.game_model();
    if (!gm || gm.is_paused()) return;
    void* game = gm.raw();

    const int32_t cur_ms = read_state().time_ms;
    void* camera = resolve_active_camera(scene, game);

    auto* vec_begin = gm.notes_begin();
    auto* vec_end = gm.notes_end();
    const size_t total = (vec_begin && vec_end && vec_end >= vec_begin)
                             ? std::min<size_t>(static_cast<size_t>(vec_end - vec_begin), 65536u)
                             : 0u;

    for (int i = 0; i < count && i < 64; ++i) {
        const int64_t fid = ids[i];
        const float dx = design_xs[i];
        const float dy = design_ys[i];
        if (!std::isfinite(dx) || !std::isfinite(dy)) continue;

        if (phase == ARK_TRACK_TOUCH_END) {
            std::lock_guard lock(mutex_);
            active_fingers_.erase(fid);
            continue;
        }

        const auto ray = unproject_screen_ray(dx, dy);
        const auto lane_hit = pick_track_lane(dx, dy);
        {
            std::lock_guard lock(mutex_);
            active_fingers_[fid] = ActiveFingerState{dx, dy, ray, lane_hit};
        }

        if (phase == ARK_TRACK_TOUCH_BEGIN && input_delegate_) {
            input_delegate_->on_touch_begin(game, static_cast<int32_t>(fid), dx, dy);
        }

        if (!has_custom || phase != ARK_TRACK_TOUCH_BEGIN || total == 0) continue;

        // Collect earliest matching custom candidate across Tap, Hold, Arc, and nested ArcTap notes
        struct CustomCandidate {
            void* note = nullptr;
            StockNoteKind kind = StockNoteKind::Tap;
            int32_t start_ms = 0;
            Vec3f world_hit{};
            uint64_t lane_handle = 0;
            bool uses_dynamic_area = false;
        };
        std::optional<CustomCandidate> best_custom;

        auto probe_custom = [&](void* note, StockNoteKind kind) {
            const bindings::LogicNoteView nv(note, b);
            if (!nv) return;
            if (nv.active_flag() == 0) return;
            const auto meta = note_pipeline_->find_logic_note(note);
            if (!meta) return;
            if (kind == StockNoteKind::Tap || kind == StockNoteKind::ArcTap) {
                if (nv.judged_flag() != 0 || nv.missed_flag() != 0) return;
            }
            Vec3f world_hit{};
            uint64_t lane_handle = 0;
            const bool is_dynamic = input_delegate_ && input_delegate_->has_dynamic_area(note);
            if (is_dynamic) {
                ArkDynamicAreaBounds dyn{};
                if (!input_delegate_->evaluate_dynamic_area_for_note(note, cur_ms, dyn) || !dyn.active) {
                    return;
                }
                CustomNoteMetadata dyn_meta = *meta;
                dyn_meta.track_lane_id.clear();
                dyn_meta.hitbox = NoteHitbox{
                    dyn.plane == 1 ? NoteHitboxPlane::SkyXY : NoteHitboxPlane::GroundXZ,
                    dyn.min_x, dyn.max_x, dyn.min_v, dyn.max_v, 0.0f};
                if (!match_custom_note_input(dyn_meta, ray ? &(*ray) : nullptr, std::nullopt, world_hit, lane_handle)) {
                    return;
                }
            } else if (!match_custom_note_input(*meta, ray ? &(*ray) : nullptr, lane_hit, world_hit, lane_handle)) {
                return;
            }
            const auto win = note_pipeline_->judgement_window_for_note(note).value_or(NoteJudgementWindow{120, 120});
            const int32_t early_lim = (win.early_ms == 0 && win.late_ms == 0) ? 120 : win.early_ms;
            const int32_t late_lim = (win.early_ms == 0 && win.late_ms == 0) ? 120 : win.late_ms;
            const int32_t start_ms = nv.start_time_ms();
            const int32_t end_ms = std::max(start_ms, nv.end_time_ms());

            if (kind == StockNoteKind::Hold || kind == StockNoteKind::Arc) {
                if (cur_ms < start_ms - early_lim || cur_ms >= end_ms) return;
            } else {
                const int32_t delta = cur_ms - start_ms;
                if (delta < -early_lim || delta > late_lim) return;
            }
            if (!best_custom || start_ms < best_custom->start_ms) {
                best_custom = CustomCandidate{note, kind, start_ms, world_hit, lane_handle, is_dynamic};
            }
        };

        for (size_t n = 0; n < total; ++n) {
            void* note = vec_begin[n];
            if (!note) continue;
            const NoteKind nk = classify_logic_note(note);
            if (nk == NoteKind::Tap) {
                probe_custom(note, StockNoteKind::Tap);
            } else if (nk == NoteKind::Hold) {
                probe_custom(note, StockNoteKind::Hold);
            } else if (nk == NoteKind::Arc) {
                const bindings::LogicArcNoteView av(note, b);
                if (av.void_type() == 0) {
                    probe_custom(note, StockNoteKind::Arc);
                }
                auto* at_begin = av.arctaps_begin();
                auto* at_end = av.arctaps_end();
                if (at_begin && at_end && at_end >= at_begin && static_cast<size_t>(at_end - at_begin) <= 1024) {
                    for (auto* it = at_begin; it != at_end; ++it) {
                        probe_custom(*it, StockNoteKind::ArcTap);
                    }
                }
            }
        }

        if (!best_custom) continue;

        // Preserve native earliest-start_time_ms candidate priority against stock notes!
        const auto stock_earliest = ray ? find_earliest_stock_candidate_ms(game, camera, *ray, cur_ms)
                                        : std::nullopt;
        if (stock_earliest && *stock_earliest < best_custom->start_ms) {
            continue;
        }

        if (isolator_) isolator_->mark_session_modified("custom_note_judgement");

        if (best_custom->kind == StockNoteKind::Tap || best_custom->kind == StockNoteKind::ArcTap) {
            const auto decision = note_pipeline_->evaluate_custom_judgement(
                best_custom->note, best_custom->kind, cur_ms, best_custom->lane_handle,
                best_custom->world_hit.x, best_custom->world_hit.y, best_custom->world_hit.z);
            if (decision) {
                if (settle_native_note_judgement(game, best_custom->note, decision->judge_type,
                                                 decision->early_late, cur_ms, static_cast<int32_t>(fid)) &&
                    decision->consume_touch && out_consumed_mask) {
                    *out_consumed_mask |= (1ull << i);
                }
            }
        } else if (best_custom->kind == StockNoteKind::Hold) {
            bool first_activate = false;
            {
                std::lock_guard lock(mutex_);
                first_activate = custom_hold_activated_.insert(best_custom->note).second;
            }
            const bindings::LogicLongNoteView hv(best_custom->note, b);
            // Mark RenderHoldNote touched state immediately so hold head clips at z=0 and glows.
            hv.set_hold_touched_flag(1);
            if (first_activate) {
                // Fire Hold SFX once via verified LogicHoldNote::onHeld slot and set held flags.
                if (!hv.try_on_held_vcall(fid, cur_ms)) {
                    hv.set_held_flag0(1);
                    hv.set_held_flag1(1);
                }
            }
            // Keep TOUCH_BEGIN flowing to GameModel::m_activeTouches for dynamic-area notes
            // (pre_forward_gameplay_touch masks active flag so stock touch_start won't double-hit).
            if (!best_custom->uses_dynamic_area && out_consumed_mask) *out_consumed_mask |= (1ull << i);
        } else if (best_custom->kind == StockNoteKind::Arc) {
            const bindings::LogicLongNoteView av(best_custom->note, b);
            av.set_held_flag0(1);
            av.set_held_flag1(1);
            if (!best_custom->uses_dynamic_area && out_consumed_mask) *out_consumed_mask |= (1ull << i);
        }
    }
}

void GameplayContext::pre_forward_gameplay_touch(ArkTrackTouchPhase phase) {
    if (phase != ARK_TRACK_TOUCH_BEGIN || !is_gameplay_thread()) return;
    if (!note_pipeline_ || !note_pipeline_->has_custom_judgement_notes()) return;
    if (sandbox_mode() != ARK_SANDBOX_OFFLINE) return;

    const auto& b = bindings_.get();
    const auto custom_notes = note_pipeline_->custom_controlled_notes();
    if (custom_notes.empty()) return;

    std::lock_guard lock(mutex_);
    masked_custom_notes_.clear();
    masked_custom_notes_.reserve(custom_notes.size());
    for (void* note : custom_notes) {
        const bindings::LogicNoteView nv(note, b);
        if (!nv) continue;
        const uint8_t prev = nv.active_flag();
        if (prev != 0) {
            masked_custom_notes_.emplace_back(note, prev);
            nv.set_active_flag(0);
        }
    }
}

void GameplayContext::post_forward_gameplay_touch(ArkTrackTouchPhase phase) {
    if (phase != ARK_TRACK_TOUCH_BEGIN) return;
    const auto& b = bindings_.get();
    std::lock_guard lock(mutex_);
    for (const auto& [note, prev] : masked_custom_notes_) {
        if (note) bindings::LogicNoteView(note, b).set_active_flag(prev);
    }
    masked_custom_notes_.clear();
}

void GameplayContext::handle_custom_long_note_continuation(StockNoteKind kind, void* logic_note, int32_t time_ms) {
    if (!logic_note || !note_pipeline_ || sandbox_mode() != ARK_SANDBOX_OFFLINE) return;
    if (input_delegate_ && input_delegate_->has_dynamic_area(logic_note)) {
        // Dynamic-area long notes (e.g. ArcHold) are sustained strictly by the input delegate
        // using time-interpolated bounds rather than the coarse static sweep bounding box.
        return;
    }
    const auto& b = bindings_.get();
    const auto meta = note_pipeline_->find_logic_note(logic_note);
    if (!meta) return;

    const bindings::LogicLongNoteView lnv(logic_note, b);
    const int32_t start_ms = lnv.start_time_ms();
    const int32_t end_ms = lnv.end_time_ms();
    if (time_ms < start_ms || time_ms >= end_ms) return;

    if (kind == StockNoteKind::Hold) {
        std::lock_guard lock(mutex_);
        if (!custom_hold_activated_.contains(logic_note)) return;
    } else if (kind == StockNoteKind::Arc) {
        if (bindings::LogicArcNoteView(logic_note, b).void_type() != 0) return;
    } else {
        return;
    }

    std::vector<ActiveFingerState> fingers;
    {
        std::lock_guard lock(mutex_);
        fingers.reserve(active_fingers_.size());
        for (const auto& [_, f] : active_fingers_) fingers.push_back(f);
    }

    for (const auto& f : fingers) {
        Vec3f wh{};
        uint64_t lh = 0;
        if (match_custom_note_input(*meta, f.ray ? &(*f.ray) : nullptr, f.lane_hit, wh, lh)) {
            if (kind == StockNoteKind::Hold) {
                lnv.set_hold_touched_flag(1);
            }
            lnv.set_held_flag0(1);
            lnv.set_held_flag1(1);
            return;
        }
    }
}

void GameplayContext::tick_custom_note_deadlines() {
    if (isolator_ && isolator_->is_playfield_controlled()) return;
    if (!is_gameplay_thread() || !note_pipeline_ || !note_pipeline_->has_custom_judgement_notes()) return;
    if (sandbox_mode() != ARK_SANDBOX_OFFLINE) return;

    const auto& b = bindings_.get();
    using GC = bindings::GameplayConstants;
    void* scene = active_scene();
    const bindings::GameSceneView sv(scene, b);
    if (!sv || is_blank_sandbox_mode() || sv.is_finished()) return;
    const auto gm = sv.game_model();
    if (!gm || gm.is_paused()) return;

    const int32_t cur_ms = read_state().time_ms;
    const auto custom_notes = note_pipeline_->custom_controlled_notes();
    for (void* note : custom_notes) {
        const bindings::LogicNoteView nv(note, b);
        if (!nv) continue;
        const NoteKind nk = classify_logic_note(note);
        if (nk != NoteKind::Tap && nk != NoteKind::ArcTap) continue;
        if (nv.judged_flag() != 0 || nv.missed_flag() != 0) continue;
        const auto win = note_pipeline_->judgement_window_for_note(note);
        if (!win || (win->early_ms == 0 && win->late_ms == 0)) continue;
        if (win->late_ms < 100) {
            const int32_t start_ms = nv.start_time_ms();
            if (cur_ms > start_ms + win->late_ms) {
                (void)settle_native_note_judgement(gm.raw(), note, GC::kJudgeLost, GC::kEarlyLateNone, cur_ms, -1);
            }
        }
    }
}

std::vector<LiveNoteSnapshot> GameplayContext::query_active_notes(int32_t window_before_ms,
                                                                  int32_t window_after_ms,
                                                                  bool include_skylines,
                                                                  bool project_hitboxes) const {
    const auto& b = bindings_.get();
    using GC = bindings::GameplayConstants;
    std::vector<LiveNoteSnapshot> out;

    void* scene = active_scene();
    if (!scene) return out;
    const auto gm = bindings::GameSceneView(scene, b).game_model();
    if (!gm) return out;

    const int32_t cur_ms = read_state().time_ms;
    const int64_t min_t = static_cast<int64_t>(cur_ms) - std::max<int32_t>(0, window_before_ms);
    const int64_t max_t = static_cast<int64_t>(cur_ms) + std::max<int32_t>(0, window_after_ms);

    void* camera = resolve_active_camera(scene, gm.raw());
    float vp[16]{};
    const bool has_vp = project_hitboxes && read_view_projection_matrix(camera, vp);
    const Vec2f win = cocos_ ? cocos_->get_win_size() : Vec2f{1280.0f, 720.0f};

    float cam_scale = 1.0f;
    float cam_z = 0.0f;
    if (camera) {
        cam_z = bindings::CocosNodeView(camera, b).position_z_field();
        const float visible_h = cocos_ ? cocos_->get_visible_rect().height : 720.0f;
        const float z_reference = 900.0f - std::clamp(visible_h - 720.0f, 0.0f, 240.0f) * (100.0f / 240.0f);
        if (cam_z < 0.0f) cam_scale = 2.0f;
        else if (cam_z > z_reference) cam_scale = cam_z / z_reference;
    }
    const auto logic_chart = gm.logic_chart();
    const bool extended_rules = logic_chart && logic_chart.sky_input_flip() != 0;
    const bool flipped_sky_plane = extended_rules && cam_z < 0.0f;
    const float extra_lanes_alpha = gm.extra_lanes_alpha();
    const float enwiden_cam = gm.enwiden_cam_factor();
    const float widen_shift = (std::isfinite(enwiden_cam) && enwiden_cam > 1.0f)
                                  ? (enwiden_cam - 1.0f) * GC::kWorldLaneWidth * 0.5f
                                  : 0.0f;

    // Prefer LogicChart::m_allNotes which holds the complete chart note list;
    // fall back to GameModel::m_activeNotes when LogicChart is absent or empty.
    void* const* vec_begin = nullptr;
    void* const* vec_end   = nullptr;
    bool using_chart_all_notes = false;
    if (logic_chart) {
        auto* cb = logic_chart.all_notes_begin();
        auto* ce = logic_chart.all_notes_end();
        if (cb && ce && ce > cb && static_cast<size_t>(ce - cb) <= 65536) {
            vec_begin = cb;
            vec_end = ce;
            using_chart_all_notes = true;
        }
    }
    if (!vec_begin) {
        vec_begin = gm.notes_begin();
        vec_end   = gm.notes_end();
    }
    if (!vec_begin || !vec_end || vec_end < vec_begin) return out;
    const size_t total = static_cast<size_t>(vec_end - vec_begin);
    if (total == 0 || total > 65536) return out;

    constexpr size_t kMaxReturnedNotes = 512;
    out.reserve(std::min<size_t>(total, 128));
    std::unordered_map<const void*, size_t> arc_tap_indices;

    auto inspect_one = [&](const void* note_ptr, NoteKind forced_kind, const void* parent_arc) {
        const bindings::LogicNoteView nv(note_ptr, b);
        if (!nv || out.size() >= kMaxReturnedNotes) return;
        const NoteKind kind = (forced_kind != NoteKind::Unknown) ? forced_kind : classify_logic_note(note_ptr);
        if (using_chart_all_notes && tap_vt_ != 0 && kind == NoteKind::Unknown) return;
        if (kind == NoteKind::ArcTap && !parent_arc && arc_tap_indices.contains(note_ptr)) return;
        const int32_t start_ms = nv.start_time_ms();
        const int32_t end_ms   = nv.end_time_ms();
        const int32_t eff_end  = std::max(start_ms, end_ms);
        if (eff_end < min_t || start_ms > max_t) return;

        LiveNoteSnapshot snap{};
        snap.note_id = nv.note_id();
        snap.kind = kind;
        snap.timing_group = nv.timing_group();
        snap.timing_group_index = nv.timing_group_idx();
        snap.start_time_ms = start_ms;
        snap.end_time_ms = eff_end;
        snap.missed = (nv.missed_flag() != 0);
        snap.judged = (nv.judged_flag() != 0);
        snap.active_in_window = (nv.active_flag() != 0);
        snap.held = ((kind == NoteKind::Hold || kind == NoteKind::Arc) &&
                     bindings::LogicLongNoteView(note_ptr, b).held_flag0() != 0);

        const auto sp = nv.start_pos();
        const bool ground = kind == NoteKind::Tap || kind == NoteKind::Hold;
        const int32_t touch_lane = ground && sp ? sp.touch_lane() : 0;
        if (sp) {
            snap.sky_x = sp.x();
            snap.sky_y = sp.y();
            if (touch_lane >= 1 && touch_lane <= 6) snap.lane = static_cast<float>(touch_lane - 1);
        }
        if (const auto ep = nv.end_pos()) {
            snap.end_sky_x = ep.x();
            snap.end_sky_y = ep.y();
        } else {
            snap.end_sky_x = snap.sky_x;
            snap.end_sky_y = snap.sky_y;
        }

        if (kind == NoteKind::Arc) {
            const bindings::LogicArcNoteView av(note_ptr, b);
            snap.is_skyline = (av.void_type() != 0);
            snap.arc_color = av.color();
            if (snap.is_skyline && !include_skylines) return;
        }

        // Read live 3D world position from RenderNote (cocos2d::Node) if attached; otherwise compute analytically.
        const int32_t logic_progress_z = nv.progress_z();
        bool has_render_pos = false;
        if (const auto rn = nv.render_note()) {
            const auto pos = rn.position();
            snap.world_x = pos.x;
            snap.world_y = pos.y;
            snap.world_z = rn.position_z_field();
            has_render_pos = true;
            if (kind == NoteKind::Arc && eff_end > start_ms) {
                const int32_t jx = rn.judge_x();
                const int32_t jy = rn.judge_y();
                if (jx != 0 || jy != 0) {
                    snap.world_x = static_cast<float>(jx);
                    snap.world_y = static_cast<float>(jy);
                }
            } else if (kind == NoteKind::ArcTap && parent_arc) {
                if (const auto parent_rn = bindings::LogicNoteView(parent_arc, b).render_note()) {
                    snap.world_x += parent_rn.position().x;
                    if (logic_progress_z == 0) {
                        snap.world_z += parent_rn.position_z_field();
                    }
                }
            }
        }

        if (!has_render_pos) {
            if (kind == NoteKind::ArcTap) {
                const auto wp = bindings::LogicArcTapNoteView(note_ptr, b).world_pos();
                if (wp.x != 0.0f || wp.y != 0.0f) {
                    snap.world_x = wp.x;
                    snap.world_y = wp.y;
                } else {
                    snap.world_x = -425.0f + 850.0f * snap.sky_x;
                    snap.world_y = 100.0f + 450.0f * snap.sky_y;
                }
            } else if (kind == NoteKind::Arc) {
                float t = 0.0f;
                if (eff_end > start_ms) {
                    t = std::clamp(static_cast<float>(cur_ms - start_ms) / static_cast<float>(eff_end - start_ms), 0.0f, 1.0f);
                }
                const float ax = snap.sky_x + (snap.end_sky_x - snap.sky_x) * t;
                const float ay = snap.sky_y + (snap.end_sky_y - snap.sky_y) * t;
                snap.world_x = -425.0f + 850.0f * ax;
                snap.world_y = 100.0f + 450.0f * ay;
            } else if (touch_lane >= 1 && touch_lane <= 6) {
                snap.world_x = (static_cast<float>(touch_lane) - 3.5f) * GC::kWorldLaneWidth;
                snap.world_y = 0.0f;
            }
            snap.world_z = 0.0f;
        }

        if (logic_progress_z != 0 &&
            (kind == NoteKind::ArcTap || !has_render_pos || snap.world_z == 0.0f)) {
            snap.world_z = static_cast<float>(logic_progress_z);
        }

        std::optional<NoteHitbox> stock =
            ((touch_lane == 1 || touch_lane == 6) && extra_lanes_alpha <= 0.0f)
                ? std::nullopt
                : ground_lane_hitbox(touch_lane, widen_shift);
        const auto sky_offset = [](const bindings::NotePositionView& pos) {
            return pos ? std::trunc(850.0f * pos.sky_touch() - 425.0f) : 0.0f;
        };
        if (kind == NoteKind::ArcTap) {
            const auto wp = bindings::LogicArcTapNoteView(note_ptr, b).world_pos();
            float x = wp.x + sky_offset(bindings::LogicNoteView(parent_arc, b).start_pos());
            const float y = wp.y;
            float half_width = GC::kWorldArcTapHalfWidth * cam_scale;
            if (chart_pipeline_) {
                if (auto authored_w = chart_pipeline_->authored_arctap_width(note_ptr)) {
                    half_width = IGameplayInputDelegate::authored_arctap_half_width(*authored_w, cam_scale);
                }
            }
            if (input_delegate_) {
                if (auto span = input_delegate_->arctap_span_for(note_ptr)) {
                    x = span->first;
                    half_width = std::max(half_width, span->second);
                }
            }
            if (flipped_sky_plane) {
                stock = NoteHitbox{NoteHitboxPlane::GroundXZ, x - half_width, x + half_width,
                                   GC::kWorldGroundTouchZMin, GC::kWorldGroundTouchZMax, 0.0f};
            } else {
                stock = NoteHitbox{NoteHitboxPlane::SkyXY, x - half_width, x + half_width,
                                   y - GC::kWorldArcTapDownHeight * cam_scale,
                                   y + GC::kWorldArcTapUpHeight * cam_scale, 0.0f};
            }
        } else if (kind == NoteKind::Arc && !snap.is_skyline) {
            const bindings::LogicArcNoteView av(note_ptr, b);
            const bool point_arc = start_ms == eff_end;
            const auto tp = av.touch_point();
            const float x = sky_offset(sp) + (point_arc ? 0.0f : tp.x);
            const float y = point_arc ? 550.0f * av.start_y_factor() : tp.y;
            const float half_width = GC::kWorldArcHalfWidth * cam_scale;
            const float half_height = GC::kWorldArcHalfHeight * cam_scale;
            if (flipped_sky_plane) {
                stock = NoteHitbox{NoteHitboxPlane::GroundXZ, x - half_width, x + half_width,
                                   GC::kWorldGroundTouchZMin, GC::kWorldGroundTouchZMax, 0.0f};
            } else {
                stock = NoteHitbox{NoteHitboxPlane::SkyXY, x - half_width, x + half_width,
                                   y - half_height, y + half_height, 0.0f};
            }
        }

        snap.components = note_pipeline_ ? note_pipeline_->resolve_components(note_ptr, scene, stock)
                                         : NoteComponents{stock, {}, {}, 0, {}};
        if (input_delegate_ && input_delegate_->has_dynamic_area(note_ptr)) {
            ArkDynamicAreaBounds dyn{};
            if (input_delegate_->evaluate_dynamic_area_for_note(note_ptr, cur_ms, dyn) && dyn.active) {
                snap.components.hitbox = NoteHitbox{
                    dyn.plane == 1 ? NoteHitboxPlane::SkyXY : NoteHitboxPlane::GroundXZ,
                    dyn.min_x, dyn.max_x, dyn.min_v, dyn.max_v, 0.0f};
            } else if (project_hitboxes) {
                // Outside active dynamic window: preview stationary ground or single-timestamp sky
                // bounds (e.g., mirrored ground lane / mirrored flick) at start_ms, while hiding
                // moving sky ribbons (ArcHold) until active (matching stock Arc behavior).
                if (input_delegate_->evaluate_dynamic_area_for_note(note_ptr, start_ms, dyn) &&
                    dyn.active && (dyn.plane == 0 || start_ms == eff_end)) {
                    snap.components.hitbox = NoteHitbox{
                        dyn.plane == 1 ? NoteHitboxPlane::SkyXY : NoteHitboxPlane::GroundXZ,
                        dyn.min_x, dyn.max_x, dyn.min_v, dyn.max_v, 0.0f};
                } else {
                    snap.components.hitbox.reset();
                }
            }
        }
        if (note_pipeline_ && (kind == NoteKind::Tap || kind == NoteKind::Hold)) {
            if (const auto meta = note_pipeline_->find_logic_note(note_ptr)) {
                const bool has_custom_sky =
                    meta->y_end.has_value() ||
                    (meta->hitbox && meta->hitbox->plane == NoteHitboxPlane::SkyXY);
                if (has_custom_sky) {
                    snap.sky_x = meta->x_start;
                    snap.sky_y = meta->y_coord;
                    snap.end_sky_x = meta->x_end;
                    snap.end_sky_y = meta->y_end.value_or(meta->y_coord);
                }
            }
        }
        auto& hitbox = snap.components.hitbox;
        if (hitbox && !hitbox->valid()) hitbox.reset();
        if (hitbox) snap.hitbox_world = hitbox_corners(*hitbox);
        if (has_vp && hitbox) {
            bool all_vis = true;
            for (size_t i = 0; i < 4; ++i) {
                const auto p = project_with_matrix(
                    vp, win, snap.hitbox_world[i].x, snap.hitbox_world[i].y, snap.hitbox_world[i].z);
                snap.hitbox_screen[i] = {p.x, p.y};
                if (!p.visible) all_vis = false;
            }
            snap.hitbox_visible = all_vis;
        }

        if (kind == NoteKind::ArcTap) {
            const auto [it, inserted] = arc_tap_indices.try_emplace(note_ptr, out.size());
            if (!inserted) {
                // The owning arc supplies the sky offset when a tap is also in the main vector.
                if (parent_arc) out[it->second] = std::move(snap);
                return;
            }
        }
        out.push_back(std::move(snap));
    };

    for (size_t i = 0; i < total && out.size() < kMaxReturnedNotes; ++i) {
        const void* note_ptr = vec_begin[i];
        if (!note_ptr) continue;
        const NoteKind kind = classify_logic_note(note_ptr);
        inspect_one(note_ptr, kind, nullptr);

        // Arcs / skylines own their child LogicArcTapNote* vector!
        if (kind == NoteKind::Arc) {
            const bindings::LogicArcNoteView av(note_ptr, b);
            auto* at_begin = av.arctaps_begin();
            auto* at_end   = av.arctaps_end();
            if (at_begin && at_end && at_end > at_begin) {
                const size_t at_cnt = static_cast<size_t>(at_end - at_begin);
                if (at_cnt <= 256) {
                    for (size_t j = 0; j < at_cnt && out.size() < kMaxReturnedNotes; ++j) {
                        inspect_one(at_begin[j], NoteKind::ArcTap, note_ptr);
                    }
                }
            }
        }
    }

    return out;
}

size_t GameplayContext::draw_active_hitboxes(ArkNodeHandle draw_node,
                                             int32_t window_before_ms,
                                             int32_t window_after_ms,
                                             float line_thickness,
                                             bool draw_ground_lanes) const {
    if (!cocos_ || !cocos_->is_valid(draw_node)) return 0;
    cocos_->draw_clear(draw_node);

    const auto& b = bindings_.get();
    void* scene = active_scene();
    if (!scene) return 0;
    const auto gm = bindings::GameSceneView(scene, b).game_model();
    if (!gm) return 0;

    size_t drawn = 0;
    const int32_t now = current_time_ms();
    const float thick = std::clamp(line_thickness, 1.0f, 8.0f);

    if (draw_ground_lanes) {
        void* camera = resolve_active_camera(scene, gm.raw());
        float vp[16]{};
        if (read_view_projection_matrix(camera, vp)) {
            const Vec2f win = cocos_->get_win_size();
            const bool six_k = gm.extra_lanes_alpha() > 0.0f;
            const int lane_min = six_k ? 1 : 2;
            const int lane_max = six_k ? 6 : 5;
            for (int lane = lane_min; lane <= lane_max; ++lane) {
                const auto corners = hitbox_corners(*ground_lane_hitbox(lane));
                std::vector<Vec2f> poly;
                poly.reserve(4);
                bool ok = true;
                for (const auto& c : corners) {
                    const auto p = project_with_matrix(vp, win, c.x, c.y, c.z);
                    if (!p.visible) { ok = false; break; }
                    poly.push_back({p.x, p.y});
                }
                if (ok && cocos_->draw_poly_outline(draw_node, poly, std::max(1.0f, thick * 0.75f),
                                                    Color4u8{110, 225, 255, 85}, true)) {
                    ++drawn;
                }
            }
        }
    }

    const auto notes = query_active_notes(window_before_ms, window_after_ms, false, true);
    std::vector<NoteHitbox> outlined;
    for (const auto& n : notes) {
        if (!n.hitbox_visible || !n.components.hitbox) continue;
        const bool sustained = (n.kind == NoteKind::Arc || n.kind == NoteKind::Hold) &&
                               n.start_time_ms < n.end_time_ms;
        if (sustained && now >= n.end_time_ms) continue;
        // Only the current segment of a sustained Arc has a live touch center.
        if (sustained && n.kind == NoteKind::Arc && now < n.start_time_ms) continue;
        if (!sustained && (n.judged || n.missed)) continue;
        const auto& hitbox = *n.components.hitbox;
        if (std::find(outlined.begin(), outlined.end(), hitbox) != outlined.end()) continue;
        Color4u8 col{80, 235, 255, 210}; // Tap: cyan
        switch (n.kind) {
            case NoteKind::Hold:   col = {70, 255, 190, 210}; break;
            case NoteKind::ArcTap: col = {255, 215, 70, 225}; break;
            case NoteKind::Arc:
                if (n.arc_color == 1)      col = {255, 95, 160, 220}; // Red arc
                else if (n.arc_color == 2) col = {90, 255, 130, 220}; // Green arc
                else                       col = {95, 185, 255, 220}; // Blue arc
                break;
            case NoteKind::Flick:  col = {255, 145, 55, 220}; break;
            default: break;
        }
        const std::vector<Vec2f> poly(n.hitbox_screen.begin(), n.hitbox_screen.end());
        if (cocos_->draw_poly_outline(draw_node, poly, thick, col, true)) {
            outlined.push_back(hitbox);
            ++drawn;
        }
    }
    return drawn;
}

} // namespace ark::runtime
