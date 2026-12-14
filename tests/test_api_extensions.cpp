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

#include "ark/core/rtti_resolver.hpp"
#include "ark/core/vfs.hpp"
#include "audio_service/fmod_audio_service.hpp"
#include "chart_service/catalog_service.hpp"
#include "chart_service/live_catalog_service.hpp"
#include "game/views.hpp"
#include "gameplay_service/gameplay_context.hpp"
#include "gameplay_service/gameplay_timing_service.hpp"
#include "i18n_theme_service/i18n_theme_service.hpp"
#include "input_pipeline/advanced_input_service.hpp"
#include "platform_bridge/platform_bridge_service.hpp"
#include "sandbox_service/online_sync_isolator.hpp"
#include "storage_service/mod_storage_service.hpp"
#include "ui_service/cocos_bridge.hpp"
#include "ui_service/scene_lifecycle_port.hpp"
#include "ui_service/touch_router_service.hpp"
#include "ui_service/tween_engine.hpp"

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

ARK_REGISTER_TEST(api_extensions, test_e3_store_watch_asset_describe_invalidation_and_theme_6k_restore);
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
