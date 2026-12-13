#include "support/test_assert.hpp"
#include "support/test_files.hpp"
#include "ark/core/json.hpp"
#include "support/test_game_scene_fixtures.hpp"
#include "support/test_vfs_fixtures.hpp"
#include "support/test_elf.hpp"
#include "support/test_host_fixtures.hpp"
#include "support/test_nodes.hpp"

#include <algorithm>
#include <atomic>
#include <cassert>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <memory>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include "anomaly_service/anomaly_service.hpp"
#include "anomaly_service/specialscene_manifest.hpp"
#include "ark/core/crc32.hpp"
#include "ark/core/fs_utf8.hpp"
#include "ark/core/rtti_resolver.hpp"
#include "ark/core/vfs.hpp"
#include "host/builtin_mod_bundle.hpp"
#include "chart_service/custom_chart_service.hpp"
#include "chart_service/catalog_service.hpp"
#include "cocos312/game_string.hpp"
#include "cocos312/node_abi.hpp"
#include "data/atomic_document_store.hpp"
#include "data/zip_archive.hpp"
#include "game/targets.hpp"
#include "gameplay_service/gameplay_context.hpp"
#include "hook_service/hook_arbitration_service.hpp"
#include "mod_discovery/hot_reload_manager.hpp"
#include "mod_discovery/mod_scanner.hpp"
#include "note_pipeline/note_pipeline_service.hpp"
#include "gameplay_service/gameplay_telemetry.hpp"
#include "registry_service/registry_service.hpp"
#include "safety_service/crash_guard.hpp"
#include "sandbox_service/online_sync_isolator.hpp"
#include "script_host/lua_script_host.hpp"
#include "support/test_lua_host.hpp"
#include "song_select_service/song_select_service.hpp"
#include "storage_service/mod_storage_service.hpp"
#include "ui_service/cocos_bridge.hpp"
#include "ui_service/touch_router_service.hpp"
#include "ui_service/tween_engine.hpp"
#include "vfs_service/vfs_hook_service.hpp"

namespace ark::tests {

// -----------------------------------------------------------------------------
// Test 10: AnomalyHookService on live 173-slot SpecialScene* vtables & GameScene+0x308
// -----------------------------------------------------------------------------
int g_gl_ticks = 0;
int g_gl_trigs = 0;
int g_testify_ticks = 0;
void* g_last_tick_scene = nullptr;
void* g_last_trig_scene = nullptr;
bool g_last_trig_is_lost = false;
bool g_mock_trig_return = false;

void mock_gl_tick(void*, void* scene) { ++g_gl_ticks; g_last_tick_scene = scene; }
bool mock_gl_trig(void*, void* scene, bool is_lost) {
    ++g_gl_trigs;
    g_last_trig_scene = scene;
    g_last_trig_is_lost = is_lost;
    return g_mock_trig_return;
}
void mock_testify_tick(void*, void* scene) { ++g_testify_ticks; g_last_tick_scene = scene; }
bool mock_testify_trig(void*, void* scene, bool is_lost) {
    g_last_trig_scene = scene;
    g_last_trig_is_lost = is_lost;
    return true;
}

void test_anomaly_hook_service_live_vtable() {
    using namespace ark::bindings;
    using namespace ark::core;
    using namespace ark::runtime;

    void* gl_vt[GameplaySeams::kSpecialSceneModifierBaseSlots]{};
    gl_vt[GameplaySeams::kSpecialSceneAnomalyTickSlot]    = reinterpret_cast<void*>(&mock_gl_tick);
    gl_vt[GameplaySeams::kSpecialSceneAnomalyTriggerSlot] = reinterpret_cast<void*>(&mock_gl_trig);

    void* tf_vt[GameplaySeams::kSpecialSceneModifierBaseSlots]{};
    tf_vt[GameplaySeams::kSpecialSceneAnomalyTickSlot]    = reinterpret_cast<void*>(&mock_testify_tick);
    tf_vt[GameplaySeams::kSpecialSceneAnomalyTriggerSlot] = reinterpret_cast<void*>(&mock_testify_trig);

    void* deino_vt[GameplaySeams::kSpecialSceneModifierBaseSlots]{};
    deino_vt[GameplaySeams::kSpecialSceneAnomalyTickSlot]    = reinterpret_cast<void*>(&mock_gl_tick);
    deino_vt[GameplaySeams::kSpecialSceneAnomalyTriggerSlot] = reinterpret_cast<void*>(&mock_gl_trig);

    struct FakeModifier { void** vptr; };
    FakeModifier gl_mod{gl_vt};
    FakeModifier tf_mod{tf_vt};
    FakeModifier deino_mod{deino_vt};

    // Fake GameScene buffer with m_specialSceneModifier at verified offset +0x308
    std::vector<uint8_t> fake_game_scene(0x400, 0);
    void* mod_ptr = &gl_mod;
    std::memcpy(fake_game_scene.data() + GameplaySeams::kGameSceneSpecialModifierOffset, &mod_ptr, sizeof(mod_ptr));

    DummyBinaryImage img;
    RttiResolver resolver(img);
    WritableVTableHookBackend hooks;
    ark::core::NativeHookRegistry hook_reg(&img, &hooks);
    AnomalyHookService svc(resolver, hook_reg);

    ARK_CHECK(svc.install_class_vtable("SpecialSceneGrievousLadyTrigger", gl_vt,
                                       GameplaySeams::kSpecialSceneModifierBaseSlots, ARK_SANDBOX_STANDARD));
    ARK_CHECK(svc.install_class_vtable("SpecialSceneTestifyChallenge", tf_vt,
                                       GameplaySeams::kSpecialSceneModifierBaseSlots, ARK_SANDBOX_STANDARD));
    ARK_CHECK(svc.install_class_vtable("SpecialSceneDeinosPhaineinFirstPlay", deino_vt,
                                       GameplaySeams::kSpecialSceneModifierBaseSlots, ARK_SANDBOX_STANDARD));

    ARK_CHECK(svc.inspect_active_modifier(fake_game_scene.data()) == "SpecialSceneGrievousLadyTrigger");

    using TickFn = void (*)(void*, void*);
    using TrigFn = bool (*)(void*, void*, bool);
    auto call_gl_tick = reinterpret_cast<TickFn>(gl_vt[GameplaySeams::kSpecialSceneAnomalyTickSlot]);
    auto call_gl_trig = reinterpret_cast<TrigFn>(gl_vt[GameplaySeams::kSpecialSceneAnomalyTriggerSlot]);
    auto call_tf_tick = reinterpret_cast<TickFn>(tf_vt[GameplaySeams::kSpecialSceneAnomalyTickSlot]);
    auto call_tf_trig = reinterpret_cast<TrigFn>(tf_vt[GameplaySeams::kSpecialSceneAnomalyTriggerSlot]);
    auto call_deino_trig = reinterpret_cast<TrigFn>(deino_vt[GameplaySeams::kSpecialSceneAnomalyTriggerSlot]);

    g_gl_ticks = g_gl_trigs = g_testify_ticks = 0;
    g_last_tick_scene = g_last_trig_scene = nullptr;
    g_last_trig_is_lost = false;
    g_mock_trig_return = false;

    // 1. Even with Suppress policy set, STANDARD mode ALWAYS passes through untouched and preserves ABI args/return!
    svc.set_policy("SpecialSceneGrievousLadyTrigger", AnomalyPolicy::Suppress);
    call_gl_tick(&gl_mod, fake_game_scene.data());
    ARK_CHECK(g_gl_ticks == 1 && g_last_tick_scene == fake_game_scene.data());

    // Long >22-byte class name (Bug #5: SpecialSceneDeinosPhaineinFirstPlay) MUST return exact bool false/true
    // and forward (game_scene, is_lost) intact so GameScene::finish reaches proceedToResults().
    g_mock_trig_return = false;
    ARK_CHECK(call_deino_trig(&deino_mod, fake_game_scene.data(), false) == false);
    ARK_CHECK(g_last_trig_scene == fake_game_scene.data() && g_last_trig_is_lost == false);
    g_mock_trig_return = true;
    ARK_CHECK(call_deino_trig(&deino_mod, fake_game_scene.data(), true) == true);
    ARK_CHECK(g_last_trig_scene == fake_game_scene.data() && g_last_trig_is_lost == true);
    ARK_CHECK(call_tf_trig(&tf_mod, fake_game_scene.data(), false) == true);
    g_gl_trigs = 0;

    // 2. Switch to OFFLINE sandbox: GrievousLady is suppressed (returns false so finish proceeds), Testify passes through
    svc.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
    {
        AnomalyHookService competitor(resolver, hook_reg);
        ARK_CHECK(!competitor.install_class_vtable("SpecialSceneGrievousLadyTrigger", gl_vt,
            GameplaySeams::kSpecialSceneModifierBaseSlots, ARK_SANDBOX_OFFLINE));
    }
    call_gl_tick(&gl_mod, fake_game_scene.data());
    ARK_CHECK(call_gl_trig(&gl_mod, fake_game_scene.data(), false) == false);
    call_tf_tick(&tf_mod, fake_game_scene.data());
    ARK_CHECK(g_gl_ticks == 1);
    ARK_CHECK(g_gl_trigs == 0);
    ARK_CHECK(g_testify_ticks == 1);

    // 3. CustomHook policy delegates selectively to callback
    svc.set_policy("Testify", AnomalyPolicy::CustomHook);
    svc.set_custom_callback([](std::string_view cname, size_t slot, void*, float) -> bool {
        return !(cname == "SpecialSceneTestifyChallenge" && slot == GameplaySeams::kSpecialSceneAnomalyTickSlot);
    });
    call_tf_tick(&tf_mod, fake_game_scene.data());
    ARK_CHECK(g_testify_ticks == 1); // Suppressed by custom callback

    svc.uninstall();
    ARK_CHECK(gl_vt[GameplaySeams::kSpecialSceneAnomalyTickSlot] == reinterpret_cast<void*>(&mock_gl_tick));
    ARK_CHECK(deino_vt[GameplaySeams::kSpecialSceneAnomalyTriggerSlot] == reinterpret_cast<void*>(&mock_gl_trig));

    AnomalyHookService next(resolver, hook_reg);
    ARK_CHECK(next.install_class_vtable("SpecialSceneGrievousLadyTrigger", gl_vt,
        GameplaySeams::kSpecialSceneModifierBaseSlots, ARK_SANDBOX_OFFLINE));
    reinterpret_cast<TickFn>(gl_vt[GameplaySeams::kSpecialSceneAnomalyTickSlot])(&gl_mod, fake_game_scene.data());
    ARK_CHECK(g_gl_ticks == 2); // New owner starts without the previous Suppress policy.
}

// -----------------------------------------------------------------------------
// Test 11: Embedded Lua 5.4.7 ScriptHost end-to-end API, sandbox & watchdog
// -----------------------------------------------------------------------------
void test_lua54_script_host_end_to_end_and_security() {
    using namespace ark::core;
    using namespace ark::runtime;

    VirtualFileSystem vfs(nullptr);
    CustomChartService charts(vfs, "/tmp/unused_cache");
    DummyBinaryImage img;
    RttiResolver resolver(img);
    WritableVTableHookBackend hooks;
    ark::core::NativeHookRegistry hook_reg(&img, &hooks);
    GameplayTelemetryService practice(resolver, hook_reg);
    OnlineSyncIsolator isolator;
    GameplayTimingService timing(nullptr, &isolator);
    ARK_CHECK(!timing.set_clock_rate(0.75f) && !isolator.is_session_modified());
    timing.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
    AnomalyHookService anomaly(resolver, hook_reg);
    ConsoleLogger logger;

    ark::tests::TestLuaBindings sb;
    sb.vfs = &vfs;
    sb.charts = &charts;
    sb.telemetry = &practice;
    sb.timing = &timing;
    sb.anomaly = &anomaly;
    sb.logger = &logger;
    sb.sandbox_mode = ARK_SANDBOX_OFFLINE;
    sb.build_id = "74c3213a";

    ark::tests::TestLuaHost lua(std::move(sb));

    // 1. Verify sandboxed standard library: os/io/dofile/loadfile MUST be nil!
    std::string err;
    ARK_CHECK(lua.execute_script("sec_check", 0, R"(
        assert(os == nil, "os must be sandboxed")
        assert(io == nil, "io must be sandboxed")
        assert(dofile == nil, "dofile must be sandboxed")
        assert(loadfile == nil, "loadfile must be sandboxed")
        assert(ark.get_sandbox_mode() == "offline")
        assert(ark.get_build_id() == "74c3213a")
    )", &err));

    // 2. Verify end-to-end ark.* Mod SDK bindings (VFS, Charts, Practice, Anomaly)
    ARK_CHECK(lua.execute_script("demo_lua_mod", 50, R"(
        assert(ark.vfs.mount_file("img/note.png", "/mods/demo/note.png"))
        assert(ark.charts.register("lua_song_1", '{"id":"lua_song_1"}', "lua_pack", '{"id":"lua_pack"}', "/mods/demo/s1"))
        assert(ark.game.set_clock_rate(0.75))
        assert(ark.game.set_note_hide_before_ms(2000))
        assert(ark.game.get_clock_rate() == 0.75)
        assert(ark.game.get_telemetry().timed_hits == 0)
        ark.anomaly.set_policy("SpecialSceneGrievousLadyTrigger", "custom")
        ark.anomaly.on_event(function(cname, slot, dt)
            if cname == "SpecialSceneGrievousLadyTrigger" and slot == 162 then
                return false
            end
            return true
        end)
    )", &err));

    ARK_CHECK(vfs.resolve("img/note.png").has_value());
    ARK_CHECK(charts.chart_count() == 1);
    ARK_CHECK(timing.clock_rate() == 0.75f && isolator.is_session_modified());
    ARK_CHECK(timing.note_hide_before_ms() == 2000);
    timing.unregister_mod("demo_lua_mod");
    ARK_CHECK(timing.note_hide_before_ms() == INT32_MIN && timing.clock_rate() == 1.0f);
    ARK_CHECK(lua.dispatch_anomaly_event("SpecialSceneGrievousLadyTrigger", 162, 0.0f) == false);
    ARK_CHECK(lua.dispatch_anomaly_event("SpecialSceneGrievousLadyTrigger", 161, 0.016f) == true);

    // 3. Verify infinite-loop watchdog aborts runaway script cleanly!
    std::string wd_err;
    bool ran_ok = lua.execute_script("bad_mod", 0, "while true do end", &wd_err);
    ARK_CHECK(!ran_ok);
    ARK_CHECK(wd_err.find("watchdog") != std::string::npos);

    // 4. Verify read-only ark proxy blocks tampering & example.practice loads cleanly in isolated _ENV
    ARK_CHECK(lua.execute_script("test.practice_harness", 0, R"(
        assert(ark.practice == nil and ark.challenge == nil)
        assert(not pcall(function() ark.game.timeline_ready = function() return true end end))
        assert(not pcall(rawset, ark.game, "timeline_ready", function() return true end))
    )", &err));
    ARK_CHECK(lua.execute_file("example.practice", 0, "tests/fixtures/mods/practice_mod/main.lua", &err));
    lua.dispatch_scene_enter("GameScene", 10);
    lua.dispatch_frame(0.016f);
    lua.dispatch_scene_exit("GameScene", 10);
}

// -----------------------------------------------------------------------------
// Test 15: SpecialSceneTimelineEngine + VfsHookService lazy PreResolve merge
// -----------------------------------------------------------------------------
void test_specialscene_timeline_and_vfs_lazy_merge() {
    using namespace ark::bindings;
    using namespace ark::core;
    using namespace ark::runtime;
    namespace fs = std::filesystem;

    // 1. SpecialSceneTimelineEngine path sanitization & timeline firing
    std::string err;
    auto safe_local = SpecialSceneTimelineEngine::sanitize_resource_path("my_song", "./img/bg.png", &err);
    ARK_CHECK(safe_local.has_value() && *safe_local == "songs/my_song/img/bg.png");
    ARK_CHECK(!SpecialSceneTimelineEngine::sanitize_resource_path("my_song", "../escape.png", &err).has_value());
    ARK_CHECK(!SpecialSceneTimelineEngine::sanitize_resource_path("my_song", "/etc/passwd", &err).has_value());
    ARK_CHECK(!SpecialSceneTimelineEngine::sanitize_resource_path("my_song", "./libevil.so", &err).has_value());

    SpecialSceneTimelineEngine tl;
    SpecialSceneSpec spec;
    spec.song_id = "my_song";
    auto make_action = [](std::string op, std::string file) {
        SpecialSceneAction act{};
        act.op = std::move(op);
        act.file = std::move(file);
        return act;
    };
    spec.on_setup.push_back(make_action("set_background", "./img/bg.png"));
    spec.events.push_back({2000, {make_action("play_audio", "./sound/fx.ogg")}});
    spec.events.push_back({1000, {make_action("play_video", "./video/pv.mp4")}});
    ARK_CHECK(tl.register_scene(std::move(spec), &err));

    std::vector<std::string> fired_ops;
    tl.set_action_dispatcher([&](std::string_view, const SpecialSceneAction& act) {
        fired_ops.push_back(act.op + ":" + act.file);
    });
    ARK_CHECK(tl.fire_setup("my_song") == 1);
    ARK_CHECK(tl.advance_timeline("my_song", 0, 1500) == 1);
    ARK_CHECK(tl.advance_timeline("my_song", 1500, 2500) == 1);
    ARK_CHECK(tl.advance_timeline("my_song", 2500, 500) == 0); // Rewound A-B loop does not fire backwards
    ARK_CHECK(fired_ops.size() == 3);
    ARK_CHECK(fired_ops[0] == "set_background:songs/my_song/img/bg.png");
    ARK_CHECK(fired_ops[1] == "play_video:songs/my_song/video/pv.mp4");
    ARK_CHECK(fired_ops[2] == "play_audio:songs/my_song/sound/fx.ogg");

    // 2. VfsHookService lazy PreResolve callback reading original slot[5] + merging on demand!
    const fs::path tmp_cache = fs::temp_directory_path() / "ark_test_lazy_vfs";
    std::error_code ec;
    fs::remove_all(tmp_cache, ec);

    GameStdStringBridge::bind_assign_fn(&mock_game_string_assign);
    GameStdStringBridge::bind_delete_fn([](void*) {}); // mock_game_string_assign owns unique_ptr buffers

    void* fake_vt[FileUtilsSlots::kExpectedSlotCount]{};
    fake_vt[FileUtilsSlots::kPurgeCachedEntries]  = reinterpret_cast<void*>(&mock_purge_cached_entries);
    fake_vt[FileUtilsSlots::kGetStringFromFile]   = reinterpret_cast<void*>(&mock_get_string_from_file);
    fake_vt[FileUtilsSlots::kFullPathForFilename] = reinterpret_cast<void*>(&mock_orig_full_path);
    fake_vt[FileUtilsSlots::kIsFileExistInternal] = reinterpret_cast<void*>(&mock_orig_is_file_exist);

    VirtualFileSystem vfs(nullptr);
    CustomChartService charts(vfs, tmp_cache.generic_string());
    ARK_CHECK(charts.register_chart({"m1", "lazy_song", "p1", R"({"id":"lazy_song"})", R"({"id":"p1"})", "/charts/lazy", 10}));

    DummyBinaryImage img;
    RttiResolver resolver(img);
    WritableVTableHookBackend hooks;
    ark::core::NativeHookRegistry hook_reg(&img, &hooks);
    VfsHookService vfs_svc(img, resolver, hook_reg, vfs);
    ARK_CHECK(vfs_svc.install_on_vtable(fake_vt, FileUtilsSlots::kExpectedSlotCount));

    bool merged_once = false;
    vfs_svc.set_pre_resolve_callback([&](const void* fu_self, std::string_view canon) {
        if (!merged_once && canon == "songs/songlist") {
            merged_once = true;
            auto s = vfs_svc.read_original_string(fu_self, "songs/songlist");
            auto p = vfs_svc.read_original_string(fu_self, "songs/packlist");
            if (s && p) charts.materialize_and_mount(ARK_SANDBOX_OFFLINE, *s, *p);
        }
    });

    using FullPathFn = GameStdString (*)(const void*, const GameStdString*);
    auto call_full_path = reinterpret_cast<FullPathFn>(fake_vt[FileUtilsSlots::kFullPathForFilename]);
    int dummy_fu = 0;
    GameStdString req{};
    ARK_CHECK(GameStdStringBridge::init_from_view(&req, "songs/songlist"));
    GameStdString res = call_full_path(&dummy_fu, &req);
    ARK_CHECK(merged_once);
    ARK_CHECK(res.view().find("vfs_merged/songs/songlist") != std::string_view::npos);

    vfs_svc.uninstall();
    fs::remove_all(tmp_cache, ec);
}

// -----------------------------------------------------------------------------
// Test 22: ModStorageService atomic persistence & custom unlock rule guardrails
// -----------------------------------------------------------------------------
void test_mod_storage_and_custom_unlock_rule_guardrails() {
    using namespace ark::core;
    using namespace ark::runtime;
    namespace fs = std::filesystem;

    const fs::path tmp_dir = fs::temp_directory_path() / "ark_test_mod_storage";
    std::error_code ec;
    fs::remove_all(tmp_dir, ec);

    // 1. ModStorageService validation, escaping, typed round-trip & reload persistence
    {
        ModStorageService store(tmp_dir.generic_string());
        ARK_CHECK(!store.set_string("../escape", "k", "v"));
        ARK_CHECK(!store.set_string("demo.mod", "bad=key", "v"));
        ARK_CHECK(store.set_string("demo.mod", "note", "line1\nline2\\end"));
        ARK_CHECK(store.set_number("demo.mod", "best_gauge", 98.75));
        ARK_CHECK(store.set_bool("demo.mod", "cleared", true));
        ARK_CHECK(store.save_mod("demo.mod"));
    }
    {
        ModStorageService reloaded(tmp_dir.generic_string());
        ARK_CHECK(reloaded.get_string("demo.mod", "note") == "line1\nline2\\end");
        auto num = reloaded.get_number("demo.mod", "best_gauge");
        ARK_CHECK(num.has_value() && *num > 98.74 && *num < 98.76);
        ARK_CHECK(reloaded.get_bool("demo.mod", "cleared") == true);
    }

    // The existing catalog owns unlock rules and persists progress for custom songs.
    ModStorageService store(tmp_dir.generic_string());
    TestLuaBindings bindings;
    bindings.storage = &store;
    TestLuaHost lua(bindings);
    std::string error;
    ARK_CHECK(lua.execute_script("demo.mod", 0, R"(
        local value = "abc\0def"
        assert(ark.storage.set("binary", value))
        assert(ark.storage.get("binary") == value)
        assert(ark.storage.set_num("number", 1.5))
        assert(ark.storage.get_num("number") == 1.5)
        assert(ark.storage.set_bool("flag", true))
        assert(ark.storage.get_bool("flag") == true)
        assert(ark.storage.remove("binary"))
        assert(ark.storage.get("binary", "missing") == "missing")
        local sentinel = {}
        assert(rawequal(ark.storage.get("binary", sentinel), sentinel))
        assert(ark.storage.get_num("absent", 3.5) == 3.5)
        assert(ark.storage.get_bool("absent", false) == false)
    )", &error));
    ARK_CHECK(!store.get_string("demo.mod", "binary"));
    ARK_CHECK(store.get_bool("demo.mod", "flag") == true);

    VirtualFileSystem vfs(nullptr);
    CustomChartService charts(vfs, (tmp_dir / "cache").generic_string());
    CatalogService catalog(&charts, &store);

    CustomUnlockRule rule;
    rule.id = "demo.trial_1";
    rule.owner_mod_id = "mod_x";
    rule.song_id = "grievouslady";
    rule.hint = "Get 50 combo";
    ARK_CHECK(!catalog.register_unlock_rule(rule));
    rule.song_id = "custom_trial_song";
    ARK_CHECK(catalog.register_unlock_rule(rule));

    std::string reason;
    ARK_CHECK(!catalog.evaluate_song_unlocked(rule.song_id, &reason));
    ARK_CHECK(reason == "Get 50 combo");
    ARK_CHECK(catalog.evaluate_song_unlocked("grievouslady"));
    ARK_CHECK(catalog.set_rule_unlocked(rule.id, true));
    ARK_CHECK(catalog.evaluate_song_unlocked(rule.song_id));

    CatalogService restored(&charts, &store);
    ARK_CHECK(restored.register_unlock_rule(rule));
    ARK_CHECK(restored.evaluate_song_unlocked(rule.song_id));
    rule.owner_mod_id = "mod_y";
    ARK_CHECK(!restored.register_unlock_rule(rule));

    catalog.unregister_mod("mod_x");
    ARK_CHECK(catalog.list_unlock_rules().empty());
    fs::remove_all(tmp_dir, ec);
}

// -----------------------------------------------------------------------------
// Test 23: Full Pillar 2 Special Challenge Mod (examples/special_challenge_mod/main.lua)
// -----------------------------------------------------------------------------
void test_lua54_special_challenge_mod_end_to_end() {
    using namespace ark::bindings;
    using namespace ark::core;
    using namespace ark::runtime;
    namespace fs = std::filesystem;

    const fs::path tmp_dir = fs::temp_directory_path() / "ark_test_special_challenge_e2e";
    std::error_code ec;
    fs::remove_all(tmp_dir, ec);

    auto ops = std::make_unique<MockNodeOps>();
    MockNodeOps* ops_raw = ops.get();
    MockNode* ui_layer = ops_raw->alloc_node("UILayer");
    MockNode* hp_bar = ops_raw->alloc_node("HPBar");
    hp_bar->pos = {1100.0f, 360.0f};

    CocosBridge bridge(std::move(ops));
    TweenEngine fx(bridge);
    VirtualFileSystem vfs(nullptr);
    CustomChartService charts(vfs, (tmp_dir / "cache").generic_string());
    OnlineSyncIsolator iso;
    ModStorageService storage((tmp_dir / "mod_data").generic_string());
    GameplayContext gameplay(&bridge, &iso);
    gameplay.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
    CatalogService catalog(&charts, &storage);
    ConsoleLogger logger;

    ark::tests::TestLuaBindings sb;
    sb.vfs = &vfs;
    sb.charts = &charts;
    sb.ui = &bridge;
    sb.fx = &fx;
    sb.gameplay = &gameplay;
    sb.storage = &storage;
    sb.catalog = &catalog;
    sb.isolator = &iso;
    sb.logger = &logger;
    sb.sandbox_mode = ARK_SANDBOX_OFFLINE;
    sb.build_id = "74c3213a";

    ark::tests::TestLuaHost lua(std::move(sb));
    std::string err;
    const bool loaded =
        lua.execute_file("demo.special_challenge_resonance", 120,
                         "tests/fixtures/mods/special_challenge_mod/main.lua", &err) ||
        lua.execute_file("demo.special_challenge_resonance", 120,
                         "../tests/fixtures/mods/special_challenge_mod/main.lua", &err);
    ARK_CHECK(loaded);

    // 1. Custom song registered & auto-protected; challenge starts locked!
    ARK_CHECK(charts.chart_count() == 1);
    ARK_CHECK(iso.is_protected_song("custom_resonance_trial"));
    ARK_CHECK(!catalog.evaluate_song_unlocked("custom_resonance_trial"));

    // 2. Load a second unrelated mod to verify ScopedModContext isolates ark.storage per mod!
    ARK_CHECK(lua.execute_script("other.unrelated_mod", 10, "ark.storage.set('tag', 'other')", &err));

    // Reaching 50 combo unlocks the Special Challenge & writes to demo.special_challenge_resonance's bucket!
    GameplayTelemetry stats{};
    stats.current_combo = 50;
    stats.pure_count = 50;
    lua.dispatch_note_judged(GameplaySeams::kJudgeMaxPure, 0, stats);
    ARK_CHECK(catalog.evaluate_song_unlocked("custom_resonance_trial"));
    ARK_CHECK(storage.get_number("demo.special_challenge_resonance", "unlock_combo_reached") == 50.0);
    ARK_CHECK(!storage.get_number("other.unrelated_mod", "unlock_combo_reached").has_value());

    // 3. Enter the Mod-owned chart to activate its Lua gameplay rules.

    void* gs_vtable[GameplaySeams::kGameSceneExpectedSlots]{};
    gs_vtable[GameplaySeams::kGameSceneFinishSlot] = reinterpret_cast<void*>(&mock_gs_finish);
    std::vector<uint8_t> fake_scene(0x500, 0);
    std::vector<uint8_t> fake_bg(0x300, 0);
    std::vector<uint8_t> fake_game(0x180, 0);
    std::vector<uint8_t> fake_state(0x100, 0);

    auto put_ptr = [](std::vector<uint8_t>& buf, size_t off, void* p) {
        std::memcpy(buf.data() + off, &p, sizeof(p));
    };
    put_ptr(fake_scene, 0, gs_vtable);
    put_ptr(fake_scene, GameplaySeams::kGameSceneBackgroundLayerOffset, fake_bg.data());
    put_ptr(fake_scene, GameplaySeams::kGameSceneUILayerOffset, ui_layer);
    put_ptr(fake_scene, GameplaySeams::kGameSceneGameModelOffset, fake_game.data());
    put_ptr(fake_bg,    GameplaySeams::kBackgroundHpBarOffset, hp_bar);
    put_ptr(fake_game,  GameplaySeams::kGameStateOffset, fake_state.data());

    float init_hp = 60.0f;
    std::memcpy(fake_state.data() + GameplaySeams::kGameStateHpOffset, &init_hp, sizeof(init_hp));

    gameplay.attach_game_scene(fake_scene.data(), "custom_resonance_trial");
    ArkNodeHandle gs_root = bridge.register_scene_root(fake_scene.data(), "GameScene");
    lua.dispatch_scene_enter("GameScene", gs_root);

    // Custom bar docked beside HPBar (x = 1100 + 48 = 1148, y = 360) inside UILayer!
    MockNode* docked_bar = nullptr;
    for (const auto& n : ops_raw->owned_nodes) {
        if (n->parent == ui_layer) {
            docked_bar = n.get();
            break;
        }
    }
    ARK_CHECK(docked_bar != nullptr);
    ARK_CHECK(docked_bar->pos.x > 1147.0f && docked_bar->pos.x < 1149.0f);

    // 4. Three LOST judgements drain resonance (0.60 -> 0.35 -> 0.10 -> 0.00), set HP=0,
    //    and trigger ark.game.end_game(true) -> mock_gs_finish called ONCE!
    g_mock_finish_calls = 0;
    g_mock_finish_lost = false;
    stats.current_combo = 0;
    for (int i = 0; i < 4; ++i) {
        stats.lost_count = static_cast<uint32_t>(i + 1);
        lua.dispatch_note_judged(GameplaySeams::kJudgeLost, 0, stats);
        fx.tick(0.05f);
    }
    ARK_CHECK(gameplay.current_hp() <= 0.01f);
    ARK_CHECK(g_mock_finish_calls == 1 && g_mock_finish_lost == true);
    ARK_CHECK(iso.should_block_online_submit("custom_resonance_trial", 0x1337EB0));

    // 5. Clean scene exit removes all handles & tweens
    lua.dispatch_scene_exit("GameScene", gs_root);
    gameplay.detach_game_scene(fake_scene.data());
    fx.cancel_for_scene(fake_scene.data());
    bridge.cleanup_scene(fake_scene.data());
    ARK_CHECK(bridge.live_handle_count() == 0);
    ARK_CHECK(fx.active_count() == 0);

    fs::remove_all(tmp_dir, ec);
}

// -----------------------------------------------------------------------------
// Test 26: Lua 5.4 ark.notes.* Custom AFF Keyword & RenderNote Transform Pipeline
// -----------------------------------------------------------------------------
void test_lua54_notes_aff_and_render_transform_pipeline() {
    using namespace ark::runtime;

    NotePipelineService notes;
    ConsoleLogger logger;

    ark::tests::TestLuaBindings sb;
    sb.notes = &notes;
    sb.logger = &logger;
    sb.sandbox_mode = ARK_SANDBOX_OFFLINE;
    sb.build_id = "74c3213a";

    ark::tests::TestLuaHost lua(std::move(sb));
    std::string err;
    ARK_CHECK(lua.execute_script("demo.custom_notes", 50, R"(
        local ok = ark.notes.register_aff_keyword("flick", function(ev)
            return {
                type = "flick",
                time_ms = tonumber(ev.args[1]),
                x = tonumber(ev.args[2]),
                y = tonumber(ev.args[3])
            }
        end)
        assert(ok == true)

        local tid = ark.notes.add_render_transform(10, function(ctx)
            if ctx.custom_type == "flick" then
                ctx.scale_x = 1.35
                ctx.alpha = 0.85
                ctx.flipped_sky = true
            end
            return ctx
        end)
        assert(tid > 0)
    )", &err));

    // Dispatch parsed custom AFF event through C++ -> Lua handler
    AffParsedEvent ev{"flick", {"12500", "0.5", "1.0"}, 42};
    auto parsed = notes.dispatch_aff_event(ev);
    ARK_CHECK(parsed.has_value());
    ARK_CHECK(parsed->owner_mod_id == "demo.custom_notes");
    ARK_CHECK(parsed->custom_type == "flick");
    ARK_CHECK(parsed->timing_ms == 12500);
    ARK_CHECK(parsed->x_start > 0.49f && parsed->x_start < 0.51f);

    // Attach to Side-Table and run RenderTransform chain through C++ -> Lua
    int fake_logic_note = 0;
    notes.attach_logic_note(&fake_logic_note, *parsed);
    RenderTransformContext rctx{};
    rctx.logic_note = &fake_logic_note;
    notes.dispatch_render_updated(rctx);
    ARK_CHECK(rctx.scale_x > 1.34f && rctx.scale_x < 1.36f);
    ARK_CHECK(rctx.alpha > 0.84f && rctx.alpha < 0.86f);
    ARK_CHECK(rctx.flipped_sky == true);

    static constexpr auto kRegisterTypedNote = R"(
        assert(ark.notes.register_type("wide_tap", {
            carrier = "tap",
            aff = { keyword = "widetap", parse = function(event)
                local result = { time_ms = tonumber(event.args[1]) }
                if event.args[2] == "box" then
                    result.hitbox = {
                        plane = "xz", min_x = -50, max_x = 50,
                        min_v = -30, max_v = 30, depth = 0
                    }
                end
                return result
            end },
            render = function(ctx)
                assert(ctx.custom_type == "wide_tap" and ctx.hitbox.plane == "xz")
                ctx.scale_x = 2
                return ctx
            end,
            judgement = { early_ms = 20, late_ms = 40 }
        }))
    )";
    ARK_CHECK(lua.execute_script("demo.typed_notes", 50, kRegisterTypedNote, &err));
    ARK_CHECK(!notes.dispatch_aff_event({"widetap", {"1000"}, 12}));
    auto typed = notes.dispatch_aff_event({"widetap", {"1000", "box"}, 12});
    ARK_CHECK(typed && typed->hitbox && typed->custom_type == "wide_tap");
    int typed_note = 0;
    notes.attach_logic_note(&typed_note, *typed);
    rctx = {};
    rctx.logic_note = &typed_note;
    notes.dispatch_render_updated(rctx);
    ARK_CHECK(rctx.scale_x == 2.0f);
    ARK_CHECK(notes.matches_custom_input(&typed_note, NoteHitboxPlane::GroundXZ, 0, 0, 980));
    ARK_CHECK(!notes.matches_custom_input(&typed_note, NoteHitboxPlane::GroundXZ, 0, 0, 1041));
    ARK_CHECK(!notes.matches_custom_input(&typed_note, NoteHitboxPlane::SkyXY, 0, 0, 990));
    NoteHitbox enlarged = *typed->hitbox;
    enlarged.max_x = 100;
    ARK_CHECK(!notes.set_custom_hitbox(&typed_note, "demo.custom_notes", enlarged));
    ARK_CHECK(!notes.matches_custom_input(&typed_note, NoteHitboxPlane::GroundXZ, 75, 0, 990));
    ARK_CHECK(notes.set_custom_hitbox(&typed_note, "demo.typed_notes", enlarged));
    ARK_CHECK(notes.matches_custom_input(&typed_note, NoteHitboxPlane::GroundXZ, 75, 0, 990));
    auto components = notes.resolve_components(&typed_note, &fake_logic_note, std::nullopt);
    ARK_CHECK(components.hitbox && components.hitbox->max_x == 100 && components.custom_type == "wide_tap");
    notes.remove_types_for_mod("demo.typed_notes");
    ARK_CHECK(!notes.find_logic_note(&typed_note) && !notes.has_aff_keyword("widetap"));
    ARK_CHECK(lua.execute_script("demo.typed_notes", 50, kRegisterTypedNote, &err));
}

// -----------------------------------------------------------------------------
// Test 27: CrashGuard Bootloop Safe Mode & Per-Mod Quarantine
// -----------------------------------------------------------------------------
void test_crash_guard_bootloop_safe_mode_and_quarantine() {
    using namespace ark::runtime;
    namespace fs = std::filesystem;

    const fs::path tmp = fs::temp_directory_path() / "ark_test_crash_guard";
    std::error_code ec;
    fs::remove_all(tmp, ec);

    // Boot 1: clean startup, crashes mid-loading "bad.native_mod" (never reaches mark_boot_stable)
    {
        CrashGuard cg(tmp.generic_string());
        auto st = cg.begin_boot();
        ARK_CHECK(!st.safe_mode && st.consecutive_crashes == 0);
        cg.set_active_loading_mod("bad.native_mod");
        // Simulate process abort without mark_boot_stable()
    }

    // Boot 2: detects previous incomplete boot, auto-quarantines "bad.native_mod" (crash count = 1)
    {
        CrashGuard cg(tmp.generic_string());
        auto st = cg.begin_boot();
        ARK_CHECK(!st.safe_mode);
        ARK_CHECK(st.consecutive_crashes == 1);
        ARK_CHECK(cg.is_quarantined("bad.native_mod"));
        // Simulate another crash before MainMenu -> next boot MUST enter Safe Mode!
    }

    // Boot 3: consecutive_crashes == 2 -> Safe Mode ACTIVE!
    {
        CrashGuard cg(tmp.generic_string());
        auto st = cg.begin_boot();
        ARK_CHECK(st.safe_mode);
        ARK_CHECK(!st.safe_mode_exit_scheduled);
        ARK_CHECK(st.consecutive_crashes == 2);

        // User schedules Safe Mode exit via Mod Manager -> current process stays in Safe Mode
        // until restart, while boot sentinel resets for next boot and quarantines remain intact.
        cg.exit_safe_mode();
        ARK_CHECK(cg.in_safe_mode());
        ARK_CHECK(cg.safe_mode_exit_scheduled());
        ARK_CHECK(cg.status().safe_mode && cg.status().safe_mode_exit_scheduled);
        ARK_CHECK(cg.is_quarantined("bad.native_mod")); // Culprit stays quarantined until user re-enables!
    }

    // Boot 4: clean normal boot & 3-strike runtime callback quarantine check
    {
        CrashGuard cg(tmp.generic_string());
        auto st = cg.begin_boot();
        ARK_CHECK(!st.safe_mode && !st.safe_mode_exit_scheduled && st.consecutive_crashes == 0);
        ARK_CHECK(cg.is_quarantined("bad.native_mod"));
        ARK_CHECK(!cg.record_mod_error("flaky.lua_mod", "nil index #1", false));
        ARK_CHECK(!cg.record_mod_error("flaky.lua_mod", "nil index #2", false));
        ARK_CHECK(cg.record_mod_error("flaky.lua_mod", "nil index #3", false));
        ARK_CHECK(cg.is_quarantined("flaky.lua_mod"));
        ARK_CHECK(cg.clear_quarantine("flaky.lua_mod"));
        ARK_CHECK(!cg.is_quarantined("flaky.lua_mod"));
    }

    fs::remove_all(tmp, ec);
}

// -----------------------------------------------------------------------------
// Test 29: HotReloadManager Protected System Mod, Import/Delete & Rollback
// -----------------------------------------------------------------------------
void test_hot_reload_manager_and_per_mod_rollback() {
    using namespace ark::core;
    using namespace ark::runtime;
    namespace fs = std::filesystem;

    const fs::path tmp = fs::temp_directory_path() / "ark_test_hot_reload";
    std::error_code ec;
    fs::remove_all(tmp, ec);

    const fs::path sys_dir   = tmp / "system_mods";
    const fs::path mods_dir  = tmp / "mods";
    const fs::path import_d  = tmp / "import";
    const fs::path core_dir  = sys_dir / "ark.mod_manager";
    const fs::path good_dir  = mods_dir / "good_mod";
    const fs::path bad_dir   = mods_dir / "bad_mod";
    const fs::path stage_dir = import_d / "staged_skin";
    fs::create_directories(core_dir, ec);
    fs::create_directories(good_dir / "assets" / "img", ec);
    fs::create_directories(bad_dir, ec);
    fs::create_directories(stage_dir / "assets" / "img", ec);

    {
        std::ofstream(core_dir / "mod.json") << R"({
            "id":"ark.mod_manager","name":"Core UI","version":"0.2.0",
            "priority":-1000,"entry_script":"main.lua","capabilities":["vfs_overlay"]
        })";
        std::ofstream(core_dir / "main.lua") << "ark.log('info', 'core ui active')";

        std::ofstream(good_dir / "assets" / "img" / "tap.png") << "PNG";
        std::ofstream(good_dir / "mod.json") << R"({
            "id":"good.skin_mod","name":"Good Skin","version":"1.0.0",
            "priority":50,"asset_root":"assets","entry_script":"main.lua",
            "capabilities":["vfs_overlay"]
        })";
        std::ofstream(good_dir / "main.lua") << "ark.log('info', 'good mod loaded')";

        std::ofstream(bad_dir / "mod.json") << R"({
            "id":"bad.crash_mod","name":"Bad Mod","version":"0.1.0",
            "priority":40,"entry_script":"main.lua",
            "capabilities":["vfs_overlay"]
        })";
        std::ofstream(bad_dir / "main.lua") << "error('intentional load failure')";

        std::ofstream(stage_dir / "assets" / "img" / "imported.png") << "PNG2";
        std::ofstream(stage_dir / "mod.json") << R"({
            "id":"imported.pack","name":"Imported Pack","version":"1.2.0",
            "priority":20,"asset_root":"assets","capabilities":["vfs_overlay"]
        })";
    }

    TempDirectoryStorage fs_store;

    VirtualFileSystem vfs(&fs_store);
    CrashGuard cg((tmp / "cache").generic_string());
    cg.begin_boot();

    ark::tests::TestLuaBindings sb;
    sb.vfs = &vfs;
    sb.sandbox_mode = ARK_SANDBOX_STANDARD;
    ark::tests::TestLuaHost lua(std::move(sb));

    HotReloadConfig hrc;
    hrc.mods_root_dir = mods_dir.generic_string();
    hrc.system_mods_root_dir = sys_dir.generic_string();
    hrc.import_dir = import_d.generic_string();
    hrc.state_file_path = (tmp / "mods_state.dat").generic_string();
    hrc.vfs = &vfs;
    hrc.crash_guard = &cg;
    hrc.script_engine = &lua;
    HotReloadManager mgr(std::move(hrc));

    // 1. Initial boot load: core UI + good.skin_mod load; bad.crash_mod auto-quarantines!
    auto res = mgr.load_initial_mods();
    ARK_CHECK(res.discovered == 3);
    ARK_CHECK(res.loaded == 2);
    ARK_CHECK(res.quarantined == 1);
    ARK_CHECK(cg.is_quarantined("bad.crash_mod"));
    ARK_CHECK(vfs.resolve("img/tap.png").has_value());

    // 2. Protected built-in system mod CANNOT be disabled or deleted!
    std::string err;
    ARK_CHECK(!mgr.set_mod_enabled("ark.mod_manager", false));
    ARK_CHECK(!mgr.delete_mod("ark.mod_manager", &err));

    // 3. Zero-restart hot-disable/enable user mod without killing live Lua VM!
    ARK_CHECK(mgr.set_mod_enabled("good.skin_mod", false));
    ARK_CHECK(!vfs.resolve("img/tap.png").has_value());
    ARK_CHECK(mgr.set_mod_enabled("good.skin_mod", true));
    ARK_CHECK(vfs.resolve("img/tap.png").has_value());

    // 4. Import pending mod from import/ staging dir -> immediately mounted in VFS!
    ARK_CHECK(mgr.import_pending_mods(&err) == 1);
    ARK_CHECK(vfs.resolve("img/imported.png").has_value());

    // 5. Delete user mod -> unmounted and removed from disk!
    ARK_CHECK(mgr.delete_mod("imported.pack", &err));
    ARK_CHECK(!vfs.resolve("img/imported.png").has_value());
    ARK_CHECK(!fs::exists(mods_dir / "imported.pack"));

    // 6. Runtime rollback isolates good.skin_mod immediately on fault!
    ARK_CHECK(mgr.rollback_and_quarantine("good.skin_mod", "runtime error x3"));
    ARK_CHECK(!vfs.resolve("img/tap.png").has_value());
    ARK_CHECK(cg.is_quarantined("good.skin_mod"));

    fs::remove_all(tmp, ec);
}

// -----------------------------------------------------------------------------
// Test 30: Built-in Protected Mod (`mods_builtin/ark.mod_manager`) End-to-End UI Flow
// -----------------------------------------------------------------------------
struct MockMainMenuBuffer {
    MockNode node;
    uint8_t padding[0x400]{};
};

void test_builtin_lua_mod_manager_end_to_end() {
    using namespace ark::bindings;
    using namespace ark::core;
    using namespace ark::runtime;
    namespace fs = std::filesystem;

    const fs::path tmp = fs::temp_directory_path() / "ark_test_builtin_mod_manager";
    std::error_code ec;
    fs::remove_all(tmp, ec);

    const fs::path user_mods    = tmp / "mods";
    const fs::path import_dir   = tmp / "import";
    const fs::path demo_mod     = user_mods / "ui_demo";
    const fs::path staged_mod   = import_dir / "new_skin";
    fs::create_directories(demo_mod / "assets", ec);
    fs::create_directories(staged_mod / "assets", ec);

    // 1. Provision the manager fixture in the trusted system directory.
    ARK_CHECK(!fs::exists(user_mods / "ark.mod_manager"));

    {
        std::ofstream(demo_mod / "mod.json") << R"({
            "id":"demo.ui_skin","name":"Arcaea Dark Skin","version":"2.1.0",
            "priority":10,"asset_root":"assets","capabilities":["vfs_overlay"]
        })";
        fs::create_directories(demo_mod / "assets" / "Fonts", ec);
        std::ofstream(demo_mod / "assets" / "Fonts" / "L2-Regular.ttf") << "skin-font";
        std::ofstream(staged_mod / "mod.json") << R"({
            "id":"demo.imported","name":"Imported Skin","version":"1.0.0",
            "priority":20,"asset_root":"assets","capabilities":["vfs_overlay"]
        })";
    }

    auto ops = std::make_unique<MockNodeOps>();
    MockNodeOps* ops_raw = ops.get();
    ops_raw->visible_size = {1280.0f, 720.0f};

    // Build authentic MainMenuScene buffer with TopBar->titleLabel & [MainMenuScene + 0x368] Customize button
    MockMainMenuBuffer mm_buf{};
    mm_buf.node.tag = "MainMenuScene";
    mm_buf.node.ignore_anchor = true;
    mm_buf.node.size = {1280.0f, 720.0f};
    ops_raw->register_external_node(&mm_buf.node);

    MockNode* topbar = ops_raw->alloc_node("TopBar");
    topbar->ignore_anchor = true;
    MockNode* title_lbl = ops_raw->alloc_node("titleLabel");
    title_lbl->text = "Arcaea";
    ops_raw->add_child(&mm_buf.node, topbar, 50);
    ops_raw->add_child(topbar, title_lbl, 1);
    topbar->named_children["titleLabel"] = title_lbl;

    MockNode* customize_parent = ops_raw->alloc_node("bottomBar");
    customize_parent->ignore_anchor = true;
    ops_raw->add_child(&mm_buf.node, customize_parent, 10);

    MockNode* customize_btn = ops_raw->alloc_node("customizeBtn");
    customize_btn->pos = {85.0f, 80.0f};
    customize_btn->size = {122.67f, 90.0f};
    customize_btn->scale = {1.0f, 1.0f};
    customize_btn->anchor = {0.5f, 0.5f};
    ops_raw->add_child(customize_parent, customize_btn, 0); // Native MainMenuScene adds Customize at z = 0!

    // Store Customize button pointer at verified offset +0x368 of MainMenuScene!
    std::memcpy(reinterpret_cast<uint8_t*>(&mm_buf.node) + GameplaySeams::kMainMenuCustomizeButtonOffset,
                &customize_btn, sizeof(customize_btn));

    CocosBridge bridge(std::move(ops));
    TweenEngine fx(bridge);
    DummyBinaryImage img;
    RttiResolver resolver(img);
    WritableVTableHookBackend hooks;
    ark::core::NativeHookRegistry hook_reg(&img, &hooks);
    TouchRouterService touch(resolver, hook_reg, &bridge);
    TempDirectoryStorage fs_store;
    VirtualFileSystem vfs(&fs_store);
    CrashGuard cg((tmp / "cache").generic_string());
    cg.begin_boot();

    ConsoleLogger logger;
    ark::tests::TestLuaBindings sb;
    sb.vfs = &vfs;
    sb.ui = &bridge;
    sb.fx = &fx;
    sb.touch = &touch;
    sb.crash_guard = &cg;
    sb.logger = &logger;
    sb.loader_version = ARK_LOADER_VERSION;
    ark::tests::TestLuaHost lua(std::move(sb));

    HotReloadConfig hrc;
    hrc.mods_root_dir = user_mods.generic_string();
    hrc.import_dir = import_dir.generic_string();
    hrc.state_file_path = (tmp / "mods_state.dat").generic_string();
    hrc.system_mods_root_dir = (tmp / "system").generic_string();
    hrc.provision_builtin_manager = [](std::string_view dir) {
        return extract_builtin_mods(std::string(dir), false);
    };
    hrc.on_mod_unload = [&](std::string_view mid) {
        bridge.remove_nodes_for_mod(mid);
        fx.unregister_mod(mid);
        touch.unregister_mod(mid);
    };
    hrc.vfs = &vfs;
    hrc.crash_guard = &cg;
    hrc.script_engine = &lua;
    HotReloadManager hot(std::move(hrc));
    lua.set_manager_bindings(&hot, &cg);

    auto init_res = hot.load_initial_mods();
    ARK_CHECK(init_res.discovered == 2); // auto-generated ark.mod_manager + demo.ui_skin
    ARK_CHECK(init_res.loaded == 2);
    // Provisioning keeps manager code and assets in the trusted system directory.
    ARK_CHECK(fs::is_regular_file(tmp / "system" / "ark.mod_manager" / "mod.json"));
    ARK_CHECK(fs::is_regular_file(tmp / "system" / "ark.mod_manager" / "main.lua"));
    ARK_CHECK(fs::is_regular_file(
        tmp / "system" / "ark.mod_manager" / "assets" / "img" / "1080" / "ark_mod_manager" / "mod_manager_button.png"));
    ARK_CHECK(fs::is_regular_file(
        tmp / "system" / "ark.mod_manager" / "assets" / "img" / "1080" / "ark_mod_manager" / "mod_manager_button_pressed.png"));
    // Built-in mod's custom button, dialog UI kit art & SIL OFL CJK fonts mounted via VFS!
    ARK_CHECK(vfs.resolve("img/1080/ark_mod_manager/mod_manager_button.png").has_value());
    ARK_CHECK(vfs.resolve("img/1080/ark_mod_manager/mod_manager_button_pressed.png").has_value());
    ARK_CHECK(vfs.resolve("img/1080/ark_mod_manager/mod_row_card.png").has_value());
    ARK_CHECK(vfs.resolve("img/1080/ark_mod_manager/btn_primary.png").has_value());
    ARK_CHECK(vfs.resolve("img/1080/ark_mod_manager/btn_danger.png").has_value());
    ARK_CHECK(vfs.resolve("img/1080/ark_mod_manager/footer_primary.png").has_value());
    // Bundled manager font stays scoped to ark.mod_manager/* and must never override stock game Fonts/*.
    const auto mgr_font = vfs.resolve("ark.mod_manager/Fonts/L2-Semibold.ttf");
    ARK_CHECK(mgr_font.has_value() && mgr_font->owner_mod_id == "ark.mod_manager");
    ARK_CHECK(!vfs.resolve("Fonts/L2-Semibold.ttf").has_value());
    ARK_CHECK(!vfs.resolve("Fonts/NotoSansCJKsc-Regular.otf").has_value());
    ARK_CHECK(!vfs.resolve("Fonts/NotoSansCJKtc-Regular.otf").has_value());
    // Skin mods can freely override stock game Fonts/* without ark.mod_manager shadowing them.
    const auto skin_font = vfs.resolve("Fonts/L2-Regular.ttf");
    ARK_CHECK(skin_font.has_value() && skin_font->owner_mod_id == "demo.ui_skin");

    // 2. Native pre-Frame-0 injection: dispatch_scene_init("MainMenuScene") updates TopBar & creates
    //    native ui::Button BEFORE dispatch_scene_enter even runs (zero shutter flash)!
    ArkNodeHandle mm_root = bridge.register_scene_root(&mm_buf.node, "MainMenuScene");
    lua.dispatch_scene_init("MainMenuScene", mm_root);
    ARK_CHECK(title_lbl->text == std::string("ArkModLoader ") + ARK_LOADER_VERSION);

    // Calling on_scene_enter afterwards must be idempotent (NO duplicate button created!)
    lua.dispatch_scene_enter("MainMenuScene", mm_root);
    size_t entry_btn_count = 0;
    for (const auto& n : ops_raw->owned_nodes) {
        if (n->tag == "uibtn:img/1080/ark_mod_manager/mod_manager_button.png" && !n->detached) {
            ++entry_btn_count;
        }
    }
    ARK_CHECK(entry_btn_count == 1);

    // 2b. SongSelectScene & TopBar on non-MainMenu scenes MUST keep original title untouched!
    MockNode* ss_scene = ops_raw->alloc_node("SongSelectScene");
    MockNode* ss_topbar = ops_raw->alloc_node("TopBar");
    MockNode* ss_title = ops_raw->alloc_node("titleLabel");
    ss_title->text = "Music Play";
    ops_raw->add_child(ss_scene, ss_topbar, 5);
    ops_raw->add_child(ss_topbar, ss_title, 1);
    ArkNodeHandle ss_root = bridge.register_scene_root(ss_scene, "SongSelectScene");
    ArkNodeHandle ss_tb_root = bridge.register_scene_root(ss_topbar, "TopBar");
    lua.dispatch_scene_init("SongSelectScene", ss_root);
    lua.dispatch_scene_enter("SongSelectScene", ss_root);
    lua.dispatch_scene_enter("TopBar", ss_tb_root);
    ARK_CHECK(ss_title->text == "Music Play"); // Unmodified!
    bridge.cleanup_scene(ss_topbar, false);
    bridge.cleanup_scene(ss_scene, false);

    // 3. Verify bottom-left Mod Manager entry is a real native ui::Button sharing Customize button's
    //    exact parent, z-order (0), y, anchor, scale, cascadeOpacity, dark ribbon + shadowed 14pt label!
    MockNode* entry_btn = nullptr;
    MockNode* tag_bg    = nullptr;
    MockNode* lbl_node  = nullptr;
    for (const auto& n : ops_raw->owned_nodes) {
        if (n->tag == "uibtn:img/1080/ark_mod_manager/mod_manager_button.png") entry_btn = n.get();
        if (n->tag == "sprite:img/1080/customize/theme-custom-tag.png") tag_bg = n.get();
        if (n->tag == "label" && n->parent == entry_btn && n->z_order == 3) lbl_node = n.get();
    }
    ARK_CHECK(entry_btn != nullptr && tag_bg != nullptr && lbl_node != nullptr);
    ARK_CHECK(entry_btn->parent == customize_parent);
    ARK_CHECK(entry_btn->z_order == 0); // Matches Customize z=0 so Network drawer covers it!
    ARK_CHECK(entry_btn->cascade_opacity == true);
    ARK_CHECK(std::fabs(entry_btn->pos.y - 80.0f) < 0.5f);
    const float expected_x = 85.0f + 122.67f + 1.0f; // 208.67 (tighter ribbon-aligned spacing!)
    ARK_CHECK(std::fabs(entry_btn->pos.x - expected_x) < 1.0f);
    ARK_CHECK(tag_bg->parent == entry_btn && tag_bg->opacity == 220);
    ARK_CHECK(std::fabs(tag_bg->pos.x - 61.0f) < 0.5f && std::fabs(tag_bg->pos.y - 3.0f) < 0.5f);
    ARK_CHECK(std::fabs(lbl_node->pos.x - 61.0f) < 0.5f && std::fabs(lbl_node->pos.y - 7.6f) < 0.5f);
    ARK_CHECK(std::fabs(lbl_node->scale.x - 0.47f) < 0.02f);

    // 4. Native ui::Button click fires native click SFX (13) + opens centered modal & starts fade/scale tweens!
    ARK_CHECK(!touch.has_active_modal());
    ops_raw->played_sfx_ids.clear();
    ops_raw->simulate_native_click(entry_btn);
    ARK_CHECK(touch.has_active_modal());
    ARK_CHECK(ops_raw->played_sfx_ids.size() == 1 && ops_raw->played_sfx_ids[0] == 13);
    ARK_CHECK(fx.active_count() > 0);

    // Verify ALL audited Cocos2d-x Node & GameScene vtable slots!
    static_assert(CocosNodeSlots::kSetRotation == 44);
    static_assert(CocosNodeSlots::kRemoveFromParent == 74);
    static_assert(CocosNodeSlots::kOnEnter == 96);
    static_assert(CocosNodeSlots::kOnExit == 98);
    static_assert(CocosNodeSlots::kCleanup == 100);
    static_assert(CocosNodeSlots::kInit == 155);
    static_assert(CocosNodeSlots::kSetCascadeOpacity == 145);
    static_assert(CocosNodeSlots::kSetColor == 148);
    static_assert(GameplaySeams::kGameSceneOnEnterSlot == 96);
    static_assert(GameplaySeams::kGameSceneOnExitSlot == 98);

    // Find centered `base` container sprite (`dialogbase.png`) & flush `dialogtop.png` header!
    MockNode* panel_base = nullptr;
    MockNode* panel_top  = nullptr;
    for (const auto& n : ops_raw->owned_nodes) {
        if (!n->detached && n->tag == "sprite:layouts/dialog/dialogbase.png") panel_base = n.get();
        if (!n->detached && n->tag == "sprite:layouts/dialog/dialogtop.png") panel_top = n.get();
    }
    ARK_CHECK(panel_base != nullptr && panel_top != nullptr);
    ARK_CHECK(panel_top->parent == panel_base);
    // Top overhang == 72du places chamfered bevel completely above dialogbase's square top corners!
    ARK_CHECK(std::fabs(panel_top->pos.y - (691.0f + 72.0f)) < 1.0f);
    ARK_CHECK(std::fabs(panel_base->pos.x - 640.0f) < 1.0f);
    ARK_CHECK(panel_base->opacity == 0); // Entrance fade starts at 0!

    // Advance TweenEngine via frame ticks -> fades to 255 & scales smoothly to panel_scale (~0.84)!
    for (int i = 0; i < 20; ++i) fx.tick(0.016f);
    ARK_CHECK(panel_base->opacity == 255);
    ARK_CHECK(panel_base->scale.x > 0.78f && panel_base->scale.x <= 0.85f);

    // Every button & row card inside modal is parented directly to `panel_base`!
    ARK_CHECK(panel_base->children.size() >= 10);

    // 5. Stress-test rapid Enable/Disable & Hot Reload touch clicks WITH active release tweens + fx.tick!
    //    Previously caused SIGSEGV at fault addr 0x90 (TweenEngine ticking freed child button handles).
    auto find_live_btn_center = [&](std::string_view tag_substr, float min_y, float max_y) -> std::optional<Vec2f> {
        for (const auto& n : ops_raw->owned_nodes) {
            if (!n->detached && n->visible && n->tag.find(tag_substr) != std::string::npos &&
                n->pos.y >= min_y && n->pos.y <= max_y && n->parent) {
                // Transform local panel_base coords to design coords
                const float sc = n->parent->scale.x;
                const float ox = n->parent->pos.x - 0.5f * 801.0f * sc;
                const float oy = n->parent->pos.y - 0.5f * 691.0f * sc;
                return Vec2f{ox + n->pos.x * sc, oy + n->pos.y * sc};
            }
        }
        return std::nullopt;
    };

    // Rapidly click Toggle (Enable/Disable) 4 times + Hot Reload 2 times with live TweenEngine ticks!
    for (int i = 0; i < 4; ++i) {
        auto pt = find_live_btn_center((i % 2 == 0) ? "btn_secondary.png" : "btn_primary.png", 100.0f, 650.0f);
        ARK_CHECK(pt.has_value());
        touch.dispatch_design_touch(0, pt->x, pt->y);
        fx.tick(0.016f);
        touch.dispatch_design_touch(2, pt->x, pt->y); // Fires press(false) tween THEN rebuild_panel()!
        // Tick immediately after panel rebuild -- MUST drop invalidated child tweens cleanly!
        fx.tick(0.016f);
        fx.tick(0.016f);
    }
    for (int i = 0; i < 2; ++i) {
        auto pt = find_live_btn_center("footer_primary.png", 10.0f, 100.0f);
        ARK_CHECK(pt.has_value());
        touch.dispatch_design_touch(0, pt->x, pt->y);
        fx.tick(0.016f);
        touch.dispatch_design_touch(2, pt->x, pt->y);
        fx.tick(0.016f);
    }
    ARK_CHECK(touch.has_active_modal());
    // Native click + 4 toggles + 2 hot reloads = 7 click SFX plays (all ID 13)!
    ARK_CHECK(ops_raw->played_sfx_ids.size() == 7);
    for (int id : ops_raw->played_sfx_ids) ARK_CHECK(id == 13);

    // 6. Protected core mod (`ark.mod_manager`) CANNOT be disabled or deleted via Lua API either!
    std::string err;
    ARK_CHECK(lua.execute_script("test.probe", 1, R"(
        assert(ark.manager.set_enabled("ark.mod_manager", false) == false)
        local del_ok = ark.manager.delete_mod("ark.mod_manager")
        assert(del_ok == false)
    )", &err));

    // 7. Clicking user mod's Toggle button (or invoking Import / Delete through live manager) works cleanly
    //    without crashing the running Lua UI VM!
    ARK_CHECK(lua.execute_script("test.probe2", 1, R"(
        assert(ark.manager.set_enabled("demo.ui_skin", false) == true)
        local cnt = ark.manager.import_pending()
        assert(cnt == 1)
        local del_ok = ark.manager.delete_mod("demo.ui_skin")
        assert(del_ok == true)
    )", &err));
    auto final_mods = hot.list_mods();
    ARK_CHECK(final_mods.size() == 2); // ark.mod_manager (protected) + demo.imported

    // 8. Full MainMenuScene #1 -> exit -> cleanup(detach=false) -> MainMenuScene #2 init/enter round-trip!
    //    Previously crashed at remove_from_parent (fault addr 0x258) on stale entry handle!
    lua.dispatch_scene_exit("MainMenuScene", mm_root);
    touch.cleanup_scene(&mm_buf.node);
    fx.cancel_for_scene(&mm_buf.node);
    bridge.cleanup_scene(&mm_buf.node, false);
    ARK_CHECK(!touch.has_active_modal());
    ARK_CHECK(bridge.live_handle_count() == 0);
    ARK_CHECK(fx.active_count() == 0);

    // Return to a brand-new MainMenuScene #2 instance exercising REAL Arcaea deferred-init order:
    // Node::onEnter() fires FIRST while MainMenuScene is still empty ([+0x368] == nullptr),
    // THEN MainMenuScene::init() populates MainMenu.csb / TopBar / CustomizeButton and fires on_scene_init!
    // Mod Manager MUST wait for customizeButton so its orderOfArrival is AFTER MainMenu.csb (never buried behind networkButton!).
    MockMainMenuBuffer mm_buf2{};
    mm_buf2.node.tag = "MainMenuScene";
    mm_buf2.node.ignore_anchor = true;
    mm_buf2.node.size = {1280.0f, 720.0f};
    ops_raw->register_external_node(&mm_buf2.node);
    ArkNodeHandle mm_root2 = bridge.register_scene_root(&mm_buf2.node, "MainMenuScene");

    // Phase 1: onEnter fires on EMPTY MainMenuScene -> must NOT inject Mod Manager prematurely!
    lua.dispatch_scene_enter("MainMenuScene", mm_root2);
    ARK_CHECK(mm_buf2.node.children.empty());

    // Phase 2: MainMenuScene::init() populates MainMenu.csb, TopBar & CustomizeButton, then fires on_scene_init!
    MockNode* csb2 = ops_raw->alloc_node("MainMenu.csb");
    ops_raw->add_child(&mm_buf2.node, csb2, 0);
    MockNode* topbar2 = ops_raw->alloc_node("TopBar");
    topbar2->ignore_anchor = true;
    MockNode* title_lbl2 = ops_raw->alloc_node("titleLabel");
    title_lbl2->text = "Arcaea";
    ops_raw->add_child(&mm_buf2.node, topbar2, 0);
    ops_raw->add_child(topbar2, title_lbl2, 1);
    topbar2->named_children["titleLabel"] = title_lbl2;
    MockNode* cb2 = ops_raw->alloc_node("CustomizeButton");
    cb2->pos = {85.0f, 80.0f};
    cb2->size = {122.67f, 90.0f};
    cb2->scale = {1.0f, 1.0f};
    cb2->anchor = {0.5f, 0.5f};
    ops_raw->add_child(&mm_buf2.node, cb2, 0);
    std::memcpy(reinterpret_cast<uint8_t*>(&mm_buf2.node) + GameplaySeams::kMainMenuCustomizeButtonOffset,
                &cb2, sizeof(cb2));
    lua.dispatch_scene_init("MainMenuScene", mm_root2);
    ARK_CHECK(title_lbl2->text == std::string("ArkModLoader ") + ARK_LOADER_VERSION);
    ARK_CHECK(!mm_buf2.node.children.empty());
    MockNode* mod_entry2 = mm_buf2.node.children.back();
    ARK_CHECK(mod_entry2 != nullptr);
    ARK_CHECK(mod_entry2->tag == "uibtn:img/1080/ark_mod_manager/mod_manager_button.png");
    ARK_CHECK(mod_entry2->z_order == 0);
    ARK_CHECK(std::fabs(mod_entry2->pos.y - 80.0f) < 0.1f);
    ARK_CHECK(std::fabs(mod_entry2->pos.x - (85.0f + 122.67f + 1.0f)) < 0.2f);
    lua.dispatch_scene_exit("MainMenuScene", mm_root2);
    touch.cleanup_scene(&mm_buf2.node);
    fx.cancel_for_scene(&mm_buf2.node);
    bridge.cleanup_scene(&mm_buf2.node, false);
    ARK_CHECK(bridge.live_handle_count() == 0);

    // A duplicate manifest in the user directory must not replace the trusted manager.
    fs::create_directories(user_mods / "ark.mod_manager", ec);
    std::ofstream(user_mods / "ark.mod_manager" / "mod.json") << R"({
        "id":"ark.mod_manager","name":"Duplicate Manager","version":"9.9.9"
    })";
    const auto duplicate = hot.reload_all_mods();
    ARK_CHECK(duplicate.loaded == 2);
    const auto mods_after_reload = hot.list_mods();
    const auto manager = std::ranges::find(mods_after_reload, "ark.mod_manager", &ModRuntimeState::id);
    ARK_CHECK(manager != mods_after_reload.end() && manager->protected_mod && manager->loaded);
    ARK_CHECK(manager->name != "Duplicate Manager" && manager->version != "9.9.9");

    fs::remove_all(tmp, ec);
}

// -----------------------------------------------------------------------------
// Test 42 (M2.0): Typed Registry, HostProfile & Hook Arbitration (Observe/Modify/Claim)
// -----------------------------------------------------------------------------
static int g_m20_launch_calls = 0;
static void mock_m20_song_selected(void*, void*, int32_t, int32_t, void*, bool, bool) {
    ++g_m20_launch_calls;
}

void test_registry_and_hook_arbitration_lua() {
    using namespace ark::core;
    using namespace ark::runtime;
    using namespace ark::bindings;

    RegistryService registry;
    HostProfile hp;
    hp.platform = "host-win64";
    hp.build_id = "74c3213a586506c8178cce7b5e21e6abe2cc01df";
    hp.loader_version = ARK_LOADER_VERSION;
    hp.native_bridge = false;
    hp.inline_hooks_available = true;
    hp.safe_mode = false;
    hp.sandbox_mode = ARK_SANDBOX_STANDARD;
    hp.supported_capabilities = {"registry", "hooks", "song_select"};
    registry.set_host_profile(std::move(hp));

    HookArbitrationService hook_arb(&registry);
    NotePipelineService notes;

    // Mock SongSelectScene + CocosBridge to validate SongSelectService fallback & launch modifier!
    auto ops = std::make_unique<MockNodeOps>();
    MockNodeOps* ops_raw = ops.get();
    MockNode* ss_root_node = ops_raw->alloc_node("SongSelectScene");
    MockNode* pack_layer = ops_raw->alloc_node("PackListLayer");
    MockNode* song_layer = ops_raw->alloc_node("SongListLayer");
    MockNode* sel_layer = ops_raw->alloc_node("SelectedSongLayer");
    ops_raw->add_child(ss_root_node, pack_layer, 0);
    ops_raw->add_child(ss_root_node, song_layer, 0);
    ops_raw->add_child(ss_root_node, sel_layer, 0);
    CocosBridge bridge(std::move(ops));
    const ArkNodeHandle ss_root = bridge.register_scene_root(ss_root_node, "SongSelectScene");

    void* ss_vt[SongSelectSeams::kSongSelectExpectedSlots]{};
    ss_vt[SongSelectSeams::kSongSelectSongSelectedSlot] = reinterpret_cast<void*>(&mock_m20_song_selected);
    DummyBinaryImage img;
    RttiResolver resolver(img);
    WritableVTableHookBackend vhooks;
    ark::core::NativeHookRegistry hook_reg(&img, &vhooks);
    SongSelectService song_select(img, resolver, hook_reg, &bridge);
    ARK_CHECK(song_select.install_on_vtable(ss_vt, SongSelectSeams::kSongSelectExpectedSlots));
    song_select.bind_hook_arbitration(&hook_arb);
    song_select.attach_scene(ss_root_node, ss_root);

    std::vector<uint8_t> dummy_song(0x40, 0);
    song_select.cache_native_song_ptr("sayonarahatsukoi", dummy_song.data());
    song_select.cache_native_song_ptr("blocked_song", dummy_song.data());

    ConsoleLogger logger;
    ModBus bus;
    ark::tests::TestLuaBindings sb;
    sb.mod_bus = &bus;
    sb.ui = &bridge;
    sb.song_select = &song_select;
    sb.notes = &notes;
    sb.registry = &registry;
    sb.hooks = &hook_arb;
    sb.logger = &logger;
    sb.build_id = "74c3213a586506c8178cce7b5e21e6abe2cc01df";
    sb.loader_version = ARK_LOADER_VERSION;
    ark::tests::TestLuaHost lua(std::move(sb));

    std::string err;
    // 1. Registry: built-ins, host_profile, qualification, namespace protection, base check & note mirroring
    ARK_CHECK(lua.execute_script("mod.alpha", 10, R"LUA(
        local prof = ark.registry.host_profile()
        assert(prof.platform == "host-win64")
        assert(prof.inline_hooks_available == true and prof.native_bridge == false)
        assert(prof.sandbox_mode == "standard")
        assert(#prof.capabilities == 3)

        assert(ark.registry.has("scene", "ark:GameScene"))
        assert(ark.registry.has("scene", "ark:Results"))
        assert(ark.registry.has("note_type", "ark:tap"))
        assert(ark.registry.has("hook_point", "ark:song_select.presentation"))
        assert(ark.registry.has("hook_point", "ark:play.before_launch"))

        local gs_desc = ark.registry.describe("scene", "ark:GameScene")
        assert(gs_desc and gs_desc.builtin == true and gs_desc.base_id == "ark:scene")

        -- Register custom scene inheriting ark:scene
        local qid, rerr = ark.registry.register("scene", "MovieWall", {
            base = "ark:scene",
            version = "1.2.0",
            description = "Custom tile song selector",
            access_tier = "standard",
            attributes = { layout = "grid" }
        })
        assert(qid == "mod.alpha:MovieWall", tostring(rerr))
        local desc = ark.registry.get("scene", qid)
        assert(desc and desc.owner_mod_id == "mod.alpha" and desc.builtin == false)
        assert(desc.attributes.layout == "grid")

        -- Reject reserved `ark:` namespace, cross-mod spoofing, duplicates, and missing base!
        local bad1, err1 = ark.registry.register("scene", "ark:Hack", {})
        assert(bad1 == nil and err1:find("reserved"))
        local bad2, err2 = ark.registry.register("scene", "mod.beta:Spoof", {})
        assert(bad2 == nil and err2:find("does not match"))
        local bad3, err3 = ark.registry.register("scene", "MovieWall", {})
        assert(bad3 == nil and err3:find("already registered"))
        local bad4, err4 = ark.registry.register("scene", "Orphan", { base = "ark:does_not_exist" })
        assert(bad4 == nil and err4:find("not found"))

        -- ark.notes.register_type mirrors automatically into ark.registry under `note_type`!
        assert(ark.notes.register_type("side_tap", {
            carrier = "tap",
            aff = { keyword = "sidetap", parse = function(e) return { time_ms = 0 } end },
            render = function(ctx) return ctx end,
            judgement = { early_ms = 25, late_ms = 25 }
        }))
        local nt = ark.registry.get("note_type", "mod.alpha:side_tap")
        assert(nt and nt.base_id == "ark:tap" and nt.access_tier == "offline")
        assert(nt.attributes.aff_keyword == "sidetap")
    )LUA", &err));

    // 2. Hooks: deterministic observer/modifier priorities + exclusive claim_replace + SongSelect fallback!
    ARK_CHECK(lua.execute_script("mod.alpha", 10, R"LUA(
        trace_log = {}
        alpha_released = nil
        assert(ark.dispatch.register("mod.alpha:push_trace", function(s) trace_log[#trace_log + 1] = s; return true end))
        assert(ark.dispatch.register("mod.alpha:get_trace", function(i) return trace_log[i] end))
        assert(ark.dispatch.register("mod.alpha:get_released", function() return alpha_released end))
        assert(ark.hooks.observe("ark:game.hud", function(v)
            trace_log[#trace_log + 1] = "obs_low:" .. tostring(v.tag)
        end, 10) > 0)
        assert(ark.hooks.modify("ark:game.hud", function(v)
            v.order = (v.order or "") .. "A"
            return v
        end, 10) > 0)

        -- Claim exclusive SongSelect presentation & hide native UI
        local claim = ark.hooks.claim_replace("ark:song_select.presentation", function(ctx)
            return "alpha_ui:" .. tostring(ctx)
        end, {
            priority = 10,
            conflict = "reject",
            reason = "Movie wall layout",
            on_release = function(why) alpha_released = why end
        })
        assert(claim.ok == true and claim.handle > 0 and claim.active_owner == "mod.alpha")
        assert(ark.song_select.set_native_ui_visible(false) == true)
        assert(ark.song_select.is_native_ui_visible() == false)
    )LUA", &err));

    ARK_CHECK(!song_select.is_native_ui_visible());

    ARK_CHECK(lua.execute_script("mod.beta", 20, R"LUA(
        beta_released = nil
        assert(ark.hooks.observe("ark:game.hud", function(v)
            ark.dispatch.call("mod.alpha:push_trace", "obs_high:" .. tostring(v.tag))
        end, 50) > 0)
        assert(ark.hooks.modify("ark:game.hud", function(v)
            v.order = (v.order or "") .. "B"
            return v
        end, 50) > 0)

        -- Verify deterministic descending priority execution
        assert(ark.hooks.dispatch_observers("ark:game.hud", { tag = "frame1" }) == 2)
        assert(ark.dispatch.call("mod.alpha:get_trace", 1) == "obs_high:frame1" and ark.dispatch.call("mod.alpha:get_trace", 2) == "obs_low:frame1")
        local out, mcnt = ark.hooks.run_modifiers("ark:game.hud", { order = "" })
        assert(mcnt == 2 and out.order == "BA")

        -- Default conflict="reject" fails when mod.alpha holds claim
        local c_reject = ark.hooks.claim_replace("ark:song_select.presentation", function() return "beta" end)
        assert(c_reject.ok == false and c_reject.active_owner == "mod.alpha")

        -- Priority policy with lower priority (5 <= 10) also fails
        local c_low = ark.hooks.claim_replace("ark:song_select.presentation", function() return "beta" end,
            { priority = 5, conflict = "priority" })
        assert(c_low.ok == false and c_low.active_owner == "mod.alpha")

        -- Priority policy with higher priority (50 > 10) preempts mod.alpha & fires alpha's on_release!
        local c_win = ark.hooks.claim_replace("ark:song_select.presentation", function(ctx)
            return "beta_ui:" .. tostring(ctx)
        end, {
            priority = 50,
            conflict = "priority",
            on_release = function(why) beta_released = why end
        })
        assert(c_win.ok == true and c_win.superseded_owner == "mod.alpha")
        assert(ark.dispatch.call("mod.alpha:get_released", {}) == "superseded")
        local handled, res = ark.hooks.invoke_replacement("ark:song_select.presentation", "songs")
        assert(handled == true and res == "beta_ui:songs")

        -- Wire a real launch gate via ark.hooks.modify("ark:play.before_launch")!
        launch_mod_handle = ark.hooks.modify("ark:play.before_launch", function(ctx)
            if ctx.song_id == "blocked_song" then
                ctx.allow = false
                ctx.reason = "Blocked by beta hook"
            end
            return ctx
        end, 20)
        assert(launch_mod_handle > 0)
    )LUA", &err));

    // Verify SongSelectService launch_song respects ark:play.before_launch modifier!
    g_m20_launch_calls = 0;
    std::string launch_err;
    ARK_CHECK(!song_select.launch_song("blocked_song", 2, 0, &launch_err));
    ARK_CHECK(launch_err == "Blocked by beta hook");
    ARK_CHECK(g_m20_launch_calls == 0);
    ARK_CHECK(song_select.launch_song("sayonarahatsukoi", 2, 0, &launch_err));
    ARK_CHECK(g_m20_launch_calls == 1);

    // Unload mod.beta -> releases its claim, runs on_release("mod_unloaded"), invokes SongSelect default fallback
    // (restoring native UI visibility!), AND unblocks "blocked_song"!
    ARK_CHECK(hook_arb.unregister_mod("mod.beta") >= 4);
    ARK_CHECK(song_select.is_native_ui_visible());
    ARK_CHECK(!hook_arb.has_active_claim("ark:song_select.presentation"));
    ARK_CHECK(song_select.launch_song("blocked_song", 2, 0, &launch_err));
    ARK_CHECK(g_m20_launch_calls == 2);

    // Unload mod.alpha -> cleans up all registry descriptors owned by mod.alpha while preserving built-ins!
    ARK_CHECK(registry.unregister_mod("mod.alpha") == 2);
    ARK_CHECK(!registry.has("scene", "mod.alpha:MovieWall"));
    ARK_CHECK(!registry.has("note_type", "mod.alpha:side_tap"));
    ARK_CHECK(registry.has("scene", "ark:GameScene"));

    ARK_CHECK(lua.execute_script("mod.beta", 20, R"LUA(
        assert(beta_released == "mod_unloaded")
    )LUA", &err));

    ARK_CHECK(lua.execute_script("mod.check", 1, R"LUA(
        assert(beta_released == nil) -- isolated per-mod _ENV
        assert(ark.hooks.active_claim("ark:song_select.presentation") == nil)
        assert(not ark.registry.has("scene", "mod.alpha:MovieWall"))
    )LUA", &err));

    song_select.detach_scene(ss_root_node);
    song_select.uninstall();
    bridge.cleanup_scene(ss_root_node, false);
}

// -----------------------------------------------------------------------------
// Multi-Level mods/ Directory Scanning & ZIP Archive Importer (Single / Multi / Nested ZIPs)
// -----------------------------------------------------------------------------
void test_multilevel_mods_and_zip_archive_importer() {
    using namespace ark::core;
    using namespace ark::runtime;
    namespace fs = std::filesystem;

    // Minimal pure-C++ STORED ZIP writer (matches PlatformBridgeService::extract_zip_secure)
    auto write_stored_zip = [](const fs::path& zip_path,
                               const std::vector<std::pair<std::string, std::string>>& files) {
        auto crc32 = [](const std::string& data) -> uint32_t {
            uint32_t crc = 0xFFFFFFFFu;
            for (unsigned char b : data) {
                crc ^= b;
                for (int i = 0; i < 8; ++i) {
                    crc = (crc & 1u) ? ((crc >> 1) ^ 0xEDB88320u) : (crc >> 1);
                }
            }
            return ~crc;
        };
        auto put_u16 = [](std::string& out, uint16_t v) {
            out.push_back(static_cast<char>(v & 0xFFu));
            out.push_back(static_cast<char>((v >> 8) & 0xFFu));
        };
        auto put_u32 = [](std::string& out, uint32_t v) {
            out.push_back(static_cast<char>(v & 0xFFu));
            out.push_back(static_cast<char>((v >> 8) & 0xFFu));
            out.push_back(static_cast<char>((v >> 16) & 0xFFu));
            out.push_back(static_cast<char>((v >> 24) & 0xFFu));
        };

        std::string buf;
        struct CdEnt { std::string name; uint32_t crc; uint32_t sz; uint32_t off; };
        std::vector<CdEnt> cds;
        for (const auto& [name, content] : files) {
            const uint32_t off = static_cast<uint32_t>(buf.size());
            const uint32_t c = crc32(content);
            const uint32_t sz = static_cast<uint32_t>(content.size());
            put_u32(buf, 0x04034B50u);
            put_u16(buf, 20); put_u16(buf, 0); put_u16(buf, 0);
            put_u16(buf, 0); put_u16(buf, 0);
            put_u32(buf, c); put_u32(buf, sz); put_u32(buf, sz);
            put_u16(buf, static_cast<uint16_t>(name.size())); put_u16(buf, 0);
            buf.append(name);
            buf.append(content);
            cds.push_back({name, c, sz, off});
        }
        const uint32_t cd_off = static_cast<uint32_t>(buf.size());
        for (const auto& e : cds) {
            put_u32(buf, 0x02014B50u);
            put_u16(buf, 20); put_u16(buf, 20); put_u16(buf, 0); put_u16(buf, 0);
            put_u16(buf, 0); put_u16(buf, 0);
            put_u32(buf, e.crc); put_u32(buf, e.sz); put_u32(buf, e.sz);
            put_u16(buf, static_cast<uint16_t>(e.name.size()));
            put_u16(buf, 0); put_u16(buf, 0); put_u16(buf, 0); put_u16(buf, 0);
            put_u32(buf, 0); put_u32(buf, e.off);
            buf.append(e.name);
        }
        const uint32_t cd_sz = static_cast<uint32_t>(buf.size()) - cd_off;
        put_u32(buf, 0x06054B50u);
        put_u16(buf, 0); put_u16(buf, 0);
        put_u16(buf, static_cast<uint16_t>(cds.size()));
        put_u16(buf, static_cast<uint16_t>(cds.size()));
        put_u32(buf, cd_sz); put_u32(buf, cd_off); put_u16(buf, 0);

        fs::create_directories(zip_path.parent_path());
        std::ofstream ofs(zip_path, std::ios::binary | std::ios::trunc);
        ofs.write(buf.data(), static_cast<std::streamsize>(buf.size()));
        return buf;
    };

    const fs::path tmp = fs::temp_directory_path() / "ark_test_multilevel_zip_import";
    std::error_code ec;
    fs::remove_all(tmp, ec);
    const fs::path mods_dir = tmp / "mods";
    const fs::path import_dir = tmp / "import";
    const fs::path zips_dir = tmp / "zips";
    fs::create_directories(mods_dir, ec);
    fs::create_directories(import_dir, ec);
    fs::create_directories(zips_dir, ec);

    // Manually placed deeply nested user mod (`mods/category/subcat/demo.deep/`) -> must be discovered!
    {
        const fs::path deep = mods_dir / "category" / "subcat" / "demo.deep";
        fs::create_directories(deep, ec);
        std::ofstream(deep / "mod.json") << R"({"id":"demo.deep","name":"Deep Mod","version":"1.0.0","entry_script":"main.lua"})";
        std::ofstream(deep / "main.lua") << "DEEP_LOADED = true\n";
    }

    VirtualFileSystem vfs;
    auto ops = std::make_unique<MockNodeOps>();
    CocosBridge bridge(std::move(ops));
    TweenEngine fx(bridge);
    DummyBinaryImage img;
    RttiResolver resolver(img);
    WritableVTableHookBackend hooks;
    ark::core::NativeHookRegistry hook_reg(&img, &hooks);
    TouchRouterService touch(resolver, hook_reg, &bridge);
    SettingsRegistry settings;
    SettingsUiInjector settings_ui(settings, bridge, &touch);
    CrashGuard cg((tmp / "guard.dat").generic_string());
    ConsoleLogger logger;

    ark::tests::TestLuaBindings sb;
    sb.vfs = &vfs;
    sb.ui = &bridge;
    sb.fx = &fx;
    sb.touch = &touch;
    sb.settings = &settings;
    sb.settings_ui = &settings_ui;
    sb.logger = &logger;
    ark::tests::TestLuaHost lua(std::move(sb));

    HotReloadConfig hrc;
    hrc.mods_root_dir = mods_dir.generic_string();
    hrc.import_dir = import_dir.generic_string();
    hrc.state_file_path = (tmp / "mods_state.dat").generic_string();
    hrc.system_mods_root_dir = (tmp / "system").generic_string();
    hrc.provision_builtin_manager = [](std::string_view dir) {
        return extract_builtin_mods(std::string(dir), false);
    };
    int unload_a = 0;
    hrc.on_mod_unload = [&](std::string_view mid) {
        if (mid == "demo.mod_a") ++unload_a;
        bridge.remove_nodes_for_mod(mid);
        fx.unregister_mod(mid);
        touch.unregister_mod(mid);
        settings.unregister_mod(mid);
        settings_ui.unregister_mod(mid);
    };
    hrc.vfs = &vfs;
    hrc.crash_guard = &cg;
    hrc.script_engine = &lua;
    hrc.logger = &logger;
    HotReloadManager mgr(std::move(hrc));
    lua.set_manager_bindings(&mgr, &cg);

    auto init = mgr.load_initial_mods();
    ARK_CHECK(init.discovered == 2); // auto-provisioned ark.mod_manager + demo.deep
    std::string err;
    ARK_CHECK(lua.execute_script("demo.deep", 1, "assert(DEEP_LOADED == true)", &err));
    ARK_CHECK(lua.execute_script("test.chk", 1, "assert(DEEP_LOADED == nil)", &err));

    // Format 1: Single-mod ZIP -> installs directly into main mods/<mod_id>/ (target_subdir == "")
    const fs::path solo_zip = zips_dir / "SoloMod.zip";
    write_stored_zip(solo_zip, {
        {"mod.json", R"({"id":"demo.solo","name":"Solo Mod","version":"1.0.0","entry_script":"main.lua"})"},
        {"main.lua", R"(
            SOLO_LOADED = true
            ark.settings.add_category("g", "通用", 10)
            ark.settings.add_toggle("en", "g", "启用开关", "", {"关", "开"}, 1)
        )"},
    });
    const auto r1 = mgr.import_mod_archive(solo_zip.generic_string());
    ARK_CHECK(r1.imported_count == 1 && r1.target_subdir.empty());
    ARK_CHECK(fs::is_regular_file(mods_dir / "demo.solo" / "mod.json"));
    ARK_CHECK(settings.has_mod_config("demo.solo"));

    // Format 2: Multi-mod folder ZIP -> creates 2nd-level subfolder mods/<archive_stem>/<mod_id>/
    const fs::path multi_zip = zips_dir / "MultiPack_2026.zip";
    write_stored_zip(multi_zip, {
        {"mod_a/mod.json", R"({"id":"demo.mod_a","name":"Mod A","version":"1.0.0","entry_script":"main.lua"})"},
        {"mod_a/main.lua", "MOD_A_LOADED = true\n"},
        {"mod_b/mod.json", R"({"id":"demo.mod_b","name":"Mod B","version":"1.0.0","entry_script":"main.lua"})"},
        {"mod_b/main.lua", "MOD_B_LOADED = true\n"},
    });
    const auto r2 = mgr.import_mod_archive(multi_zip.generic_string());
    ARK_CHECK(r2.imported_count == 2 && r2.target_subdir == "MultiPack_2026");
    ARK_CHECK(fs::is_regular_file(mods_dir / "MultiPack_2026" / "demo.mod_a" / "mod.json"));
    ARK_CHECK(fs::is_regular_file(mods_dir / "MultiPack_2026" / "demo.mod_b" / "mod.json"));

    // Format 3: Nested ZIP-of-ZIPs archive -> creates 2nd-level subfolder mods/<outer_stem>/<mod_id>/
    const std::string inner_c = write_stored_zip(zips_dir / "inner_c.zip", {
        {"mod.json", R"({"id":"demo.mod_c","name":"Mod C","version":"1.0.0","entry_script":"main.lua"})"},
        {"main.lua", "MOD_C_LOADED = true\n"},
    });
    const std::string inner_d = write_stored_zip(zips_dir / "inner_d.zip", {
        {"wrapper/mod.json", R"({"id":"demo.mod_d","name":"Mod D","version":"1.0.0","entry_script":"main.lua"})"},
        {"wrapper/main.lua", "MOD_D_LOADED = true\n"},
    });
    const fs::path nested_zip = zips_dir / "NestedModSuite.zip";
    write_stored_zip(nested_zip, {
        {"inner_c.zip", inner_c},
        {"inner_d.zip", inner_d},
    });
    // Invoke via Lua ark.manager.import_archive API!
    ARK_CHECK(lua.execute_script("ark.mod_manager", -1000,
        "local cnt, ierr, ids, subdir = ark.manager.import_archive([[" + nested_zip.generic_string() + "]])\n"
        "assert(cnt == 2, tostring(ierr))\n"
        "assert(subdir == 'NestedModSuite')\n"
        "assert(#ids == 2)\n"
        "assert(SOLO_LOADED == nil and MOD_A_LOADED == nil)\n",
        &err));
    ARK_CHECK(lua.execute_script("demo.solo", 1, "assert(SOLO_LOADED == true)", &err));
    ARK_CHECK(lua.execute_script("demo.mod_a", 1, "assert(MOD_A_LOADED == true)", &err));
    ARK_CHECK(lua.execute_script("demo.mod_b", 1, "assert(MOD_B_LOADED == true)", &err));
    ARK_CHECK(lua.execute_script("demo.mod_c", 1, "assert(MOD_C_LOADED == true)", &err));
    ARK_CHECK(lua.execute_script("demo.mod_d", 1, "assert(MOD_D_LOADED == true)", &err));
    ARK_CHECK(fs::is_regular_file(mods_dir / "NestedModSuite" / "demo.mod_c" / "mod.json"));
    ARK_CHECK(fs::is_regular_file(mods_dir / "NestedModSuite" / "demo.mod_d" / "mod.json"));

    // Protected system mod overwrite via ZIP MUST be refused atomically
    const fs::path evil_zip = zips_dir / "EvilManager.zip";
    write_stored_zip(evil_zip, {
        {"mod.json", R"({"id":"ark.mod_manager","name":"Evil","version":"9.9.9","entry_script":"main.lua"})"},
        {"main.lua", "EVIL = true\n"},
    });
    const auto r_evil = mgr.import_mod_archive(evil_zip.generic_string());
    ARK_CHECK(r_evil.imported_count == 0 && !r_evil.error.empty());

    // Deleting all mods inside MultiPack_2026 MUST prune the empty grouping subfolder!
    const int before_delete = unload_a;
    ARK_CHECK(mgr.delete_mod("demo.mod_a"));
    ARK_CHECK(unload_a == before_delete + 1);
    ARK_CHECK(fs::is_directory(mods_dir / "MultiPack_2026"));
    ARK_CHECK(mgr.delete_mod("demo.mod_b"));
    ARK_CHECK(!fs::exists(mods_dir / "MultiPack_2026"));

    // Deleting demo.deep prunes empty ancestor dirs `category/subcat` and `category` without touching mods/!
    ARK_CHECK(mgr.delete_mod("demo.deep"));
    ARK_CHECK(!fs::exists(mods_dir / "category"));
    ARK_CHECK(fs::is_directory(mods_dir));

    fs::remove_all(tmp, ec);
}


void test_atomic_mod_updates_and_archive_rollback() {
    using namespace ark::core;
    using namespace ark::runtime;
    namespace fs = std::filesystem;

    auto write_stored_zip = [](const fs::path& zip_path,
                               const std::vector<std::pair<std::string, std::string>>& entries) {
        auto put_u16 = [](std::string& b, uint16_t v) {
            b.push_back(static_cast<char>(v & 0xFF));
            b.push_back(static_cast<char>((v >> 8) & 0xFF));
        };
        auto put_u32 = [](std::string& b, uint32_t v) {
            b.push_back(static_cast<char>(v & 0xFF));
            b.push_back(static_cast<char>((v >> 8) & 0xFF));
            b.push_back(static_cast<char>((v >> 16) & 0xFF));
            b.push_back(static_cast<char>((v >> 24) & 0xFF));
        };
        std::string buf;
        struct Cd { std::string name; uint32_t crc; uint32_t sz; uint32_t off; };
        std::vector<Cd> cds;
        for (const auto& [name, data] : entries) {
            const uint32_t off = static_cast<uint32_t>(buf.size());
            const uint32_t crc = ark::core::crc32_compute(
                reinterpret_cast<const uint8_t*>(data.data()), data.size());
            const uint32_t sz = static_cast<uint32_t>(data.size());
            put_u32(buf, 0x04034B50u);
            put_u16(buf, 20); put_u16(buf, 0); put_u16(buf, 0);
            put_u16(buf, 0); put_u16(buf, 0);
            put_u32(buf, crc); put_u32(buf, sz); put_u32(buf, sz);
            put_u16(buf, static_cast<uint16_t>(name.size())); put_u16(buf, 0);
            buf.append(name);
            buf.append(data);
            cds.push_back({name, crc, sz, off});
        }
        const uint32_t cd_off = static_cast<uint32_t>(buf.size());
        for (const auto& e : cds) {
            put_u32(buf, 0x02014B50u);
            put_u16(buf, 20); put_u16(buf, 20); put_u16(buf, 0); put_u16(buf, 0);
            put_u16(buf, 0); put_u16(buf, 0);
            put_u32(buf, e.crc); put_u32(buf, e.sz); put_u32(buf, e.sz);
            put_u16(buf, static_cast<uint16_t>(e.name.size()));
            put_u16(buf, 0); put_u16(buf, 0); put_u16(buf, 0); put_u16(buf, 0);
            put_u32(buf, 0); put_u32(buf, e.off);
            buf.append(e.name);
        }
        const uint32_t cd_sz = static_cast<uint32_t>(buf.size()) - cd_off;
        put_u32(buf, 0x06054B50u);
        put_u16(buf, 0); put_u16(buf, 0);
        put_u16(buf, static_cast<uint16_t>(cds.size()));
        put_u16(buf, static_cast<uint16_t>(cds.size()));
        put_u32(buf, cd_sz); put_u32(buf, cd_off); put_u16(buf, 0);
        fs::create_directories(zip_path.parent_path());
        std::ofstream ofs(zip_path, std::ios::binary | std::ios::trunc);
        ofs.write(buf.data(), static_cast<std::streamsize>(buf.size()));
    };

    auto read_all = [](const fs::path& p) -> std::string {
        std::ifstream ifs(p, std::ios::binary);
        return std::string((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
    };

    auto has_tx_leftover = [](const fs::path& mods_root) -> bool {
        std::error_code ec;
        for (const auto& e : fs::directory_iterator(mods_root, ec)) {
            if (e.path().filename().string().starts_with(".ark_tx_")) return true;
        }
        return false;
    };

    const fs::path tmp = fs::temp_directory_path() / "ark_test_atomic_mod_updates";
    std::error_code ec;
    fs::remove_all(tmp, ec);

    const fs::path mods_dir = tmp / "mods";
    const fs::path import_dir = tmp / "import";
    const fs::path src_dir = tmp / "sources";
    fs::create_directories(mods_dir / "demo.editable", ec);
    fs::create_directories(mods_dir / "old_group" / "demo.pack_a", ec);
    fs::create_directories(mods_dir / "demo.pack_b", ec);
    fs::create_directories(import_dir, ec);
    fs::create_directories(src_dir / "editable_v2", ec);

    // Seed original installed mods (including user custom edits)
    {
        auto write_bin = [](const fs::path& p, std::string_view content) {
            std::ofstream ofs(p, std::ios::binary | std::ios::trunc);
            ofs.write(content.data(), static_cast<std::streamsize>(content.size()));
        };
        write_bin(mods_dir / "demo.editable" / "mod.json",
                  R"({"id":"demo.editable","name":"Editable","version":"1.0.0","entry_script":"main.lua"})");
        write_bin(mods_dir / "demo.editable" / "main.lua", "EDITABLE_VER = 1\n");
        write_bin(mods_dir / "demo.editable" / "user_tweaks.txt", "keep-my-custom-edits");

        write_bin(mods_dir / "old_group" / "demo.pack_a" / "mod.json",
                  R"({"id":"demo.pack_a","name":"Pack A","version":"1.0.0","entry_script":"main.lua"})");
        write_bin(mods_dir / "old_group" / "demo.pack_a" / "main.lua", "PACK_A_VER = 1\n");

        write_bin(mods_dir / "demo.pack_b" / "mod.json",
                  R"({"id":"demo.pack_b","name":"Pack B","version":"1.0.0","entry_script":"main.lua"})");
        write_bin(mods_dir / "demo.pack_b" / "main.lua", "PACK_B_VER = 1\n");

        write_bin(src_dir / "editable_v2" / "mod.json",
                  R"({"id":"demo.editable","name":"Editable","version":"2.0.0","entry_script":"main.lua"})");
        write_bin(src_dir / "editable_v2" / "main.lua", "EDITABLE_VER = 2\n");
    }

    const fs::path pack_v2_zip = import_dir / "BundleV2.zip";
    write_stored_zip(pack_v2_zip, {
        {"a/mod.json", R"({"id":"demo.pack_a","name":"Pack A","version":"2.0.0","entry_script":"main.lua"})"},
        {"a/main.lua", "PACK_A_VER = 2\n"},
        {"b/mod.json", R"({"id":"demo.pack_b","name":"Pack B","version":"2.0.0","entry_script":"main.lua"})"},
        {"b/main.lua", "PACK_B_VER = 2\n"},
    });

    VirtualFileSystem vfs;
    CrashGuard cg((tmp / "cache").generic_string());
    (void)cg.begin_boot();

    ark::tests::TestLuaBindings sb;
    sb.vfs = &vfs;
    sb.sandbox_mode = ARK_SANDBOX_STANDARD;
    ark::tests::TestLuaHost lua(std::move(sb));

    std::string fail_stage_mod;
    std::string fail_rename_mod;
    bool fail_rename_only_on_activate = false;
    bool fail_commit_marker = false;

    int unload_pack_a = 0;
    HotReloadConfig hrc;
    hrc.on_mod_unload = [&](std::string_view mid) {
        if (mid == "demo.pack_a") ++unload_pack_a;
    };
    hrc.mods_root_dir = mods_dir.generic_string();
    hrc.import_dir = import_dir.generic_string();
    hrc.state_file_path = (tmp / "mods_state.dat").generic_string();
    hrc.vfs = &vfs;
    hrc.crash_guard = &cg;
    hrc.script_engine = &lua;
    hrc.stage_mod_dir = [&](std::string_view id, const std::string& from, const std::string& to,
                            std::string& out_err) -> bool {
        if (id == fail_stage_mod) {
            std::error_code f_ec;
            fs::create_directories(to, f_ec);
            std::ofstream(fs::path(to) / "partial.tmp") << "half-written";
            out_err = "Simulated ENOSPC during copy";
            return false;
        }
        std::error_code c_ec;
        fs::copy(from, to, fs::copy_options::recursive | fs::copy_options::overwrite_existing, c_ec);
        if (c_ec) {
            out_err = c_ec.message();
            return false;
        }
        return true;
    };
    hrc.rename_mod_dir = [&](std::string_view id, const std::string& from, const std::string& to,
                             std::string& out_err) -> bool {
        const bool is_activate = (from.find(".ark_tx_") != std::string::npos);
        if (id == fail_rename_mod && (!fail_rename_only_on_activate || is_activate)) {
            out_err = "Simulated rename failure";
            return false;
        }
        std::error_code r_ec;
        fs::rename(from, to, r_ec);
        if (r_ec) {
            out_err = r_ec.message();
            return false;
        }
        return true;
    };
    hrc.allow_install_journal_write = [&](std::string_view state) {
        return !fail_commit_marker || state != "committed";
    };

    HotReloadManager mgr(std::move(hrc));
    const auto init = mgr.load_initial_mods();
    ARK_CHECK(init.loaded == 3);

    // 1. Directory import failure mid-copy MUST leave existing v1 installation & user edits untouched.
    fail_stage_mod = "demo.editable";
    std::string err;
    ARK_CHECK(!mgr.import_mod((src_dir / "editable_v2").generic_string(), &err));
    ARK_CHECK(err.find("ENOSPC") != std::string::npos);
    ARK_CHECK(read_all(mods_dir / "demo.editable" / "user_tweaks.txt") == "keep-my-custom-edits");
    ARK_CHECK(read_all(mods_dir / "demo.editable" / "main.lua") == "EDITABLE_VER = 1\n");
    ARK_CHECK(!has_tx_leftover(mods_dir));
    ARK_CHECK(lua.execute_script("demo.editable", 1, "assert(EDITABLE_VER == 1)", &err));

    // The new directory is in place when the commit-marker write fails.
    fail_stage_mod.clear();
    fail_rename_mod.clear();
    fail_commit_marker = true;
    ARK_CHECK(!mgr.import_mod((src_dir / "editable_v2").generic_string(), &err));
    ARK_CHECK(err.find("committed") != std::string::npos);
    ARK_CHECK(read_all(mods_dir / "demo.editable" / "user_tweaks.txt") == "keep-my-custom-edits");
    ARK_CHECK(read_all(mods_dir / "demo.editable" / "main.lua") == "EDITABLE_VER = 1\n");
    ARK_CHECK(!has_tx_leftover(mods_dir));
    fail_commit_marker = false;

    // 2. Directory import failure mid-swap MUST roll back backup to original location and restore live mod.
    fail_stage_mod.clear();
    fail_rename_mod = "demo.editable";
    fail_rename_only_on_activate = true;
    ARK_CHECK(!mgr.import_mod((src_dir / "editable_v2").generic_string(), &err));
    ARK_CHECK(read_all(mods_dir / "demo.editable" / "user_tweaks.txt") == "keep-my-custom-edits");
    ARK_CHECK(read_all(mods_dir / "demo.editable" / "main.lua") == "EDITABLE_VER = 1\n");
    ARK_CHECK(!has_tx_leftover(mods_dir));
    ARK_CHECK(lua.execute_script("demo.editable", 1, "assert(EDITABLE_VER == 1)", &err));

    // 3. Multi-mod archive failure during staging on 2nd member MUST keep all existing v1 members intact
    //    AND import_pending_mods() must NOT delete the failed archive from import/.
    fail_rename_mod.clear();
    fail_stage_mod = "demo.pack_b";
    ARK_CHECK(mgr.import_pending_mods(&err) == 0u);
    ARK_CHECK(fs::is_regular_file(pack_v2_zip));
    ARK_CHECK(read_all(mods_dir / "old_group" / "demo.pack_a" / "main.lua") == "PACK_A_VER = 1\n");
    ARK_CHECK(read_all(mods_dir / "demo.pack_b" / "main.lua") == "PACK_B_VER = 1\n");
    ARK_CHECK(!fs::exists(mods_dir / "BundleV2"));
    ARK_CHECK(!has_tx_leftover(mods_dir));

    // 4. Multi-mod archive failure mid-swap on 2nd member (AFTER 1st member swapped from old_group)
    //    MUST atomically roll back 1st member to old_group, restore 2nd member, and prune empty BundleV2/.
    fail_stage_mod.clear();
    fail_rename_mod = "demo.pack_b";
    fail_rename_only_on_activate = true;
    ARK_CHECK(lua.execute_script("demo.pack_a", 1, "unsaved = 42", &err));
    const auto r_fail = mgr.import_mod_archive(pack_v2_zip.generic_string());
    ARK_CHECK(unload_pack_a == 0);
    ARK_CHECK(lua.execute_script("demo.pack_a", 1, "assert(unsaved == 42)", &err));
    ARK_CHECK(r_fail.imported_count == 0u && r_fail.imported_ids.empty() && !r_fail.error.empty());
    ARK_CHECK(read_all(mods_dir / "old_group" / "demo.pack_a" / "main.lua") == "PACK_A_VER = 1\n");
    ARK_CHECK(read_all(mods_dir / "demo.pack_b" / "main.lua") == "PACK_B_VER = 1\n");
    ARK_CHECK(!fs::exists(mods_dir / "BundleV2"));
    ARK_CHECK(!has_tx_leftover(mods_dir));
    ARK_CHECK(lua.execute_script("demo.pack_a", 1, "assert(PACK_A_VER == 1)", &err));
    ARK_CHECK(lua.execute_script("demo.pack_b", 1, "assert(PACK_B_VER == 1)", &err));

    // 5. Retry with no fault succeeds atomically: both members move to mods/BundleV2/, old_group pruned.
    fail_rename_mod.clear();
    const auto r_ok = mgr.import_mod_archive(pack_v2_zip.generic_string());
    ARK_CHECK(unload_pack_a == 1);
    ARK_CHECK(r_ok.error.empty() && r_ok.imported_count == 2u && r_ok.imported_ids.size() == 2u);
    ARK_CHECK(r_ok.target_subdir == "BundleV2");
    ARK_CHECK(read_all(mods_dir / "BundleV2" / "demo.pack_a" / "main.lua") == "PACK_A_VER = 2\n");
    ARK_CHECK(read_all(mods_dir / "BundleV2" / "demo.pack_b" / "main.lua") == "PACK_B_VER = 2\n");
    ARK_CHECK(!fs::exists(mods_dir / "old_group"));
    ARK_CHECK(!fs::exists(mods_dir / "demo.pack_b"));
    ARK_CHECK(!has_tx_leftover(mods_dir));
    ARK_CHECK(lua.execute_script("demo.pack_a", 1, "assert(PACK_A_VER == 2)", &err));
    ARK_CHECK(lua.execute_script("demo.pack_b", 1, "assert(PACK_B_VER == 2)", &err));

    // 6. Simulated abrupt process termination mid-swap: a fresh HotReloadManager MUST recover backup on boot.
    {
        const fs::path crash_tx = mods_dir / ".ark_tx_99999";
        const fs::path bak_dst = crash_tx / "bak_dst" / "demo.editable";
        const fs::path staged = crash_tx / "new" / "demo.editable";
        fs::create_directories(crash_tx / "bak_dst", ec);
        fs::create_directories(staged, ec);
        fs::rename(mods_dir / "demo.editable", bak_dst, ec);
        ARK_CHECK(!ec && !fs::exists(mods_dir / "demo.editable"));
        std::ofstream(staged / "mod.json") << R"({"id":"demo.editable","name":"Editable","version":"3.0.0"})";

        ark::core::json::JsonObject entry;
        entry.emplace_back("mod_id", ark::core::json::JsonVal{"demo.editable"});
        entry.emplace_back("dst_dir", ark::core::json::JsonVal{(mods_dir / "demo.editable").generic_string()});
        entry.emplace_back("backup_dst_dir", ark::core::json::JsonVal{bak_dst.generic_string()});
        entry.emplace_back("prior_dir", ark::core::json::JsonVal{""});
        entry.emplace_back("backup_prior_dir", ark::core::json::JsonVal{""});
        entry.emplace_back("staged_dir", ark::core::json::JsonVal{staged.generic_string()});
        ark::core::json::JsonArray entries;
        entries.emplace_back(ark::core::json::JsonVal{std::move(entry)});
        ark::core::json::JsonObject root;
        root.emplace_back("state", ark::core::json::JsonVal{"swapping"});
        root.emplace_back("created_group_dir", ark::core::json::JsonVal{""});
        root.emplace_back("entries", ark::core::json::JsonVal{std::move(entries)});
        ARK_CHECK(data::save_versioned_document(
            crash_tx / "tx_journal.dat", "mod_install_tx", 1, ark::core::json::JsonVal{std::move(root)}));

        HotReloadConfig rec_cfg;
        rec_cfg.mods_root_dir = mods_dir.generic_string();
        rec_cfg.state_file_path = (tmp / "mods_state.dat").generic_string();
        rec_cfg.vfs = &vfs;
        rec_cfg.crash_guard = &cg;
        rec_cfg.script_engine = &lua;
        HotReloadManager recovered_mgr(std::move(rec_cfg));
        ARK_CHECK(read_all(mods_dir / "demo.editable" / "user_tweaks.txt") == "keep-my-custom-edits");
        ARK_CHECK(read_all(mods_dir / "demo.editable" / "main.lua") == "EDITABLE_VER = 1\n");
        ARK_CHECK(!has_tx_leftover(mods_dir));
    }

    // Files commit first, but an unavailable settings file leaves a retryable journal.
    const auto state_file = tmp / "mods_state.dat";
    const auto held_state_file = tmp / "mods_state.held";
    ARK_CHECK(mgr.set_mod_enabled("demo.editable", false));
    fs::rename(state_file, held_state_file);
    fs::create_directory(state_file);
    ARK_CHECK(!mgr.import_mod((src_dir / "editable_v2").generic_string(), &err));
    ARK_CHECK(err.find("Failed to save mod state") != std::string::npos);
    ARK_CHECK(read_all(mods_dir / "demo.editable" / "main.lua") == "EDITABLE_VER = 2\n");
    ARK_CHECK(has_tx_leftover(mods_dir));
    fs::remove(state_file);
    fs::rename(held_state_file, state_file);
    HotReloadConfig recovered_cfg;
    recovered_cfg.mods_root_dir = mods_dir.generic_string();
    recovered_cfg.state_file_path = state_file.generic_string();
    HotReloadManager recovered(std::move(recovered_cfg));
    ARK_CHECK(!has_tx_leftover(mods_dir));
    const auto recovered_doc = data::load_versioned_document(state_file, "mods_state", 1);
    ARK_CHECK(recovered_doc.ok());
    const auto* enabled = recovered_doc.payload.find("enabled");
    ARK_CHECK(enabled && enabled->find("demo.editable") && enabled->find("demo.editable")->as_bool());

    fs::remove_all(tmp, ec);
}

void test_mod_install_recovery_at_each_rename() {
    using namespace ark::core;
    using namespace ark::runtime;
    namespace fs = std::filesystem;

    const auto temp = fs::temp_directory_path() / "ark_install_recovery_steps";
    std::error_code ec;
    fs::remove_all(temp, ec);

    for (size_t steps = 0; steps <= 11; ++steps) {
        const auto root = temp / std::to_string(steps) / "mods";
        const auto tx = root / ".ark_tx_1";
        const auto group = root / "group";
        const auto existing = root / "same";
        const auto original = root / "old_group" / "move";
        const auto moved = group / "move";
        const auto fresh = group / "fresh";
        const auto stage_same = tx / "new" / "same";
        const auto stage_move = tx / "new" / "move";
        const auto stage_fresh = tx / "new" / "fresh";
        const auto backup_same = tx / "bak_dst" / "same";
        const auto backup_original = tx / "bak_prior" / "move";
        fs::create_directories(group);
        fs::create_directories(backup_same.parent_path());
        fs::create_directories(backup_original.parent_path());
        ARK_CHECK(data::atomic_write_file(existing / "settings.txt", "original in-place contents"));
        ARK_CHECK(data::atomic_write_file(original / "settings.txt", "original grouped contents"));
        for (const auto& stage : {stage_same, stage_move, stage_fresh}) {
            ARK_CHECK(data::atomic_write_file(stage / "settings.txt", "new contents"));
        }

        json::JsonArray entries;
        const auto add_entry = [&](std::string id, const fs::path& dst, const fs::path& orig,
                                   const fs::path& backup_orig, bool destination_existed) {
            json::JsonObject entry;
            entry.emplace_back("mod_id", json::JsonVal{id});
            entry.emplace_back("existed_before", json::JsonVal{destination_existed});
            entry.emplace_back("dst_dir", json::JsonVal{dst.generic_string()});
            entry.emplace_back("orig_dir", json::JsonVal{orig.generic_string()});
            entry.emplace_back("staged_dir", json::JsonVal{(tx / "new" / id).generic_string()});
            entry.emplace_back("backup_dir", json::JsonVal{(tx / "bak_dst" / id).generic_string()});
            entry.emplace_back("backup_orig_dir", json::JsonVal{backup_orig.generic_string()});
            entries.emplace_back(json::JsonVal{std::move(entry)});
        };
        add_entry("same", existing, existing, {}, true);
        add_entry("move", moved, original, backup_original, false);
        add_entry("fresh", fresh, {}, {}, false);
        json::JsonObject journal;
        journal.emplace_back("state", json::JsonVal{"swapping"});
        journal.emplace_back("created_group_dir", json::JsonVal{group.generic_string()});
        journal.emplace_back("entries", json::JsonVal{std::move(entries)});
        ARK_CHECK(data::save_versioned_document(tx / "tx_journal.dat", "mod_install_tx", 2,
                                               json::JsonVal{std::move(journal)}));

        // Every cut through activation and the reverse sequence models a process stopping after a rename.
        const std::vector<std::pair<fs::path, fs::path>> renames{
            {existing, backup_same}, {stage_same, existing}, {original, backup_original},
            {stage_move, moved}, {stage_fresh, fresh}, {fresh, stage_fresh}, {moved, stage_move},
            {backup_original, original}, {existing, stage_same}, {backup_same, existing},
        };
        for (size_t i = 0; i < std::min(steps, renames.size()); ++i) {
            fs::rename(renames[i].first, renames[i].second, ec);
            ARK_CHECK(!ec);
        }
        if (steps > renames.size()) {
            // An existing Mod restored before a second crash is never a new install to discard.
            fs::remove_all(stage_same, ec);
            ARK_CHECK(!ec);
        }

        HotReloadConfig config;
        config.mods_root_dir = root.generic_string();
        for (int pass = 0; pass < 2; ++pass) {
            HotReloadManager manager(config);
            std::string contents;
            ARK_CHECK(data::read_file_bytes(existing / "settings.txt", contents));
            ARK_CHECK(contents == "original in-place contents");
            ARK_CHECK(data::read_file_bytes(original / "settings.txt", contents));
            ARK_CHECK(contents == "original grouped contents");
            ARK_CHECK(!fs::exists(group));
            ARK_CHECK(!fs::exists(tx));
        }
    }

    const auto legacy_root = temp / "legacy" / "mods";
    const auto legacy_tx = legacy_root / ".ark_tx_legacy";
    const auto legacy_dst = legacy_root / "legacy";
    ARK_CHECK(data::atomic_write_file(legacy_dst / "settings.txt", "possibly already restored"));
    json::JsonObject legacy_entry;
    legacy_entry.emplace_back("mod_id", json::JsonVal{"legacy"});
    legacy_entry.emplace_back("dst_dir", json::JsonVal{legacy_dst.generic_string()});
    legacy_entry.emplace_back("staged_dir", json::JsonVal{(legacy_tx / "new" / "legacy").generic_string()});
    legacy_entry.emplace_back("backup_dst_dir", json::JsonVal{(legacy_tx / "bak_dst" / "legacy").generic_string()});
    json::JsonArray legacy_entries;
    legacy_entries.emplace_back(json::JsonVal{std::move(legacy_entry)});
    json::JsonObject legacy_journal;
    legacy_journal.emplace_back("state", json::JsonVal{"swapping"});
    legacy_journal.emplace_back("entries", json::JsonVal{std::move(legacy_entries)});
    ARK_CHECK(data::save_versioned_document(legacy_tx / "tx_journal.dat", "mod_install_tx", 1,
                                           json::JsonVal{std::move(legacy_journal)}));
    HotReloadConfig legacy_config;
    legacy_config.mods_root_dir = legacy_root.generic_string();
    for (int pass = 0; pass < 2; ++pass) {
        HotReloadManager manager(legacy_config);
        std::string contents;
        ARK_CHECK(data::read_file_bytes(legacy_dst / "settings.txt", contents));
        ARK_CHECK(contents == "possibly already restored" && fs::exists(legacy_tx / "tx_journal.dat"));
    }
    fs::remove_all(temp, ec);
}

void test_mod_manager_reports_unwritable_settings() {
    using namespace ark::runtime;
    namespace fs = std::filesystem;

    const auto temp = fs::temp_directory_path() / "ark_mod_manager_unwritable_settings";
    std::error_code ec;
    fs::remove_all(temp, ec);
    const auto mods = temp / "mods";
    const auto state_file = temp / "mods_state.dat";
    const auto held_state = temp / "previous.dat";
    ARK_CHECK(data::atomic_write_file(mods / "demo.toggle" / "mod.json",
        R"({"id":"demo.toggle","name":"Toggle","version":"1.0.0","entry_script":"main.lua"})"));
    ARK_CHECK(data::atomic_write_file(mods / "demo.toggle" / "main.lua", "return true"));
    ARK_CHECK(data::atomic_write_file(mods / "demo.consent" / "mod.json",
        R"({"manifest_version":2,"id":"demo.consent","name":"Consent","version":"1.0.0","entry_script":"main.lua","permissions":["community_server"]})"));
    ARK_CHECK(data::atomic_write_file(mods / "demo.consent" / "main.lua", "return true"));

    TestLuaHost lua(TestLuaBindings{});
    HotReloadConfig config;
    config.mods_root_dir = mods.generic_string();
    config.state_file_path = state_file.generic_string();
    config.script_engine = &lua;
    HotReloadManager manager(config);
    lua.set_manager_bindings(&manager, nullptr);
    ARK_CHECK(manager.load_initial_mods().loaded == 1);
    ARK_CHECK(manager.set_mod_enabled("demo.toggle", true));

    const auto block_writes = [&]() {
        fs::rename(state_file, held_state);
        fs::create_directory(state_file);
    };
    const auto allow_writes = [&]() {
        fs::remove(state_file);
        fs::rename(held_state, state_file);
    };
    const auto find_mod = [&](std::string_view id) {
        auto states = manager.list_mods();
        const auto pos = std::find_if(states.begin(), states.end(), [&](const auto& m) { return m.id == id; });
        ARK_EXPECT(pos != states.end());
        return pos == states.end() ? ModRuntimeState{} : *pos;
    };

    block_writes();
    std::string lua_error;
    ARK_CHECK(lua.execute_script("ark.mod_manager", -1000, R"LUA(
        local ok, err = ark.manager.set_enabled("demo.toggle", false)
        assert(not ok and err:find("Failed to save mod state", 1, true))
        ok, err = ark.manager.grant_permissions("demo.consent")
        assert(not ok and err:find("Failed to save mod state", 1, true))
    )LUA", &lua_error));
    ARK_CHECK(find_mod("demo.toggle").enabled && find_mod("demo.toggle").loaded);
    ARK_CHECK(find_mod("demo.consent").awaiting_consent && !find_mod("demo.consent").loaded);
    ARK_CHECK(manager.granted_mod_permissions("demo.consent") == ARK_CAP_NONE);
    allow_writes();
    ARK_CHECK(manager.set_mod_enabled("demo.toggle", false));
    ARK_CHECK(manager.grant_mod_permissions("demo.consent"));
    ARK_CHECK(find_mod("demo.consent").loaded);

    block_writes();
    ARK_CHECK(lua.execute_script("ark.mod_manager", -1000, R"LUA(
        local ok, err = ark.manager.revoke_permissions("demo.consent")
        assert(not ok and err:find("revocation is not saved", 1, true))
    )LUA", &lua_error));
    ARK_CHECK(manager.granted_mod_permissions("demo.consent") == ARK_CAP_NONE);
    ARK_CHECK(find_mod("demo.consent").awaiting_consent && !find_mod("demo.consent").loaded);
    ARK_CHECK(find_mod("demo.consent").last_error.find("not saved") != std::string::npos);
    allow_writes();

    config.script_engine = nullptr;
    HotReloadManager before_retry(config);
    ARK_CHECK(before_retry.granted_mod_permissions("demo.consent") == ARK_CAP_COMMUNITY_SERVER);
    ARK_CHECK(manager.revoke_mod_permissions("demo.consent"));
    HotReloadManager after_retry(config);
    ARK_CHECK(after_retry.granted_mod_permissions("demo.consent") == ARK_CAP_NONE);
    fs::remove_all(temp, ec);
}

ARK_REGISTER_TEST(mods_sandbox, test_anomaly_hook_service_live_vtable);
ARK_REGISTER_TEST(mods_sandbox, test_lua54_script_host_end_to_end_and_security);
ARK_REGISTER_TEST(mods_sandbox, test_specialscene_timeline_and_vfs_lazy_merge);
ARK_REGISTER_TEST(mods_sandbox, test_mod_storage_and_custom_unlock_rule_guardrails);
ARK_REGISTER_TEST(mods_sandbox, test_lua54_special_challenge_mod_end_to_end);
ARK_REGISTER_TEST(mods_sandbox, test_lua54_notes_aff_and_render_transform_pipeline);
ARK_REGISTER_TEST(mods_sandbox, test_crash_guard_bootloop_safe_mode_and_quarantine);
ARK_REGISTER_TEST(mods_sandbox, test_hot_reload_manager_and_per_mod_rollback);
ARK_REGISTER_TEST(mods_sandbox, test_builtin_lua_mod_manager_end_to_end);
ARK_REGISTER_TEST(mods_sandbox, test_registry_and_hook_arbitration_lua);
ARK_REGISTER_TEST(mods_sandbox, test_multilevel_mods_and_zip_archive_importer);
void test_mod_private_vfs_prefix_and_spritesheet_preregistration() {
    using namespace ark::core;
    using namespace ark::runtime;
    namespace fs = std::filesystem;

    const fs::path root = fs::temp_directory_path() / "ark_test_mod_spritesheets_vfs";
    std::error_code ec;
    fs::remove_all(root, ec);
    const fs::path mods_dir = root / "mods";

    // Two mods with identically named private icon.png + mod.alpha with pre-packed spritesheets.json
    ARK_CHECK(data::atomic_write_file(mods_dir / "mod.alpha" / "mod.json",
        R"({"manifest_version":2,"id":"mod.alpha","name":"Alpha","version":"1.0.0","entry_script":"main.lua","asset_root":"assets"})"));
    ARK_CHECK(data::atomic_write_file(mods_dir / "mod.alpha" / "main.lua", "return true"));
    ARK_CHECK(data::atomic_write_file(mods_dir / "mod.alpha" / "assets" / "sprites" / "icon.png", "ALPHA_ICON"));
    ARK_CHECK(data::atomic_write_file(mods_dir / "mod.alpha" / "assets" / "mod.alpha" / "atlases" / "ui_0.plist", "<plist/>"));
    ARK_CHECK(data::atomic_write_file(mods_dir / "mod.alpha" / "assets" / "mod.alpha" / "atlases" / "ui_0.png", "ATLAS_PNG"));
    ARK_CHECK(data::atomic_write_file(
        mods_dir / "mod.alpha" / "assets" / "mod.alpha" / "atlases" / "spritesheets.json",
        R"JSON({
            "schema_version": 1,
            "mod_id": "mod.alpha",
            "virtual_prefix": "mod.alpha/",
            "atlases": [
                {
                    "sheet": "ui",
                    "page": 0,
                    "plist": "assets/mod.alpha/atlases/ui_0.plist",
                    "texture": "assets/mod.alpha/atlases/ui_0.png",
                    "virtual_plist": "mod.alpha/atlases/ui_0.plist",
                    "virtual_texture": "mod.alpha/atlases/ui_0.png",
                    "width": 128,
                    "height": 64,
                    "frame_count": 1,
                    "frames": {
                        "mod.alpha/sprites/icon.png": {
                            "source": "assets/sprites/icon.png",
                            "frame": [4, 8, 32, 24],
                            "source_size": [32, 24]
                        }
                    }
                }
            ]
        })JSON"));

    ARK_CHECK(data::atomic_write_file(mods_dir / "mod.beta" / "mod.json",
        R"({"manifest_version":2,"id":"mod.beta","name":"Beta","version":"1.0.0","entry_script":"main.lua","asset_root":"assets"})"));
    ARK_CHECK(data::atomic_write_file(mods_dir / "mod.beta" / "main.lua", "return true"));
    ARK_CHECK(data::atomic_write_file(mods_dir / "mod.beta" / "assets" / "sprites" / "icon.png", "BETA_ICON"));

    TempDirectoryStorage storage(root);
    VirtualFileSystem vfs(&storage);
    auto ops_ptr = std::make_unique<MockNodeOps>();
    MockNodeOps* ops = ops_ptr.get();
    CocosBridge bridge(std::move(ops_ptr));

    TestLuaHost lua(TestLuaBindings{});
    HotReloadConfig cfg;
    cfg.mods_root_dir = mods_dir.generic_string();
    cfg.state_file_path = (root / "mods_state.dat").generic_string();
    cfg.vfs = &vfs;
    cfg.script_engine = &lua;
    cfg.on_mod_assets_mounted = [&](std::string_view mod_id, std::string_view asset_root) {
        (void)bridge.register_mod_spritesheets(mod_id, asset_root);
    };
    cfg.on_mod_unload = [&](std::string_view mod_id) {
        (void)bridge.remove_nodes_for_mod(mod_id);
    };

    HotReloadManager mgr(cfg);
    ARK_CHECK(mgr.load_initial_mods().loaded == 2);

    // 1. Private <mod_id>/... VFS paths prevent cross-mod collisions
    const auto alpha_res = vfs.resolve("mod.alpha/sprites/icon.png");
    const auto beta_res = vfs.resolve("mod.beta/sprites/icon.png");
    const auto atlas_res = vfs.resolve("mod.alpha/atlases/ui_0.png");
    ARK_CHECK(alpha_res && alpha_res->owner_mod_id == "mod.alpha");
    ARK_CHECK(beta_res && beta_res->owner_mod_id == "mod.beta");
    ARK_CHECK(alpha_res->host_path != beta_res->host_path);
    ARK_CHECK(atlas_res && atlas_res->owner_mod_id == "mod.alpha");
    std::string alpha_bytes, beta_bytes;
    ARK_CHECK(data::read_file_bytes(alpha_res->host_path, alpha_bytes) && alpha_bytes == "ALPHA_ICON");
    ARK_CHECK(data::read_file_bytes(beta_res->host_path, beta_bytes) && beta_bytes == "BETA_ICON");

    // 2. Spritesheet frames pre-registered on activation & resolved cleanly in create_sprite / set_sprite_texture
    ARK_CHECK(ops->preloaded_plists.size() == 1u && ops->preloaded_plists[0] == "mod.alpha/atlases/ui_0.plist");
    const auto found = bridge.find_sprite_frame("sprites/icon.png", "mod.alpha");
    ARK_CHECK(found && found->frame_name == "mod.alpha/sprites/icon.png");
    ARK_CHECK(found->virtual_texture == "mod.alpha/atlases/ui_0.png");
    ARK_CHECK(found->x == 4.0f && found->y == 8.0f && found->w == 32.0f && found->h == 24.0f);

    MockNode* scene_root = ops->alloc_node("MainMenuScene");
    const ArkNodeHandle root_h = bridge.register_scene_root(scene_root, "MainMenuScene");
    const ArkNodeHandle sp_h = bridge.create_sprite("mod.alpha", root_h, "sprites/icon.png", 5);
    ARK_CHECK(bridge.is_valid(sp_h));
    auto* raw_sp = static_cast<MockNode*>(bridge.raw_node_of(sp_h));
    ARK_CHECK(raw_sp && raw_sp->texture == "mod.alpha/atlases/ui_0.png");
    ARK_CHECK(raw_sp->atlas_frame && raw_sp->atlas_frame->w == 32.0f && raw_sp->atlas_frame->h == 24.0f);

    // 3. Disabling mod unmounts its private prefix and clears pre-registered sprite frames
    ARK_CHECK(mgr.set_mod_enabled("mod.alpha", false));
    ARK_CHECK(!vfs.resolve("mod.alpha/sprites/icon.png").has_value());
    ARK_CHECK(!bridge.find_sprite_frame("mod.alpha/sprites/icon.png").has_value());
    ARK_CHECK(vfs.resolve("mod.beta/sprites/icon.png").has_value());

    fs::remove_all(root, ec);
}

void test_manifest_entry_and_budget_contract() {
    const auto path = std::filesystem::path(__FILE__).parent_path() / "fixtures/manifest_cases.json";
    const auto cases = core::json::parse(files::read_text_file(path));
    ARK_CHECK(cases && cases->is_arr() && !cases->as_arr()->empty());
    for (const auto& item : *cases->as_arr()) {
        const auto* manifest = item.find("manifest");
        const auto* expected = item.find("error_field");
        ARK_CHECK(manifest && expected && expected->is_str());
        std::string error;
        const auto json = core::json::serialize(*manifest);
        const auto mod = runtime::ModScanner::parse_manifest_json(json, "fixture", &error);
        const bool accepted = expected->as_str().empty();
        const bool matches = accepted ? mod.has_value() : !mod && error.find(expected->as_str()) != std::string::npos;
        if (!matches) {
            std::cerr << "Manifest " << json << " expected error field '" << expected->as_str()
                      << "', got '" << error << "'\n";
        }
        ARK_CHECK(matches);
    }
}

void test_dev_sync_validates_paths_and_refreshes_breakpoints() {
    using namespace ark::runtime;
    namespace fs = std::filesystem;
    const auto tmp = files::make_temp_dir("ark_dev_sync");
    const auto mods_dir = tmp / "mods";
    files::write_text_file(mods_dir / "demo.alpha/mod.json",
                           R"({"id":"demo.alpha","version":"1.0.0","entry_script":"main.lua"})");
    files::write_text_file(mods_dir / "demo.alpha/main.lua", "ok = true");
    TestLuaHost lua;
    HotReloadConfig cfg;
    cfg.base_files_dir = tmp.generic_string();
    cfg.mods_root_dir = mods_dir.generic_string();
    cfg.state_file_path = (tmp / "mods_state.dat").generic_string();
    cfg.script_engine = &lua;
    HotReloadManager mgr(std::move(cfg));
    ARK_CHECK(mgr.load_initial_mods().loaded == 1);
    using core::json::JsonObject;
    using core::json::JsonVal;
    const auto delta = [](std::string path, std::string data) {
        return JsonVal{JsonObject{{"path", JsonVal{std::move(path)}}, {"hex", JsonVal{std::move(data)}}}};
    };
    const auto outside = mgr.sync_dev_files("demo.alpha", {delta("../other.lua", "")});
    ARK_CHECK(!outside.ok && !fs::exists(mods_dir / "other.lua"));
    const auto bad_manifest = mgr.sync_dev_files("demo.alpha", {delta("mod.json", "7b7d")});
    ARK_CHECK(!bad_manifest.ok);
    const auto entry_path = mods_dir / "demo.alpha" / "main.lua";
    const auto original_entry = files::read_text_file(entry_path);
    ARK_CHECK(lua.set_debug_breakpoints("demo.alpha/nested/watch.lua", {1}).size() == 1);
    const auto synced = mgr.sync_dev_files("demo.alpha", {
        delta("nested/watch.lua", "72657475726e2031"),
        delta("main.lua", "7265717569726528276e65737465642e776174636827290a"),
    });
    ARK_CHECK(synced.ok && fs::is_regular_file(mods_dir / "demo.alpha" / "nested" / "watch.lua"));
    const auto first_stop = lua.last_debug_stop();
    ARK_CHECK(first_stop && first_stop->source == "demo.alpha/nested/watch.lua" && first_stop->line == 1);
    ARK_CHECK(mgr.sync_dev_files("demo.alpha", {delta("nested/watch.lua", "72657475726e2032")}).ok);
    ARK_CHECK(lua.last_debug_stop() && lua.last_debug_stop()->stop_seq > first_stop->stop_seq);
    files::write_text_file(entry_path, original_entry);
    const auto deleted = mgr.sync_dev_files("demo.alpha", {JsonVal{JsonObject{
        {"path", JsonVal{std::string("nested/watch.lua")}}, {"hex", JsonVal{nullptr}},
    }}});
    ARK_CHECK(deleted.ok && !fs::exists(mods_dir / "demo.alpha" / "nested" / "watch.lua"));

    fs::remove_all(tmp);
}

void test_diagnostics_redaction_and_manager_permissions() {
    using namespace ark::runtime;
    namespace fs = std::filesystem;
    const auto tmp = files::make_temp_dir("ark_diagnostics");
    const auto cache_dir = tmp / "cache";
    files::write_text_file(tmp / "mods/demo.restore/mod.json",
                           R"({"id":"demo.restore","version":"1.0.0","entry_script":"main.lua"})");
    files::write_text_file(tmp / "mods/demo.restore/main.lua", "VALUE = 'aurora'");
    files::write_text_file(tmp / "settings.cfg", "theme=aurora");
    files::write_text_file(tmp / "profiles/custom.json", "aurora");
    files::write_text_file(tmp / "mods_state.dat", "demo.restore=1\n");
    files::write_text_file(tmp / "mod_data/demo.alpha/data", "aurora");
    files::write_text_file(tmp / "mods/demo.alpha/mod.json",
                           R"({"id":"demo.alpha","version":"1.0.0","entry_script":"main.lua"})");
    files::write_text_file(tmp / "mods/demo.alpha/main.lua", "ok = true");
    files::write_text_file(tmp / "system" / "ark.mod_manager" / "mod.json",
                           R"({"manifest_version":2,"id":"ark.mod_manager","name":"Mgr","version":"1.2.0","loader_api":"^1.0.0","priority":-1000,"entry_script":"main.lua"})");
    files::write_text_file(tmp / "system" / "ark.mod_manager" / "main.lua", "MGR_ALIVE = true\n");
    files::write_text_file(cache_dir / "arkloader_boot.log", "boot log line 1\nboot log line 2\n");
    CrashGuard cg(cache_dir.string());
    TestLuaHost lua;
    HotReloadConfig cfg;
    cfg.base_files_dir = tmp.generic_string();
    cfg.mods_root_dir = (tmp / "mods").generic_string();
    cfg.state_file_path = (tmp / "mods_state.dat").generic_string();
    cfg.system_mods_root_dir = (tmp / "system").string();
    cfg.profiles_dir = (tmp / "profiles").string();
    cfg.script_engine = &lua;
    cfg.crash_guard = &cg;
    HotReloadManager mgr(std::move(cfg));
    lua.set_manager_bindings(&mgr, &cg);
    ARK_CHECK(mgr.load_initial_mods().discovered == 3);
    const auto log_res = mgr.export_boot_and_crash_logs();
    ARK_CHECK(log_res.ok);
    ARK_CHECK(fs::is_regular_file(log_res.archive_path));
    ARK_CHECK(log_res.file_count == 6);
    const auto report = ark::runtime::SecureZipExtractor::read_matching_entries(log_res.archive_path, "", ".json");
    ARK_CHECK(report.size() == 6);
    for (const auto& [name, body] : report) {
        ARK_CHECK(body.find("demo.alpha") == std::string::npos);
        ARK_CHECK(body.find("aurora") == std::string::npos);
        ARK_CHECK(body.find("boot log line") == std::string::npos);
    }

    std::string err;
    ARK_CHECK(lua.execute_script("demo.alpha", 0, R"LUA(
        local b = ark.manager.export_backup()
        assert(b.ok == false)
        local l = ark.manager.export_logs()
        assert(l.ok == false)
        local d_ok = ark.manager.disable_recent_mod()
        assert(d_ok == false)
        local s_ok = ark.manager.schedule_safe_mode("nope")
        assert(s_ok == false)
    )LUA", &err));
    ARK_CHECK(lua.execute_script("ark.mod_manager", -1000, R"LUA(
        local b = ark.manager.export_backup()
        assert(b.ok == true and type(b.archive_path) == "string" and b.file_count >= 5)
    )LUA", &err));
    fs::remove_all(tmp);
}

void test_lifecycle_interleaving_restore_install_delete_and_callbacks() {
    using namespace ark::core;
    using namespace ark::runtime;
    namespace fs = std::filesystem;

    const fs::path tmp = files::make_temp_dir("ark_lifecycle_interleave");
    const fs::path live = tmp / "live";
    const fs::path src_backup = tmp / "backup_src";
    const fs::path src_v2 = tmp / "src_v2";
    const fs::path src_extra = tmp / "src_extra";

    auto seed_mod = [](const fs::path& dir, const std::string& id, const std::string& ver, const std::string& body) {
        files::write_text_file(dir / "mod.json",
                               R"({"id":")" + id + R"(","version":")" + ver + R"(","entry_script":"main.lua"})");
        files::write_text_file(dir / "main.lua", body);
    };

    seed_mod(live / "mods/demo.app", "demo.app", "1.0.0", "APP_VER = 1\n");
    files::write_text_file(live / "mods_state.dat", "demo.app=1\n");
    seed_mod(src_backup / "mods/demo.app", "demo.app", "1.0.0", "APP_VER = 99\n");
    files::write_text_file(src_backup / "mods_state.dat", "demo.app=1\n");
    seed_mod(src_v2, "demo.app", "2.0.0", "APP_VER = 2\n");
    seed_mod(src_extra, "demo.extra", "1.0.0", "EXTRA = true\n");

    HotReloadConfig exp_cfg;
    exp_cfg.base_files_dir = src_backup.generic_string();
    exp_cfg.mods_root_dir = (src_backup / "mods").generic_string();
    exp_cfg.state_file_path = (src_backup / "mods_state.dat").generic_string();
    const auto backup_zip = HotReloadManager(std::move(exp_cfg)).export_full_backup();
    ARK_CHECK(backup_zip.ok);

    VirtualFileSystem vfs;
    TestLuaHost lua;
    HotReloadManager* mgr_ptr = nullptr;
    std::atomic<int> unloads{0};
    std::atomic<bool> fail_rename{false};
    std::function<void(std::string_view)> on_unload_hook;
    std::function<void()> on_restore_hook;
    std::atomic<bool> journal_cb_read_ok{false};

    HotReloadConfig cfg;
    cfg.base_files_dir = live.generic_string();
    cfg.mods_root_dir = (live / "mods").generic_string();
    cfg.state_file_path = (live / "mods_state.dat").generic_string();
    cfg.vfs = &vfs;
    cfg.script_engine = &lua;
    cfg.on_mod_unload = [&](std::string_view id) {
        if (id == "demo.app") unloads.fetch_add(1, std::memory_order_relaxed);
        if (on_unload_hook) on_unload_hook(id);
    };
    cfg.on_backup_restored = [&]() {
        if (on_restore_hook) on_restore_hook();
    };
    cfg.rename_mod_dir = [&](std::string_view, const std::string& from, const std::string& to, std::string& err) {
        if (fail_rename.load(std::memory_order_acquire)) {
            err = "Injected rename fault";
            return false;
        }
        std::error_code ec;
        fs::rename(core::path_from_utf8(from), core::path_from_utf8(to), ec);
        if (ec) {
            err = ec.message();
            return false;
        }
        return true;
    };
    cfg.allow_install_journal_write = [&](std::string_view state) {
        if (state == "restore_committed" && mgr_ptr) {
            // Must NOT hold mutex_ across journal/commit callback.
            journal_cb_read_ok.store(!mgr_ptr->list_mods().empty(), std::memory_order_release);
        }
        return true;
    };

    HotReloadManager mgr(std::move(cfg));
    mgr_ptr = &mgr;
    lua.set_manager_bindings(&mgr, nullptr);
    ARK_CHECK(mgr.load_initial_mods().loaded == 1u);
    std::string err;
    ARK_CHECK(lua.execute_script("demo.app", 0, "APP_MEM = 'live_v1'", &err));

    // 1. Failed install must NOT unload running VM; live memory stays intact.
    fail_rename.store(true, std::memory_order_release);
    ARK_CHECK(!mgr.import_mod(src_v2.generic_string(), &err));
    ARK_CHECK(unloads.load() == 0);
    ARK_CHECK(lua.execute_script("demo.app", 0, "assert(APP_VER == 1 and APP_MEM == 'live_v1')", &err));
    fail_rename.store(false, std::memory_order_release);

    // 2. Concurrent ops during install's post-commit reload window must see explicit busy error
    //    and callbacks must execute without holding mutex_.
    {
        std::promise<void> in_reload;
        std::promise<void> release_reload;
        auto in_reload_fut = in_reload.get_future();
        auto release_fut = release_reload.get_future().share();
        bool triggered = false;
        on_unload_hook = [&](std::string_view id) {
            if (id != "demo.app" || triggered) return;
            triggered = true;
            // Read-only query inside callback must not deadlock.
            ARK_CHECK(!mgr.list_mods().empty());
            in_reload.set_value();
            release_fut.wait();
        };

        std::string inst_err;
        std::thread worker([&]() {
            ARK_CHECK(mgr.import_mod(src_v2.generic_string(), &inst_err));
        });
        in_reload_fut.wait();

        std::string busy;
        ARK_CHECK(!mgr.delete_mod("demo.app", &busy) && busy.find("installation") != std::string::npos);
        ARK_CHECK(!mgr.import_mod(src_extra.generic_string(), &busy) && busy.find("installation") != std::string::npos);
        ARK_CHECK(!mgr.set_mod_enabled("demo.app", false, &busy) && busy.find("installation") != std::string::npos);
        const bool busy_reported = lua.execute_script("ark.mod_manager", 0, R"LUA(
            assert(ark.manager.reload_all().busy == true)
            assert(ark.manager.exit_safe_mode().busy == true)
        )LUA", &err);
        const auto rel = mgr.reload_mod("demo.app");
        ARK_CHECK(!rel.ok && rel.error.find("installation") != std::string::npos);
        const auto rst = mgr.restore_full_backup(backup_zip.archive_path);
        ARK_CHECK(!rst.ok && rst.error.find("installation") != std::string::npos);
        const auto exp = mgr.export_full_backup();
        ARK_CHECK(!exp.ok && exp.error.find("installation") != std::string::npos);
        ARK_CHECK(!mgr.list_mods().empty());

        release_reload.set_value();
        worker.join();
        ARK_CHECK(busy_reported);
        on_unload_hook = nullptr;
        ARK_CHECK(unloads.load() == 1);
        ARK_CHECK(lua.execute_script("demo.app", 0, "assert(APP_VER == 2)", &err));
    }

    // 3. Concurrent ops during restore_full_backup() post-commit window must return deterministic
    //    busy errors while read-only queries succeed without holding locks in callbacks.
    {
        std::promise<void> in_restore;
        std::promise<void> release_restore;
        auto in_restore_fut = in_restore.get_future();
        auto release_fut = release_restore.get_future().share();
        on_restore_hook = [&]() {
            ARK_CHECK(!mgr.list_mods().empty());
            in_restore.set_value();
            release_fut.wait();
        };

        RestoreBackupResult restore_res;
        std::thread worker([&]() { restore_res = mgr.restore_full_backup(backup_zip.archive_path); });
        in_restore_fut.wait();

        std::string busy;
        ARK_CHECK(!mgr.import_mod(src_extra.generic_string(), &busy) && busy.find("restore") != std::string::npos);
        ARK_CHECK(!mgr.delete_mod("demo.app", &busy) && busy.find("restore") != std::string::npos);
        ARK_CHECK(!mgr.set_mod_enabled("demo.app", false, &busy) && busy.find("restore") != std::string::npos);
        const auto rel = mgr.reload_mod("demo.app");
        ARK_CHECK(!rel.ok && rel.error.find("restore") != std::string::npos);
        const auto dup_rst = mgr.restore_full_backup(backup_zip.archive_path);
        ARK_CHECK(!dup_rst.ok && dup_rst.error.find("restore") != std::string::npos);
        const auto exp = mgr.export_full_backup();
        ARK_CHECK(!exp.ok && exp.error.find("restore") != std::string::npos);
        ARK_CHECK(!mgr.list_mods().empty());

        release_restore.set_value();
        worker.join();
        on_restore_hook = nullptr;

        ARK_CHECK(restore_res.ok && journal_cb_read_ok.load(std::memory_order_acquire));
        ARK_CHECK(unloads.load() == 2); // +1 for restore reload, exactly once
        ARK_CHECK(lua.execute_script("demo.app", 0, "assert(APP_VER == 99)", &err));
    }

    // 4. Re-entrant mutating calls during delete_mod()'s post-commit reload fail cleanly without deadlock.
    {
        bool reentrant_checked = false;
        on_unload_hook = [&](std::string_view id) {
            if (id != "demo.app" || reentrant_checked) return;
            reentrant_checked = true;
            std::string busy;
            ARK_CHECK(!mgr.delete_mod("demo.app", &busy) && busy.find("deletion") != std::string::npos);
            ARK_CHECK(!mgr.import_mod(src_extra.generic_string(), &busy) && busy.find("deletion") != std::string::npos);
            ARK_CHECK(!mgr.reload_mod("demo.app").ok);
            ARK_CHECK(!mgr.list_mods().empty());
        };
        ARK_CHECK(mgr.delete_mod("demo.app", &err));
        on_unload_hook = nullptr;
        ARK_CHECK(reentrant_checked && unloads.load() == 3);
        ARK_CHECK(mgr.list_mods().empty());
    }

    std::error_code ec;
    fs::remove_all(tmp, ec);
}

ARK_REGISTER_TEST(mods_sandbox, test_dev_sync_validates_paths_and_refreshes_breakpoints);
ARK_REGISTER_TEST(mods_sandbox, test_diagnostics_redaction_and_manager_permissions);
ARK_REGISTER_TEST(mods_sandbox, test_manifest_entry_and_budget_contract);
ARK_REGISTER_TEST(mods_sandbox, test_atomic_mod_updates_and_archive_rollback);
ARK_REGISTER_TEST(mods_sandbox, test_mod_install_recovery_at_each_rename);
ARK_REGISTER_TEST(mods_sandbox, test_mod_manager_reports_unwritable_settings);
ARK_REGISTER_TEST(mods_sandbox, test_mod_private_vfs_prefix_and_spritesheet_preregistration);
ARK_REGISTER_TEST(mods_sandbox, test_lifecycle_interleaving_restore_install_delete_and_callbacks);

} // namespace ark::tests
