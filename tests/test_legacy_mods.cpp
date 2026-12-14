#include "support/test_assert.hpp"
#include "support/test_elf.hpp"
#include "support/test_host_fixtures.hpp"
#include "support/test_nodes.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <vector>

#include "ark/core/rtti_resolver.hpp"
#include "chart_pipeline/chart_compilation_service.hpp"
#include "chart_service/aff_carrier_lowering.hpp"
#include "chart_service/aff_document.hpp"
#include "chart_service/catalog_service.hpp"
#include "chart_service/live_catalog_json.hpp"
#include "chart_service/live_catalog_service.hpp"
#include "cocos312/game_string.hpp"
#include "cocos312/node_abi.hpp"
#include "data/json.hpp"
#include "game/targets.hpp"
#include "game/views/cocos_views.hpp"
#include "gameplay_service/gameplay_context.hpp"
#include "graphics_service/graphics_media_service.hpp"
#include "note_pipeline/note_pipeline_service.hpp"
#include "sandbox_service/online_sync_isolator.hpp"
#include "script_host/lua_script_host.hpp"
#include "support/test_lua_host.hpp"
#include "ui_service/cocos_bridge.hpp"
#include "storage_service/settings_registry.hpp"
#include "ui_service/touch_router_service.hpp"

namespace ark::tests {
namespace {

namespace fs = std::filesystem;
using namespace ark::runtime;

std::string source(std::string_view mod_id) {
    for (const fs::path base : {fs::path("examples"), fs::path("tests/fixtures/mods/legacy_20261016")}) {
        const fs::path path = base / mod_id / "main.lua";
        if (fs::is_regular_file(path)) {
            std::ifstream file(path, std::ios::binary);
            std::ostringstream buffer;
            buffer << file.rdbuf();
            return buffer.str();
        }
    }
    return {};
}

void run_script(LuaScriptHost& lua, std::string_view id, std::string_view text) {
    std::string error;
    const bool ok = lua.execute_script(id, 0, text, &error);
    if (!ok) std::cerr << id << ": " << error << '\n';
    ARK_CHECK(ok);
}

void run_with_fixture(LuaScriptHost& lua, std::string_view id, std::string_view before, std::string_view after) {
    const std::string script = source(id);
    ARK_CHECK(!script.empty());
    run_script(lua, id, std::string(before) + "\ndo\n" + script + "\nend\n" + std::string(after));
}

} // namespace

void test_legacy_mods_can_load_independently_and_compose() {
    NotePipelineService notes;
    OnlineSyncIsolator isolation;
    ChartCompilationService chart(&isolation);
    chart.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
    AdvancedInputService input(nullptr, &isolation);
    SettingsRegistry settings;
    NativeMenuService menu(&settings);
    FmodAudioService audio;
    ark::core::VirtualFileSystem vfs;
    GameplayTimingService timing(&audio, &isolation);
    timing.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
    ark::tests::TestLuaBindings bindings;
    bindings.vfs = &vfs;
    bindings.audio = &audio;
    bindings.timing = &timing;
    bindings.notes = &notes;
    bindings.chart_pipeline = &chart;
    bindings.input_pipeline = &input;
    bindings.settings = &settings;
    bindings.native_menu = &menu;
    bindings.sandbox_mode = ARK_SANDBOX_OFFLINE;
    bindings.isolator = &isolation;
    ark::tests::TestLuaHost lua(std::move(bindings));

    constexpr std::string_view ids[]{"ark.ext_notes", "ark.special_challenge", "ark.practice",
                                    "ark.custom_importer", "ark.specialscene_runtime",
                                    "ark.arctap_sfx_patch"};
    lua.set_mod_experimental_apis("ark.ext_notes", true);
    lua.set_mod_experimental_apis("ark.special_challenge", true);
    for (const auto id : ids) {
        const auto script = source(id);
        ARK_CHECK(!script.empty());
        run_script(lua, id, script);
    }

    // Verify ark.arctap_sfx_patch resolves file:///android_asset/songs/... through VFS and falls back cleanly.
    ARK_CHECK(vfs.mount_file("custom_song", 100, "songs/demo/glass.ogg", "/sdcard/custom/demo/glass.ogg"));
    ARK_CHECK(audio.resolve_sfx_path("file:///android_asset/songs/demo/glass.ogg") == "/sdcard/custom/demo/glass.ogg");
    ARK_CHECK(audio.resolve_sfx_path("file:///android_asset/songs/demo/apk_only.ogg") ==
              "file:///android_asset/songs/demo/apk_only.ogg");

    // Verify GameplayTimingService 流速保持 (scroll speed compensation) math & offline gating.
    ARK_CHECK(timing.set_clock_rate(0.5f));
    ARK_CHECK(std::fabs(timing.adjust_chart_scroll_speed(5.0f) - 5.0f) < 1e-4f); // hold OFF
    ARK_CHECK(timing.set_preserve_scroll_speed(true));
    ARK_CHECK(std::fabs(timing.adjust_chart_scroll_speed(5.0f) - 10.0f) < 1e-4f); // 5.0 / 0.5 = 10.0
    timing.set_sandbox_mode(ARK_SANDBOX_STANDARD);
    ARK_CHECK(std::fabs(timing.adjust_chart_scroll_speed(5.0f) - 5.0f) < 1e-4f);
    timing.set_sandbox_mode(ARK_SANDBOX_OFFLINE);

    ARK_CHECK(settings.get_mod_option("ark.practice", "enabled") == 0);
    ARK_CHECK(settings.get_mod_option("ark.custom_importer", "favorite_delete") == 0);
    ARK_CHECK(settings.get_mod_option("ark.special_challenge", "ark.special_challenge.finale") == 0);
    auto flick = notes.dispatch_aff_event({"flick", {"1250", "0.9", "0.1", "0.5", "right"}, 3});
    ARK_CHECK(flick && flick->hitbox && flick->owner_mod_id == "ark.ext_notes");
    ARK_CHECK(flick && flick->custom_type == "flick_right" && flick->timing_ms == 1250);
    ARK_CHECK(!notes.dispatch_aff_event({"flick", {"1250", "0.9", "0.1", "0.5", "up"}, 3}));

    // Verify ArcHold (`hold_id` pairing), designant extended AST mode, and Lua dynamic_area / arctap_span APIs
    ARK_CHECK(chart.is_extended_ast_mode_active());
    auto archold = notes.dispatch_aff_event({"archold", {"1000", "2500", "0.2", "0.8", "0.3", "0.7", "h1"}, 4});
    ARK_CHECK(archold && archold->hitbox && archold->owner_mod_id == "ark.ext_notes");
    ARK_CHECK(archold && archold->custom_type == "archold:h1" && archold->timing_ms == 1000 &&
              archold->end_timing_ms == 2500);
    ARK_CHECK(!notes.dispatch_aff_event({"archold", {"2500", "1000", "0.2", "0.8", "0.3", "0.7"}, 5}));

    if (flick) {
        int native_note = 0;
        int native_scene = 0;
        std::array<void*, 1> pointers{&native_note};
        notes.track_chart_notes(&native_scene, pointers);
        notes.attach_logic_note(&native_note, *flick);
        const auto parts = notes.resolve_components(&native_note, &native_scene, std::nullopt);
        ARK_CHECK(notes.resolve_live_note(parts.handle) == &native_note);
        ARK_CHECK(notes.resolve_owned_note(parts.handle, "ark.ext_notes") == &native_note);
        ARK_CHECK(notes.resolve_owned_note(parts.handle, "ark.special_challenge") == nullptr);
        const std::string rule = "ark.input_pipeline.register_gesture_rule({ note_handle = " +
                                 std::to_string(parts.handle) + ", timing_ms = 1250 })";
        run_script(lua, "ark.ext_notes", "assert(" + rule + " > 0)");
        run_script(lua, "ark.special_challenge", "assert(" + rule + " == 0)");
        input.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
        const std::string dyn_cmd =
            "local dah = ark.input_pipeline.register_dynamic_area(" + std::to_string(parts.handle) +
            ", function(t) return { active = true, plane = 'xy', min_x = -100, max_x = 100, min_v = 0, max_v = 500 } end)\n"
            "assert(dah > 0)\n"
            "assert(ark.input_pipeline.set_arctap_horizontal_span(" + std::to_string(parts.handle) + ", 50.0, 453.0))\n"
            "assert(ark.input_pipeline.unregister(dah))\n";
        run_script(lua, "ark.ext_notes", dyn_cmd);
        input.set_sandbox_mode(ARK_SANDBOX_STANDARD);
        notes.forget_scene_notes(&native_scene);
        ARK_CHECK(notes.resolve_owned_note(parts.handle, "ark.ext_notes") == nullptr);
        ARK_CHECK(notes.resolve_live_note(parts.handle) == nullptr);
    }

    // Verify AdvancedInputService widened ArcTap horizontal probe math, offline gating & span matching
    {
        int fake_arctap = 0;
        float probe = 0.0f;
        ARK_CHECK(!input.match_widened_arctap_probe(100.0f, 0.0f, probe));
        // Standard sandbox must reject widened ArcTap span mutations
        ARK_CHECK(!input.set_arctap_horizontal_span("ark.ext_notes", &fake_arctap, 100.0f, 200.0f));
        input.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
        ARK_CHECK(input.set_arctap_horizontal_span("ark.ext_notes", &fake_arctap, 100.0f, 200.0f));
        ARK_CHECK(isolation.is_force_not_saved());
        // Touch inside [100-200, 100+200] -> probe snaps to target_x (offset 0)
        ARK_CHECK(input.match_widened_arctap_probe(250.0f, 100.0f, probe));
        ARK_CHECK(std::fabs(probe - 100.0f) < 1e-3f);
        // Touch outside right edge (+45px beyond 300) -> probe = target_x + 45 = 145
        ARK_CHECK(input.match_widened_arctap_probe(345.0f, 100.0f, probe));
        ARK_CHECK(std::fabs(probe - 145.0f) < 1e-3f);
        // Unrelated target_x doesn't match
        ARK_CHECK(!input.match_widened_arctap_probe(250.0f, -200.0f, probe));
        input.reset_session_state();
        ARK_CHECK(!input.match_widened_arctap_probe(250.0f, 100.0f, probe));
    }

    ARK_CHECK(isolation.register_protected_song("fixture_local", true));
    ARK_CHECK(isolation.register_protected_song("fixture_other"));
    isolation.begin_gameplay_session("fixture_local");
    ARK_CHECK(!isolation.should_force_result_not_saved("fixture_local"));
    ARK_CHECK(isolation.should_block_online_submit("fixture_local"));
    isolation.mark_session_modified("practice");
    ARK_CHECK(isolation.should_force_result_not_saved("fixture_local"));
    isolation.begin_gameplay_session("fixture_other");
    ARK_CHECK(isolation.should_force_result_not_saved("fixture_other"));

    run_script(lua, "fixture.json", R"LUA(
        local value = assert(ark.json.decode('{"array":[],"nested":[null,"a\\"b"],"text":"中文"}'))
        assert(value.nested[1] == ark.json.null and value.nested[2] == 'a"b')
        local encoded = assert(ark.json.encode(value))
        assert(encoded:find('"array":[]', 1, true))
        assert(ark.json.decode(encoded).text == "中文")
        assert(not ark.json.decode('{}{}'))
        value.cycle = value
        assert(not ark.json.encode(value))
    )LUA");
}

void test_legacy_challenge_and_practice_policies() {
    ark::tests::TestLuaBindings bindings;
    ark::tests::TestLuaHost lua(std::move(bindings));
    run_with_fixture(lua, "ark.special_challenge", R"LUA(
        local real = ark
        local build, sky, enter
        local settings, listeners = {}, {}
        local mode, latched = "offline", 0
        local ark = {
            settings = {
                add_category = function() end,
                add_toggle = function(id, _, _, _, _, value) settings[id] = value end,
                enable_native_page_injection = function() end,
                get_option = function(id) return settings[id] end,
                set_option = function(id, value) settings[id] = value; if listeners[id] then listeners[id](id, value) end end,
                on_change = function(id, fn) listeners[id] = fn end
            },
            chart_pipeline = {
                on_chart_build = function(fn) build = fn end,
                sky_ranges = function(fn) sky = fn end
            },
            audio = {get_length_ms = function(id) assert(id == "fixture_song"); return 300600 end},
            events = {on_scene_enter = function(fn) enter = fn end},
            game = {
                get_not_saved_state = function()
                    return {builders_hooked = 5, online_eligible_hooked = true, normal_submit_hooked = true}
                end,
                set_not_saved = function(value) assert(value); latched = latched + 1 end
            },
            get_sandbox_mode = function() return mode end
        }
    )LUA", R"LUA(
        local data = {song_id = "arghena", duration_ms = 150300, scroll_factor = 5,
            base_timing = {{time_ms = 0, bpm = 120, beats = 4}, {time_ms = 1000, bpm = 180, beats = 3}},
            arc_ranges = {{1900, 2800}}}
        local prefix = "ark.special_challenge."
        assert(build(data) == nil and sky(data) == false)
        ark.settings.set_option(prefix .. "speed", 1)
        local speed = build(data).timing_events
        assert(#speed == 300 and speed[1].speed == 5)
        assert(speed[2].time_ms == 2800 and speed[2].speed == 4.5 and speed[2].bpm == 180)
        ark.settings.set_option(prefix .. "finale", 1)
        assert(settings[prefix .. "speed"] == 0)
        ark.settings.set_option(prefix .. "hidden", 1)
        assert(settings[prefix .. "hidden"] == 0)
        local flip = sky(data)
        assert(flip[1][1] == 34301 and flip[1][2] == 43599)
        local result = build(data)
        assert(result.not_saved and result.lower_hidden.end_z == -8700)
        assert(result.lower_hidden.time_ranges[1][1] == 12700)
        assert(#result.timing_events == 6 and result.timing_events[1].time_ms == 23200)
        data.song_id = "fixture_song"
        local scaled = sky(data)
        assert(scaled[1][1] == 68601 and scaled[1][2] == 87199)
        ark.settings.set_option(prefix .. "finale", 0)
        enter("GameScene")
        assert(latched == 1)
        mode = "standard"
        ark.settings.set_option(prefix .. "flip", 1)
        assert(sky(data) == nil and build(data) == nil)
    )LUA");

    run_with_fixture(lua, "ark.practice", R"LUA(
        local enter, leave, frame, open, confirm
        local count, rate, cutoff, restarts, time = 0, 1, nil, {}, 1000
        local prepared, relaunching = 0, false
        local loop_in_place, allow_prepare = 0, true
        local ark = {
            settings = { add_category = function() end, add_toggle = function() end,
                get_option = function(id) if id == "loop_in_place" then return loop_in_place end; return 1 end,
                enable_native_page_injection = function() end },
            platform = {
                show_input = function(_, _, _, _, _, fn) confirm = fn; return 1 end,
                show_alert = function(_, value) error(value) end
            },
            audio = {get_length_ms = function() return 90000 end},
            game = {
                timeline_ready = function() return true end,
                get_not_saved_state = function()
                    return {builders_hooked = 5, online_eligible_hooked = true, normal_submit_hooked = true}
                end,
                get_chart_time_ms = function() return time end,
                set_not_saved = function(value) assert(value); count = count + 1 end,
                set_clock_rate = function(value) rate = value; return true end,
                set_note_hide_before_ms = function(value) cutoff = value; return true end,
                is_relaunching = function() return relaunching end,
                prepare_segment = function(a, opts)
                    assert(a == 10000 and opts.strict_end_ms == 30000 and opts.lead_real_ms == 3000)
                    if not allow_prepare then return false end
                    prepared = prepared + 1
                    time = a - opts.lead_real_ms * rate
                    return true
                end,
                restart_at = function(value) relaunching = true; restarts[#restarts + 1] = value; return true end
            },
            ui = {add_pause_button = function(_, _, fn) open = fn; return 1 end,
                remove_pause_button = function() end},
            events = {on_scene_enter = function(fn)
                    local previous = enter
                    enter = function(...) if previous then previous(...) end; fn(...) end
                end,
                on_scene_exit = function(fn) leave = fn end, on_frame = function(fn) frame = fn end},
            get_sandbox_mode = function() return "offline" end,
            log = function(level, msg) if level ~= "info" then error(msg) end end,
        }
    )LUA", R"LUA(
        enter("GameScene", 10)
        assert(count == 1 and rate == 1 and cutoff == nil and #restarts == 0)
        open()
        confirm(false, "")
        assert(#restarts == 0)
        confirm(true, "10, 30, 0.75, 1")
        assert(rate == 0.75 and cutoff == 10000 and restarts[1] == 7750)
        frame(0, {})
        assert(prepared == 0)
        relaunching = false -- Preserve the mod's request even if the native guard has expired.
        leave("GameScene", 10)
        assert(rate == 0.75 and cutoff == 10000)
        enter("GameScene", 11)
        frame(0, {})
        assert(prepared == 1 and time == 7750)
        time = 30000
        frame(0, {paused = true})
        assert(#restarts == 1)
        frame(0, {})
        frame(0, {})
        assert(#restarts == 2 and restarts[2] == 7750 and prepared == 1)
        leave("GameScene", 11)
        relaunching = false
        enter("GameScene", 12)
        frame(0, {})
        assert(prepared == 2 and time == 7750)
        loop_in_place = 1
        time = 30000
        frame(0, {})
        assert(#restarts == 2 and prepared == 3 and time == 7750)
        time = 30000
        frame(0, {})
        assert(#restarts == 2 and prepared == 4 and time == 7750)
        allow_prepare = false
        time = 30000
        frame(0, {})
        assert(#restarts == 3 and prepared == 4)
        leave("GameScene", 12)
        relaunching = false
        enter("GameScene", 13)
        allow_prepare = true
        frame(0, {})
        assert(prepared == 5 and time == 7750)
        leave("GameScene", 13)
        assert(rate == 1 and cutoff == nil)
        enter("GameScene", 14)
        open()
        confirm(true, "0, 30, 1, 1")
        assert(restarts[4] == -2999)
    )LUA");

    run_with_fixture(lua, "ark.specialscene_runtime", R"LUA(
        local real = ark
        local enter, frame, leave
        local time, hud, rendered = 0, true, {}
        local spec = '{"version":1,"scenes":[{"id":"fixture","repeatable":1,"replay_conditions":{"all":[]},'
            .. '"on_setup":[{"op":"show_hud","enabled":true}],"events":['
            .. '{"at_ms":1000,"conditions":{"all":[{"field":"combo","op":"ge","value":5}]},'
            .. '"actions":[{"op":"show_hud","enabled":false}]},'
            .. '{"at_ms":2000,"actions":[{"op":"play_video","file":"./video/test.mp4"}]}]}]}'
        local ark = {
            json = real.json, fx = {},
            events = {on_scene_enter = function(fn) enter = fn end, on_frame = function(fn) frame = fn end,
                on_scene_exit = function(fn) leave = fn end},
            get_sandbox_mode = function() return "offline" end,
            vfs = {read_song_text = function(id, name)
                    assert(id == "fixture"); if name == "specialscene.json" then return spec end
                end,
                find_song_asset = function(id, rel)
                    if id == "fixture" and rel == "video/test.mp4" then return "/fixture/video/test.mp4" end
                end},
            game = {get_scene = function(root) return {root = root, chart = {song_id = "fixture"}, state = {}} end,
                get_chart_time_ms = function() return time end, get_state = function() return {} end},
            gfx = {set_hud_visible = function(value) hud = value; return true end,
                clear_screen_shader = function() return true end,
                play_video = function(path, at, root)
                    assert(path == "/fixture/video/test.mp4" and at == 0 and root == 9)
                    rendered[#rendered + 1] = 17; return 17
                end},
            ui = {is_valid = function(value) return value == 17 end,
                remove = function(value) assert(value == 17); rendered = {} end},
            storage = {get_bool = function() return false end, set_bool = function() return true end,
                save = function() return true end},
            log = function(_, text) error(text) end
        }
    )LUA", R"LUA(
        enter("GameScene", 9)
        time = 1100
        frame(0, {combo = 2})
        assert(hud)
        frame(0, {combo = 5})
        assert(not hud)
        time = 2000
        frame(0, {combo = 5})
        assert(#rendered == 1)
        frame(0, {combo = 5})
        assert(#rendered == 1)
        time = 0
        frame(0, {combo = 0})
        assert(hud and #rendered == 0)
        leave("GameScene", 9)
    )LUA");

    // Verify SpecialScene extended transitions (before_start, before_finish, after_result),
    // full condition fields, shader uniform animations, modifier auto-restore, and song/story jumps.
    run_with_fixture(lua, "ark.specialscene_runtime", R"LUA(
        local real = ark
        local enter, frame, leave, before_launch, on_result
        local time, uniforms, mods_on, jumped_song, jumped_story = 0, {}, {}, nil, nil
        local markers = {}
        local spec = '{"version":1,"repeatable":1,'
            .. '"before_start":[{"op":"create_marker","name":"started"}],'
            .. '"on_setup":[{"op":"enable_modifier","id":"ark:mirror"}],'
            .. '"events":[{"at_ms":1000,"actions":[{"op":"animate_shader_uniform","target":"screen",'
            .. '"uniform":"u_blur","from":0.0,"to":10.0,"duration_ms":1000,"easing":"linear"}]}],'
            .. '"before_finish":[{"op":"set_flag","name":"saw_finish","value":true}],'
            .. '"after_result_conditions":{"all":[{"field":"score","op":"ge","value":9500000},'
            .. '{"field":"marker_exists","name":"started","value":true}]},'
            .. '"after_result":[{"op":"jump_song","song_id":"next_song","difficulty":2},'
            .. '{"op":"jump_story","entry_id":"story_ep2"}]}'
        local ark = {
            json = real.json, fx = {},
            events = {on_scene_enter = function(fn) enter = fn end, on_frame = function(fn) frame = fn end,
                on_scene_exit = function(fn) leave = fn end},
            play = {
                on_before_launch = function(fn) before_launch = fn; return 1 end,
                on_result = function(fn) on_result = fn; return 1 end,
                launch = function(sid, diff) jumped_song = sid .. ":" .. tostring(diff); return true end
            },
            story = {
                start_entry = function(eid) jumped_story = eid; return true end
            },
            modes = {
                enable_modifier = function(id) mods_on[id] = true; return true end,
                disable_modifier = function(id) mods_on[id] = nil; return true end
            },
            get_sandbox_mode = function() return "offline" end,
            vfs = {read_song_text = function(id, name)
                    if id == "ext_scene" and name == "specialscene.json" then return spec end
                end,
                find_song_asset = function() return nil end},
            game = {get_scene = function(root) return {root = root, chart = {song_id = "ext_scene", difficulty = 2}, state = {}} end,
                get_chart_time_ms = function() return time end,
                get_state = function() return {finished = true, score = 9800000, hp = 85} end},
            gfx = {
                clear_screen_shader = function() return true end,
                set_shader_float = function(t, u, v) uniforms[t .. ":" .. u] = v; return true end
            },
            ui = {is_valid = function() return false end, remove = function() end},
            storage = {
                get_bool = function(k, def) return markers[k] ~= nil and markers[k] or def end,
                set_bool = function(k, v) markers[k] = v; return true end,
                save = function() return true end
            },
            log = function(_, text) error(text) end
        }
    )LUA", R"LUA(
        before_launch({song_id = "ext_scene", difficulty = 2})
        assert(markers["marker_ext_scene_started"] == true)
        enter("GameScene", 42)
        assert(mods_on["ark:mirror"] == true)
        time = 1000
        frame(0, {combo = 10})
        assert(math.abs((uniforms["screen:u_blur"] or -1) - 0.0) < 1e-4)
        time = 1500
        frame(0, {combo = 15})
        assert(math.abs((uniforms["screen:u_blur"] or -1) - 5.0) < 1e-4)
        time = 2000
        frame(0, {combo = 20})
        assert(math.abs((uniforms["screen:u_blur"] or -1) - 10.0) < 1e-4)
        frame(0, {finished = true, score = 9800000, hp = 85})
        leave("GameScene", 42)
        assert(mods_on["ark:mirror"] == nil)
        on_result({score = 9800000, hp = 85})
        enter("NormalGameResultScene", 99)
        leave("NormalGameResultScene", 99)
        assert(jumped_song == "next_song:2" and jumped_story == "story_ep2")
    )LUA");
}

void test_legacy_import_assets_and_deletion_recovery() {
    const auto nonce = std::chrono::steady_clock::now().time_since_epoch().count();
    const auto root = fs::temp_directory_path() / ("ark_legacy_" + std::to_string(nonce));
    const auto stage = root / "staged" / "tmp_fixture";
    fs::create_directories(stage);
    std::ofstream(stage / "fixture.txt") << "old";

    PlatformBridgeService platform((root / "store").string(), stage.parent_path().string());
    ModStorageService storage((root / "storage").string());
    ark::tests::TestLuaBindings bindings;
    ark::core::VirtualFileSystem vfs;
    bindings.vfs = &vfs;
    bindings.platform_bridge = &platform;
    bindings.storage = &storage;
    ark::tests::TestLuaHost lua(std::move(bindings));
    constexpr std::string_view owner = "ark.custom_importer";
    lua.set_mod_capabilities(owner, ARK_CAP_FILE_IMPORT | ARK_CAP_VFS_OVERLAY);

    const auto record = platform.store_commit(owner, "corrupt", stage.string());
    ARK_CHECK(record.has_value());
    ARK_CHECK(platform.store_verify(owner, "corrupt"));
    if (record) {
        std::ofstream(fs::path(record->root_dir) / "fixture.txt") << "new";
        ARK_CHECK(!platform.store_verify(owner, "corrupt"));
        ARK_CHECK(platform.store_delete(owner, "corrupt"));
    }
    const auto id_path = (root / "local_score_song_ids.dat").string();
    {
        OnlineSyncIsolator first;
        first.set_local_score_ids_path(id_path);
        ARK_CHECK(first.register_protected_song("fixture_existing", true));
    }
    {
        OnlineSyncIsolator reopened;
        reopened.set_local_score_ids_path(id_path);
        ARK_CHECK(reopened.should_exclude_from_cloud_sync("fixture_existing"));
        reopened.set_official_song_ids({"fixture_existing"});
        ARK_CHECK(!reopened.should_exclude_from_cloud_sync("fixture_existing"));
    }

    const auto write_bytes = [](const fs::path& p, const std::vector<uint8_t>& bytes) {
        std::ofstream out(p, std::ios::binary);
        out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    };
    write_bytes(stage / "le.txt", {0xff,0xfe,0x41,0,0x2d,0x4e,0x3d,0xd8,0,0xde});
    write_bytes(stage / "be.txt", {0xfe,0xff,0,0x41,0x4e,0x2d,0xd8,0x3d,0xde,0});
    write_bytes(stage / "odd.txt", {0xff,0xfe,0x41});
    write_bytes(stage / "unpaired.txt", {0xfe,0xff,0xdc,0});
    write_bytes(stage / "truncated.txt", {0xff,0xfe,0,0xd8});
    write_bytes(stage / "nul.txt", {0xff,0xfe,0,0});
    ARK_CHECK(vfs.mount_file(std::string(owner), 1, "songs/custom_text/meta.txt",
                             (stage / "be.txt").generic_string()));
    // Valid OGG Vorbis page + identification header (BOS flag, 2ch, 44100 Hz, framing bit)
    std::vector<uint8_t> valid_ogg(58, 0);
    std::memcpy(valid_ogg.data(), "OggS", 4);
    valid_ogg[5] = 0x02; // BOS (Beginning of Stream) flag
    valid_ogg[26] = 1;   // 1 lacing segment
    valid_ogg[27] = 30;  // 30-byte Vorbis ID packet
    valid_ogg[28] = 0x01;
    std::memcpy(valid_ogg.data() + 29, "vorbis", 6);
    valid_ogg[39] = 2; // channels = 2
    valid_ogg[40] = 0x44; valid_ogg[41] = 0xAC; valid_ogg[42] = 0x00; valid_ogg[43] = 0x00; // 44100 Hz LE
    valid_ogg[57] = 0x01; // Vorbis ID framing bit
    write_bytes(stage / "good.ogg", valid_ogg);
    write_bytes(stage / "bad.ogg", {'N','O','T','_','O','G','G','!','1','2','3','4','5','6','7','8'});
    auto ogg_no_bos = valid_ogg;
    ogg_no_bos[5] = 0x00;
    write_bytes(stage / "no_bos.ogg", ogg_no_bos);
    auto ogg_no_frame = valid_ogg;
    ogg_no_frame[57] = 0x00;
    write_bytes(stage / "no_frame.ogg", ogg_no_frame);

    // Valid PNG (256x256, 8-bit RGBA)
    std::vector<uint8_t> valid_png = {
        0x89,'P','N','G',0x0D,0x0A,0x1A,0x0A,
        0x00,0x00,0x00,0x0D,'I','H','D','R',
        0x00,0x00,0x01,0x00, // width = 256
        0x00,0x00,0x01,0x00, // height = 256
        8, 6, 0, 0, 0, 0, 0, 0, 0
    };
    write_bytes(stage / "good.png", valid_png);
    auto bad_png_interlace = valid_png;
    bad_png_interlace[28] = 7; // invalid interlace method (must be 0 or 1)
    write_bytes(stage / "bad_interlace.png", bad_png_interlace);
    // Valid JPEG (SOI + APP0 + SOF0 512x512 3 comps)
    std::vector<uint8_t> valid_jpg = {
        0xFF,0xD8,
        0xFF,0xE0,0x00,0x06,'J','F','I','F',
        0xFF,0xC0,0x00,0x0B, 8, 0x02,0x00, 0x02,0x00, 3, 1,0x11,0
    };
    write_bytes(stage / "good.jpg", valid_jpg);
    write_bytes(stage / "elf_as.png", {0x7F,'E','L','F',2,1,1,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0});
    write_bytes(stage / "good.mp4", {0x00,0x00,0x00,0x14,'f','t','y','p','i','s','o','m',0,0,0,0,'i','s','o','m'});
    write_bytes(stage / "bad_brand.mp4", {0x00,0x00,0x00,0x14,'f','t','y','p',0x01,0x02,0x03,0x04,0,0,0,0,'i','s','o','m'});

    const auto path = stage.generic_string();
    run_script(lua, owner,
        "local path = [[" + path + "]]\n" + R"LUA(
        assert(ark.platform.import_entries(path)["fixture.txt"] == "file")
        assert(ark.platform.read_import_text(path, "fixture.txt") == "old")
        assert(not ark.platform.read_import_text(path, "../fixture.txt"))
        local unicode = utf8.char(65, 0x4e2d, 0x1f600)
        assert(ark.platform.read_import_text(path, "le.txt") == unicode)
        assert(ark.platform.read_import_text(path, "be.txt") == unicode)
        assert(ark.vfs.read_song_text("custom_text", "meta.txt") == unicode)
        for _, file in ipairs({"odd.txt", "unpaired.txt", "truncated.txt", "nul.txt"}) do
            local value, reason = ark.platform.read_import_text(path, file)
            assert(not value and reason:find("UTF-16", 1, true))
        end
        assert(not ark.platform.import_entries(path .. "/../.."))

        local ogg = assert(ark.platform.validate_import_media(path, "good.ogg", "ogg"))
        assert(ogg.format == "ogg_vorbis" and ogg.channels == 2 and ogg.sample_rate == 44100)
        assert(not ark.platform.validate_import_media(path, "bad.ogg", "ogg"))
        assert(not ark.platform.validate_import_media(path, "no_bos.ogg", "ogg"))
        assert(not ark.platform.validate_import_media(path, "no_frame.ogg", "ogg"))
        local png = assert(ark.platform.validate_import_media(path, "good.png", "image"))
        assert(png.format == "png" and png.width == 256 and png.height == 256)
        assert(not ark.platform.validate_import_media(path, "bad_interlace.png", "image"))
        local jpg = assert(ark.platform.validate_import_media(path, "good.jpg", "image"))
        assert(jpg.format == "jpeg" and jpg.width == 512 and jpg.height == 512)
        assert(not ark.platform.validate_import_media(path, "elf_as.png", "image"))
        assert(not ark.platform.validate_import_media(path, "good.ogg", "image"))
        local mp4 = assert(ark.platform.validate_import_media(path, "good.mp4", "video"))
        assert(mp4.format == "mp4")
        assert(not ark.platform.validate_import_media(path, "bad_brand.mp4", "video"))
        assert(not ark.platform.validate_import_media(path, "../good.ogg", "ogg"))

        local dz = assert(ark.platform.ensure_import_dropzone())
        assert(dz:find("dropzone", 1, true))
    )LUA");

    // Verify non-DEX dropzone import flow with real media header checks (valid song accepted, corrupt OGG rejected)
    const auto dz_dir = root / "staged" / "dropzone";
    fs::create_directories(dz_dir / "valid_drop");
    fs::create_directories(dz_dir / "corrupt_drop");
    std::ofstream(dz_dir / "valid_drop" / "songlist.json")
        << R"({"id":"drop_ok","artist":"a","bpm":"120","bpm_base":120,"title_localized":{"en":"Drop OK"},"difficulties":[{"ratingClass":2,"rating":8},{"ratingClass":3,"rating":10}]})";
    std::ofstream(dz_dir / "valid_drop" / "2.aff") << "AudioOffset:0\n-\ntiming(0,120.00,4.00);\n(1500,2);\n";
    std::ofstream(dz_dir / "valid_drop" / "3.aff") << "AudioOffset:0\n-\ntiming(0,120.00,4.00);\n(1000,4);\n";
    write_bytes(dz_dir / "valid_drop" / "base.ogg", valid_ogg);
    write_bytes(dz_dir / "valid_drop" / "base.png", valid_png);
    write_bytes(dz_dir / "valid_drop" / "3.ogg", valid_ogg);
    write_bytes(dz_dir / "valid_drop" / "3.png", valid_png);
    std::ofstream(dz_dir / "corrupt_drop" / "songlist.json")
        << R"({"id":"drop_bad","artist":"a","bpm":"120","bpm_base":120,"title_localized":{"en":"Drop Bad"},"difficulties":[{"ratingClass":2,"rating":8}]})";
    std::ofstream(dz_dir / "corrupt_drop" / "2.aff") << "AudioOffset:0\n-\ntiming(0,120.00,4.00);\n(1500,2);\n";
    write_bytes(dz_dir / "corrupt_drop" / "base.ogg", {'B','A','D','O','G','G'});
    write_bytes(dz_dir / "corrupt_drop" / "base.png", valid_png);

    run_with_fixture(lua, owner, R"LUA(
        local real = ark
        local callbacks, actions, live_songs, messages = {}, {}, {}, {}
        local ark = {
            settings = {enable_native_page_injection = function() end, add_category = function() end,
                add_action = function(id, _, _, _, fn) actions[id] = fn end},
            events = {on_frame = function(fn) callbacks.frame = fn end},
            catalog = {
                live_status = function()
                    local ids = {}; for k in pairs(live_songs) do ids[#ids + 1] = k end
                    return {catalogue_ready = true, hooks_installed = true, file_utils_hooked = true, custom_songs = ids}
                end,
                hot_register_pack = function() return true end,
                check_official_collisions = function() return {collided = {}} end,
                hot_register_song = function(spec) live_songs[spec.song_id] = spec; return true end,
                hot_unregister_song = function(id) live_songs[id] = nil; return true end,
                purge_custom_scores = function() return true end,
                on_custom_favorite = function() return 1 end,
                refresh_song_list = function() end
            },
            platform = {
                status = function()
                    local st = real.platform.status()
                    st.jni_bridge_available = false
                    return st
                end,
                show_alert = function(_, message) messages[#messages + 1] = message; return 1 end,
                import_entries = real.platform.import_entries,
                read_import_text = real.platform.read_import_text,
                validate_import_media = real.platform.validate_import_media,
                ensure_import_dropzone = real.platform.ensure_import_dropzone,
                extract_zip_secure = real.platform.extract_zip_secure,
                release_import_stage = real.platform.release_import_stage,
                verify_assets = real.platform.verify_assets,
                store_list = real.platform.store_list,
                store_get = real.platform.store_get,
                store_commit = real.platform.store_commit,
                store_delete = real.platform.store_delete
            },
            game = {get_not_saved_state = function()
                return {cloud_filter_active = true, normal_submit_hooked = true, online_eligible_hooked = true}
            end},
            storage = real.storage, json = real.json, aff = real.aff, log = function() end
        }
    )LUA", R"LUA(
        callbacks.frame()
        -- Clicking directory when DEX is unavailable falls back cleanly to dropzone import!
        actions["directory"]()
        assert(live_songs["drop_ok"] ~= nil and live_songs["drop_bad"] == nil)
        local spec = live_songs["drop_ok"]
        assert(spec.declared_class_mask == 12 and spec.aff_files[2] == "2.aff" and spec.aff_files[3] == "3.aff")
        assert(spec.audio_files[3] == "3.ogg" and spec.jacket_files[3] == "3.png")
        assert(#messages >= 1 and messages[#messages]:find("drop_ok", 1, true)
            and messages[#messages]:find("base.ogg", 1, true))
        assert(real.platform.store_delete("ark.custom_importer", "drop_ok"))
    )LUA");

    run_with_fixture(lua, owner, R"LUA(
        local real = ark
        local callbacks, records, actions, commands, opts, mounted_vfs = {}, {}, {}, {}, {}, {}
        local unmounted_scopes, purged_caches = {}, 0
        local files = { ["slst.txt"] = "file", ["base.ogg"] = "file", ["base.png"] = "file", ["4.aff"] = "file" }
        local files_text = { ["slst.txt"] = '{"songs":[{"id":"fixture","artist":"a","bpm":"120",'
            .. '"bpm_base":120,"title_localized":{"en":"Fixture"},"difficulties":[{"ratingClass":4,"rating":12}]}]},',
            ["4.aff"] = "AudioOffset:0\n-\ntiming(0,120.00,4.00);\n(1500,2);"}
        local can_purge, live, registered_pack = false, nil, nil
        local ark = {
            settings = {
                enable_native_page_injection = function() end,
                add_category = function() end,
                add_action = function(id, _, _, _, fn) actions[id] = fn end,
                add_toggle = function(id, _, _, _, _, def) opts[id] = def or 0 end,
                get_option = function(id) return opts[id] or 0 end,
                set_option = function(id, val) opts[id] = val end,
                on_change = function() end
            },
            vfs = {
                mount_file_scoped = function(scope, vp, hp)
                    mounted_vfs[scope] = mounted_vfs[scope] or {}
                    mounted_vfs[scope][vp] = hp
                    return true
                end,
                unmount_scoped = function(scope)
                    mounted_vfs[scope] = nil
                    unmounted_scopes[#unmounted_scopes + 1] = scope
                    return true
                end
            },
            scenes = {
                purge_caches = function() purged_caches = purged_caches + 1; return true end
            },
            events = {on_frame = function(fn) callbacks.frame = fn end},
            catalog = {
                live_status = function() return {catalogue_ready = true, hooks_installed = true,
                    file_utils_hooked = true, custom_songs = live and {live.song_id} or {}} end,
                hot_register_pack = function(spec) registered_pack = spec; return true end,
                check_official_collisions = function() return {collided = {}} end,
                hot_register_song = function(spec) live = spec; return true end,
                hot_unregister_song = function() live = nil; return true end,
                purge_custom_scores = function(id)
                    assert(real.json.decode(real.storage.get("pending_delete"))[id] == true)
                    return can_purge, "SQLite unavailable"
                end,
                on_custom_favorite = function(fn) callbacks.favorite = fn; return 1 end,
                refresh_song_list = function() end
            },
            platform = {
                status = function() return {jni_bridge_available = true} end,
                show_alert = function(_, message) commands[#commands + 1] = message; return 1 end,
                show_confirm = function(_, _, _, _, fn) callbacks.confirm = fn; return 1 end,
                pick_directory = function(fn) callbacks.pick = fn; return 1 end,
                pick_file = function(_, fn) callbacks.pick_file = fn; return 1 end,
                import_entries = function() return files end,
                read_import_text = function(_, name) return files_text[name] end,
                store_list = function()
                    local out = {}; for _, v in pairs(records) do out[#out + 1] = v end; return out
                end,
                store_get = function(_, id) return records[id] end,
                store_commit = function(_, id)
                    records[id] = {item_id = id, root_dir = "/staged/" .. id, revision = "hash"}
                    return records[id]
                end,
                store_delete = function(_, id) records[id] = nil; return true end,
                release_import_stage = function() return true end
            },
            game = {get_not_saved_state = function()
                return {cloud_filter_active = true, normal_submit_hooked = true, online_eligible_hooked = true}
            end},
            storage = real.storage, json = real.json, aff = real.aff, log = function() end
        }
    )LUA", R"LUA(
        callbacks.frame()
        assert(registered_pack and registered_pack.id == "custom")
        assert(registered_pack.after_pack_id == "base" and registered_pack.before_pack_id == nil)
        local pack_doc = assert(real.json.decode(registered_pack.json))
        assert(pack_doc.id == "custom" and pack_doc.section == "arcaea" and pack_doc.is_extend_pack == false and pack_doc.custom_banner and pack_doc.cutout_pack_image)
        assert(pack_doc.name_localized and pack_doc.name_localized.en == "custom" and pack_doc.name_localized["zh-Hans"] == "custom")
        -- Default base pack cover alias is mounted automatically on boot to prevent missing assets
        assert(mounted_vfs.pack_cover["songs/pack/1080/select_custom.png"] == "vfs://songs/pack/1080_select_base.png")
        assert(mounted_vfs.pack_cover["songs/pack/1080_select_custom.png"] == "vfs://songs/pack/1080_select_base.png")
        assert(mounted_vfs.pack_cover["songs/pack/select_custom.png"] == "vfs://songs/pack/1080_select_base.png")
        assert(opts["favorite_delete"] == 0)
        actions["directory"]()
        callbacks.pick(true, "/staged", "")
        assert(live and live.pack_id == "custom" and live.rating_class == 4 and live.declared_class_mask == 16 and live.keep_local_scores)
        assert(live.aff_files[4] == "4.aff" and live.aff_files[0] == nil)
        -- Favorite-to-delete is OFF by default even inside "custom" pack!
        assert(callbacks.favorite("fixture", "", true) == false)
        assert(callbacks.favorite("fixture", "custom", true) == false)
        -- Enabling favorite_delete activates delete confirmation ONLY inside "custom" pack!
        opts["favorite_delete"] = 1
        assert(callbacks.favorite("fixture", "", true) == false)
        assert(callbacks.favorite("fixture", "custom", true) == true)
        callbacks.confirm(false)
        assert(live ~= nil)
        -- Import custom pack cover mounts all 3 select_custom.png lookup paths and survives song clear
        actions["pack_cover"]()
        callbacks.pick_file(true, "/staged_cover/custom_banner.png", "")
        assert(records.pack_cover ~= nil)
        assert(mounted_vfs.pack_cover["songs/pack/1080/select_custom.png"] == "/staged/pack_cover/custom_banner.png")
        assert(mounted_vfs.pack_cover["songs/pack/1080_select_custom.png"] == "/staged/pack_cover/custom_banner.png")
        assert(mounted_vfs.pack_cover["songs/pack/select_custom.png"] == "/staged/pack_cover/custom_banner.png")
        assert(purged_caches >= 2)
        local metadata = assert(real.json.decode(live.song_json))
        assert(#metadata.difficulties == 4 and metadata.difficulties[1].rating == -1)
        actions["clear"]()
        callbacks.confirm(true)
        assert(live == nil and records.fixture ~= nil and records.pack_cover ~= nil)
        actions["directory"]()
        callbacks.pick(true, "/staged", "")
        assert(live == nil and commands[#commands]:find("fixture", 1, true))
        can_purge = true
        actions["clear"]()
        callbacks.confirm(true)
        assert(records.fixture == nil and records.pack_cover ~= nil and not real.json.decode(real.storage.get("pending_delete")).fixture)
        -- Resetting pack cover removes stored pack_cover record and falls back to default base pack cover alias
        actions["pack_cover_reset"]()
        assert(records.pack_cover == nil)
        assert(mounted_vfs.pack_cover["songs/pack/1080/select_custom.png"] == "vfs://songs/pack/1080_select_base.png")
        assert(mounted_vfs.pack_cover["songs/pack/1080_select_custom.png"] == "vfs://songs/pack/1080_select_base.png")
        assert(mounted_vfs.pack_cover["songs/pack/select_custom.png"] == "vfs://songs/pack/1080_select_base.png")
    )LUA");

    std::error_code ec;
    fs::remove_all(root, ec);
}

void test_live_catalog_normalization_batch_scale_and_cocos_fallback() {
    // 1. Defensive SongDatabase::parseSonglist / parsePacklist JSON normalization
    {
        std::string err;
        // Exact minimal shape that previously triggered SIGSEGV at 0x009AF270 (missing chartDesigner/jacketDesigner/bg/etc.)
        const std::string minimal_song =
            R"({"id":"ark_legacy_acceptance","artist":"ArkModLoader","bpm":"150","bpm_base":150,)"
            R"("title_localized":{"en":"Acceptance"},"bg_inverse":null,"artist_localized":42,"bg_daynight":{},)"
            R"("difficulties":[{"ratingClass":0,"rating":-1},{"ratingClass":2,"rating":9}]})";
        auto norm_song = normalize_live_song_json(minimal_song, "ark_legacy_acceptance", "test", &err);
        ARK_CHECK(norm_song.has_value());

        json::JsonVal parsed;
        json::MiniJsonParser parser(*norm_song);
        ARK_CHECK(parser.parse(parsed, &err) && parsed.is_obj());
        auto get_str = [](const json::JsonVal& obj, std::string_view key) -> std::string {
            const auto* f = obj.find(key);
            return (f && f->is_str()) ? std::get<std::string>(f->v) : std::string{};
        };
        ARK_CHECK(get_str(parsed, "id") == "ark_legacy_acceptance");
        ARK_CHECK(get_str(parsed, "set") == "test");
        ARK_CHECK(parsed.find("purchase") && parsed.find("purchase")->is_str());
        ARK_CHECK(parsed.find("bg") && parsed.find("bg")->is_str());
        ARK_CHECK(parsed.find("side") && parsed.find("side")->is_num());
        ARK_CHECK(parsed.find("audioPreview") && parsed.find("audioPreview")->is_num());
        ARK_CHECK(parsed.find("audioPreviewEnd") && parsed.find("audioPreviewEnd")->is_num());
        ARK_CHECK(parsed.find("date") && parsed.find("date")->is_num());
        ARK_CHECK(parsed.find("version") && parsed.find("version")->is_str());
        // Null/wrong-typed optional fields stripped
        ARK_CHECK(!parsed.find("bg_inverse"));
        ARK_CHECK(!parsed.find("artist_localized"));
        ARK_CHECK(!parsed.find("bg_daynight"));

        const auto* diffs = parsed.find("difficulties");
        ARK_CHECK(diffs && diffs->is_arr() && std::get<json::JsonArray>(diffs->v).size() == 2);
        for (const auto& d : std::get<json::JsonArray>(diffs->v)) {
            ARK_CHECK(d.find("chartDesigner") && d.find("chartDesigner")->is_str());
            ARK_CHECK(d.find("jacketDesigner") && d.find("jacketDesigner")->is_str());
            ARK_CHECK(d.find("rating") && d.find("rating")->is_num());
            ARK_CHECK(d.find("ratingPlus") && d.find("ratingPlus")->is_bool());
            ARK_CHECK(d.find("audioOverride") && d.find("audioOverride")->is_bool());
            ARK_CHECK(d.find("jacketOverride") && d.find("jacketOverride")->is_bool());
            ARK_CHECK(d.find("world_unlock") && d.find("world_unlock")->is_bool());
            ARK_CHECK(d.find("hidden_until") && d.find("hidden_until")->is_str());
        }

        // Wrapped {"songs":[{...}]} unwrapping
        auto unwrapped = normalize_live_song_json(
            std::string(R"({"songs":[)") + minimal_song + "]}", "ark_legacy_acceptance", "test", &err);
        ARK_CHECK(unwrapped.has_value());

        // Negative cases rejected cleanly
        ARK_CHECK(!normalize_live_song_json(minimal_song, "wrong_id", "test", &err).has_value());
        ARK_CHECK(!normalize_live_song_json(
            R"({"id":"s1","set":"other","difficulties":[{"ratingClass":2,"rating":8}]})", "s1", "test", &err).has_value());
        ARK_CHECK(!normalize_live_song_json(R"({"id":"s1","difficulties":[]})", "s1", "test", &err).has_value());
        ARK_CHECK(!normalize_live_song_json(
            R"({"id":"s1","difficulties":[{"ratingClass":2,"rating":8},{"ratingClass":2,"rating":9}]})",
            "s1", "test", &err).has_value());
        ARK_CHECK(!normalize_live_song_json("{not valid json", "s1", "test", &err).has_value());

        // Pack normalization
        auto norm_pack = normalize_live_pack_json(R"({"id":"test"})", "test", &err);
        ARK_CHECK(norm_pack.has_value());
        json::JsonVal pdoc;
        ARK_CHECK(json::MiniJsonParser(*norm_pack).parse(pdoc, &err) && pdoc.is_obj());
        ARK_CHECK(get_str(pdoc, "id") == "test" && get_str(pdoc, "section") == "arcaea");
        ARK_CHECK(pdoc.find("name_localized") && pdoc.find("name_localized")->is_obj());
        ARK_CHECK(pdoc.find("description_localized") && pdoc.find("description_localized")->is_obj());
        ARK_CHECK(!normalize_live_pack_json(R"({"id":"other"})", "test", &err).has_value());
    }

    // 2. Large-Library Scalability: 2,500 custom songs via batched LiveCatalogService (10 swaps) + 1-swap unregister
    {
        ark::core::VirtualFileSystem vfs;
        CatalogService catalog;
        catalog.set_original_asset_reader([](std::string_view path) -> std::optional<std::string> {
            if (path == "songs/packlist") {
                return std::string(R"({"packs":[{"id":"core"},{"id":"extend_2"},{"id":"eden"},{"id":"lasting"}]})");
            }
            return std::nullopt;
        });
        OnlineSyncIsolator isolator;
        LiveCatalogService live_cat(&vfs, &catalog, nullptr, &isolator);
        std::string err;
        LivePackSpec pack_spec;
        pack_spec.owner_mod_id = "ark.custom_importer";
        pack_spec.pack_id = "test";
        pack_spec.after_pack_id = "base";
        pack_spec.pack_json = R"({"id":"test","section":"arcaea","is_extend_pack":false,"custom_banner":true})";
        ARK_CHECK(live_cat.hot_register_pack(pack_spec, &err));

        // Verify custom pack is unlocked without login while dynamically extracted official packs & fallback seeds remain protected
        {
            bindings::GameStdString test_gs{}, core_gs{}, base_gs{}, extend2_gs{}, eden_gs{};
            ARK_CHECK(bindings::GameStdStringBridge::init_from_view(&test_gs, "test"));
            ARK_CHECK(bindings::GameStdStringBridge::init_from_view(&core_gs, "core"));
            ARK_CHECK(bindings::GameStdStringBridge::init_from_view(&base_gs, "base"));
            ARK_CHECK(bindings::GameStdStringBridge::init_from_view(&extend2_gs, "extend_2"));
            ARK_CHECK(bindings::GameStdStringBridge::init_from_view(&eden_gs, "eden"));
            ARK_CHECK(live_cat.handle_pack_unlocked(&test_gs));
            ARK_CHECK(!live_cat.handle_pack_unlocked(&core_gs));
            ARK_CHECK(!live_cat.handle_pack_unlocked(&base_gs));
            ARK_CHECK(!live_cat.handle_pack_unlocked(&extend2_gs));
            ARK_CHECK(!live_cat.handle_pack_unlocked(&eden_gs));
            const int dummy_pack = 0;
            const int dummy_song = 0;
            ARK_CHECK(!live_cat.handle_pack_ptr_unlocked(nullptr));
            ARK_CHECK(!live_cat.handle_pack_ptr_unlocked(&dummy_pack));
            ARK_CHECK(!live_cat.handle_song_owned(nullptr));
            ARK_CHECK(!live_cat.handle_song_owned(&dummy_song));
            for (const char* official_id : {"core", "extend_2", "eden"}) {
                LivePackSpec official_attempt;
                official_attempt.owner_mod_id = "ark.custom_importer";
                official_attempt.pack_id = official_id;
                official_attempt.pack_json = std::string(R"({"id":")") + official_id + R"(","section":"arcaea"})";
                ARK_CHECK(live_cat.hot_register_pack(official_attempt, &err));
                ARK_CHECK(!live_cat.hot_unregister_pack("ark.custom_importer", official_id, true, &err));
                ARK_CHECK(!live_cat.set_pack_cover("ark.custom_importer", official_id, "/tmp/fake.png", &err));
            }
            ARK_CHECK(!live_cat.handle_pack_unlocked(&core_gs));
            ARK_CHECK(!live_cat.handle_pack_unlocked(&extend2_gs));
            ARK_CHECK(!live_cat.handle_pack_unlocked(&eden_gs));
            bindings::GameStdStringBridge::destroy(&test_gs);
            bindings::GameStdStringBridge::destroy(&core_gs);
            bindings::GameStdStringBridge::destroy(&base_gs);
            bindings::GameStdStringBridge::destroy(&extend2_gs);
            bindings::GameStdStringBridge::destroy(&eden_gs);
        }

        constexpr size_t kBatches = 10;
        constexpr size_t kPerBatch = 250; // 2,500 total (> legacy 2,048 cap!)
        std::vector<std::string> all_ids;
        all_ids.reserve(kBatches * kPerBatch);
        for (size_t b = 0; b < kBatches; ++b) {
            std::vector<LiveSongSpec> batch;
            batch.reserve(kPerBatch);
            for (size_t i = 0; i < kPerBatch; ++i) {
                const size_t idx = b * kPerBatch + i;
                const std::string sid = "scale_song_" + std::to_string(idx);
                all_ids.push_back(sid);
                LiveSongSpec spec;
                spec.owner_mod_id = "ark.custom_importer";
                spec.song_id = sid;
                spec.pack_id = "test";
                spec.directory = "/mock/store/" + sid;
                spec.revision = "rev1";
                spec.rating_class = 2;
                spec.declared_class_mask = (1u << 2);
                spec.keep_local_scores = true;
                spec.aff_filename = "2.aff";
                spec.audio_filename = "base.ogg";
                spec.jacket_filename = "base.png";
                spec.song_json = std::string(R"({"id":")") + sid +
                    R"(","artist":"Scale","bpm":"120","bpm_base":120,"title_localized":{"en":"S"},)"
                    R"("difficulties":[{"ratingClass":2,"rating":8}]})";
                batch.push_back(std::move(spec));
            }
            const auto res = live_cat.hot_register_songs(batch);
            ARK_CHECK(res.succeeded_ids.size() == kPerBatch);
            ARK_CHECK(res.failed.empty());
            ARK_CHECK(res.index_swaps == 1);
        }

        const auto st = live_cat.status();
        ARK_CHECK(st.active_custom_songs == kBatches * kPerBatch);
        ARK_CHECK(st.index_swaps == kBatches);
        ARK_CHECK(vfs.resolve("songs/scale_song_0/2.aff").has_value());
        ARK_CHECK(vfs.resolve("songs/scale_song_2499/base.ogg").has_value());
        ARK_CHECK(isolator.should_exclude_from_cloud_sync("scale_song_0"));
        ARK_CHECK(isolator.should_exclude_from_cloud_sync("scale_song_2499"));

        // Batch-unregister all 2,500 songs in ONE atomic swap
        const auto unreg = live_cat.hot_unregister_songs(all_ids);
        ARK_CHECK(unreg.succeeded_ids.size() == all_ids.size());
        ARK_CHECK(unreg.failed.empty());
        ARK_CHECK(unreg.index_swaps == 1);
        ARK_CHECK(live_cat.status().active_custom_songs == 0);
        ARK_CHECK(live_cat.status().index_swaps == kBatches + 1);
        ARK_CHECK(!vfs.resolve("songs/scale_song_0/2.aff").has_value());

        // Lua binding ark.catalog.hot_register_songs / hot_unregister_songs + partial failure isolation
        ark::tests::TestLuaBindings sb;
        sb.live_catalog = &live_cat;
        sb.isolator = &isolator;
        ark::tests::TestLuaHost lua_cat(std::move(sb));
        run_script(lua_cat, "ark.custom_importer", R"LUA(
            local res = ark.catalog.hot_register_songs({
                {
                    song_id = "lua_batch_ok", pack_id = "test", directory = "/mock/lua_batch_ok",
                    rating_class = 2, keep_local_scores = true,
                    song_json = '{"id":"lua_batch_ok","title_localized":{"en":"OK"},"difficulties":[{"ratingClass":2,"rating":9}]}'
                },
                {
                    song_id = "lua_batch_bad", pack_id = "test", directory = "/mock/lua_batch_bad",
                    rating_class = 2, song_json = '{bad json'
                }
            })
            assert(#res.registered == 1 and res.registered[1] == "lua_batch_ok")
            assert(#res.failed == 1 and res.failed[1].song_id == "lua_batch_bad")
            assert(res.index_swaps == 1)
            local st = ark.catalog.live_status()
            assert(st.active_custom_songs == 1 and st.index_swaps >= 12)
            local ures = ark.catalog.hot_unregister_songs({"lua_batch_ok", "does_not_exist"})
            assert(#ures.unregistered == 1 and ures.unregistered[1] == "lua_batch_ok")
            assert(#ures.failed == 1 and ures.failed[1].song_id == "does_not_exist")
            assert(ures.index_swaps == 1)
        )LUA");
    }

    // 3. Non-DEX Cocos2d-x modal UI fallback in ark.custom_importer (real CocosBridge + TouchRouterService)
    {
        auto ops = std::make_unique<MockNodeOps>();
        MockNodeOps* ops_raw = ops.get();
        MockNode* scene_node = ops_raw->alloc_node("MainMenuScene");
        scene_node->ignore_anchor = true;
        scene_node->size = {1280.0f, 720.0f};
        CocosBridge bridge(std::move(ops));
        const ArkNodeHandle scene_root = bridge.register_scene_root(scene_node, "MainMenuScene");
        DummyBinaryImage dummy_img;
        ark::core::RttiResolver empty_rtti(dummy_img);
        WritableVTableHookBackend dummy_hooks;
        ark::core::NativeHookRegistry dummy_reg(&dummy_img, &dummy_hooks);
        TouchRouterService touch(empty_rtti, dummy_reg, &bridge);

        const auto nonce = std::chrono::steady_clock::now().time_since_epoch().count();
        const auto root = fs::temp_directory_path() / ("ark_cocos_modal_" + std::to_string(nonce));
        ModStorageService storage((root / "storage").string());
        ark::tests::TestLuaBindings sb;
        sb.ui = &bridge;
        sb.touch = &touch;
        sb.storage = &storage;
        ark::tests::TestLuaHost lua(std::move(sb));
        constexpr std::string_view owner = "ark.custom_importer";
        lua.set_mod_capabilities(owner, ARK_CAP_FILE_IMPORT | ARK_CAP_VFS_OVERLAY);
        lua.dispatch_scene_enter("MainMenuScene", scene_root);

        run_with_fixture(lua, owner, R"LUA(
            local real = ark
            local callbacks, actions, live_songs, records = {}, {}, {}, {}
            for i = 1, 6 do
                local id = string.format("custom_%02d", i)
                live_songs[id] = true
                records[id] = {item_id = id, root_dir = "/mock/" .. id, revision = "r1"}
            end
            local ark = {
                scenes = real.scenes,
                ui = real.ui,
                settings = {enable_native_page_injection = function() end, add_category = function() end,
                    add_action = function(id, _, _, _, fn) actions[id] = fn end},
                events = {
                    on_frame = function(fn) callbacks.frame = fn end,
                    on_scene_exit = function(fn) callbacks.scene_exit = fn end
                },
                catalog = {
                    live_status = function()
                        local ids = {}; for k in pairs(live_songs) do ids[#ids + 1] = k end
                        return {catalogue_ready = true, hooks_installed = true, file_utils_hooked = true, custom_songs = ids}
                    end,
                    hot_register_pack = function() return true end,
                    check_official_collisions = function() return {collided = {}} end,
                    hot_register_songs = function(specs)
                        local out = {}
                        for _, s in ipairs(specs) do live_songs[s.song_id] = true; out[#out + 1] = s.song_id end
                        return {registered = out, failed = {}, index_swaps = 1}
                    end,
                    hot_unregister_song = function(id) live_songs[id] = nil; return true end,
                    hot_unregister_songs = function(ids)
                        local out = {}
                        for _, id in ipairs(ids) do live_songs[id] = nil; out[#out + 1] = id end
                        return {unregistered = out, failed = {}, index_swaps = 1}
                    end,
                    purge_custom_scores = function() return true end,
                    on_custom_favorite = function() return 1 end,
                    refresh_song_list = function() end
                },
                platform = {
                    status = function() return {jni_bridge_available = false} end,
                    show_alert = function() error("must use Cocos modal fallback, not JNI show_alert") end,
                    show_confirm = function() error("must use Cocos modal fallback, not JNI show_confirm") end,
                    show_input = function() error("must use Cocos modal fallback, not JNI show_input") end,
                    import_entries = function()
                        return {["songlist.json"] = "file", ["2.aff"] = "file", ["base.ogg"] = "file", ["base.png"] = "file"}
                    end,
                    read_import_text = function(dir, name)
                        local id = dir:match("([^/]+)$")
                        if name == "2.aff" then return "AudioOffset:0\n-\ntiming(0,120.00,4.00);\n(1500,2);\n" end
                        return string.format(
                            '{"id":"%s","artist":"a","bpm":"120","bpm_base":120,"title_localized":{"en":"%s"},"difficulties":[{"ratingClass":2,"rating":8}]}',
                            id, id)
                    end,
                    store_list = function()
                        local out = {}; for _, v in pairs(records) do out[#out + 1] = v end; return out
                    end,
                    store_get = function(_, id) return records[id] end,
                    store_delete = function(_, id) records[id] = nil; return true end,
                    verify_assets = function() return true end
                },
                game = {get_not_saved_state = function()
                    return {cloud_filter_active = true, normal_submit_hooked = true, online_eligible_hooked = true}
                end},
                storage = real.storage, json = real.json, aff = real.aff, log = function() end
            }
            _G.__test_actions = actions
            _G.__test_callbacks = callbacks
            _G.__test_live_songs = live_songs
            _G.__test_records = records
        )LUA", R"LUA(
            _G.__test_callbacks.frame()
            _G.__test_actions["delete"]()
        )LUA");

        // Paged delete picker modal is now active on CocosBridge + TouchRouter!
        ARK_CHECK(touch.has_active_modal());
        auto find_active_label = [&](std::string_view needle) -> MockNode* {
            for (const auto& n : ops_raw->owned_nodes) {
                if (!n->detached && n->text == needle) return n.get();
            }
            return nullptr;
        };
        auto tap_node = [&](MockNode* n) {
            ARK_CHECK(n != nullptr);
            if (!n) return;
            ARK_CHECK(touch.dispatch_design_touch(0, n->pos.x, n->pos.y));
            ARK_CHECK(touch.dispatch_design_touch(2, n->pos.x, n->pos.y));
        };

        // Page 1 shows custom_01..custom_04 + "下一页" button
        ARK_CHECK(find_active_label("custom_01") != nullptr);
        MockNode* next_page = find_active_label("下一页");
        ARK_CHECK(next_page != nullptr);
        tap_node(next_page);

        // Page 2 shows custom_05, custom_06 + "上一页"
        MockNode* song5_btn = find_active_label("custom_05");
        ARK_CHECK(song5_btn != nullptr && find_active_label("上一页") != nullptr);
        tap_node(song5_btn);

        // Confirmation modal opens with "清除" and "取消"
        MockNode* confirm_btn = find_active_label("清除");
        ARK_CHECK(confirm_btn != nullptr && touch.has_active_modal());
        if (confirm_btn) {
            const float x = confirm_btn->pos.x;
            const float y = confirm_btn->pos.y;
            ARK_CHECK(touch.dispatch_design_touch(0, x, y));
            ARK_CHECK(touch.dispatch_design_touch(2, x, y + 34.0f));
            ARK_CHECK(find_active_label("清除") == confirm_btn);
            ARK_CHECK(touch.dispatch_design_touch(0, x + 75.0f, y - 12.0f));
            ARK_CHECK(touch.dispatch_design_touch(2, x + 75.0f, y - 12.0f));
        }

        // Alert modal opens showing result; custom_05 is deleted from live_songs & records!
        ARK_CHECK(touch.has_active_modal());
        run_script(lua, owner, R"LUA(
            assert(_G.__test_live_songs["custom_05"] == nil)
            assert(_G.__test_records["custom_05"] == nil)
            assert(_G.__test_live_songs["custom_01"] == true)
            _G.__test_callbacks.scene_exit()
        )LUA");
        // Scene exit cleanly closes modal and pops modal swallow!
        ARK_CHECK(!touch.has_active_modal());
        bridge.cleanup_scene(scene_node, false);

        std::error_code ec;
        fs::remove_all(root, ec);
    }
}

void test_initial_custom_aff_carrier_lowering_and_chart_attachment() {
    using G = ark::bindings::GameplaySeams;
    OnlineSyncIsolator isolator;
    isolator.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
    NotePipelineService notes;
    ChartCompilationService chart_pipeline(&isolator);
    chart_pipeline.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
    chart_pipeline.set_note_pipeline(&notes);

    ark::tests::TestLuaBindings sb;
    sb.notes = &notes;
    sb.chart_pipeline = &chart_pipeline;
    sb.isolator = &isolator;
    sb.sandbox_mode = ARK_SANDBOX_OFFLINE;
    ark::tests::TestLuaHost lua(std::move(sb));
    run_script(lua, "ark.ext_notes", source("ark.ext_notes"));

    ARK_CHECK(notes.has_registered_aff_carriers());
    ARK_CHECK(notes.registered_aff_carrier("flick") == StockNoteKind::Tap);
    ARK_CHECK(notes.registered_aff_carrier("archold") == StockNoteKind::Hold);

    constexpr std::string_view kAcceptanceAff =
        "AudioOffset:0\n"
        "-\n"
        "timing(0,120.00,4.00);\n"
        "allowmemes();\n"
        "(4000,2);\n"
        "hold(6000,7600,4);\n"
        "arc(8000,10300,0.00,1.00,s,0.20,0.80,0,none,false);\n"
        "(12000,1);\n"
        "flick(12000,0.00,0.85,0.70,left);\n"
        "flick(14000,0.15,1.00,0.70,right);\n"
        "timing(16000,150.00,4.00);\n"
        "timinggroup(noinput_anglex300_tracecol33ccff){\n"
        "  timing(0,120.00,4.00);\n"
        "  arc(16000,18000,0.20,0.90,s,0.10,0.90,0,none,true);\n"
        "};\n"
        "(20000,3);\n";

    std::string native_aff;
    PendingAffCarriers pending;
    std::string lower_err;
    ARK_CHECK(lower_custom_aff(notes, kAcceptanceAff, native_aff, pending, lower_err));
    ARK_CHECK(lower_err.empty());
    ARK_CHECK(pending.size() == 2);
    ARK_CHECK(native_aff.find("flick(") == std::string::npos);
    ARK_CHECK(native_aff.find("allowmemes();") != std::string::npos);
    ARK_CHECK(native_aff.find("timinggroup(noinput_anglex300_tracecol33ccff){") != std::string::npos);
    ARK_CHECK(native_aff.find("arctap(") == std::string::npos);
    ARK_CHECK(native_aff.find("(12000,1);") != std::string::npos);
    ARK_CHECK(native_aff.find("(12000,2);") != std::string::npos);
    ARK_CHECK(native_aff.find("(14000,1);") != std::string::npos);

    // Build a native Tap chord containing a Flick carrier and an authored ground note.
    struct FakeTypeInfo {
        uintptr_t vtable = 0;
        const char* name = nullptr;
    };
    FakeTypeInfo ti_tap{0, "12LogicTapNote"};
    uintptr_t vt_tap_arr[2]{reinterpret_cast<uintptr_t>(&ti_tap), 0};
    void* vt_tap = &vt_tap_arr[1];

    auto write_field = [](void* base, size_t off, auto val) {
        std::memcpy(static_cast<uint8_t*>(base) + off, &val, sizeof(val));
    };

    alignas(16) std::array<uint8_t, 64> pos1{}, pos2{}, stock_pos{};
    alignas(16) std::array<uint8_t, 0x180> tap1{}, tap2{}, stock_tap{};
    auto init_tap = [&](uint8_t* tap, void* pos, int32_t t_ms, int32_t lane) {
        write_field(pos, G::kNotePosTouchLaneOffset, lane + 1);
        write_field(tap, 0, vt_tap);
        write_field(tap, G::kLogicNoteStartTimeMsOffset, t_ms);
        write_field(tap, G::kLogicNoteEndTimeMsOffset, t_ms);
        write_field(tap, G::kLogicNoteStartPosOffset, pos);
    };
    init_tap(tap1.data(), pos1.data(), 12000, 2);
    init_tap(tap2.data(), pos2.data(), 14000, 1);
    init_tap(stock_tap.data(), stock_pos.data(), 12000, 1);

    void* all_notes[]{stock_tap.data(), tap1.data(), tap2.data()};
    alignas(16) std::array<uint8_t, 0x120> fake_chart{};
    write_field(fake_chart.data(), G::kLogicChartAllNotesBeginOffset, static_cast<void*>(all_notes));
    write_field(fake_chart.data(), G::kLogicChartAllNotesEndOffset, static_cast<void*>(all_notes + 3));
    write_field(fake_chart.data(), G::kLogicChartAllNotesEndOffset + sizeof(void*), static_cast<void*>(all_notes + 3));
    write_field(fake_chart.data(), G::kLogicChartIsMirrorOffset, uint8_t{0});

    int ast_sentinel = 0;
    void* fake_ast = &ast_sentinel;
    // The extension requests color-3 widening. A chart without matching ArcTaps stays unmodified.
    const auto widen = chart_pipeline.register_lua_chart_build_hook("test.widen", 0,
        [](const LuaChartBuildSummary&, LuaChartBuildMutations& out) { out.widen_color3_arctaps = true; });
    chart_pipeline.dispatch_logic_post_build(fake_chart.data(), fake_ast, 0);
    ARK_CHECK(!isolator.should_force_result_not_saved());
    ARK_CHECK(chart_pipeline.unregister_callback("test.widen", widen));

    chart_pipeline.record_ast_pending_carriers(fake_ast, std::move(pending));
    chart_pipeline.dispatch_logic_post_build(fake_chart.data(), fake_ast, 0);

    ARK_CHECK(notes.has_chart_notes(fake_chart.data()));
    ARK_CHECK(notes.active_side_table_count() == 2);
    const auto m1 = notes.find_logic_note(tap1.data());
    const auto m2 = notes.find_logic_note(tap2.data());
    ARK_CHECK(m1.has_value() && m1->custom_type == "flick_left" && m1->owner_chart == fake_chart.data());
    ARK_CHECK(m2.has_value() && m2->custom_type == "flick_right" && m2->owner_chart == fake_chart.data());
    ARK_CHECK(!notes.find_logic_note(stock_tap.data()));
    ARK_CHECK(isolator.should_force_result_not_saved());

    // Chart destruction cleans up NotePipelineService side-table with zero leak
    chart_pipeline.on_chart_destroyed(fake_chart.data());
    ARK_CHECK(!notes.has_chart_notes(fake_chart.data()));
    ARK_CHECK(notes.active_side_table_count() == 0);
    chart_pipeline.on_ast_destroyed(fake_ast);
}

void test_archold_simultaneous_lowering_and_sky_coords_e2e() {
    using G = ark::bindings::GameplaySeams;
    using AI = ark::bindings::AdvancedInputSignatures;
    using N = ark::bindings::CocosNodeOffsets;
    using C = ark::bindings::CocosCameraOffsets;
    OnlineSyncIsolator isolator;
    isolator.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
    NotePipelineService notes;
    ChartCompilationService chart_pipeline(&isolator);
    chart_pipeline.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
    chart_pipeline.set_note_pipeline(&notes);

    auto ops = std::make_unique<MockNodeOps>();
    ops->visible_size = {1280.0f, 720.0f};
    MockNode* scene_node = ops->alloc_node("GameScene");
    CocosBridge ui(std::move(ops));
    GameplayContext gctx(&ui, &isolator);
    gctx.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
    gctx.bind_note_pipeline(&notes);
    AdvancedInputService input_pipe(&gctx, &isolator);
    input_pipe.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
    gctx.bind_input_delegate(&input_pipe);

    // Fake RTTI vtables for LogicHoldNote
    struct FakeTypeInfo {
        uintptr_t vtable = 0;
        const char* name = nullptr;
    };
    FakeTypeInfo ti_hold{0, "13LogicHoldNote"};
    uintptr_t vt_hold_arr[2]{reinterpret_cast<uintptr_t>(&ti_hold), 0};
    void* vt_hold = &vt_hold_arr[1];
    gctx.set_note_vtables(0, reinterpret_cast<uintptr_t>(vt_hold), 0, 0, 0);

    ark::tests::TestLuaBindings sb;
    sb.ui = &ui;
    sb.gameplay = &gctx;
    sb.notes = &notes;
    sb.chart_pipeline = &chart_pipeline;
    sb.input_pipeline = &input_pipe;
    sb.isolator = &isolator;
    sb.sandbox_mode = ARK_SANDBOX_OFFLINE;
    ark::tests::TestLuaHost lua(std::move(sb));
    run_script(lua, "ark.ext_notes", source("ark.ext_notes"));

    // Two simultaneous ArcHolds sharing the same timing group & hold_id MUST auto-assign
    // distinct free native Hold carrier lanes [0..5] without collision!
    constexpr std::string_view kArcholdAff =
        "AudioOffset:0\n"
        "-\n"
        "timing(0,120.00,4.00);\n"
        "hold(5000,7000,0);\n"
        "archold(5000,7000,0.00,0.50,0.20,0.80,pair_a);\n"
        "archold(5000,7000,1.00,0.50,0.80,0.20,pair_a);\n";

    std::string native_aff;
    PendingAffCarriers pending;
    std::string lower_err;
    ARK_CHECK(lower_custom_aff(notes, kArcholdAff, native_aff, pending, lower_err));
    ARK_CHECK(lower_err.empty());
    ARK_CHECK(pending.size() == 2);
    // Lane 0 is occupied by stock hold(5000,7000,0), so auto-assignment must pick lanes 1 and 2!
    ARK_CHECK(native_aff.find("hold(5000,7000,1);") != std::string::npos);
    ARK_CHECK(native_aff.find("hold(5000,7000,2);") != std::string::npos);

    auto write_field = [](void* base, size_t off, auto val) {
        std::memcpy(static_cast<uint8_t*>(base) + off, &val, sizeof(val));
    };
    auto read_u8 = [](const void* base, size_t off) -> uint8_t {
        uint8_t v = 0;
        std::memcpy(&v, static_cast<const uint8_t*>(base) + off, 1);
        return v;
    };

    alignas(16) std::array<uint8_t, 64> pos1{}, pos2{};
    write_field(pos1.data(), G::kNotePosTouchLaneOffset, int32_t{2}); // native_lane 2 -> AFF lane 1
    write_field(pos2.data(), G::kNotePosTouchLaneOffset, int32_t{3}); // native_lane 3 -> AFF lane 2

    alignas(16) std::array<uint8_t, 0x180> hold1{}, hold2{};
    auto init_hold = [&](uint8_t* h, int32_t nid, void* pos) {
        write_field(h, 0, vt_hold);
        write_field(h, G::kLogicNoteIdOffset, nid);
        write_field(h, G::kLogicNoteTimingGroupIdxOffset, int32_t{0});
        write_field(h, G::kLogicNoteStartTimeMsOffset, int32_t{5000});
        write_field(h, G::kLogicNoteEndTimeMsOffset, int32_t{7000});
        write_field(h, G::kLogicNoteStartPosOffset, pos);
        write_field(h, G::kLogicNoteEndPosOffset, pos);
        write_field(h, G::kLogicNoteActiveFlagOffset, uint8_t{1});
    };
    init_hold(hold1.data(), 101, pos1.data());
    init_hold(hold2.data(), 102, pos2.data());

    void* all_notes[2]{hold1.data(), hold2.data()};
    alignas(16) std::array<uint8_t, 0x120> fake_chart{};
    write_field(fake_chart.data(), G::kLogicChartAllNotesBeginOffset, static_cast<void*>(all_notes));
    write_field(fake_chart.data(), G::kLogicChartAllNotesEndOffset, static_cast<void*>(all_notes + 2));
    write_field(fake_chart.data(), G::kLogicChartAllNotesEndOffset + sizeof(void*), static_cast<void*>(all_notes + 2));
    write_field(fake_chart.data(), G::kLogicChartIsMirrorOffset, uint8_t{0});

    int ast_sentinel = 0;
    void* fake_ast = &ast_sentinel;
    chart_pipeline.record_ast_pending_carriers(fake_ast, std::move(pending));
    chart_pipeline.dispatch_logic_post_build(fake_chart.data(), fake_ast, 0);
    ARK_CHECK(notes.active_side_table_count() == 2);

    // Orthographic VP mapping world x in [-1000..1000] -> ndc [-1..1], y in [-500..500] -> ndc [-1..1], z in [-1000..1000] -> ndc [-1..1]
    float vp[16] = {
        0.001f, 0.0f,   0.0f,   0.0f,
        0.0f,   0.002f, 0.0f,   0.0f,
        0.0f,   0.0f,   0.001f, 0.0f,
        0.0f,   0.0f,   0.0f,   1.0f
    };
    alignas(16) std::array<uint8_t, 0x450> fake_cam{};
    std::memcpy(fake_cam.data() + C::kViewProjectionMat4, vp, sizeof(vp));
    write_field(fake_cam.data(), C::kViewProjectionDirty, uint8_t{0});
    write_field(fake_cam.data(), N::kPositionZ, 900.0f);
    alignas(16) std::array<uint8_t, 0x300> fake_cam_ctrl{};
    write_field(fake_cam_ctrl.data(), C::kCameraControllerCameraPtr, static_cast<void*>(fake_cam.data()));

    // Attach synthetic GameScene -> GameModel -> LogicChart + CameraController + Timeline at t=5000ms
    alignas(16) std::array<uint8_t, 0x80> fake_tl{};
    write_field(fake_tl.data(), G::kTimelineUseOverrideOffset, uint8_t{1});
    write_field(fake_tl.data(), G::kTimelineOverrideMsOffset, int32_t{5000});
    alignas(16) std::array<uint8_t, 0x180> fake_game{};
    write_field(fake_game.data(), G::kGameCameraControllerOffset, static_cast<void*>(fake_cam_ctrl.data()));
    write_field(fake_game.data(), G::kGameLogicChartOffset, static_cast<void*>(fake_chart.data()));
    write_field(fake_game.data(), G::kGameTimelineOffset, static_cast<void*>(fake_tl.data()));
    write_field(fake_game.data(), G::kGameNotesVectorBeginOffset, static_cast<void*>(all_notes));
    write_field(fake_game.data(), G::kGameNotesVectorEndOffset, static_cast<void*>(all_notes + 2));
    alignas(16) std::array<uint8_t, 0x380> fake_track{};
    write_field(fake_track.data(), G::kTrackLayerCameraOffset, static_cast<void*>(fake_cam_ctrl.data()));
    alignas(16) std::array<uint8_t, 0x500> fake_scene{};
    write_field(fake_scene.data(), G::kGameSceneTrackLayerOffset, static_cast<void*>(fake_track.data()));
    write_field(fake_scene.data(), G::kGameSceneGameModelOffset, static_cast<void*>(fake_game.data()));
    write_field(fake_scene.data(), G::kGameSceneLogicChartOffset, static_cast<void*>(fake_chart.data()));

    const ArkNodeHandle root_h = ui.register_scene_root(fake_scene.data(), "GameScene");
    gctx.attach_game_scene(fake_scene.data(), "test_archold", 2);
    gctx.mark_gameplay_entered(fake_scene.data());

    // 1. Verify Lua ark.game.get_active_notes() exposes BOTH sky_x/sky_y AND end_sky_x/end_sky_y
    //    populated from CustomNoteMetadata (NOT 0.0 from the ground Hold carrier)!
    std::string err;
    ARK_CHECK(lua.execute_script("test.archold_probe", 10, R"LUA(
        local list = ark.game.get_active_notes(200, 1200, true, false)
        assert(#list == 2, "expected 2 archold notes, got " .. tostring(#list))
        local saw_left, saw_right = false, false
        for _, n in ipairs(list) do
            assert(n.owner_mod_id == "ark.ext_notes")
            assert(n.custom_type == "archold:pair_a")
            if math.abs(n.sky_x - 0.0) < 1e-3 and math.abs(n.end_sky_x - 0.5) < 1e-3
                and math.abs(n.sky_y - 0.2) < 1e-3 and math.abs(n.end_sky_y - 0.8) < 1e-3 then
                saw_left = true
            elseif math.abs(n.sky_x - 1.0) < 1e-3 and math.abs(n.end_sky_x - 0.5) < 1e-3
                and math.abs(n.sky_y - 0.8) < 1e-3 and math.abs(n.end_sky_y - 0.2) < 1e-3 then
                saw_right = true
            end
        end
        assert(saw_left and saw_right, "missing authored archold sky coordinates in get_active_notes()")
    )LUA", &err));

    // 2. Verify dynamic area registration + live GameModel::m_activeTouches refresh in on_continuous_update:
    //    At t=5500ms (u=0.25): seg1 is at (-318.75, 194.5), seg2 is at (+318.75, 359.5);
    //    merged pair_a dynamic SkyXY area spans x in [-508.75, +508.75], y in [-55.5, +609.5].
    write_field(fake_tl.data(), G::kTimelineOverrideMsOffset, int32_t{5500});
    lua.set_mod_experimental_apis("test.archold_area_reg", true);
    ARK_CHECK(lua.execute_script("test.archold_area_reg", 10, R"LUA(
        local list = ark.game.get_active_notes(200, 1200, true, false)
        for _, n in ipairs(list) do
            local aid = ark.input_pipeline.register_dynamic_area(n.handle, function(t)
                if t < 5000 or t > 7000 then return {active = false} end
                return {active = true, plane = "xy", min_x = -508.75, max_x = 508.75, min_v = -55.5, max_v = 609.5}
            end)
            assert(aid > 0)
        end
    )LUA", &err));
    ARK_CHECK(input_pipe.has_dynamic_area(hold1.data()));
    ARK_CHECK(input_pipe.has_dynamic_area(hold2.data()));

    // Top-down Cocos Touch::_point (640, 216) -> GL Y = 720 - 216 = 504 -> unprojects through vp
    // to world (0, +200, 0) inside merged SkyXY area! Deliberately write out-of-bounds decoy coords
    // into _startPoint (+0x14/+0x18) to prove collect_active_fingers reads live _point (+0x1C/+0x20).
    alignas(16) std::array<uint8_t, 64> fake_touch{};
    write_field(fake_touch.data(), AI::kCocosTouchIdOffset, int32_t{1});
    write_field(fake_touch.data(), static_cast<size_t>(0x14), -9999.0f);
    write_field(fake_touch.data(), static_cast<size_t>(0x18), -9999.0f);
    write_field(fake_touch.data(), AI::kCocosTouchPointXOffset, 640.0f);
    write_field(fake_touch.data(), AI::kCocosTouchPointYOffset, 216.0f);
    alignas(16) std::array<uint8_t, G::kGameActiveTouchStride> active_rec{};
    write_field(active_rec.data(), AI::kActiveTouchRecordTouchPtrOff, static_cast<void*>(fake_touch.data()));
    write_field(fake_game.data(), G::kGameActiveTouchesBeginOffset, static_cast<void*>(active_rec.data()));
    write_field(fake_game.data(), G::kGameActiveTouchesEndOffset,
                static_cast<void*>(active_rec.data() + G::kGameActiveTouchStride));

    // Stationary hold: NO on_touch_move_active call — on_continuous_update MUST read live active touches,
    // set HeldFlag0 (+0x5C) AND LogicHoldTouchedFlag (+0xA0) for RenderHoldNote head clipping!
    input_pipe.on_continuous_update(fake_game.data());
    ARK_CHECK(read_u8(hold1.data(), G::kLogicLongNoteHeldFlag0Offset) == 1);
    ARK_CHECK(read_u8(hold2.data(), G::kLogicLongNoteHeldFlag0Offset) == 1);
    ARK_CHECK(read_u8(hold1.data(), G::kLogicHoldTouchedFlagOffset) == 1);
    ARK_CHECK(read_u8(hold2.data(), G::kLogicHoldTouchedFlagOffset) == 1);

    // Verify Lua ark.game.get_active_notes exposes live `held == true` + live dynamic hitbox,
    // and ark.input_pipeline.get_active_fingers() exposes the unprojected sky coordinates!
    lua.set_mod_experimental_apis("test.archold_live_state", true);
    ARK_CHECK(lua.execute_script("test.archold_live_state", 10, R"LUA(
        local list = ark.game.get_active_notes(200, 1200, true, false)
        assert(#list == 2)
        for _, n in ipairs(list) do
            assert(n.held == true, "expected held=true while finger inside dynamic area")
            assert(n.hitbox and n.hitbox.plane == "xy")
            assert(math.abs(n.hitbox.min_x - (-508.75)) < 1e-2)
            assert(math.abs(n.hitbox.max_x - 508.75) < 1e-2)
        end
        local fingers = ark.input_pipeline.get_active_fingers()
        assert(#fingers == 1, "expected 1 active finger")
        assert(fingers[1].has_sky == true)
        assert(math.abs(fingers[1].sky_x) < 1.0)
        assert(math.abs(fingers[1].sky_y - 200.0) < 1.0)
    )LUA", &err));

    // Verify Flick gesture rule arms on on_touch_begin (bottom-up design Y=504 -> sky Y=+200) and fires
    // when Touch::_point (+0x1C/+0x20) drags rightward by >= 106 world px (screen X: 640 -> 768 = +200 world px).
    int flick_fired_count = 0;
    ArkGestureRuleSpec flick_spec{};
    flick_spec.timing_ms = 5500;
    flick_spec.early_ms = 100;
    flick_spec.late_ms = 100;
    flick_spec.min_x = -200.0f;
    flick_spec.max_x = 200.0f;
    flick_spec.min_y = 0.0f;
    flick_spec.max_y = 400.0f;
    flick_spec.dir_x = 1.0f;
    flick_spec.dir_y = 0.0f;
    flick_spec.max_angle_deg = 45.0f;
    flick_spec.min_displacement = 106.0f;
    const uint64_t flick_rule = input_pipe.register_lua_gesture_rule(
        "ark.ext_notes", flick_spec,
        [&](int32_t tid, int32_t, int32_t) {
            if (tid == 1) ++flick_fired_count;
        });
    ARK_CHECK(flick_rule > 0);
    input_pipe.on_touch_begin(fake_game.data(), 1, 640.0f, 504.0f);
    write_field(fake_touch.data(), AI::kCocosTouchPointXOffset, 768.0f); // +128 screen px = +200 world px
    input_pipe.on_continuous_update(fake_game.data());
    ARK_CHECK(flick_fired_count == 1);
    input_pipe.unregister_callback("ark.ext_notes", flick_rule);

    // Finger lifts (end == begin, still NO on_touch_move_active call): MUST immediately clear held flags!
    write_field(fake_game.data(), G::kGameActiveTouchesEndOffset, static_cast<void*>(active_rec.data()));
    input_pipe.on_continuous_update(fake_game.data());
    ARK_CHECK(read_u8(hold1.data(), G::kLogicLongNoteHeldFlag0Offset) == 0);
    ARK_CHECK(read_u8(hold2.data(), G::kLogicLongNoteHeldFlag0Offset) == 0);

    // GameplayContext::handle_custom_long_note_continuation MUST defer to AdvancedInputService
    // (must NOT falsely set HeldFlag via the coarse static sweep bounding box).
    gctx.handle_custom_long_note_continuation(StockNoteKind::Hold, hold1.data(), 5500);
    ARK_CHECK(read_u8(hold1.data(), G::kLogicLongNoteHeldFlag0Offset) == 0);

    // 3. Verify Retry compile without on_scene_exit does NOT fail or accumulate stale archold_groups
    std::string retry_aff;
    PendingAffCarriers retry_pending;
    std::string retry_err;
    ARK_CHECK(lower_custom_aff(notes, kArcholdAff, retry_aff, retry_pending, retry_err));
    ARK_CHECK(retry_pending.size() == 2);

    // 4. Verify Autoplay drives Hold head clipping flag, connected Arc chain LogicArcGroup
    //    unified highlight, ArcColorHandState red-tint clear, and per-session NOT SAVED latch!
    {
        FakeTypeInfo ti_arc{0, "12LogicArcNote"};
        uintptr_t vt_arc_arr[2]{reinterpret_cast<uintptr_t>(&ti_arc), 0};
        void* vt_arc = &vt_arc_arr[1];
        gctx.set_note_vtables(0, reinterpret_cast<uintptr_t>(vt_hold), reinterpret_cast<uintptr_t>(vt_arc), 0, 0);

        alignas(16) std::array<uint8_t, 0x80> shared_arc_group{};
        alignas(16) std::array<uint8_t, 0x60> shared_color_state{};
        write_field(shared_color_state.data(), G::kArcColorStateRedTimerOffset, int32_t{250});
        write_field(shared_color_state.data(), G::kArcColorStateRedStartOffset, int32_t{1000});

        alignas(16) std::array<uint8_t, 0x180> arc1{}, arc2{};
        auto init_arc = [&](auto& buf, int32_t s_ms, int32_t e_ms) {
            write_field(buf.data(), 0, vt_arc);
            write_field(buf.data(), G::kLogicNoteActiveFlagOffset, uint8_t{1});
            write_field(buf.data(), G::kLogicNoteStartTimeMsOffset, s_ms);
            write_field(buf.data(), G::kLogicNoteEndTimeMsOffset, e_ms);
            write_field(buf.data(), G::kLogicArcVoidTypeOffset, int32_t{0});
            write_field(buf.data(), G::kLogicArcGroupPtrOffset, static_cast<void*>(shared_arc_group.data()));
            write_field(buf.data(), G::kLogicArcColorStateOffset, static_cast<void*>(shared_color_state.data()));
        };
        init_arc(arc1, 1000, 2000);
        init_arc(arc2, 2000, 3000);

        write_field(hold1.data(), G::kLogicHoldTouchedFlagOffset, uint8_t{0});
        write_field(hold1.data(), G::kLogicLongNoteHeldFlag0Offset, uint8_t{0});
        write_field(hold1.data(), G::kLogicLongNoteHeldFlag1Offset, uint8_t{0});

        void* autoplay_notes[3] = {arc1.data(), arc2.data(), hold1.data()};
        write_field(fake_game.data(), G::kGameNotesVectorBeginOffset, static_cast<void*>(autoplay_notes));
        write_field(fake_game.data(), G::kGameNotesVectorEndOffset, static_cast<void*>(autoplay_notes + 3));

        input_pipe.reset_session_state();
        ARK_CHECK(input_pipe.set_autoplay("ark.modes", true, 0));
        // Simulate a fresh gameplay session started AFTER set_autoplay was toggled on:
        isolator.begin_gameplay_session("autoplay_chain_song");
        ARK_CHECK(!isolator.should_force_result_not_saved("autoplay_chain_song"));

        // Before arc1 (t = 500): session latched NOT SAVED, chain unlit
        write_field(fake_tl.data(), G::kTimelineOverrideMsOffset, int32_t{500});
        input_pipe.on_continuous_update(fake_game.data());
        ARK_CHECK(isolator.should_force_result_not_saved("autoplay_chain_song"));
        ARK_CHECK(read_u8(shared_arc_group.data(), G::kLogicArcGroupLockFlag2Offset) == 0);
        ARK_CHECK(read_u8(arc1.data(), G::kLogicLongNoteHeldFlag0Offset) == 0);

        // Inside arc1 (t = 1500): arc1 held, shared LogicArcGroup locked/lit for whole chain, red tint cleared
        write_field(fake_tl.data(), G::kTimelineOverrideMsOffset, int32_t{1500});
        input_pipe.on_continuous_update(fake_game.data());
        ARK_CHECK(read_u8(arc1.data(), G::kLogicLongNoteHeldFlag0Offset) == 1);
        ARK_CHECK(read_u8(arc1.data(), G::kLogicLongNoteHeldFlag1Offset) == 1);
        ARK_CHECK(read_u8(shared_arc_group.data(), G::kLogicArcGroupLockFlag0Offset) == 1);
        ARK_CHECK(read_u8(shared_arc_group.data(), G::kLogicArcGroupLockFlag2Offset) == 1);
        float expire_f = 0.0f;
        std::memcpy(&expire_f, shared_arc_group.data() + G::kLogicArcGroupLockExpireMsOffset, sizeof(expire_f));
        ARK_CHECK(std::fabs(expire_f - 2000.0f) < 1e-3f);
        int32_t red_timer = 0;
        std::memcpy(&red_timer, shared_color_state.data() + G::kArcColorStateRedTimerOffset, sizeof(red_timer));
        ARK_CHECK(red_timer == -1);

        // Inside connected arc2 (t = 2500): chain stays continuously lit with refreshed float expire
        write_field(fake_tl.data(), G::kTimelineOverrideMsOffset, int32_t{2500});
        input_pipe.on_continuous_update(fake_game.data());
        ARK_CHECK(read_u8(arc2.data(), G::kLogicLongNoteHeldFlag0Offset) == 1);
        ARK_CHECK(read_u8(shared_arc_group.data(), G::kLogicArcGroupLockFlag2Offset) == 1);
        std::memcpy(&expire_f, shared_arc_group.data() + G::kLogicArcGroupLockExpireMsOffset, sizeof(expire_f));
        ARK_CHECK(std::fabs(expire_f - 3000.0f) < 1e-3f);

        // After chain ends (t = 3500): lock_flag2 released cleanly
        write_field(fake_tl.data(), G::kTimelineOverrideMsOffset, int32_t{3500});
        input_pipe.on_continuous_update(fake_game.data());
        ARK_CHECK(read_u8(shared_arc_group.data(), G::kLogicArcGroupLockFlag2Offset) == 0);

        // Inside hold1 (t = 5500): hold_touched_flag set for Z=0 head clipping + held flags set
        write_field(fake_tl.data(), G::kTimelineOverrideMsOffset, int32_t{5500});
        input_pipe.on_continuous_update(fake_game.data());
        ARK_CHECK(read_u8(hold1.data(), G::kLogicHoldTouchedFlagOffset) == 1);
        ARK_CHECK(read_u8(hold1.data(), G::kLogicLongNoteHeldFlag0Offset) == 1);
        ARK_CHECK(read_u8(hold1.data(), G::kLogicLongNoteHeldFlag1Offset) == 1);

        ARK_CHECK(input_pipe.set_autoplay("ark.modes", false, 0));
    }

    (void)root_h;
    input_pipe.reset_session_state();
    gctx.detach_game_scene(fake_scene.data());
    chart_pipeline.on_chart_destroyed(fake_chart.data());
    chart_pipeline.on_ast_destroyed(fake_ast);
    ui.cleanup_scene(fake_scene.data(), false);
    ui.cleanup_scene(scene_node, false);
}

void test_practice_relaunch_and_specialscene_rewind_restoration() {
    // 1. GameplayTimingService C++ & Lua is_relaunching() lifecycle
    FmodAudioService audio;
    OnlineSyncIsolator isolator;
    GameplayTimingService timing(&audio, &isolator);
    timing.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
    ark::tests::TestLuaBindings bindings;
    bindings.audio = &audio;
    bindings.timing = &timing;
    bindings.isolator = &isolator;
    bindings.sandbox_mode = ARK_SANDBOX_OFFLINE;
    ark::tests::TestLuaHost lua(std::move(bindings));

    int fake_scene_a = 1;
    int fake_scene_b = 2;
    timing.attach_scene(&fake_scene_a);
    ARK_CHECK(!timing.is_relaunching());
    ARK_CHECK(timing.set_clock_rate(0.5f));
    ARK_CHECK(timing.set_preserve_scroll_speed(true));
    ARK_CHECK(timing.set_note_hide_before_ms(10000));
    run_script(lua, "test.relaunch_probe", "assert(ark.game.is_relaunching() == false)");

    timing.handle_relaunch_pre(&fake_scene_a, 0);
    ARK_CHECK(timing.is_relaunching());
    run_script(lua, "test.relaunch_probe", "assert(ark.game.is_relaunching() == true)");
    timing.detach_scene(&fake_scene_a);
    ARK_CHECK(timing.is_relaunching());
    ARK_CHECK(std::fabs(timing.adjust_chart_scroll_speed(5.0f) - 10.0f) < 1e-4f);
    ARK_CHECK(timing.note_hide_before_ms() == 10000);

    // Entering the new scene clears relaunching state cleanly
    timing.attach_scene(&fake_scene_b);
    ARK_CHECK(!timing.is_relaunching());
    run_script(lua, "test.relaunch_probe", "assert(ark.game.is_relaunching() == false)");
    timing.detach_scene(&fake_scene_b);

    // 1b. GameplayTimingService::compute_seek_delta across the GameTimeline seek==0 (-3000ms) discontinuity
    ARK_CHECK(GameplayTimingService::compute_seek_delta(-2496, 0, 11900) == 11396);     // pre-roll -> positive
    ARK_CHECK(GameplayTimingService::compute_seek_delta(11900, 11396, 25500) == 13600); // positive -> positive
    ARK_CHECK(GameplayTimingService::compute_seek_delta(5000, 4000, 2500) == -2500);    // rewind within positive
    ARK_CHECK(GameplayTimingService::compute_seek_delta(5000, 4000, -2500) == -4500);   // rewind across seek<=0

    // 1c. FmodAudioService::play_sfx_file auto-preloads before playSFX and catches map::at std::out_of_range
    {
        static std::vector<std::string> preloaded;
        static bool fail_preload = false;
        preloaded.clear();
        fail_preload = false;
        AudioProviderApiTable fake_prov{};
        fake_prov.preload_sfx = [](void*, const char* path) {
            if (!fail_preload && path) preloaded.emplace_back(path);
        };
        fake_prov.play_sfx = [](void*, const char* path, bool, bool, float, int, int) {
            if (!path || std::find(preloaded.begin(), preloaded.end(), std::string(path)) == preloaded.end()) {
                throw std::out_of_range("map::at: key not found");
            }
        };
        fake_prov.stop_sfx = [](void*, const char* path) {
            if (!path || std::find(preloaded.begin(), preloaded.end(), std::string(path)) == preloaded.end()) {
                throw std::out_of_range("map::at: key not found");
            }
        };
        int fake_provider_obj = 1;
        FmodAudioService sfx_audio;
        sfx_audio.bind_provider_table(fake_prov, false);
        sfx_audio.set_provider_override(&fake_provider_obj);
        ARK_CHECK(sfx_audio.play_sfx_file("/custom/sound/ping.ogg", false, 1.0f));
        ARK_CHECK(preloaded.size() == 1 && preloaded[0] == "/custom/sound/ping.ogg");
        fail_preload = true;
        ARK_CHECK(!sfx_audio.play_sfx_file("/custom/sound/missing.ogg", false, 1.0f));
        ARK_CHECK(!sfx_audio.stop_sfx_file("/custom/sound/missing.ogg"));
    }

    // 2. A new range rebuilds the chart once. The rebuilt scene, Retry and the loop boundary
    //    all prepare the segment with the same real-time lead-in.
    run_with_fixture(lua, "ark.practice", R"LUA(
        local enter, leave, frame, open, confirm
        local rate, speed_hold, cutoff, relaunching_flag = 1.0, false, nil, false
        local restarts, seeks, time = {}, {}, 0
        local ark = {
            settings = { add_category = function() end, add_toggle = function() end,
                get_option = function() return 1 end, enable_native_page_injection = function() end },
            platform = {
                show_input = function(_, _, _, _, _, fn) confirm = fn; return 1 end,
                show_alert = function(_, value) error(value) end
            },
            audio = { get_length_ms = function() return 90000 end },
            game = {
                timeline_ready = function() return true end,
                get_not_saved_state = function()
                    return { builders_hooked = 5, online_eligible_hooked = true, normal_submit_hooked = true }
                end,
                get_chart_time_ms = function() return time end,
                set_not_saved = function(v) assert(v) end,
                set_clock_rate = function(v) rate = v; return true end,
                set_preserve_scroll_speed = function(v) speed_hold = v; return true end,
                set_note_hide_before_ms = function(v) cutoff = v; return true end,
                is_relaunching = function() return relaunching_flag end,
                seek_to = function(ms, with_audio) seeks[#seeks + 1] = { ms = ms, audio = with_audio }; return true end,
                restart_at = function(ms) relaunching_flag = true; restarts[#restarts + 1] = ms; return true end,
            },
            ui = { add_pause_button = function(_, _, fn) open = fn; return 1 end,
                   remove_pause_button = function() end },
            events = {
                on_scene_enter = function(fn)
                    local prev = enter
                    enter = function(...) if prev then prev(...) end; fn(...) end
                end,
                on_scene_exit = function(fn) leave = fn end,
                on_frame = function(fn) frame = fn end,
            },
            get_sandbox_mode = function() return "offline" end,
            log = function(level, msg) if level ~= "info" then error(msg) end end,
        }
    )LUA", R"LUA(
        enter("GameScene", 10)
        -- Open text input fallback (no create_draw_node in fixture) and set A=10s, B=30s, rate=0.5, loop=1
        open()
        confirm(true, "10, 30, 0.5, 1")
        assert(rate == 0.5 and cutoff == 10000 and restarts[1] == 8500 and relaunching_flag == true)

        -- Old GameScene exits during relaunch: rate & cutoff MUST remain intact for LogicChart::create!
        leave("GameScene", 10)
        assert(rate == 0.5 and cutoff == 10000)

        -- New GameScene enters (relaunch completed); opening PauseLayer MUST NOT reset range
        relaunching_flag = false
        enter("GameScene", 20)
        enter("PauseLayer", 99)
        time = -2950
        frame(0, {})
        assert(#seeks == 1 and seeks[1].ms == 8500 and seeks[1].audio == true)
        time = 30000
        frame(0, {})
        assert(#restarts == 1 and #seeks == 2 and seeks[2].ms == 8500)

        -- Editing only B still builds a fresh chart.
        open()
        confirm(true, "10, 32, 0.5, 1")
        assert(#restarts == 2 and restarts[2] == 8500)
        leave("GameScene", 20)
        relaunching_flag = false
        enter("GameScene", 21)
        time = -2950
        frame(0, {})
        assert(#seeks == 3 and seeks[3].ms == 8500)

        -- Native Pause -> Retry: relaunching_flag becomes true while restarting == false
        relaunching_flag = true
        leave("GameScene", 21)
        assert(rate == 0.5 and cutoff == 10000)

        -- 3000 ms of real time at 0.5x is 1500 ms of chart time.
        relaunching_flag = false
        enter("GameScene", 30)
        time = 0
        frame(0, {})
        assert(#seeks == 4 and seeks[4].ms == 8500 and seeks[4].audio == true)
        -- One-shot: subsequent frame does not seek again
        time = 8700
        frame(0, {})
        assert(#seeks == 4)

        -- Genuine exit to NormalGameResultScene clears controls & range completely
        leave("GameScene", 30)
        assert(rate == 1 and speed_hold == false and cutoff == nil)
        enter("NormalGameResultScene", 40)
        enter("GameScene", 50)
        assert(rate == 1 and speed_hold == false and cutoff == nil)
    )LUA");

    // 3. ark.specialscene_runtime: restore dirty switches & screen shader on rewind (without on_setup)
    //    AND on GameScene exit, fast-forward animate_layer & fade_node during rewind replay,
    //    and activate cleanly when GameLoadingScene fires on_scene_enter before GameScene::init.
    run_with_fixture(lua, "ark.specialscene_runtime", R"LUA(
        local real = ark
        local scene_init, enter, frame, leave
        local time, chart_ready = 0, true
        local hud, health, masked = true, true, false
        local shader_active, shader_clears = false, 0
        local layer_pos, layer_op, hud_op = { 0, 0 }, 255, 255
        local moves, fades = {}, {}
        local spec = '{"version":1,"scenes":[{"id":"rewind_fix","repeatable":1,"replay_conditions":{"all":[]},'
            .. '"events":['
            .. '{"at_ms":500,"actions":['
            .. '{"op":"create_layer","id":"bg","file":"./img.png","x":0,"y":0},'
            .. '{"op":"animate_layer","id":"bg","x":100,"y":200,"from_opacity":250,"opacity":50,"duration_ms":1000,"easing":"linear"}'
            .. ']},'
            .. '{"at_ms":800,"actions":[{"op":"fade_node","root":"hud","from_opacity":255,"opacity":55,"duration_ms":400,"easing":"linear"}]},'
            .. '{"at_ms":2000,"actions":['
            .. '{"op":"show_hud","enabled":false},'
            .. '{"op":"show_health","enabled":false},'
            .. '{"op":"mask_song_info","enabled":true},'
            .. '{"op":"screen_shader","shader":"./fx.fsh"}'
            .. ']}]}]}'
        local ark = {
            json = real.json,
            events = { on_scene_init = function(fn) scene_init = fn end,
                       on_scene_enter = function(fn) enter = fn end,
                       on_frame = function(fn) frame = fn end,
                       on_scene_exit = function(fn) leave = fn end },
            get_sandbox_mode = function() return "offline" end,
            vfs = {
                read_song_text = function(id, name)
                    if id == "rewind_fix" and name == "specialscene.json" then return spec end
                end,
                find_song_asset = function(id, rel)
                    if id == "rewind_fix" and (rel == "img.png" or rel == "fx.fsh") then
                        return "/fixture/" .. rel
                    end
                end,
            },
            game = {
                get_scene = function(root)
                    return { root = root, hud = chart_ready and 77 or 0,
                             chart = { song_id = chart_ready and "rewind_fix" or nil }, state = {} }
                end,
                get_chart_time_ms = function() return time end,
                get_state = function() return {} end,
            },
            gfx = {
                set_hud_visible = function(v) hud = v; return true end,
                set_health_visible = function(v) health = v; return true end,
                mask_song_info = function(v) masked = v; return true end,
                compile_shader_file = function() return true end,
                apply_screen_shader = function() shader_active = true; return true end,
                clear_screen_shader = function() shader_active = false; shader_clears = shader_clears + 1; return true end,
            },
            ui = {
                create_sprite = function() layer_pos = { 0, 0 }; layer_op = 255; return 41 end,
                is_valid = function(h) return h == 41 end,
                remove = function() end,
                get_pos = function() return layer_pos[1], layer_pos[2] end,
                set_pos = function(_, x, y) layer_pos = { x, y } end,
                set_opacity = function(h, o)
                    if h == 41 then layer_op = o elseif h == 77 then hud_op = o end
                end,
            },
            fx = {
                move = function(h, x1, y1, x2, y2, dur) moves[#moves + 1] = { h = h, x1 = x1, y1 = y1, x2 = x2, y2 = y2, dur = dur }; return 1 end,
                fade = function(h, o1, o2, dur) fades[#fades + 1] = { h = h, o1 = o1, o2 = o2, dur = dur }; return 1 end,
            },
            storage = { get_bool = function() return false end, set_bool = function() return true end,
                        save = function() return true end },
            log = function(_, msg) error(msg) end,
        }
    )LUA", R"LUA(
        enter("GameScene", 9)
        time = 2500
        frame(0, {})
        assert(hud == false and health == false and masked == true and shader_active == true)

        -- Rewind to 1000ms: NO on_setup exists, yet switches & shader MUST restore to stock defaults,
        -- animate_layer (500..1500ms -> 50% elapsed) MUST jump to (50, 100), opacity=150, dur=0.5s,
        -- fade_node (800..1200ms -> 50% elapsed) MUST jump to opacity=155, dur=0.2s!
        moves, fades = {}, {}
        time = 1000
        frame(0, {})
        assert(hud == true and health == true and masked == false and shader_active == false)
        assert(math.abs(layer_pos[1] - 50) < 1e-3 and math.abs(layer_pos[2] - 100) < 1e-3)
        assert(layer_op == 150)
        assert(#moves == 1 and math.abs(moves[1].dur - 0.5) < 1e-3)
        assert(hud_op == 155)
        assert(#fades == 2 and math.abs(fades[2].dur - 0.2) < 1e-3)

        -- Re-trigger 2000ms mutations, then exit GameScene: MUST restore switches AND clear screen shader!
        time = 2500
        frame(0, {})
        assert(hud == false and health == false and masked == true and shader_active == true)
        local clears_before = shader_clears
        leave("GameScene", 9)
        assert(hud == true and health == true and masked == false and shader_active == false)
        assert(shader_clears == clears_before + 1)

        -- Delayed GameScene::init (Android GameLoadingScene fires on_scene_enter BEFORE GameScene::init):
        -- song_id is nil at on_scene_enter, then becomes available at on_scene_init -> MUST activate cleanly!
        chart_ready = false
        enter("GameScene", 12)
        time = 2500
        frame(0, {})
        assert(hud == true)
        chart_ready = true
        scene_init("GameScene", 12)
        frame(0, {})
        assert(hud == false and health == false and masked == true and shader_active == true)
        leave("GameScene", 12)
        assert(hud == true and health == true and masked == false and shader_active == false)
    )LUA");
}

namespace {

struct LegacyExtNotesHarness {
    NotePipelineService notes;
    OnlineSyncIsolator isolation;
    ChartCompilationService chart{&isolation};
    AdvancedInputService input{nullptr, &isolation};
    SettingsRegistry settings;
    NativeMenuService menu{&settings};
    FmodAudioService audio;
    ark::core::VirtualFileSystem vfs;
    GameplayTimingService timing{&audio, &isolation};
    MockNodeOps* ops_raw = nullptr;
    CocosBridge ui;
    GameplayContext gctx;
    GraphicsMediaService gfx;
    std::unique_ptr<ark::tests::TestLuaHost> lua;

    LegacyExtNotesHarness()
        : ui([this] {
              auto m = std::make_unique<MockNodeOps>();
              ops_raw = m.get();
              return m;
          }()),
          gctx(&ui, &isolation, nullptr),
          gfx(&ui, &gctx) {
        chart.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
        timing.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
        gctx.bind_note_pipeline(&notes);
        gctx.bind_chart_pipeline(&chart);
        ark::tests::TestLuaBindings bindings;
        bindings.vfs = &vfs;
        bindings.audio = &audio;
        bindings.timing = &timing;
        bindings.notes = &notes;
        bindings.chart_pipeline = &chart;
        bindings.input_pipeline = &input;
        bindings.settings = &settings;
        bindings.native_menu = &menu;
        bindings.ui = &ui;
        bindings.gameplay = &gctx;
        bindings.gfx = &gfx;
        bindings.sandbox_mode = ARK_SANDBOX_OFFLINE;
        bindings.isolator = &isolation;
        lua = std::make_unique<ark::tests::TestLuaHost>(std::move(bindings));
        lua->set_mod_experimental_apis("ark.ext_notes", true);
    }
};

} // namespace

void test_legacy_mulimuli_aff_preprocess_and_lowering() {
    using namespace ark::bindings;

    // 1. AffDocument preserves custom 10th arctype tokens (hold, hold_15, designant) across round-trip
    {
        constexpr std::string_view kSample =
            "AudioOffset:0\n-\n"
            "timing(0,142.00,4.00);\n"
            "arc(0,692,-0.44,1.05,si,1.00,1.00,0,none,hold);\n"
            "arc(1615,2307,-0.50,0.99,si,1.00,1.00,0,none,hold_15);\n"
            "arc(2000,2500,0.00,1.00,s,1.00,1.00,0,none,designant);\n"
            "arc(2600,3000,0.00,1.00,s,1.00,1.00,0,none,true)[arctap(2600)];\n";
        const auto doc = AffDocument::parse(kSample);
        ARK_CHECK(doc.events.size() == 5);
        ARK_CHECK(doc.events[1].arctype == "hold" && !doc.events[1].is_skyline);
        ARK_CHECK(doc.events[2].arctype == "hold_15" && !doc.events[2].is_skyline);
        ARK_CHECK(doc.events[3].arctype == "designant" && !doc.events[3].is_skyline);
        ARK_CHECK(doc.events[4].arctype == "true" && doc.events[4].is_skyline);
        const std::string rt = doc.serialize();
        ARK_CHECK(rt.find(",hold);") != std::string::npos);
        ARK_CHECK(rt.find(",hold_15);") != std::string::npos);
        ARK_CHECK(rt.find(",designant);") != std::string::npos);
        ARK_CHECK(rt.find(",true)[arctap(2600)];") != std::string::npos);
    }

    // 2. Generic ChartCompilationService::on_aff_preprocess + ark.ext_notes full mulimuli AFF lowering E2E
    LegacyExtNotesHarness h;
    constexpr std::string_view kConfigurableMods[]{
        "ark.ext_notes", "ark.arctap_sfx_patch", "ark.practice",
        "ark.special_challenge", "ark.custom_importer"
    };
    for (const auto mod_id : kConfigurableMods) {
        run_script(*h.lua, mod_id, source(mod_id));
        ARK_CHECK(h.settings.has_mod_config(mod_id));
    }

    ARK_CHECK(h.notes.registered_aff_carrier("flick") == StockNoteKind::Tap);
    ARK_CHECK(h.notes.registered_aff_carrier("longnote") == StockNoteKind::Tap);
    ARK_CHECK(h.notes.registered_aff_carrier("longhold") == StockNoteKind::Hold);
    ARK_CHECK(h.notes.registered_aff_carrier("archold") == StockNoteKind::Hold);
    ARK_CHECK(h.chart.has_aff_preprocessors() && h.chart.status().registered_aff_preprocessors >= 1);

    constexpr std::string_view kMulimuliAff =
        "AudioOffset:0\n-\ntiming(0,142.00,4.00);\n"
        "arc(0,692,-0.44,1.05,si,1.00,1.00,0,none,hold);\n"
        "arc(0,692,0.51,1.50,so,1.00,1.00,0,none,hold);\n"
        "(0,4);\nlongnote(2,4,231);\nflick(923,0.27,1.05,1.00,right);\n"
        "longnote(2,4,923);\nflick(1385,-0.10,0.68,1.00,left);\nlonghold(3,4,1385,2077);\n"
        "arc(1615,2307,-0.50,0.99,si,1.00,1.00,0,none,hold_15);\n"
        "arc(1615,2307,0.45,1.44,so,1.00,1.00,0,none,hold_15);\n"
        "arc(1615,2307,1.00,-0.50,si,1.00,1.00,0,none,hold_16);\n"
        "arc(1615,2307,1.50,0.45,so,1.00,1.00,0,none,hold_16);\n"
        "arc(3231,3923,1.00,-0.50,si,1.00,1.00,0,none,hold);\n"
        "arc(3231,3923,1.50,0.45,so,1.00,1.00,0,none,hold);\n"
        "longhold(3,4,3231,3923);\nflick(6462,-0.50,1.50,1.00,left);\n(6462,4);\n";

    std::string preprocessed;
    ARK_CHECK(h.chart.run_aff_preprocessors(kMulimuliAff, preprocessed));
    ARK_CHECK(preprocessed.find("arc(") == std::string::npos);
    ARK_CHECK(preprocessed.find("archold(0,692,") != std::string::npos);
    ARK_CHECK(preprocessed.find("archold(1615,2307,") != std::string::npos);
    ARK_CHECK(preprocessed.find(",hold_15);") != std::string::npos);
    ARK_CHECK(preprocessed.find(",hold_16);") != std::string::npos);

    std::string native_aff;
    PendingAffCarriers pending;
    std::string lower_err;
    const bool lowered_ok = lower_custom_aff(h.notes, preprocessed, native_aff, pending, lower_err);
    if (!lowered_ok) std::cerr << "mulimuli lowering error: " << lower_err << '\n';
    ARK_CHECK(lowered_ok && pending.size() == 11);
    ARK_CHECK(native_aff.find("longnote(") == std::string::npos &&
              native_aff.find("longhold(") == std::string::npos &&
              native_aff.find("archold(") == std::string::npos &&
              native_aff.find("flick(") == std::string::npos &&
              native_aff.find(",hold") == std::string::npos);
    ARK_CHECK(h.isolation.is_force_not_saved());

    h.chart.unregister_mod("ark.ext_notes");
    ARK_CHECK(!h.chart.has_aff_preprocessors());
}

void test_legacy_camera_mask_and_3d_sprite_quad_primitives() {
    using namespace ark::bindings;
    LegacyExtNotesHarness h;
    MockNode* scene_node = h.ops_raw->alloc_node("FakeGameScene");
    const ArkNodeHandle root_h = h.ui.register_scene_root(scene_node, "GameScene");
    const ArkNodeHandle child_sp = h.ui.create_sprite("ark.ext_notes", root_h, "img/flick_head_left.png", 10);
    ARK_CHECK(child_sp != kInvalidNodeHandle);

    run_script(*h.lua, "ark.ext_notes",
               "assert(ark.ui.get_camera_mask(" + std::to_string(root_h) + ") == 1)\n"
               "assert(ark.ui.set_camera_mask(" + std::to_string(root_h) + ", 2, true))\n"
               "assert(ark.ui.get_camera_mask(" + std::to_string(root_h) + ") == 2)\n"
               "assert(ark.ui.get_camera_mask(" + std::to_string(child_sp) + ") == 2)\n");

    std::vector<uint8_t> fake_scene(GameplaySeams::kGameSceneSizeBytes, 0);
    std::vector<uint8_t> fake_track(GameplaySeams::kTrackLayerSizeBytes, 0);
    std::vector<uint8_t> fake_cam_ctrl(CocosCameraOffsets::kCameraControllerCameraPtr + sizeof(void*), 0);
    std::vector<uint8_t> fake_camera(0x460, 0);
    const uint16_t kUser1Flag = 2u;
    std::memcpy(fake_camera.data() + CocosCameraOffsets::kCameraFlag, &kUser1Flag, sizeof(kUser1Flag));
    void* cam_ptr = fake_camera.data();
    void* cc_ptr = fake_cam_ctrl.data();
    void* tr_ptr = fake_track.data();
    std::memcpy(fake_cam_ctrl.data() + CocosCameraOffsets::kCameraControllerCameraPtr, &cam_ptr, sizeof(cam_ptr));
    std::memcpy(fake_track.data() + GameplaySeams::kTrackLayerCameraOffset, &cc_ptr, sizeof(cc_ptr));
    std::memcpy(fake_scene.data() + GameplaySeams::kGameSceneTrackLayerOffset, &tr_ptr, sizeof(tr_ptr));
    h.gctx.attach_game_scene(fake_scene.data(), "mulimuli", 2);
    ARK_CHECK(h.gctx.track_camera_mask() == 2u);
    run_script(*h.lua, "ark.ext_notes", "assert(ark.game.get_track_camera_mask() == 2)");
    h.gctx.detach_game_scene(fake_scene.data());

    const std::string so_path = ark::tests::find_baseline_so_path();
    if (!so_path.empty()) {
        OfflineElf64Image elf;
        ARK_CHECK(elf.load(so_path));
        ark::core::RttiResolver rtti(elf);
        rtti.build_index();
        h.gfx.bind_host(elf, nullptr, &rtti);
        const auto* sp_cls = rtti.find_class("N7cocos2d6SpriteE");
        ARK_CHECK(sp_cls != nullptr && sp_cls->vtable_vaddr != 0);
        if (sp_cls) {
            std::vector<uint8_t> raw_sprite(0x480, 0);
            std::memcpy(raw_sprite.data(), &sp_cls->vtable_vaddr, sizeof(uintptr_t));
            const ArkQuadVertex3D init_quad[4] = {
                {0.0f, 100.0f, 0.0f, 200, 150, 50, 180, 0.10f, 0.20f},
                {0.0f,   0.0f, 0.0f, 200, 150, 50, 180, 0.10f, 0.90f},
                {100.f,100.0f, 0.0f, 200, 150, 50, 180, 0.80f, 0.20f},
                {100.f,  0.0f, 0.0f, 200, 150, 50, 180, 0.80f, 0.90f},
            };
            ARK_CHECK(h.gfx.set_sprite_quad_vertices(raw_sprite.data(), init_quad));
            const ArkNodeHandle sp_h = h.ui.wrap_mod_node("ark.ext_notes", raw_sprite.data(), scene_node, root_h);
            ARK_CHECK(sp_h != kInvalidNodeHandle);
            run_script(*h.lua, "ark.ext_notes",
                       "local h = " + std::to_string(sp_h) + "\n"
                       "local q0 = assert(ark.gfx.get_sprite_quad_3d(h))\n"
                       "assert(math.abs(q0[1].u - 0.10) < 1e-4 and q0[1].r == 200 and q0[1].a == 180)\n"
                       "assert(ark.gfx.set_sprite_quad_3d(h, {\n"
                       "  {x = -50, y = 110, z = -30}, {x = -50, y = 0, z = 0},\n"
                       "  {x = 56, y = 110, z = -30}, {x = 56, y = 0, z = 0},\n"
                       "}))\n"
                       "local q1 = assert(ark.gfx.get_sprite_quad_3d(h))\n"
                       "assert(math.abs(q1[1].x - (-50)) < 1e-4 and math.abs(q1[1].z - (-30)) < 1e-4)\n"
                       "assert(q1[1].r == 200 and q1[1].g == 150 and q1[1].b == 50 and q1[1].a == 180)\n"
                       "assert(math.abs(q1[1].u - 0.10) < 1e-4 and math.abs(q1[4].v - 0.90) < 1e-4)\n");
        }
    } else {
        ARK_NOTE_SKIPPED_BASELINE_SO("test_legacy_mods:sprite_quad_3d_rtti");
    }
    h.ui.cleanup_scene(scene_node, false);
}

void test_legacy_nested_arctap_render_and_world_z() {
    using namespace ark::bindings;
    LegacyExtNotesHarness h;
    run_script(*h.lua, "ark.ext_notes", source("ark.ext_notes"));
    auto& notes = h.notes;
    auto& gctx = h.gctx;

    // 1. Nested RenderArcNote -> child RenderArcTapNote update runs custom render() callbacks
    {
        static auto fake_set_f32 = [](void*, float) {};
        static auto fake_set_vec3 = [](void*, const bindings::RawVec3&) {};
        static auto fake_set_u8 = [](void*, uint8_t) {};
        static auto fake_set_visible = [](void* self, bool vis) {
            static_cast<uint8_t*>(self)[bindings::CocosNodeOffsets::kVisible] = vis ? 1u : 0u;
        };
        std::array<void*, 170> fake_vt{};
        fake_vt[bindings::CocosNodeSlots::kSetScaleX] = reinterpret_cast<void*>(+fake_set_f32);
        fake_vt[bindings::CocosNodeSlots::kSetScaleY] = reinterpret_cast<void*>(+fake_set_f32);
        fake_vt[bindings::CocosNodeSlots::kSetScaleZ] = reinterpret_cast<void*>(+fake_set_f32);
        fake_vt[bindings::CocosNodeSlots::kSetRotation3D] = reinterpret_cast<void*>(+fake_set_vec3);
        fake_vt[bindings::CocosNodeSlots::kSetPosition3D] = reinterpret_cast<void*>(+fake_set_vec3);
        fake_vt[bindings::CocosNodeSlots::kSetOpacity] = reinterpret_cast<void*>(+fake_set_u8);
        fake_vt[bindings::CocosNodeSlots::kSetVisible] = reinterpret_cast<void*>(+fake_set_visible);

        std::vector<uint8_t> logic_arc(0x180, 0), logic_arctap(0x100, 0);
        std::vector<uint8_t> render_arc(0x320, 0), render_arctap(0x320, 0);
        void* vt_ptr = fake_vt.data();
        std::memcpy(render_arc.data(), &vt_ptr, sizeof(vt_ptr));
        std::memcpy(render_arctap.data(), &vt_ptr, sizeof(vt_ptr));
        void* la_ptr = logic_arc.data();
        void* lat_ptr = logic_arctap.data();
        std::memcpy(render_arc.data() + GameplaySeams::kRenderNoteLogicNoteOffset, &la_ptr, sizeof(la_ptr));
        std::memcpy(render_arctap.data() + GameplaySeams::kRenderNoteLogicNoteOffset, &lat_ptr, sizeof(lat_ptr));
        render_arc[bindings::CocosNodeOffsets::kVisible] = 1;
        render_arctap[bindings::CocosNodeOffsets::kVisible] = 1;
        render_arctap[bindings::CocosNodeOffsets::kRealOpacity] = 255;

        CustomNoteMetadata flick_meta{};
        flick_meta.owner_mod_id = "ark.ext_notes";
        flick_meta.custom_type = "flick_left";
        flick_meta.type_keyword = "flick";
        notes.attach_logic_note(logic_arctap.data(), flick_meta);

        struct NestedState { NotePipelineService* pipeline = nullptr; void* child_render = nullptr; bool child_ran = false; };
        static NestedState g_nested{};
        g_nested = {&notes, render_arctap.data(), false};
        auto orig_arc_fn = +[](void*, int32_t t) {
            g_nested.pipeline->handle_native_render_update(
                StockNoteKind::ArcTap, g_nested.child_render, t,
                +[](void* self, int32_t) {
                    static_cast<uint8_t*>(self)[bindings::CocosNodeOffsets::kVisible] = 1;
                    g_nested.child_ran = true;
                });
        };
        notes.handle_native_render_update(StockNoteKind::Arc, render_arc.data(), 900, orig_arc_fn);
        ARK_CHECK(g_nested.child_ran && render_arctap[bindings::CocosNodeOffsets::kVisible] == 0);
        notes.forget_logic_note(logic_arctap.data());
    }

    // 2. LogicArcTapNote live world_z comes from LogicNote +0x30 even when local _positionZ is 0.0f
    {
        constexpr uintptr_t kArcVt = 0x3003ull, kArcTapVt = 0x3004ull;
        std::vector<uint8_t> scene_buf(GameplaySeams::kGameSceneSizeBytes, 0);
        std::vector<uint8_t> game_buf(0x160, 0), chart_buf(0x140, 0), tl_buf(0x50, 0);
        std::vector<uint8_t> arc_buf(0x180, 0), arctap_buf(0x100, 0);
        std::vector<uint8_t> arc_rn(0x320, 0), arctap_rn(0x320, 0);

        void* game_p = game_buf.data();
        void* chart_p = chart_buf.data();
        void* tl_p = tl_buf.data();
        std::memcpy(scene_buf.data() + GameplaySeams::kGameSceneGameModelOffset, &game_p, sizeof(game_p));
        std::memcpy(scene_buf.data() + GameplaySeams::kGameSceneLogicChartOffset, &chart_p, sizeof(chart_p));
        std::memcpy(game_buf.data() + GameplaySeams::kGameLogicChartOffset, &chart_p, sizeof(chart_p));
        std::memcpy(game_buf.data() + GameplaySeams::kGameTimelineOffset, &tl_p, sizeof(tl_p));
        const int32_t cur_ms = 500;
        tl_buf[GameplaySeams::kTimelineUseOverrideOffset] = 1;
        std::memcpy(tl_buf.data() + GameplaySeams::kTimelineOverrideMsOffset, &cur_ms, sizeof(cur_ms));

        std::memcpy(arc_buf.data(), &kArcVt, sizeof(kArcVt));
        std::memcpy(arctap_buf.data(), &kArcTapVt, sizeof(kArcTapVt));
        const int32_t t_ms = 923, t_end = 924, void_type = 1, progress_z = -2450;
        const float arc_world_x = 136.0f, arc_world_z = -2450.0f;
        std::memcpy(arc_buf.data() + GameplaySeams::kLogicNoteStartTimeMsOffset, &t_ms, sizeof(t_ms));
        std::memcpy(arc_buf.data() + GameplaySeams::kLogicNoteEndTimeMsOffset, &t_end, sizeof(t_end));
        std::memcpy(arc_buf.data() + GameplaySeams::kLogicArcVoidTypeOffset, &void_type, sizeof(void_type));
        void* arc_rn_p = arc_rn.data();
        std::memcpy(arc_buf.data() + GameplaySeams::kLogicNoteRenderNoteOffset, &arc_rn_p, sizeof(arc_rn_p));
        std::memcpy(arc_rn.data() + bindings::CocosNodeOffsets::kPosition, &arc_world_x, sizeof(arc_world_x));
        std::memcpy(arc_rn.data() + bindings::CocosNodeOffsets::kPositionZ, &arc_world_z, sizeof(arc_world_z));

        std::memcpy(arctap_buf.data() + GameplaySeams::kLogicNoteStartTimeMsOffset, &t_ms, sizeof(t_ms));
        std::memcpy(arctap_buf.data() + GameplaySeams::kLogicNoteEndTimeMsOffset, &t_ms, sizeof(t_ms));
        std::memcpy(arctap_buf.data() + bindings::ChartCompilationSignatures::kLogicNoteProgressZOffset,
                    &progress_z, sizeof(progress_z));
        void* at_rn_p = arctap_rn.data();
        std::memcpy(arctap_buf.data() + GameplaySeams::kLogicNoteRenderNoteOffset, &at_rn_p, sizeof(at_rn_p));

        std::vector<void*> taps = {arctap_buf.data()};
        void* taps_b = taps.data();
        void* taps_e = taps.data() + taps.size();
        std::memcpy(arc_buf.data() + GameplaySeams::kLogicArcArcTapsBeginOffset, &taps_b, sizeof(taps_b));
        std::memcpy(arc_buf.data() + GameplaySeams::kLogicArcArcTapsEndOffset, &taps_e, sizeof(taps_e));

        std::vector<void*> all = {arc_buf.data()};
        void* all_b = all.data();
        void* all_e = all.data() + all.size();
        std::memcpy(game_buf.data() + GameplaySeams::kGameNotesVectorBeginOffset, &all_b, sizeof(all_b));
        std::memcpy(game_buf.data() + GameplaySeams::kGameNotesVectorEndOffset, &all_e, sizeof(all_e));

        gctx.set_note_vtables(0x3001ull, 0x3002ull, kArcVt, kArcTapVt, 0);
        gctx.attach_game_scene(scene_buf.data(), "mulimuli", 2);
        const auto live = gctx.query_active_notes(150, 1400, true, false);
        bool found_arctap = false;
        for (const auto& s : live) {
            if (s.kind == NoteKind::ArcTap) {
                found_arctap = true;
                ARK_CHECK(std::fabs(s.world_z - (-2450.0f)) < 0.1f && std::fabs(s.world_x - 136.0f) < 0.1f);
            }
        }
        ARK_CHECK(found_arctap);
        gctx.detach_game_scene(scene_buf.data());
    }
}

void test_legacy_flick_carrier_hiding_and_judge_coords() {
    using namespace ark::bindings;
    LegacyExtNotesHarness h;
    run_script(*h.lua, "ark.ext_notes", source("ark.ext_notes"));
    auto& notes = h.notes;

    static std::array<void*, 170> fake_rn_vtable{};
    fake_rn_vtable.fill(nullptr);
    auto noop_vec3 = +[](void*, const bindings::RawVec3&) {};
    auto noop_f32 = +[](void*, float) {};
    auto noop_u8 = +[](void*, uint8_t) {};
    auto noop_bool = +[](void*, bool) {};
    fake_rn_vtable[bindings::CocosNodeSlots::kSetPosition3D] = reinterpret_cast<void*>(noop_vec3);
    fake_rn_vtable[bindings::CocosNodeSlots::kSetRotation3D] = reinterpret_cast<void*>(noop_vec3);
    fake_rn_vtable[bindings::CocosNodeSlots::kSetScaleX] = reinterpret_cast<void*>(noop_f32);
    fake_rn_vtable[bindings::CocosNodeSlots::kSetScaleY] = reinterpret_cast<void*>(noop_f32);
    fake_rn_vtable[bindings::CocosNodeSlots::kSetScaleZ] = reinterpret_cast<void*>(noop_f32);
    fake_rn_vtable[bindings::CocosNodeSlots::kSetOpacity] = reinterpret_cast<void*>(noop_u8);
    fake_rn_vtable[bindings::CocosNodeSlots::kSetVisible] = reinterpret_cast<void*>(noop_bool);

    alignas(16) std::array<uint8_t, 0x300> fake_rn{};
    void* vt_ptr = fake_rn_vtable.data();
    std::memcpy(fake_rn.data(), &vt_ptr, sizeof(vt_ptr));
    uint8_t vis_true = 1;
    float one = 1.0f;
    std::memcpy(fake_rn.data() + bindings::CocosNodeOffsets::kVisible, &vis_true, 1);
    std::memcpy(fake_rn.data() + bindings::CocosNodeOffsets::kScaleX, &one, 4);
    std::memcpy(fake_rn.data() + bindings::CocosNodeOffsets::kScaleY, &one, 4);
    std::memcpy(fake_rn.data() + bindings::CocosNodeOffsets::kScaleZ, &one, 4);

    // 1. Wide longnote (lanes 2..4 -> min_x=-425, max_x=850 -> center=+212.5)
    alignas(16) std::array<uint8_t, 0x100> wide_ln{};
    CustomNoteMetadata wide_meta{};
    wide_meta.owner_mod_id = "ark.ext_notes";
    wide_meta.type_keyword = "longnote";
    wide_meta.custom_type = "longnote";
    wide_meta.timing_ms = 231;
    wide_meta.hitbox = NoteHitbox{NoteHitboxPlane::GroundXZ, -425.0f, 850.0f, -500.0f, 500.0f, 0.0f};
    notes.attach_logic_note(wide_ln.data(), wide_meta);
    void* ln_ptr = wide_ln.data();
    std::memcpy(fake_rn.data() + GameplaySeams::kRenderNoteLogicNoteOffset, &ln_ptr, sizeof(ln_ptr));
    notes.handle_native_render_update(StockNoteKind::Tap, fake_rn.data(), 231, nullptr);
    int32_t jx = 0, jy = 0;
    std::memcpy(&jx, fake_rn.data() + GameplaySeams::kRenderNoteJudgeXOffset, sizeof(jx));
    ARK_CHECK(jx == 213);

    // 2. Flick right hides airborne model and ground shadow and restores on forget
    struct FakeSubNode {
        void** vtable = nullptr;
        std::array<uint8_t, 0x280 - sizeof(void**)> storage{};
        uint8_t opacity = 255;
        bool visible = true;
    };
    static std::array<void*, 170> sub_vtable{};
    sub_vtable.fill(nullptr);
    sub_vtable[bindings::CocosNodeSlots::kSetOpacity] = reinterpret_cast<void*>(+[](void* n, uint8_t op) {
        static_cast<FakeSubNode*>(n)->opacity = op;
        static_cast<uint8_t*>(n)[bindings::CocosNodeOffsets::kRealOpacity] = op;
    });
    sub_vtable[bindings::CocosNodeSlots::kSetVisible] = reinterpret_cast<void*>(+[](void* n, bool v) {
        static_cast<FakeSubNode*>(n)->visible = v;
        static_cast<uint8_t*>(n)[bindings::CocosNodeOffsets::kVisible] = v;
    });
    FakeSubNode model_node{sub_vtable.data(), {}, 240, true};
    FakeSubNode shadow_node{sub_vtable.data()};
    reinterpret_cast<uint8_t*>(&model_node)[bindings::CocosNodeOffsets::kRealOpacity] = 240;
    reinterpret_cast<uint8_t*>(&shadow_node)[bindings::CocosNodeOffsets::kVisible] = 1;
    void* model_p = &model_node;
    void* shadow_p = &shadow_node;
    std::memcpy(fake_rn.data() + GameplaySeams::kRenderArcTapModelOffset, &model_p, sizeof(model_p));
    std::memcpy(fake_rn.data() + GameplaySeams::kRenderArcTapGroundShadowOffset, &shadow_p, sizeof(shadow_p));

    alignas(16) std::array<uint8_t, 0x100> flick_ln{};
    CustomNoteMetadata flick_meta{};
    flick_meta.owner_mod_id = "ark.ext_notes";
    flick_meta.type_keyword = "flick";
    flick_meta.custom_type = "flick_right";
    flick_meta.timing_ms = 923;
    flick_meta.hitbox = NoteHitbox{NoteHitboxPlane::SkyXY, -195.5f, 467.5f, 302.0f, 802.0f, 0.0f};
    notes.attach_logic_note(flick_ln.data(), flick_meta);
    void* fl_ptr = flick_ln.data();
    std::memcpy(fake_rn.data() + GameplaySeams::kRenderNoteLogicNoteOffset, &fl_ptr, sizeof(fl_ptr));
    notes.handle_native_render_update(StockNoteKind::ArcTap, fake_rn.data(), 923, nullptr);
    std::memcpy(&jx, fake_rn.data() + GameplaySeams::kRenderNoteJudgeXOffset, sizeof(jx));
    std::memcpy(&jy, fake_rn.data() + GameplaySeams::kRenderNoteJudgeYOffset, sizeof(jy));
    ARK_CHECK(jx == 468 && jy == 552 && model_node.opacity == 0 && !shadow_node.visible);
    notes.forget_logic_note(flick_ln.data());
    notes.handle_native_render_update(StockNoteKind::ArcTap, fake_rn.data(), 924, nullptr);
    ARK_CHECK(model_node.opacity == 240 && shadow_node.visible);

    // 3. Synthetic 0ms skyline carrier arc hides body, head, and cap
    FakeSubNode arc_body{sub_vtable.data()}, arc_head{sub_vtable.data()}, arc_cap{sub_vtable.data()};
    void *ab_p = &arc_body, *ah_p = &arc_head, *ac_p = &arc_cap;
    alignas(16) std::array<uint8_t, 0x300> fake_arc_rn{};
    std::memcpy(fake_arc_rn.data(), &vt_ptr, sizeof(vt_ptr));
    std::memcpy(fake_arc_rn.data() + bindings::CocosNodeOffsets::kVisible, &vis_true, 1);
    std::memcpy(fake_arc_rn.data() + bindings::CocosNodeOffsets::kScaleX, &one, 4);
    std::memcpy(fake_arc_rn.data() + bindings::CocosNodeOffsets::kScaleY, &one, 4);
    std::memcpy(fake_arc_rn.data() + bindings::CocosNodeOffsets::kScaleZ, &one, 4);
    std::memcpy(fake_arc_rn.data() + GameplaySeams::kRenderArcBodyNodeOffset, &ab_p, sizeof(ab_p));
    std::memcpy(fake_arc_rn.data() + GameplaySeams::kRenderArcHeadNodeOffset, &ah_p, sizeof(ah_p));
    std::memcpy(fake_arc_rn.data() + GameplaySeams::kRenderArcCapSpriteOffset, &ac_p, sizeof(ac_p));
    alignas(16) std::array<uint8_t, 0x100> synth_arc{};
    void* sa_ptr = synth_arc.data();
    std::memcpy(fake_arc_rn.data() + GameplaySeams::kRenderNoteLogicNoteOffset, &sa_ptr, sizeof(sa_ptr));
    notes.handle_native_render_update(StockNoteKind::Arc, fake_arc_rn.data(), 923, nullptr);
    ARK_CHECK(arc_body.visible && arc_head.visible && arc_cap.visible);
    notes.mark_synthetic_carrier_arc(synth_arc.data(), &fake_arc_rn);
    notes.handle_native_render_update(StockNoteKind::Arc, fake_arc_rn.data(), 923, nullptr);
    ARK_CHECK(!arc_body.visible && !arc_head.visible && !arc_cap.visible &&
              fake_arc_rn[bindings::CocosNodeOffsets::kVisible] != 0);
    notes.forget_chart(&fake_arc_rn);
    ARK_CHECK(!notes.is_synthetic_carrier_arc(synth_arc.data()));
    notes.forget_logic_note(wide_ln.data());
}

void test_legacy_archold_quad_join_and_ribbon_rendering() {
    LegacyExtNotesHarness h;
    // Check the actual textured quad vertices, UVs and held opacity at a chart join.
    run_with_fixture(*h.lua, "ark.ext_notes", R"LUA(
        local parse, enter, frame, leave
        local active, quads, opacity, parents, mirror = {}, {}, {}, {}, false
        local handle = 10
        local function next_handle() handle = handle + 1; return handle end
        local function noop() end
        local function depth_at(t, group, now)
            local function floor(ms) return -2 * ms - 6 * math.max(0, ms - 1100) end
            return floor(t) - floor(now) - group * (t - now)
        end
        local ark = {
            notes = {register_type = function(kind, def)
                if kind == "archold" then parse = def.aff.parse end
            end},
            input_pipeline = {is_ready = function() return true end,
                register_dynamic_area = next_handle, unregister = noop},
            events = {on_scene_enter = function(fn) enter = fn end,
                on_scene_exit = function(fn) leave = fn end,
                on_frame = function(fn) frame = fn end},
            get_sandbox_mode = function() return "offline" end,
            game = {get_scene = function() return {chart = {mirror = mirror}, track = 2} end,
                get_track_camera_mask = function() return 2 end,
                get_active_notes = function() return active end,
                get_track_depth_at = depth_at},
            ui = {tree = {create_container = next_handle}, create_sprite = function(parent)
                    local id = next_handle()
                    parents[id] = parent
                    return id
                end,
                set_anchor = noop, set_camera_mask = noop, set_position_3d = noop,
                set_visible = noop, remove = noop,
                set_opacity = function(id, value) opacity[id] = value end},
            gfx = {get_sprite_quad_3d = function()
                return {{u = 0, v = 0}, {u = 0, v = 1}, {u = 1, v = 0}, {u = 1, v = 1}}
            end, set_sprite_quad_3d = function(id, quad)
                quads[#quads + 1] = {quad = quad, opacity = opacity[id], parent = parents[id]}
            end}
        }
    )LUA", R"LUA(
        local function add(args, group, held)
            local m = assert(parse({args = args, timing_group = group, line = #active + 1}))
            active[#active + 1] = {
                handle = #active + 1, owner_mod_id = "ark.ext_notes", custom_type = m.type,
                timing_group_index = group, start_time_ms = m.time_ms, end_time_ms = m.end_ms,
                sky_x = m.x, end_sky_x = m.x_end, sky_y = m.y, end_sky_y = m.y_end, held = held,
            }
        end
        local function same_vertex(a, b)
            for _, k in ipairs({"x", "y", "z", "u", "v"}) do
                assert(math.abs(a[k] - b[k]) < 1e-6, "ArcHold join: " .. k)
            end
        end
        enter("GameScene", 1)
        -- Reverse both boundary order and chart declaration order at an exact join.
        add({1100, 1200, 0.7, 0.8, 0.8, 0.9, 0.3, 0.4, 0.8, 0.9, "so", "si", "b"}, 0, false)
        add({1000, 1100, 0.2, 0.3, 0.7, 0.8, 0.6, 0.7, 0.7, 0.8, "si", "so", "a"}, 0, true)
        add({1200, 1300, 0.4, 0.5, 0.9, 0.9, 0.8, 0.9, 0.9, 0.9, "s", "s", "c"}, 1, false)
        add({1201, 1300, 0.4, 0.5, 0.9, 0.9, 0.8, 0.9, 0.9, 0.9, "s", "s", "d"}, 0, false)
        add({1200, 1300, 0.40001, 0.5, 0.9, 0.9, 0.8, 0.9, 0.9, 0.9, "s", "s", "e"}, 0, false)
        for _, mirrored in ipairs({false, true}) do
            mirror, quads = mirrored, {}
            frame(0, {time_ms = 980})
            assert(#quads == 150)
            for part = 1, 3 do
                local successor, predecessor = quads[part], quads[57 + part]
                same_vertex(predecessor.quad[1], successor.quad[2])
                same_vertex(predecessor.quad[3], successor.quad[4])
                assert(successor.quad[2].z == depth_at(1100, 0, 980))
                assert(predecessor.opacity == 255 and successor.opacity == 255)
                assert(predecessor.parent == successor.parent, "connected spans must share their render parent")
                -- A different group, a 1 ms gap and a tiny position gap are all independent.
                for _, first in ipairs({60, 90, 120}) do
                    local separate = quads[first + part]
                    assert(separate.quad[2].v == 1 and separate.opacity < 255)
                    assert(separate.parent ~= successor.parent)
                end
            end
            same_vertex(quads[1].quad[1], {
                x = quads[2].quad[3].x, y = quads[2].quad[3].y, z = quads[2].quad[3].z,
                u = quads[1].quad[1].u, v = quads[1].quad[1].v,
            })
        end
        active[2].missed, quads = true, {}
        frame(0, {time_ms = 1050})
        assert(#quads == 150, "a missed carrier must still render its unelapsed ribbon")
        same_vertex(quads[28 + 30].quad[1], quads[1].quad[2])
        assert(quads[1].opacity < 255 and quads[58].opacity == quads[1].opacity)
        leave("GameScene", 1)
        active, quads = {}, {}
        enter("GameScene", 1)
        add({1000, 1100, 0.2, 0.3, 0.7, 0.8, "pair"}, 0, false)
        add({1000, 1100, 0.6, 0.7, 0.7, 0.8, "pair"}, 0, false)
        add({1100, 1200, 0.3, 0.4, 0.8, 0.9, "pair"}, 0, false)
        add({1100, 1200, 0.7, 0.8, 0.8, 0.9, "pair"}, 0, false)
        frame(0, {time_ms = 980})
        assert(#quads == 60)
        same_vertex(quads[28].quad[1], quads[31].quad[2])
        same_vertex(quads[28].quad[3], quads[31].quad[4])
        leave("GameScene", 1)
    )LUA");
}


ARK_REGISTER_TEST(mods_sandbox, test_legacy_mods_can_load_independently_and_compose);
ARK_REGISTER_TEST(mods_sandbox, test_legacy_challenge_and_practice_policies);
ARK_REGISTER_TEST(mods_sandbox, test_legacy_import_assets_and_deletion_recovery);
ARK_REGISTER_TEST(mods_sandbox, test_live_catalog_normalization_batch_scale_and_cocos_fallback);
ARK_REGISTER_TEST(mods_sandbox, test_initial_custom_aff_carrier_lowering_and_chart_attachment);
ARK_REGISTER_TEST(mods_sandbox, test_archold_simultaneous_lowering_and_sky_coords_e2e);
ARK_REGISTER_TEST(mods_sandbox, test_practice_relaunch_and_specialscene_rewind_restoration);
ARK_REGISTER_TEST(mods_sandbox, test_legacy_mulimuli_aff_preprocess_and_lowering);
ARK_REGISTER_TEST(mods_sandbox, test_legacy_camera_mask_and_3d_sprite_quad_primitives);
ARK_REGISTER_TEST(mods_sandbox, test_legacy_nested_arctap_render_and_world_z);
ARK_REGISTER_TEST(mods_sandbox, test_legacy_flick_carrier_hiding_and_judge_coords);
ARK_REGISTER_TEST(mods_sandbox, test_legacy_archold_quad_join_and_ribbon_rendering);

} // namespace ark::tests
