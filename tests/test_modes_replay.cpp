#include "support/test_assert.hpp"
#include "support/test_elf.hpp"
#include "support/test_host_fixtures.hpp"
#include "support/test_nodes.hpp"

#include <array>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

#include "ark/core/crc32.hpp"
#include "ark/core/loader.hpp"
#include "ark/core/mod_bus.hpp"
#include "ark/core/rtti_resolver.hpp"
#include "ark_gameplay_api.h"
#include "ark_modes_api.h"
#include "ark_replay_api.h"
#include "chart_pipeline/chart_compilation_service.hpp"
#include "extensions/first_party_extensions.hpp"
#include "game/targets.hpp"
#include "gameplay_service/gameplay_events.hpp"
#include "hook_service/hook_arbitration_service.hpp"
#include "host/runtime_host.hpp"
#include "input_pipeline/advanced_input_service.hpp"
#include "note_pipeline/note_pipeline_service.hpp"
#include "registry_service/registry_service.hpp"
#include "sandbox_service/online_sync_isolator.hpp"
#include "script_host/lua_script_host.hpp"
#include "support/test_dso.hpp"
#include "support/test_lua_host.hpp"
#include "support/test_runtime_config.hpp"
#include "song_select_service/song_select_service.hpp"
#include "storage_service/mod_storage_service.hpp"
#include "ui_service/cocos_bridge.hpp"
#include "storage_service/settings_registry.hpp"

namespace ark::tests {

namespace fs = std::filesystem;

namespace {

ark::runtime::RuntimeHostConfig make_replay_host_config(const fs::path& root, MockNodeOps** out_ops = nullptr) {
    return make_test_runtime_config(root, {
        .with_extensions = true,
        .open_extension_dsos = true,
        .out_ops = out_ops,
    });
}

} // namespace

void test_courses_modifiers_and_real_binary_rtti() {
    using namespace ark::core;
    using namespace ark::runtime;
    using namespace ark::bindings;

    // 1. Verify clean-baseline RTTI & vtable slot counts for all M6.5 Course/Parallel classes
    const std::string so_path = ark::tests::find_baseline_so_path();
    if (!so_path.empty()) {
        OfflineElf64Image elf;
        ARK_CHECK(elf.load(so_path));
        RttiResolver resolver(elf);
        const size_t n = resolver.build_index();
        ARK_CHECK(n >= 900);

        auto check_rtti = [&](std::string_view cls, size_t expected_slots) {
            const auto* info = resolver.find_class(cls);
            ARK_CHECK(info != nullptr);
            ARK_CHECK(info->vfunc_count() == expected_slots);
        };
        check_rtti(CoreTargetNames::kCourseSelectScene, CourseModeSeams::kCourseSelectExpectedSlots);
        check_rtti(CoreTargetNames::kCourseCardNode, CourseModeSeams::kCourseCardExpectedSlots);
        check_rtti(CoreTargetNames::kCourseDetails, 2);
        check_rtti(CoreTargetNames::kCourseGameResultScene, CourseModeSeams::kCourseResultExpectedSlots);
        check_rtti(CoreTargetNames::kOngoingCourseState, 2);
        check_rtti(CoreTargetNames::kParallelEventLayer, CourseModeSeams::kParallelEventExpectedSlots);
        check_rtti(CoreTargetNames::kParallelGameResultScene, CourseModeSeams::kParallelResultExpectedSlots);
    } else {
        ARK_NOTE_SKIPPED_BASELINE_SO("test_modes_replay:m6_5_course_rtti");
    }

    const fs::path tmp_dir = fs::temp_directory_path() / "ark_test_m6_5_modes";
    std::error_code ec;
    fs::remove_all(tmp_dir, ec);
    fs::create_directories(tmp_dir, ec);

    MockNodeOps* mock_ops = nullptr;
    RuntimeHost host;
    const auto summary = host.start(make_replay_host_config(tmp_dir, &mock_ops));
    ARK_CHECK(summary.error.empty() && host.is_started());

    auto& loader = *host.loader();
    auto& bus = loader.mod_bus();
    auto& modules = host.module_registry();
    auto* isolator = modules.service<OnlineSyncIsolator>();
    auto* input_pipe = modules.service<AdvancedInputService>();
    auto* note_pipe = modules.service<NotePipelineService>();
    auto* settings = modules.service<SettingsRegistry>();
    auto* registry = modules.service<RegistryService>();
    auto* song_select = modules.service<SongSelectService>();
    auto* cocos = modules.service<CocosBridge>();
    auto* lua = host.lua_host();
    ARK_CHECK(isolator && input_pipe && note_pipe && settings && registry && song_select && cocos && lua && mock_ops);

    std::string launched_stage_song;
    int32_t launched_stage_diff = -1;
    song_select->set_retry_launcher([&](std::string_view sid, int32_t diff, int32_t, std::string*) -> bool {
        launched_stage_song = std::string(sid);
        launched_stage_diff = diff;
        return true;
    });

    auto set_sandbox = [&](ArkSandboxMode m) {
        modules.notify_sandbox_changed(m);
        lua->set_sandbox_mode(m);
        loader.set_sandbox_mode(m);
    };

    std::string lua_err;
    auto run = [&](std::string_view code, std::string_view mod_id = "my_pack") {
        const bool ok = lua->execute_script(mod_id, 0, code, &lua_err);
        if (!ok) std::cerr << lua_err << '\n';
        return ok;
    };

    // Verify ModBus C-ABI v1.1 export from standalone ark_modes_ext
    ArkModApiExport exp{};
    ARK_CHECK(bus.import_native_api("ark", "modes", ARK_MODES_API_VERSION, &exp));
    const auto* capi = static_cast<const ArkModesAPI*>(exp.api_table);
    ARK_CHECK(capi != nullptr);
    ARK_CHECK(exp.api_version == ARK_MODES_API_VERSION);
    ARK_CHECK(capi->struct_size == sizeof(ArkModesAPI));
    ARK_CHECK(capi->is_ready());

    // 2. Composable Modifier Registry & Conflict/Requires Rules
    ARK_CHECK(!capi->has_gameplay_affecting_modifiers());
    ARK_CHECK(run(R"LUA(
        local mods = ark.modes.list_modifiers()
        assert(#mods >= 7)
    )LUA"));

    // Fail-closed in standard sandbox for gameplay-affecting modifier
    set_sandbox(ARK_SANDBOX_STANDARD);
    ARK_CHECK(!capi->set_modifier_enabled("ark:mirror", true, false));

    set_sandbox(ARK_SANDBOX_OFFLINE);
    ARK_CHECK(run(R"LUA(
        -- Enable Mirror, then try Random (same conflict_group "lane_layout") with reject vs replace
        local ok1 = ark.modes.set_modifier_enabled("ark:mirror", true, false)
        assert(ok1 and ark.modes.is_modifier_enabled("ark:mirror"))

        local ok2 = ark.modes.set_modifier_enabled("ark:random_lanes", true, false)
        assert(not ok2 and ark.modes.is_modifier_enabled("ark:mirror"))

        local ok3, info3 = ark.modes.set_modifier_enabled("ark:random_lanes", true, true)
        assert(ok3 and not ark.modes.is_modifier_enabled("ark:mirror") and ark.modes.is_modifier_enabled("ark:random_lanes"))
        assert(#info3.disabled_conflicts == 1 and info3.disabled_conflicts[1] == "ark:mirror")
    )LUA"));

    const size_t settings_before = settings->item_count();
    ARK_CHECK(run(R"LUA(
        assert(ark.modes.register_modifier({
            id = "my_pack:precision_base",
            name = "Precision Base",
            category = "challenge",
            expose_in_settings = true,
        }))
        assert(ark.modes.register_modifier({
            id = "my_pack:precision_plus",
            name = "Precision Plus",
            category = "challenge",
            requires = { "my_pack:precision_base" },
            conflicts_with = { "ark:autoplay" },
        }))
        -- Cannot enable dependent before requirement
        assert(not ark.modes.set_modifier_enabled("my_pack:precision_plus", true, false))
        assert(ark.modes.set_modifier_enabled("my_pack:precision_base", true, false))
        assert(ark.modes.set_modifier_enabled("my_pack:precision_plus", true, false))
        -- Symmetric conflict: enabling ark:autoplay conflicts with my_pack:precision_plus
        assert(not ark.modes.set_modifier_enabled("ark:autoplay", true, false))
        -- Disabling base transitively disables dependent
        local okd, infod = ark.modes.set_modifier_enabled("my_pack:precision_base", false, false)
        assert(okd and not ark.modes.is_modifier_enabled("my_pack:precision_plus"))
        assert(#infod.disabled_dependents == 1 and infod.disabled_dependents[1] == "my_pack:precision_plus")
        -- Reject NaN/Inf numeric configs (SOP Class E)
        assert(not ark.modes.set_modifier_config("ark:sudden_plus", "ratio", "nan"))
        assert(not ark.modes.set_modifier_config("ark:sudden_plus", "ratio", "1.5"))
        assert(ark.modes.set_modifier_config("ark:sudden_plus", "ratio", "0.45"))
        assert(ark.modes.get_modifier_config("ark:sudden_plus", "ratio") == "0.45")
    )LUA", "my_pack"));
    ARK_CHECK(registry->has("modifier", "my_pack:precision_base"));
    ARK_CHECK(settings->item_count() == settings_before + 1);

    // Verify gameplay runtime application (Autoplay + Strict Timing + Sudden+ RenderTransform + NOT SAVED)
    ARK_CHECK(capi->set_modifier_enabled("ark:autoplay", true, false));
    ARK_CHECK(capi->set_modifier_enabled("ark:strict_timing", true, false));
    ARK_CHECK(capi->set_modifier_enabled("ark:sudden_plus", true, false));

    isolator->begin_gameplay_session("sayonarahatsukoi");
    MockNode* fake_game_scene = mock_ops->alloc_node("GameScene");
    const ArkNodeHandle game_root = cocos->register_scene_root(fake_game_scene, "GameScene");
    modules.events().publish(ChartReadyEvent{
        RuntimeChartEvent{fake_game_scene, game_root, "sayonarahatsukoi", 2, 1}});
    ARK_CHECK(isolator->should_force_result_not_saved("sayonarahatsukoi"));
    ARK_CHECK(input_pipe->status().autoplay_active);
    ARK_CHECK(input_pipe->status().timing_override_active);
    ARK_CHECK(note_pipe->has_render_work(nullptr));

    // Verify Sudden+ hides far notes (z < cutoff) and keeps close notes visible
    RenderTransformContext far_ctx{};
    far_ctx.pos_z = -15000.0f;
    note_pipe->dispatch_render_updated(far_ctx);
    ARK_CHECK(far_ctx.hidden && far_ctx.alpha == 0.0f);

    RenderTransformContext near_ctx{};
    near_ctx.pos_z = -2000.0f;
    note_pipe->dispatch_render_updated(near_ctx);
    ARK_CHECK(!near_ctx.hidden && near_ctx.alpha == 1.0f);

    {
        const RuntimeSceneEvent sc{"GameScene", fake_game_scene, game_root, true};
        RuntimeGameExitEvent exit_ev{sc, nullptr, nullptr, nullptr, {}, 2};
        modules.events().publish(SettleGameplayEvent{&exit_ev});
    }
    ARK_CHECK(!input_pipe->status().autoplay_active);
    ARK_CHECK(!input_pipe->status().timing_override_active);
    ARK_CHECK(!note_pipe->has_render_work(nullptr));

    // 3. Custom Offline Course / Medley State Machine + Random Pool + Carryover HP + Persistence
    ARK_CHECK(run(R"LUA(
        local bad_ok = ark.modes.register_course({
            id = "ark:official_hijack",
            stages = { { song_id = "s1", difficulty = 2 } },
        })
        assert(not bad_ok)

        assert(ark.modes.register_course({
            id = "dan_mod:phase_1",
            title = "First Dan",
            badge_label = "DAN-I",
            tier = 1,
            gauge_mode = "carryover",
            initial_hp = 100.0,
            min_hp_clear = 1.0,
            carryover_hp = true,
            min_total_score = 18000000,
            stages = {
                { song_id = "song_a", difficulty = 2 },
                { random_pool = {
                    { song_id = "song_b", difficulty = 2 },
                    { song_id = "song_c", difficulty = 2 },
                    { song_id = "song_d", difficulty = 2 },
                } },
            },
        }))
        _G.course_events = {}
        local sub = ark.modes.on_course_event(function(ev_name, run_tbl)
            table.insert(_G.course_events, ev_name)
        end)
        assert(sub ~= 0)
    )LUA", "dan_mod"));
    ARK_CHECK(registry->has("course", "dan_mod:phase_1"));
    ARK_CHECK(capi->course_count() == 1);

    // Standard sandbox refuses starting custom course
    set_sandbox(ARK_SANDBOX_STANDARD);
    ARK_CHECK(run(R"LUA(
        assert(not ark.modes.start_course("dan_mod:phase_1", { seed = 12345, auto_launch = false }))
    )LUA", "dan_mod"));
    set_sandbox(ARK_SANDBOX_OFFLINE);

    ARK_CHECK(run(R"LUA(
        assert(ark.modes.start_course("dan_mod:phase_1", { seed = 42, auto_launch = false }))
        local r0 = ark.modes.get_active_course()
        assert(r0 and r0.active and r0.stage_index == 0 and r0.stage_count == 2)
        assert(r0.resolved_stages[1].song_id == "song_a")
        assert(r0.resolved_stages[2].song_id ~= "song_a")
        _G.stage2_song = r0.resolved_stages[2].song_id
        _G.stage2_diff = r0.resolved_stages[2].difficulty
    )LUA", "dan_mod"));

    // Stage 1 clear -> carryover HP 78.5
    modules.events().publish(ChartReadyEvent{
        RuntimeChartEvent{fake_game_scene, game_root, "song_a", 2, 2}});
    {
        PlayResultInfo r_stage1{};
        r_stage1.song_id = "song_a";
        r_stage1.difficulty = 2;
        r_stage1.score = 9850000;
        r_stage1.hp = 78.5f;
        r_stage1.combo = 512;
        r_stage1.max_pure = 400;
        r_stage1.pure = 100;
        r_stage1.far = 10;
        r_stage1.lost = 2;
        r_stage1.cleared = true;
        const RuntimeSceneEvent sc{"GameScene", fake_game_scene, game_root, true};
        RuntimeGameExitEvent exit_ev{sc, nullptr, nullptr, &r_stage1, {}, 2};
        modules.events().publish(SettleGameplayEvent{&exit_ev});
    }

    ARK_CHECK(run(R"LUA(
        local r1 = ark.modes.get_active_course()
        assert(r1 and r1.active and r1.stage_index == 1 and r1.awaiting_next_stage)
        assert(math.abs(r1.current_hp - 78.5) < 0.01)
        assert(ark.modes.advance_stage())
    )LUA", "dan_mod"));

    // Read stage 2 song_id via C-ABI snapshot
    ArkCourseRunSnapshot snap2{};
    ARK_CHECK(capi->get_active_course_run(&snap2));
    const std::string st2_song(snap2.current_song_id);
    const int32_t st2_diff = snap2.current_difficulty;

    // Stage 2 clear -> course cleared with badge & persisted progress
    modules.events().publish(ChartReadyEvent{
        RuntimeChartEvent{fake_game_scene, game_root, st2_song, st2_diff, 3}});
    {
        PlayResultInfo r_stage2{};
        r_stage2.song_id = st2_song;
        r_stage2.difficulty = st2_diff;
        r_stage2.score = 9920000;
        r_stage2.hp = 62.0f;
        r_stage2.combo = 640;
        r_stage2.max_pure = 550;
        r_stage2.pure = 90;
        r_stage2.cleared = true;
        const RuntimeSceneEvent sc{"GameScene", fake_game_scene, game_root, true};
        RuntimeGameExitEvent exit_ev{sc, nullptr, nullptr, &r_stage2, {}, 2};
        modules.events().publish(SettleGameplayEvent{&exit_ev});
    }

    ARK_CHECK(run(R"LUA(
        assert(ark.modes.get_active_course() == nil)
        local last = ark.modes.get_last_course()
        assert(last and last.completed and not last.failed)
        assert(last.total_score == 19770000 and last.grade == "EX")
        local prog = ark.modes.get_course_progress("dan_mod:phase_1")
        assert(prog and prog.cleared and prog.attempts == 1)
        assert(prog.best_total_score == 19770000 and prog.badge_earned == "DAN-I")
        assert(#_G.course_events >= 3 and _G.course_events[#_G.course_events] == "course_cleared")
    )LUA", "dan_mod"));

    // 4. CourseSelectScene Overlay & Mod Unload Cleanup
    MockNode* fake_course_scene = mock_ops->alloc_node("CourseSelectScene");
    const ArkNodeHandle cs_root = cocos->register_scene_root(fake_course_scene, "CourseSelectScene");
    modules.events().publish(SceneEnterEvent{RuntimeSceneEvent{"CourseSelectScene", fake_course_scene, cs_root, false}});
    ARK_CHECK(capi->is_course_scene_active());
    ARK_CHECK(run(R"LUA(
        assert(ark.modes.render_course_overlay())
        local pres = ark.modes.get_course_presentation()
        assert(pres.active and pres.visible_courses == 1)
    )LUA", "dan_mod"));

    modules.notify_mod_unload("dan_mod");
    ARK_CHECK(run(R"LUA(
        assert(not ark.modes.get_course_presentation().active)
        assert(#ark.modes.list_courses() == 0)
    )LUA", "dan_mod"));
    ARK_CHECK(!registry->has("course", "dan_mod:phase_1"));

    modules.notify_mod_unload("my_pack");
    ARK_CHECK(run(R"LUA(
        assert(ark.modes.get_modifier("my_pack:precision_base") == nil)
        assert(ark.modes.get_modifier("my_pack:precision_plus") == nil)
    )LUA", "my_pack"));

    host.shutdown();
    fs::remove_all(tmp_dir, ec);
}

void test_replay_recorder_playback_rewind_and_ghost_pace() {
    using namespace ark::core;
    using namespace ark::runtime;

    const fs::path tmp_dir = fs::temp_directory_path() / "ark_test_m6_5_replay";
    std::error_code ec;
    fs::remove_all(tmp_dir, ec);
    fs::create_directories(tmp_dir, ec);

    MockNodeOps* mock_ops = nullptr;
    RuntimeHost host;
    const auto summary = host.start(make_replay_host_config(tmp_dir, &mock_ops));
    ARK_CHECK(summary.error.empty() && host.is_started());

    auto& loader = *host.loader();
    auto& bus = loader.mod_bus();
    auto& modules = host.module_registry();
    auto* isolator = modules.service<OnlineSyncIsolator>();
    auto* input_pipe = modules.service<AdvancedInputService>();
    auto* cocos = modules.service<CocosBridge>();
    auto* chart_pipe = modules.service<ChartCompilationService>();
    ARK_CHECK(isolator && input_pipe && cocos && chart_pipe && mock_ops && host.lua_host());

    auto set_sandbox = [&](ArkSandboxMode m) {
        modules.notify_sandbox_changed(m);
        host.lua_host()->set_sandbox_mode(m);
        loader.set_sandbox_mode(m);
    };
    set_sandbox(ARK_SANDBOX_OFFLINE);

    ArkModApiExport exp{};
    ARK_CHECK(bus.import_native_api("ark", "replay", ARK_REPLAY_API_VERSION, &exp));
    const auto* capi = static_cast<const ArkReplayAPI*>(exp.api_table);
    ARK_CHECK(capi != nullptr && exp.api_version == ARK_REPLAY_API_VERSION && capi->is_ready());

    // 1. Deterministic Recording & Persistence + PB Tracking via standalone C-ABI v1.1 extension
    std::string lua_err;
    auto run = [&](std::string_view code, std::string_view mod_id = "replay_mod") {
        const bool ok = host.lua_host()->execute_script(mod_id, 0, code, &lua_err);
        if (!ok) std::cerr << lua_err << '\n';
        return ok;
    };

    ARK_CHECK(run(R"LUA(
        _G.recorded_count = 0
        _G.rec_listener = ark.replay.on_replay_recorded(function(sum)
            _G.recorded_count = _G.recorded_count + 1
            _G.last_recorded_id = sum.replay_id
        end)
        assert(_G.rec_listener > 0)
        assert(ark.modes.set_modifier_enabled("ark:mirror", true, false))
        assert(ark.replay.start_recording("test_song", 2, 7))
        assert(ark.replay.is_recording())
    )LUA"));

    auto pub_touch = [&](ArkTrackTouchPhase ph, int64_t tid, float x, float y, int32_t t_ms) {
        ArkGameplayTouchSampleEvent tev{};
        tev.phase = ph;
        tev.touch_id = tid;
        tev.design_x = x;
        tev.design_y = y;
        tev.time_ms = t_ms;
        (void)bus.publish_binary("ark", ARK_GAMEPLAY_TOPIC_TOUCH_SAMPLE,
                                 ARK_GAMEPLAY_TAG_TOUCH_SAMPLE, &tev, sizeof(tev));
    };
    pub_touch(ARK_TRACK_TOUCH_BEGIN, 101, 320.0f, 180.0f, 1000);
    pub_touch(ARK_TRACK_TOUCH_MOVE,  101, 325.0f, 185.0f, 1500);
    pub_touch(ARK_TRACK_TOUCH_END,   101, 325.0f, 185.0f, 2000);
    pub_touch(ARK_TRACK_TOUCH_BEGIN, 102, 900.0f, 200.0f, 2500);
    pub_touch(ARK_TRACK_TOUCH_END,   102, 900.0f, 200.0f, 3000);

    auto pub_judge = [&](int32_t t_ms, int32_t note_t, int32_t delta, int32_t jtype,
                         int32_t score, int32_t combo, int32_t mp, int32_t p, float hp,
                         int32_t direction = 0) {
        ArkGameplayNoteJudgedEvent nev{};
        nev.note.hit_time_ms = t_ms;
        nev.note.note_time_ms = note_t;
        nev.note.delta_ms = delta;
        nev.note.judge_type = jtype;
        nev.note.early_late = direction;
        nev.note.mean_delta_ms = -2.5;
        nev.note.unstable_rate = 42.0;
        nev.snapshot.active = 1;
        nev.snapshot.time_ms = t_ms;
        nev.snapshot.score = score;
        nev.snapshot.combo = combo;
        nev.snapshot.max_pure = mp;
        nev.snapshot.pure = p;
        nev.snapshot.hp = hp;
        (void)bus.publish_binary("ark", ARK_GAMEPLAY_TOPIC_NOTE_JUDGED,
                                 ARK_GAMEPLAY_TAG_NOTE_JUDGED, &nev, sizeof(nev));
    };
    pub_judge(1000, 1002, -2, 0, 3000000, 1, 1, 0, 100.0f);
    pub_judge(2000, 2003, -3, 0, 6500000, 2, 2, 0, 100.0f);
    pub_judge(3000, 3000,  0, 1, 9800000, 3, 2, 1,  98.0f);
    pub_judge(3200, 3350, -150, 3, 9800000, 0, 2, 1, 90.0f, 1);
    pub_judge(3600, 3450, 150, 3, 9800000, 0, 2, 1, 85.0f);

    ARK_CHECK(run(R"LUA(
        local sum = assert(ark.replay.stop_recording(true))
        assert(sum.total_score == 9800000)
        assert(sum.ex_score == 5, "expected Arcaea EX score 2*2 + 1 = 5, got " .. tostring(sum.ex_score))
        assert(sum.touch_count == 5 and sum.judge_count == 5)
        assert(sum.chart_revision == 7)
        assert(#sum.active_modifiers == 1 and sum.active_modifiers[1] == "ark:mirror")
        assert(ark.replay.get_pb("test_song", 2) == sum.replay_id)
        assert(_G.recorded_count == 1 and _G.last_recorded_id == sum.replay_id)
        assert(ark.replay.off_replay_recorded(_G.rec_listener))
        local detail = assert(ark.replay.get(sum.replay_id))
        assert(detail.touch_count == 5 and detail.judge_count == 5 and detail.checkpoint_count == 5)
        -- Path traversal rejection
        assert(ark.replay.get("../escape") == nil)
        assert(ark.replay.get("dir/file") == nil)
        assert(ark.replay.get(".hidden") == nil)
        _G.saved_replay_id = sum.replay_id
    )LUA"));

    char pb_id[128]{};
    ARK_CHECK(capi->get_pb_replay_id("test_song", 2, pb_id, sizeof(pb_id)));
    ARK_CHECK(pb_id[0] != '\0');

    // Verify on-disk ARKREP01 binary magic + CRC32 integrity + corrupt tamper rejection in fresh RuntimeHost
    const fs::path rep_file = tmp_dir / "mod_data" / "ark.replay" / (std::string(pb_id) + ".arkrep");
    ARK_CHECK(fs::is_regular_file(rep_file));
    {
        std::ifstream in(rep_file, std::ios::binary);
        std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(in)), {});
        ARK_CHECK(bytes.size() > 16 && std::memcmp(bytes.data(), "ARKREP01", 8) == 0);
        const uint32_t crc =
            static_cast<uint32_t>(bytes[8]) | (static_cast<uint32_t>(bytes[9]) << 8) |
            (static_cast<uint32_t>(bytes[10]) << 16) | (static_cast<uint32_t>(bytes[11]) << 24);
        ARK_CHECK(crc32_compute(bytes.data() + 12, bytes.size() - 12) == crc);

        // Write a tampered copy on disk and confirm standalone extension rejects CRC mismatch!
        bytes.back() ^= 0x55;
        std::ofstream bad_out(tmp_dir / "mod_data" / "ark.replay" / "tampered_rep.arkrep",
                              std::ios::binary | std::ios::trunc);
        bad_out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    }
    ARK_CHECK(run("assert(ark.replay.get('tampered_rep') == nil)"));

    // 2. Offline Replay Playback + M2.2 Backward Rewind + active_touches + Free Camera
    set_sandbox(ARK_SANDBOX_STANDARD);
    ARK_CHECK(run("local ok = ark.replay.start_playback(_G.saved_replay_id, {launch_song=false}); assert(not ok)"));
    set_sandbox(ARK_SANDBOX_OFFLINE);

    isolator->begin_gameplay_session("test_song");
    ARK_CHECK(run(R"LUA(
        assert(ark.modes.set_modifier_enabled("ark:mirror", false, false))
        assert(ark.replay.start_playback(_G.saved_replay_id, {launch_song=false, free_camera=true}))
        assert(not ark.modes.is_modifier_enabled("ark:mirror"))
    )LUA"));
    ARK_CHECK(isolator->should_force_result_not_saved("test_song"));
    ARK_CHECK(isolator->is_playfield_controlled());
    ARK_CHECK(!isolator->allows_playfield_mutation("unrelated.mod"));
    const std::string aff = "AudioOffset:0\n-\ntiming(0,180,4);\n(1000,1);\n";
    std::string processed_aff;
    ARK_CHECK(chart_pipe->run_aff_preprocessors(aff, processed_aff));
    ARK_CHECK(processed_aff.find("(1000,4);") != std::string::npos);
    ARK_CHECK(input_pipe->status().replay_playback_active);
    ARK_CHECK(!input_pipe->status().autoplay_active);

    // Advance to t=1500ms -> finger 101 is held, score checkpoint=3,000,000
    LiveGameplayState pb_live{};
    pb_live.active = true;
    pb_live.time_ms = 1500;
    modules.events().publish(GameplayFrameEvent{&pb_live});
    ARK_CHECK(run(R"LUA(
        local ps = ark.replay.get_playback_state()
        assert(ps.active and ps.free_camera)
        assert(ps.expected_score == 3000000 and ps.expected_combo == 1)
        assert(#ps.active_touches == 1 and ps.active_touches[1].id == 101)
        assert(ark.replay.seek_playback(3200))
        local counts = ark.replay.get_judgement_counts()
        assert(counts.early_lost == 1 and counts.late_lost == 0 and counts.pure == 3)
        assert(ark.replay.get_playback_state().expected_score == 9800000)
        assert(ark.replay.seek_playback(3600))
        assert(ark.replay.get_judgement_counts().late_lost == 1)
        assert(ark.replay.seek_playback(0))
        assert(ark.replay.get_judgement_counts().early_lost == 0)
        assert(ark.replay.get_playback_state().expected_score == 0)
        assert(ark.replay.seek_playback(2000))
        assert(ark.replay.get_playback_state().expected_score == 6500000)
        ark.replay.set_judgement_hud_enabled(false)
        assert(not ark.replay.is_judgement_hud_enabled())
    )LUA"));

    // Advance to t=2600ms -> finger 101 ended, finger 102 held, score checkpoint=6,500,000
    pb_live.time_ms = 2600;
    modules.events().publish(GameplayFrameEvent{&pb_live});
    ARK_CHECK(run(R"LUA(
        local ps = ark.replay.get_playback_state()
        assert(ps.expected_score == 6500000 and ps.expected_combo == 2)
        assert(#ps.active_touches == 1 and ps.active_touches[1].id == 102)
    )LUA"));

    // Rewind backwards to t=1200ms -> cursors & held fingers cleanly re-sync to finger 101!
    ARK_CHECK(run(R"LUA(
        assert(ark.replay.seek_playback(1200))
        local ps = ark.replay.get_playback_state()
        assert(ps.expected_score == 3000000 and ps.expected_combo == 1)
        assert(#ps.active_touches == 1 and ps.active_touches[1].id == 101)
        -- Reject NaN free camera pose & accept finite pose
        local bad_ok = ark.replay.set_free_camera_pose({ rot_x = 0/0 })
        assert(not bad_ok)
        assert(ark.replay.set_free_camera_pose({ pos_x=0, pos_y=50, pos_z=-120, rot_x=15, rot_y=0, rot_z=0 }))
        ark.replay.stop_playback()
        assert(not ark.replay.get_playback_state().active)
    )LUA"));
    ARK_CHECK(!input_pipe->status().replay_playback_active);
    ARK_CHECK(!input_pipe->status().autoplay_active);
    ARK_CHECK(!isolator->is_playfield_controlled());
    ARK_CHECK(!chart_pipe->run_aff_preprocessors(aff, processed_aff));

    // 3. Real-Time Ghost / PB Pace Delta Engine + Auto-PB + HUD + Lua Listener
    MockNode* fake_scene = mock_ops->alloc_node("GameScene");
    const ArkNodeHandle root = cocos->register_scene_root(fake_scene, "GameScene");
    const auto live_nodes_start = mock_ops->owned_nodes.size();
    ARK_CHECK(run(R"LUA(
        ark.replay.set_auto_pb_ghost(true)
        ark.replay.set_ghost_hud_enabled(true)
        ark.replay.set_judgement_hud_enabled(true)
        assert(ark.replay.is_auto_pb_ghost() and ark.replay.is_ghost_hud_enabled())
        _G.ghost_updates = 0
        _G.last_delta = 0
        _G.gl = ark.replay.on_ghost_update(function(p)
            _G.ghost_updates = _G.ghost_updates + 1
            _G.last_delta = p.score_delta
        end)
        assert(_G.gl > 0)
    )LUA", "ghost_mod"));

    modules.events().publish(ChartReadyEvent{RuntimeChartEvent{fake_scene, root, "test_song", 2, 7}});
    ARK_CHECK(run("local gp = ark.replay.get_ghost_pace(); assert(gp.active and gp.ghost_label == 'PB')", "ghost_mod"));

    LiveGameplayState live_ahead{};
    live_ahead.active = true;
    live_ahead.time_ms = 2100;
    live_ahead.score = 6750000; // Ghost at 2000ms was 6,500,000 -> +250,000 ahead
    live_ahead.combo = 2;
    live_ahead.max_pure = 2;
    modules.events().publish(GameplayFrameEvent{&live_ahead});
    for (size_t i = live_nodes_start; i < mock_ops->owned_nodes.size(); ++i) {
        ARK_CHECK(mock_ops->owned_nodes[i]->text.find("Late Lost") == std::string::npos);
    }

    ARK_CHECK(run(R"LUA(
        local p = ark.replay.get_ghost_pace()
        assert(p.active and p.score_delta == 250000 and p.pace_sign == 1 and p.pace_status == "ahead")
        assert(p.ghost_score == 6500000 and p.ex_delta == 0)
        assert(_G.ghost_updates >= 1 and _G.last_delta == 250000)
    )LUA", "ghost_mod"));

    ArkGhostPaceSnapshot cpace{};
    ARK_CHECK(capi->get_ghost_pace(&cpace));
    ARK_CHECK(cpace.active && cpace.score_delta == 250000 && cpace.pace_sign == 1);

    {
        const RuntimeSceneEvent sc{"GameScene", fake_scene, root, true};
        const RuntimeGameExitEvent ge{sc, nullptr, nullptr, nullptr, {}, 2};
        modules.events().publish(GameplayExitEvent{&ge});
    }
    ARK_CHECK(run("assert(not ark.replay.get_ghost_pace().active)", "ghost_mod"));
    auto* settings = modules.service<SettingsRegistry>();
    ARK_CHECK(settings && settings->get_mod_option("ark.replay", "save_not_saved") == 0);
    ARK_CHECK(run("ark.replay.set_auto_record(true)"));
    auto finish_not_saved = [&] {
        modules.events().publish(ChartReadyEvent{RuntimeChartEvent{fake_scene, root, "not_saved_fixture", 2, 1}});
        pub_judge(1000, 1000, 0, 0, 5000000, 1, 1, 0, 100.0f);
        ArkGameplayExitEvent ev{};
        ev.root_node_handle = root;
        ev.has_final_state = 1;
        ev.final_state.finished = 1;
        ev.final_state.score = 5000000;
        ev._pad0 = ARK_GAMEPLAY_EXIT_FLAG_NOT_SAVED;
        (void)bus.publish_binary("ark", ARK_GAMEPLAY_TOPIC_EXIT, ARK_GAMEPLAY_TAG_EXIT, &ev, sizeof(ev));
    };
    finish_not_saved();
    ARK_CHECK(run("assert(#ark.replay.list('not_saved_fixture', 2) == 0)"));
    ARK_CHECK(settings->set_mod_option("ark.replay", "save_not_saved", 1));
    finish_not_saved();
    ARK_CHECK(run(R"LUA(
        local list = ark.replay.list('not_saved_fixture', 2)
        assert(#list == 1 and list[1].not_saved)
        assert(ark.replay.get_pb('not_saved_fixture', 2) == nil)
    )LUA"));
    host.shutdown();

    // Reload from disk in a fresh RuntimeHost instance (PB index & .arkrep persist across restart!)
    {
        RuntimeHost host2;
        const auto s2 = host2.start(make_replay_host_config(tmp_dir));
        ARK_CHECK(s2.error.empty() && host2.is_started());
        std::string err2;
        ARK_CHECK(host2.lua_host()->execute_script("verify.reload", 0,
            std::string("assert(ark.replay.get_pb('test_song', 2) == '") + pb_id + "')\n"
            "assert(#ark.replay.list('test_song', 2) == 1)\n", &err2));

        // Verify ark.replay exposes replays_dir in ModConfig and supports switching / resetting path
        auto* settings2 = host2.module_registry().service<SettingsRegistry>();
        ARK_CHECK(settings2 != nullptr);
        const auto cur_dir = settings2->get_mod_text("ark.replay", "replays_dir");
        ARK_CHECK(cur_dir.has_value() && !cur_dir->empty());
        const fs::path custom_dir = tmp_dir / "custom_replays_dir";
        ARK_CHECK(settings2->set_mod_text("ark.replay", "replays_dir", custom_dir.generic_string()));
        ARK_CHECK(fs::is_directory(custom_dir));
        // Empty custom dir has 0 replays until restored to default
        ARK_CHECK(host2.lua_host()->execute_script("verify.custom_dir", 0,
            "assert(#ark.replay.list('test_song', 2) == 0)\n", &err2));
        // Blank input restores default path and reloads saved PB & replays!
        ARK_CHECK(settings2->set_mod_text("ark.replay", "replays_dir", ""));
        ARK_CHECK(host2.lua_host()->execute_script("verify.restored_dir", 0,
            std::string("assert(ark.replay.get_pb('test_song', 2) == '") + pb_id + "')\n"
            "assert(#ark.replay.list('test_song', 2) == 1)\n", &err2));

        host2.shutdown();
    }

    fs::remove_all(tmp_dir, ec);
}

void test_lua_sdk_course_select_and_sample_mod_e2e() {
    using namespace ark::runtime;

    const fs::path tmp_dir = fs::temp_directory_path() / "ark_test_m6_5_lua";
    std::error_code ec;
    fs::remove_all(tmp_dir, ec);
    fs::create_directories(tmp_dir, ec);

    MockNodeOps* mock_ops = nullptr;
    RuntimeHost host;
    const auto summary = host.start(make_replay_host_config(tmp_dir, &mock_ops));
    ARK_CHECK(summary.error.empty() && host.is_started());

    auto& modules = host.module_registry();
    auto& loader = *host.loader();
    auto* cocos = modules.service<CocosBridge>();
    auto* lua = host.lua_host();
    ARK_CHECK(cocos && lua && mock_ops);

    modules.notify_sandbox_changed(ARK_SANDBOX_OFFLINE);
    lua->set_sandbox_mode(ARK_SANDBOX_OFFLINE);
    loader.set_sandbox_mode(ARK_SANDBOX_OFFLINE);

    // Attach CourseSelectScene & verify ark.CourseSelect + lifetime-bound SceneHandle
    MockNode* fake_cs = mock_ops->alloc_node("CourseSelectScene");
    const ArkNodeHandle cs_root = cocos->register_scene_root(fake_cs, "CourseSelectScene");
    modules.events().publish(SceneEnterEvent{RuntimeSceneEvent{"CourseSelectScene", fake_cs, cs_root, false}});
    modules.events().publish(PostSceneEnterEvent{RuntimeSceneEvent{"CourseSelectScene", fake_cs, cs_root, false}});

    const char* script = R"lua(
        assert(ark.modes.is_ready(), "modes not ready")
        assert(ark.replay.is_ready(), "replay not ready")

        -- Register custom course & verify direct ark.modes.* + ark.scenes.current() APIs
        local ok, err = ark.modes.register_course({
            id = "lua_dan:test_1",
            title = "Lua Test Dan",
            badge_label = "LUA-I",
            tier = 2,
            gauge_mode = "carryover",
            stages = {
                { song_id = "sayonarahatsukoi", difficulty = 2 },
                { random_pool = { { song_id = "fairytale", difficulty = 2 }, { song_id = "vexaria", difficulty = 2 } } },
            },
        })
        assert(ok, "register_course failed: " .. tostring(err))
        assert(ark.modes.select_course("lua_dan:test_1"))
        assert(ark.modes.get_selected_course() == "lua_dan:test_1")
        assert(#ark.modes.list_courses() == 1)

        local ov_ok, ov_err = ark.modes.render_course_overlay({ width = 760, height = 420 })
        assert(ov_ok, "render_course_overlay failed: " .. tostring(ov_err))
        local pr = ark.modes.get_course_presentation()
        assert(pr and pr.active and pr.visible_courses == 1)

        local cur = ark.scenes.current()
        assert(cur and cur.valid and cur.name == "CourseSelect")
        _G.cs_root = cur.root

        -- Custom modifier + conflict replacement
        assert(ark.modes.register_modifier({
            id = "lua_dan:hard_vision",
            name = "Hard Vision",
            category = "visual",
            affects_gameplay = true,
            conflict_group = "visibility",
            expose_in_settings = true,
        }))
        local m1, info1 = ark.modes.set_modifier_enabled("ark:sudden_plus", true, false)
        assert(m1 and type(info1) == "table")
        local m2, err2 = ark.modes.set_modifier_enabled("lua_dan:hard_vision", true, false)
        assert(not m2 and type(err2) == "string")
        local m3, info3 = ark.modes.set_modifier_enabled("lua_dan:hard_vision", true, true)
        assert(m3 and #info3.disabled_conflicts == 1 and info3.disabled_conflicts[1] == "ark:sudden_plus")

        -- Start course & check active run
        local sc_ok, sc_err = ark.modes.start_course("lua_dan:test_1", { seed = 99, auto_launch = false })
        assert(sc_ok, "start_course failed: " .. tostring(sc_err))
        local run = ark.modes.get_active_course()
        assert(run and run.active and run.stage_count == 2)
        assert(ark.modes.abort_course("done_test"))

        -- Replay & Ghost Lua API (served strictly by standalone ark_replay_ext via C-ABI v1.1)
        ark.replay.set_auto_record(true)
        assert(ark.replay.is_auto_record())
        assert(ark.replay.start_recording("sayonarahatsukoi", 2, 1))
        assert(ark.replay.is_recording())
        local rec_sum = ark.replay.stop_recording(true)
        assert(rec_sum and rec_sum.song_id == "sayonarahatsukoi")
        assert(ark.replay.get_pb("sayonarahatsukoi", 2) == rec_sum.replay_id)
        local g_ok = ark.replay.load_ghost(rec_sum.replay_id, "TEST-PB")
        assert(g_ok)
        assert(ark.replay.get_ghost_pace().active)
        ark.replay.clear_ghost()
    )lua";

    std::string lua_err;
    if (!lua->execute_script("lua_dan", 0, script, &lua_err)) {
        std::cerr << lua_err << '\n';
        ARK_CHECK(false);
    }

    // Exit CourseSelectScene -> captured lifetime-bound handle must invalidate & refuse writes!
    modules.events().publish(SceneExitPreEvent{RuntimeSceneEvent{"CourseSelectScene", fake_cs, cs_root, false}});
    modules.events().publish(SceneExitEvent{RuntimeSceneEvent{"CourseSelectScene", fake_cs, cs_root, false}});
    cocos->cleanup_scene(fake_cs, true);

    const char* stale_check = R"lua(
        assert(ark.scenes.of(_G.cs_root) == nil)
        assert(not ark.modes.set_native_course_ui_hidden(true))
    )lua";
    ARK_CHECK(lua->execute_script("lua_dan", 0, stale_check, &lua_err));

    // Execute showcase fixture mod `tests/fixtures/mods/course_replay_mod/main.lua` end-to-end
    const fs::path sample_path = fs::path("tests/fixtures/mods/course_replay_mod/main.lua");
    if (fs::exists(sample_path)) {
        if (!lua->execute_file("ark.course_replay_demo", 0, sample_path.string(), &lua_err)) {
            std::cerr << lua_err << '\n';
            ARK_CHECK(false);
        }
        ArkModApiExport mexp{};
        ARK_CHECK(loader.mod_bus().import_native_api("ark", "modes", ARK_MODES_API_VERSION, &mexp));
        const auto* mapi = static_cast<const ArkModesAPI*>(mexp.api_table);
        ARK_CHECK(mapi && mapi->course_count() > 0);
    }

    host.shutdown();
    fs::remove_all(tmp_dir, ec);
}


void test_modifiers_aff_skyflip_sudden_and_replay_manager_ui() {
    using namespace ark::core;
    using namespace ark::runtime;

    const fs::path tmp_dir = fs::temp_directory_path() / "ark_test_modifiers_and_replay_ui";
    std::error_code ec;
    fs::remove_all(tmp_dir, ec);
    fs::create_directories(tmp_dir, ec);

    MockNodeOps* mock_ops = nullptr;
    RuntimeHost host;
    const auto summary = host.start(make_replay_host_config(tmp_dir, &mock_ops));
    ARK_CHECK(summary.error.empty() && host.is_started());

    auto& loader = *host.loader();
    auto& modules = host.module_registry();
    auto* chart_pipe = modules.service<ChartCompilationService>();
    auto* note_pipe = modules.service<NotePipelineService>();
    auto* input_pipe = modules.service<AdvancedInputService>();
    auto* settings = modules.service<SettingsRegistry>();
    auto* cocos = modules.service<CocosBridge>();
    auto* lua = host.lua_host();
    ARK_CHECK(chart_pipe && note_pipe && input_pipe && settings && cocos && lua);

    ArkModApiExport modes_exp{};
    ARK_CHECK(loader.mod_bus().import_native_api(ARK_MODES_API_MOD_ID, ARK_MODES_API_NAME,
                                                 ARK_MODES_API_VERSION, &modes_exp));
    const auto* modes_api = static_cast<const ArkModesAPI*>(modes_exp.api_table);
    ARK_CHECK(modes_api != nullptr);

    ArkModApiExport replay_exp{};
    ARK_CHECK(loader.mod_bus().import_native_api(ARK_REPLAY_API_MOD_ID, ARK_REPLAY_API_NAME,
                                                 ARK_REPLAY_API_VERSION, &replay_exp));
    const auto* replay_api = static_cast<const ArkReplayAPI*>(replay_exp.api_table);
    ARK_CHECK(replay_api != nullptr);

    modules.notify_sandbox_changed(ARK_SANDBOX_OFFLINE);
    lua->set_sandbox_mode(ARK_SANDBOX_OFFLINE);
    loader.set_sandbox_mode(ARK_SANDBOX_OFFLINE);

    static constexpr const char* kSampleAff =
        "AudioOffset:0\n"
        "-\n"
        "timing(0,180.00,4.00);\n"
        "(1000,1);\n"
        "(1000,2);\n"
        "(1200,3);\n"
        "hold(1500,2200,1);\n"
        "(1800,4);\n"
        "arc(2000,3000,0.00,1.00,s,1.00,0.00,0,none,false);\n"
        "arc(3000,4000,0.25,0.75,s,1.00,1.00,0,none,true)[arctap(3500)];\n";

    // 1. Mirror transforms ground lanes (1<->4, 2<->3), solid arc X & color (0<->1), skyline X only
    ARK_CHECK(modes_api->set_modifier_enabled("ark:mirror", true, true));
    ARK_CHECK(chart_pipe->has_aff_preprocessors());
    std::string mirrored;
    ARK_CHECK(chart_pipe->run_aff_preprocessors(kSampleAff, mirrored));
    ARK_CHECK(mirrored.find("(1000,4);") != std::string::npos);
    ARK_CHECK(mirrored.find("(1000,3);") != std::string::npos);
    ARK_CHECK(mirrored.find("(1200,2);") != std::string::npos);
    ARK_CHECK(mirrored.find("hold(1500,2200,4);") != std::string::npos);
    ARK_CHECK(mirrored.find("(1800,1);") != std::string::npos);
    ARK_CHECK(mirrored.find("arc(2000,3000,1.00,0.00,s,1.00,0.00,1,none,false);") != std::string::npos);
    ARK_CHECK(mirrored.find("arc(3000,4000,0.75,0.25,s,1.00,1.00,0,none,true)[arctap(3500)];") != std::string::npos);

    // 2. Random Lanes deterministically permutes lanes 1..4 to a non-identity permutation
    ARK_CHECK(modes_api->set_modifier_enabled("ark:random_lanes", true, true));
    std::string rand1, rand2;
    ARK_CHECK(chart_pipe->run_aff_preprocessors(kSampleAff, rand1));
    ARK_CHECK(chart_pipe->run_aff_preprocessors(kSampleAff, rand2));
    ARK_CHECK(rand1 == rand2 && rand1 != kSampleAff);
    // Solid arc untouched by Random Lanes
    ARK_CHECK(rand1.find("arc(2000,3000,0.00,1.00,s,1.00,0.00,0,none,false);") != std::string::npos);

    // 3. S-Random avoids simultaneous chord & hold-overlap lane collisions
    ARK_CHECK(modes_api->set_modifier_enabled("ark:s_random", true, true));
    std::string srand_out;
    ARK_CHECK(chart_pipe->run_aff_preprocessors(kSampleAff, srand_out));
    ARK_CHECK(srand_out != kSampleAff);
    // Extract the two notes at t=1000 and verify they landed on different lanes!
    const size_t p1 = srand_out.find("(1000,");
    const size_t p2 = srand_out.find("(1000,", p1 + 6);
    ARK_CHECK(p1 != std::string::npos && p2 != std::string::npos);
    ARK_CHECK(srand_out[p1 + 6] != srand_out[p2 + 6]);
    // Extract hold(1500,2200,L) and tap(1800,M) and verify M != L (no hold overlap!)
    const size_t ph = srand_out.find("hold(1500,2200,");
    const size_t pt = srand_out.find("(1800,");
    ARK_CHECK(ph != std::string::npos && pt != std::string::npos);
    ARK_CHECK(srand_out[ph + 15] != srand_out[pt + 6]);
    ARK_CHECK(modes_api->set_modifier_enabled("ark:s_random", false, false));
    ARK_CHECK(!chart_pipe->has_aff_preprocessors());

    // 4. Sky Flip ("天地翻转") hooks ChartCompilationService sky_ranges for full chart
    ARK_CHECK(!chart_pipe->has_sky_ranges_hooks());
    ARK_CHECK(modes_api->set_modifier_enabled("ark:sky_flip", true, false));
    ARK_CHECK(chart_pipe->has_sky_ranges_hooks());
    const auto ranges = chart_pipe->sky_ranges(ChartPrepareSummary{"dement", 120000});
    ARK_CHECK(ranges.size() == 1u && ranges[0].start_ms == 0 && ranges[0].end_ms > 1000000);
    ARK_CHECK(modes_api->set_modifier_enabled("ark:sky_flip", false, false));
    ARK_CHECK(!chart_pipe->has_sky_ranges_hooks());

    // 5. Calibrated Sudden+ (-8700 far Z) actually hides visible top-half notes (z = -7000) & shows near notes (-2000)
    ARK_CHECK(modes_api->set_modifier_enabled("ark:sudden_plus", true, true));
    MockNode* fake_game_scene = mock_ops->alloc_node("GameScene");
    const ArkNodeHandle game_root = cocos->register_scene_root(fake_game_scene, "GameScene");
    modules.events().publish(ChartReadyEvent{RuntimeChartEvent{fake_game_scene, game_root, "dement", 2, 1}});
    {
        RenderTransformContext top_vis{};
        top_vis.pos_z = -7000.0f; // Inside Arcaea's real [-8700..0] visible lane!
        note_pipe->dispatch_render_updated(top_vis);
        ARK_CHECK(top_vis.hidden && top_vis.alpha == 0.0f);

        RenderTransformContext near_vis{};
        near_vis.pos_z = -2000.0f;
        note_pipe->dispatch_render_updated(near_vis);
        ARK_CHECK(!near_vis.hidden && near_vis.alpha == 1.0f);
    }

    // 6. Calibrated Hidden+ shows top notes (-7000) and hides near notes (-500)
    ARK_CHECK(modes_api->set_modifier_enabled("ark:hidden_plus", true, true));
    {
        RenderTransformContext top_vis{};
        top_vis.pos_z = -7000.0f;
        note_pipe->dispatch_render_updated(top_vis);
        ARK_CHECK(!top_vis.hidden && top_vis.alpha == 1.0f);

        RenderTransformContext near_tap{};
        near_tap.kind = StockNoteKind::Tap;
        near_tap.pos_z = -500.0f;
        note_pipe->dispatch_render_updated(near_tap);
        ARK_CHECK(near_tap.hidden && near_tap.alpha == 0.0f);

        RenderTransformContext near_arc{};
        near_arc.kind = StockNoteKind::Arc;
        near_arc.pos_z = -500.0f;
        note_pipe->dispatch_render_updated(near_arc);
        ARK_CHECK(!near_arc.hidden && near_arc.alpha >= 0.19f && near_arc.alpha <= 0.21f);
    }
    {
        const RuntimeSceneEvent sc{"GameScene", fake_game_scene, game_root, true};
        RuntimeGameExitEvent exit_ev{sc, nullptr, nullptr, nullptr, {}, 2};
        modules.events().publish(SettleGameplayEvent{&exit_ev});
    }

    // 7. Replay Manager Submenu UI + Partner/Skill/Gauge v2 recording & reconstruction + Pause-safe input suppression
    auto* gameplay_ctx = modules.service<GameplayContext>();
    ARK_CHECK(gameplay_ctx != nullptr && input_pipe != nullptr);
    ArkGameplayGaugeContext mock_gc{};
    mock_gc.partner_id = 5;
    mock_gc.scene_gauge_type = 0;
    mock_gc.effective_gauge_type = 2; // Hard gauge (native Arcaea enum: 1=Easy, 2=Hard)
    mock_gc.gauge_visual = 1;
    mock_gc.skill_sealed = 0;
    mock_gc.skill_active = 1;
    mock_gc.valid = 1;
    gameplay_ctx->set_mock_gauge_context_for_test(mock_gc);

    std::string lua_err;
    ARK_CHECK(lua->execute_script("test_rep_mgr", 0, R"LUA(
        assert(ark.replay.start_recording("dement", 2, 1))
        local sum = assert(ark.replay.stop_recording(true))
        _G.test_rep_id = sum.replay_id
    )LUA", &lua_err));
    gameplay_ctx->set_mock_gauge_context_for_test(std::nullopt);

    // Verify faithful replay playback takes exclusive precedence over Autoplay & reproduces Hold drops
    {
        using namespace ark::bindings;
        const auto& b = ResolvedBindings::baseline();
        const auto& gl = b.gameplay;

        // Build mock GameModel + Timeline + 1 Hold note with 2 judge points (tick 0 = Pure, tick 1 = Lost)
        alignas(16) std::array<uint8_t, 512> fake_gm{};
        alignas(16) std::array<uint8_t, 256> fake_tl{};
        alignas(16) std::array<uint8_t, 512> fake_hold{};
        alignas(16) std::array<uint8_t, 64> fake_pos{};
        alignas(16) std::array<uint8_t, 128> jp_buf{};

        auto w_i32 = [](uint8_t* p, size_t off, int32_t v) { std::memcpy(p + off, &v, sizeof(v)); };
        auto w_u8  = [](uint8_t* p, size_t off, uint8_t v) { p[off] = v; };
        auto w_f32 = [](uint8_t* p, size_t off, float v)   { std::memcpy(p + off, &v, sizeof(v)); };
        auto w_ptr = [](uint8_t* p, size_t off, void* v)   { std::memcpy(p + off, &v, sizeof(v)); };

        // Minimal mock IGameplayPort classifying fake_hold as Hold
        struct MockClassifyPort final : public IGameplayPort {
            void* hold_ptr = nullptr;
            bool is_active() const noexcept override { return true; }
            void* active_scene() const noexcept override { return nullptr; }
            bool is_gameplay_thread() const noexcept override { return true; }
            GameplayChartIdentity chart_identity() const override { return {}; }
            bool chart_is_mirrored() const override { return false; }
            NoteKind classify_note(const void* ptr) const noexcept override {
                return (ptr == hold_ptr) ? NoteKind::Hold : NoteKind::Unknown;
            }
            Vec2f win_size() const noexcept override { return {1280.0f, 720.0f}; }
            LiveGameplayState read_state() const override { return {}; }
            int32_t current_time_ms() const override { return 0; }
            float current_hp() const override { return 100.0f; }
            ArkNodeHandle scene_handle() const override { return 0; }
            ArkNodeHandle background_layer_handle() const override { return 0; }
            ArkNodeHandle ui_layer_handle() const override { return 0; }
            ArkNodeHandle hp_bar_handle() const override { return 0; }
            ArkNodeHandle track_layer_handle() const override { return 0; }
            std::optional<ProjectedPoint> project_world_to_screen(float, float, float) const override { return std::nullopt; }
            std::optional<WorldRay> unproject_screen_ray(float, float) const override { return std::nullopt; }
            uint16_t track_camera_mask() const override { return 0; }
            uint64_t register_track_lane(ArkNodeHandle, std::string_view, std::string_view, const ArkTrackLaneSpec&) override { return 0; }
            bool unregister_track_lane(std::string_view, uint64_t) override { return false; }
            bool set_track_lane_mesh(std::string_view, uint64_t, std::span<const ArkTrackMeshVertex>) override { return false; }
            std::optional<ArkTrackLaneHit> pick_track_lane(float, float) const override { return std::nullopt; }
            std::optional<std::array<ArkVec3, 4>> track_lane_quad(uint64_t) const override { return std::nullopt; }
            size_t read_track_touches(uint64_t, ArkTrackTouch*, size_t) const override { return 0; }
            uint64_t register_track_mesh_3d(ArkNodeHandle, std::string_view, std::string_view) override { return 0; }
            bool set_track_mesh_3d(std::string_view, uint64_t, std::span<const ArkTrackMesh3DVertex>) override { return false; }
            bool unregister_track_mesh_3d(std::string_view, uint64_t) override { return false; }
            uint64_t chart_revision() const noexcept override { return 0; }
            ChartEditResult apply_chart_aff(std::string_view, std::optional<int32_t>, uint64_t, void*) override { return {}; }
            bool seek_to_ms(int32_t, bool, bool) override { return false; }
            bool set_hp(float) override { return false; }
            bool add_hp(float) override { return false; }
            bool end_game(bool) override { return false; }
            bool set_no_fail(bool) override { return false; }
            bool is_no_fail() const override { return false; }
            bool quit_to_song_select() override { return false; }
            bool set_judgement_suppressed(bool, bool, bool) override { return false; }
            bool set_not_saved(bool) override { return false; }
            bool set_side(int32_t, std::string_view, std::string_view) override { return false; }
            bool set_background_texture(std::string_view) override { return false; }
            bool set_song_metadata(std::string_view, std::string_view, std::string_view, std::string_view) override { return false; }
            std::optional<std::string> get_hud_text(HudText) const override { return std::nullopt; }
            bool set_hud_text(HudText, std::string_view) override { return false; }
            bool set_hud_jacket(std::string_view) override { return false; }
            std::string hud_jacket_override() const override { return {}; }
            LiveScrollTimingState read_scroll_timing_state() const override { return {}; }
            ChartEditResult set_scroll_speed(float, uint64_t, void*) override { return {}; }
            ChartEditResult set_bpm_base_override(std::optional<float>, uint64_t, void*) override { return {}; }
            void bind_input_delegate(IGameplayInputDelegate*) noexcept override {}
            void set_sandbox_launcher(SandboxLauncherFn) override {}
            void set_blank_sandbox_state_callback(BlankSandboxStateCallback) override {}
            bool queue_pending_launch_options(SandboxLaunchOptions, std::string*) override { return false; }
            void clear_pending_sandbox() override {}
            bool launch_native_game_scene(void*, int32_t, std::string*, bool) override { return false; }
        } mock_gp;
        mock_gp.hold_ptr = fake_hold.data();

        AdvancedInputService local_input(&mock_gp, nullptr, nullptr);
        local_input.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
        // Enable Autoplay at the same time — replay playback MUST take exclusive precedence!
        ARK_CHECK(local_input.set_autoplay("ark.modes", true, 0));

        w_f32(fake_pos.data(), gl.note_pos_lane_offset, 2.0f);
        w_ptr(fake_hold.data(), gl.logic_note_start_pos_offset, fake_pos.data());
        w_i32(fake_hold.data(), gl.logic_note_start_time_ms_offset, 1000);
        w_i32(fake_hold.data(), gl.logic_note_end_time_ms_offset, 1500);
        w_u8(fake_hold.data(), gl.logic_note_active_flag_offset, 1);

        const size_t stride = gl.logic_long_note_judge_pt_stride;
        w_i32(jp_buf.data() + 0 * stride, gl.logic_long_note_judge_pt_time_offset, 1050);
        w_u8(jp_buf.data() + 0 * stride, gl.logic_long_note_judge_pt_judged_offset, 0);
        w_i32(jp_buf.data() + 1 * stride, gl.logic_long_note_judge_pt_time_offset, 1300);
        w_u8(jp_buf.data() + 1 * stride, gl.logic_long_note_judge_pt_judged_offset, 0);
        w_ptr(fake_hold.data(), gl.logic_long_note_judge_pts_begin_offset, jp_buf.data());
        w_ptr(fake_hold.data(), gl.logic_long_note_judge_pts_end_offset, jp_buf.data() + 2 * stride);

        void* notes_arr[1] = {fake_hold.data()};
        w_ptr(fake_gm.data(), gl.game_timeline_offset, fake_tl.data());
        w_ptr(fake_gm.data(), gl.game_notes_vector_begin_offset, notes_arr);
        w_ptr(fake_gm.data(), gl.game_notes_vector_end_offset, notes_arr + 1);

        const auto tl_view = GameModelView(fake_gm.data(), b).timeline();
        tl_view.set_use_override(1);

        // Recorded replay: Hold tick 0 was MaxPure (held), Hold tick 1 was Lost (dropped!)
        ArkReplayJudgeEvent evs[2]{};
        evs[0].time_ms = 1060; evs[0].note_time_ms = 1000; evs[0].judge_type = 0; evs[0].note_kind = 2; evs[0].lane = 2;
        evs[1].time_ms = 1320; evs[1].note_time_ms = 1000; evs[1].judge_type = 3; evs[1].note_kind = 2; evs[1].lane = 2;
        ARK_CHECK(local_input.start_replay_playback("ark.replay", evs, 2, 0));
        ARK_CHECK(local_input.should_suppress_player_gameplay_input());

        // At t=1050ms (tick 0 = Pure): Hold MUST be held!
        tl_view.set_override_ms(1050);
        local_input.on_continuous_update(fake_gm.data());
        ARK_CHECK(fake_hold[gl.logic_long_note_held_flag0_offset] == 1);
        ARK_CHECK(fake_hold[gl.logic_hold_touched_flag_offset] == 1);

        // Mark tick 0 judged -> advance to t=1300ms (tick 1 = Lost): Hold MUST be RELEASED (even though Autoplay is on!)
        w_u8(jp_buf.data() + 0 * stride, gl.logic_long_note_judge_pt_judged_offset, 1);
        tl_view.set_override_ms(1300);
        local_input.on_continuous_update(fake_gm.data());
        ARK_CHECK(fake_hold[gl.logic_long_note_held_flag0_offset] == 0);
        ARK_CHECK(fake_hold[gl.logic_long_note_held_flag1_offset] == 0);
        ARK_CHECK(local_input.stop_replay_playback("ark.replay"));
        ARK_CHECK(!local_input.should_suppress_player_gameplay_input());
    }

    // Opening "replay_manager" dynamically populates "replay_list" with saved replay rows
    ARK_CHECK(settings->trigger_mod_action("ark.replay", "replay_manager"));
    const auto list_rows = settings->mod_item_snapshots_in_submenu("ark.replay", "replay", "replay_list");
    ARK_CHECK(list_rows.size() == 1u);
    ARK_CHECK(list_rows[0].spec.type == SettingControlType::Submenu);
    ARK_CHECK(list_rows[0].spec.target_submenu_id == "replay_detail");
    ARK_CHECK(list_rows[0].spec.title.find("dement") != std::string::npos);
    ARK_CHECK(list_rows[0].spec.title.find("[FTR]") != std::string::npos);

    // Selecting row 0 populates "replay_detail" with metadata (including partner/skill/gauge) + Play / Ghost / Delete
    ARK_CHECK(settings->trigger_mod_action("ark.replay", list_rows[0].spec.id));
    const auto detail_rows = settings->mod_item_snapshots_in_submenu("ark.replay", "replay", "replay_detail");
    ARK_CHECK(detail_rows.size() == 8u);
    bool found_gauge_row = false;
    for (const auto& r : detail_rows) {
        if (r.spec.id == "detail_gauge") {
            found_gauge_row = true;
            ARK_CHECK(r.cur_text == "Hard");
            ARK_CHECK(r.spec.description.find("#5") != std::string::npos);
        }
    }
    ARK_CHECK(found_gauge_row);

    // Playback MUST reconstruct recorded partner/skill/gauge AND keep Cocos2d-x Pause button unblocked!
    ARK_CHECK(lua->execute_script("test_rep_mgr", 0,
        "assert(ark.replay.start_playback(_G.test_rep_id, {launch_song=false, free_camera=false}))", &lua_err));
    ARK_CHECK(!input_pipe->is_game_input_blocked());
    ARK_CHECK(input_pipe->should_suppress_player_gameplay_input());
    const auto armed_gc = gameplay_ctx->active_gauge_override_for_test();
    ARK_CHECK(armed_gc.has_value());
    ARK_CHECK(armed_gc->partner_id == 5 && armed_gc->skill_sealed == 0 &&
              armed_gc->skill_active == 1 && armed_gc->effective_gauge_type == 2);
    replay_api->stop_playback();
    ARK_CHECK(!input_pipe->should_suppress_player_gameplay_input());
    ARK_CHECK(!gameplay_ctx->active_gauge_override_for_test().has_value());

    // Trigger "detail_ghost" -> loads selected replay as active ghost
    ARK_CHECK(settings->trigger_mod_action("ark.replay", "detail_ghost"));
    ArkGhostPaceSnapshot gp{};
    ARK_CHECK(replay_api->get_ghost_pace(&gp) && gp.active);

    // Trigger "detail_delete" -> deletes replay file & refreshes "replay_list" to empty state
    ARK_CHECK(settings->trigger_mod_action("ark.replay", "detail_delete"));
    const auto after_list = settings->mod_item_snapshots_in_submenu("ark.replay", "replay", "replay_list");
    ARK_CHECK(after_list.size() == 1u && after_list[0].spec.id == "replay_list_empty");
    ARK_CHECK(!lua->execute_script("test_rep_mgr", 0, "assert(ark.replay.get(_G.test_rep_id) ~= nil)", &lua_err));

    host.shutdown();
    fs::remove_all(tmp_dir, ec);
}


ARK_REGISTER_TEST(extensions, test_courses_modifiers_and_real_binary_rtti);
void test_replay_persistence_failure_and_retry() {
    using namespace ark::runtime;

    const fs::path root = fs::temp_directory_path() / "ark_test_replay_persistence_retry";
    std::error_code ec;
    fs::remove_all(root, ec);
    const fs::path replays = root / "mod_data" / "ark.replay";
    const fs::path displaced = replays.parent_path() / "displaced";
    const std::string boundary_song(256, 's');
    std::string first_id;
    std::string second_id;

    auto replay_api = [](RuntimeHost& host) -> const ArkReplayAPI* {
        ArkModApiExport exp{};
        return host.loader()->mod_bus().import_native_api("ark", "replay", ARK_REPLAY_API_VERSION, &exp)
            ? static_cast<const ArkReplayAPI*>(exp.api_table) : nullptr;
    };

    {
        RuntimeHost host;
        ARK_CHECK(host.start(make_replay_host_config(root)).error.empty());
        const auto* api = replay_api(host);
        ARK_CHECK(api);
        std::string lua_error;
        ARK_CHECK(host.lua_host()->execute_script("test.replay", 0, R"LUA(
            local ok, err = ark.replay.start_recording(string.rep('s', 257), 2)
            assert(not ok and err:find('256', 1, true))
            assert(not ark.replay.is_recording())
        )LUA", &lua_error));
        ARK_CHECK(!api->start_recording(std::string(257, 's').c_str(), 2));

        // Verify 128-byte modifier_id limit at recording entry and disk round-trip via ArkModesAPI visitor.
        static std::string g_mock_modifier_id;
        ArkModesAPI mock_modes{};
        mock_modes.api_version = ARK_MODES_API_MODIFIER_VISITOR_VERSION;
        mock_modes.struct_size = sizeof(ArkModesAPI);
        mock_modes.visit_active_modifiers = [](void (*visitor)(const char*, void*), void* ud) {
            if (visitor && !g_mock_modifier_id.empty()) visitor(g_mock_modifier_id.c_str(), ud);
        };
        host.loader()->mod_bus().unexport_native_api(ARK_MODES_API_MOD_ID, ARK_MODES_API_NAME);
        ARK_CHECK(host.loader()->mod_bus().export_native_api(
            ARK_MODES_API_MOD_ID, ARK_MODES_API_NAME, ARK_MODES_API_MODIFIER_VISITOR_VERSION,
            &mock_modes, sizeof(mock_modes)));
        g_mock_modifier_id = std::string(129, 'm');
        ARK_CHECK(host.lua_host()->execute_script("test.replay", 0, R"LUA(
            local mok, merr = ark.replay.start_recording('mod_limit_song', 2)
            assert(not mok and merr:find('128', 1, true))
            assert(not ark.replay.is_recording())
        )LUA", &lua_error));
        g_mock_modifier_id = std::string(128, 'm');
        ARK_CHECK(host.lua_host()->execute_script("test.replay", 0, R"LUA(
            assert(ark.replay.start_recording('mod_128_song', 2))
            local sum128 = assert(ark.replay.stop_recording(true))
            assert(sum128.replay_id ~= nil)
        )LUA", &lua_error));
        g_mock_modifier_id.clear();

        fs::rename(replays, displaced);
        { std::ofstream blocked(replays); blocked << "preserve"; }
        ARK_CHECK(api->start_recording(boundary_song.c_str(), 2));
        char id[128]{};
        ARK_CHECK(!api->stop_and_save_recording(id, sizeof(id)));
        ARK_CHECK(!api->get_pb_replay_id(boundary_song.c_str(), 2, id, sizeof(id)));
        ARK_CHECK(fs::remove(replays));
        fs::rename(displaced, replays);
        ARK_CHECK(api->stop_and_save_recording(id, sizeof(id)));
        first_id = id;
        ARK_CHECK(fs::is_regular_file(replays / (first_id + ".arkrep")));

        const auto pb = replays / "pb_index.dat";
        const auto original_pb = replays / "old_pb.dat";
        fs::rename(pb, original_pb);
        fs::create_directory(pb);
        ARK_CHECK(host.lua_host()->execute_script("test.replay", 0, R"LUA(
            assert(ark.replay.start_recording('index_fail', 2))
            assert(ark.replay.stop_recording(true) == nil)
            assert(ark.replay.get_pb('index_fail', 2) == nil)
            local list = ark.replay.list('index_fail', 2)
            assert(#list == 1)
        )LUA", &lua_error));
        ARK_CHECK(api->get_pb_replay_id(boundary_song.c_str(), 2, id, sizeof(id)));
        ARK_CHECK(first_id == id);
        ARK_CHECK(fs::remove(pb));
        fs::rename(original_pb, pb);
        ARK_CHECK(api->stop_and_save_recording(id, sizeof(id)));
        second_id = id;
        ARK_CHECK(fs::is_regular_file(replays / (second_id + ".arkrep")));
        ARK_CHECK(!api->stop_and_save_recording(id, sizeof(id)));
        host.shutdown();
    }

    RuntimeHost reopened;
    ARK_CHECK(reopened.start(make_replay_host_config(root)).error.empty());
    const auto* api = replay_api(reopened);
    ARK_CHECK(api);
    char id[128]{};
    ARK_CHECK(api->get_pb_replay_id(boundary_song.c_str(), 2, id, sizeof(id)) && first_id == id);
    ARK_CHECK(api->get_pb_replay_id("index_fail", 2, id, sizeof(id)) && second_id == id);
    std::string lua_error;
    ARK_CHECK(reopened.lua_host()->execute_script("test.replay", 0, R"LUA(
        for _, song in ipairs({string.rep('s', 256), 'index_fail', 'mod_128_song'}) do
            local id = assert(ark.replay.get_pb(song, 2))
            local rep = assert(ark.replay.get(id))
            assert(rep.summary.song_id == song)
            if song == 'mod_128_song' then
                assert(rep.summary.active_modifiers[1] == string.rep('m', 128))
            end
        end
    )LUA", &lua_error));
    reopened.shutdown();
    fs::remove_all(root, ec);
}

void test_modes_restore_from_settings_cfg_and_offline_guard() {
    using namespace ark::runtime;

    const fs::path root = fs::temp_directory_path() / "ark_test_modes_restore_ios05";
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(root, ec);

    // Seed settings.cfg as written by Mod Manager UI before ark.modes.dat exists.
    {
        SettingsRegistry seed;
        SettingItemSpec auto_spec{};
        auto_spec.id = "builtin_autoplay";
        auto_spec.owner_mod_id = "ark.modes";
        auto_spec.category = "modifiers";
        auto_spec.title = "Autoplay";
        auto_spec.type = SettingControlType::Toggle;
        auto_spec.options = {"Off", "On"};
        auto_spec.target = SettingTarget::ModConfig;
        ARK_CHECK(seed.register_mod_item(auto_spec));
        SettingItemSpec hidden_spec = auto_spec;
        hidden_spec.id = "builtin_hidden_plus";
        hidden_spec.title = "Hidden+";
        ARK_CHECK(seed.register_mod_item(hidden_spec));
        SettingItemSpec ratio_spec{};
        ratio_spec.id = "visibility_ratio";
        ratio_spec.owner_mod_id = "ark.modes";
        ratio_spec.category = "modifiers";
        ratio_spec.title = "Ratio";
        ratio_spec.type = SettingControlType::Slider;
        ratio_spec.min_value = 0.15f;
        ratio_spec.max_value = 0.80f;
        ratio_spec.default_float = 0.40f;
        ratio_spec.target = SettingTarget::ModConfig;
        ARK_CHECK(seed.register_mod_item(ratio_spec));
        ARK_CHECK(seed.set_mod_option("ark.modes", "builtin_autoplay", 1));
        ARK_CHECK(seed.set_mod_option("ark.modes", "builtin_hidden_plus", 1));
        ARK_CHECK(seed.set_mod_float("ark.modes", "visibility_ratio", 0.55f));
        ARK_CHECK(seed.save_to_file((root / "settings.cfg").string()));
    }

    auto import_modes = [](RuntimeHost& host) -> const ArkModesAPI* {
        ArkModApiExport exp{};
        return host.loader()->mod_bus().import_native_api("ark", "modes", ARK_MODES_API_VERSION, &exp)
            ? static_cast<const ArkModesAPI*>(exp.api_table) : nullptr;
    };

    {
        MockNodeOps* ops = nullptr;
        RuntimeHost host;
        ARK_CHECK(host.start(make_replay_host_config(root, &ops)).error.empty());
        const auto* capi = import_modes(host);
        auto& modules = host.module_registry();
        auto* input_pipe = modules.service<AdvancedInputService>();
        auto* note_pipe = modules.service<NotePipelineService>();
        auto* cocos = modules.service<CocosBridge>();
        ARK_CHECK(capi && input_pipe && note_pipe && cocos && ops);

        // In STANDARD sandbox at startup: modifiers must stay inactive, but ratio config loads from settings.cfg.
        ARK_CHECK(!capi->is_modifier_enabled("ark:autoplay"));
        ARK_CHECK(!capi->is_modifier_enabled("ark:hidden_plus"));
        char ratio_buf[32]{};
        ARK_CHECK(capi->get_modifier_config("ark:hidden_plus", "ratio", ratio_buf, sizeof(ratio_buf)));
        ARK_CHECK(std::fabs(std::strtof(ratio_buf, nullptr) - 0.55f) < 0.01f);

        // Switching STANDARD -> OFFLINE restores persisted toggles from settings.cfg.
        modules.notify_sandbox_changed(ARK_SANDBOX_OFFLINE);
        host.lua_host()->set_sandbox_mode(ARK_SANDBOX_OFFLINE);
        host.loader()->set_sandbox_mode(ARK_SANDBOX_OFFLINE);
        ARK_CHECK(capi->is_modifier_enabled("ark:autoplay"));
        ARK_CHECK(capi->is_modifier_enabled("ark:hidden_plus"));

        // Returning to STANDARD must prevent Hidden+/Sudden+ render transforms during gameplay.
        modules.notify_sandbox_changed(ARK_SANDBOX_STANDARD);
        host.lua_host()->set_sandbox_mode(ARK_SANDBOX_STANDARD);
        host.loader()->set_sandbox_mode(ARK_SANDBOX_STANDARD);
        MockNode* fake_gs = ops->alloc_node("GameScene");
        const ArkNodeHandle gs_root = cocos->register_scene_root(fake_gs, "GameScene");
        modules.events().publish(ChartReadyEvent{
            RuntimeChartEvent{fake_gs, gs_root, "sayonarahatsukoi", 2, 1}});
        ARK_CHECK(!input_pipe->status().autoplay_active);
        ARK_CHECK(!note_pipe->has_render_work(nullptr));
        {
            const RuntimeSceneEvent sc{"GameScene", fake_gs, gs_root, true};
            RuntimeGameExitEvent exit_ev{sc, nullptr, nullptr, nullptr, {}, 2};
            modules.events().publish(SettleGameplayEvent{&exit_ev});
        }

        // Back in OFFLINE: both autoplay and Hidden+ execute in gameplay.
        modules.notify_sandbox_changed(ARK_SANDBOX_OFFLINE);
        host.lua_host()->set_sandbox_mode(ARK_SANDBOX_OFFLINE);
        host.loader()->set_sandbox_mode(ARK_SANDBOX_OFFLINE);
        modules.events().publish(ChartReadyEvent{
            RuntimeChartEvent{fake_gs, gs_root, "sayonarahatsukoi", 2, 2}});
        ARK_CHECK(input_pipe->status().autoplay_active);
        ARK_CHECK(note_pipe->has_render_work(nullptr));

        // Explicit storage state (ark.modes.dat) takes precedence over legacy settings.cfg on next boot.
        auto* storage = modules.service<ModStorageService>();
        ARK_CHECK(storage != nullptr);
        ARK_CHECK(storage->set_bool("ark.modes", "builtin_autoplay", false));
        ARK_CHECK(storage->set_bool("ark.modes", "builtin_hidden_plus", true));
        ARK_CHECK(storage->save_mod("ark.modes"));
        host.shutdown();
    }

    {
        RuntimeHost host;
        ARK_CHECK(host.start(make_replay_host_config(root)).error.empty());
        const auto* capi = import_modes(host);
        ARK_CHECK(capi != nullptr);
        host.module_registry().notify_sandbox_changed(ARK_SANDBOX_OFFLINE);
        host.lua_host()->set_sandbox_mode(ARK_SANDBOX_OFFLINE);
        host.loader()->set_sandbox_mode(ARK_SANDBOX_OFFLINE);
        ARK_CHECK(!capi->is_modifier_enabled("ark:autoplay"));
        ARK_CHECK(capi->is_modifier_enabled("ark:hidden_plus"));
        host.shutdown();
    }

    fs::remove_all(root, ec);
}

void test_modes_hidden_plus_disable_after_overlapping_relaunch() {
    using namespace ark::runtime;

    const fs::path root = fs::temp_directory_path() / "ark_test_modes_hidden_relaunch_ios17";
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(root, ec);

    MockNodeOps* ops = nullptr;
    RuntimeHost host;
    ARK_CHECK(host.start(make_replay_host_config(root, &ops)).error.empty());

    ArkModApiExport exp{};
    ARK_CHECK(host.loader()->mod_bus().import_native_api("ark", "modes", ARK_MODES_API_VERSION, &exp));
    const auto* capi = static_cast<const ArkModesAPI*>(exp.api_table);
    auto& modules = host.module_registry();
    auto* settings = modules.service<SettingsRegistry>();
    auto* note_pipe = modules.service<NotePipelineService>();
    auto* chart_pipe = modules.service<ChartCompilationService>();
    auto* cocos = modules.service<CocosBridge>();
    ARK_CHECK(capi && settings && note_pipe && chart_pipe && cocos && ops);

    modules.notify_sandbox_changed(ARK_SANDBOX_OFFLINE);
    host.lua_host()->set_sandbox_mode(ARK_SANDBOX_OFFLINE);
    host.loader()->set_sandbox_mode(ARK_SANDBOX_OFFLINE);

    // Enable Hidden+ through Mod Config toggle.
    ARK_CHECK(settings->set_mod_option("ark.modes", "builtin_hidden_plus", 1));
    ARK_CHECK(capi->is_modifier_enabled("ark:hidden_plus"));

    // Scene #1 enters gameplay -> registers visibility transform.
    MockNode* gs1 = ops->alloc_node("GameScene");
    const ArkNodeHandle root1 = cocos->register_scene_root(gs1, "GameScene");
    modules.events().publish(ChartReadyEvent{RuntimeChartEvent{gs1, root1, "sayonarahatsukoi", 2, 1}});
    ARK_CHECK(note_pipe->has_render_work(nullptr));

    // Simulate Practice relaunch overlap: Scene #2 enters BEFORE Scene #1 exits.
    MockNode* gs2 = ops->alloc_node("GameScene");
    const ArkNodeHandle root2 = cocos->register_scene_root(gs2, "GameScene");
    modules.events().publish(ChartReadyEvent{RuntimeChartEvent{gs2, root2, "sayonarahatsukoi", 2, 2}});
    ARK_CHECK(note_pipe->has_render_work(nullptr));

    // Delayed exit of Scene #1 must NOT clear Scene #2's active Hidden+ transform.
    {
        const RuntimeSceneEvent sc1{"GameScene", gs1, root1, true};
        RuntimeGameExitEvent exit1{sc1, nullptr, nullptr, nullptr, {}, 2};
        modules.events().publish(SettleGameplayEvent{&exit1});
    }
    ARK_CHECK(note_pipe->has_render_work(nullptr));

    // Scene #2 exits -> zero leaked transforms or opacity hooks remain.
    {
        const RuntimeSceneEvent sc2{"GameScene", gs2, root2, true};
        RuntimeGameExitEvent exit2{sc2, nullptr, nullptr, nullptr, {}, 2};
        modules.events().publish(SettleGameplayEvent{&exit2});
    }
    ARK_CHECK(!note_pipe->has_render_work(nullptr));
    ARK_CHECK(chart_pipe->status().registered_opacity_hooks == 0u);

    // Disable Hidden+ via Mod Config toggle, then enter Scene #3 -> must stay completely off.
    ARK_CHECK(settings->set_mod_option("ark.modes", "builtin_hidden_plus", 0));
    ARK_CHECK(!capi->is_modifier_enabled("ark:hidden_plus"));
    MockNode* gs3 = ops->alloc_node("GameScene");
    const ArkNodeHandle root3 = cocos->register_scene_root(gs3, "GameScene");
    modules.events().publish(ChartReadyEvent{RuntimeChartEvent{gs3, root3, "sayonarahatsukoi", 2, 3}});
    ARK_CHECK(!note_pipe->has_render_work(nullptr));
    ARK_CHECK(chart_pipe->status().registered_opacity_hooks == 0u);

    // Mutual-exclusion conflict sync + "reset_all_modifiers" keep Mod Config UI toggles in sync.
    ARK_CHECK(settings->set_mod_option("ark.modes", "builtin_hidden_plus", 1));
    ARK_CHECK(note_pipe->has_render_work(nullptr));
    ARK_CHECK(settings->set_mod_option("ark.modes", "builtin_sudden_plus", 1));
    ARK_CHECK(!capi->is_modifier_enabled("ark:hidden_plus"));
    ARK_CHECK(capi->is_modifier_enabled("ark:sudden_plus"));
    ARK_CHECK(settings->get_mod_option("ark.modes", "builtin_hidden_plus").value_or(-1) == 0);
    ARK_CHECK(settings->get_mod_option("ark.modes", "builtin_sudden_plus").value_or(-1) == 1);

    ARK_CHECK(settings->trigger_mod_action("ark.modes", "reset_all_modifiers"));
    ARK_CHECK(!capi->is_modifier_enabled("ark:sudden_plus"));
    ARK_CHECK(!note_pipe->has_render_work(nullptr));
    ARK_CHECK(chart_pipe->status().registered_opacity_hooks == 0u);
    ARK_CHECK(settings->get_mod_option("ark.modes", "builtin_sudden_plus").value_or(-1) == 0);

    {
        const RuntimeSceneEvent sc3{"GameScene", gs3, root3, true};
        RuntimeGameExitEvent exit3{sc3, nullptr, nullptr, nullptr, {}, 2};
        modules.events().publish(SettleGameplayEvent{&exit3});
    }

    host.shutdown();
    fs::remove_all(root, ec);
}

ARK_REGISTER_TEST(extensions, test_replay_persistence_failure_and_retry);
ARK_REGISTER_TEST(extensions, test_modes_restore_from_settings_cfg_and_offline_guard);
ARK_REGISTER_TEST(extensions, test_modes_hidden_plus_disable_after_overlapping_relaunch);
ARK_REGISTER_TEST(extensions, test_replay_recorder_playback_rewind_and_ghost_pace);
ARK_REGISTER_TEST(extensions, test_lua_sdk_course_select_and_sample_mod_e2e);
ARK_REGISTER_TEST(extensions, test_modifiers_aff_skyflip_sudden_and_replay_manager_ui);

} // namespace ark::tests
