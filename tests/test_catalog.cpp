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
#include "ark/core/rtti_resolver.hpp"
#include "ark/core/vfs.hpp"
#include "chart_service/aff_document.hpp"
#include "chart_service/catalog_service.hpp"
#include "chart_service/custom_chart_service.hpp"
#include "cocos312/game_string.hpp"
#include "game/targets.hpp"
#include "gameplay_service/gameplay_context.hpp"
#include "history_service/history_service.hpp"
#include "hook_service/hook_arbitration_service.hpp"
#include "registry_service/registry_service.hpp"
#include "sandbox_service/online_sync_isolator.hpp"
#include "script_host/lua_script_host.hpp"
#include "support/test_lua_host.hpp"
#include "song_select_service/song_select_service.hpp"
#include "storage_service/mod_storage_service.hpp"
#include "ui_service/cocos_bridge.hpp"

namespace ark::tests {

// -----------------------------------------------------------------------------
// Test 8: CustomChartService multi-mod JSON merge, VFS mounting & Sandbox Guard
// -----------------------------------------------------------------------------
void test_custom_chart_service_merge_and_sandbox() {
    using namespace ark::core;
    using namespace ark::runtime;
    namespace fs = std::filesystem;

    const fs::path tmp_cache = fs::temp_directory_path() / "ark_test_chart_cache";
    std::error_code ec;
    fs::remove_all(tmp_cache, ec);

    VirtualFileSystem vfs(nullptr);
    CustomChartService charts(vfs, tmp_cache.generic_string());

    // Invalid song_id / malformed JSON must be rejected
    std::string err;
    ARK_CHECK(!charts.register_chart(
        {"mod_a", "../evil", "pack_a", R"({"id":"x"})", "", "/charts/x", 10}, &err));
    ARK_CHECK(!charts.register_chart(
        {"mod_a", "custom_song_1", "pack_a", R"({"id":"x")", "", "/charts/x", 10}, &err));

    // Register two custom charts from two different mods sharing/adding packs
    ARK_CHECK(charts.register_chart({
        "mod_a",
        "custom_alpha",
        "ark_pack_1",
        R"({"id":"custom_alpha","title_localized":{"en":"Alpha Custom"}})",
        R"({"id":"ark_pack_1","name_localized":{"en":"Ark Custom Pack"}})",
        "/sdcard/mods/mod_a/charts/custom_alpha",
        10,
    }));
    ARK_CHECK(charts.register_chart({
        "mod_b",
        "custom_beta",
        "ark_pack_1",
        R"({"id":"custom_beta","title_localized":{"en":"Beta Custom"}})",
        R"({"id":"ark_pack_1","name_localized":{"en":"Ark Custom Pack"}})",
        "/sdcard/mods/mod_b/charts/custom_beta",
        20,
    }));
    ARK_CHECK(charts.chart_count() == 2);

    const std::string base_songs = R"({"songs":[{"id":"sayonarahatsukoi","idx":0}]})";
    const std::string base_packs = R"({"packs":[{"id":"base","section":"free"}]})";

    // MUST be blocked in STANDARD sandbox mode
    auto blocked = charts.materialize_and_mount(ARK_SANDBOX_STANDARD, base_songs, base_packs);
    ARK_CHECK(!blocked.ok);

    // Succeeds in OFFLINE sandbox mode, deduplicates packs, preserves base entries verbatim
    auto merged = charts.materialize_and_mount(ARK_SANDBOX_OFFLINE, base_songs, base_packs);
    ARK_CHECK(merged.ok);
    ARK_CHECK(merged.merged_songs == 2);
    ARK_CHECK(merged.merged_packs == 1);

    // Verify materialized songlist contents
    std::ifstream ifs(merged.merged_songlist_path);
    std::string content((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
    ARK_CHECK(content.find("\"sayonarahatsukoi\"") != std::string::npos);
    ARK_CHECK(content.find("\"custom_alpha\"") != std::string::npos);
    ARK_CHECK(content.find("\"custom_beta\"") != std::string::npos);

    // Verify VFS routes songs/songlist, songs/packlist, and custom song .aff / .ogg!
    auto r_sl = vfs.resolve("songs/songlist");
    auto r_pl = vfs.resolve("songs/packlist");
    auto r_aff = vfs.resolve("songs/custom_alpha/2.aff");
    auto r_ogg = vfs.resolve("songs/custom_beta/base.ogg");
    ARK_CHECK(r_sl && r_sl->host_path == merged.merged_songlist_path);
    ARK_CHECK(r_pl && r_pl->host_path == merged.merged_packlist_path);
    ARK_CHECK(r_aff && r_aff->host_path == "/sdcard/mods/mod_a/charts/custom_alpha/2.aff");
    ARK_CHECK(r_ogg && r_ogg->host_path == "/sdcard/mods/mod_b/charts/custom_beta/base.ogg");

    fs::remove_all(tmp_cache, ec);
}

// -----------------------------------------------------------------------------
// Test 36 (M1.3): Structured AffDocument parser & round-trip serializer
// -----------------------------------------------------------------------------
void test_aff_document_parse_and_roundtrip_serialize() {
    using namespace ark::runtime;

    const std::string sample_aff =
        "AudioOffset:-32\n"
        "TimingPointDensityFactor:1.50\n"
        "CustomModMeta:tilted_lanes_v1\n"
        "-\n"
        "timing(0,180.00,4.00);\n"
        "(1000,1);\n"
        "(1500,5);\n"
        "hold(2000,3000,4);\n"
        "arc(3200,4000,0.00,1.00,si,1.00,0.50,0,none,false);\n"
        "arc(4200,5000,0.25,0.75,s,1.00,1.00,0,none,true)[arctap(4400),arctap(4800)];\n"
        "camera(5000,10.00,-5.00,0.00,0.00,15.00,0.00,qi,500);\n"
        "scenecontrol(5200,trackhide);\n"
        "flick(5500,0.50,1.00,up);\n"
        "timinggroup(noinput,anglex300){\n"
        "  timing(0,180.00,4.00);\n"
        "  (6000,2);\n"
        "};\n";

    std::vector<std::string> warnings;
    const AffDocument doc = AffDocument::parse(sample_aff, &warnings);
    ARK_CHECK(warnings.empty());
    ARK_CHECK(doc.audio_offset == -32);
    ARK_CHECK(doc.has_density_factor && doc.timing_point_density_factor > 1.49f);
    ARK_CHECK(doc.extra_headers.size() == 1 && doc.extra_headers[0].first == "CustomModMeta");
    ARK_CHECK(doc.timing_groups.size() == 2 && doc.timing_groups[1].attributes == "noinput,anglex300");

    const AffStats st = doc.compute_stats();
    ARK_CHECK(st.timing_count == 2);
    ARK_CHECK(st.tap_count == 3);
    ARK_CHECK(st.hold_count == 1);
    ARK_CHECK(st.arc_count == 1);
    ARK_CHECK(st.skyline_count == 1);
    ARK_CHECK(st.arctap_count == 2);
    ARK_CHECK(st.camera_count == 1);
    ARK_CHECK(st.scenecontrol_count == 1);
    ARK_CHECK(st.custom_count == 1);
    ARK_CHECK(st.max_time_ms == 6000);

    // Round-trip serialize -> re-parse and verify structural equivalence!
    const std::string serialized = doc.serialize();
    const AffDocument doc2 = AffDocument::parse(serialized);
    const AffStats st2 = doc2.compute_stats();
    ARK_CHECK(doc2.audio_offset == doc.audio_offset);
    ARK_CHECK(doc2.timing_groups.size() == doc.timing_groups.size());
    ARK_CHECK(doc2.events.size() == doc.events.size());
    ARK_CHECK(st2.tap_count == st.tap_count && st2.arctap_count == st.arctap_count && st2.custom_count == st.custom_count);
}

// -----------------------------------------------------------------------------
// Test 37 (M1.3): CatalogService, custom unlocks guardrails & Lua SDK
// -----------------------------------------------------------------------------
void test_catalog_service_unlocks_and_lua_sdk() {
    using namespace ark::core;
    using namespace ark::runtime;
    namespace fs = std::filesystem;

    const fs::path tmp_dir = fs::temp_directory_path() / "ark_test_m1_3_catalog";
    std::error_code ec;
    fs::remove_all(tmp_dir, ec);

    VirtualFileSystem vfs(nullptr);
    CustomChartService custom_charts(vfs, (tmp_dir / "cache").generic_string());
    ModStorageService storage((tmp_dir / "mod_data").generic_string());
    CatalogService catalog(&custom_charts, &storage);

    const std::string packlist_json = R"({
        "packs": [
            { "id": "base", "name_localized": { "en": "Arcaea" }, "section": "free" },
            { "id": "vs", "name_localized": { "en": "Vicious Labyrinth" }, "section": "mainstory" }
        ]
    })";
    const std::string songlist_json = R"({
        "songs": [
            {
                "id": "sayonarahatsukoi",
                "title_localized": { "en": "Sayonara Hatsukoi", "ja": "\u3055\u3088\u306a\u3089\u521d\u604b" },
                "artist": "REDSHiFT",
                "bpm": "178",
                "bpm_base": 178,
                "set": "base",
                "side": 0,
                "bg": "base_light",
                "audioPreview": 12000,
                "audioPreviewEnd": 32000,
                "difficulties": [
                    { "ratingClass": 0, "rating": 1 },
                    { "ratingClass": 2, "rating": 7, "chartDesigner": "Nitro" }
                ]
            },
            {
                "id": "grievouslady",
                "title_localized": { "en": "Grievous Lady" },
                "artist": "Team Grimoire vs Laur",
                "bpm": "210",
                "bpm_base": 210,
                "set": "vs",
                "side": 1,
                "bg": "vs_conflict",
                "difficulties": [
                    { "ratingClass": 2, "rating": 11, "jacketOverride": true, "audioOverride": true }
                ]
            }
        ]
    })";
    const std::string sample_aff = "AudioOffset:0\n-\ntiming(0,178.00,4.00);\n(1000,2);\n";

    catalog.set_asset_reader([&](std::string_view vpath) -> std::optional<std::string> {
        if (vpath == "songs/packlist") return packlist_json;
        if (vpath == "songs/songlist") return songlist_json;
        if (vpath == "songs/sayonarahatsukoi/2.aff") return sample_aff;
        return std::nullopt;
    });

    // Register a custom sandbox song + pack
    CustomChartEntry custom;
    custom.owner_mod_id = "demo.pack";
    custom.song_id = "custom_aurora";
    custom.pack_id = "custom_pack_1";
    custom.pack_json_object = R"({"id":"custom_pack_1","name_localized":{"en":"Mod Showcase"}})";
    custom.song_json_object = R"({"id":"custom_aurora","title_localized":{"en":"Aurora"},"artist":"Modder","bpm":"160","bpm_base":160,"set":"custom_pack_1","side":0,"difficulties":[{"ratingClass":2,"rating":10,"ratingPlus":true}]})";
    custom.chart_host_dir = (tmp_dir / "charts/custom_aurora").generic_string();
    ARK_CHECK(custom_charts.register_chart(custom));

    ConsoleLogger logger;
    ark::tests::TestLuaBindings sb;
    sb.charts = &custom_charts;
    sb.catalog = &catalog;
    sb.storage = &storage;
    sb.logger = &logger;
    sb.sandbox_mode = ARK_SANDBOX_OFFLINE;
    ark::tests::TestLuaHost lua(std::move(sb));

    std::string err;
    ARK_CHECK(lua.execute_script("demo.catalog_mod", 50, R"(
        assert(ark.catalog.reload())
        local packs = ark.catalog.list_packs()
        assert(#packs == 3)
        local p_vs = ark.catalog.get_pack("vs")
        assert(p_vs ~= nil and #p_vs.song_ids == 1 and p_vs.song_ids[1] == "grievouslady")

        local all_songs = ark.catalog.list_songs()
        assert(#all_songs == 3)
        local hard = ark.catalog.list_songs({ min_rating = 10 })
        assert(#hard == 2)
        local searched = ark.catalog.list_songs({ query = "grimoire" })
        assert(#searched == 1 and searched[1].id == "grievouslady")
        local custom_only = ark.catalog.list_songs({ custom_only = true })
        assert(#custom_only == 1 and custom_only[1].id == "custom_aurora")

        -- Asset paths honor jacketOverride / audioOverride!
        assert(ark.catalog.get_chart_path("grievouslady", 2) == "songs/grievouslady/2.aff")
        assert(ark.catalog.get_jacket_path("grievouslady", 2) == "songs/grievouslady/2.jpg")
        assert(ark.catalog.get_jacket_path("sayonarahatsukoi", 2) == "songs/sayonarahatsukoi/base.jpg")
        assert(ark.catalog.get_audio_path("grievouslady", 2) == "songs/grievouslady/2.ogg")

        -- Read & parse AFF + modify & serialize round-trip!
        local raw = ark.catalog.read_aff("sayonarahatsukoi", 2)
        assert(raw ~= nil)
        local doc = ark.aff.parse(raw)
        assert(doc.stats.taps == 1 and doc.stats.timings == 1)
        doc.events[#doc.events + 1] = { type = "tap", timing_group = 0, time_ms = 2000, lane = 4 }
        local rebuilt = ark.aff.serialize(doc)
        local doc2 = ark.aff.parse(rebuilt)
        assert(doc2.stats.taps == 2 and doc2.stats.max_time_ms == 2000)

        -- Custom unlocks guardrail: official song MUST be refused!
        local ok_off, err_off = ark.unlocks.register_rule({
            id = "bad_official",
            song_id = "grievouslady",
            condition_type = "manual"
        })
        assert(ok_off == false and err_off ~= nil)

        -- Custom sandbox song rule works & unlocks automatically on min_score!
        assert(ark.unlocks.register_rule({
            id = "unlock_aurora",
            song_id = "custom_aurora",
            title = "Aurora Trial",
            hint = "Score 9500000 on Sayonara Hatsukoi",
            condition_type = "min_score",
            target_song_id = "sayonarahatsukoi",
            min_score = 9500000
        }))
        local unlocked1, hint1 = ark.unlocks.evaluate("custom_aurora")
        assert(unlocked1 == false and hint1 == "Score 9500000 on Sayonara Hatsukoi")
        assert(ark.unlocks.record_progress("sayonarahatsukoi", 9200000, true) == false)
        assert(ark.unlocks.record_progress("sayonarahatsukoi", 9650000, true) == true)
        local unlocked2 = ark.unlocks.evaluate("custom_aurora")
        assert(unlocked2 == true)
        local rules = ark.unlocks.list_rules()
        assert(#rules == 1 and rules[1].unlocked == true)
    )", &err));

    fs::remove_all(tmp_dir, ec);
}

// -----------------------------------------------------------------------------
// Test 38 (M1.4): SongSelectService Takeover, Programmatic Launch & Lua SDK
// -----------------------------------------------------------------------------
struct MockNativeSong {
    ark::bindings::GameStdString id{};
};

int g_m14_diff_calls = 0;
int g_m14_last_diff = -1;
int g_m14_select_calls = 0;
void* g_m14_last_selected_song = nullptr;
int g_m14_launch_calls = 0;
void* g_m14_last_launched_song = nullptr;
int g_m14_last_launched_mode = -1;

void mock_ss_on_diff_changed(void*, int32_t d) {
    ++g_m14_diff_calls;
    g_m14_last_diff = d;
}

void mock_ss_select_song(void*, void* song_ptr, int32_t diff, bool) {
    ++g_m14_select_calls;
    g_m14_last_selected_song = song_ptr;
    g_m14_last_diff = diff;
}

bool g_m14_last_confirm_play = false;
void mock_ss_song_selected(void*, void* song_ptr, int32_t diff, int32_t game_mode, void*, bool confirm_play, bool) {
    ++g_m14_launch_calls;
    g_m14_last_launched_song = song_ptr;
    g_m14_last_diff = diff;
    g_m14_last_launched_mode = game_mode;
    g_m14_last_confirm_play = confirm_play;
}

void test_song_select_service_takeover_and_play_launch_lua() {
    using namespace ark::bindings;
    using namespace ark::core;
    using namespace ark::runtime;
    namespace fs = std::filesystem;

    const fs::path tmp_dir = fs::temp_directory_path() / "ark_test_m14_song_select";
    std::error_code ec;
    fs::remove_all(tmp_dir, ec);
    fs::create_directories(tmp_dir, ec);

    auto ops = std::make_unique<MockNodeOps>();
    MockNodeOps* ops_raw = ops.get();
    MockNode* ss_scene = ops_raw->alloc_node("SongSelectScene");
    MockNode* pack_layer = ops_raw->alloc_node("PackListLayer");
    MockNode* song_layer = ops_raw->alloc_node("SongListLayer");
    MockNode* sel_layer  = ops_raw->alloc_node("SelectedSongLayer");
    ops_raw->add_child(ss_scene, pack_layer, 1);
    ops_raw->add_child(ss_scene, song_layer, 2);
    ops_raw->add_child(ss_scene, sel_layer, 3);

    CocosBridge bridge(std::move(ops));
    ArkNodeHandle ss_root = bridge.register_scene_root(ss_scene, "SongSelectScene");

    VirtualFileSystem vfs(nullptr);
    ModStorageService storage((tmp_dir / "storage").generic_string());
    CustomChartService custom_charts(vfs, (tmp_dir / "cache").generic_string());
    CatalogService catalog(&custom_charts, &storage);
    catalog.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
    catalog.set_asset_reader([](std::string_view p) -> std::optional<std::string> {
        if (p == "songs/packlist") return R"({"packs":[{"id":"base","name_localized":{"en":"Arcaea"}}]})";
        if (p == "songs/songlist") return R"({"songs":[{"id":"sayonarahatsukoi","title_localized":{"en":"Sayonara Hatsukoi"},"artist":"REDSHiFT","bpm":"178","bpm_base":178,"set":"base","side":0,"difficulties":[{"ratingClass":2,"rating":7}]}]})";
        return std::nullopt;
    });
    CustomChartEntry custom;
    custom.owner_mod_id = "demo.wall";
    custom.song_id = "custom_boss";
    custom.pack_id = "base";
    custom.song_json_object = R"({"id":"custom_boss","title_localized":{"en":"Boss"},"artist":"Mod","bpm":"200","bpm_base":200,"set":"base","side":1,"difficulties":[{"ratingClass":2,"rating":11}]})";
    custom.chart_host_dir = (tmp_dir / "custom_boss").generic_string();
    ARK_CHECK(custom_charts.register_chart(custom));
    ARK_CHECK(catalog.reload());

    DummyBinaryImage img;
    RttiResolver resolver(img);
    WritableVTableHookBackend hooks;
    ark::core::NativeHookRegistry hook_reg(&img, &hooks);
    SongSelectService ss_svc(img, resolver, hook_reg, &bridge, &catalog, nullptr);
    {
        SongSelectService other(img, resolver, hook_reg, &bridge, &catalog, nullptr);
        SongSelectFilter filter;
        filter.query = "isolated";
        other.set_filter(filter);
        ARK_CHECK(other.get_filter().query == "isolated");
        ARK_CHECK(ss_svc.get_filter().query.empty());
    }

    void* ss_vt[SongSelectSeams::kSongSelectExpectedSlots]{};
    ss_vt[SongSelectSeams::kSongSelectOnDiffChangedSlot] = reinterpret_cast<void*>(&mock_ss_on_diff_changed);
    ss_vt[SongSelectSeams::kSongSelectSongSelectedSlot]  = reinterpret_cast<void*>(&mock_ss_song_selected);
    ss_vt[SongSelectSeams::kSongSelectSelectSongSlot]    = reinterpret_cast<void*>(&mock_ss_select_song);
    ARK_CHECK(ss_svc.install_on_vtable(ss_vt, SongSelectSeams::kSongSelectExpectedSlots));

    MockNativeSong native_sayonara{make_test_game_string("sayonarahatsukoi")};
    MockNativeSong native_boss{make_test_game_string("custom_boss")};
    ss_svc.set_song_lookup_override([&](std::string_view sid) -> void* {
        if (sid == "sayonarahatsukoi") return &native_sayonara;
        if (sid == "custom_boss") return &native_boss;
        return nullptr;
    });

    ss_svc.attach_scene(ss_scene, ss_root);
    ARK_CHECK(ss_svc.is_scene_active());

    g_m14_diff_calls = 0;
    g_m14_select_calls = 0;
    g_m14_launch_calls = 0;
    g_m14_last_selected_song = nullptr;
    g_m14_last_launched_song = nullptr;

    ConsoleLogger logger;
    ark::tests::TestLuaBindings sb;
    sb.ui = &bridge;
    sb.catalog = &catalog;
    sb.song_select = &ss_svc;
    sb.storage = &storage;
    sb.logger = &logger;
    sb.sandbox_mode = ARK_SANDBOX_OFFLINE;
    ark::tests::TestLuaHost lua(std::move(sb));

    std::string err;
    ARK_CHECK(lua.execute_script("demo.movie_wall", 40, R"(
        assert(ark.song_select.is_active() == true)
        assert(ark.song_select.get_layer("pack_list") ~= 0)
        assert(ark.song_select.get_layer("song_list") ~= 0)
        assert(ark.song_select.get_layer("selected_song") ~= 0)

        -- 1. Takeover: hide native PackList / SongList / SelectedSong layers cleanly
        assert(ark.song_select.set_native_ui_visible(false) == true)
        assert(ark.song_select.is_native_ui_visible() == false)

        -- 2. Observe selection changes + programmatic select & difficulty switch
        SEL_EVENTS = 0
        LAST_SEL_ID = ""
        LAST_SEL_DIFF = -1
        ark.song_select.on_selection_changed(function(sel)
            SEL_EVENTS = SEL_EVENTS + 1
            LAST_SEL_ID = sel.song_id
            LAST_SEL_DIFF = sel.difficulty
        end)
        assert(ark.song_select.select_song("sayonarahatsukoi", 2, true) == true)
        assert(SEL_EVENTS == 1 and LAST_SEL_ID == "sayonarahatsukoi" and LAST_SEL_DIFF == 2)
        assert(ark.song_select.set_difficulty(3) == true)
        assert(SEL_EVENTS == 2 and LAST_SEL_DIFF == 3)
        local cur = ark.song_select.get_selection()
        assert(cur.song_id == "sayonarahatsukoi" and cur.pack_id == "base" and cur.difficulty == 3 and cur.native_ui_hidden == true)
        local song = ark.catalog.get_song(cur.song_id)
        assert(song ~= nil and song.id == cur.song_id and song.artist ~= nil)
        assert(ark.catalog.get_jacket_path(cur.song_id, cur.difficulty) == "songs/sayonarahatsukoi/base.jpg")

        -- 3. Custom unlock gate blocks locked custom song launch!
        assert(ark.unlocks.register_rule({
            id = "lock_boss",
            song_id = "custom_boss",
            title = "Boss Gate",
            hint = "Clear Sayonara Hatsukoi first",
            condition_type = "clear_song",
            target_song_id = "sayonarahatsukoi"
        }))
        local ok_locked, err_locked = ark.play.launch("custom_boss", 2, 0)
        assert(ok_locked == false and err_locked == "Clear Sayonara Hatsukoi first")

        -- 4. on_before_launch can block a specific launch, then allow it
        BLOCK_ONCE = true
        ark.play.on_before_launch(function(req)
            if BLOCK_ONCE and req.song_id == "sayonarahatsukoi" then
                BLOCK_ONCE = false
                return false
            end
            return true
        end)
        local ok_blk = ark.play.launch("sayonarahatsukoi", 2, 0)
        assert(ok_blk == false)

        -- 5. Allowed programmatic launch succeeds & records last session!
        local ok_go = ark.play.launch("sayonarahatsukoi", 2, 0)
        assert(ok_go == true)
        local sess = ark.play.get_last_session()
        assert(sess.song_id == "sayonarahatsukoi" and sess.difficulty == 2 and sess.programmatic == true)

        -- 6. Subscribe to play result
        RESULT_SCORE = 0
        ark.play.on_result(function(r)
            RESULT_SCORE = r.score
        end)
    )", &err));

    ARK_CHECK(!pack_layer->visible && !song_layer->visible && !sel_layer->visible);
    ARK_CHECK(g_m14_select_calls == 1 && g_m14_last_selected_song == &native_sayonara);
    ARK_CHECK(g_m14_diff_calls == 1);
    ARK_CHECK(g_m14_launch_calls == 1 && g_m14_last_launched_song == &native_sayonara &&
              g_m14_last_launched_mode == 0 && g_m14_last_confirm_play);

    // 7. Report play result -> fires Lua on_result AND auto-unlocks custom_boss!
    PlayResultInfo res{};
    res.song_id = "sayonarahatsukoi";
    res.difficulty = 2;
    res.score = 9920000;
    res.hp = 100.0f;
    res.cleared = true;
    ss_svc.notify_play_result(res);

    ARK_CHECK(lua.execute_script("demo.movie_wall", 40, R"(
        assert(RESULT_SCORE == 9920000)
    )", &err));

    ARK_CHECK(lua.execute_script("demo.movie_wall_verify", 40, R"(
        assert(RESULT_SCORE == nil) -- isolated per-mod _ENV
        assert(ark.unlocks.evaluate("custom_boss") == true)
        local ok_boss = ark.play.launch("custom_boss", 2, 0)
        assert(ok_boss == true)
        assert(ark.song_select.set_native_ui_visible(true) == true)
    )", &err));
    ARK_CHECK(g_m14_launch_calls == 2 && g_m14_last_launched_song == &native_boss);
    ARK_CHECK(pack_layer->visible && song_layer->visible && sel_layer->visible);

    ss_svc.detach_scene(ss_scene);
    ARK_CHECK(!ss_svc.is_scene_active());
    ss_svc.uninstall();
    fs::remove_all(tmp_dir, ec);
}

void test_offline_history_pack_song_view_model_and_independent_results() {
    using namespace ark::core;
    using namespace ark::bindings;
    using namespace ark::runtime;
    using G = GameplaySeams;

    const auto tmp_dir = std::filesystem::temp_directory_path() / "ark_m25_test";
    std::filesystem::remove_all(tmp_dir);
    std::filesystem::create_directories(tmp_dir);
    const std::string hist_file = (tmp_dir / "offline_history.dat").string();

    // 1. Isolated HistoryService grade/lamp math + atomic persistence roundtrip
    {
        HistoryService hist(hist_file);
        hist.set_display_name("ArcTester");
        hist.set_selected_partner(42);
        CompletedRunRecord r1;
        r1.song_id = "sayonarahatsukoi";
        r1.pack_id = "base";
        r1.difficulty = 2;
        r1.score = 9920500;
        r1.max_pure = 400;
        r1.pure = 100;
        r1.far = 0;
        r1.lost = 0;
        r1.max_combo = 500;
        r1.hp = 100.0f;
        const auto saved1 = hist.record_run(r1, 0);
        ARK_CHECK(saved1.grade == "EX+");
        ARK_CHECK(saved1.clear_lamp == ClearLamp::PureMemory);
        ARK_CHECK(saved1.is_new_best);
        ARK_CHECK(saved1.is_new_lamp);

        CompletedRunRecord r2;
        r2.song_id = "fairytale";
        r2.pack_id = "base";
        r2.difficulty = 2;
        r2.score = 9350000;
        r2.max_pure = 300;
        r2.pure = 120;
        r2.far = 15;
        r2.lost = 0;
        r2.max_combo = 435;
        r2.hp = 88.0f;
        const auto saved2 = hist.record_run(r2, 0);
        ARK_CHECK(saved2.grade == "A");
        ARK_CHECK(saved2.clear_lamp == ClearLamp::FullRecall);
    }

    HistoryService hist(hist_file);
    const auto prof = hist.profile();
    ARK_CHECK(prof.display_name == "ArcTester");
    ARK_CHECK(prof.selected_partner_id == 42);
    ARK_CHECK(prof.total_plays == 2);
    ARK_CHECK(prof.total_clears == 2);
    ARK_CHECK(prof.total_full_recalls == 2);
    ARK_CHECK(prof.total_pure_memories == 1);
    ARK_CHECK(prof.unique_charts_played == 2);
    auto b1 = hist.get_best("sayonarahatsukoi", 2);
    ARK_CHECK(b1.has_value() && b1->best_score == 9920500 && b1->best_lamp == ClearLamp::PureMemory);

    // 2. Setup Catalog + SongSelect + GameplayContext + Registry + HookArbitration + Lua
    VirtualFileSystem vfs;
    CustomChartService custom_charts(vfs, (tmp_dir / "cache").string());
    ModStorageService storage((tmp_dir / "mod_data").string());
    CatalogService catalog(&custom_charts, &storage);
    catalog.set_asset_reader([](std::string_view p) -> std::optional<std::string> {
        if (p == "songs/packlist") {
            return R"({
                "packs": [
                    {"id": "base", "name_localized": {"en": "Arcaea"}},
                    {"id": "custom_pack", "name_localized": {"en": "Community Pack"}}
                ]
            })";
        }
        if (p == "songs/songlist") {
            return R"({
                "songs": [
                    {"id": "sayonarahatsukoi", "title_localized": {"en": "Sayonara Hatsukoi"}, "artist": "REDSHiFT", "bpm": "178", "bpm_base": 178, "set": "base", "side": 0, "date": 1489017600, "difficulties": [{"ratingClass": 0, "rating": 1}, {"ratingClass": 2, "rating": 7}]},
                    {"id": "fairytale", "title_localized": {"en": "Fairytale"}, "artist": "chitose", "bpm": "134", "bpm_base": 134, "set": "base", "side": 0, "date": 1489017601, "difficulties": [{"ratingClass": 2, "rating": 7}]},
                    {"id": "grievouslady", "title_localized": {"en": "Grievous Lady"}, "artist": "Team Grimoire vs Laur", "bpm": "210", "bpm_base": 210, "set": "custom_pack", "side": 1, "date": 1522195200, "difficulties": [{"ratingClass": 2, "rating": 11}]}
                ]
            })";
        }
        return std::nullopt;
    });
    ARK_CHECK(catalog.reload());

    auto mock_ops = std::make_unique<MockNodeOps>();
    auto* ops_raw = mock_ops.get();
    CocosBridge bridge(std::move(mock_ops));
    OnlineSyncIsolator isolator;
    GameplayContext gctx(&bridge, &isolator);
    gctx.set_sandbox_mode(ARK_SANDBOX_STANDARD);

    // Mock SongSelectScene with PackListLayer, SongListLayer, SelectedSongLayer + verified CSB labels
    MockNode* ss_node = ops_raw->alloc_node("SongSelectScene");
    MockNode* pack_layer = ops_raw->alloc_node("PackListLayer");
    MockNode* song_layer = ops_raw->alloc_node("SongListLayer");
    MockNode* sel_layer  = ops_raw->alloc_node("SelectedSongLayer");
    MockNode* title_lbl  = ops_raw->alloc_node("titleLabel-fullnolocalize");
    MockNode* artist_lbl = ops_raw->alloc_node("artistLabel-fullnolocalize");
    MockNode* jacket_spr = ops_raw->alloc_node("jacketImage");
    ops_raw->add_child(sel_layer, title_lbl, 0);
    ops_raw->add_child(sel_layer, artist_lbl, 0);
    ops_raw->add_child(sel_layer, jacket_spr, 0);
    sel_layer->named_children["titleLabel-fullnolocalize"] = title_lbl;
    sel_layer->named_children["artistLabel-fullnolocalize"] = artist_lbl;
    sel_layer->named_children["jacketImage"] = jacket_spr;
    ops_raw->add_child(ss_node, pack_layer, 0);
    ops_raw->add_child(ss_node, song_layer, 0);
    ops_raw->add_child(ss_node, sel_layer, 0);
    ss_node->named_children["PackListLayer"] = pack_layer;
    ss_node->named_children["SongListLayer"] = song_layer;
    ss_node->named_children["SelectedSongLayer"] = sel_layer;
    const ArkNodeHandle ss_root = bridge.register_scene_root(ss_node, "SongSelectScene");

    DummyBinaryImage fake_img;
    RttiResolver resolver(fake_img);
    WritableVTableHookBackend hook_backend;
    ark::core::NativeHookRegistry hook_reg(&fake_img, &hook_backend);
    RegistryService registry;
    HookArbitrationService hook_arb(&registry);
    std::vector<void*> ss_vtable(SongSelectSeams::kSongSelectExpectedSlots, nullptr);
    SongSelectService ss_svc(fake_img, resolver, hook_reg, &bridge, &catalog, nullptr);
    ss_svc.bind_hook_arbitration(&hook_arb);
    ss_svc.bind_history(&hist);
    ss_svc.bind_gameplay(&gctx);

    ARK_CHECK(registry.has("service", "ark:history"));
    ARK_CHECK(registry.has("service", "ark:profile"));
    ARK_CHECK(registry.has("service", "ark:results"));
    ARK_CHECK(hook_arb.describe_point("ark:pack_select.presentation").has_value());
    ARK_CHECK(hook_arb.describe_point("ark:play.intro_cutscene").has_value());
    ARK_CHECK(hook_arb.describe_point("ark:results.before_show").has_value());

    // Install SongSelectService on mock vtable (193 slots)
    static int g_m25_launched = 0;
    g_m25_launched = 0;
    ss_vtable[SongSelectSeams::kSongSelectOnDiffChangedSlot] = reinterpret_cast<void*>(
        static_cast<void(*)(void*, int32_t)>([](void*, int32_t) {}));
    ss_vtable[SongSelectSeams::kSongSelectSelectSongSlot] = reinterpret_cast<void*>(
        static_cast<void(*)(void*, void*, int32_t, bool)>([](void*, void*, int32_t, bool) {}));
    ss_vtable[SongSelectSeams::kSongSelectSongSelectedSlot] = reinterpret_cast<void*>(
        static_cast<void(*)(void*, void*, int32_t, int32_t, void*, bool, bool)>(
            [](void*, void*, int32_t, int32_t, void*, bool, bool) {
                ++g_m25_launched;
            }));
    ARK_CHECK(ss_svc.install_on_vtable(ss_vtable.data(), ss_vtable.size()));
    ss_svc.attach_scene(ss_node, ss_root);

    std::unordered_map<std::string, GameStdString> song_objs;
    for (const char* sid : {"sayonarahatsukoi", "fairytale", "grievouslady"}) {
        GameStdString gs{};
        const size_t n = std::strlen(sid);
        gs.s.size_shifted = static_cast<uint8_t>(n << 1);
        std::memcpy(gs.s.chars, sid, n + 1);
        song_objs[sid] = gs;
    }
    ss_svc.set_song_lookup_override([&](std::string_view id) -> void* {
        auto it = song_objs.find(std::string(id));
        return (it != song_objs.end()) ? static_cast<void*>(&it->second) : nullptr;
    });

    int retry_fallback_calls = 0;
    ss_svc.set_retry_launcher([&](std::string_view, int32_t, int32_t, std::string*) -> bool {
        ++retry_fallback_calls;
        return true;
    });

    ark::tests::TestLuaBindings sb;
    sb.ui = &bridge;
    sb.catalog = &catalog;
    sb.song_select = &ss_svc;
    sb.gameplay = &gctx;
    sb.history = &hist;
    sb.registry = &registry;
    sb.hooks = &hook_arb;
    sb.sandbox_mode = ARK_SANDBOX_STANDARD;
    ark::tests::TestLuaHost lua(std::move(sb));
    lua.dispatch_scene_enter("SongSelectScene", ss_root);

    // 3. Test PackSelect/SongSelect view model, sorting, filtering & display overrides in Lua
    std::string err;
    const bool ui_ok = lua.execute_script("mod_m25_ui", 20, R"LUA(
        assert(ark.song_select.is_pack_list_visible() == true)
        local function check_pack_counts()
            local packs = ark.song_select.get_visible_packs()
            assert(#packs == 2)
            for _, pack in ipairs(packs) do
                local rows = ark.song_select.get_visible_songs(pack.id, 2)
                assert(pack.visible_song_count == #rows)
                assert(pack.cleared_song_count == (pack.id == "base" and #rows or 0))
            end
        end
        check_pack_counts()
        assert(ark.song_select.select_pack("base") == true)
        assert(ark.song_select.get_selection().pack_id == "base")
        assert(ark.song_select.get_partner() == 42)
        assert(ark.profile.get().display_name == "ArcTester")

        -- View model enriched with offline best scores & lamps
        ark.song_select.set_sort("score", false)
        local songs = ark.song_select.get_visible_songs("base", 2)
        assert(#songs == 2)
        assert(songs[1].id == "sayonarahatsukoi" and songs[1].best_score == 9920500 and songs[1].best_lamp == "pure_memory")
        assert(songs[2].id == "fairytale" and songs[2].best_score == 9350000 and songs[2].best_lamp == "full_recall")

        -- Filter by cleared_only vs uncleared_only
        ark.song_select.set_filter({ uncleared_only = true })
        local un = ark.song_select.get_visible_songs("*", 2)
        assert(#un == 1 and un[1].id == "grievouslady")
        check_pack_counts()
        ark.song_select.clear_filter()

        -- Display overrides
        ark.song_select.set_display_override("fairytale", { title = "Fairytale (Remastered)", jacket = "custom/ft.jpg" })
        local all_s = ark.song_select.get_visible_songs("base", 2)
        local found_ov = false
        for _, s in ipairs(all_s) do
            if s.id == "fairytale" and s.display_title == "Fairytale (Remastered)" and s.display_jacket == "custom/ft.jpg" then
                found_ov = true
            end
        end
        assert(found_ov)

        ark.song_select.select_song("sayonarahatsukoi", 2, false)

        -- Exclusive pack_select.presentation claim auto-restores PackListLayer on release!
        local cl = ark.hooks.claim_replace("ark:pack_select.presentation", function() return true end, { reason = "movie_wall" })
        assert(cl.ok == true)
        ark.song_select.set_pack_list_visible(false)
        assert(ark.song_select.is_pack_list_visible() == false)
        assert(ark.hooks.release(cl.handle) == true)
        assert(ark.song_select.is_pack_list_visible() == true)

        -- In STANDARD mode, offline launch overrides (aff_override) MUST be rejected
        local lok, lerr = ark.play.launch("sayonarahatsukoi", 2, { aff_override = "AudioOffset:0\\n-\\ntiming(0,180.00,4.00);\\n" })
        assert(not lok and tostring(lerr):find("ARK_SANDBOX_OFFLINE") ~= nil)
    )LUA", &err);
    ARK_CHECK(ui_ok);
    ARK_CHECK(ss_svc.set_presentation_text("title", "Custom Card Title"));
    ARK_CHECK(ss_svc.set_presentation_text("artist", "Custom Card Artist"));
    ARK_CHECK(ss_svc.set_presentation_jacket("custom/jacket.jpg"));
    ARK_CHECK(title_lbl->text == "Custom Card Title");
    ARK_CHECK(artist_lbl->text == "Custom Card Artist");
    ARK_CHECK(jacket_spr->texture == "custom/jacket.jpg");
    ARK_CHECK(pack_layer->visible == true);

    // 4. Switch to ARK_SANDBOX_OFFLINE -> launch with full PlayLaunchOptions + intro cutscene interception!
    gctx.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
    lua.set_sandbox_mode(ARK_SANDBOX_OFFLINE);

    ARK_CHECK(lua.execute_script("mod_m25_play", 25, R"LUA(
        _G.cutscene_seen = nil
        _G.results_hook_seen = nil
        ark.play.on_intro_cutscene(function(ctx)
            _G.cutscene_seen = ctx.layer .. ":" .. ctx.song_id
            return false -- skip/hide cutscene!
        end)
        ark.hooks.modify("ark:results.before_show", function(ctx)
            _G.results_hook_seen = ctx.run.song_id .. ":" .. ctx.run.grade .. ":" .. ctx.run.clear_lamp
            ctx.return_route = "CustomWall"
            return ctx
        end, 10)

        local ok, lerr = ark.play.launch("grievouslady", 2, {
            game_mode = 0,
            partner_id = 7,
            scroll_speed = 5.5,
            aff_override = "AudioOffset:0\\n-\\ntiming(0,210.00,4.00);\\n(1000,1);\\n",
            side = 1,
            title = "Grievous Offline"
        })
        assert(ok, tostring(lerr))
        local sess = ark.play.get_last_session()
        assert(sess.song_id == "grievouslady" and sess.partner_id == 7 and sess.has_aff_override == true)
        assert(math.abs(sess.scroll_speed - 5.5) < 0.01)
    )LUA", &err));
    ARK_CHECK(g_m25_launched == 1);
    ARK_CHECK(gctx.has_pending_sandbox());
    ARK_CHECK(hist.selected_partner() == 7);

    // HiddenSongIntroLayer cutscene intercepted & hidden!
    MockNode* intro_node = ops_raw->alloc_node("HiddenSongIntroLayer");
    const ArkNodeHandle intro_root = bridge.register_scene_root(intro_node, "HiddenSongIntroLayer");
    ARK_CHECK(ss_svc.notify_intro_cutscene("HiddenSongIntroLayer", intro_root) == true);
    ARK_CHECK(intro_node->visible == false);

    // 5. Simulate GameScene enter -> exit -> NormalGameResultScene enter (independent ark.Results!)
    ss_svc.detach_scene(ss_node);
    lua.dispatch_scene_exit("SongSelectScene", ss_root);

    alignas(16) std::array<uint8_t, G::kGameSceneSizeBytes> gs_buf{};
    const ArkNodeHandle gs_root = bridge.register_scene_root(gs_buf.data(), "GameScene");
    gctx.attach_game_scene(gs_buf.data(), "grievouslady", 2);
    lua.dispatch_scene_enter("GameScene", gs_root);

    // GameScene finishes & EXITS completely BEFORE Results is queried!
    PlayResultInfo res{};
    res.song_id = "grievouslady";
    res.difficulty = 2;
    res.score = 9845000;
    res.hp = 92.5f;
    res.combo = 1234;
    res.max_pure = 1100;
    res.pure = 120;
    res.far = 14;
    res.lost = 0;
    res.cleared = true;
    res.track_lost = false;
    ss_svc.notify_play_result(res, 0);

    lua.dispatch_scene_exit("GameScene", gs_root);
    gctx.detach_game_scene(gs_buf.data());
    bridge.cleanup_scene(gs_buf.data(), false);

    MockNode* res_node = ops_raw->alloc_node("NormalGameResultScene");
    const ArkNodeHandle res_root = bridge.register_scene_root(res_node, "NormalGameResultScene");
    ss_svc.attach_results_scene(res_node, res_root);
    lua.dispatch_scene_enter("NormalGameResultScene", res_root);

    ARK_CHECK(lua.execute_script("mod_m25_play", 25, R"LUA(
        assert(_G.cutscene_seen == "HiddenSongIntroLayer:grievouslady")
        assert(_G.results_hook_seen == "grievouslady:EX:full_recall")
    )LUA", &err));

    lua.set_mod_experimental_apis("mod_m25_results", true);
    ARK_CHECK(lua.execute_script("mod_m25_results", 30, R"LUA(
        assert(_G.cutscene_seen == nil) -- isolated per-mod _ENV

        -- GameScene is GONE, yet ark.results is fully alive & addressable!
        assert(ark.game.get_scene() == nil)
        assert(ark.results.is_active() == true)
        local lr = assert(ark.results.get_last_run())
        assert(lr.song_id == "grievouslady")
        assert(lr.score == 9845000)
        assert(lr.grade == "EX")
        assert(lr.clear_lamp == "full_recall")
        assert(lr.is_new_best == true)
        assert(lr.not_saved == true)
        assert(ark.results.get_return_route() == "CustomWall")

        local cur = ark.scenes.current()
        assert(cur ~= nil and cur.valid == true and cur.name == "Results")
        local h = ark.scenes.of(cur.root)
        assert(h ~= nil and h.valid == true and h.name == "Results")

        -- Retry directly from Results works even when SongSelectScene is inactive!
        local rok, rerr = ark.results.retry()
        assert(rok == true, tostring(rerr))

        -- Offline history persisted & queryable
        local best = ark.history.get_best("grievouslady", 2)
        assert(best ~= nil and best.best_score == 9845000 and best.best_lamp == "full_recall")
    )LUA", &err));
    ARK_CHECK(retry_fallback_calls == 1);

    // Unload mod_m25_ui -> display overrides automatically cleaned up
    ss_svc.unregister_mod("mod_m25_ui");
    ARK_CHECK(!ss_svc.get_display_override("fairytale").has_value());

    // 6. Real clean-baseline libcocos2dcpp.so RTTI checks for all M2.5 classes
    const std::string so_path = ark::tests::find_baseline_so_path();
    if (!so_path.empty()) {
        OfflineElf64Image elf;
        ARK_CHECK(elf.load(so_path));
        RttiResolver real_rtti(elf);
        ARK_CHECK(real_rtti.build_index() > 0);
        ARK_CHECK(real_rtti.find_class(CoreTargetNames::kSelectedSongLayer) != nullptr);
        ARK_CHECK(real_rtti.find_class(CoreTargetNames::kSongSelectionCell) != nullptr);
        ARK_CHECK(real_rtti.find_class(CoreTargetNames::kPackSelectionCell) != nullptr);
        ARK_CHECK(real_rtti.find_class(CoreTargetNames::kNormalGameResultScene) != nullptr);
        ARK_CHECK(real_rtti.find_class(CoreTargetNames::kCourseGameResultScene) != nullptr);
        ARK_CHECK(real_rtti.find_class(CoreTargetNames::kWorldGameResultScene) != nullptr);
        ARK_CHECK(real_rtti.find_class(CoreTargetNames::kHiddenSongIntroLayer) != nullptr);
        ARK_CHECK(real_rtti.find_class(CoreTargetNames::kFinaleSongIntroLayer) != nullptr);
        ARK_CHECK(real_rtti.find_class(CoreTargetNames::kPartnerSelectDialog) != nullptr);
    } else {
        ARK_NOTE_SKIPPED_BASELINE_SO("test_catalog:m2_5_rtti");
    }

    lua.dispatch_scene_exit("NormalGameResultScene", res_root);
    ss_svc.detach_results_scene(res_node);
    bridge.cleanup_scene(res_node, false);
    bridge.cleanup_scene(intro_node, false);
    bridge.cleanup_scene(ss_node, false);
    std::filesystem::remove_all(tmp_dir);
}


ARK_REGISTER_TEST(audio_catalog, test_custom_chart_service_merge_and_sandbox);
ARK_REGISTER_TEST(audio_catalog, test_aff_document_parse_and_roundtrip_serialize);
ARK_REGISTER_TEST(audio_catalog, test_catalog_service_unlocks_and_lua_sdk);
ARK_REGISTER_TEST(audio_catalog, test_song_select_service_takeover_and_play_launch_lua);
ARK_REGISTER_TEST(audio_catalog, test_offline_history_pack_song_view_model_and_independent_results);

} // namespace ark::tests
