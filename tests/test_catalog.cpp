#include "support/test_assert.hpp"
#include "support/test_elf.hpp"
#include "support/test_files.hpp"
#include "support/test_host_fixtures.hpp"
#include "support/test_nodes.hpp"
#include "support/test_game_scene_fixtures.hpp"

#include <algorithm>
#include <array>
#include <atomic>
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
#include "chart_service/live_catalog_service.hpp"
#include "cocos312/game_string.hpp"
#include "game/catalog_tree_adapter.hpp"
#include "game/targets.hpp"
#include "game/views/game_system_views.hpp"
#include "host/main_thread_dispatcher.hpp"
#include "gameplay_service/gameplay_context.hpp"
#include "gameplay_service/gameplay_events.hpp"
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
        local custom_record = ark.json.decode(ark.catalog.read_record_json("song", "custom_aurora"))
        assert(custom_record.id == "custom_aurora" and custom_record.difficulties[1].ratingPlus)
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

        local ext = ark.aff.parse([[AudioOffset:-10
Tag:first
DeleteMe:x
Tag:last
-
timing(0,100,4);
arc(1,2,0,1,s,0,1,2,none,designant);
arc(3,4,0,1,s,0,1,0,none,true);
custom(5,x);
]])
        assert(#ext.warnings == 0 and ext.events[2].source_line == 7)
        assert(ext.events[1].source_line == 6 and ext.events[4].source_line == 9)
        assert(ext.events[2].arctype == "designant" and ext.events[2].color == 2)
        assert(ext.headers.Tag == "last")
        ext.headers.Tag, ext.headers.DeleteMe, ext.headers.Added = "changed", nil, "yes"
        ext.events[3].is_skyline = false
        local text = ark.aff.serialize(ext)
        assert(text:find("Tag:first\nTag:changed\nAdded:yes\n", 1, true))
        assert(not text:find("DeleteMe", 1, true))
        local copy = ark.aff.parse(text)
        assert(copy.events[2].arctype == "designant" and copy.events[3].arctype == "false")
        copy.events[2].arctype = "hold_15"
        copy.events[3].arctype = "true"
        local changed = ark.aff.parse(ark.aff.serialize(copy))
        assert(changed.events[2].arctype == "hold_15" and changed.events[3].is_skyline)
        local broken = ark.aff.parse("-\ntiminggroup(noinput){\narc(1,2);\nx(")
        assert(#broken.warnings == 3 and broken.warnings[1]:find("Line 3", 1, true))
        assert(#ark.aff.parse("AudioOffset:0").warnings == 1)
        assert(#ark.aff.parse("-\n" .. ("bad\n"):rep(200)).warnings == 129)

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
        assert(rules[1].min_score == 9500000 and rules[1].owner_mod_id == "demo.catalog_mod")
        assert(ark.unlocks.register_rule({
            id = "by_diff", song_id = "custom_aurora", rating_class = 3,
            target_song_id = "grievouslady", target_rating_class = 2, condition_type = "play_count"
        }))
        assert(not ark.unlocks.register_rule({id="invalid", song_id="custom_aurora", rating_class=5}))
        assert(ark.unlocks.evaluate("custom_aurora"))
        assert(ark.unlocks.evaluate("custom_aurora", 2))
        assert(not ark.unlocks.evaluate("custom_aurora", 3))
        assert(not ark.unlocks.record_progress("grievouslady", 0, true, 1))
    )", &err));
    ARK_CHECK(lua.execute_script("demo.other", 50, R"(
        assert(not ark.unlocks.set_unlocked("by_diff", true))
        assert(not ark.unlocks.remove_rule("by_diff"))
        assert(not ark.unlocks.record_progress("grievouslady", 0, true, 2))
        assert(not ark.unlocks.evaluate("custom_aurora", 3))
    )", &err));
    ARK_CHECK(lua.execute_script("demo.catalog_mod", 50, R"(
        assert(ark.unlocks.record_progress("grievouslady", 0, true, 2))
        assert(ark.unlocks.evaluate("custom_aurora", 3))
        assert(ark.unlocks.remove_rule("by_diff"))
        assert(not ark.unlocks.remove_rule("by_diff"))
    )", &err));
    ARK_CHECK(lua.execute_script("demo.other", 50, R"(
        assert(ark.unlocks.register_rule({id="by_diff", song_id="custom_aurora"}))
        assert(not ark.unlocks.evaluate("custom_aurora"))
        assert(ark.unlocks.remove_rule("by_diff"))
        assert(ark.unlocks.evaluate("custom_aurora"))
    )", &err));
    ARK_CHECK(lua.execute_script("demo.catalog_mod", 50, R"(
        assert(ark.unlocks.register_rule({id="by_diff", song_id="custom_aurora", rating_class=3}))
        assert(ark.unlocks.evaluate("custom_aurora", 3))
        assert(ark.unlocks.remove_rule("by_diff"))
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
            id = "lock_boss", rating_class = 2, target_rating_class = 2,
            song_id = "custom_boss",
            title = "Boss Gate",
            hint = "Clear Sayonara Hatsukoi first",
            condition_type = "clear_song",
            target_song_id = "sayonarahatsukoi"
        }))
        assert(ark.unlocks.evaluate("custom_boss", 1))
        assert(not ark.unlocks.evaluate("custom_boss", 2))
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
        local ok_go = ark.play.launch("sayonarahatsukoi", 2, { game_mode = 4294967297 })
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
        assert(ark.unlocks.evaluate("custom_boss", 2) == true)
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

namespace {

void seed_sample_history(const std::string& hist_file) {
    using namespace ark::runtime;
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
    r1.max_combo = 500;
    r1.hp = 100.0f;
    const auto saved1 = hist.record_run(r1, 0);
    ARK_CHECK(saved1.grade == "EX+" && saved1.clear_lamp == ClearLamp::PureMemory &&
              saved1.is_new_best && saved1.is_new_lamp);

    CompletedRunRecord r2;
    r2.song_id = "fairytale";
    r2.pack_id = "base";
    r2.difficulty = 2;
    r2.score = 9350000;
    r2.max_pure = 300;
    r2.pure = 120;
    r2.far = 15;
    r2.max_combo = 435;
    r2.hp = 88.0f;
    const auto saved2 = hist.record_run(r2, 0);
    ARK_CHECK(saved2.grade == "A" && saved2.clear_lamp == ClearLamp::FullRecall);
}

struct SongSelectResultsFixture {
    files::ScopedTempDir tmp;
    runtime::HistoryService hist;
    core::VirtualFileSystem vfs;
    runtime::CustomChartService custom_charts;
    runtime::ModStorageService storage;
    runtime::CatalogService catalog;
    MockNodeOps* ops_raw = nullptr;
    runtime::CocosBridge bridge;
    runtime::OnlineSyncIsolator isolator;
    runtime::GameplayContext gctx;
    DummyBinaryImage fake_img;
    core::RttiResolver resolver;
    WritableVTableHookBackend hook_backend;
    core::NativeHookRegistry hook_reg;
    runtime::RegistryService registry;
    runtime::HookArbitrationService hook_arb;
    std::vector<void*> ss_vtable;
    runtime::SongSelectService ss_svc;
    std::unordered_map<std::string, bindings::GameStdString> song_objs;
    MockNode* ss_node = nullptr;
    MockNode* pack_layer = nullptr;
    MockNode* title_lbl = nullptr;
    MockNode* artist_lbl = nullptr;
    MockNode* jacket_spr = nullptr;
    runtime::ArkNodeHandle ss_root = runtime::kInvalidNodeHandle;
    int retry_fallback_calls = 0;
    std::unique_ptr<TestLuaHost> lua;
    static inline int g_launched = 0;

    static std::string make_seeded_history_path(const std::filesystem::path& p) {
        seed_sample_history(p.string());
        return p.string();
    }

    explicit SongSelectResultsFixture(const char* prefix)
        : tmp(prefix),
          hist(make_seeded_history_path(tmp / "offline_history.dat")),
          custom_charts(vfs, (tmp / "cache").string()),
          storage((tmp / "mod_data").string()),
          catalog(&custom_charts, &storage),
          bridge([&] {
              auto m = std::make_unique<MockNodeOps>();
              ops_raw = m.get();
              return m;
          }()),
          gctx(&bridge, &isolator),
          resolver(fake_img),
          hook_reg(&fake_img, &hook_backend),
          hook_arb(&registry),
          ss_vtable(bindings::SongSelectSeams::kSongSelectExpectedSlots, nullptr),
          ss_svc(fake_img, resolver, hook_reg, &bridge, &catalog, nullptr) {
        using namespace ark::bindings;
        using namespace ark::runtime;
        catalog.set_asset_reader([](std::string_view p) -> std::optional<std::string> {
            if (p == "songs/packlist") {
                return R"({"packs":[{"id":"base","name_localized":{"en":"Arcaea"}},{"id":"custom_pack","name_localized":{"en":"Community Pack"}}]})";
            }
            if (p == "songs/songlist") {
                return R"({"songs":[
                    {"id":"sayonarahatsukoi","title_localized":{"en":"Sayonara Hatsukoi"},"artist":"REDSHiFT","bpm":"178","bpm_base":178,"set":"base","side":0,"date":1489017600,"difficulties":[{"ratingClass":0,"rating":1},{"ratingClass":2,"rating":7}]},
                    {"id":"fairytale","title_localized":{"en":"Fairytale"},"artist":"chitose","bpm":"134","bpm_base":134,"set":"base","side":0,"date":1489017601,"difficulties":[{"ratingClass":2,"rating":7}]},
                    {"id":"grievouslady","title_localized":{"en":"Grievous Lady"},"artist":"Team Grimoire vs Laur","bpm":"210","bpm_base":210,"set":"custom_pack","side":1,"date":1522195200,"difficulties":[{"ratingClass":2,"rating":11}]}
                ]})";
            }
            return std::nullopt;
        });
        ARK_CHECK(catalog.reload());
        gctx.set_sandbox_mode(ARK_SANDBOX_STANDARD);

        ss_node = ops_raw->alloc_node("SongSelectScene");
        pack_layer = ops_raw->alloc_node("PackListLayer");
        MockNode* song_layer = ops_raw->alloc_node("SongListLayer");
        MockNode* sel_layer = ops_raw->alloc_node("SelectedSongLayer");
        title_lbl = ops_raw->alloc_node("titleLabel-fullnolocalize");
        artist_lbl = ops_raw->alloc_node("artistLabel-fullnolocalize");
        jacket_spr = ops_raw->alloc_node("jacketImage");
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
        ss_root = bridge.register_scene_root(ss_node, "SongSelectScene");

        ss_svc.bind_hook_arbitration(&hook_arb);
        ss_svc.bind_history(&hist);
        ss_svc.bind_gameplay(&gctx);
        g_launched = 0;
        ss_vtable[SongSelectSeams::kSongSelectOnDiffChangedSlot] = reinterpret_cast<void*>(
            static_cast<void(*)(void*, int32_t)>([](void*, int32_t) {}));
        ss_vtable[SongSelectSeams::kSongSelectSelectSongSlot] = reinterpret_cast<void*>(
            static_cast<void(*)(void*, void*, int32_t, bool)>([](void*, void*, int32_t, bool) {}));
        ss_vtable[SongSelectSeams::kSongSelectSongSelectedSlot] = reinterpret_cast<void*>(
            static_cast<void(*)(void*, void*, int32_t, int32_t, void*, bool, bool)>(
                [](void*, void*, int32_t, int32_t, void*, bool, bool) { ++g_launched; }));
        ARK_CHECK(ss_svc.install_on_vtable(ss_vtable.data(), ss_vtable.size()));
        ss_svc.attach_scene(ss_node, ss_root);

        for (const char* sid : {"sayonarahatsukoi", "fairytale", "grievouslady"}) {
            GameStdString gs{};
            const size_t n = std::strlen(sid);
            gs.s.size_shifted = static_cast<uint8_t>(n << 1);
            std::memcpy(gs.s.chars, sid, n + 1);
            song_objs[sid] = gs;
        }
        ss_svc.set_song_lookup_override([this](std::string_view id) -> void* {
            auto it = song_objs.find(std::string(id));
            return (it != song_objs.end()) ? static_cast<void*>(&it->second) : nullptr;
        });
        ss_svc.set_retry_launcher([this](std::string_view, int32_t, int32_t, std::string*) -> bool {
            ++retry_fallback_calls;
            return true;
        });

        TestLuaBindings sb;
        sb.ui = &bridge;
        sb.catalog = &catalog;
        sb.song_select = &ss_svc;
        sb.gameplay = &gctx;
        sb.history = &hist;
        sb.registry = &registry;
        sb.hooks = &hook_arb;
        sb.sandbox_mode = ARK_SANDBOX_STANDARD;
        lua = std::make_unique<TestLuaHost>(std::move(sb));
        lua->dispatch_scene_enter("SongSelectScene", ss_root);
    }

    ~SongSelectResultsFixture() {
        bridge.cleanup_scene(ss_node, false);
    }
};

} // namespace

void test_offline_history_grades_and_persistence() {
    using namespace ark::runtime;
    files::ScopedTempDir tmp("ark_hist_test");
    const std::string hist_file = (tmp / "offline_history.dat").string();
    seed_sample_history(hist_file);

    HistoryService hist(hist_file);
    const auto prof = hist.profile();
    ARK_CHECK(prof.display_name == "ArcTester" && prof.selected_partner_id == 42);
    ARK_CHECK(prof.total_plays == 2 && prof.total_clears == 2 &&
              prof.total_full_recalls == 2 && prof.total_pure_memories == 1 &&
              prof.unique_charts_played == 2);
    auto b1 = hist.get_best("sayonarahatsukoi", 2);
    ARK_CHECK(b1.has_value() && b1->best_score == 9920500 && b1->best_lamp == ClearLamp::PureMemory);
}

void test_pack_song_select_view_model_and_overrides() {
    SongSelectResultsFixture fx("ark_ss_vm");
    ARK_CHECK(fx.registry.has("service", "ark:history"));
    ARK_CHECK(fx.registry.has("service", "ark:profile"));
    ARK_CHECK(fx.registry.has("service", "ark:results"));
    ARK_CHECK(fx.hook_arb.describe_point("ark:pack_select.presentation").has_value());
    ARK_CHECK(fx.hook_arb.describe_point("ark:play.intro_cutscene").has_value());
    ARK_CHECK(fx.hook_arb.describe_point("ark:results.before_show").has_value());

    std::string err;
    const bool ui_ok = fx.lua->execute_script("mod_m25_ui", 20, R"LUA(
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

        ark.song_select.set_sort("score", false)
        local songs = ark.song_select.get_visible_songs("base", 2)
        assert(#songs == 2)
        assert(songs[1].id == "sayonarahatsukoi" and songs[1].best_score == 9920500 and songs[1].best_lamp == "pure_memory")
        assert(songs[2].id == "fairytale" and songs[2].best_score == 9350000 and songs[2].best_lamp == "full_recall")

        ark.song_select.set_filter({ side = 4294967297, difficulty = "2", max_rating = 9.5 })
        local filter = ark.song_select.get_filter()
        assert(filter.side == -1 and filter.difficulty == -1 and filter.max_rating == 99)
        ark.song_select.set_filter({ uncleared_only = true })
        local un = ark.song_select.get_visible_songs("*", 2)
        assert(#un == 1 and un[1].id == "grievouslady")
        check_pack_counts()
        ark.song_select.clear_filter()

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
        local cl = ark.hooks.claim_replace("ark:pack_select.presentation", function() return true end, { reason = "movie_wall" })
        assert(cl.ok == true)
        ark.song_select.set_pack_list_visible(false)
        assert(ark.song_select.is_pack_list_visible() == false)
        assert(ark.hooks.release(cl.handle) == true)
        assert(ark.song_select.is_pack_list_visible() == true)

        local lok, lerr = ark.play.launch("sayonarahatsukoi", 2, { aff_override = "AudioOffset:0\\n-\\ntiming(0,180.00,4.00);\\n" })
        assert(not lok and tostring(lerr):find("ARK_SANDBOX_OFFLINE") ~= nil)
    )LUA", &err);
    ARK_CHECK(ui_ok);
    ARK_CHECK(fx.ss_svc.set_presentation_text("title", "Custom Card Title"));
    ARK_CHECK(fx.ss_svc.set_presentation_text("artist", "Custom Card Artist"));
    ARK_CHECK(fx.ss_svc.set_presentation_jacket("custom/jacket.jpg"));
    ARK_CHECK(fx.title_lbl->text == "Custom Card Title" &&
              fx.artist_lbl->text == "Custom Card Artist" &&
              fx.jacket_spr->texture == "custom/jacket.jpg" &&
              fx.pack_layer->visible == true);

    fx.ss_svc.unregister_mod("mod_m25_ui");
    ARK_CHECK(!fx.ss_svc.get_display_override("fairytale").has_value());
}

void test_offline_play_launch_cutscene_and_independent_results() {
    using namespace ark::core;
    using namespace ark::bindings;
    using namespace ark::runtime;
    using G = GameplaySeams;

    SongSelectResultsFixture fx("ark_ss_results");
    fx.gctx.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
    fx.lua->set_sandbox_mode(ARK_SANDBOX_OFFLINE);

    std::string err;
    ARK_CHECK(fx.lua->execute_script("mod_m25_play", 25, R"LUA(
        _G.cutscene_seen = nil
        _G.results_hook_seen = nil
        ark.play.on_intro_cutscene(function(ctx)
            _G.cutscene_seen = ctx.layer .. ":" .. ctx.song_id
            return false
        end)
        ark.hooks.modify("ark:results.before_show", function(ctx)
            _G.results_hook_seen = ctx.run.song_id .. ":" .. ctx.run.grade .. ":" .. ctx.run.clear_lamp
            ctx.return_route = "CustomWall"
            return ctx
        end, 10)

        local ok, lerr = ark.play.launch("grievouslady", 2, {
            game_mode = 0, partner_id = 7, scroll_speed = 5.5,
            aff_override = "AudioOffset:0\\n-\\ntiming(0,210.00,4.00);\\n(1000,1);\\n",
            side = 1, title = "Grievous Offline"
        })
        assert(ok, tostring(lerr))
        local sess = ark.play.get_last_session()
        assert(sess.song_id == "grievouslady" and sess.partner_id == 7 and sess.has_aff_override == true)
        assert(math.abs(sess.scroll_speed - 5.5) < 0.01)
    )LUA", &err));
    ARK_CHECK(SongSelectResultsFixture::g_launched == 1);
    ARK_CHECK(fx.gctx.has_pending_sandbox() && fx.hist.selected_partner() == 7);

    MockNode* intro_node = fx.ops_raw->alloc_node("HiddenSongIntroLayer");
    const ArkNodeHandle intro_root = fx.bridge.register_scene_root(intro_node, "HiddenSongIntroLayer");
    ARK_CHECK(fx.ss_svc.notify_intro_cutscene("HiddenSongIntroLayer", intro_root) == true);
    ARK_CHECK(intro_node->visible == false);

    fx.ss_svc.detach_scene(fx.ss_node);
    fx.lua->dispatch_scene_exit("SongSelectScene", fx.ss_root);

    alignas(16) std::array<uint8_t, G::kGameSceneSizeBytes> gs_buf{};
    const ArkNodeHandle gs_root = fx.bridge.register_scene_root(gs_buf.data(), "GameScene");
    fx.gctx.attach_game_scene(gs_buf.data(), "grievouslady", 2);
    fx.lua->dispatch_scene_enter("GameScene", gs_root);

    PlayResultInfo res{};
    res.song_id = "grievouslady";
    res.difficulty = 2;
    res.score = 9845000;
    res.hp = 92.5f;
    res.combo = 1234;
    res.max_pure = 1100;
    res.pure = 120;
    res.far = 14;
    res.cleared = true;
    fx.ss_svc.notify_play_result(res, 0);

    fx.lua->dispatch_scene_exit("GameScene", gs_root);
    fx.gctx.detach_game_scene(gs_buf.data());
    fx.bridge.cleanup_scene(gs_buf.data(), false);

    MockNode* res_node = fx.ops_raw->alloc_node("NormalGameResultScene");
    const ArkNodeHandle res_root = fx.bridge.register_scene_root(res_node, "NormalGameResultScene");
    fx.ss_svc.attach_results_scene(res_node, res_root);
    fx.lua->dispatch_scene_enter("NormalGameResultScene", res_root);

    ARK_CHECK(fx.lua->execute_script("mod_m25_play", 25, R"LUA(
        assert(_G.cutscene_seen == "HiddenSongIntroLayer:grievouslady")
        assert(_G.results_hook_seen == "grievouslady:EX:full_recall")
    )LUA", &err));

    fx.lua->set_mod_experimental_apis("mod_m25_results", true);
    ARK_CHECK(fx.lua->execute_script("mod_m25_results", 30, R"LUA(
        assert(_G.cutscene_seen == nil)
        assert(ark.game.get_scene() == nil and ark.results.is_active() == true)
        local lr = assert(ark.results.get_last_run())
        assert(lr.song_id == "grievouslady" and lr.score == 9845000 and lr.grade == "EX")
        assert(lr.clear_lamp == "full_recall" and lr.is_new_best == true and lr.not_saved == true)
        assert(ark.results.get_return_route() == "CustomWall")
        local cur = ark.scenes.current()
        assert(cur ~= nil and cur.valid == true and cur.name == "Results")
        local h = ark.scenes.of(cur.root)
        assert(h ~= nil and h.valid == true and h.name == "Results")
        local rok, rerr = ark.results.retry()
        assert(rok == true, tostring(rerr))
        local best = ark.history.get_best("grievouslady", 2)
        assert(best ~= nil and best.best_score == 9845000 and best.best_lamp == "full_recall")
    )LUA", &err));
    ARK_CHECK(fx.retry_fallback_calls == 1);

    const std::string so_path = ark::tests::find_baseline_so_path();
    if (!so_path.empty()) {
        OfflineElf64Image elf;
        ARK_CHECK(elf.load(so_path));
        RttiResolver real_rtti(elf);
        ARK_CHECK(real_rtti.build_index() > 0);
        for (const auto name : {
                 CoreTargetNames::kSelectedSongLayer, CoreTargetNames::kSongSelectionCell,
                 CoreTargetNames::kPackSelectionCell, CoreTargetNames::kNormalGameResultScene,
                 CoreTargetNames::kCourseGameResultScene, CoreTargetNames::kWorldGameResultScene,
                 CoreTargetNames::kHiddenSongIntroLayer, CoreTargetNames::kFinaleSongIntroLayer,
                 CoreTargetNames::kPartnerSelectDialog}) {
            ARK_CHECK(real_rtti.find_class(name) != nullptr);
        }
    } else {
        ARK_NOTE_SKIPPED_BASELINE_SO("test_catalog:m2_5_rtti");
    }

    fx.lua->dispatch_scene_exit("NormalGameResultScene", res_root);
    fx.ss_svc.detach_results_scene(res_node);
    fx.bridge.cleanup_scene(res_node, false);
    fx.bridge.cleanup_scene(intro_node, false);
}

void test_catalog_pack_order_and_ownership() {
    using namespace ark::runtime;
    CatalogService catalog;
    LiveCatalogService live(nullptr, &catalog);
    TestLuaBindings sb;
    sb.catalog = &catalog;
    sb.live_catalog = &live;
    TestLuaHost lua(std::move(sb));
    std::string err;
    const bool ok = lua.execute_script("demo.library", 0, R"LUA(
        local c = ark.catalog
        assert(c.define_custom_category("alpha", {order = 10}))
        assert(c.define_custom_category("beta", {order = 20}))
        assert(c.define_custom_category("beta", {order = -2}))
        assert(c.define_custom_category("gamma", {order = 4294967297}))
        local cats = c.list_custom_categories()
        assert(#cats == 3 and cats[1].id == "beta" and cats[1].order == -2)
        assert(cats[2].id == "gamma" and cats[2].order == 0)
        assert(c.hot_register_pack({id = "pack_a", json = '{"id":"pack_a"}'}))
        assert(c.hot_register_pack({id = "pack_b", json = '{"id":"pack_b"}', after_pack_id = "pack_a"}))
        assert(c.hot_update_pack("pack_b", {before_pack_id = "pack_a"}))
        assert(#c.live_status().custom_packs == 2)
    )LUA", &err);
    if (!ok) std::cerr << err << '\n';
    ARK_CHECK(ok);
    ARK_CHECK(lua.execute_script("demo.other", 0, R"LUA(
        local ok, err = ark.catalog.hot_register_pack({id = "pack_a", json = '{"id":"pack_a"}'})
        assert(not ok and err)
    )LUA", &err));
    live.unregister_mod("demo.library");
    ARK_CHECK(live.status().active_custom_packs == 0);
}

void test_native_pack_position() {
    using namespace ark::bindings;
    const auto& b = ResolvedBindings::baseline();
    alignas(GameStdString) std::array<std::byte, 64> a{}, bpack{}, c{};
    std::array<void*, 3> order{a.data(), bpack.data(), c.data()};
    for (size_t i = 0; i < order.size(); ++i) {
        auto* id = PackView(order[i], b).id_ptr();
        ARK_CHECK(GameStdStringBridge::init_from_view(id, std::string_view("abc").substr(i, 1)));
    }
    ARK_CHECK(CatalogTreeAdapter::position_pack(order, 2, "c", {}, b) == 2);
    ARK_CHECK(CatalogTreeAdapter::position_pack(order, 2, {}, "a", b) == 0);
    ARK_CHECK(order[0] == c.data() && order[1] == a.data() && order[2] == bpack.data());
    ARK_CHECK(CatalogTreeAdapter::position_pack(order, 0, "b", "a", b) == 0);
    ARK_CHECK(CatalogTreeAdapter::position_pack(order, 0, "b", {}, b) == 2);
    ARK_CHECK(order[0] == a.data() && order[1] == bpack.data() && order[2] == c.data());
    for (size_t i = 0; i < order.size(); ++i) {
        const PackView pack(order[i], b);
        ARK_CHECK(pack.ordinal() == i + 1);
        GameStdStringBridge::destroy(pack.id_ptr());
    }
}

void test_live_catalog_pack_vfs_cleanup_and_concurrent_reads() {
    using namespace ark::core;
    using namespace ark::runtime;
    namespace fs = std::filesystem;

    const fs::path tmp = files::make_temp_dir("ark_live_catalog_cleanup");
    const fs::path cover_a = tmp / "cover_a.png";
    const fs::path cover_b = tmp / "cover_b.png";
    const fs::path song_dir = tmp / "custom_song";
    files::write_text_file(cover_a, "pngA");
    files::write_text_file(cover_b, "pngB");
    files::write_text_file(song_dir / "2.aff", "AudioOffset:0\n-\ntiming(0,180.00,4.00);\n(1000,1);\n");
    files::write_text_file(song_dir / "base.ogg", "ogg");
    files::write_text_file(song_dir / "base.jpg", "jpg");

    VirtualFileSystem vfs;
    CustomChartService custom_charts(vfs, (tmp / "cache").generic_string());
    CustomChartEntry cc{};
    cc.owner_mod_id = "mod.custom";
    cc.song_id = "my_custom_song";
    cc.pack_id = "my_pack";
    cc.pack_json_object = R"({"id":"my_pack","name_localized":{"en":"My Pack"}})";
    cc.song_json_object = R"({"id":"my_custom_song","title_localized":{"en":"Custom"},"artist":"A","bpm":"180","bpm_base":180,"set":"my_pack","difficulties":[{"ratingClass":2,"rating":9}]})";
    cc.chart_host_dir = song_dir.generic_string();
    std::string err;
    ARK_CHECK(custom_charts.register_chart(cc, &err));
    CatalogService catalog(&custom_charts);
    ARK_CHECK(catalog.reload());
    OnlineSyncIsolator isolator;
    MainThreadDispatcher dispatcher;
    dispatcher.bind_current_thread_as_main();
    LiveCatalogService live(&vfs, &catalog, &custom_charts, &isolator, nullptr, &dispatcher);

    std::atomic<int> cover_invalidations{0};
    live.set_pack_cover_invalidator([&]() {
        // Must execute outside data_mutex_ and listeners_mutex_: querying status/packs must not deadlock.
        ARK_CHECK(live.status().active_custom_packs >= 1u);
        cover_invalidations.fetch_add(1, std::memory_order_relaxed);
    });

    LivePackSpec pack;
    pack.owner_mod_id = "mod.custom";
    pack.pack_id = "my_pack";
    pack.pack_json = R"({"id":"my_pack","name_localized":{"en":"My Pack"}})";
    pack.cover_path = cover_a.generic_string();
    pack.custom_category = "community";
    ARK_CHECK(live.hot_register_pack(pack, &err));
    ARK_CHECK(vfs.resolve("img/pack/select_my_pack.png").has_value());
    {
        const auto pk = catalog.get_pack("my_pack");
        ARK_CHECK(pk.has_value() && pk->custom_category == "community");
    }

    LivePackUpdateSpec invalid;
    invalid.owner_mod_id = pack.owner_mod_id;
    invalid.pack_id = pack.pack_id;
    invalid.after_pack_id = pack.pack_id;
    invalid.cover_path = cover_b.generic_string();
    invalid.custom_category = "discarded";
    ARK_CHECK(!live.hot_update_pack(invalid, &err));
    invalid.after_pack_id.clear();
    invalid.pack_json = R"({"id":"another_pack"})";
    ARK_CHECK(!live.hot_update_pack(invalid, &err));
    auto bad_registration = pack;
    bad_registration.pack_json = invalid.pack_json;
    bad_registration.cover_path = invalid.cover_path;
    bad_registration.custom_category.clear();
    ARK_CHECK(!live.hot_register_pack(bad_registration, &err));
    const auto unchanged_cover = vfs.resolve("img/pack/select_my_pack.png");
    ARK_CHECK(unchanged_cover && unchanged_cover->host_path == cover_a.generic_string());
    const auto unchanged_pack = catalog.get_pack(pack.pack_id);
    ARK_CHECK(unchanged_pack && unchanged_pack->custom_category == "community");
    ARK_CHECK(cover_invalidations.load() == 0);

    LiveSongSpec song;
    song.owner_mod_id = "mod.custom";
    song.song_id = "my_custom_song";
    song.pack_id = "my_pack";
    song.directory = song_dir.generic_string();
    song.song_json = R"({"id":"my_custom_song","title_localized":{"en":"Custom"},"artist":"A","bpm":"180","bpm_base":180,"set":"my_pack","difficulties":[{"ratingClass":2,"rating":9}]})";
    ARK_CHECK(live.hot_register_song(song, &err));
    ARK_CHECK(vfs.resolve("songs/my_custom_song/2.aff").has_value());

    // Cover update invokes invalidator cleanly outside data_mutex_ and updates VFS mount.
    ARK_CHECK(live.set_pack_cover("mod.custom", "my_pack", cover_b.generic_string(), &err));
    ARK_CHECK(cover_invalidations.load() == 1);
    const auto resolved_cover = vfs.resolve("img/pack/select_my_pack.png");
    ARK_CHECK(resolved_cover.has_value() && resolved_cover->host_path == cover_b.generic_string());

    // Re-registering is a full replacement, unlike a partial pack update.
    auto without_assets = pack;
    without_assets.pack_json = R"({"id":"my_pack","name_localized":{"en":"Replacement"}})";
    without_assets.cover_path.clear();
    without_assets.custom_category.clear();
    ARK_CHECK(live.hot_register_pack(without_assets, &err));
    ARK_CHECK(!vfs.resolve("img/pack/select_my_pack.png"));
    const auto cleared = catalog.get_pack("my_pack");
    ARK_CHECK(cleared && cleared->custom_category.empty());
    ARK_CHECK(cover_invalidations.load() == 2);
    ARK_CHECK(live.hot_register_pack(pack, &err));
    const auto restored = vfs.resolve("img/pack/select_my_pack.png");
    ARK_CHECK(restored && restored->host_path == cover_a.generic_string());
    ARK_CHECK(cover_invalidations.load() == 3);
    const auto restored_pack = catalog.get_pack("my_pack");
    ARK_CHECK(restored_pack && restored_pack->custom_category == "community");

    // Concurrent reads while mutating cover/songs must remain race-free.
    std::atomic<bool> done{false};
    std::thread reader([&]() {
        while (!done.load(std::memory_order_acquire)) {
            (void)live.status();
            (void)live.list_live_custom_pack_ids();
            (void)live.list_live_custom_song_ids();
            (void)vfs.resolve("img/pack/select_my_pack.png");
        }
    });
    bool updates_ok = true;
    for (int i = 0; i < 10; ++i) {
        const auto& cover = i % 2 == 0 ? cover_a : cover_b;
        if (!live.set_pack_cover("mod.custom", "my_pack", cover.generic_string(), &err)) {
            updates_ok = false;
            break;
        }
    }
    done.store(true, std::memory_order_release);
    reader.join();
    ARK_CHECK(updates_ok);

    // Unloading the owner mod must unmount song + pack cover VFS and clear catalog pack category.
    std::atomic<bool> finished{false};
    std::thread worker([&] {
        live.unregister_mod("mod.custom");
        finished.store(true);
    });
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (!finished.load() && !dispatcher.pending_count() && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::yield();
    }
    const bool queued = dispatcher.pending_count() == 1 && live.status().active_custom_packs == 1;
    dispatcher.drain();
    worker.join();
    ARK_CHECK(queued);
    ARK_CHECK(live.status().active_custom_packs == 0u && live.status().active_custom_songs == 0u);
    ARK_CHECK(!vfs.resolve("songs/my_custom_song/2.aff").has_value());
    ARK_CHECK(!vfs.resolve("img/pack/select_my_pack.png").has_value());
    {
        const auto pk = catalog.get_pack("my_pack");
        ARK_CHECK(pk.has_value() && pk->custom_category.empty());
    }

    // An owner unload must not cascade to another mod's songs.
    song.owner_mod_id = "mod.guest";
    ARK_CHECK(live.hot_register_pack(pack, &err));
    ARK_CHECK(live.hot_register_song(song, &err));
    ARK_CHECK(!live.hot_unregister_pack(pack.owner_mod_id, pack.pack_id, false, &err));
    live.unregister_mod(pack.owner_mod_id);
    ARK_CHECK(live.status().active_custom_songs == 1);
    ARK_CHECK(vfs.resolve("songs/my_custom_song/2.aff"));
    live.unregister_mod(song.owner_mod_id);
    ARK_CHECK(!vfs.resolve("songs/my_custom_song/2.aff"));

    std::error_code ec;
    fs::remove_all(tmp, ec);
}

void test_live_song_hot_update_song_select_launch_and_failure_rollback() {
    using namespace ark::core;
    using namespace ark::runtime;
    using namespace ark::bindings;
    namespace fs = std::filesystem;

    const fs::path tmp = files::make_temp_dir("ark_live_song_update");
    const fs::path song_dir_v1 = tmp / "song_v1";
    const fs::path song_dir_v2 = tmp / "song_v2";
    files::write_text_file(song_dir_v1 / "2.aff", "AudioOffset:0\n-\ntiming(0,150.00,4.00);\n(1000,1);\n");
    files::write_text_file(song_dir_v1 / "3.aff", "AudioOffset:0\n-\ntiming(0,150.00,4.00);\n(500,2);\n");
    files::write_text_file(song_dir_v1 / "base.ogg", "ogg_v1");
    files::write_text_file(song_dir_v1 / "base.jpg", "jpg_v1");
    files::write_text_file(song_dir_v2 / "2.aff", "AudioOffset:10\n-\ntiming(0,190.00,4.00);\n(1000,3);\n");
    files::write_text_file(song_dir_v2 / "base.ogg", "ogg_v2");
    files::write_text_file(song_dir_v2 / "base.jpg", "jpg_v2");

    VirtualFileSystem vfs;
    CatalogService catalog;
    catalog.set_asset_reader([](std::string_view p) -> std::optional<std::string> {
        if (p == "songs/packlist") return R"({"packs":[{"id":"base","name_localized":{"en":"Arcaea"}}]})";
        if (p == "songs/songlist") {
            return R"({"songs":[{"id":"official_base_song","set":"base","title_localized":{"en":"Base"},"artist":"Orig","bpm":"120","bpm_base":120,"difficulties":[{"ratingClass":2,"rating":8}]}]})";
        }
        return std::nullopt;
    });
    catalog.set_original_asset_reader([](std::string_view p) -> std::optional<std::string> {
        if (p == "songs/packlist") return R"({"packs":[{"id":"base","name_localized":{"en":"Arcaea"}}]})";
        if (p == "songs/songlist") {
            return R"({"songs":[{"id":"official_base_song","set":"base","title_localized":{"en":"Base"},"artist":"Orig","bpm":"120","bpm_base":120,"difficulties":[{"ratingClass":2,"rating":8}]}]})";
        }
        return std::nullopt;
    });
    ARK_CHECK(catalog.reload());

    OnlineSyncIsolator isolator;
    isolator.set_official_song_ids({"official_base_song"});
    MainThreadDispatcher dispatcher;
    dispatcher.bind_current_thread_as_main();
    LiveCatalogService live(&vfs, &catalog, nullptr, &isolator, nullptr, &dispatcher);

    // Wire SongSelectService + native launch mock + catalog invalidation
    auto ops = std::make_unique<MockNodeOps>();
    void* ss_scene = ops->alloc_node("SongSelectScene");
    CocosBridge bridge(std::move(ops));
    const ArkNodeHandle ss_root = bridge.register_scene_root(ss_scene, "SongSelectScene");
    DummyBinaryImage img;
    RttiResolver resolver(img);
    WritableVTableHookBackend hooks;
    NativeHookRegistry hook_reg(&img, &hooks);
    SongSelectService ss_svc(img, resolver, hook_reg, &bridge, &catalog, nullptr);
    void* ss_vt[SongSelectSeams::kSongSelectExpectedSlots]{};
    ss_vt[SongSelectSeams::kSongSelectOnDiffChangedSlot] = reinterpret_cast<void*>(&mock_ss_on_diff_changed);
    ss_vt[SongSelectSeams::kSongSelectSongSelectedSlot]  = reinterpret_cast<void*>(&mock_ss_song_selected);
    ss_vt[SongSelectSeams::kSongSelectSelectSongSlot]    = reinterpret_cast<void*>(&mock_ss_select_song);
    ARK_CHECK(ss_svc.install_on_vtable(ss_vt, SongSelectSeams::kSongSelectExpectedSlots));
    ss_svc.attach_scene(ss_scene, ss_root);

    int invalidation_events = 0;
    int cover_invalidations = 0;
    live.set_pack_cover_invalidator([&]() { ++cover_invalidations; });
    live.set_catalog_invalidator([&](const CatalogInvalidation& inv) {
        ++invalidation_events;
        if (inv.song_select) ss_svc.invalidate_song_cache(inv.song_ids);
    });

    MockNativeSong native_v1{make_test_game_string("custom_editable")};
    MockNativeSong native_v2{make_test_game_string("custom_editable")};
    void* current_native_ptr = &native_v1;
    ss_svc.set_song_lookup_override([&](std::string_view sid) -> void* {
        if (sid == "custom_editable") return current_native_ptr;
        return nullptr;
    });
    // Pre-cache v1 pointer to prove update invalidates SongSelect cache!
    ss_svc.cache_native_song_ptr("custom_editable", &native_v1);

    TestLuaBindings sb;
    sb.vfs = &vfs;
    sb.catalog = &catalog;
    sb.live_catalog = &live;
    sb.song_select = &ss_svc;
    sb.isolator = &isolator;
    sb.sandbox_mode = ARK_SANDBOX_OFFLINE;
    TestLuaHost lua(std::move(sb));

    g_m14_launch_calls = 0;
    g_m14_last_launched_song = nullptr;
    std::string err;
    ARK_CHECK(lua.execute_script("mod.editor", 10,
        "local dir1 = " + std::string("'") + song_dir_v1.generic_string() + "'\n" + R"LUA(
        local c = ark.catalog
        assert(c.get_revision() == 0)
        assert(c.hot_register_pack({id = "pack_edit_a", json = '{"id":"pack_edit_a","name_localized":{"en":"Edit A"}}'}))
        assert(c.hot_register_pack({id = "pack_edit_b", json = '{"id":"pack_edit_b","name_localized":{"en":"Edit B"}}'}))
        assert(c.hot_register_song({
            id = "custom_editable",
            pack_id = "pack_edit_a",
            directory = dir1,
            aff_files = { [2] = "2.aff", [3] = "3.aff" },
            json = '{"id":"custom_editable","set":"pack_edit_a","title_localized":{"en":"Title V1"},"artist":"Artist V1","bpm":"150","bpm_base":150,"custom_meta":{"ver":1},"difficulties":[{"ratingClass":2,"rating":8},{"ratingClass":3,"rating":10}]}'
        }))
        local r1 = c.get_revision()
        assert(r1 >= 3 and c.live_status().revision == r1)

        -- SongSelect & Catalog immediately reflect the live-registered song
        local s1 = c.get_song("custom_editable")
        assert(s1 and s1.title_localized.en == "Title V1" and s1.artist == "Artist V1" and s1.pack_id == "pack_edit_a")
        local vis1 = ark.song_select.get_visible_songs("pack_edit_a", 2)
        assert(#vis1 == 1 and vis1[1].display_title == "Title V1" and vis1[1].id == "custom_editable")
        assert(ark.play.launch("custom_editable", 2, 0))
    )LUA", &err));
    if (!err.empty()) std::cerr << err << '\n';
    ARK_CHECK(g_m14_launch_calls == 1 && g_m14_last_launched_song == &native_v1);
    ARK_CHECK(vfs.resolve("songs/custom_editable/3.aff").has_value());

    // Simulate updated native Song* object now present in SongDatabase
    current_native_ptr = &native_v2;

    // Hot-update in place: new title, artist, pack, unknown field, and single difficulty assets (removing 3.aff)
    const uint64_t rev_before_update = live.catalog_revision();
    ARK_CHECK(lua.execute_script("mod.editor", 10,
        "local dir2 = '" + song_dir_v2.generic_string() + "'\n" + R"LUA(
        local c = ark.catalog
        local ok, uerr = c.hot_update_song("custom_editable", {
            pack_id = "pack_edit_b",
            directory = dir2,
            aff_files = { [2] = "2.aff" },
            jacket_filename = "base.jpg",
            revision = "rev2",
            json = '{"id":"custom_editable","set":"pack_edit_b","title_localized":{"en":"Title V2"},"artist":"Artist V2","bpm":"190","bpm_base":190,"custom_meta":{"ver":2,"tag":"updated"},"difficulties":[{"ratingClass":2,"rating":10,"ratingPlus":true}]}'
        })
        assert(ok, tostring(uerr))
        local s2 = c.get_song("custom_editable")
        assert(s2 and s2.title_localized.en == "Title V2" and s2.artist == "Artist V2" and s2.pack_id == "pack_edit_b")
        assert(#s2.difficulties == 1 and s2.difficulties[1].rating == 10 and s2.difficulties[1].rating_plus == true)
        local raw = ark.json.decode(c.read_record_json("song", "custom_editable"))
        assert(raw.custom_meta.ver == 2 and raw.custom_meta.tag == "updated")

        -- SongSelect visible lists reflect moved pack & updated metadata immediately
        assert(#ark.song_select.get_visible_songs("pack_edit_a", 2) == 0)
        local vis2 = ark.song_select.get_visible_songs("pack_edit_b", 2)
        assert(#vis2 == 1 and vis2[1].display_title == "Title V2" and vis2[1].display_artist == "Artist V2")
        assert(ark.play.launch("custom_editable", 2, 0))
    )LUA", &err));
    if (!err.empty()) std::cerr << err << '\n';
    ARK_CHECK(live.catalog_revision() == rev_before_update + 1);
    ARK_CHECK(g_m14_launch_calls == 2 && g_m14_last_launched_song == &native_v2);
    // VFS remounted v2 and removed stale v1 3.aff mount!
    const auto aff2 = vfs.resolve("songs/custom_editable/2.aff");
    ARK_CHECK(aff2.has_value() && aff2->host_path == (song_dir_v2 / "2.aff").generic_string());
    const auto aff3 = vfs.resolve("songs/custom_editable/3.aff");
    ARK_CHECK(!aff3.has_value() || !fs::exists(fs::path(aff3->host_path)));
    const auto custom_aff3 = live.resolve_custom_aff_path("custom_editable", 3);
    ARK_CHECK(custom_aff3.has_value() && *custom_aff3 == (song_dir_v2 / "2.aff").generic_string());
    ARK_CHECK(invalidation_events > 0);

    // Failure cases must NOT corrupt existing object, revision, catalog, VFS, or launch!
    const uint64_t rev_before_fail = live.catalog_revision();
    ARK_CHECK(lua.execute_script("mod.editor", 10, R"LUA(
        local c = ark.catalog
        -- Duplicate difficulty ratingClass
        local ok1, e1 = c.hot_update_song("custom_editable", {
            json = '{"id":"custom_editable","set":"pack_edit_b","difficulties":[{"ratingClass":2,"rating":9},{"ratingClass":2,"rating":10}]}'
        })
        assert(not ok1 and e1)
        -- Official song refused
        local ok2, e2 = c.hot_update_song("official_base_song", {
            json = '{"id":"official_base_song","set":"base","difficulties":[{"ratingClass":2,"rating":9}]}'
        })
        assert(not ok2 and e2)
        -- Missing target pack refused
        local ok3, e3 = c.hot_update_song("custom_editable", { pack_id = "nonexistent_pack" })
        assert(not ok3 and e3)
        -- Official target pack refused
        local ok4, e4 = c.hot_update_song("custom_editable", { pack_id = "base" })
        assert(not ok4 and e4)
    )LUA", &err));
    // Another mod cannot update mod.editor's song
    ARK_CHECK(lua.execute_script("mod.intruder", 10, R"LUA(
        local ok, e = ark.catalog.hot_update_song("custom_editable", {
            json = '{"id":"custom_editable","set":"pack_edit_b","title_localized":{"en":"Hijacked"},"difficulties":[{"ratingClass":2,"rating":1}]}'
        })
        assert(not ok and e)
    )LUA", &err));

    ARK_CHECK(live.catalog_revision() == rev_before_fail);
    const auto intact = catalog.get_song("custom_editable");
    ARK_CHECK(intact.has_value() && intact->display_title() == "Title V2" && intact->pack_id == "pack_edit_b");
    const auto intact_aff = vfs.resolve("songs/custom_editable/2.aff");
    ARK_CHECK(intact_aff.has_value() && intact_aff->host_path == (song_dir_v2 / "2.aff").generic_string());
    // Explicit targeted invalidation API works cleanly
    ARK_CHECK(lua.execute_script("mod.editor", 10, R"LUA(
        local res = ark.catalog.invalidate({ metadata = true, covers = true, song_select = true, song_ids = { "custom_editable" } })
        assert(res.ok == true and res.revision >= 4)
    )LUA", &err));
    ARK_CHECK(cover_invalidations >= 1);

    ss_svc.detach_scene(ss_scene);
    ss_svc.uninstall();
    std::error_code ec;
    fs::remove_all(tmp, ec);
}

void test_live_catalog_atomic_transactions_patch_validation_and_undo() {
    using namespace ark::core;
    using namespace ark::runtime;
    namespace fs = std::filesystem;

    const fs::path tmp = files::make_temp_dir("ark_live_tx_undo");
    const fs::path song_dir = tmp / "tx_song";
    const fs::path cover_png = tmp / "pack_cover.png";
    files::write_text_file(song_dir / "2.aff", "AudioOffset:0\n-\ntiming(0,160.00,4.00);\n(1000,1);\n");
    files::write_text_file(song_dir / "base.ogg", "ogg");
    files::write_text_file(song_dir / "base.jpg", "jpg");
    files::write_text_file(cover_png, "png");

    VirtualFileSystem vfs;
    CatalogService catalog;
    catalog.set_asset_reader([](std::string_view p) -> std::optional<std::string> {
        if (p == "songs/packlist") return R"({"packs":[{"id":"base","name_localized":{"en":"Arcaea"}}]})";
        if (p == "songs/songlist") return R"({"songs":[{"id":"official_tx_base","set":"base","title_localized":{"en":"Base"},"difficulties":[{"ratingClass":2,"rating":7}]}]})";
        return std::nullopt;
    });
    catalog.set_original_asset_reader([](std::string_view p) -> std::optional<std::string> {
        if (p == "songs/packlist") return R"({"packs":[{"id":"base","name_localized":{"en":"Arcaea"}}]})";
        if (p == "songs/songlist") return R"({"songs":[{"id":"official_tx_base","set":"base","title_localized":{"en":"Base"},"difficulties":[{"ratingClass":2,"rating":7}]}]})";
        return std::nullopt;
    });
    ARK_CHECK(catalog.reload());

    OnlineSyncIsolator isolator;
    isolator.set_official_song_ids({"official_tx_base"});
    MainThreadDispatcher dispatcher;
    dispatcher.bind_current_thread_as_main();
    LiveCatalogService live(&vfs, &catalog, nullptr, &isolator, nullptr, &dispatcher);

    TestLuaBindings sb;
    sb.vfs = &vfs;
    sb.catalog = &catalog;
    sb.live_catalog = &live;
    sb.isolator = &isolator;
    sb.sandbox_mode = ARK_SANDBOX_OFFLINE;
    TestLuaHost lua(std::move(sb));

    std::string err;
    const std::string preamble =
        "local song_dir = '" + song_dir.generic_string() + "'\n"
        "local cover_png = '" + cover_png.generic_string() + "'\n";

    const bool ok = lua.execute_script("mod.tx", 10, preamble + R"LUA(
        local c = ark.catalog
        assert(c.get_revision() == 0)

        -- 1. Atomic multi-record insert (2 packs + 1 song) with verify_media = true
        local r1 = c.apply_changes({
            expected_revision = 0,
            verify_media = true,
            ops = {
                { kind = "pack", op = "insert", id = "tx_pack_a", spec = {
                    cover_path = cover_png,
                    json = '{"id":"tx_pack_a","name_localized":{"en":"TX Pack A"},"extra_pack":{"keep":true}}'
                }},
                { kind = "pack", op = "insert", id = "tx_pack_b", spec = {
                    json = '{"id":"tx_pack_b","pack_parent":"tx_pack_a","name_localized":{"en":"TX Pack B"}}'
                }},
                { kind = "song", op = "insert", id = "tx_song_1", spec = {
                    pack_id = "tx_pack_a",
                    directory = song_dir,
                    aff_filename = "2.aff",
                    audio_filename = "base.ogg",
                    jacket_filename = "base.jpg",
                    json = '{"id":"tx_song_1","set":"tx_pack_a","title_localized":{"en":"Init","ja":"初期"},"artist":"A","bpm":"160","bpm_base":160,"unknown_keep":{"a":1,"b":2,"del_me":3,"to_null":"x"},"difficulties":[{"ratingClass":2,"rating":9}]}'
                }},
            }
        })
        assert(r1.ok and r1.previous_revision == 0 and r1.revision == 1, tostring(r1.error))
        assert(c.get_revision() == 1)
        assert(c.get_song("tx_song_1").title_localized.en == "Init")

        -- 2. Optimistic revision conflict must reject cleanly with zero mutations
        local conflict = c.apply_changes({
            expected_revision = 0,
            ops = { { kind = "song", op = "remove", id = "tx_song_1" } }
        })
        assert(not conflict.ok and conflict.conflict and c.get_revision() == 1)
        assert(c.get_song("tx_song_1") ~= nil)

        -- 3. Nested JSON patch: omitted untouched, delete removes key, ark.json.null sets explicit JSON null, unknown fields preserved!
        local r2 = c.apply_changes({
            expected_revision = 1,
            ops = {
                {
                    kind = "song", op = "patch", id = "tx_song_1",
                    json_ops = {
                        { op = "set", path = {"title_localized", "en"}, value = "Patched Title" },
                        { op = "delete", path = {"unknown_keep", "del_me"} },
                        { op = "set", path = {"unknown_keep", "to_null"}, value = ark.json.null },
                        { op = "merge", path = {"unknown_keep"}, value = { added = "ok" } },
                    }
                }
            }
        })
        assert(r2.ok and r2.revision == 2, tostring(r2.error))
        local raw_str = c.read_record_json("song", "tx_song_1")
        assert(raw_str:find('"to_null":null', 1, true) ~= nil)
        assert(raw_str:find('"del_me"', 1, true) == nil)
        local dec = ark.json.decode(raw_str)
        assert(dec.title_localized.en == "Patched Title" and dec.title_localized.ja == "初期")
        assert(dec.unknown_keep.a == 1 and dec.unknown_keep.b == 2 and dec.unknown_keep.added == "ok")
        assert(dec.unknown_keep.del_me == nil and dec.unknown_keep.to_null == ark.json.null)

        -- 4. Validation catches pack_parent cycle (tx_pack_a -> tx_pack_b -> tx_pack_a) & reports /pack_parent
        local cyc = c.validate_changes({
            ops = {
                { kind = "pack", op = "patch", id = "tx_pack_a",
                  json_ops = { { op = "set", path = "/pack_parent", value = "tx_pack_b" } } }
            }
        })
        assert(not cyc.ok and #cyc.issues >= 1)
        local saw_cycle = false
        for _, iss in ipairs(cyc.issues) do
            if iss.code == "pack_parent_cycle" and iss.field_path == "/pack_parent" then saw_cycle = true end
        end
        assert(saw_cycle)

        -- 5. Validation catches missing media with exact field_path & atomicity rejects whole multi-op tx
        local bad_media = c.apply_changes({
            verify_media = true,
            ops = {
                { kind = "pack", op = "insert", id = "tx_pack_should_not_commit",
                  spec = { json = '{"id":"tx_pack_should_not_commit"}' } },
                { kind = "song", op = "insert", id = "tx_song_bad_media", spec = {
                    pack_id = "tx_pack_should_not_commit",
                    directory = song_dir,
                    aff_files = { [2] = "missing_chart.aff" },
                    json = '{"id":"tx_song_bad_media","set":"tx_pack_should_not_commit","difficulties":[{"ratingClass":2,"rating":8}]}'
                }},
            }
        })
        assert(not bad_media.ok and c.get_revision() == 2)
        assert(c.get_pack("tx_pack_should_not_commit") == nil)
        local saw_media = false
        for _, iss in ipairs(bad_media.issues) do
            if iss.code == "missing_media" and iss.field_path == "/aff_files/2" then saw_media = true end
        end
        assert(saw_media)

        -- 6. Pack remove policies: reject -> fails; reassign -> atomically moves song to tx_pack_b and removes tx_pack_a
        local rej = c.apply_changes({
            ops = { { kind = "pack", op = "remove", id = "tx_pack_a", policy = "reject" } }
        })
        assert(not rej.ok and rej.issues[1].code == "pack_not_empty")

        local reas = c.apply_changes({
            expected_revision = 2,
            ops = {
                { kind = "pack", op = "patch", id = "tx_pack_b", json_ops = { { op = "delete", path = "/pack_parent" } } },
                { kind = "pack", op = "remove", id = "tx_pack_a", policy = "reassign", reassign_pack_id = "tx_pack_b" },
            }
        })
        assert(reas.ok and reas.revision == 3, tostring(reas.error))
        assert(c.get_pack("tx_pack_a") == nil)
        assert(c.get_song("tx_song_1").pack_id == "tx_pack_b")

        -- 7. Undo revision 3: restores tx_pack_a (including cover & unknown field), restores tx_pack_b parent, moves tx_song_1 back!
        local u3 = c.undo_changes(3)
        assert(u3.ok and u3.revision == 4, tostring(u3.error))
        assert(c.get_pack("tx_pack_a") ~= nil)
        assert(ark.json.decode(c.read_record_json("pack", "tx_pack_a")).extra_pack.keep == true)
        assert(c.get_pack("tx_pack_b").pack_parent == "tx_pack_a")
        assert(c.get_song("tx_song_1").pack_id == "tx_pack_a")

        -- 8. Cascade remove pack_a removes tx_song_1 too; undo restores BOTH and keeps disk assets usable!
        local casc = c.apply_changes({
            expected_revision = 4,
            ops = {
                { kind = "pack", op = "patch", id = "tx_pack_b", json_ops = { { op = "delete", path = "/pack_parent" } } },
                { kind = "pack", op = "remove", id = "tx_pack_a", policy = "cascade", retain_assets = true },
            }
        })
        assert(casc.ok and casc.revision == 5, tostring(casc.error))
        assert(c.get_pack("tx_pack_a") == nil and c.get_song("tx_song_1") == nil)

        local u5 = c.undo_changes()
        assert(u5.ok and u5.revision == 6, tostring(u5.error))
        assert(c.get_pack("tx_pack_a") ~= nil and c.get_song("tx_song_1") ~= nil)
        assert(c.get_song("tx_song_1").title_localized.en == "Patched Title")
    )LUA", &err);
    if (!ok) std::cerr << err << '\n';
    ARK_CHECK(ok);
    // Verify VFS & disk assets were restored and preserved after cascade + undo!
    ARK_CHECK(vfs.resolve("songs/tx_song_1/2.aff").has_value());
    ARK_CHECK(vfs.resolve("img/pack/select_tx_pack_a.png").has_value());
    ARK_CHECK(fs::is_regular_file(song_dir / "2.aff"));

    // 9. Verify ark_stdlib.data high-level wrapper: open/ro/rw/close, schema, query, patch sentinels,
    //    uncommitted rollback, undo, reload, invalidate, and interrupted-journal recovery!
    ModStorageService storage((tmp / "storage").generic_string());
    TestLuaBindings sb2;
    sb2.vfs = &vfs;
    sb2.catalog = &catalog;
    sb2.live_catalog = &live;
    sb2.storage = &storage;
    sb2.isolator = &isolator;
    sb2.sandbox_mode = ARK_SANDBOX_OFFLINE;
    TestLuaHost lua2(std::move(sb2));
    const bool ok_data = lua2.execute_script("mod.tx", 10, R"LUA(
        local data = require("ark_stdlib.data")

        -- Read-only source blocks writes & close enforces lifecycle
        local ro = assert(data.open({ source = "catalog", mode = "ro", owner = "mod.tx" }))
        assert(ro:is_open() and ro:status().mode == "ro")
        local ro_tx, ro_err = ro:begin_transaction()
        assert(ro_tx == nil and ro_err)
        local found = assert(ro:query({ kind = "song", source = "live", difficulty = 2, include_json = true }))
        assert(#found == 1 and found[1].id == "tx_song_1" and found[1].source == "live")
        assert(found[1].raw.unknown_keep.added == "ok")
        assert(ro:close())
        assert(not ro:is_open())
        local q_closed, q_err = ro:query({ kind = "song" })
        assert(q_closed == nil and q_err)

        -- Read-write source with declarative DELETE / NULL patch, rollback, commit, undo, reload, invalidate
        local ds = assert(data.open({ source = "catalog", mode = "rw", owner = "mod.tx", journal_key = "tx_journal" }))
        assert(ds:schema("pack").fields.pack_parent.acyclic == true)

        -- Uncommitted rollback discards staged edits without changing revision
        local rev0 = ds:revision()
        local tx_aborted = assert(ds:begin_transaction())
        assert(tx_aborted:patch("song", "tx_song_1", { artist = "Aborted" }))
        assert(tx_aborted:pending_count() == 1)
        assert(tx_aborted:rollback().rolled_back == true)
        assert(ds:revision() == rev0 and ark.catalog.get_song("tx_song_1").artist == "A")

        -- Declarative patch with data.DELETE and data.NULL preserves untouched unknown fields
        local tx = assert(ds:begin_transaction())
        assert(tx:patch("song", "tx_song_1", {
            artist = "Stdlib Artist",
            unknown_keep = { b = data.DELETE, added = data.NULL, fresh = 42 }
        }))
        assert(tx:validate().ok == true)
        local cres = tx:commit()
        assert(cres.ok and cres.revision == rev0 + 1, tostring(cres.error))
        assert(not ds:has_pending_recovery())
        local after = ark.json.decode(ark.catalog.read_record_json("song", "tx_song_1"))
        assert(after.artist == "Stdlib Artist" and after.unknown_keep.a == 1 and after.unknown_keep.b == nil)
        assert(after.unknown_keep.added == ark.json.null and after.unknown_keep.fresh == 42)

        -- Simulate interrupted commit journal left in storage and verify ds:recover() rolls back & clears journal
        ark.storage.set("tx_journal", ark.json.encode({ status = "pending", base_revision = rev0, op_count = 1 }))
        ark.storage.save()
        assert(ds:has_pending_recovery())
        local rec = ds:recover({ undo = true })
        assert(rec.ok and rec.recovered and rec.undone)
        assert(not ds:has_pending_recovery())
        assert(ark.catalog.get_song("tx_song_1").artist == "A")

        -- Reload and invalidate helpers
        local rel = ds:reload()
        assert(rel.ok)
        local inv = ds:invalidate({ metadata = true, song_select = true, song_ids = { "tx_song_1" } })
        assert(inv.ok)
    )LUA", &err);
    if (!ok_data) std::cerr << err << '\n';
    ARK_CHECK(ok_data);

    std::error_code ec;
    fs::remove_all(tmp, ec);
}

ARK_REGISTER_TEST(audio_catalog, test_custom_chart_service_merge_and_sandbox);
ARK_REGISTER_TEST(audio_catalog, test_aff_document_parse_and_roundtrip_serialize);
ARK_REGISTER_TEST(audio_catalog, test_catalog_service_unlocks_and_lua_sdk);
ARK_REGISTER_TEST(audio_catalog, test_song_select_service_takeover_and_play_launch_lua);
ARK_REGISTER_TEST(audio_catalog, test_offline_history_grades_and_persistence);
ARK_REGISTER_TEST(audio_catalog, test_pack_song_select_view_model_and_overrides);
ARK_REGISTER_TEST(audio_catalog, test_offline_play_launch_cutscene_and_independent_results);
ARK_REGISTER_TEST(audio_catalog, test_catalog_pack_order_and_ownership);
ARK_REGISTER_TEST(audio_catalog, test_native_pack_position);
ARK_REGISTER_TEST(audio_catalog, test_live_catalog_pack_vfs_cleanup_and_concurrent_reads);
ARK_REGISTER_TEST(audio_catalog, test_live_song_hot_update_song_select_launch_and_failure_rollback);
ARK_REGISTER_TEST(audio_catalog, test_live_catalog_atomic_transactions_patch_validation_and_undo);

} // namespace ark::tests
