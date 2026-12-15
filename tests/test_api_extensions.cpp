#include "support/test_assert.hpp"
#include "support/test_audio_fixtures.hpp"
#include "support/test_host_fixtures.hpp"
#include "support/test_lua_host.hpp"
#include "support/test_nodes.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <future>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "ark/core/core_facets.hpp"
#include "ark/core/fs_utf8.hpp"
#include "ark/core/mod_bus.hpp"
#include "ark/core/rtti_resolver.hpp"
#include "ark/core/vfs.hpp"
#include "audio_service/fmod_audio_service.hpp"
#include "chart_service/catalog_service.hpp"
#include "chart_service/live_catalog_service.hpp"
#include "game/views.hpp"
#include "gameplay_service/gameplay_context.hpp"
#include "gameplay_service/gameplay_timing_service.hpp"
#include "hook_service/hook_arbitration_service.hpp"
#include "i18n_theme_service/i18n_theme_service.hpp"
#include "input_pipeline/advanced_input_service.hpp"
#include "ipc_service/ipc_jsonrpc.hpp"
#include "mod_discovery/mod_scanner.hpp"
#include "platform_bridge/platform_bridge_service.hpp"
#include "sandbox_service/online_sync_isolator.hpp"
#include "storage_service/mod_storage_service.hpp"
#include "ui_service/cocos_bridge.hpp"
#include "ui_service/scene_lifecycle_port.hpp"
#include "ui_service/touch_router_service.hpp"
#include "ui_service/tween_engine.hpp"
#include "webview_service/webview_service.hpp"

namespace ark::tests {
namespace {

namespace fs = std::filesystem;

fs::path make_temp_dir(const char* tag) {
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const fs::path dir = fs::temp_directory_path() / (std::string("ark_api_ext_") + tag + "_" + std::to_string(stamp));
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir, ec);
    return dir;
}

void write_text_file(const fs::path& p, std::string_view content) {
    std::error_code ec;
    fs::create_directories(p.parent_path(), ec);
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    out.write(content.data(), static_cast<std::streamsize>(content.size()));
}

void write_test_wav_16bit(const fs::path& p, uint32_t sample_rate, uint16_t channels, uint32_t frames) {
    std::error_code ec;
    fs::create_directories(p.parent_path(), ec);
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    const uint32_t data_bytes = frames * channels * 2u;
    const uint32_t riff_size = 36u + data_bytes;
    const uint32_t byte_rate = sample_rate * channels * 2u;
    const uint16_t block_align = static_cast<uint16_t>(channels * 2u);
    auto write_u16 = [&](uint16_t v) { out.write(reinterpret_cast<const char*>(&v), 2); };
    auto write_u32 = [&](uint32_t v) { out.write(reinterpret_cast<const char*>(&v), 4); };

    out.write("RIFF", 4);
    write_u32(riff_size);
    out.write("WAVE", 4);
    out.write("fmt ", 4);
    write_u32(16u);
    write_u16(1u); // PCM
    write_u16(channels);
    write_u32(sample_rate);
    write_u32(byte_rate);
    write_u16(block_align);
    write_u16(16u);
    out.write("data", 4);
    write_u32(data_bytes);

    constexpr double kTwoPi = 6.283185307179586;
    for (uint32_t i = 0; i < frames; ++i) {
        const double env = (i < frames / 2u) ? 0.25 : 0.90;
        const double s = env * std::sin(kTwoPi * 440.0 * static_cast<double>(i) / static_cast<double>(sample_rate));
        const int16_t pcm = static_cast<int16_t>(std::clamp(s, -1.0, 1.0) * 32000.0);
        for (uint16_t ch = 0; ch < channels; ++ch) {
            out.write(reinterpret_cast<const char*>(&pcm), 2);
        }
    }
}

bool has_png_signature_and_dimensions(const fs::path& p, uint32_t expected_w, uint32_t expected_h) {
    std::ifstream in(p, std::ios::binary);
    if (!in) return false;
    std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (bytes.size() < 33u) return false;
    static constexpr uint8_t kSig[8] = {0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A};
    if (std::memcmp(bytes.data(), kSig, 8) != 0) return false;
    if (std::memcmp(bytes.data() + 12, "IHDR", 4) != 0) return false;
    const uint32_t w = (uint32_t(bytes[16]) << 24) | (uint32_t(bytes[17]) << 16) | (uint32_t(bytes[18]) << 8) | bytes[19];
    const uint32_t h = (uint32_t(bytes[20]) << 24) | (uint32_t(bytes[21]) << 16) | (uint32_t(bytes[22]) << 8) | bytes[23];
    if (w != expected_w || h != expected_h) return false;
    static constexpr uint8_t kIend[8] = {'I', 'E', 'N', 'D', 0xAE, 0x42, 0x60, 0x82};
    return std::memcmp(bytes.data() + bytes.size() - 8, kIend, 8) == 0;
}

} // namespace

// -----------------------------------------------------------------------------
// 1. VFS Glob/Prefix/Exact Rewrite Rules, Protected Paths, Anti-Loop & list_assets
// -----------------------------------------------------------------------------
void test_vfs_rewrite_rules_protection_and_list_assets() {
    using namespace ark::core;
    using namespace ark::runtime;

    const fs::path tmp = make_temp_dir("vfs");
    const fs::path custom_bg = tmp / "my_bg.jpg";
    const fs::path custom_track = tmp / "my_track.png";
    const fs::path mounted_dir = tmp / "dir_bg";
    write_text_file(custom_bg, "bg-bytes");
    write_text_file(custom_track, "track-bytes");
    write_text_file(mounted_dir / "custom_one.jpg", "c1");
    write_text_file(mounted_dir / "sub" / "nested.png", "c2");

    VirtualFileSystem vfs(nullptr);

    // Glob matcher unit checks
    ARK_CHECK(VirtualFileSystem::glob_match("img/bg/1080/*.jpg", "img/bg/1080/single_light.jpg"));
    ARK_CHECK(!VirtualFileSystem::glob_match("img/bg/1080/*.jpg", "img/bg/1080/sub/single_light.jpg"));
    ARK_CHECK(VirtualFileSystem::glob_match("img/bg/**/*.jpg", "img/bg/1080/sub/single_light.jpg"));
    ARK_CHECK(VirtualFileSystem::glob_match("img/track_?.png", "img/track_1.png"));
    ARK_CHECK(!VirtualFileSystem::glob_match("img/track_?.png", "img/track_12.png"));

    // Protected paths MUST be refused
    std::string err;
    for (const char* blocked : {"songs/songlist", "songs/packlist", "songs/unlocks", "st3.db", "data/local.sqlite"}) {
        VfsRewriteRuleSpec bad;
        bad.mod_id = "mod.a:theme";
        bad.pattern = blocked;
        bad.target = custom_bg.generic_string();
        ARK_CHECK(vfs.add_rewrite_rule(bad, &err) == 0u);
    }

    // Glob rewrite rule with excludes + scene filter
    VfsRewriteRuleSpec bg_rule;
    bg_rule.mod_id = "mod.a:bg";
    bg_rule.priority = 10;
    bg_rule.match_mode = VfsRewriteMatchMode::Glob;
    bg_rule.pattern = "img/bg/**/*.jpg";
    bg_rule.target = custom_bg.generic_string();
    bg_rule.excludes = {"img/bg/1080/keep_me.jpg"};
    bg_rule.scene_filters = {"GameScene"};
    const uint64_t bg_id = vfs.add_rewrite_rule(bg_rule, &err);
    ARK_CHECK(bg_id != 0u);

    // Scene mismatch -> not applied
    vfs.set_active_scene("SongSelect");
    ARK_CHECK(!vfs.resolve("img/bg/1080/base_light.jpg").has_value());

    // Scene matches -> applied, except excluded path
    vfs.set_active_scene("GameScene");
    auto r1 = vfs.resolve("img/bg/1080/base_light.jpg");
    ARK_CHECK(r1.has_value() && r1->host_path == custom_bg.generic_string());
    ARK_CHECK(!vfs.resolve("img/bg/1080/keep_me.jpg").has_value());

    // Exact file mount beats rewrite rule at equal priority
    ARK_CHECK(vfs.mount_file("mod.b", 10, "img/bg/1080/base_light.jpg", custom_track.generic_string()));
    auto r2 = vfs.resolve("img/bg/1080/base_light.jpg");
    ARK_CHECK(r2.has_value() && r2->host_path == custom_track.generic_string());

    // Virtual alias + anti-loop flag (allow_rewrite_rules = false)
    VfsRewriteRuleSpec alias_rule;
    alias_rule.mod_id = "mod.a:alias";
    alias_rule.priority = 20;
    alias_rule.match_mode = VfsRewriteMatchMode::Prefix;
    alias_rule.pattern = "img/tracks";
    alias_rule.target = "vfs://img/track_dark.png";
    const uint64_t alias_id = vfs.add_rewrite_rule(alias_rule, &err);
    ARK_CHECK(alias_id != 0u);
    auto r_alias = vfs.resolve("img/tracks/light.png", true);
    ARK_CHECK(r_alias.has_value() && r_alias->is_virtual_alias && r_alias->host_path == "img/track_dark.png");
    ARK_CHECK(!vfs.resolve("img/tracks_other.png", true).has_value()); // directory boundary preserved
    ARK_CHECK(!vfs.resolve("img/tracks/light.png", false).has_value()); // anti-loop skips rewrite rules

    // Cross-mod removal rejected; owner removal & scoped clear work
    ARK_CHECK(!vfs.remove_rewrite_rule("mod.other", bg_id));
    ARK_CHECK(vfs.remove_rewrite_rule("mod.a", bg_id));
    ARK_CHECK(vfs.clear_rewrite_scope("mod.a:alias") == 1u);
    ARK_CHECK(vfs.rewrite_rule_count() == 0u);

    // list_assets merges mock APK lister + VFS mounts + ext filter + non-recursive
    ARK_CHECK(vfs.mount_directory("mod.a", 10, "img/bg", mounted_dir.generic_string()));
    vfs.set_apk_asset_lister([](std::string_view, bool, const std::function<bool(std::string_view)>& emit) {
        (void)emit("img/bg/stock_light.jpg");
        (void)emit("img/bg/sub/stock_nested.jpg");
        (void)emit("img/bg/readme.txt");
    });

    VfsListOptions non_rec{};
    non_rec.recursive = false;
    non_rec.extensions = {".jpg"};
    const auto top_jpgs = vfs.list_assets("img/bg", non_rec);
    ARK_CHECK(top_jpgs.size() == 2u);
    ARK_CHECK(std::find(top_jpgs.begin(), top_jpgs.end(), "img/bg/custom_one.jpg") != top_jpgs.end());
    ARK_CHECK(std::find(top_jpgs.begin(), top_jpgs.end(), "img/bg/stock_light.jpg") != top_jpgs.end());

    // Lua binding round-trip
    TestLuaBindings binds;
    binds.vfs = &vfs;
    TestLuaHost lua(binds);
    lua.set_mod_capabilities("demo.vfs", ARK_CAP_VFS_OVERLAY);
    std::string lua_err;
    const std::string script =
        "local id, e = ark.vfs.add_rewrite_rule('bg', 'img/bg/*.jpg', '" + custom_bg.generic_string() +
        "', { priority = 50, match_mode = 'glob', scenes = {'GameScene'} })\n"
        "assert(id and id > 0 and e == nil)\n"
        "local bad_id, bad_e = ark.vfs.add_rewrite_rule('bg', 'songs/songlist', '" + custom_bg.generic_string() + "')\n"
        "assert(bad_id == nil and type(bad_e) == 'string')\n"
        "local assets = ark.vfs.list_assets('img/bg', { recursive = true, ext = {'.jpg', '.png'} })\n"
        "assert(#assets >= 4)\n"
        "assert(ark.vfs.remove_rewrite_rule(id) == true)\n"
        "assert(ark.vfs.clear_rewrite_scope('bg') == 0)\n";
    ARK_CHECK(lua.execute_script("demo.vfs", 10, script, &lua_err));

    std::error_code ec;
    fs::remove_all(tmp, ec);
}

// -----------------------------------------------------------------------------
// 2. Catalog Extended Metadata, resolve_bg_path & Custom Categories
// -----------------------------------------------------------------------------
void test_catalog_extended_metadata_bg_resolution_and_categories() {
    using namespace ark::runtime;

    const std::string songlist_json = R"({
      "songs": [
        {
          "id": "demo_song",
          "title_localized": {"en": "Demo Song", "ja": "デモ曲"},
          "artist": "Composer",
          "bpm": "180",
          "bpm_base": 180.0,
          "set": "demo_pack",
          "side": 1,
          "bg": "single_conflict",
          "bg_inverse": "single_light",
          "bg_daynight": {"day": "day_bg", "night": "night_bg"},
          "source_localized": {"en": "Arcaea"},
          "search_title": {"en": ["demo", "song"]},
          "search_artist": {"en": ["composer"]},
          "remote_dl": true,
          "world_unlock": true,
          "byd_local_unlock": true,
          "no_stream": true,
          "date": 1700000000,
          "version": "5.10",
          "audioPreview": 12000,
          "audioPreviewEnd": 32000,
          "difficulties": [
            {"ratingClass": 2, "rating": 10, "ratingPlus": true, "chartDesigner": "CD", "jacketDesigner": "JD"},
            {
              "ratingClass": 3, "rating": 11, "chartDesigner": "BYD CD", "jacketDesigner": "BYD JD",
              "bg": "byd_special", "bg_inverse": "byd_inv",
              "title_localized": {"en": "Demo BYD"}, "artist": "BYD Artist",
              "jacket_night": "night_jacket", "date": 1710000000, "version": "6.0", "hidden_until": "always"
            }
          ]
        }
      ]
    })";
    const std::string packlist_json = R"({
      "packs": [
        {
          "id": "demo_pack",
          "section": "mainstory",
          "img": "pack_demo.png",
          "cutout_pack_image": true,
          "is_extend_pack": true,
          "plus_character": 5,
          "name_localized": {"en": "Demo Pack"},
          "description_localized": {"en": "Pack Desc"}
        }
      ]
    })";

    CatalogService catalog;
    catalog.set_asset_reader([&](std::string_view p) -> std::optional<std::string> {
        if (p == "songs/songlist") return songlist_json;
        if (p == "songs/packlist") return packlist_json;
        return std::nullopt;
    });
    ARK_CHECK(catalog.reload());

    const auto song = catalog.get_song("demo_song");
    ARK_CHECK(song.has_value());
    ARK_CHECK(song->bg_inverse == "single_light");
    ARK_CHECK(song->bg_day == "day_bg" && song->bg_night == "night_bg");
    ARK_CHECK(song->remote_dl && song->world_unlock && song->byd_local_unlock && song->no_stream);
    ARK_CHECK(song->version == "5.10" && song->date == 1700000000);
    ARK_CHECK(song->source_localized.at("en") == "Arcaea");
    ARK_CHECK(song->search_title.at("en").size() == 2u);
    ARK_CHECK(song->difficulties.size() == 2u);
    ARK_CHECK(song->difficulties[1].bg == "byd_special");
    ARK_CHECK(song->difficulties[1].bg_inverse == "byd_inv");
    ARK_CHECK(song->difficulties[1].artist == "BYD Artist");
    ARK_CHECK(song->difficulties[1].hidden_until == "always");

    const auto pack = catalog.get_pack("demo_pack");
    ARK_CHECK(pack.has_value());
    ARK_CHECK(pack->section == "mainstory" && pack->img == "pack_demo.png");
    ARK_CHECK(pack->cutout_pack_image && pack->is_extend_pack && pack->plus_character == 5);

    // resolve_bg_path precedence
    CatalogBgResolveOptions opts{};
    opts.resolution = "1080";
    ARK_CHECK(catalog.resolve_bg_path("demo_song", 3, opts) == std::optional<std::string>("img/bg/1080/byd_special.jpg"));
    opts.prefer_inverse = true;
    ARK_CHECK(catalog.resolve_bg_path("demo_song", 3, opts) == std::optional<std::string>("img/bg/1080/byd_inv.jpg"));
    opts.prefer_inverse = false;
    opts.night = true;
    ARK_CHECK(catalog.resolve_bg_path("demo_song", 2, opts) == std::optional<std::string>("img/bg/1080/night_bg.jpg"));
    opts.night = false;
    opts.resolution = "720";
    ARK_CHECK(catalog.resolve_bg_path("demo_song", 2, opts) == std::optional<std::string>("img/bg/720/day_bg.jpg"));

    // Custom categories CRUD + ownership + unregister_mod
    std::string err;
    CatalogCustomCategory cat{};
    cat.id = "practice_favs";
    cat.owner_mod_id = "mod.prac";
    cat.title_fallback = "Practice Favorites";
    cat.order = 10;
    cat.accent_color = "#9A7CFF";
    ARK_CHECK(catalog.define_custom_category(cat, &err));
    const auto listed = catalog.list_custom_categories();
    ARK_CHECK(listed.size() == 1u && listed[0].title_localized.at("en") == "Practice Favorites");

    CatalogCustomCategory hijack = cat;
    hijack.owner_mod_id = "mod.other";
    ARK_CHECK(!catalog.define_custom_category(hijack, &err));
    ARK_CHECK(!catalog.remove_custom_category("mod.other", "practice_favs"));
    catalog.unregister_mod("mod.prac");
    ARK_CHECK(catalog.list_custom_categories().empty());
}

// -----------------------------------------------------------------------------
// 3. Multi-Diff LiveCatalogService + Pack Lifecycle (update/move/cover/cascade)
// -----------------------------------------------------------------------------
void test_live_catalog_multi_diff_and_pack_lifecycle() {
    using namespace ark::core;
    using namespace ark::runtime;

    const fs::path tmp = make_temp_dir("live_cat");
    const fs::path song_dir = tmp / "custom_multi";
    const fs::path pack_cover = tmp / "pack_cover.png";
    write_text_file(song_dir / "0.aff", "AudioOffset:0\n-\ntiming(0,120.00,4.00);\n");
    write_text_file(song_dir / "2.aff", "AudioOffset:0\n-\ntiming(0,180.00,4.00);\n");
    write_text_file(song_dir / "3.aff", "AudioOffset:0\n-\ntiming(0,200.00,4.00);\n");
    write_text_file(song_dir / "base.jpg", "jbase");
    write_text_file(song_dir / "3.jpg", "jbyd");
    write_text_file(song_dir / "base.ogg", "abase");
    write_text_file(song_dir / "3.ogg", "abyd");
    write_text_file(song_dir / "preview.ogg", "aprev");
    write_text_file(song_dir / "bg_byd.jpg", "bgbyd");
    write_text_file(pack_cover, "pngbytes");

    VirtualFileSystem vfs(nullptr);
    CatalogService catalog;
    catalog.set_asset_reader([](std::string_view p) -> std::optional<std::string> {
        if (p == "songs/songlist") return R"({"songs":[{"id":"official_sayonara","set":"base","title_localized":{"en":"Official"}}]})";
        if (p == "songs/packlist") return R"({"packs":[{"id":"base","name_localized":{"en":"Arcaea"}}]})";
        return std::nullopt;
    });
    ARK_CHECK(catalog.reload());
    OnlineSyncIsolator isolator;
    LiveCatalogService live(&vfs, &catalog, nullptr, &isolator);
    int song_select_scene = 0;
    int other_scene = 0;
    alignas(8) uint8_t song_list[4096]{};
    live.handle_list_update_post(song_list, nullptr, 2, 0, 0, 0, 0, nullptr, false, 0);
    ARK_CHECK(!live.status().has_active_list_view);
    live.on_song_select_enter(&song_select_scene);
    live.handle_list_update_post(song_list, nullptr, 2, 0, 0, 0, 0, nullptr, false, 0);
    live.on_song_select_exit(&other_scene);
    ARK_CHECK(live.status().has_active_list_view);
    live.on_song_select_exit(&song_select_scene);
    live.handle_list_update_post(song_list, nullptr, 2, 0, 0, 0, 0, nullptr, false, 0);
    ARK_CHECK(!live.status().has_active_list_view);
    live.on_song_select_enter(&other_scene);
    ARK_CHECK(!live.status().has_active_list_view);

    // Regression check: SongListLayer::updateSongList crashes with OOB read if rows > m_cells.size().
    // Verify cell_pool_size() and clamp_list_rows_to_cell_pool() clamp cleanly to m_cells capacity.
    {
        const auto& base_bindings = ark::bindings::ResolvedBindings::baseline();
        const size_t pool_off = base_bindings.live_catalog.song_list_state_handle_offset + sizeof(void*);
        void* fake_cells[3] = {reinterpret_cast<void*>(0x1110), reinterpret_cast<void*>(0x2220),
                               reinterpret_cast<void*>(0x3330)};
        uintptr_t vec_hdr[3] = {reinterpret_cast<uintptr_t>(fake_cells),
                                reinterpret_cast<uintptr_t>(fake_cells + 3),
                                reinterpret_cast<uintptr_t>(fake_cells + 3)};
        std::memcpy(song_list + pool_off, vec_hdr, sizeof(vec_hdr));
        ARK_CHECK(ark::bindings::SongListLayerView(song_list, base_bindings).cell_pool_size() == 3);

        LiveCatalogService::ListRow input_rows[5] = {
            {reinterpret_cast<void*>(0xA001), 2, 0},
            {reinterpret_cast<void*>(0xA002), 2, 0},
            {reinterpret_cast<void*>(0xA003), 2, 0},
            {reinterpret_cast<void*>(0xA004), 2, 0},
            {reinterpret_cast<void*>(0xA005), 2, 0},
        };
        struct {
            LiveCatalogService::ListRow* b;
            LiveCatalogService::ListRow* e;
            LiveCatalogService::ListRow* c;
        } row_vec{input_rows, input_rows + 5, input_rows + 5};
        std::vector<LiveCatalogService::ListRow> clamped;
        ARK_CHECK(live.clamp_list_rows_to_cell_pool(song_list, &row_vec, clamped));
        ARK_CHECK(clamped.size() == 3);
        std::memset(song_list + pool_off, 0, sizeof(vec_hdr));
    }

    std::string err;
    LivePackSpec pack_a{};
    pack_a.owner_mod_id = "mod.mgr";
    pack_a.pack_id = "custom_pack_a";
    pack_a.pack_json = R"({"id":"custom_pack_a","name_localized":{"en":"Pack A"}})";
    pack_a.cover_path = pack_cover.generic_string();
    ARK_CHECK(live.hot_register_pack(pack_a, &err));

    LivePackSpec pack_b{};
    pack_b.owner_mod_id = "mod.mgr";
    pack_b.pack_id = "custom_pack_b";
    pack_b.pack_json = R"({"id":"custom_pack_b","name_localized":{"en":"Pack B"}})";
    ARK_CHECK(live.hot_register_pack(pack_b, &err));

    LiveSongSpec song{};
    song.owner_mod_id = "mod.mgr";
    song.song_id = "custom_multi_song";
    song.pack_id = "custom_pack_a";
    song.directory = song_dir.generic_string();
    song.song_json = R"({"id":"custom_multi_song","set":"custom_pack_a","extra":{"tags":["one","two"]},"title_localized":{"en":"Multi"},"difficulties":[{"ratingClass":0,"rating":3},{"ratingClass":2,"rating":9},{"ratingClass":3,"rating":11}]})";
    song.aff_files = {{0, "0.aff"}, {2, "2.aff"}, {3, "3.aff"}};
    song.jacket_files = {{3, "3.jpg"}};
    song.audio_files = {{3, "3.ogg"}};
    song.background_files = {{3, "bg_byd.jpg"}};
    song.preview_audio_filename = "preview.ogg";
    ARK_CHECK(live.hot_register_song(song, &err));

    TestLuaBindings bindings;
    bindings.catalog = &catalog;
    bindings.live_catalog = &live;
    TestLuaHost lua(bindings);
    ARK_CHECK(lua.execute_script("mod.mgr", 10, R"(
        local read = ark.catalog.read_record_json
        assert(ark.json.decode(read("song", "official_sayonara")).set == "base")
        assert(ark.json.decode(read("pack", "base")).name_localized.en == "Arcaea")
        local song = ark.json.decode(read("song", "custom_multi_song"))
        assert(song.set == "custom_pack_a" and song.extra.tags[2] == "two")
        assert(not read("invalid", "custom_multi_song") and not read("song", "missing"))
    )", &err));

    // Per-difficulty resolution checks
    const auto aff0 = live.resolve_custom_aff_path("custom_multi_song", 0);
    const auto aff3 = live.resolve_custom_aff_path("custom_multi_song", 3);
    const auto jkt2 = live.resolve_custom_jacket_path("custom_multi_song", 2, false);
    const auto jkt3 = live.resolve_custom_jacket_path("custom_multi_song", 3, false);
    const auto aud2 = live.resolve_custom_audio_path("custom_multi_song", 2, false);
    const auto aud3 = live.resolve_custom_audio_path("custom_multi_song", 3, false);
    const auto prev = live.resolve_custom_audio_path("custom_multi_song", 2, true);
    ARK_CHECK(aff0 && aff0->ends_with("/0.aff"));
    ARK_CHECK(aff3 && aff3->ends_with("/3.aff"));
    ARK_CHECK(jkt2 && jkt2->ends_with("/base.jpg"));
    ARK_CHECK(jkt3 && jkt3->ends_with("/3.jpg"));
    ARK_CHECK(aud2 && aud2->ends_with("/base.ogg"));
    ARK_CHECK(aud3 && aud3->ends_with("/3.ogg"));
    ARK_CHECK(prev && prev->ends_with("/preview.ogg"));
    ARK_CHECK(vfs.resolve("songs/custom_multi_song/bg_byd.jpg").has_value());

    // Pack cover & update
    ARK_CHECK(live.set_pack_cover("mod.mgr", "custom_pack_b", pack_cover.generic_string(), &err));
    LivePackUpdateSpec patch{};
    patch.owner_mod_id = "mod.mgr";
    patch.pack_id = "custom_pack_b";
    patch.pack_json = R"({"id":"custom_pack_b","name_localized":{"en":"Pack B Renamed"}})";
    patch.custom_category = std::string("my_cat");
    ARK_CHECK(live.hot_update_pack(patch, &err));

    // Move custom song: official targets refused, custom->custom succeeds
    ARK_CHECK(!live.move_custom_song("mod.mgr", "official_sayonara", "custom_pack_b", &err));
    ARK_CHECK(!live.move_custom_song("mod.mgr", "custom_multi_song", "base", &err));
    ARK_CHECK(live.move_custom_song("mod.mgr", "custom_multi_song", "custom_pack_b", &err));
    ARK_CHECK(live.get_custom_song_pack_id("custom_multi_song") == std::optional<std::string>("custom_pack_b"));

    ARK_CHECK(lua.execute_script("mod.mgr", 10, R"(
        local read = ark.catalog.read_record_json
        local song = ark.json.decode(read("song", "custom_multi_song"))
        assert(song.set == "custom_pack_b" and song.extra.tags[1] == "one")
        assert(ark.json.decode(read("pack", "custom_pack_b")).name_localized.en == "Pack B Renamed")
    )", &err));

    // Unregister non-empty pack refused without cascade_songs, succeeds with cascade_songs
    ARK_CHECK(!live.hot_unregister_pack("mod.mgr", "custom_pack_b", false, &err));
    ARK_CHECK(live.hot_unregister_pack("mod.mgr", "custom_pack_b", true, &err));
    ARK_CHECK(!live.get_custom_song_pack_id("custom_multi_song").has_value());
    ARK_CHECK(lua.execute_script("mod.mgr", 10, R"(
        assert(not ark.catalog.read_record_json("song", "custom_multi_song"))
        assert(not ark.catalog.read_record_json("pack", "custom_pack_b"))
    )", &err));
    ARK_CHECK(live.hot_unregister_pack("mod.mgr", "custom_pack_a", false, &err));

    std::error_code ec;
    fs::remove_all(tmp, ec);
}

// -----------------------------------------------------------------------------
// 4. Platform Image Processing, Placeholder Cover, Toast & Protected Keys
// -----------------------------------------------------------------------------
void test_platform_image_processing_toast_and_key_guard() {
    using namespace ark::runtime;

    const fs::path tmp = make_temp_dir("platform");
    MainThreadDispatcher dispatcher(1);
    PlatformBridgeService bridge((tmp / "store").generic_string(), (tmp / "stage").generic_string(), nullptr, &dispatcher);

    // Toast via JNI dispatch
    std::string seen_toast;
    bool seen_long = false;
    PlatformBridgeService::JniDispatch jni{};
    jni.show_toast = [&](const std::string& msg, bool is_long) {
        seen_toast = msg;
        seen_long = is_long;
    };
    bridge.bind_jni_dispatch(std::move(jni));
    ARK_CHECK(bridge.show_toast("Practice Saved", true));
    ARK_CHECK(seen_toast == "Practice Saved" && seen_long);

    // Render placeholder cover via pure-C++ host fallback -> valid PNG with exact dimensions
    const fs::path placeholder_path = tmp / "stage" / "cover.png";
    PlaceholderCoverSpec cover{};
    cover.dst_path = placeholder_path.generic_string();
    cover.width = 128;
    cover.height = 160;
    cover.title = "Custom Pack";
    ImageProcessResult cover_res{};
    bool cover_called = false;
    const uint64_t r1 = bridge.render_placeholder_cover("mod.p", cover, [&](uint64_t, const ImageProcessResult& r) {
        cover_res = r;
        cover_called = true;
    });
    ARK_CHECK(r1 != 0u);
    bridge.drain_on_main_thread();
    ARK_CHECK(cover_called && cover_res.ok && cover_res.width == 128 && cover_res.height == 160 && cover_res.bytes > 0u);
    ARK_CHECK(has_png_signature_and_dimensions(placeholder_path, 128, 160));

    // Resizing requires a codec backend, even when placeholder rendering is available.
    const fs::path out_small = tmp / "stage" / "resized.png";
    ImageProcessSpec resize{};
    resize.src_path = placeholder_path.generic_string();
    resize.dst_path = out_small.generic_string();
    resize.width = 64;
    resize.height = 64;
    resize.format = "jpeg";
    ImageProcessResult image_result{};
    unsigned image_calls = 0;
    (void)bridge.process_image("mod.p", resize, [&](uint64_t, const ImageProcessResult& r) {
        image_result = r;
        ++image_calls;
    });
    bridge.drain_on_main_thread();
    ARK_CHECK(image_calls == 1 && !image_result.ok && image_result.error.starts_with("UNSUPPORTED"));
    ARK_CHECK(image_result.width == 0 && image_result.height == 0 && image_result.bytes == 0);
    ARK_CHECK(!fs::exists(out_small));

    // Protected hardware keys MUST never be intercepted
    ARK_CHECK(PlatformBridgeService::is_protected_system_key(24));  // VOLUME_UP
    ARK_CHECK(PlatformBridgeService::is_protected_system_key(25));  // VOLUME_DOWN
    ARK_CHECK(PlatformBridgeService::is_protected_system_key(26));  // POWER
    ARK_CHECK(PlatformBridgeService::is_protected_system_key(164)); // VOLUME_MUTE
    ARK_CHECK(!PlatformBridgeService::is_protected_system_key(4));  // BACK
    ARK_CHECK(!PlatformBridgeService::is_protected_system_key(62)); // SPACE

    int key_cb_calls = 0;
    bridge.set_key_event_handler([&](const PlatformKeyEvent&) {
        if (!dispatcher.is_main_thread()) return false;
        ++key_cb_calls;
        return true;
    });
    PlatformKeyEvent vol{};
    vol.key_code = 24;
    vol.key_name = "VOLUME_UP";
    ARK_CHECK(!PlatformBridgeService::dispatch_native_key_event(vol));
    ARK_CHECK(key_cb_calls == 0);

    PlatformKeyEvent back{};
    back.key_code = 4;
    back.key_name = "BACK";
    ARK_CHECK(PlatformBridgeService::dispatch_native_key_event(back));
    ARK_CHECK(key_cb_calls == 1);

    auto window_key = [&] { return PlatformBridgeService::dispatch_native_key_event(back); };
    auto forwarded = std::async(std::launch::async, window_key);
    while (forwarded.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
        dispatcher.drain();
        std::this_thread::yield();
    }
    ARK_CHECK(forwarded.get() && key_cb_calls == 2);
    ARK_CHECK(dispatcher.post([] {}) != 0);
    ARK_CHECK(!std::async(std::launch::async, window_key).get());
    ARK_CHECK(dispatcher.drain() == 1 && key_cb_calls == 2);
    auto expired = std::async(std::launch::async, window_key);
    ARK_CHECK(!expired.get());
    dispatcher.drain();
    ARK_CHECK(key_cb_calls == 2);

    std::error_code ec;
    fs::remove_all(tmp, ec);
}

// -----------------------------------------------------------------------------
// 5. Input Block, Key Routing, Persistent Overlays, Toast & Interactive Slider
// -----------------------------------------------------------------------------
void test_input_block_key_routing_persistent_overlay_and_slider() {
    using namespace ark::core;
    using namespace ark::runtime;

    auto ops = std::make_unique<MockNodeOps>();
    MockNodeOps* ops_raw = ops.get();
    MockNode* scene_a = ops_raw->alloc_node("SongSelect");
    MockNode* scene_b = ops_raw->alloc_node("GameScene");
    scene_a->ignore_anchor = true;
    scene_b->ignore_anchor = true;
    CocosBridge ui(std::move(ops));

    DummyBinaryImage img;
    RttiResolver rtti(img);
    WritableVTableHookBackend backend;
    NativeHookRegistry hooks(&img, &backend);
    TouchRouterService tr(rtti, hooks, &ui);

    // Mock IPlatformInputPort tracking window input blocks
    struct MockPlatformInput final : IPlatformInputPort {
        bool bt = false, bb = false, bk = false;
        KeyEventHandler handler;
        bool set_window_input_block(bool t, bool b, bool k) override { bt = t; bb = b; bk = k; return true; }
        void set_key_event_handler(KeyEventHandler h) override { handler = std::move(h); }
    } plat;
    tr.bind_platform_input(&plat);

    // Persistent overlay survives scene_a -> scene_b transition and obeys scene filters
    const ArkNodeHandle root_a = ui.register_scene_root(scene_a, "SongSelect");
    ui.on_scene_entered(scene_a, root_a, "SongSelect");
    const ArkNodeHandle ov = ui.create_persistent_overlay("mod.hud", "practice_bar", 9100, false, {"GameScene"}, true);
    ARK_CHECK(ov != kInvalidNodeHandle && ui.is_persistent_node(ov));
    ARK_CHECK(ui.is_visible(ov) == std::optional<bool>(false)); // hidden on SongSelect

    // Create toast banner on active scene
    const ArkNodeHandle toast_h = ui.create_toast_banner("mod.hud", "Saved!", false, kInvalidNodeHandle);
    ARK_CHECK(toast_h != kInvalidNodeHandle && ui.is_valid(toast_h));

    // Scene transition: scene_a exits & cleans up, scene_b enters -> persistent overlay survives and becomes visible!
    ui.on_scene_will_exit(scene_a);
    (void)ui.cleanup_scene(scene_a, true);
    ARK_CHECK(ui.is_valid(ov));      // persistent node survived!
    ARK_CHECK(!ui.is_valid(toast_h)); // non-persistent toast cleaned up!

    const ArkNodeHandle root_b = ui.register_scene_root(scene_b, "GameScene");
    ui.on_scene_entered(scene_b, root_b, "GameScene");
    ARK_CHECK(ui.is_valid(ov));
    ARK_CHECK(ui.is_visible(ov) == std::optional<bool>(true));
    ARK_CHECK(ui.set_persistent_overlay_scene_list("mod.hud", "practice_bar", {"all"}));

    // Slider creation + TouchRouter drag step snapping
    SliderSpec sl{};
    sl.x = 200.0f;
    sl.y = 100.0f;
    sl.width = 200.0f; // spans [100..300]
    sl.height = 30.0f;
    sl.min_value = 0.0f;
    sl.max_value = 100.0f;
    sl.initial_value = 20.0f;
    sl.step = 10.0f;
    const ArkNodeHandle slider_h = ui.create_slider("mod.hud", root_b, sl);
    ARK_CHECK(slider_h != kInvalidNodeHandle);
    ARK_CHECK(ui.get_slider_value(slider_h).has_value() && std::fabs(*ui.get_slider_value(slider_h) - 20.0f) < 0.01f);

    float last_val = -1.0f;
    int last_phase = -1;
    const uint64_t drag_id = tr.bind_slider("mod.hud", slider_h, {sl.x, sl.y, sl.width, sl.height}, false,
                                            [&](float v, int ph) { last_val = v; last_phase = ph; });
    ARK_CHECK(drag_id != 0u);
    ARK_CHECK(tr.dispatch_design_touch(0, 250.0f, 100.0f)); // 75% across [100..300] -> 75 -> snaps to 80
    ARK_CHECK(last_phase == 0 && std::fabs(last_val - 80.0f) < 0.01f);
    ARK_CHECK(tr.dispatch_design_touch(3, 0.0f, 0.0f));
    ARK_CHECK(last_phase == 3 && std::fabs(last_val - 80.0f) < 0.01f);

    // Modal allow_nodes + on_back_key
    bool allowed_clicked = false;
    bool blocked_clicked = false;
    const ArkNodeHandle btn_allow = ui.create_draw_node("mod.hud", root_b, 50);
    const ArkNodeHandle btn_block = ui.create_draw_node("mod.hud", root_b, 50);
    ui.set_position(btn_allow, 400.0f, 300.0f);
    ui.set_content_size(btn_allow, 80.0f, 40.0f);
    ui.set_position(btn_block, 600.0f, 300.0f);
    ui.set_content_size(btn_block, 80.0f, 40.0f);
    (void)tr.register_button("mod.hud", scene_b, btn_allow, {400.0f, 300.0f, 80.0f, 40.0f}, false,
                             [&]() { allowed_clicked = true; });
    (void)tr.register_button("mod.hud", scene_b, btn_block, {600.0f, 300.0f, 80.0f, 40.0f}, false,
                             [&]() { blocked_clicked = true; });

    bool modal_back_fired = false;
    ModalOptions mopts{};
    mopts.owner_mod_id = "mod.hud";
    mopts.owner_scene = scene_b;
    mopts.block_back_key = true;
    mopts.allow_nodes = {btn_allow};
    mopts.on_back_key = [&]() { modal_back_fired = true; };
    tr.push_modal_ex("settings_modal", std::move(mopts));

    ARK_CHECK(tr.dispatch_design_touch(0, 600.0f, 300.0f));
    ARK_CHECK(tr.dispatch_design_touch(2, 600.0f, 300.0f));
    ARK_CHECK(!blocked_clicked);

    ARK_CHECK(tr.dispatch_design_touch(0, 400.0f, 300.0f));
    ARK_CHECK(tr.dispatch_design_touch(3, 400.0f, 300.0f));
    ARK_CHECK(!allowed_clicked);
    ARK_CHECK(tr.dispatch_design_touch(0, 400.0f, 300.0f));
    ARK_CHECK(tr.dispatch_design_touch(2, 400.0f, 300.0f));
    ARK_CHECK(allowed_clicked);

    // Key listener priority + scene filter + modal back key + protected volume bypass
    tr.set_active_scene("GameScene");
    std::vector<int> key_order;
    (void)tr.register_key_listener("mod.hud", [&](const PlatformKeyEvent&) { key_order.push_back(1); return false; }, 10, {"GameScene"});
    (void)tr.register_key_listener("mod.hud", [&](const PlatformKeyEvent&) { key_order.push_back(2); return false; }, 50, {"GameScene"});
    (void)tr.register_key_listener("mod.hud", [&](const PlatformKeyEvent&) { key_order.push_back(3); return true; }, 100, {"SongSelect"});

    PlatformKeyEvent back_ev{};
    back_ev.key_code = 4;
    back_ev.key_name = "BACK";
    back_ev.action = 0;
    ARK_CHECK(tr.dispatch_key_event(back_ev));
    ARK_CHECK(key_order.size() == 2u && key_order[0] == 2 && key_order[1] == 1);
    ARK_CHECK(modal_back_fired);

    PlatformKeyEvent vol_ev{};
    vol_ev.key_code = 25;
    vol_ev.key_name = "VOLUME_DOWN";
    ARK_CHECK(!tr.dispatch_key_event(vol_ev));

    // Per-mod game input block syncs to IPlatformInputPort and respects allow_ui_overlays
    tr.pop_modal("settings_modal");
    GameInputBlockOptions ib{};
    ib.block_touch = true;
    ib.block_back_key = true;
    ib.block_keyboard = true;
    ib.allow_ui_overlays = false;
    ARK_CHECK(tr.set_game_input_blocked("mod.hud", true, ib));
    ARK_CHECK(tr.is_game_input_blocked() && plat.bt && plat.bb && plat.bk);
    allowed_clicked = false;
    ARK_CHECK(tr.dispatch_design_touch(0, 400.0f, 300.0f));
    ARK_CHECK(tr.dispatch_design_touch(2, 400.0f, 300.0f));
    ARK_CHECK(!allowed_clicked); // blocked when allow_ui_overlays == false
    ARK_CHECK(tr.set_game_input_blocked("mod.hud", false, ib));
    ARK_CHECK(!tr.is_game_input_blocked() && !plat.bt && !plat.bb && !plat.bk);
}

// -----------------------------------------------------------------------------
// 6. Audio Dual-Stage Pitch DSP, Async Waveform Extractor + LRU & BGM Override
// -----------------------------------------------------------------------------
void test_audio_dual_pitch_dsp_waveform_and_bgm_override() {
    using namespace ark::runtime;

    // Pure math check for dual-stage PitchShift DSP cascade below 0.5x
    float s1 = 1.0f, s2 = 1.0f;
    ARK_CHECK(FmodAudioService::compute_pitch_dsp_stages(1.0f, s1, s2) == 0);
    ARK_CHECK(FmodAudioService::compute_pitch_dsp_stages(0.75f, s1, s2) == 1);
    ARK_CHECK(std::fabs(s1 - (1.0f / 0.75f)) < 0.001f);
    ARK_CHECK(FmodAudioService::compute_pitch_dsp_stages(0.25f, s1, s2) == 2);
    ARK_CHECK(std::fabs(s1 - 2.0f) < 0.001f && std::fabs(s2 - 2.0f) < 0.001f);
    ARK_CHECK(std::fabs(s1 * s2 - 4.0f) < 0.001f);

    // Mock FMOD dual-stage DSP attach/downgrade/detach
    struct MockDsp { float pitch = 1.0f; bool attached = false; bool released = false; };
    static std::vector<std::unique_ptr<MockDsp>> g_dsps;
    g_dsps.clear();
    static int g_mock_sys = 1;

    MockFmodChannel ch{};
    MockFmodGroup grp{&ch};
    FmodApiTable api = make_mock_fmod_api();
    api.channel_get_system_object = [](void*, void** sys) -> int { *sys = &g_mock_sys; return 0; };
    api.system_create_dsp_by_type = [](void*, int, void** dsp) -> int {
        g_dsps.push_back(std::make_unique<MockDsp>());
        *dsp = g_dsps.back().get();
        return 0;
    };
    api.channel_add_dsp = [](void*, int, void* dsp) -> int { static_cast<MockDsp*>(dsp)->attached = true; return 0; };
    api.channel_remove_dsp = [](void*, void* dsp) -> int { static_cast<MockDsp*>(dsp)->attached = false; return 0; };
    api.dsp_set_parameter_float = [](void* dsp, int, float v) -> int { static_cast<MockDsp*>(dsp)->pitch = v; return 0; };
    api.dsp_release = [](void* dsp) -> int { static_cast<MockDsp*>(dsp)->released = true; return 0; };

    MainThreadDispatcher dispatcher(1);
    FmodAudioService audio;
    audio.bind_main_thread(&dispatcher);
    audio.bind_api_table(api);
    audio.set_pitch_preserve(true);
    ARK_CHECK(audio.set_rate(&grp, 0.25f));
    ARK_CHECK(g_dsps.size() == 2u && g_dsps[0]->attached && g_dsps[1]->attached);
    ARK_CHECK(std::fabs(g_dsps[0]->pitch - 2.0f) < 0.01f && std::fabs(g_dsps[1]->pitch - 2.0f) < 0.01f);

    // Upgrading rate to 0.75x must cleanly detach stage 2 DSP
    ARK_CHECK(audio.set_rate(&grp, 0.75f));
    ARK_CHECK(g_dsps[0]->attached && !g_dsps[1]->attached && g_dsps[1]->released);

    // Disabling pitch_preserve must detach stage 1 DSP too
    audio.set_pitch_preserve(false);
    ARK_CHECK(audio.set_rate(&grp, 0.80f));
    ARK_CHECK(!g_dsps[0]->attached && g_dsps[0]->released);
    g_dsps.clear();

    // Async WAV waveform extraction + LRU cache hit
    const fs::path tmp = make_temp_dir("audio");
    const fs::path wav_path = tmp / "tone.wav";
    write_test_wav_16bit(wav_path, 44100u, 2u, 44100u); // 1 second stereo 16-bit PCM

    WaveformRequest req{};
    req.resolved_path = wav_path.generic_string();
    req.bins = 32;
    req.rms_mode = false;

    WaveformResult r1{};
    bool done1 = false;
    ARK_CHECK(dispatcher.post([] {}) != 0);
    ARK_CHECK(audio.extract_waveform("mod.prac", req, [&](uint64_t, const WaveformResult& r) { r1 = r; done1 = true; }) != 0u);
    for (int i = 0; i < 200 && dispatcher.pending_count() < 2; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    ARK_CHECK(dispatcher.pending_count() == 2);
    ARK_CHECK(dispatcher.drain() == 1 && !done1);
    ARK_CHECK(dispatcher.drain() == 1 && dispatcher.pending_count() == 0);
    ARK_CHECK(done1 && r1.ok && !r1.cache_hit);
    ARK_CHECK(r1.bins.size() == 32u && r1.sample_rate == 44100 && r1.channels == 2);
    ARK_CHECK(r1.duration_ms >= 990 && r1.duration_ms <= 1010);
    // Second half of WAV has higher amplitude than first half
    ARK_CHECK(r1.bins[24] > r1.bins[4] && r1.bins[24] > 0.7f);

    // Second identical request hits LRU cache immediately
    WaveformResult r2{};
    bool done2 = false;
    ARK_CHECK(dispatcher.post([] {}) != 0);
    ARK_CHECK(audio.extract_waveform("mod.prac", req, [&](uint64_t, const WaveformResult& r) { r2 = r; done2 = true; }) != 0u);
    ARK_CHECK(dispatcher.pending_count() == 2);
    ARK_CHECK(dispatcher.drain() == 1 && !done2);
    ARK_CHECK(dispatcher.drain() == 1 && dispatcher.pending_count() == 0);
    ARK_CHECK(done2 && r2.ok && r2.cache_hit && r2.bins.size() == 32u);

    // BGM source override matching (exact difficulty beats wildcard -1)
    audio.set_desired_song_rate(0.5f);
    ARK_CHECK(audio.set_bgm_source_override("mod.prac", "testify", -1, 0.5f, "/cache/testify_base_050.ogg"));
    ARK_CHECK(audio.set_bgm_source_override("mod.prac", "testify", 3, 0.5f, "/cache/testify_byd_050.ogg"));
    ARK_CHECK(audio.find_bgm_source_override("testify", 2, 0.5f) == std::optional<std::string>("/cache/testify_base_050.ogg"));
    ARK_CHECK(audio.find_bgm_source_override("testify", 3, 0.5f) == std::optional<std::string>("/cache/testify_byd_050.ogg"));
    ARK_CHECK(audio.resolve_bgm_override_for_path("songs/testify/3.ogg") == "/cache/testify_byd_050.ogg");
    ARK_CHECK(audio.resolve_bgm_override_for_path("songs/testify/preview.ogg").empty());
    ARK_CHECK(!audio.register_bgm_source_override("mod.prac", "testify", 3, 0.5f, {}));
    audio.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
    ARK_CHECK(audio.register_bgm_source_override("mod.prac", "testify", 3, 0.5f, {}));
    ARK_CHECK(audio.find_bgm_source_override("testify", 3, 0.5f) ==
              std::optional<std::string>("/cache/testify_base_050.ogg"));

    std::error_code ec;
    fs::remove_all(tmp, ec);
}

// -----------------------------------------------------------------------------
// 7. Gameplay Timing Policy, Segment Lead-In Math & Dynamic Autoplay Window
// -----------------------------------------------------------------------------
void test_gameplay_timing_policy_segment_lead_and_autoplay_window() {
    using namespace ark::runtime;

    // Playback-rate device offset scaling: aff + round(device * rate)
    ARK_CHECK(GameplayTimingService::compute_scaled_timeline_offset(100, 180, 0.5f, true) == 140);
    ARK_CHECK(GameplayTimingService::compute_scaled_timeline_offset(100, 180, 1.5f, true) == 220);
    ARK_CHECK(GameplayTimingService::compute_scaled_timeline_offset(100, 180, 0.5f, false) == 180);

    // Smooth audio sync deadband (<=12ms), throttle (<32ms), smooth step [2..24], hard-anchor (>=180ms)
    ARK_CHECK(GameplayTimingService::compute_smooth_sync_correction(10, 50, true) == 0);
    ARK_CHECK(GameplayTimingService::compute_smooth_sync_correction(-12, 50, true) == 0);
    ARK_CHECK(GameplayTimingService::compute_smooth_sync_correction(40, 10, true) == 0);
    ARK_CHECK(GameplayTimingService::compute_smooth_sync_correction(40, 40, true) == 10);
    ARK_CHECK(GameplayTimingService::compute_smooth_sync_correction(-120, 40, true) == -24);
    ARK_CHECK(GameplayTimingService::compute_smooth_sync_correction(200, 10, true) == 200);
    ARK_CHECK(GameplayTimingService::compute_smooth_sync_correction(40, 40, false) == 0);

    // Segment lead-in scales wall-clock lead_real_ms by clock_rate
    ARK_CHECK(GameplayContext::compute_segment_lead_start_ms(10000, 2000, 0.5f) == 9000);
    ARK_CHECK(GameplayContext::compute_segment_lead_start_ms(10000, 2000, 1.5f) == 7000);
    ARK_CHECK(GameplayContext::compute_segment_lead_start_ms(500, 2000, 1.0f, -3000) == -1500);

    // Autoplay dynamic window scales with frame dt and playback rate within [35..160]ms
    const int32_t w_normal = AdvancedInputService::compute_autoplay_window_ms(16, 1.0f);
    const int32_t w_fast = AdvancedInputService::compute_autoplay_window_ms(16, 2.0f);
    const int32_t w_spike = AdvancedInputService::compute_autoplay_window_ms(80, 2.0f);
    ARK_CHECK(w_normal >= 35 && w_normal <= 60);
    ARK_CHECK(w_fast > w_normal);
    ARK_CHECK(w_spike == 160);
}

void test_platform_terminal_delivery_and_shutdown() {
    using namespace ark::runtime;
    const auto tmp = make_temp_dir("platform_shutdown");
    MainThreadDispatcher dispatcher(1);
    int calls = 0;
    {
        PlatformBridgeService bridge((tmp / "store").string(), (tmp / "stage").string(), nullptr, &dispatcher);
        ARK_CHECK(dispatcher.post([] {}) != 0);
        auto callback = [&](uint64_t, bool, const std::string&) { ++calls; };
        // The host fallback posts a terminal event synchronously into the full queue.
        auto id = bridge.show_alert("demo", "title", "text", "OK", callback);
        ARK_CHECK(id != 0);
        bridge.post_dialog_result(id, true, "duplicate");
        ARK_CHECK(dispatcher.drain() == 1 && calls == 0);
        ARK_CHECK(dispatcher.drain() == 1 && calls == 1);
        ARK_CHECK(bridge.status().pending_requests == 0);
        bool released = false;
        auto subscription = std::shared_ptr<void>(nullptr, [&](void*) {
            released = bridge.status().pending_requests == 0;
        });
        const auto pending = bridge.show_alert("demo", "title", "text", "OK",
            [&, subscription = std::move(subscription)](auto, auto, const auto&) { ++calls; });
        ARK_CHECK(pending != 0);
        bridge.unregister_mod("demo");
        ARK_CHECK(released);
        dispatcher.drain();
        ARK_CHECK(calls == 1 && bridge.status().pending_requests == 0);
        bridge.shutdown();
        ARK_CHECK(bridge.status().pending_requests == 0);
        ARK_CHECK(bridge.show_alert("demo", "title", "text", "OK", callback) == 0);
    }
    dispatcher.drain();
    ARK_CHECK(calls == 1);
    fs::remove_all(tmp);
}

void test_platform_late_results_after_rebind() {
    using namespace ark::runtime;
    using Bridge = PlatformBridgeService;
    const auto tmp = make_temp_dir("platform_rebind");
    MainThreadDispatcher dispatcher;
    Bridge::JniDispatch jni{};
    jni.show_alert = [](auto, const auto&, const auto&, const auto&) {};
    std::vector<std::string> delivered;
    auto request = [&](Bridge& service) {
        return service.show_alert("demo", "title", "text", "OK",
            [&](uint64_t, bool, const std::string& value) { delivered.push_back(value); });
    };
    uint64_t stale = 0;
    {
        Bridge first((tmp / "store").string(), (tmp / "stage").string(), nullptr, &dispatcher);
        first.bind_jni_dispatch(jni);
        stale = request(first);
        ARK_CHECK(stale != 0);
    }
    ARK_CHECK(!Bridge::acquire_callback_target());
    Bridge second((tmp / "store").string(), (tmp / "stage").string(), nullptr, &dispatcher);
    second.bind_jni_dispatch(jni);
    dispatcher.begin_mod_generation("demo");
    const auto previous = request(second);
    ARK_CHECK(previous != 0 && previous != stale);
    dispatcher.end_mod_generation("demo");
    second.unregister_mod("demo");
    dispatcher.begin_mod_generation("demo");
    const auto current = request(second);
    ARK_CHECK(current != 0);
    {
        auto target = Bridge::acquire_callback_target();
        ARK_CHECK(target);
        target->post_dialog_result(stale, true, "old service");
        target->post_dialog_result(previous, true, "old mod");
        target->post_dialog_result(current, true, "current");
    }
    dispatcher.drain();
    ARK_CHECK(delivered == std::vector<std::string>{"current"});
    ARK_CHECK(second.status().pending_requests == 0);
    fs::remove_all(tmp);
}

void test_platform_shutdown_joins_update_worker() {
    using namespace ark::runtime;
    using Bridge = PlatformBridgeService;
    const auto tmp = make_temp_dir("platform_worker");
    MainThreadDispatcher dispatcher;
    std::promise<void> started, callback_released;
    auto running = started.get_future();
    auto released = callback_released.get_future();
    bool finished = false;
    int calls = 0;
    Bridge bridge((tmp / "store").string(), (tmp / "stage").string(), nullptr, &dispatcher, {},
        [&](const std::string&, const Bridge::UpdateProgress& progress) -> Bridge::UpdateResult {
            started.set_value();
            // A timeout only bounds a regression where shutdown joins before releasing callbacks.
            if (released.wait_for(std::chrono::seconds(10)) != std::future_status::ready)
                return {false, {}, "callback still retained"};
            progress(100, "late progress");
            finished = true;
            return {true, {}, "late completion"};
        });
    auto lifetime = std::shared_ptr<void>(nullptr, [&](void*) { callback_released.set_value(); });
    const auto id = bridge.repackage_and_install_update("demo", "{}", {},
        [&, lifetime = std::move(lifetime)](auto, auto, const auto&, const auto&) { ++calls; });
    ARK_CHECK(id != 0);
    ARK_CHECK(running.wait_for(std::chrono::seconds(10)) == std::future_status::ready);
    bridge.shutdown();
    ARK_CHECK(finished && bridge.status().pending_requests == 0);
    ARK_CHECK(dispatcher.drain() == 0 && calls == 0);
    fs::remove_all(tmp);
}

void test_e3_store_watch_asset_describe_invalidation_and_theme_6k_restore() {
    using namespace ark::core;
    using namespace ark::runtime;

    const fs::path tmp = make_temp_dir("e3_resources");
    const fs::path store_root = tmp / "store";
    const fs::path stage_root = tmp / "stage";
    const fs::path data_root = tmp / "mod_data";
    const fs::path outside_dir = tmp / "forbidden_outside";
    std::error_code ec;
    fs::create_directories(store_root, ec);
    fs::create_directories(stage_root, ec);
    fs::create_directories(data_root, ec);
    fs::create_directories(outside_dir, ec);

    struct MockScenesPort final : ISceneLifecyclePort {
        int texture_purges = 0;
        ArkNodeHandle create_and_present_custom_scene(std::string_view, bool, void**) override {
            return kInvalidNodeHandle;
        }
        bool dismiss_custom_scene(ArkNodeHandle, bool) override { return false; }
        bool can_return_to_start_scene() const noexcept override { return false; }
        bool return_to_start_scene() override { return false; }
        bool purge_texture_cache() override {
            ++texture_purges;
            return true;
        }
    };

    MainThreadDispatcher dispatcher;
    VirtualFileSystem vfs(nullptr);
    MockScenesPort mock_scenes;
    ModStorageService storage(data_root.generic_string());
    PlatformBridgeService bridge(store_root.generic_string(), stage_root.generic_string(),
                                 nullptr, &dispatcher, tmp.generic_string());
    I18nThemeService theme_svc(&vfs, nullptr, nullptr, nullptr, nullptr);
    theme_svc.set_texture_cache_invalidator([&]() { return mock_scenes.purge_texture_cache(); });

    // Prepare custom cover + theme textures (4K track, 6K extra lanes, judgeline, background)
    const fs::path mod_a_dir = fs::path(storage.mod_files_root("mod.a"));
    const fs::path mod_b_dir = fs::path(storage.mod_files_root("mod.b"));
    const fs::path cover_file = mod_a_dir / "pack_cover.png";
    const fs::path track_4k = mod_a_dir / "track.png";
    const fs::path track_6k_l = mod_a_dir / "track_extra_l.png";
    const fs::path track_6k_r = mod_a_dir / "track_extra_r.png";
    const fs::path judgeline = mod_a_dir / "judgeline.png";
    const fs::path bg_file = mod_a_dir / "bg_theme.jpg";
    const fs::path mod_b_secret = mod_b_dir / "secret.png";
    write_text_file(cover_file, "cover-v1");
    write_text_file(track_4k, "track-4k-v1");
    write_text_file(track_6k_l, "track-6k-left");
    write_text_file(track_6k_r, "track-6k-right");
    write_text_file(judgeline, "judgeline-custom");
    write_text_file(bg_file, "bg-custom");
    write_text_file(mod_b_secret, "mod-b-private");

    TestLuaBindings bindings{};
    bindings.vfs = &vfs;
    bindings.platform_bridge = &bridge;
    bindings.storage = &storage;
    bindings.i18n_theme = &theme_svc;
    TestLuaHost lua(bindings);
    lua.provide_service<ISceneLifecyclePort>(&mock_scenes);

    const uint32_t caps = static_cast<uint32_t>(
        ARK_CAP_VFS_OVERLAY | ARK_CAP_FILE_IMPORT | ARK_CAP_HUD_OVERLAY | ARK_CAP_PLATFORM_UI);
    lua.set_mod_capabilities("mod.a", caps);
    lua.set_mod_capabilities("mod.b", caps);

    // 1. Authorized store watch: coalesced external changes, authorization denial, hot-reload dedupe, unload cleanup
    std::string err;
    ARK_CHECK(lua.execute_script("mod.a", 0, (
        "watch_events = {}\n"
        "-- Outside-scope and cross-mod namespace watch must be rejected\n"
        "local bad1, e1 = ark.platform.watch_store({ path = [[" + outside_dir.generic_string() + "]] }, function() end)\n"
        "assert(bad1 == nil and type(e1) == 'string')\n"
        "local bad2, e2 = ark.platform.watch_store({ namespace = 'mod.b' }, function() end)\n"
        "assert(bad2 == nil and type(e2) == 'string')\n"
        "-- Register authorized watch on mod.a private data dir; re-registering same key deduplicates (hot-reload safe)\n"
        "w1 = assert(ark.platform.watch_store({ key = 'songs_dir', path = [[" + mod_a_dir.generic_string() + "]], poll_interval_ms = 100 }, function(ev)\n"
        "    watch_events[#watch_events + 1] = ev\n"
        "end))\n"
        "w2 = assert(ark.platform.watch_store({ key = 'songs_dir', path = [[" + mod_a_dir.generic_string() + "]], poll_interval_ms = 100 }, function(ev)\n"
        "    watch_events[#watch_events + 1] = ev\n"
        "end))\n"
        "assert(w2 ~= w1)\n"
    ), &err));
    ARK_CHECK(err.empty());
    ARK_CHECK(bridge.active_store_watch_count("mod.a") == 1u);

    // No spurious initial events on idle poll
    ARK_CHECK(bridge.poll_store_watches("mod.a") == 0u);
    dispatcher.drain();

    // Perform multiple external filesystem changes before a single coalesced poll
    write_text_file(mod_a_dir / "ext_added_1.aff", "AudioOffset:0\n-\n");
    write_text_file(mod_a_dir / "ext_added_2.json", "{\"id\":\"s1\"}");
    write_text_file(cover_file, "cover-v2-longer-payload");
    std::error_code rm_ec;
    fs::remove(bg_file, rm_ec);

    // Tick past poll_interval_ms (100ms) -> delivers exactly ONE coalesced batch event
    bridge.tick_store_watches(0.15f);
    dispatcher.drain();

    ARK_CHECK(lua.execute_script("mod.a", 0, R"LUA(
        assert(#watch_events == 1, "expected 1 coalesced watch batch, got " .. tostring(#watch_events))
        local ev = watch_events[1]
        assert(ev.key == "songs_dir" and ev.scope_kind == "mod_data")
        assert(#ev.added == 2, "expected 2 added files, got " .. tostring(#ev.added))
        assert(ev.added[1] == "ext_added_1.aff" and ev.added[2] == "ext_added_2.json")
        assert(#ev.modified == 1 and ev.modified[1] == "pack_cover.png")
        assert(#ev.removed == 1 and ev.removed[1] == "bg_theme.jpg")
        -- Must expose ONLY relative paths (never leak absolute host root)
        assert(ev.added[1]:sub(1, 1) ~= "/" and not ev.added[1]:find(":", 1, true))
    )LUA", &err));
    ARK_CHECK(err.empty());

    // Unload mod.a -> watch automatically removed; further external edits fire ZERO callbacks
    bridge.unregister_mod("mod.a");
    ARK_CHECK(bridge.active_store_watch_count("mod.a") == 0u);
    write_text_file(mod_a_dir / "after_unload.txt", "ignored");
    bridge.tick_store_watches(0.20f);
    dispatcher.drain();
    ARK_CHECK(lua.execute_script("mod.a", 0, "assert(#watch_events == 1)", &err));
    ARK_CHECK(err.empty());

    // 2. vfs.describe_asset authorization filtering + cover refresh via vfs.invalidate_scope
    write_text_file(bg_file, "bg-custom-restored");
    ARK_CHECK(lua.execute_script("mod.b", 0, (
        "assert(ark.vfs.mount_file_scoped('private_skin', 'img/modb_only.png', [[" + mod_b_secret.generic_string() + "]]))\n"
        "local own = assert(ark.vfs.describe_asset('img/modb_only.png'))\n"
        "assert(own.exists == true and own.source == 'exact_file' and own.owned_by_caller == true and own.authorized == true)\n"
        "assert(own.scope == 'private_skin' and own.host_path == [[" + mod_b_secret.generic_string() + "]])\n"
    ), &err));
    ARK_CHECK(err.empty());

    ARK_CHECK(lua.execute_script("mod.a", 0, (
        "-- mod.a querying mod.b's private overlay must NOT leak mod.b's host_path or owner\n"
        "local other = assert(ark.vfs.describe_asset('img/modb_only.png'))\n"
        "assert(other.exists == true and other.is_override == true)\n"
        "assert(other.owned_by_caller == false and other.authorized == false)\n"
        "assert(other.host_path == nil and other.owner_mod_id == nil)\n"
        "-- Cover mount, external refresh, and scoped cache invalidation\n"
        "assert(ark.vfs.mount_file_scoped('covers', 'img/packs/pack_x.png', [[" + cover_file.generic_string() + "]]))\n"
        "d1 = assert(ark.vfs.describe_asset('img/packs/pack_x.png'))\n"
        "assert(d1.exists == true and d1.authorized == true and d1.size_bytes == " + std::to_string(std::string("cover-v2-longer-payload").size()) + ")\n"
    ), &err));
    ARK_CHECK(err.empty());

    const int purges_before = mock_scenes.texture_purges;
    write_text_file(cover_file, "cover-v3-refreshed-texture-data-bytes");
    ARK_CHECK(lua.execute_script("mod.a", 0, R"LUA(
        local inv = assert(ark.vfs.invalidate_scope("covers", { purge_textures = true }))
        assert(inv.ok == true and inv.texture_cache_purged == true and inv.mount_generation > d1.mount_generation)
        local d2 = assert(ark.vfs.describe_asset("img/packs/pack_x.png"))
        assert(d2.size_bytes > d1.size_bytes)
        -- Unmount only the covers scope via invalidate_scope
        local inv2 = assert(ark.vfs.invalidate_scope("covers", { unmount = true, purge_textures = true }))
        assert(inv2.ok == true and inv2.removed_entries >= 1)
        local d3 = assert(ark.vfs.describe_asset("img/packs/pack_x.png"))
        assert(d3.exists == false and d3.source == "missing")
    )LUA", &err));
    ARK_CHECK(err.empty());
    ARK_CHECK(mock_scenes.texture_purges >= purges_before + 2);

    // 3. Theme activation + restore synchronizing 4K track, 6K extra lanes, judgement line, rewrite rules & TextureCache
    const int purges_before_theme = mock_scenes.texture_purges;
    ARK_CHECK(lua.execute_script("mod.a", 0, (
        "assert(ark.theme.register('neon_6k', {\n"
        "    name = 'Neon 6K',\n"
        "    assets = {\n"
        "        ['img/track.png'] = [[" + track_4k.generic_string() + "]],\n"
        "        ['img/track_extra_l.png'] = [[" + track_6k_l.generic_string() + "]],\n"
        "        ['img/track_extra_r.png'] = [[" + track_6k_r.generic_string() + "]],\n"
        "        ['img/judgeline.png'] = [[" + judgeline.generic_string() + "]],\n"
        "    },\n"
        "    rewrite_rules = {\n"
        "        { pattern = 'img/bg/**/*.jpg', target = [[" + bg_file.generic_string() + "]], match_mode = 'glob' },\n"
        "    },\n"
        "}))\n"
        "assert(ark.theme.activate('neon_6k'))\n"
        "-- Also mount a caller-scoped extra judgeline override under scope 'theme_6k'\n"
        "assert(ark.vfs.mount_file_scoped('theme_6k', 'img/track_judgeline.png', [[" + judgeline.generic_string() + "]]))\n"
        "assert(ark.vfs.describe_asset('img/track.png').is_override == true)\n"
        "assert(ark.vfs.describe_asset('img/track_extra_l.png').is_override == true)\n"
        "assert(ark.vfs.describe_asset('img/track_extra_r.png').is_override == true)\n"
        "assert(ark.vfs.describe_asset('img/judgeline.png').is_override == true)\n"
        "assert(ark.vfs.describe_asset('img/track_judgeline.png').is_override == true)\n"
        "assert(ark.vfs.describe_asset('img/bg/1080/single_light.jpg').source == 'rewrite_rule')\n"
        "-- Restore theme + caller's theme_6k scope in one atomic call\n"
        "local rep = assert(ark.theme.restore({ scopes = { 'theme_6k' }, verify_paths = { 'img/bg/1080/single_light.jpg' } }))\n"
        "assert(rep.restored == true and rep.had_base_theme == true)\n"
        "assert(rep.texture_cache_purged == true)\n"
        "assert(rep.cleared_vfs_entries >= 1)\n"
        "assert(ark.theme.get_active() == '')\n"
        "-- Verify every 4K/6K track, judgeline, and theme background rewrite is cleanly restored\n"
        "local seen = {}\n"
        "for _, item in ipairs(rep.synced_assets) do\n"
        "    assert(item.overridden == false, 'still overridden after restore: ' .. tostring(item.path))\n"
        "    seen[item.path] = true\n"
        "end\n"
        "assert(seen['img/track.png'] and seen['img/track_extra_l.png'] and seen['img/track_extra_r.png'])\n"
        "assert(seen['img/judgeline.png'] and seen['img/track_judgeline.png'] and seen['img/bg/1080/single_light.jpg'])\n"
        "-- Unrelated mod.b mount must remain completely untouched\n"
        "assert(ark.vfs.describe_asset('img/modb_only.png').is_override == true)\n"
    ), &err));
    ARK_CHECK(err.empty());
    ARK_CHECK(mock_scenes.texture_purges >= purges_before_theme + 2);

    fs::remove_all(tmp, rm_ec);
}

void test_live_catalog_official_pack_hiding_and_mod_unload_restore() {
    using namespace ark::core;
    using namespace ark::runtime;

    VirtualFileSystem vfs;
    CatalogService catalog;
    catalog.set_asset_reader([](std::string_view p) -> std::optional<std::string> {
        if (p == "songs/packlist") {
            return R"({"packs":[
                {"id":"base","section":"arcaea","name_localized":{"en":"Arcaea"}},
                {"id":"single","section":"arcaea","name_localized":{"en":"Memory Archive"}},
                {"id":"core","section":"mainstory","name_localized":{"en":"Eternal Core"}}
            ]})";
        }
        if (p == "songs/songlist") {
            return R"({"songs":[{"id":"sayonarahatsukoi","set":"base","title_localized":{"en":"Sayonara Hatsukoi"},"artist":"REDSHiFT","bpm":"178","bpm_base":178,"difficulties":[{"ratingClass":2,"rating":7}]}]})";
        }
        return std::nullopt;
    });
    catalog.set_original_asset_reader([](std::string_view p) -> std::optional<std::string> {
        if (p == "songs/packlist") {
            return R"({"packs":[
                {"id":"base","section":"arcaea","name_localized":{"en":"Arcaea"}},
                {"id":"single","section":"arcaea","name_localized":{"en":"Memory Archive"}},
                {"id":"core","section":"mainstory","name_localized":{"en":"Eternal Core"}}
            ]})";
        }
        if (p == "songs/songlist") {
            return R"({"songs":[{"id":"sayonarahatsukoi","set":"base","title_localized":{"en":"Sayonara Hatsukoi"},"artist":"REDSHiFT","bpm":"178","bpm_base":178,"difficulties":[{"ratingClass":2,"rating":7}]}]})";
        }
        return std::nullopt;
    });
    ARK_CHECK(catalog.reload());

    OnlineSyncIsolator isolator;
    MainThreadDispatcher dispatcher;
    dispatcher.bind_current_thread_as_main();
    LiveCatalogService live(&vfs, &catalog, nullptr, &isolator, nullptr, &dispatcher);

    int song_select_invalidations = 0;
    live.set_catalog_invalidator([&](const CatalogInvalidation& inv) {
        if (inv.song_select) ++song_select_invalidations;
    });

    TestLuaBindings sb;
    sb.vfs = &vfs;
    sb.catalog = &catalog;
    sb.live_catalog = &live;
    sb.isolator = &isolator;
    TestLuaHost lua(std::move(sb));

    std::string err;
    ARK_CHECK(lua.execute_script("mod.studio", 10, R"LUA(
        local c = ark.catalog
        assert(#c.list_hidden_packs() == 0)
        assert(c.is_pack_hidden("single") == false)
        local ok_empty, err_empty = c.set_pack_hidden("", true)
        assert(ok_empty == false and type(err_empty) == "string")

        assert(c.set_pack_hidden("single", true))
        assert(c.set_pack_hidden("core", true))
        assert(c.is_pack_hidden("single") == true)
        assert(c.is_pack_hidden("core") == true)
        assert(c.is_pack_hidden("base") == false)

        local hidden = c.list_hidden_packs()
        assert(#hidden == 2 and hidden[1] == "core" and hidden[2] == "single")
        local st = c.live_status()
        assert(#st.hidden_packs == 2 and st.hidden_packs[1] == "core")

        -- Official pack remains readable in ark.catalog.list_packs() so UI can unhide it
        assert(c.get_pack("single") ~= nil)
    )LUA", &err));
    ARK_CHECK(err.empty());
    ARK_CHECK(song_select_invalidations >= 2);

    // Multi-mod reference counting: mod.other also hides "single"
    ARK_CHECK(lua.execute_script("mod.other", 10, R"LUA(
        assert(ark.catalog.set_pack_hidden("single", true))
    )LUA", &err));
    ARK_CHECK(err.empty());

    // mod.studio unhides "single" -> still hidden because mod.other still hides it
    ARK_CHECK(lua.execute_script("mod.studio", 10, R"LUA(
        assert(ark.catalog.set_pack_hidden("single", false))
        assert(ark.catalog.is_pack_hidden("single") == true)
        assert(ark.catalog.is_pack_hidden("core") == true)
    )LUA", &err));
    ARK_CHECK(err.empty());

    // Unloading mod.other restores "single"; unloading mod.studio restores "core"
    live.unregister_mod("mod.other");
    ARK_CHECK(!live.is_pack_hidden("single"));
    ARK_CHECK(live.is_pack_hidden("core"));

    live.unregister_mod("mod.studio");
    ARK_CHECK(!live.is_pack_hidden("core"));
    ARK_CHECK(live.list_hidden_pack_ids().empty());
}

void test_platform_copy_import_file_store_patch_and_data_dir_helpers() {
    using namespace ark::core;
    using namespace ark::runtime;

    const fs::path tmp = make_temp_dir("platform_gap_b");
    const fs::path store_root = tmp / "store";
    const fs::path stage_root = tmp / "stage";
    const fs::path storage_root = tmp / "mod_storage";
    const fs::path outside_file = tmp / "outside_secret.txt";
    fs::create_directories(store_root);
    fs::create_directories(stage_root / "src_bundle");
    fs::create_directories(storage_root);

    write_text_file(outside_file, "secret");
    // Minimal valid 1x1 PNG bytes for validate_import_media
    static constexpr uint8_t kPng1x1Bytes[] = {
        0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A,
        0x00, 0x00, 0x00, 0x0D, 0x49, 0x48, 0x44, 0x52,
        0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01,
        0x08, 0x06, 0x00, 0x00, 0x00, 0x1F, 0x15, 0xC4, 0x89,
        0x00, 0x00, 0x00, 0x0A, 0x49, 0x44, 0x41, 0x54,
        0x78, 0x9C, 0x63, 0x00, 0x01, 0x00, 0x00, 0x05, 0x00, 0x01,
        0x0D, 0x0A, 0x2D, 0xB4,
        0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4E, 0x44, 0xAE, 0x42, 0x60, 0x82
    };
    const std::string png_1x1(reinterpret_cast<const char*>(kPng1x1Bytes), sizeof(kPng1x1Bytes));
    write_text_file(stage_root / "src_bundle" / "2.aff", "AudioOffset:0\n-\ntiming(0,160.00,4.00);\n");
    write_text_file(stage_root / "src_bundle" / "base.jpg", png_1x1);
    write_text_file(stage_root / "src_bundle" / "new_cover.png", png_1x1 + "extra");
    write_text_file(stage_root / "src_bundle" / "extra_3.aff", "AudioOffset:0\n-\ntiming(0,180.00,4.00);\n");
    write_text_file(stage_root / "src_bundle" / "bad_elf.bin", std::string("\x7f""ELF\x02\x01\x01\x00", 8));
    write_text_file(stage_root / "src_bundle" / "bad.so", "not_allowed");

    MainThreadDispatcher dispatcher;
    dispatcher.bind_current_thread_as_main();
    PlatformBridgeService bridge(store_root.generic_string(), stage_root.generic_string(), nullptr, &dispatcher);
    ModStorageService storage(storage_root.generic_string());

    TestLuaBindings sb;
    sb.platform_bridge = &bridge;
    sb.storage = &storage;
    TestLuaHost lua(std::move(sb));
    lua.set_mod_capabilities("mod.studio", ARK_CAP_FILE_IMPORT | ARK_CAP_PLATFORM_UI);

    std::string err;
    const std::string script =
        "local stage = [[" + (stage_root / "src_bundle").generic_string() + "]]\n"
        "local outside = [[" + outside_file.generic_string() + "]]\n"
        "local store_root = [[" + store_root.generic_string() + "]]\n"
        "local data_dir = assert(ark.storage.data_dir())\n"
        "local work_dir = data_dir .. '/work_song'\n"
        "\n"
        "-- 1. copy_import_file: valid staging -> data_dir copy\n"
        "local ok1, e1 = ark.platform.copy_import_file(stage .. '/2.aff', work_dir .. '/2.aff')\n"
        "assert(ok1 == true, tostring(e1))\n"
        "assert(ark.platform.copy_import_file(stage .. '/base.jpg', work_dir .. '/base.jpg'))\n"
        "\n"
        "-- Reject ELF binary magic, executable extension, escaping root, and direct store writes\n"
        "local ok_elf = ark.platform.copy_import_file(stage .. '/bad_elf.bin', work_dir .. '/bad_elf.bin')\n"
        "assert(ok_elf == false)\n"
        "local ok_so = ark.platform.copy_import_file(stage .. '/bad.so', work_dir .. '/bad.so')\n"
        "assert(ok_so == false)\n"
        "local ok_esc = ark.platform.copy_import_file(outside, work_dir .. '/leak.txt')\n"
        "assert(ok_esc == false)\n"
        "local ok_store_wr = ark.platform.copy_import_file(stage .. '/2.aff', store_root .. '/mod.studio/direct.aff')\n"
        "assert(ok_store_wr == false)\n"
        "\n"
        "-- 2. import_entries / read_import_text / validate_import_media work inside storage.data_dir()\n"
        "local entries, e_ent = ark.platform.import_entries(work_dir)\n"
        "assert(entries and entries['2.aff'] == 'file' and entries['base.jpg'] == 'file', tostring(e_ent))\n"
        "local aff_txt, e_txt = ark.platform.read_import_text(work_dir, '2.aff')\n"
        "assert(aff_txt and aff_txt:find('160.00', 1, true), tostring(e_txt))\n"
        "local img_info, e_img = ark.platform.validate_import_media(work_dir, 'base.jpg', 'image')\n"
        "assert(img_info and img_info.format == 'png' and img_info.width == 1 and img_info.height == 1, tostring(e_img))\n"
        "\n"
        "-- 3. store_commit + store_patch_file (replace, add, remove, verify, guard rails)\n"
        "local rec0, e_c = ark.platform.store_commit('mod.studio', 'song_alpha', work_dir)\n"
        "assert(rec0 and rec0.file_count == 2, tostring(e_c))\n"
        "assert(ark.platform.verify_assets('song_alpha'))\n"
        "\n"
        "-- Replace base.jpg\n"
        "local rec1, e_p1 = ark.platform.store_patch_file('mod.studio', 'song_alpha', 'base.jpg', stage .. '/new_cover.png')\n"
        "assert(rec1 and rec1.file_count == 2 and rec1.revision ~= rec0.revision, tostring(e_p1))\n"
        "assert(ark.platform.verify_assets('song_alpha'))\n"
        "\n"
        "-- Add 3.aff\n"
        "local rec2, e_p2 = ark.platform.store_patch_file('mod.studio', 'song_alpha', '3.aff', stage .. '/extra_3.aff')\n"
        "assert(rec2 and rec2.file_count == 3 and rec2.revision ~= rec1.revision, tostring(e_p2))\n"
        "assert(ark.platform.verify_assets('song_alpha'))\n"
        "\n"
        "-- Remove 3.aff (src_path omitted/nil)\n"
        "local rec3, e_p3 = ark.platform.store_patch_file('mod.studio', 'song_alpha', '3.aff')\n"
        "assert(rec3 and rec3.file_count == 2 and rec3.revision == rec1.revision, tostring(e_p3))\n"
        "assert(ark.platform.verify_assets('song_alpha'))\n"
        "\n"
        "-- Reject cross-namespace patch and ELF payload\n"
        "local bad_ns = ark.platform.store_patch_file('mod.other', 'song_alpha', '2.aff', stage .. '/2.aff')\n"
        "assert(bad_ns == nil)\n"
        "local bad_elf = ark.platform.store_patch_file('mod.studio', 'song_alpha', '2.aff', stage .. '/bad_elf.bin')\n"
        "assert(bad_elf == nil)\n"
        "\n"
        "-- Reject deleting the last remaining file\n"
        "assert(ark.platform.store_patch_file('mod.studio', 'song_alpha', 'base.jpg') ~= nil)\n"
        "local last_del = ark.platform.store_patch_file('mod.studio', 'song_alpha', '2.aff')\n"
        "assert(last_del == nil)\n";

    ARK_CHECK(lua.execute_script("mod.studio", 10, script, &err));
    if (!err.empty()) std::cerr << err << '\n';
    ARK_CHECK(err.empty());

    std::error_code rm_ec;
    fs::remove_all(tmp, rm_ec);
}

void test_chart_studio_mod_end_to_end() {
    using namespace ark::core;
    using namespace ark::runtime;

    const fs::path repo_root = fs::path(__FILE__).parent_path().parent_path();
    const fs::path mod_dir = repo_root / "examples" / "ark.chart_studio";
    ARK_CHECK(fs::is_regular_file(mod_dir / "mod.json"));
    ARK_CHECK(fs::is_regular_file(mod_dir / "main.lua"));

    const fs::path tmp = make_temp_dir("chart_studio_e2e");
    const fs::path store_root = tmp / "store";
    const fs::path stage_root = tmp / "stage";
    const fs::path storage_root = tmp / "mod_storage";
    const fs::path bundle_root = stage_root / "pick_nested_bundle";
    fs::create_directories(store_root);
    fs::create_directories(storage_root);

    // Minimal valid 1x1 PNG + valid OGG Vorbis header
    static constexpr uint8_t kPng1x1[] = {
        0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A,
        0x00, 0x00, 0x00, 0x0D, 0x49, 0x48, 0x44, 0x52,
        0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01,
        0x08, 0x06, 0x00, 0x00, 0x00, 0x1F, 0x15, 0xC4, 0x89,
        0x00, 0x00, 0x00, 0x0A, 0x49, 0x44, 0x41, 0x54,
        0x78, 0x9C, 0x63, 0x00, 0x01, 0x00, 0x00, 0x05, 0x00, 0x01,
        0x0D, 0x0A, 0x2D, 0xB4,
        0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4E, 0x44, 0xAE, 0x42, 0x60, 0x82
    };
    const std::string png_data(reinterpret_cast<const char*>(kPng1x1), sizeof(kPng1x1));
    const std::string aff_sample =
        "AudioOffset:12\n-\n"
        "timing(0,185.00,4.00);\n"
        "(1000,1);\n(1500,2);\nhold(2000,3000,3);\n"
        "arc(3500,4500,0.00,1.00,s,1.00,1.00,0,none,false);\n"
        "arc(5000,6000,0.50,0.50,s,1.00,1.00,0,none,true)[arctap(5200),arctap(5600)];\n"
        "camera(6500,0,0,0,0,0,0,l,500);\n";

    // Build a multi-level nested bundle with:
    //  - __MACOSX junk (must be ignored)
    //  - packlist with BOM, comment, trailing comma, invalid section "free", and official collision "base"
    //  - shared songlist with broken trailing comma & missing BPM (inferred from .aff!)
    //  - track_alpha (complete playable song in pack_nebula)
    //  - track_broken (missing .aff & .ogg -> must go to incomplete_queue!)
    const fs::path inner = bundle_root / "OuterWrapper" / "NebulaPack_v1";
    write_text_file(inner / "__MACOSX" / "packlist", "junk");
    write_text_file(inner / "packlist",
        "\xEF\xBB\xBF// Fanmade packlist with invalid sections\n"
        "{\"packs\":[\n"
        "  {\"id\":\"pack_nebula\",\"section\":\"free\",\"name_localized\":{\"en\":\"Nebula Works\"},},\n"
        "  {\"id\":\"base\",\"section\":\"story\",\"name_localized\":{\"en\":\"Colliding Base\"}},\n"
        "]}\n");
    write_text_file(inner / "select_pack_nebula.png", png_data);
    write_text_file(inner / "songs" / "songlist",
        "{\"songs\":[\n"
        "  {\"id\":\"track_alpha\",\"set\":\"pack_nebula\",\"title_localized\":{\"en\":\"Starlight Prism\"},\"artist\":\"Astra\",},\n"
        "  {\"id\":\"track_broken\",\"set\":\"pack_nebula\",\"title_localized\":{\"en\":\"Missing Chart\"}},\n"
        "]}\n");
    write_text_file(inner / "songs" / "track_alpha" / "2.aff", aff_sample);
    write_text_file(inner / "songs" / "track_alpha" / "base.ogg", "OggS_mock_audio_payload");
    write_text_file(inner / "songs" / "track_alpha" / "base.jpg", png_data);
    write_text_file(stage_root / "replacement_jacket.png", png_data + "v2");
    write_text_file(stage_root / "missing_chart.aff", aff_sample);
    write_text_file(stage_root / "missing_audio.ogg", "OggS_mock_audio_payload_2");

    VirtualFileSystem vfs;
    CatalogService catalog;
    catalog.set_asset_reader([&vfs](std::string_view p) -> std::optional<std::string> {
        if (auto res = vfs.resolve(p); res && !res->host_path.empty()) {
            std::ifstream ifs(res->host_path, std::ios::binary);
            if (ifs.good()) {
                return std::string(std::istreambuf_iterator<char>(ifs), std::istreambuf_iterator<char>());
            }
        }
        if (p == "songs/packlist") {
            return R"({"packs":[
                {"id":"base","section":"arcaea","name_localized":{"en":"Arcaea"}},
                {"id":"single","section":"arcaea","name_localized":{"en":"Memory Archive"}}
            ]})";
        }
        if (p == "songs/songlist") {
            return R"({"songs":[{"id":"sayonarahatsukoi","set":"base","title_localized":{"en":"Sayonara Hatsukoi"},"artist":"REDSHiFT","bpm":"178","bpm_base":178,"difficulties":[{"ratingClass":2,"rating":7}]}]})";
        }
        return std::nullopt;
    });
    catalog.set_original_asset_reader([](std::string_view p) -> std::optional<std::string> {
        if (p == "songs/packlist") {
            return R"({"packs":[
                {"id":"base","section":"arcaea","name_localized":{"en":"Arcaea"}},
                {"id":"single","section":"arcaea","name_localized":{"en":"Memory Archive"}}
            ]})";
        }
        if (p == "songs/songlist") {
            return R"({"songs":[{"id":"sayonarahatsukoi","set":"base","title_localized":{"en":"Sayonara Hatsukoi"},"artist":"REDSHiFT","bpm":"178","bpm_base":178,"difficulties":[{"ratingClass":2,"rating":7}]}]})";
        }
        return std::nullopt;
    });
    ARK_CHECK(catalog.reload());

    OnlineSyncIsolator isolator;
    MainThreadDispatcher dispatcher;
    dispatcher.bind_current_thread_as_main();
    LiveCatalogService live(&vfs, &catalog, nullptr, &isolator, nullptr, &dispatcher);
    PlatformBridgeService bridge(store_root.generic_string(), stage_root.generic_string(), nullptr, &dispatcher);
    ModStorageService storage(storage_root.generic_string());
    auto ops = std::make_unique<MockNodeOps>();
    MockNodeOps* ops_raw = ops.get();
    ops_raw->visible_size = {1280.0f, 720.0f};
    MockNode* main_menu_root = ops_raw->alloc_node("MainMenuScene");
    main_menu_root->ignore_anchor = true;
    main_menu_root->size = {1280.0f, 720.0f};
    MockNode* story_btn = ops_raw->alloc_node("storyButton");
    ops_raw->add_child(main_menu_root, story_btn, 1);
    MockNode* ss_root = ops_raw->alloc_node("SongSelectScene");
    ss_root->ignore_anchor = true;
    ss_root->size = {1280.0f, 720.0f};
    CocosBridge ui(std::move(ops));
    const ArkNodeHandle mm_handle = ui.register_scene_root(main_menu_root, "MainMenuScene");
    const ArkNodeHandle ss_handle = ui.register_scene_root(ss_root, "SongSelectScene");
    DummyBinaryImage dummy_img;
    RttiResolver dummy_rtti(dummy_img);
    WritableVTableHookBackend dummy_hk;
    NativeHookRegistry dummy_hooks(&dummy_img, &dummy_hk);
    TouchRouterService touch(dummy_rtti, dummy_hooks, &ui);
    SettingsRegistry settings;

    TestLuaBindings sb;
    sb.vfs = &vfs;
    sb.catalog = &catalog;
    sb.live_catalog = &live;
    sb.isolator = &isolator;
    sb.platform_bridge = &bridge;
    sb.storage = &storage;
    sb.ui = &ui;
    sb.touch = &touch;
    sb.settings = &settings;
    TestLuaHost lua(std::move(sb));
    lua.set_mod_script_root("ark.chart_studio", mod_dir.generic_string());
    lua.set_mod_experimental_apis("ark.chart_studio", true);
    lua.set_mod_memory_limit("ark.chart_studio", 32);
    lua.set_mod_capabilities("ark.chart_studio",
        ARK_CAP_CUSTOM_CHART | ARK_CAP_PLATFORM_UI | ARK_CAP_FILE_IMPORT |
        ARK_CAP_VFS_OVERLAY | ARK_CAP_HUD_OVERLAY | ARK_CAP_SONG_SELECT | ARK_CAP_AUDIO_CONTROL);

    std::string err;
    // 1. Load main.lua directly from disk (compiles & wires ALL 16 modules!)
    ARK_CHECK(lua.execute_file("ark.chart_studio", 0, (mod_dir / "main.lua").generic_string(), &err));
    if (!err.empty()) std::cerr << "main.lua load err: " << err << '\n';
    ARK_CHECK(err.empty());

    // 2. Exercise repair, scanner, pipeline, store, query, hiding, asset patch, layout, UI & MainMenu
    const std::string test_script =
        "local bundle = [[" + bundle_root.generic_string() + "]]\n"
        "local stage = [[" + stage_root.generic_string() + "]]\n"
        "local mm_root = " + std::to_string(mm_handle) + "\n"
        "local ss_root = " + std::to_string(ss_handle) + "\n"
        "local utils = require('core.utils')\n"
        "local state = require('core.state')\n"
        "local store = require('catalog.store')\n"
        "local query = require('catalog.query')\n"
        "local repair = require('importer.songlist_repair')\n"
        "local scanner = require('importer.scanner')\n"
        "local pipeline = require('importer.pipeline')\n"
        "local extensions = require('bridge.extensions')\n"
        "local conflicts = require('bridge.conflicts')\n"
        "local mod_dock = require('bridge.mod_dock')\n"
        "local main_menu = require('bridge.main_menu')\n"
        "local shell = require('ui.shell')\n"
        "\n"
        "-- Responsive layout tiers (desktop / tablet / phone)\n"
        "assert(utils.compute_layout(1280, 720, {left=40, right=40}).tier == 'desktop')\n"
        "assert(utils.compute_layout(900, 700, {}).tier == 'tablet')\n"
        "assert(utils.compute_layout(640, 480, {}).tier == 'phone')\n"
        "\n"
        "-- Tolerant salvage of broken/truncated songlist JSON\n"
        "local broken_json = '{\"id\":\"salvaged_song\", \"artist\":\"Glitch\", \"title_localized\":{\"en\":\"Broken Sky\" BROKEN_END'\n"
        "local parsed_b, mode_b = repair.parse_tolerant(broken_json)\n"
        "assert(parsed_b and mode_b == 'salvaged' and parsed_b.id == 'salvaged_song' and parsed_b.artist == 'Glitch')\n"
        "\n"
        "-- Nested multi-pack directory scan & plan\n"
        "local done_summary = nil\n"
        "assert(pipeline.import_directory(bundle, {}, function(sum) done_summary = sum end))\n"
        "for _ = 1, 30 do state.runtime.frame_queue:step(4) end\n"
        "assert(done_summary ~= nil, 'import_directory did not finish')\n"
        "assert(done_summary.packs_imported == 2, 'expected 2 packs, got ' .. tostring(done_summary.packs_imported))\n"
        "assert(done_summary.songs_imported == 1, 'expected 1 song, got ' .. tostring(done_summary.songs_imported))\n"
        "assert(done_summary.songs_incomplete == 1, 'expected 1 incomplete, got ' .. tostring(done_summary.songs_incomplete))\n"
        "\n"
        "-- Verify packlist section fix & official pack collision isolation\n"
        "local pn = ark.json.decode(ark.catalog.read_record_json('pack', 'pack_nebula'))\n"
        "assert(pn and pn.section == 'arcaea' and pn.name_localized.en == 'Nebula Works')\n"
        "local cb = ark.json.decode(ark.catalog.read_record_json('pack', 'custom_base'))\n"
        "assert(cb and cb.section == 'mainstory')\n"
        "\n"
        "-- Verify song BPM inferred from AFF (185) and placed in pack_nebula\n"
        "local sa = ark.json.decode(ark.catalog.read_record_json('song', 'track_alpha'))\n"
        "assert(sa and sa.set == 'pack_nebula' and math.floor(sa.bpm_base + 0.5) == 185)\n"
        "assert(ark.platform.verify_assets('song_track_alpha'))\n"
        "\n"
        "-- AFF telemetry analysis\n"
        "local tele = query.get_aff_telemetry('track_alpha', 2)\n"
        "assert(tele and tele.tap == 2 and tele.hold == 1 and tele.arc == 1 and tele.arctap == 2 and tele.camera_events == 1)\n"
        "\n"
        "-- Single-file hot asset patch via store_patch_file\n"
        "local ok_p, patched = store.patch_song_asset('track_alpha', 'jacket', stage .. '/replacement_jacket.png')\n"
        "assert(ok_p and patched and ark.platform.verify_assets('song_track_alpha'))\n"
        "\n"
        "-- Move song between custom packs\n"
        "assert(store.move_song('track_alpha', 'custom_base'))\n"
        "assert(ark.json.decode(ark.catalog.read_record_json('song', 'track_alpha')).set == 'custom_base')\n"
        "\n"
        "-- Official pack native hiding\n"
        "assert(store.set_pack_hidden('single', true))\n"
        "assert(ark.catalog.is_pack_hidden('single') == true)\n"
        "assert(store.set_pack_hidden('single', false))\n"
        "assert(ark.catalog.is_pack_hidden('single') == false)\n"
        "\n"
        "-- Complete the incomplete song draft with user-supplied .aff and .ogg\n"
        "assert(#state.data.incomplete_queue == 1)\n"
        "local ok_c, ce = pipeline.complete_incomplete(1, {\n"
        "    title = 'Restored Track', artist = 'Studio', bpm = '190',\n"
        "    aff_path = stage .. '/missing_chart.aff', audio_path = stage .. '/missing_audio.ogg',\n"
        "})\n"
        "assert(ok_c, tostring(ce))\n"
        "assert(#state.data.incomplete_queue == 0 and ark.catalog.get_song('track_broken') ~= nil)\n"
        "\n"
        "-- Extensions probe, conflict scanner, Mod Dock registration, font API, standalone scene & modal touch\n"
        "extensions.probe_all()\n"
        "conflicts.scan()\n"
        "assert(mod_dock.register_entry({ id = 'demo.ext', title = 'Demo', order = 40 }))\n"
        "assert(#mod_dock.collect_items({}) >= 2)\n"
        "state.settings.entry_mode = state.ENTRY_MODE.HIJACK_PLAY\n"
        "main_menu.apply(mm_root)\n"
        "main_menu.teardown()\n"
        "local lbl_f = ark.ui.create_label(ss_root, 'Blossoms', 0.7, 5)\n"
        "assert(lbl_f ~= 0)\n"
        "-- set_font exists & safely handles host mock (no crash, rejects traversal)\n"
        "assert(type(ark.ui.set_font) == 'function')\n"
        "assert(ark.ui.set_font(lbl_f, '../escape.ttf') == false)\n"
        "ark.ui.remove(lbl_f)\n"
        "-- Verify monotonic clock (toast auto-fade + deferred SongSelect hijack!), audio_preview channel=0,\n"
        "-- and interactive Mod Settings / Extension quick-config modals\n"
        "local utils = require('core.utils')\n"
        "local audio_preview = require('bridge.audio_preview')\n"
        "assert(audio_preview.channel == 0, 'audio_preview channel must be 0, not -1')\n"
        "local t0 = utils.now_ms()\n"
        "utils.tick_clock(0.5)\n"
        "assert(utils.now_ms() >= t0 + 490, 'utils.now_ms() must advance with tick_clock(dt)')\n"
        "-- Without WebView, shell.mount returns false (CocosUI fallback removed) while passthrough pill works\n"
        "assert(shell.mount(ss_root, 'custom_scene') == false)\n"
        "state.notify('FadeCheck', 0.4)\n"
        "shell.on_frame(0.016)\n"
        "assert(state.runtime.toast_text == 'FadeCheck')\n"
        "utils.tick_clock(0.45)\n"
        "shell.on_frame(0.016)\n"
        "assert(state.runtime.toast_text == '', 'toast must auto-clear after duration expires')\n"
        "shell.mount_passthrough_pill(ss_root)\n"
        "shell.clear_passthrough_pill()\n"
        "shell.unmount(false)\n"
        "\n"
        "-- Cleanup delete\n"
        "assert(store.delete_song('track_alpha', false))\n"
        "assert(store.delete_pack('pack_nebula', 'cascade'))\n";

    const bool e2e_ok = lua.execute_script("ark.chart_studio", 0, test_script, &err);
    if (!err.empty()) std::cerr << "chart_studio e2e err: " << err << '\n';
    ARK_CHECK(e2e_ok);
    ARK_CHECK(err.empty());

    // 3. Verify real TouchRouter click dispatch for passthrough pill / helper button & cleanup
    const std::string touch_script =
        "local ss_root = " + std::to_string(ss_handle) + "\n"
        "local theme = require('core.theme')\n"
        "_G.__studio_btn_clicks = 0\n"
        "_G.__studio_test_btn = theme.make_button(ss_root, {\n"
        "    x = 100, y = 100, w = 120, h = 44, z = 25, text = 'ClickMe',\n"
        "    on_click = function() _G.__studio_btn_clicks = _G.__studio_btn_clicks + 1 end,\n"
        "})\n";
    ARK_CHECK(lua.execute_script("ark.chart_studio", 0, touch_script, &err));
    ARK_CHECK(err.empty());
    ARK_CHECK(!touch.has_active_modal());
    // Dispatch a real touch tap onto the Studio button (must hit & fire!)
    ARK_CHECK(touch.dispatch_design_touch(0, 160.0f, 122.0f));
    ARK_CHECK(touch.dispatch_design_touch(2, 160.0f, 122.0f));
    ARK_CHECK(lua.execute_script("ark.chart_studio", 0,
        "assert(_G.__studio_btn_clicks == 1, 'studio button did not receive click!')\n"
        "_G.__studio_test_btn:destroy()\n",
        &err));
    ARK_CHECK(err.empty());
    ARK_CHECK(!touch.has_active_modal());

    std::error_code rm_ec;
    fs::remove_all(tmp, rm_ec);
}

void test_chart_studio_webview_frontend_end_to_end() {
    using namespace ark::core;
    using namespace ark::runtime;

    struct StudioVfsFacet final : public IVfsFacet {
        VirtualFileSystem& ref;
        explicit StudioVfsFacet(VirtualFileSystem& r) : ref(r) {}
        VirtualFileSystem& vfs() noexcept override { return ref; }
        const VirtualFileSystem& vfs() const noexcept override { return ref; }
    };

    struct StudioWebViewRecorder {
        std::vector<WebViewBackendOpenRequest> opened;
        std::vector<uint64_t> closed;
        std::vector<std::pair<uint64_t, std::string>> evals;

        WebViewBackend make_backend() {
            WebViewBackend b;
            b.open = [this](const WebViewBackendOpenRequest& req, std::string&) {
                opened.push_back(req);
                return true;
            };
            b.close = [this](uint64_t h) { closed.push_back(h); };
            b.set_visible = [](uint64_t, bool) {};
            b.set_paused = [](uint64_t, bool) {};
            b.eval_js = [this](uint64_t h, const std::string& js) { evals.emplace_back(h, js); };
            b.reload = [](uint64_t) {};
            b.get_safe_area = []() { return WebViewSafeAreaInsets{0.0f, 0.0f, 0.0f, 0.0f}; };
            return b;
        }
    };

    const fs::path repo_root = fs::path(__FILE__).parent_path().parent_path();
    const fs::path mod_dir = repo_root / "examples" / "ark.chart_studio";
    ARK_CHECK(fs::is_regular_file(mod_dir / "web" / "index.html"));
    ARK_CHECK(fs::is_regular_file(mod_dir / "web" / "styles.css"));
    ARK_CHECK(fs::is_regular_file(mod_dir / "web" / "app.js"));
    ARK_CHECK(fs::is_regular_file(mod_dir / "web" / "art" / "bg_light.jpg"));
    ARK_CHECK(fs::is_regular_file(mod_dir / "web" / "art" / "bg_dark.jpg"));
    ARK_CHECK(fs::is_regular_file(mod_dir / "web" / "art" / "cover_default.jpg"));

    const fs::path tmp = make_temp_dir("chart_studio_webview_e2e");
    const fs::path store_root = tmp / "store";
    const fs::path stage_root = tmp / "stage";
    const fs::path storage_root = tmp / "mod_storage";
    const fs::path bundle_root = stage_root / "pack_bundle";
    fs::create_directories(store_root);
    fs::create_directories(storage_root);

    static constexpr uint8_t kPng1x1[] = {
        0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A,
        0x00, 0x00, 0x00, 0x0D, 0x49, 0x48, 0x44, 0x52,
        0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01,
        0x08, 0x06, 0x00, 0x00, 0x00, 0x1F, 0x15, 0xC4, 0x89,
        0x00, 0x00, 0x00, 0x0A, 0x49, 0x44, 0x41, 0x54,
        0x78, 0x9C, 0x63, 0x00, 0x01, 0x00, 0x00, 0x05, 0x00, 0x01,
        0x0D, 0x0A, 0x2D, 0xB4,
        0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4E, 0x44, 0xAE, 0x42, 0x60, 0x82
    };
    const std::string png_data(reinterpret_cast<const char*>(kPng1x1), sizeof(kPng1x1));
    const std::string aff_sample =
        "AudioOffset:12\n-\n"
        "timing(0,185.00,4.00);\n"
        "(1000,1);\n(1500,2);\nhold(2000,3000,3);\n"
        "arc(3500,4500,0.00,1.00,s,1.00,1.00,0,none,false);\n"
        "arc(5000,6000,0.50,0.50,s,1.00,1.00,0,none,true)[arctap(5200),arctap(5600)];\n";

    write_text_file(bundle_root / "packlist",
        R"({"packs":[{"id":"pack_nebula","section":"arcaea","name_localized":{"en":"Nebula Works"}}]})");
    write_text_file(bundle_root / "select_pack_nebula.png", png_data);
    write_text_file(bundle_root / "songs" / "songlist",
        R"({"songs":[{"id":"track_alpha","set":"pack_nebula","title_localized":{"en":"Starlight Prism"},"artist":"Astra","bpm":"185","bpm_base":185,"difficulties":[{"ratingClass":2,"rating":10}]}]})");
    write_text_file(bundle_root / "songs" / "track_alpha" / "2.aff", aff_sample);
    write_text_file(bundle_root / "songs" / "track_alpha" / "base.ogg", "OggS_mock_audio_payload");
    write_text_file(bundle_root / "songs" / "track_alpha" / "base.jpg", png_data);

    VirtualFileSystem vfs;
    CatalogService catalog;
    catalog.set_asset_reader([&vfs](std::string_view p) -> std::optional<std::string> {
        if (auto res = vfs.resolve(p); res && !res->host_path.empty()) {
            std::ifstream ifs(res->host_path, std::ios::binary);
            if (ifs.good()) {
                return std::string(std::istreambuf_iterator<char>(ifs), std::istreambuf_iterator<char>());
            }
        }
        if (p == "songs/packlist") {
            return R"({"packs":[
                {"id":"base","section":"arcaea","name_localized":{"en":"Arcaea"}},
                {"id":"single","section":"arcaea","name_localized":{"en":"Memory Archive"}}
            ]})";
        }
        if (p == "songs/songlist") {
            return R"({"songs":[{"id":"sayonarahatsukoi","set":"base","title_localized":{"en":"Sayonara Hatsukoi"},"artist":"REDSHiFT","bpm":"178","bpm_base":178,"difficulties":[{"ratingClass":2,"rating":7}]}]})";
        }
        return std::nullopt;
    });
    catalog.set_original_asset_reader([](std::string_view p) -> std::optional<std::string> {
        if (p == "songs/packlist") {
            return R"({"packs":[
                {"id":"base","section":"arcaea","name_localized":{"en":"Arcaea"}},
                {"id":"single","section":"arcaea","name_localized":{"en":"Memory Archive"}}
            ]})";
        }
        if (p == "songs/songlist") {
            return R"({"songs":[{"id":"sayonarahatsukoi","set":"base","title_localized":{"en":"Sayonara Hatsukoi"},"artist":"REDSHiFT","bpm":"178","bpm_base":178,"difficulties":[{"ratingClass":2,"rating":7}]}]})";
        }
        return std::nullopt;
    });
    ARK_CHECK(catalog.reload());

    OnlineSyncIsolator isolator;
    MainThreadDispatcher dispatcher;
    dispatcher.bind_current_thread_as_main();
    LiveCatalogService live(&vfs, &catalog, nullptr, &isolator, nullptr, &dispatcher);
    PlatformBridgeService bridge(store_root.generic_string(), stage_root.generic_string(), nullptr, &dispatcher);
    ModStorageService storage(storage_root.generic_string());
    auto ops = std::make_unique<MockNodeOps>();
    MockNodeOps* ops_raw = ops.get();
    ops_raw->visible_size = {1280.0f, 720.0f};
    MockNode* ss_root = ops_raw->alloc_node("SongSelectScene");
    ss_root->ignore_anchor = true;
    ss_root->size = {1280.0f, 720.0f};
    CocosBridge ui(std::move(ops));
    const ArkNodeHandle ss_handle = ui.register_scene_root(ss_root, "SongSelectScene");
    DummyBinaryImage dummy_img;
    RttiResolver dummy_rtti(dummy_img);
    WritableVTableHookBackend dummy_hk;
    NativeHookRegistry dummy_hooks(&dummy_img, &dummy_hk);
    TouchRouterService touch(dummy_rtti, dummy_hooks, &ui);
    SettingsRegistry settings;

    StudioVfsFacet vfs_facet(vfs);
    WebViewService wv_svc((repo_root / "examples").generic_string(), false, nullptr, &dispatcher);
    StudioWebViewRecorder rec;
    wv_svc.bind_backend(rec.make_backend());
    wv_svc.set_vfs_facet(&vfs_facet);

    TestLuaBindings sb;
    sb.vfs = &vfs;
    sb.catalog = &catalog;
    sb.live_catalog = &live;
    sb.isolator = &isolator;
    sb.platform_bridge = &bridge;
    sb.storage = &storage;
    sb.ui = &ui;
    sb.touch = &touch;
    sb.settings = &settings;
    TestLuaHost lua(std::move(sb));
    lua.provide_service<IWebViewPort>(&wv_svc);
    lua.provide_service(&wv_svc);
    lua.set_mod_script_root("ark.chart_studio", mod_dir.generic_string());
    lua.set_mod_experimental_apis("ark.chart_studio", true);
    lua.set_mod_memory_limit("ark.chart_studio", 32);
    lua.set_mod_capabilities("ark.chart_studio",
        ARK_CAP_CUSTOM_CHART | ARK_CAP_PLATFORM_UI | ARK_CAP_FILE_IMPORT |
        ARK_CAP_VFS_OVERLAY | ARK_CAP_HUD_OVERLAY | ARK_CAP_SONG_SELECT | ARK_CAP_AUDIO_CONTROL);

    std::string err;
    ARK_CHECK(lua.execute_file("ark.chart_studio", 0, (mod_dir / "main.lua").generic_string(), &err));
    if (!err.empty()) std::cerr << "chart_studio webview main.lua err: " << err << '\n';
    ARK_CHECK(err.empty());

    const std::string setup_script =
        "local bundle = [[" + bundle_root.generic_string() + "]]\n"
        "local ss_root = " + std::to_string(ss_handle) + "\n"
        "local state = require('core.state')\n"
        "local pipeline = require('importer.pipeline')\n"
        "local shell = require('ui.shell')\n"
        "local web_shell = require('ui.web_shell')\n"
        "assert(ark.webview.is_available() == true)\n"
        "assert(web_shell.should_use_webview() == true)\n"
        "local done_sum = nil\n"
        "assert(pipeline.import_directory(bundle, {}, function(sum) done_sum = sum end))\n"
        "for _ = 1, 20 do state.runtime.frame_queue:step(4) end\n"
        "assert(done_sum and done_sum.packs_imported == 1 and done_sum.songs_imported == 1)\n"
        "assert(shell.mount(ss_root, 'custom_scene'))\n"
        "assert(web_shell.is_open() == true)\n";
    ARK_CHECK(lua.execute_script("ark.chart_studio", 0, setup_script, &err));
    if (!err.empty()) std::cerr << "chart_studio webview setup err: " << err << '\n';
    ARK_CHECK(err.empty());

    // 1. Verify WebView opened cleanly without blocking initial_data, then async get_snapshot returns catalog
    ARK_CHECK(rec.opened.size() == 1);
    const uint64_t h = rec.opened[0].handle;
    ARK_CHECK(rec.opened[0].entry_url == "ark-mod://ark.chart_studio/web/index.html");

    auto step_studio_frames = [&](int count) {
        std::string step_err;
        ARK_CHECK(lua.execute_script("ark.chart_studio", 0,
            "local web_shell = require('ui.web_shell')\n"
            "for _ = 1, " + std::to_string(count) + " do web_shell.on_frame(0.016) end\n",
            &step_err));
        ARK_CHECK(step_err.empty());
    };

    rec.evals.clear();
    wv_svc.post_js_message(h, R"({"type":"invoke","id":99,"method":"get_snapshot","payload":{}})");
    wv_svc.drain_on_main_thread();
    step_studio_frames(12);
    bool saw_snapshot = false;
    for (const auto& [eh, js] : rec.evals) {
        if (eh == h && js.find("id:99,ok:true") != std::string::npos &&
            js.find("track_alpha") != std::string::npos &&
            js.find("pack_nebula") != std::string::npos) {
            saw_snapshot = true;
        }
    }
    ARK_CHECK(saw_snapshot);

    // 2. Verify all frontend static assets, bespoke artwork, and /_ark/vfs/ jackets resolve 200 OK
    const auto r_html = wv_svc.resolve_asset(h, "ark-mod://ark.chart_studio/web/index.html");
    ARK_CHECK(r_html.status_code == 200);
    ARK_CHECK(r_html.mime_type == "text/html; charset=utf-8");
    ARK_CHECK(r_html.csp_header.find("connect-src 'none'") != std::string::npos);
    ARK_CHECK(r_html.body.find("id=\"sceneCurtain\"") != std::string::npos);
    ARK_CHECK(r_html.body.find("id=\"viewWipe\"") != std::string::npos);

    const auto r_css = wv_svc.resolve_asset(h, "https://ark-mod.invalid/ark.chart_studio/web/styles.css");
    ARK_CHECK(r_css.status_code == 200);
    ARK_CHECK(r_css.mime_type == "text/css; charset=utf-8");
    ARK_CHECK(r_css.body.find("art/bg_light.jpg") != std::string::npos);
    ARK_CHECK(r_css.body.find("art/bg_dark.jpg") != std::string::npos);
    ARK_CHECK(r_css.body.find("crystalRippleOut") != std::string::npos);

    const auto r_js = wv_svc.resolve_asset(h, "ark-mod://ark.chart_studio/web/app.js");
    ARK_CHECK(r_js.status_code == 200);
    ARK_CHECK(r_js.mime_type == "application/javascript; charset=utf-8");
    ARK_CHECK(r_js.body.find("playIntroCurtain") != std::string::npos);
    ARK_CHECK(r_js.body.find("playCrystalSynth") != std::string::npos);

    for (const char* art_name : {"bg_light.jpg", "bg_dark.jpg", "cover_default.jpg"}) {
        const auto r_art = wv_svc.resolve_asset(
            h, std::string("ark-mod://ark.chart_studio/web/art/") + art_name);
        ARK_CHECK(r_art.status_code == 200);
        ARK_CHECK(r_art.mime_type == "image/jpeg");
        ARK_CHECK(r_art.body.size() > 100000);
    }

    const auto r_vfs_jacket = wv_svc.resolve_asset(
        h, "ark-mod://ark.chart_studio/_ark/vfs/songs/track_alpha/base.jpg?r=1");
    ARK_CHECK(r_vfs_jacket.status_code == 200);
    ARK_CHECK(r_vfs_jacket.body == png_data);

    // Lua source & chart .aff files MUST remain strictly blocked from WebView
    ARK_CHECK(wv_svc.resolve_asset(h, "ark-mod://ark.chart_studio/main.lua").status_code == 403);
    ARK_CHECK(wv_svc.resolve_asset(h, "ark-mod://ark.chart_studio/_ark/vfs/songs/track_alpha/2.aff").status_code == 403);

    // 3. Exercise live JS -> Lua RPCs (detail telemetry, favorite, theme/lang/sfx prefs, pack hide, audio seek/fade, SFX)
    rec.evals.clear();
    wv_svc.post_js_message(h, R"({"type":"invoke","id":1,"method":"get_song_detail","payload":{"song_id":"track_alpha","diff":2,"auto_play":false}})");
    wv_svc.post_js_message(h, R"({"type":"invoke","id":2,"method":"toggle_favorite","payload":{"song_id":"track_alpha"}})");
    wv_svc.post_js_message(h, R"({"type":"invoke","id":3,"method":"update_ui_prefs","payload":{"web_theme":"dark","web_lang":"en","web_sfx":"crystal"}})");
    wv_svc.post_js_message(h, R"({"type":"invoke","id":4,"method":"set_pack_hidden","payload":{"pack_id":"single","hidden":true}})");
    wv_svc.post_js_message(h, R"({"type":"invoke","id":5,"method":"get_mod_settings_list","payload":{}})");
    wv_svc.post_js_message(h, R"({"type":"invoke","id":7,"method":"audio_seek","payload":{"ratio":0.5}})");
    wv_svc.post_js_message(h, R"({"type":"invoke","id":8,"method":"audio_fade_stop","payload":{"duration":0.2}})");
    wv_svc.post_js_message(h, R"({"type":"event","event":"sfx","payload":{"kind":"pack_open","id":13}})");
    wv_svc.drain_on_main_thread();
    step_studio_frames(24);

    bool saw_detail_telemetry = false;
    bool saw_mod_settings = false;
    for (const auto& [eh, js] : rec.evals) {
        if (eh == h && js.find("id:1,ok:true") != std::string::npos && js.find("Starlight Prism") != std::string::npos &&
            js.find("\"arctap\":2") != std::string::npos) {
            saw_detail_telemetry = true;
        }
        if (eh == h && js.find("id:5,ok:true") != std::string::npos && js.find("ark.chart_studio") != std::string::npos) {
            saw_mod_settings = true;
        }
    }
    ARK_CHECK(saw_detail_telemetry);
    ARK_CHECK(saw_mod_settings);

    const std::string verify_mutations =
        "local state = require('core.state')\n"
        "local ap = require('bridge.audio_preview')\n"
        "assert(state.data.favorites.track_alpha == true)\n"
        "assert(state.data.ui.web_theme == 'dark')\n"
        "assert(state.data.ui.web_lang == 'en')\n"
        "assert(state.data.ui.web_sfx == 'crystal')\n"
        "assert(ark.catalog.is_pack_hidden('single') == true)\n"
        "local st = ap.get_status()\n"
        "assert(type(st) == 'table' and st.progress == 0)\n";
    ARK_CHECK(lua.execute_script("ark.chart_studio", 0, verify_mutations, &err));
    ARK_CHECK(err.empty());

    // 4. Verify legacy CocosUI switch is removed and prepare_exit + finish_exit close WebView cleanly
    ARK_CHECK(r_js.body.find("switch_to_cocos") == std::string::npos);
    wv_svc.post_js_message(h, R"({"type":"invoke","id":6,"method":"prepare_exit","payload":{"mode":"return_parent"}})");
    wv_svc.post_js_message(h, R"({"type":"invoke","id":9,"method":"finish_exit","payload":{"mode":"return_parent"}})");
    wv_svc.drain_on_main_thread();
    step_studio_frames(6);

    const std::string verify_exit =
        "local web_shell = require('ui.web_shell')\n"
        "local shell = require('ui.shell')\n"
        "assert(web_shell.is_open() == false)\n"
        "shell.unmount(false)\n";
    ARK_CHECK(lua.execute_script("ark.chart_studio", 0, verify_exit, &err));
    ARK_CHECK(err.empty());

    wv_svc.shutdown();
    std::error_code rm_ec;
    fs::remove_all(tmp, rm_ec);
}

void test_security_audit_regressions() {
    using namespace ark::core;
    using namespace ark::runtime;

    // 1. P1 #1: ModScanner confines entry_script, native_entry, asset_root inside mod_dir
    {
        std::string err;
        ARK_CHECK(!ModScanner::parse_manifest_json(
            R"({"id":"evil.esc1","entry_script":"../outside.lua"})", "/mods/evil", &err).has_value());
        ARK_CHECK(!ModScanner::parse_manifest_json(
            R"({"id":"evil.esc2","entry_script":"/etc/passwd"})", "/mods/evil", &err).has_value());
        ARK_CHECK(!ModScanner::parse_manifest_json(
            R"({"id":"evil.esc3","native_entry":"../../libevil.so"})", "/mods/evil", &err).has_value());
        ARK_CHECK(!ModScanner::parse_manifest_json(
            R"({"id":"evil.esc4","asset_root":"../other_mod/assets"})", "/mods/evil", &err).has_value());
        ARK_CHECK(!ModScanner::parse_manifest_json(
            R"({"id":"evil.esc5","asset_root":"/tmp/abs"})", "/mods/evil", &err).has_value());
        auto ok_dot = ModScanner::parse_manifest_json(
            R"({"id":"ok.dot","entry_script":"main.lua","asset_root":"."})", "/mods/ok", &err);
        ARK_CHECK(ok_dot.has_value());
        ARK_CHECK(ok_dot->manifest.entry_script == "/mods/ok/main.lua");
        ARK_CHECK(ok_dot->manifest.asset_root == "/mods/ok");
    }

    // 2. P2 #5: HookArbitrationService epoch guard stops stale default_fallback from clobbering new claim
    {
        HookArbitrationService hooks;
        int fallback_calls = 0;
        HookPointDescriptor desc{};
        desc.id = "test.epoch.point";
        desc.allowed_modes = kHookModeReplace;
        ARK_CHECK(hooks.register_point(desc, [&]() { ++fallback_calls; }));

        ark::runtime::HookHandle h1 = kInvalidHookHandle;
        ark::runtime::HookHandle h2 = kInvalidHookHandle;
        auto r1 = hooks.claim_replace(
            "test.epoch.point", "mod.a", ClaimOptions{},
            [](HookPayload&) { return true; },
            [&](std::string_view) {
                // Re-entrantly install a new claim during mod.a's on_release!
                auto r2 = hooks.claim_replace(
                    "test.epoch.point", "mod.b", ClaimOptions{},
                    [](HookPayload&) { return true; });
                ARK_CHECK(r2.ok);
                h2 = r2.handle;
            });
        ARK_CHECK(r1.ok);
        h1 = r1.handle;
        ARK_CHECK(hooks.release(h1, "mod.a"));
        // mod.b claimed the slot during on_release, so default_fallback MUST NOT have fired!
        ARK_CHECK(fallback_calls == 0);
        ARK_CHECK(hooks.has_active_claim("test.epoch.point"));
        // Now releasing mod.b with no superseding claim MUST fire default_fallback!
        ARK_CHECK(hooks.release(h2, "mod.b"));
        ARK_CHECK(fallback_calls == 1);
    }

    // 3. P2 #6: ModBus::publish_binary waits for in-flight callback before unregister_mod returns
    {
        ModBus bus;
        std::atomic<bool> in_cb{false};
        std::atomic<bool> release_cb{false};
        std::atomic<bool> cb_finished{false};
        std::atomic<bool> unreg_finished{false};

        const uint64_t h = bus.subscribe_binary(
            "mod.bin_sub", "test.topic",
            [&](const ArkModBinaryEvent&) {
                in_cb.store(true, std::memory_order_release);
                while (!release_cb.load(std::memory_order_acquire)) {
                    std::this_thread::yield();
                }
                cb_finished.store(true, std::memory_order_release);
            });
        ARK_CHECK(h != 0);

        uint32_t payload = 42;
        std::thread pub_thread([&]() {
            ARK_CHECK(bus.publish_binary("sender", "test.topic", 1u, &payload, sizeof(payload)) == 1u);
        });
        while (!in_cb.load(std::memory_order_acquire)) {
            std::this_thread::yield();
        }
        std::thread unreg_thread([&]() {
            (void)bus.unregister_mod("mod.bin_sub");
            ARK_CHECK(cb_finished.load(std::memory_order_acquire));
            unreg_finished.store(true, std::memory_order_release);
        });
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
        ARK_CHECK(!unreg_finished.load(std::memory_order_acquire));
        release_cb.store(true, std::memory_order_release);
        pub_thread.join();
        unreg_thread.join();
        ARK_CHECK(unreg_finished.load(std::memory_order_acquire));
    }

    // 4. P2 #7: VFS dynamic_host_dir must not serve stale positive cache after file deletion
    {
        const fs::path tmp = make_temp_dir("vfs_dyn_cache");
        const fs::path f = tmp / "track.ogg";
        write_text_file(f, "OggS");

        class FsStorage final : public IStorageProvider {
        public:
            std::string mods_root_dir() const override { return {}; }
            std::string cache_dir() const override { return {}; }
            std::string logs_dir() const override { return {}; }
            bool file_exists(std::string_view p) const override {
                std::error_code ec;
                return fs::is_regular_file(core::path_from_utf8(p), ec);
            }
        } storage;

        VirtualFileSystem vfs(&storage);
        VfsMountOptions dyn_opts{};
        dyn_opts.dynamic_host_dir = true;
        ARK_CHECK(vfs.mount_directory("mod.dyn", 10, "songs/dyn", core::path_to_generic_utf8(tmp), dyn_opts));
        ARK_CHECK(vfs.resolve("songs/dyn/track.ogg").has_value());
        std::error_code ec;
        fs::remove(f, ec);
        // Without a mount_generation change, the deleted file MUST NOT remain cached!
        ARK_CHECK(!vfs.resolve("songs/dyn/track.ogg").has_value());
        fs::remove_all(tmp, ec);
    }

    // 5. P2 #9: Custom JSON-RPC methods enforce client mod_scope against method owner
    {
        IpcJsonRpcRouter router;
        router.set_session_token("tok-scope-check");
        router.authorize_dev_mod_scope("mod.a");
        router.authorize_dev_mod_scope("mod.b");
        std::string err;
        ARK_CHECK(router.register_custom_method(
            "mod.b", "b.secret",
            [](uint64_t, const json::JsonVal&) {
                IpcJsonRpcRouter::RpcCallResult r;
                r.ok = true;
                r.result = json::JsonVal{1.0};
                return r;
            },
            &err));
        const std::string hs_a = router.process_request_json(
            1, R"({"jsonrpc":"2.0","id":1,"method":"ark.handshake","params":{"protocol_version":"1.0","token":"tok-scope-check","mod_scope":["mod.a"]}})");
        ARK_CHECK(hs_a.find("\"authenticated\":true") != std::string::npos);
        const std::string denied = router.process_request_json(
            1, R"({"jsonrpc":"2.0","id":2,"method":"b.secret","params":{}})");
        ARK_CHECK(denied.find("-32005") != std::string::npos);
        const std::string hs_b = router.process_request_json(
            2, R"({"jsonrpc":"2.0","id":3,"method":"ark.handshake","params":{"protocol_version":"1.0","token":"tok-scope-check","mod_scope":["mod.b"]}})");
        ARK_CHECK(hs_b.find("\"authenticated\":true") != std::string::npos);
        const std::string allowed = router.process_request_json(
            2, R"({"jsonrpc":"2.0","id":4,"method":"b.secret","params":{}})");
        ARK_CHECK(allowed.find("\"result\":1") != std::string::npos);
    }
}

ARK_REGISTER_TEST(api_extensions, test_e3_store_watch_asset_describe_invalidation_and_theme_6k_restore);
ARK_REGISTER_TEST(api_extensions, test_live_catalog_official_pack_hiding_and_mod_unload_restore);
ARK_REGISTER_TEST(api_extensions, test_platform_copy_import_file_store_patch_and_data_dir_helpers);
ARK_REGISTER_TEST(api_extensions, test_chart_studio_mod_end_to_end);
ARK_REGISTER_TEST(api_extensions, test_chart_studio_webview_frontend_end_to_end);
ARK_REGISTER_TEST(api_extensions, test_security_audit_regressions);
ARK_REGISTER_TEST(api_extensions, test_platform_late_results_after_rebind);
ARK_REGISTER_TEST(api_extensions, test_platform_shutdown_joins_update_worker);
ARK_REGISTER_TEST(api_extensions, test_platform_terminal_delivery_and_shutdown);
ARK_REGISTER_TEST(api_extensions, test_vfs_rewrite_rules_protection_and_list_assets);
ARK_REGISTER_TEST(api_extensions, test_catalog_extended_metadata_bg_resolution_and_categories);
ARK_REGISTER_TEST(api_extensions, test_live_catalog_multi_diff_and_pack_lifecycle);
ARK_REGISTER_TEST(api_extensions, test_platform_image_processing_toast_and_key_guard);
ARK_REGISTER_TEST(api_extensions, test_input_block_key_routing_persistent_overlay_and_slider);
ARK_REGISTER_TEST(api_extensions, test_audio_dual_pitch_dsp_waveform_and_bgm_override);
ARK_REGISTER_TEST(api_extensions, test_gameplay_timing_policy_segment_lead_and_autoplay_window);

} // namespace ark::tests
