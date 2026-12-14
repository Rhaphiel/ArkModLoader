#include "support/test_assert.hpp"
#include "support/test_elf.hpp"
#include "support/test_host_fixtures.hpp"
#include "support/test_nodes.hpp"
#include "support/test_game_scene_fixtures.hpp"

#include <algorithm>
#include <cassert>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include "anomaly_service/specialscene_manifest.hpp"
#include "ark/core/rtti_resolver.hpp"
#include "ark/core/signature_resolver.hpp"
#include "ark/core/vfs.hpp"
#include "chart_pipeline/chart_compilation_service.hpp"
#include "chart_service/catalog_service.hpp"
#include "cocos312/game_string.hpp"
#include "cocos312/node_abi.hpp"
#include "game/targets.hpp"
#include "gameplay_service/gameplay_context.hpp"
#include "note_pipeline/note_pipeline_service.hpp"
#include "sandbox_service/online_sync_isolator.hpp"
#include "script_host/lua_script_host.hpp"
#include "support/test_lua_host.hpp"
#include "ui_service/cocos_bridge.hpp"
#include "storage_service/settings_registry.hpp"
#include "vfs_service/vfs_hook_service.hpp"

namespace ark::tests {

// -----------------------------------------------------------------------------
// Test 14: NotePipelineService (stock RTTI vtables, AFF extensions, SideTable, Transforms)
// -----------------------------------------------------------------------------
void test_note_pipeline_service_and_rtti_vtables() {
    using namespace ark::runtime;

    NotePipelineService pipe;

    // If clean baseline .so is present, verify ALL 10 stock note vtables bind with zero hardcoded RVAs!
    const std::string so_path = ark::tests::find_baseline_so_path();
    if (!so_path.empty()) {
        OfflineElf64Image img;
        ARK_CHECK(img.load(so_path));
        ark::core::RttiResolver resolver(img);
        resolver.build_index();
        ARK_CHECK(pipe.bind_vtables(resolver));
        ARK_CHECK(pipe.vtables().complete());
    } else {
        ARK_NOTE_SKIPPED_BASELINE_SO("test_live_charts:note_pipeline_vtables");
    }

    // Register a custom "flick" AFF keyword handler
    ARK_CHECK(pipe.register_aff_keyword(
        "mod.flick", "flick",
        [](const AffParsedEvent& ev, CustomNoteMetadata& out) -> bool {
            if (ev.args.size() != 5) return false;
            out.timing_ms = std::stoi(ev.args[0]);
            out.x_start = std::stof(ev.args[1]);
            out.x_end = std::stof(ev.args[2]);
            out.y_coord = std::stof(ev.args[3]);
            return true;
        }));

    auto parsed = pipe.dispatch_aff_event({"flick", {"12000", "0.0", "0.5", "1.0", "right"}, 42});
    ARK_CHECK(parsed.has_value());
    ARK_CHECK(parsed->timing_ms == 12000 && parsed->custom_type == "flick");

    // Attach to stock LogicTapNote* side-table & test composable render transforms
    int dummy_chart = 1;
    int dummy_note = 2;
    parsed->owner_chart = &dummy_chart;
    pipe.attach_logic_note(&dummy_note, *parsed);
    ARK_CHECK(pipe.active_side_table_count() == 1);

    pipe.add_render_transform("mod.flick", 10, [](RenderTransformContext& ctx) {
        if (ctx.custom_meta && ctx.custom_meta->custom_type == "flick") {
            ctx.scale_x = 1.5f;
        }
    });
    pipe.add_render_transform("mod.challenge", 20, [](RenderTransformContext& ctx) {
        ctx.flipped_sky = true;
        ctx.alpha *= 0.5f;
    });

    RenderTransformContext rctx{};
    rctx.logic_note = &dummy_note;
    rctx.kind = StockNoteKind::Tap;
    pipe.dispatch_render_updated(rctx);
    ARK_CHECK(rctx.scale_x > 1.49f && rctx.flipped_sky && rctx.alpha < 0.51f);

    // Chart destruction cleans up every side-table note owned by that chart!
    ARK_CHECK(pipe.forget_chart(&dummy_chart) == 1);
    ARK_CHECK(pipe.active_side_table_count() == 0);
}

// -----------------------------------------------------------------------------
// Test 40 (M2.1): 3D Camera::project, LogicChart Note Query & Hitbox Visualizer
// -----------------------------------------------------------------------------
void test_camera_projection_logic_chart_and_hitbox_visualizer() {
    using namespace ark::bindings;
    using namespace ark::core;
    using namespace ark::runtime;
    namespace fs = std::filesystem;

    auto ops = std::make_unique<MockNodeOps>();
    MockNodeOps* ops_raw = ops.get();
    ops_raw->visible_size = {1280.0f, 720.0f};
    MockNode* ui_layer = ops_raw->alloc_node("UILayer");

    // Memory-accurate synthetic GameScene / TrackLayer / CameraController / Camera / GameModel / Notes
    std::vector<uint8_t> scene_buf(0x500, 0);
    std::vector<uint8_t> track_buf(0x360, 0);
    std::vector<uint8_t> cam_ctrl_buf(0x300, 0);
    std::vector<uint8_t> cam_buf(0x450, 0);
    std::vector<uint8_t> game_buf(0x180, 0);
    std::vector<uint8_t> tl_buf(0x60, 0);
    std::vector<uint8_t> gs_buf(0x100, 0);

    auto put_u8  = [](std::vector<uint8_t>& b, size_t off, uint8_t v)  { std::memcpy(b.data() + off, &v, 1); };
    auto put_i32 = [](std::vector<uint8_t>& b, size_t off, int32_t v)  { std::memcpy(b.data() + off, &v, 4); };
    auto put_f32 = [](std::vector<uint8_t>& b, size_t off, float v)    { std::memcpy(b.data() + off, &v, 4); };
    auto put_u64 = [](std::vector<uint8_t>& b, size_t off, uint64_t v) { std::memcpy(b.data() + off, &v, 8); };
    auto put_ptr = [](std::vector<uint8_t>& b, size_t off, void* p)    { std::memcpy(b.data() + off, &p, sizeof(p)); };

    // Pitched 3D column-major Projection * View (tracks z depth upward on screen, matching Arcaea's camera)
    float proj[16] = {
        0.001f, 0,       0,       0,
        0,      0.002f,  0,       0,
        0,     -0.0004f,-0.0005f, 0,
        0,      0,       0,       1.0f
    };
    float view[16] = {
        1, 0, 0, 0,
        0, 1, 0, 0,
        0, 0, 1, 0,
        0, 0, 0, 1
    };
    std::memcpy(cam_buf.data() + CocosCameraOffsets::kProjectionMat4, proj, sizeof(proj));
    std::memcpy(cam_buf.data() + CocosCameraOffsets::kViewMat4, view, sizeof(view));
    put_u8(cam_buf, CocosCameraOffsets::kViewProjectionDirty, 1); // Force P*V recompute path!
    put_f32(cam_buf, CocosNodeOffsets::kPositionZ, 900.0f);       // cam_scale == 1.0

    put_ptr(cam_ctrl_buf, CocosCameraOffsets::kCameraControllerCameraPtr, cam_buf.data());
    put_ptr(track_buf, GameplaySeams::kTrackLayerCameraOffset, cam_ctrl_buf.data());
    put_ptr(scene_buf, GameplaySeams::kGameSceneTrackLayerOffset, track_buf.data());
    put_ptr(scene_buf, GameplaySeams::kGameSceneUILayerOffset, ui_layer);
    put_ptr(scene_buf, GameplaySeams::kGameSceneGameModelOffset, game_buf.data());
    put_ptr(game_buf, GameplaySeams::kGameTimelineOffset, tl_buf.data());
    put_ptr(game_buf, GameplaySeams::kGameStateOffset, gs_buf.data());
    put_f32(game_buf, GameplaySeams::kGameExtraLanesAlphaOffset, 0.0f); // 4K mode
    put_u8(tl_buf, GameplaySeams::kTimelineUseOverrideOffset, 1);
    put_i32(tl_buf, GameplaySeams::kTimelineOverrideMsOffset, 1000);
    put_i32(tl_buf, GameplaySeams::kTimelineAudioOffsetMsOffset, 0);

    // Build 4 notes: Ground Tap (lane 2), Ground Hold (lane 3), Solid Blue Arc, Skyline Arc owning an ArcTap
    constexpr uintptr_t kTapVt    = 0x2001ull;
    constexpr uintptr_t kHoldVt   = 0x2002ull;
    constexpr uintptr_t kArcVt    = 0x2003ull;
    constexpr uintptr_t kArcTapVt = 0x2004ull;

    std::vector<uint8_t> tap_note(0x80, 0), tap_pos(0x20, 0), tap_rn(0x2C0, 0);
    put_u64(tap_note, 0, kTapVt);
    put_i32(tap_note, GameplaySeams::kLogicNoteIdOffset, 1);
    put_i32(tap_note, GameplaySeams::kLogicNoteStartTimeMsOffset, 1200);
    put_i32(tap_note, GameplaySeams::kLogicNoteEndTimeMsOffset, 1200);
    put_ptr(tap_note, GameplaySeams::kLogicNoteStartPosOffset, tap_pos.data());
    put_ptr(tap_note, GameplaySeams::kLogicNoteRenderNoteOffset, tap_rn.data());
    put_i32(tap_pos, GameplaySeams::kNotePosTouchLaneOffset, 3);
    put_f32(tap_rn, CocosNodeOffsets::kPosition, -212.5f);
    put_f32(tap_rn, CocosNodeOffsets::kPosition + 4, 0.0f);
    put_f32(tap_rn, CocosNodeOffsets::kPositionZ, -300.0f);

    std::vector<uint8_t> hold_note(0x80, 0), hold_pos(0x20, 0);
    put_u64(hold_note, 0, kHoldVt);
    put_i32(hold_note, GameplaySeams::kLogicNoteIdOffset, 2);
    put_i32(hold_note, GameplaySeams::kLogicNoteStartTimeMsOffset, 950);
    put_i32(hold_note, GameplaySeams::kLogicNoteEndTimeMsOffset, 1600);
    put_ptr(hold_note, GameplaySeams::kLogicNoteStartPosOffset, hold_pos.data());
    put_i32(hold_pos, GameplaySeams::kNotePosTouchLaneOffset, 4);

    std::vector<uint8_t> solid_arc(0x180, 0), arc_sp(0x20, 0), arc_ep(0x20, 0);
    put_u64(solid_arc, 0, kArcVt);
    put_i32(solid_arc, GameplaySeams::kLogicNoteIdOffset, 3);
    put_i32(solid_arc, GameplaySeams::kLogicNoteStartTimeMsOffset, 900);
    put_i32(solid_arc, GameplaySeams::kLogicNoteEndTimeMsOffset, 1300);
    put_ptr(solid_arc, GameplaySeams::kLogicNoteStartPosOffset, arc_sp.data());
    put_ptr(solid_arc, GameplaySeams::kLogicNoteEndPosOffset, arc_ep.data());
    put_f32(arc_sp, GameplaySeams::kNotePosXOffset, 0.0f);
    put_f32(arc_sp, GameplaySeams::kNotePosYOffset, 1.0f);
    put_f32(arc_sp, GameplaySeams::kNotePosSkyTouchOffset, 0.5f);
    put_f32(arc_ep, GameplaySeams::kNotePosXOffset, 1.0f);
    put_f32(arc_ep, GameplaySeams::kNotePosYOffset, 1.0f);
    put_i32(solid_arc, GameplaySeams::kLogicArcVoidTypeOffset, 0);
    put_i32(solid_arc, GameplaySeams::kLogicArcColorOffset, 0);

    std::vector<uint8_t> sky_arc(0x180, 0), arctap(0x90, 0), at_pos(0x20, 0), sky_sp(0x20, 0), arctap_rn(0x2C0, 0);
    put_u64(arctap, 0, kArcTapVt);
    put_i32(arctap, GameplaySeams::kLogicNoteIdOffset, 4);
    put_i32(arctap, GameplaySeams::kLogicNoteStartTimeMsOffset, 1100);
    put_i32(arctap, GameplaySeams::kLogicNoteEndTimeMsOffset, 1100);
    put_ptr(arctap, GameplaySeams::kLogicNoteStartPosOffset, at_pos.data());
    put_f32(at_pos, GameplaySeams::kNotePosXOffset, 0.5f);
    put_f32(at_pos, GameplaySeams::kNotePosYOffset, 1.0f);
    put_f32(at_pos, GameplaySeams::kNotePosLaneOffset, -100.0f);
    put_f32(arctap, GameplaySeams::kLogicArcTapWorldPosOffset, 0.0f);
    put_f32(arctap, GameplaySeams::kLogicArcTapWorldPosOffset + 4, 325.0f);
    put_ptr(arctap, GameplaySeams::kLogicNoteRenderNoteOffset, arctap_rn.data());
    put_f32(arctap_rn, CocosNodeOffsets::kPositionZ, 1800.0f);
    std::vector<void*> arctap_vec = {arctap.data()};

    put_u64(sky_arc, 0, kArcVt);
    put_i32(sky_arc, GameplaySeams::kLogicNoteIdOffset, 5);
    put_i32(sky_arc, GameplaySeams::kLogicNoteStartTimeMsOffset, 900);
    put_i32(sky_arc, GameplaySeams::kLogicNoteEndTimeMsOffset, 1500);
    put_i32(sky_arc, GameplaySeams::kLogicArcVoidTypeOffset, 1); // skyline trace!
    put_f32(sky_sp, GameplaySeams::kNotePosSkyTouchOffset, 0.75f);
    put_ptr(sky_arc, GameplaySeams::kLogicNoteStartPosOffset, sky_sp.data());
    put_ptr(sky_arc, GameplaySeams::kLogicArcArcTapsBeginOffset, arctap_vec.data());
    put_ptr(sky_arc, GameplaySeams::kLogicArcArcTapsEndOffset, arctap_vec.data() + arctap_vec.size());

    // Out-of-window future note (5000ms) -> must be excluded by lookahead filter!
    std::vector<uint8_t> far_note(0x80, 0);
    put_u64(far_note, 0, kTapVt);
    put_i32(far_note, GameplaySeams::kLogicNoteIdOffset, 99);
    put_i32(far_note, GameplaySeams::kLogicNoteStartTimeMsOffset, 5000);
    put_i32(far_note, GameplaySeams::kLogicNoteEndTimeMsOffset, 5000);

    std::vector<void*> all_notes = {
        tap_note.data(), hold_note.data(), solid_arc.data(), sky_arc.data(), far_note.data(), arctap.data()
    };
    put_ptr(game_buf, GameplaySeams::kGameNotesVectorBeginOffset, all_notes.data());
    put_ptr(game_buf, GameplaySeams::kGameNotesVectorEndOffset, all_notes.data() + all_notes.size());

    CocosBridge bridge(std::move(ops));
    ArkNodeHandle scene_root = bridge.register_scene_root(scene_buf.data(), "GameScene");
    GameplayContext gctx(&bridge);
    NotePipelineService note_pipeline;
    gctx.bind_note_pipeline(&note_pipeline);
    gctx.set_note_vtables(kTapVt, kHoldVt, kArcVt, kArcTapVt, 0);
    gctx.attach_game_scene(scene_buf.data());
    gctx.mark_gameplay_entered(scene_buf.data());

    // 1. Verify 3D -> 2D projection math (origin (0,0,0) maps to screen center (640, 360)!)
    auto center_pt = gctx.project_world_to_screen(0.0f, 0.0f, 0.0f);
    ARK_CHECK(center_pt.has_value() && center_pt->visible);
    ARK_CHECK(std::fabs(center_pt->x - 640.0f) < 0.5f && std::fabs(center_pt->y - 360.0f) < 0.5f);
    auto right_pt = gctx.project_world_to_screen(500.0f, 250.0f, 0.0f);
    ARK_CHECK(right_pt.has_value() && right_pt->visible);
    ARK_CHECK(std::fabs(right_pt->x - 960.0f) < 0.5f && std::fabs(right_pt->y - 540.0f) < 0.5f);
    const auto ray = gctx.unproject_screen_ray(right_pt->x, right_pt->y);
    ARK_CHECK(ray && ray->direction.z < 0.0f);
    const auto ray_point = gctx.project_world_to_screen(ray->origin.x + ray->direction.x * 1000.0f,
                                                       ray->origin.y + ray->direction.y * 1000.0f,
                                                       ray->origin.z + ray->direction.z * 1000.0f);
    ARK_CHECK(ray_point && ray_point->visible && std::fabs(ray_point->x - right_pt->x) < 0.5f &&
              std::fabs(ray_point->y - right_pt->y) < 0.5f);
    const auto track_handle = gctx.track_layer_handle();
    ArkTrackLaneSpec side_lane{{500.0f, 220.0f, 0.0f}, 100.0f, 30.0f, -300.0f, 300.0f};
    const auto far_lane = gctx.register_track_lane(track_handle, "demo.track", "far", side_lane);
    side_lane.origin.y = 250.0f;
    const auto near_lane = gctx.register_track_lane(track_handle, "demo.track", "near", side_lane);
    ARK_CHECK(far_lane != 0 && near_lane != 0);
    const auto hit = gctx.pick_track_lane(right_pt->x, right_pt->y);
    ARK_CHECK(hit && hit->lane == near_lane && std::abs(hit->lane_x) < 0.01f && std::abs(hit->lane_z) < 0.01f);
    const auto corners = gctx.track_lane_quad(near_lane);
    ARK_CHECK(corners && (*corners)[0].y < 250.0f && (*corners)[2].y > 250.0f);
    ARK_CHECK(!gctx.unregister_track_lane("demo.other", near_lane));
    const ArkTrackMeshVertex triangle[]{{-50, -300, 255, 0, 0, 255}, {-50, 300, 0, 255, 0, 255},
                                         {50, 300, 0, 0, 255, 255}};
    ARK_CHECK(!gctx.set_track_lane_mesh("demo.other", near_lane, triangle));
    ARK_CHECK(gctx.set_track_lane_mesh("demo.track", near_lane, triangle));
    MockNode* lane_draw = ops_raw->owned_nodes.back().get();
    const auto& matrix = lane_draw->draw_world;
    const auto& v = lane_draw->draw_verts.front();
    ARK_CHECK(std::abs(matrix[0] * v.x + matrix[12] - (*corners)[0].x) < 0.01f &&
              std::abs(matrix[1] * v.x + matrix[13] - (*corners)[0].y) < 0.01f &&
              matrix[6] * v.y + matrix[14] == (*corners)[0].z);
    auto invalid_triangle = std::to_array(triangle);
    invalid_triangle[0].lane_x = -51;
    ARK_CHECK(!gctx.set_track_lane_mesh("demo.track", near_lane, invalid_triangle));
    ARK_CHECK(lane_draw->draw_verts.size() == 3 && lane_draw->draw_verts.front().x == -50);
    gctx.record_track_touch(ARK_TRACK_TOUCH_BEGIN, 12, right_pt->x, right_pt->y);
    gctx.record_track_touch(ARK_TRACK_TOUCH_MOVE, 12, 0.0f, 0.0f);
    std::array<ArkTrackTouch, 2> track_touches{};
    ARK_CHECK(gctx.read_track_touches(0, track_touches.data(), track_touches.size()) == 2);
    ARK_CHECK(track_touches[0].touch_id == 12 && track_touches[0].hit.lane == near_lane);
    ARK_CHECK(track_touches[1].phase == ARK_TRACK_TOUCH_MOVE && track_touches[1].hit.lane == 0);
    ARK_CHECK(gctx.read_track_touches(track_touches[1].sequence, track_touches.data(), track_touches.size()) == 0);
    ARK_CHECK(gctx.set_track_lane_mesh("demo.track", near_lane, {}) && lane_draw->detached);

    // 2. Verify LogicChart query returns Tap + Hold + Solid Arc + nested ArcTap (skips skyline & far note!)
    auto active = gctx.query_active_notes(150, 800, false, true);
    ARK_CHECK(active.size() == 4);
    ARK_CHECK(active[0].kind == NoteKind::Tap && std::fabs(active[0].world_z - (-300.0f)) < 0.1f);
    ARK_CHECK(active[0].hitbox_visible);
    ARK_CHECK(active[0].components.hitbox && active[0].components.hitbox->plane == NoteHitboxPlane::GroundXZ);
    ARK_CHECK(active[0].hitbox_world[0].x == -425.0f && active[0].hitbox_world[1].x == 0.0f);
    ARK_CHECK(active[0].hitbox_world[0].z == -500.0f && active[0].hitbox_world[2].z == 500.0f);
    ARK_CHECK(active[1].kind == NoteKind::Hold);
    ARK_CHECK(active[2].kind == NoteKind::Arc && !active[2].is_skyline && active[2].arc_color == 0);
    ARK_CHECK(std::fabs((active[2].hitbox_world[1].x - active[2].hitbox_world[0].x) - 380.0f) < 0.5f); // 2 * 190
    ARK_CHECK(active[3].kind == NoteKind::ArcTap && active[3].note_id == 4);
    ARK_CHECK(active[3].components.hitbox && active[3].components.hitbox->plane == NoteHitboxPlane::SkyXY);
    ARK_CHECK(active[3].world_z == 1800.0f && active[3].hitbox_world[0].z == 0.0f);
    ARK_CHECK(active[3].hitbox_world[0].x == 212.0f - 302.0f);
    ARK_CHECK(std::fabs((active[3].hitbox_world[1].x - active[3].hitbox_world[0].x) - 604.0f) < 0.5f); // 2 * 302
    ARK_CHECK(std::fabs((active[3].hitbox_world[2].y - active[3].hitbox_world[0].y) - 560.0f) < 0.5f); // 310 + 250

    // 3. End-to-end Lua 5.4 test of examples/hitbox_visualizer_mod/main.lua + direct Lua APIs!
    SettingsRegistry settings;
    ConsoleLogger logger;
    ark::tests::TestLuaBindings sb;
    sb.ui = &bridge;
    sb.settings = &settings;
    sb.gameplay = &gctx;
    sb.notes = &note_pipeline;
    sb.logger = &logger;
    sb.sandbox_mode = ARK_SANDBOX_STANDARD; // Read-only HUD works in Standard mode!
    ark::tests::TestLuaHost lua(std::move(sb));

    const fs::path mod_path = fs::exists("examples/hitbox_visualizer_mod/main.lua")
                                  ? fs::path("examples/hitbox_visualizer_mod/main.lua")
                                  : fs::path("../examples/hitbox_visualizer_mod/main.lua");
    std::string err;
    ARK_CHECK(lua.execute_file("demo.hitbox_visualizer", 40, mod_path.generic_string(), &err));
    ARK_CHECK(settings.get_mod_float("demo.hitbox_visualizer", "lookahead") == 120.0f);

    lua.dispatch_scene_enter("GameScene", scene_root);
    lua.dispatch_frame(0.016f);

    MockNode* draw_n = nullptr;
    for (const auto& n : ops_raw->owned_nodes) {
        if (n->tag == "drawnode" && !n->detached) draw_n = n.get();
    }
    ARK_CHECK(draw_n != nullptr);
    // Only Hold, Arc, and the imminent ArcTap appear at the default 120 ms preview.
    ARK_CHECK(draw_n->draw_verts.size() == 3 * 24);

    auto upcoming_arc = solid_arc;
    put_i32(upcoming_arc, GameplaySeams::kLogicNoteStartTimeMsOffset, 1060);
    auto ended_arc = solid_arc;
    put_i32(ended_arc, GameplaySeams::kLogicNoteEndTimeMsOffset, 1000);
    auto coincident_arc = solid_arc;
    const auto note_count = all_notes.size();
    all_notes.insert(all_notes.end(), {upcoming_arc.data(), ended_arc.data(), coincident_arc.data()});
    put_ptr(game_buf, GameplaySeams::kGameNotesVectorBeginOffset, all_notes.data());
    put_ptr(game_buf, GameplaySeams::kGameNotesVectorEndOffset, all_notes.data() + all_notes.size());
    lua.dispatch_frame(0.016f);
    ARK_CHECK(draw_n->draw_verts.size() == 3 * 24);

    arctap[GameplaySeams::kLogicNoteJudgedFlagOffset] = 1;
    lua.dispatch_frame(0.016f);
    ARK_CHECK(draw_n->draw_verts.size() == 2 * 24);
    arctap[GameplaySeams::kLogicNoteJudgedFlagOffset] = 0;
    all_notes.resize(note_count);
    put_ptr(game_buf, GameplaySeams::kGameNotesVectorEndOffset, all_notes.data() + all_notes.size());

    // Verify Lua query & projection APIs directly
    ARK_CHECK(lua.execute_script("demo.hitbox_probe", 40, R"(
        local sx, sy, vis = ark.game.project_world_to_screen(0, 0, 0)
        assert(vis == true and math.abs(sx - 640) < 1 and math.abs(sy - 360) < 1)
        local notes = ark.game.get_active_notes(150, 800, false, true)
        assert(#notes == 4)
        assert(notes[1].kind == "tap" and #notes[1].hitbox_screen == 4 and notes[1].hitbox.plane == "xz")
        assert(notes[4].hitbox.plane == "xy" and notes[4].hitbox.depth == 0)
        assert(notes[4].kind == "arctap" and notes[4].note_id == 4)
        old_scene = ark.game.get_scene()
        assert(old_scene and old_scene.hud == ark.game.get_ui_layer())
        assert(old_scene.track == ark.game.get_track_layer())
        assert(old_scene.root == ark.game.get_scene(old_scene.root).root)
        local cur = assert(ark.scenes.current())
        assert(cur.name == "GameScene" and cur.root == old_scene.root)
    )", &err));

    CustomNoteMetadata custom_tap;
    custom_tap.owner_mod_id = "demo.typed_notes";
    custom_tap.custom_type = "wide_tap";
    custom_tap.hitbox = NoteHitbox{NoteHitboxPlane::GroundXZ, -50, 50, -30, 30, 0};
    note_pipeline.attach_logic_note(tap_note.data(), std::move(custom_tap));
    ARK_CHECK(lua.execute_script("demo.hitbox_probe", 40, R"(
        local note = ark.game.get_active_notes(150, 800)[1]
        assert(note.custom_type == "wide_tap" and note.owner_mod_id == "demo.typed_notes")
        assert(note.hitbox.min_x == -50 and note.hitbox.max_x == 50)
    )", &err));
    const auto custom_notes = gctx.query_active_notes(150, 800);
    ARK_CHECK(custom_notes[0].hitbox_world[0].x == -50 && custom_notes[0].hitbox_world[2].z == 30);
    note_pipeline.forget_logic_note(tap_note.data());

    // Toggle hitbox visualizer off -> next frame clears DrawNode vertices to 0!
    ARK_CHECK(settings.set_mod_option("demo.hitbox_visualizer", "enabled", 0));
    lua.dispatch_frame(0.016f);
    ARK_CHECK(draw_n->draw_verts.empty());

    // Retry enters the new scene before the old scene exits.
    ARK_CHECK(gctx.set_track_lane_mesh("demo.track", near_lane, triangle));
    MockNode* retry_lane_draw = ops_raw->owned_nodes.back().get();
    auto next_scene = scene_buf;
    MockNode* next_hud = ops_raw->alloc_node("UILayer retry");
    put_ptr(next_scene, GameplaySeams::kGameSceneUILayerOffset, next_hud);
    const ArkNodeHandle next_root = bridge.register_scene_root(next_scene.data(), "GameScene");
    gctx.attach_game_scene(next_scene.data());
    gctx.mark_gameplay_entered(next_scene.data());
    ARK_CHECK(!gctx.track_lane_quad(near_lane) && retry_lane_draw->detached);
    ARK_CHECK(gctx.read_track_touches(0, track_touches.data(), track_touches.size()) == 0);
    lua.dispatch_scene_enter("GameScene", next_root);
    lua.dispatch_scene_exit("GameScene", scene_root);
    lua.dispatch_scene_enter("PauseLayer", next_root + 1);
    ARK_CHECK(lua.execute_script("demo.hitbox_probe", 40, R"(
        assert(ark.game.get_scene(old_scene.root) == nil)
        assert(ark.game.get_scene().root ~= old_scene.root)
        assert(not ark.game.set_background("background.png", old_scene.root))
        local cur = assert(ark.scenes.current())
        assert(cur.name == "GameScene" and cur.root ~= old_scene.root)
    )", &err));
    ARK_CHECK(settings.set_mod_option("demo.hitbox_visualizer", "enabled", 1));
    lua.dispatch_frame(0.016f);
    auto next_draw = std::find_if(ops_raw->owned_nodes.begin(), ops_raw->owned_nodes.end(),
        [next_hud](const auto& node) { return node->parent == next_hud && node->tag == "drawnode"; });
    ARK_CHECK(next_draw != ops_raw->owned_nodes.end() && (*next_draw)->draw_verts.size() == 3 * 24);

    lua.dispatch_scene_exit("GameScene", next_root);
    gctx.detach_game_scene(next_scene.data());
    lua.dispatch_scene_enter("SongSelectScene", scene_root);
    ARK_CHECK(lua.execute_script("demo.hitbox_probe", 40, R"(
        local cur = assert(ark.scenes.current())
        assert(cur.name == "SongSelect" and cur.valid == true)
        assert(ark.game.get_scene() == nil)
    )", &err));
    lua.remove_callbacks_for_mod("demo.hitbox_probe");
    ARK_CHECK(!note_pipeline.logic_hitbox(tap_note.data()));
    bridge.cleanup_scene(next_scene.data(), false);
    bridge.cleanup_scene(scene_buf.data(), false);
}

void test_live_chart_mutation_hot_rebuild_and_scroll_speed_decoupling() {
    using namespace ark::core;
    using namespace ark::bindings;
    using namespace ark::runtime;
    using G = GameplaySeams;

    auto mock_ops = std::make_unique<MockNodeOps>();
    auto* ops_raw = mock_ops.get();
    CocosBridge bridge(std::move(mock_ops));
    OnlineSyncIsolator isolator;

    // Prepare mock VFS providing songs/sayonarahatsukoi/2.aff
    const auto tmp_dir = std::filesystem::temp_directory_path() / "ark_m23_chart_test";
    std::filesystem::remove_all(tmp_dir);
    std::filesystem::create_directories(tmp_dir / "songs" / "sayonarahatsukoi");
    {
        std::ofstream ofs(tmp_dir / "songs" / "sayonarahatsukoi" / "2.aff");
        ofs << "AudioOffset:10\n"
               "-\n"
               "timing(0,180.00,4.00);\n"
               "(1000,1);\n"
               "hold(2000,2500,2);\n";
    }
    VirtualFileSystem vfs;
    vfs.mount_file("base_test", 10, "songs/sayonarahatsukoi/2.aff",
                   (tmp_dir / "songs" / "sayonarahatsukoi" / "2.aff").string());
    DummyBinaryImage dummy_img;
    RttiResolver resolver(dummy_img);
    WritableVTableHookBackend hooks;
    ark::core::NativeHookRegistry hook_reg(&dummy_img, &hooks);
    VfsHookService vfs_svc(dummy_img, resolver, hook_reg, vfs);

    // Prepare mock GameScene + GameModel + LogicChart + two LogicTimingEvents
    alignas(16) std::array<uint8_t, G::kGameSceneSizeBytes> scene_buf{};
    alignas(16) std::array<uint8_t, 0x160> game_buf{};
    alignas(16) std::array<uint8_t, 0x120> chart_buf{};
    alignas(16) std::array<uint8_t, 0x30> te0_buf{};
    alignas(16) std::array<uint8_t, 0x30> te1_buf{};

    auto put_ptr = [](uint8_t* base, size_t off, void* p) { std::memcpy(base + off, &p, sizeof(p)); };
    auto put_f32 = [](uint8_t* base, size_t off, float v) { std::memcpy(base + off, &v, sizeof(v)); };
    auto put_i32 = [](uint8_t* base, size_t off, int32_t v) { std::memcpy(base + off, &v, sizeof(v)); };
    auto get_f32 = [](const uint8_t* base, size_t off) { float v = 0.0f; std::memcpy(&v, base + off, sizeof(v)); return v; };

    // LogicTimingEvent 0: t=[0..5000), raw_bpm=180, scroll_factor=4.0 -> eff=720, spb=60/720
    put_i32(te0_buf.data(), G::kLogicTimingEventStartMsOffset, 0);
    put_i32(te0_buf.data(), G::kLogicTimingEventEndMsOffset, 5000);
    put_f32(te0_buf.data(), G::kLogicTimingEventEffBpmOffset, 720.0f);
    put_f32(te0_buf.data(), G::kLogicTimingEventBeatsOffset, 4.0f);
    put_f32(te0_buf.data(), G::kLogicTimingEventRawBpmOffset, 180.0f);
    put_f32(te0_buf.data(), G::kLogicTimingEventSecPerBeatOff, 60.0f / 720.0f);

    // LogicTimingEvent 1: t=[5000..99999), raw_bpm=90, scroll_factor=4.0 -> eff=360, spb=60/360
    put_i32(te1_buf.data(), G::kLogicTimingEventStartMsOffset, 5000);
    put_i32(te1_buf.data(), G::kLogicTimingEventEndMsOffset, 99999);
    put_f32(te1_buf.data(), G::kLogicTimingEventEffBpmOffset, 360.0f);
    put_f32(te1_buf.data(), G::kLogicTimingEventBeatsOffset, 4.0f);
    put_f32(te1_buf.data(), G::kLogicTimingEventRawBpmOffset, 90.0f);
    put_f32(te1_buf.data(), G::kLogicTimingEventSecPerBeatOff, 60.0f / 360.0f);

    std::vector<void*> tg0_events = {te0_buf.data(), te1_buf.data()};
    struct RawVec { void** b; void** e; void** c; };
    RawVec tg0_raw{tg0_events.data(), tg0_events.data() + tg0_events.size(), tg0_events.data() + tg0_events.size()};
    std::vector<void*> all_tgs = {&tg0_raw};
    put_ptr(chart_buf.data(), G::kLogicChartTimingVecsBeginOffset, all_tgs.data());
    put_ptr(chart_buf.data(), G::kLogicChartTimingVecsEndOffset, all_tgs.data() + all_tgs.size());
    put_i32(chart_buf.data(), G::kLogicChartAudioOffsetOffset, 10);
    put_f32(chart_buf.data(), G::kLogicChartTimingDensityOffset, 1.0f);
    put_f32(chart_buf.data(), G::kLogicChartNoteSpeedOffset, 4.0f);
    put_f32(chart_buf.data(), G::kLogicChartScrollFactorOffset, 4.0f); // (4.0 * 180) / 180 = 4.0

    put_ptr(game_buf.data(), G::kGameLogicChartOffset, chart_buf.data());
    put_f32(game_buf.data(), G::kGameCurrentRawBpmOffset, 180.0f);
    put_f32(game_buf.data(), G::kGameCurrentEffectiveBpmOffset, 720.0f);

    put_ptr(scene_buf.data(), G::kGameSceneGameModelOffset, game_buf.data());
    put_ptr(scene_buf.data(), G::kGameSceneLogicChartOffset, chart_buf.data());

    const ArkNodeHandle gs_root = bridge.register_scene_root(scene_buf.data(), "GameScene");
    (void)ops_raw;

    // Catalog entry with bpm_base=180
    CatalogService catalog;
    catalog.set_asset_reader([](std::string_view vpath) -> std::optional<std::string> {
        if (vpath == "songs/packlist") return R"({"packs":[{"id":"base","name_localized":{"en":"Arcaea"}}]})";
        if (vpath == "songs/songlist") {
            return R"({"songs":[{"id":"sayonarahatsukoi","title_localized":{"en":"Sayonara Hatsukoi"},"artist":"REDSHiFT","bpm":"180","bpm_base":180.0,"set":"base","difficulties":[{"ratingClass":2,"rating":7}]}]})";
        }
        return std::nullopt;
    });
    ARK_CHECK(catalog.reload());

    ChartCompilationService pipeline(&isolator);
    pipeline.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
    GameplayContext gctx(&bridge, &isolator);
    gctx.bind_chart_pipeline(&pipeline);
    gctx.bind_vfs(&vfs_svc);
    gctx.set_sandbox_mode(ARK_SANDBOX_STANDARD);
    gctx.attach_game_scene(scene_buf.data(), "sayonarahatsukoi", 2);

    // 1. Direct in-place scroll_speed & bpm_base decoupling (no hot-swap callback yet)
    ARK_CHECK(gctx.chart_revision() == 1);
    ARK_CHECK(!gctx.set_scroll_speed(6.0f).ok); // Blocked in STANDARD mode!
    ARK_CHECK(!gctx.set_bpm_base_override(90.0f).ok);
    ARK_CHECK(!isolator.should_block_online_submit());

    gctx.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
    auto sr1 = gctx.set_scroll_speed(6.0f, 1, scene_buf.data());
    ARK_CHECK(sr1.ok && sr1.revision == 2);
    ARK_CHECK(std::fabs(get_f32(chart_buf.data(), G::kLogicChartNoteSpeedOffset) - 6.0f) < 1e-4f);
    ARK_CHECK(std::fabs(get_f32(chart_buf.data(), G::kLogicChartScrollFactorOffset) - 6.0f) < 1e-4f);
    // Authored raw_bpm MUST remain untouched while effective_bpm & seconds_per_beat scale!
    ARK_CHECK(std::fabs(get_f32(te0_buf.data(), G::kLogicTimingEventRawBpmOffset) - 180.0f) < 1e-4f);
    ARK_CHECK(std::fabs(get_f32(te0_buf.data(), G::kLogicTimingEventEffBpmOffset) - 1080.0f) < 1e-3f);
    ARK_CHECK(std::fabs(get_f32(te0_buf.data(), G::kLogicTimingEventSecPerBeatOff) - (60.0f / 1080.0f)) < 1e-5f);
    ARK_CHECK(std::fabs(get_f32(te1_buf.data(), G::kLogicTimingEventRawBpmOffset) - 90.0f) < 1e-4f);
    ARK_CHECK(std::fabs(get_f32(te1_buf.data(), G::kLogicTimingEventEffBpmOffset) - 540.0f) < 1e-3f);
    ARK_CHECK(std::fabs(get_f32(game_buf.data(), G::kGameCurrentEffectiveBpmOffset) - 1080.0f) < 1e-3f);
    ARK_CHECK(isolator.should_block_online_submit());

    // Override bpm_base to 90 -> doubles scrollFactor to 12.0 WITHOUT mutating catalog bpm_base!
    auto br1 = gctx.set_bpm_base_override(90.0f, 2, scene_buf.data());
    ARK_CHECK(br1.ok && br1.revision == 3);
    ARK_CHECK(std::fabs(get_f32(chart_buf.data(), G::kLogicChartScrollFactorOffset) - 12.0f) < 1e-4f);
    ARK_CHECK(std::fabs(get_f32(te0_buf.data(), G::kLogicTimingEventEffBpmOffset) - 2160.0f) < 1e-2f);
    ARK_CHECK(std::fabs(catalog.get_song("sayonarahatsukoi")->bpm_base - 180.0) < 1e-4);

    // 2. Bind hot-swap callback & test atomic live chart edits via Lua SDK
    int swap_count = 0;
    std::string last_swapped_aff;
    float last_swapped_speed = 0.0f;
    gctx.set_hot_swap_callback([&](void* s, std::string_view aff, float eff_spd, std::string*) -> bool {
        if (s != scene_buf.data()) return false;
        ++swap_count;
        last_swapped_aff = std::string(aff);
        last_swapped_speed = eff_spd;
        return true;
    });
    ARK_CHECK(gctx.has_hot_rebuild_runtime());

    ark::tests::TestLuaBindings sb;
    sb.ui = &bridge;
    sb.gameplay = &gctx;
    sb.catalog = &catalog;
    sb.chart_pipeline = &pipeline;
    sb.sandbox_mode = ARK_SANDBOX_OFFLINE;
    ark::tests::TestLuaHost lua(std::move(sb));
    lua.set_mod_capabilities("m23_mod", ARK_CAP_TIMELINE_CONTROL | ARK_CAP_CUSTOM_CHART);
    lua.set_mod_experimental_apis("m23_mod", true);
    lua.dispatch_scene_enter("GameScene", gs_root);

    std::string err;
    const char* lua_m23 = R"LUA(
        assert(ark.game.has_hot_rebuild() == true)
        local rev0 = ark.game.get_chart_revision()
        assert(rev0 == 3)

        -- Read live doc loaded from VFS
        local doc = ark.game.get_chart_doc()
        assert(doc ~= nil and doc.revision == 3 and doc.audio_offset == 10)
        assert(doc.events[1].source_start == nil) -- a live snapshot has no stable source buffer
        assert(#doc.events == 3)

        -- Verify decoupled scroll timing state via ark.game.get_scroll_speed() & ark.game.get_scene()
        local gsc = assert(ark.game.get_scene())
        assert(gsc.chart.bpm_base == 180.0)
        local spd, factor, raw_bpm = ark.game.get_scroll_speed()
        assert(math.abs(spd - 6.0) < 0.01)
        assert(math.abs(raw_bpm - 180.0) < 0.01)
        assert(factor > 0)

        -- Add a tap note with optimistic concurrency check
        local ok1, r1 = ark.game.add_note({ type = "tap", time_ms = 3200, lane = 4 }, { expected_revision = rev0 })
        assert(ok1 and r1 == 4)

        -- Revision mismatch MUST fail cleanly without mutating!
        local ok_bad, err_bad = ark.game.add_note({ type = "tap", time_ms = 3300, lane = 1 }, { expected_revision = rev0 })
        assert(not ok_bad and tostring(err_bad):find("conflict") ~= nil)
        assert(ark.game.get_chart_revision() == 4)

        -- Atomic batch rollback: op #1 valid, op #2 out-of-range -> ZERO changes committed!
        local ok_rb = ark.game.edit_chart({
            { op = "add", event = { type = "tap", time_ms = 4000, lane = 2 } },
            { op = "remove", index = 999 }
        }, { expected_revision = 4 })
        assert(not ok_rb and ark.game.get_chart_revision() == 4)
        assert(#ark.game.get_chart_doc().events == 4)

        -- Valid atomic batch: set AudioOffset, update tap #4, add an Arc with ArcTap
        local ok2, r2 = ark.game.edit_chart({
            { op = "set_header", key = "AudioOffset", value = "42" },
            { op = "update", index = 4, event = { type = "tap", time_ms = 3250, lane = 3 } },
            { op = "add", event = { type = "arc", time_ms = 4000, end_time_ms = 5000,
                                    x1 = 0.0, x2 = 1.0, y1 = 1.0, y2 = 1.0,
                                    easing = "s", color = 0, fx = "none", is_skyline = true,
                                    arctaps = { 4500 } } }
        }, { expected_revision = 4, root = gsc.root })
        assert(ok2 and r2 == 5)
        local doc2 = ark.game.get_chart_doc()
        assert(doc2.audio_offset == 42 and #doc2.events == 5)
        assert(doc2.events[4].time_ms == 3250 and doc2.events[4].lane == 3)
        assert(doc2.events[5].type == "arc" and doc2.events[5].is_skyline == true and doc2.events[5].arctaps[1] == 4500)

        -- Write decoupled scroll_speed & clear bpm_base override via direct ark.game.* API
        assert(ark.game.set_bpm_base(nil))
        assert(ark.game.set_scroll_speed(5.5))
        assert(ark.game.get_chart_revision() == 7)
        local gsc2 = assert(ark.game.get_scene())
        assert(math.abs(gsc2.chart.bpm_base - 180.0) < 0.01)
        local spd2 = ark.game.get_scroll_speed()
        assert(math.abs(spd2 - 5.5) < 0.01)

        -- Every callback gets an independent view of the same pass.
        local pass, seen = nil, 0
        local pipe = ark.chart_pipeline
        assert(pipe.on_aff_preprocess(function(text, ctx)
            assert(ctx.origin == "rebuild" and ctx.song_id == "sayonarahatsukoi")
            assert(ctx.revision == 7 and ctx.scene_generation == ark.game.get_scene_generation())
            assert(ctx.difficulty == 2 and ctx.parse_mode == nil)
            pass, ctx.song_id = ctx.pass_id, "local edit"
            return text .. "(900,3);\n"
        end, 10) > 0)
        assert(pipe.on_aff_preprocess(function(text, ctx)
            assert(pass and ctx.pass_id == pass and ctx.song_id == "sayonarahatsukoi")
            assert(text:find("(900,3);", 1, true))
            seen = seen + 1
        end, 0) > 0)

        -- Replace whole AFF text cleanly
        local ok3, r3 = ark.game.apply_chart_aff("AudioOffset:0\n-\ntiming(0,200.00,4.00);\n(500,1);\n", { expected_revision = 7 })
        assert(ok3 and r3 == 8 and seen == 1)
        assert(#ark.game.get_chart_doc().events == 2)

        -- Save root handle for stale post-exit test
        _G.saved_root = gsc.root
    )LUA";
    ARK_CHECK(lua.execute_script("m23_mod", 10, lua_m23, &err));
    ARK_CHECK(swap_count == 5); // add_note + edit_chart + clear bpm_base + scroll_speed + apply_chart_aff
    ARK_CHECK(std::fabs(last_swapped_speed - 5.5f) < 1e-4f);
    ARK_CHECK(last_swapped_aff.find("timing(0,200.00,4.00);") != std::string::npos);
    ARK_CHECK(last_swapped_aff.find("(900,3);") != std::string::npos);

    // 3. Stale GameScene root write MUST fail explicitly after GameScene exits!
    lua.dispatch_scene_exit("GameScene", gs_root);
    gctx.detach_game_scene(scene_buf.data());
    bridge.cleanup_scene(scene_buf.data(), false);
    ARK_CHECK(lua.execute_script("m23_mod", 10, R"LUA(
        assert(ark.game.get_scene(_G.saved_root) == nil)
        local ok_stale, err_stale = ark.game.set_scroll_speed(3.0, { root = _G.saved_root })
        assert(not ok_stale and tostring(err_stale):find("Stale") ~= nil)
    )LUA", &err));

    // 4. Verify all 13 M2.3 direct-call hot-rebuild 16-byte signatures against clean libcocos2dcpp.so!
    const std::string so_path = ark::tests::find_baseline_so_path();
    if (!so_path.empty()) {
        OfflineElf64Image bin;
        ARK_CHECK(bin.load(so_path));
        SignatureResolver sig(bin);
        ARK_CHECK(sig.verify_entry(GameplayHotRebuildSignatures::kAffTokenizerParse).has_value());
        ARK_CHECK(sig.verify_entry(GameplayHotRebuildSignatures::kLogicChartCreate).has_value());
        ARK_CHECK(sig.verify_entry(GameplayHotRebuildSignatures::kGameModelCreate).has_value());
        ARK_CHECK(sig.verify_entry(GameplayHotRebuildSignatures::kLayerCtor).has_value());
        ARK_CHECK(sig.verify_entry(GameplayHotRebuildSignatures::kTrackLayerInit).has_value());
        ARK_CHECK(sig.verify_entry(GameplayHotRebuildSignatures::kGameSceneSwapModel).has_value());
        ARK_CHECK(sig.verify_entry(GameplayHotRebuildSignatures::kSongGetDifficulty).has_value());
        ARK_CHECK(sig.verify_entry(GameplayHotRebuildSignatures::kSongGetChartFlag).has_value());
        ARK_CHECK(sig.verify_entry(GameplayHotRebuildSignatures::kSongGetBpmBase).has_value());
        ARK_CHECK(sig.verify_entry(GameplayHotRebuildSignatures::kRefRetain).has_value());
        ARK_CHECK(sig.verify_entry(GameplayHotRebuildSignatures::kRefRelease).has_value());
        ARK_CHECK(sig.verify_entry(GameplayHotRebuildSignatures::kRefAutorelease).has_value());
        ARK_CHECK(sig.verify_entry(GameplayHotRebuildSignatures::kLogicChartGetFloorPosition).has_value());
    } else {
        ARK_NOTE_SKIPPED_BASELINE_SO("test_live_charts:m2_3_hot_rebuild_sigs");
    }

    bridge.cleanup_scene(scene_buf.data(), false);
    std::filesystem::remove_all(tmp_dir);
}


ARK_REGISTER_TEST(gameplay_charts, test_note_pipeline_service_and_rtti_vtables);
ARK_REGISTER_TEST(gameplay_charts, test_camera_projection_logic_chart_and_hitbox_visualizer);
ARK_REGISTER_TEST(gameplay_charts, test_live_chart_mutation_hot_rebuild_and_scroll_speed_decoupling);

} // namespace ark::tests
