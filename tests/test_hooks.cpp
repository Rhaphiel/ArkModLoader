#include "support/test_assert.hpp"
#include "support/test_vfs_fixtures.hpp"

#include "support/test_elf.hpp"
#include "support/test_host_fixtures.hpp"

#include <algorithm>
#include <array>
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
#include "ark/core/arm64_trampoline.hpp"
#include "ark/core/binding_profile.hpp"
#include "ark/core/fs_utf8.hpp"
#include "ark/core/loader.hpp"
#include "ark_sdk.hpp"
#include "ark_gameplay_api.h"
#include "gameplay_service/gameplay_c_abi_bridge.hpp"
#include "ark/core/manifest.hpp"
#include "ark/core/rtti_resolver.hpp"
#include "ark/core/signature_resolver.hpp"
#include "ark/core/trampoline_slot_pool.hpp"
#include "ark/core/vfs.hpp"
#include "ark_extension_lifetime.hpp"
#include "host/c_abi_event_projection.hpp"
#include "host/typed_event_bus.hpp"
#include "cocos312/game_string.hpp"
#include "cocos312/node_abi.hpp"
#include "game/platform_bindings.hpp"
#include "game/targets.hpp"
#include "lifecycle/director_tick_service.hpp"
#include "mod_discovery/mod_scanner.hpp"
#include "note_pipeline/note_pipeline_service.hpp"
#include "sandbox_service/online_sync_isolator.hpp"
#include "storage_service/settings_registry.hpp"
#include "vfs_service/vfs_hook_service.hpp"

namespace ark::tests {

// -----------------------------------------------------------------------------
// Test 1: Virtual File System normalization, security & priority layering
// -----------------------------------------------------------------------------
void test_vfs_normalization_and_layering() {
    using ark::core::VirtualFileSystem;

    ARK_CHECK(VirtualFileSystem::normalize_virtual_path("///android_asset/img/bg.jpg") == "img/bg.jpg");
    ARK_CHECK(VirtualFileSystem::normalize_virtual_path("assets/songs/packlist") == "songs/packlist");
    ARK_CHECK(VirtualFileSystem::normalize_virtual_path("vfs://audio/calibrate.ogg") == "audio/calibrate.ogg");
    ARK_CHECK(VirtualFileSystem::normalize_virtual_path("\\img\\notes\\tap.png") == "img/notes/tap.png");
    ARK_CHECK(!VirtualFileSystem::normalize_virtual_path("../secret.txt").has_value());
    ARK_CHECK(!VirtualFileSystem::normalize_virtual_path("img/../../etc/passwd").has_value());
    ARK_CHECK(!VirtualFileSystem::normalize_virtual_path("").has_value());

    MockStorage storage;
    storage.existing_files.insert("/mods/skin_a/img/bg.jpg");
    storage.existing_files.insert("/mods/skin_b/img/bg.jpg");
    storage.existing_files.insert("/mods/skin_a/img/tap.png");
    storage.existing_files.insert("/mods/override_bg.jpg");

    VirtualFileSystem vfs(&storage);
    ARK_CHECK(vfs.mount_directory("skin_a", 10, "", "/mods/skin_a"));
    ARK_CHECK(vfs.mount_directory("skin_b", 20, "", "/mods/skin_b"));

    // Higher priority directory wins
    auto r1 = vfs.resolve("///android_asset/img/bg.jpg");
    ARK_CHECK(r1.has_value());
    ARK_CHECK(r1->owner_mod_id == "skin_b");
    ARK_CHECK(r1->host_path == "/mods/skin_b/img/bg.jpg");

    // Fallback to lower priority when higher priority does not provide file
    auto r2 = vfs.resolve("img/tap.png");
    ARK_CHECK(r2.has_value());
    ARK_CHECK(r2->owner_mod_id == "skin_a");

    // Exact file mount at same priority beats directory mount
    ARK_CHECK(vfs.mount_file("skin_b_exact", 20, "img/bg.jpg", "/mods/override_bg.jpg"));
    auto r3 = vfs.resolve("img/bg.jpg");
    ARK_CHECK(r3.has_value());
    ARK_CHECK(r3->host_path == "/mods/override_bg.jpg");

    // Unmount cleanly restores fallback
    vfs.unmount_mod("skin_b_exact");
    vfs.unmount_mod("skin_b");
    auto r4 = vfs.resolve("img/bg.jpg");
    ARK_CHECK(r4.has_value());
    ARK_CHECK(r4->owner_mod_id == "skin_a");
    ARK_CHECK(!r4->is_virtual_alias);

    // Virtual asset alias (vfs://...) resolves without requiring host disk file existence
    ARK_CHECK(!vfs.mount_file("custom_pack", 10, "songs/pack/1080_select_custom.png", "vfs://../escape.png"));
    ARK_CHECK(!vfs.mount_file("custom_pack", 10, "songs/pack/1080_select_custom.png", "vfs://songs/pack/1080_select_custom.png"));
    ARK_CHECK(vfs.mount_file("custom_pack:pack_cover", 10,
                             "songs/pack/1080_select_custom.png",
                             "vfs://assets/songs/pack/1080_select_base.png"));
    auto r_alias = vfs.resolve("assets/songs/pack/1080_select_custom.png");
    ARK_CHECK(r_alias.has_value());
    ARK_CHECK(r_alias->is_virtual_alias);
    ARK_CHECK(r_alias->host_path == "songs/pack/1080_select_base.png");

    // Higher-priority real host file overrides virtual alias; unmounting restores alias
    ARK_CHECK(vfs.mount_file("custom_pack:user_cover", 20,
                             "songs/pack/1080_select_custom.png",
                             "/mods/override_bg.jpg"));
    auto r_override = vfs.resolve("songs/pack/1080_select_custom.png");
    ARK_CHECK(r_override.has_value());
    ARK_CHECK(!r_override->is_virtual_alias);
    ARK_CHECK(r_override->host_path == "/mods/override_bg.jpg");
    vfs.unmount_mod("custom_pack:user_cover");
    auto r_restored = vfs.resolve("songs/pack/1080_select_custom.png");
    ARK_CHECK(r_restored.has_value() && r_restored->is_virtual_alias);
    ARK_CHECK(r_restored->host_path == "songs/pack/1080_select_base.png");

    // Real-disk directory index, resolve cache, invalidate_caches(), and **/suffix rewrite fast-path
    {
        struct CountingDiskStorage final : ark::core::IStorageProvider {
            mutable std::atomic<size_t> exists_calls{0};
            std::string mods_root_dir() const override { return ""; }
            std::string cache_dir() const override { return ""; }
            std::string logs_dir() const override { return ""; }
            bool file_exists(std::string_view host_path) const override {
                exists_calls.fetch_add(1, std::memory_order_relaxed);
                std::error_code ec;
                return std::filesystem::is_regular_file(std::filesystem::path(host_path), ec);
            }
        };

        namespace fs = std::filesystem;
        const fs::path tmp = fs::temp_directory_path() / "ark_vfs_cache_index_test";
        std::error_code ec;
        fs::remove_all(tmp, ec);
        fs::create_directories(tmp / "songs" / "test_song", ec);
        {
            std::ofstream(tmp / "songs" / "test_song" / "3.aff", std::ios::binary) << "AudioOffset:0\n-\n";
        }

        CountingDiskStorage disk_storage;
        VirtualFileSystem disk_vfs(&disk_storage);
        ARK_CHECK(disk_vfs.mount_directory("test.vfs_disk", 100, "", tmp.generic_string()));

        ark::core::VfsRewriteRuleSpec rw{};
        rw.mod_id = "test.vfs_disk:video";
        rw.priority = 100;
        rw.match_mode = ark::core::VfsRewriteMatchMode::Glob;
        rw.pattern = "**/hascome_video.mp4";
        rw.target = "vfs://songs/hascome/video.mp4";
        ARK_CHECK(disk_vfs.add_rewrite_rule(rw) != 0);

        // First lookup indexes dir once; dir_index_cache_ confirms regular file without redundant stat calls
        auto h1 = disk_vfs.resolve("songs/test_song/3.aff");
        ARK_CHECK(h1.has_value());
        const size_t after_first_hit = disk_storage.exists_calls.load();
        ARK_CHECK(after_first_hit == 0);
        for (int i = 0; i < 8; ++i) {
            ARK_CHECK(disk_vfs.resolve("songs/test_song/3.aff").has_value());
        }
        ARK_CHECK(disk_storage.exists_calls.load() == after_first_hit);

        // Missing files in the same already-indexed directory require ZERO storage_->file_exists calls!
        ARK_CHECK(!disk_vfs.resolve("songs/test_song/0.aff").has_value());
        ARK_CHECK(!disk_vfs.resolve("songs/test_song/1.aff").has_value());
        ARK_CHECK(!disk_vfs.resolve("songs/test_song/2.aff").has_value());
        ARK_CHECK(disk_storage.exists_calls.load() == after_first_hit);

        // Adding a new file on disk + invalidate_caches() discovers it immediately
        {
            std::ofstream(tmp / "songs" / "test_song" / "2.aff", std::ios::binary) << "AudioOffset:0\n-\n";
        }
        disk_vfs.invalidate_caches();
        ARK_CHECK(disk_vfs.resolve("songs/test_song/2.aff").has_value());

        // Pre-compiled **/suffix fast-path matches exact and nested paths, rejects partial segment suffix
        auto rw_hit1 = disk_vfs.resolve("private/dl/hascome_video.mp4");
        ARK_CHECK(rw_hit1.has_value() && rw_hit1->is_virtual_alias && rw_hit1->host_path == "songs/hascome/video.mp4");
        auto rw_hit2 = disk_vfs.resolve("hascome_video.mp4");
        ARK_CHECK(rw_hit2.has_value() && rw_hit2->is_virtual_alias && rw_hit2->host_path == "songs/hascome/video.mp4");
        ARK_CHECK(!disk_vfs.resolve("private/dl/not_hascome_video.mp4").has_value());

        // Dynamic host directory mount never negative-caches misses: newly synced file appears immediately
        const fs::path dyn_dir = tmp / "dyn_sync";
        fs::create_directories(dyn_dir, ec);
        ARK_CHECK(disk_vfs.mount_directory("test.dyn_sync", 150, "dyn",
                                           ark::core::path_to_generic_utf8(dyn_dir),
                                           ark::core::VfsMountOptions{.dynamic_host_dir = true}));
        ARK_CHECK(!disk_vfs.resolve("dyn/hot.lua").has_value());
        {
            std::ofstream(dyn_dir / "hot.lua", std::ios::binary) << "return 1\n";
        }
        ARK_CHECK(disk_vfs.resolve("dyn/hot.lua").has_value());

        // Two-generation resolve cache rotation at 8,192 keeps prior entries hot in `prev`
        CountingDiskStorage gen_storage;
        VirtualFileSystem gen_vfs(&gen_storage);
        ARK_CHECK(gen_vfs.mount_directory("test.gen", 10, "", ark::core::path_to_generic_utf8(tmp)));
        ARK_CHECK(gen_vfs.resolve("songs/test_song/3.aff").has_value());
        for (int i = 0; i < 8200; ++i) {
            (void)gen_vfs.resolve("songs/test_song/missing_" + std::to_string(i) + ".aff");
        }
        const size_t calls_before = gen_storage.exists_calls.load();
        ARK_CHECK(gen_vfs.resolve("songs/test_song/3.aff").has_value());
        ARK_CHECK(gen_storage.exists_calls.load() == calls_before);

        // Concurrent resolve() readers vs mount/unmount/set_active_scene writers
        std::atomic<bool> stop{false};
        std::thread writer([&]() {
            for (int i = 0; i < 64; ++i) {
                disk_vfs.mount_file("test.race", 5, "race/item.txt", "/mock/item.txt");
                disk_vfs.set_active_scene((i & 1) ? "GameScene" : "SongSelectScene");
                disk_vfs.unmount_mod("test.race");
            }
            stop.store(true, std::memory_order_release);
        });
        while (!stop.load(std::memory_order_acquire)) {
            (void)disk_vfs.resolve("songs/test_song/3.aff");
            (void)disk_vfs.resolve("race/item.txt");
        }
        writer.join();

        // Non-ASCII CJK + Emoji UTF-8 path round-trip via core/fs_utf8.hpp
        const std::string u8_dir = ark::core::path_to_generic_utf8(tmp) + "/测试目录_\xF0\x9F\x8E\xB5";
        const std::string u8_file = u8_dir + "/谱面_日本語.txt";
        fs::create_directories(ark::core::path_from_utf8(u8_dir), ec);
        ARK_CHECK(!ec);
        {
            std::ofstream ofs(ark::core::path_from_utf8(u8_file), std::ios::binary);
            ofs << "utf8_ok";
        }
        ARK_CHECK(ark::core::path_to_generic_utf8(ark::core::path_from_utf8(u8_file)) == u8_file);
        VirtualFileSystem u8_vfs;
        ARK_CHECK(u8_vfs.mount_directory("test.u8", 50, "u8", u8_dir));
        auto u8_res = u8_vfs.resolve("u8/谱面_日本語.txt");
        ARK_CHECK(u8_res.has_value());
        std::ifstream u8_in(ark::core::path_from_utf8(u8_res->host_path), std::ios::binary);
        std::string u8_content;
        std::getline(u8_in, u8_content);
        ARK_CHECK(u8_content == "utf8_ok");

        fs::remove_all(tmp, ec);
    }
}

// -----------------------------------------------------------------------------
// Test 2: Manifest dependency sorting, cycle detection & Offline Sandbox Guard
// -----------------------------------------------------------------------------
void test_manifest_resolution_and_sandbox() {
    using namespace ark::core;

    auto v1 = SemVer::parse("1.2.3");
    auto v2 = SemVer::parse("v1.3.0-beta");
    ARK_CHECK(v1.has_value() && v2.has_value());
    ARK_CHECK(*v1 < *v2);

    // Cosmetic + read-only HUD should stay in STANDARD sandbox mode
    ModManifest skin;
    skin.id = "cosmetic.skin";
    skin.version = {1, 0, 0};
    skin.capabilities = ARK_CAP_VFS_OVERLAY;

    ModManifest hud;
    hud.id = "hud.early_late";
    hud.version = {1, 0, 0};
    hud.capabilities = ARK_CAP_HUD_OVERLAY;
    hud.dependencies.push_back({"cosmetic.skin", {1, 0, 0}});

    LoadPlan p1 = ModResolver::resolve({hud, skin});
    ARK_CHECK(p1.ok());
    ARK_CHECK(!p1.offline_sandbox_required);
    ARK_CHECK(p1.ordered_mods.size() == 2);
    ARK_CHECK(p1.ordered_mods[0].id == "cosmetic.skin");
    ARK_CHECK(p1.ordered_mods[1].id == "hud.early_late");

    // Custom chart / practice / anomaly mods MUST trigger OFFLINE sandbox
    ModManifest anomaly;
    anomaly.id = "gameplay.anomaly_editor";
    anomaly.version = {0, 1, 0};
    anomaly.capabilities = ARK_CAP_ANOMALY_VISUAL | ARK_CAP_TIMELINE_CONTROL;
    LoadPlan p2 = ModResolver::resolve({skin, anomaly});
    ARK_CHECK(p2.ok());
    ARK_CHECK(p2.offline_sandbox_required);

    // Cycle detection
    ModManifest cyc_a{};
    cyc_a.id = "cyc.a";
    cyc_a.name = "A";
    cyc_a.version = {1, 0, 0};
    cyc_a.dependencies = {{"cyc.b", {1, 0, 0}}};
    ModManifest cyc_b{};
    cyc_b.id = "cyc.b";
    cyc_b.name = "B";
    cyc_b.version = {1, 0, 0};
    cyc_b.dependencies = {{"cyc.a", {1, 0, 0}}};
    LoadPlan p3 = ModResolver::resolve({cyc_a, cyc_b});
    ARK_CHECK(!p3.ok());
}

// -----------------------------------------------------------------------------
// Test 4: Offline ELF64 AArch64 integration test against clean libcocos2dcpp.so
// -----------------------------------------------------------------------------

void test_rtti_resolver_against_clean_baseline_so() {
    const std::string so_path = ark::tests::find_baseline_so_path();
    if (so_path.empty()) {
        ARK_SKIP("clean baseline libcocos2dcpp.so not present");
    }
    auto img = std::make_unique<OfflineElf64Image>();
    ARK_CHECK(img->load(so_path));

    ark::core::ArkLoader loader(
        std::move(img),
        std::make_unique<NullHookBackend>(),
        std::make_unique<ConsoleLogger>(),
        std::make_unique<MockStorage>());

    ark::core::ModManifest test_mod;
    test_mod.id = "example.custom_chart_and_anomaly";
    test_mod.version = {0, 1, 0};
    test_mod.capabilities = ARK_CAP_CUSTOM_CHART | ARK_CAP_ANOMALY_VISUAL;

    ARK_CHECK(loader.early_init({test_mod}, {}, ark::bindings::probe_arcaea_core_targets));
    const auto& diag = loader.diagnostics();
    ARK_CHECK(diag.healthy);
    ARK_CHECK(diag.build_id == "74c3213a586506c8178cce7b5e21e6abe2cc01df");
    ARK_CHECK(diag.total_rtti_classes == 909);
    ARK_CHECK(diag.special_scene_count == 23);
    ARK_CHECK(loader.sandbox_mode() == ARK_SANDBOX_OFFLINE);

    // Verify FileUtilsAndroid vs FileUtils (exact 53 slots, 10 overrides)
    const auto* fua = loader.resolver().find_class(ark::bindings::CoreTargetNames::kFileUtilsAndroid);
    const auto* fu  = loader.resolver().find_class(ark::bindings::CoreTargetNames::kCocosFileUtils);
    ARK_CHECK(fua != nullptr && fu != nullptr);
    ARK_CHECK(fua->vfunc_count() == 53);
    ARK_CHECK(fu->vfunc_count() == 53);
    auto fu_diffs = loader.resolver().diff_overrides(
        ark::bindings::CoreTargetNames::kFileUtilsAndroid,
        ark::bindings::CoreTargetNames::kCocosFileUtils);
    ARK_CHECK(fu_diffs.size() == 10);

    // Verify AppDelegate vs Application (exact 13 slots, 6 overrides incl. slot 2 applicationDidFinishLaunching)
    auto app_diffs = loader.resolver().diff_overrides(
        ark::bindings::CoreTargetNames::kAppDelegate,
        ark::bindings::CoreTargetNames::kCocosApplication);
    ARK_CHECK(app_diffs.size() == 6);
    bool found_did_finish = false;
    for (const auto& d : app_diffs) {
        if (d.slot_index == ark::bindings::AppDelegateSlots::kApplicationDidFinishLaunching) {
            found_did_finish = true;
        }
    }
    ARK_CHECK(found_did_finish);

    // Verify runtime anomaly subclassing (SpecialSceneGrievousLadyTrigger -> GameScene)
    auto anom_diffs = loader.resolver().diff_overrides("SpecialSceneGrievousLadyTrigger", "GameScene");
    ARK_CHECK(anom_diffs.size() == 16);
}

// -----------------------------------------------------------------------------
// Test 5: GameStdString 24-byte libc++ ABI bridge (SSO + heap assign)
// -----------------------------------------------------------------------------
void test_game_std_string_abi_bridge() {
    using namespace ark::bindings;

    // Short SSO string (<= 22 bytes) requires no allocator
    GameStdStringBridge::bind_assign_fn(nullptr);
    GameStdString s_short{};
    ARK_CHECK(GameStdStringBridge::init_from_view(&s_short, "img/tap_note.png"));
    ARK_CHECK(!s_short.is_long());
    ARK_CHECK(s_short.size() == 16);
    ARK_CHECK(s_short.view() == "img/tap_note.png");

    // Long string (> 22 bytes) fails safely if allocator unbound
    const std::string long_path = "/sdcard/Android/data/moe.low.arc/files/arkmodloader/mods/skin/img/bg.jpg";
    GameStdString s_long{};
    ARK_CHECK(!GameStdStringBridge::init_from_view(&s_long, long_path));

    // Once game assign symbol is bound, long strings succeed via host allocator
    GameStdStringBridge::bind_assign_fn(&mock_game_string_assign);
    ARK_CHECK(GameStdStringBridge::init_from_view(&s_long, long_path));
    ARK_CHECK(s_long.is_long());
    ARK_CHECK(s_long.size() == long_path.size());
    ARK_CHECK(s_long.view() == long_path);
}

// -----------------------------------------------------------------------------
// Test 6: ModScanner mod.json parser & Sandbox capability extraction
// -----------------------------------------------------------------------------
void test_mod_scanner_json_and_directory() {
    using ark::runtime::ModScanner;

    const char* json_sample = R"({
      "id": "demo.practice_and_anomaly",
      "name": "Practice + Anomaly Pack",
      "version": "1.2.0",
      "enabled": true,
      "priority": 50,
      "asset_root": "custom_assets",
      "capabilities": ["vfs_overlay", "timeline_control", "anomaly_visual"],
      "dependencies": {
        "core.base_skin": "0.1.0"
      }
    })";

    std::string err;
    auto parsed = ModScanner::parse_manifest_json(json_sample, "/sdcard/mods/demo", &err);
    ARK_CHECK(parsed.has_value());
    ARK_CHECK(parsed->enabled);
    ARK_CHECK(parsed->manifest.id == "demo.practice_and_anomaly");
    ARK_CHECK(parsed->manifest.priority == 50);
    ARK_CHECK(parsed->manifest.asset_root == "/sdcard/mods/demo/custom_assets");
    ARK_CHECK(parsed->manifest.requires_offline_sandbox());
    ARK_CHECK(parsed->manifest.dependencies.size() == 1);
    ARK_CHECK(parsed->manifest.dependencies[0].id == "core.base_skin");

    auto legacy = ModScanner::parse_manifest_json(R"({"id":"old.hud","entry":"main.lua"})", "/m");
    ARK_CHECK(legacy && legacy->manifest.entry_script == "/m/main.lua");
    auto canonical = ModScanner::parse_manifest_json(
        R"({"id":"new.hud","entry":"old.lua","entry_script":"main.lua"})", "/m");
    ARK_CHECK(canonical && canonical->manifest.entry_script == "/m/main.lua");

    // Disabled mod flag
    auto disabled = ModScanner::parse_manifest_json(
        R"({"id":"off.mod","enabled":false,"capabilities":["vfs_overlay"]})", "/m");
    ARK_CHECK(disabled.has_value());
    ARK_CHECK(!disabled->enabled);
    ARK_CHECK(!disabled->manifest.requires_offline_sandbox());

    // Malformed JSON rejected cleanly
    ARK_CHECK(!ModScanner::parse_manifest_json("{bad json", "/m", &err).has_value());
}

// -----------------------------------------------------------------------------
// Test 7: VfsHookService end-to-end against a live 53-slot FileUtils vtable
// -----------------------------------------------------------------------------

void test_vfs_hook_service_live_vtable() {
    using namespace ark::bindings;
    using namespace ark::core;
    using namespace ark::runtime;

    GameStdStringBridge::bind_assign_fn(&mock_game_string_assign);

    void* fake_vtable[FileUtilsSlots::kExpectedSlotCount]{};
    fake_vtable[FileUtilsSlots::kPurgeCachedEntries]  = reinterpret_cast<void*>(&mock_purge_cached_entries);
    fake_vtable[FileUtilsSlots::kFullPathForFilename] = reinterpret_cast<void*>(&mock_orig_full_path);
    fake_vtable[FileUtilsSlots::kIsFileExistInternal] = reinterpret_cast<void*>(&mock_orig_is_file_exist);

    MockStorage storage;
    const std::string host_skin = "/sdcard/Android/data/moe.low.arc/files/arkmodloader/mods/skin/img/bg.jpg";
    storage.existing_files.insert(host_skin);

    VirtualFileSystem vfs(&storage);
    ARK_CHECK(vfs.mount_directory("skin", 100, "", "/sdcard/Android/data/moe.low.arc/files/arkmodloader/mods/skin"));

    DummyBinaryImage img;
    RttiResolver resolver(img);
    WritableVTableHookBackend hooks;
    ark::core::NativeHookRegistry hook_reg(&img, &hooks);
    VfsHookService svc(img, resolver, hook_reg, vfs);

    ARK_CHECK(svc.install_on_vtable(fake_vtable, FileUtilsSlots::kExpectedSlotCount));
    ARK_CHECK(svc.installed());

    using FullPathFn = GameStdString (*)(const void*, const GameStdString*);
    using ExistFn = bool (*)(const void*, const GameStdString*);
    auto call_full_path = reinterpret_cast<FullPathFn>(fake_vtable[FileUtilsSlots::kFullPathForFilename]);
    auto call_exist = reinterpret_cast<ExistFn>(fake_vtable[FileUtilsSlots::kIsFileExistInternal]);

    int dummy_fu_obj = 0;

    // 1. Overridden texture -> returns absolute external storage path!
    GameStdString req_hit{};
    ARK_CHECK(GameStdStringBridge::init_from_view(&req_hit, "img/bg.jpg"));
    GameStdString res_hit = call_full_path(&dummy_fu_obj, &req_hit);
    ARK_CHECK(res_hit.view() == host_skin);
    ARK_CHECK(call_exist(&dummy_fu_obj, &req_hit) == true);

    // 2. Non-overridden asset -> falls through cleanly to original FileUtils!
    GameStdString req_miss{};
    ARK_CHECK(GameStdStringBridge::init_from_view(&req_miss, "img/unmodified.png"));
    GameStdString res_miss = call_full_path(&dummy_fu_obj, &req_miss);
    ARK_CHECK(res_miss.view() == "assets/img/unmodified.png");
    ARK_CHECK(call_exist(&dummy_fu_obj, &req_miss) == false);

    // 2b. Virtual alias (vfs://...) redirects fullPathForFilename to orig(target_vpath) and forwards isFileExistInternal
    auto alias_is_exist_orig = [](const void*, const GameStdString* path) -> bool {
        const auto v = path->view();
        return v == "songs/pack/1080_select_base.png" || v == "assets/songs/pack/1080_select_base.png";
    };
    svc.uninstall();
    fake_vtable[FileUtilsSlots::kIsFileExistInternal] = reinterpret_cast<void*>(+alias_is_exist_orig);
    ARK_CHECK(svc.install_on_vtable(fake_vtable, FileUtilsSlots::kExpectedSlotCount));
    call_full_path = reinterpret_cast<FullPathFn>(fake_vtable[FileUtilsSlots::kFullPathForFilename]);
    call_exist = reinterpret_cast<ExistFn>(fake_vtable[FileUtilsSlots::kIsFileExistInternal]);

    ARK_CHECK(vfs.mount_file("custom_pack:pack_cover", 10,
                             "songs/pack/1080_select_custom.png",
                             "vfs://songs/pack/1080_select_base.png"));
    ARK_CHECK(vfs.mount_file("custom_pack:pack_cover", 10,
                             "songs/pack/1080_select_missing.png",
                             "vfs://songs/pack/1080_select_nonexistent.png"));

    GameStdString req_alias{};
    ARK_CHECK(GameStdStringBridge::init_from_view(&req_alias, "songs/pack/1080_select_custom.png"));
    GameStdString res_alias = call_full_path(&dummy_fu_obj, &req_alias);
    ARK_CHECK(res_alias.view() == "assets/songs/pack/1080_select_base.png");
    ARK_CHECK(call_exist(&dummy_fu_obj, &req_alias) == true);

    GameStdString req_alias_missing{};
    ARK_CHECK(GameStdStringBridge::init_from_view(&req_alias_missing, "songs/pack/1080_select_missing.png"));
    ARK_CHECK(call_exist(&dummy_fu_obj, &req_alias_missing) == false);

    // 3. Hot-reload cache purge calls original FileUtils::purgeCachedEntries (slot[2])
    g_purge_calls = 0;
    ARK_CHECK(svc.purge_game_path_cache());
    ARK_CHECK(g_purge_calls == 1);

    // 4. Stats & clean uninstall restore vtable pointers
    auto st = svc.stats();
    ARK_CHECK(st.full_path_hits == 1);
    ARK_CHECK(st.full_path_misses == 0);
    ARK_CHECK(st.exist_hits == 1);

    svc.uninstall();
    ARK_CHECK(fake_vtable[FileUtilsSlots::kFullPathForFilename] == reinterpret_cast<void*>(&mock_orig_full_path));
    ARK_CHECK(fake_vtable[FileUtilsSlots::kIsFileExistInternal] == reinterpret_cast<void*>(+alias_is_exist_orig));
}

// -----------------------------------------------------------------------------
// Test 12: SignatureResolver 16-byte verification & pattern scan on clean .so
// -----------------------------------------------------------------------------
void test_signature_resolver_against_clean_baseline_so() {
    const std::string so_path = ark::tests::find_baseline_so_path();
    if (so_path.empty()) {
        ARK_SKIP("clean baseline libcocos2dcpp.so not present");
    }
    OfflineElf64Image img;
    ARK_CHECK(img.load(so_path));

    using namespace ark::core;
    SignatureResolver sig(img);

    const VerifiedEntry kEntries[] = {
        {"song_parser",  0x9AAE78,  {0xe9,0x23,0xb9,0x6d,0xfd,0x7b,0x01,0xa9,0xfc,0x6f,0x02,0xa9,0xfa,0x67,0x03,0xa9}},
        {"aff_path",     0x1687ED0, {0xff,0x83,0x03,0xd1,0xfd,0x7b,0x0b,0xa9,0xf6,0x57,0x0c,0xa9,0xf4,0x4f,0x0d,0xa9}},
        {"audio_path",   0x1850E44, {0xff,0x43,0x05,0xd1,0xfd,0x7b,0x10,0xa9,0xfc,0x8b,0x00,0xf9,0xf8,0x5f,0x12,0xa9}},
        {"settings_row", 0xF98D20,  {0xff,0x03,0x02,0xd1,0xfd,0x7b,0x02,0xa9,0xfb,0x1b,0x00,0xf9,0xfa,0x67,0x04,0xa9}},
        {"parse_ast",    0x97C724,  {0xff,0x43,0x03,0xd1,0xfd,0x7b,0x08,0xa9,0xf9,0x4b,0x00,0xf9,0xf8,0x5f,0x0a,0xa9}},
        {"parse_group",  0x133ACA4, {0xff,0xc3,0x03,0xd1,0xfd,0x7b,0x09,0xa9,0xfc,0x6f,0x0a,0xa9,0xfa,0x67,0x0b,0xa9}},
        ark::bindings::GameplaySeams::kModelDelegateNoteMissedThunk,
        ark::bindings::GameplaySeams::kModelDelegateNoteJudgedThunk,
    };

    for (const auto& e : kEntries) {
        auto addr = sig.verify_entry(e);
        ARK_CHECK(addr.has_value());
        if (e.rva) ARK_CHECK(*addr == *e.rva);
    }

    // Also verify all 15 Cocos2d-x 3.12 engine factory signatures from node_abi.hpp!
    using ark::bindings::CocosFactorySignatures;
    const VerifiedEntry kCocosFactories[] = {
        CocosFactorySignatures::kDirectorGetInstance,
        CocosFactorySignatures::kFileUtilsGetInstance,
        CocosFactorySignatures::kRefRetain,
        CocosFactorySignatures::kRefRelease,
        CocosFactorySignatures::kCSLoaderCreateNode,
        CocosFactorySignatures::kSpriteCreate,
        CocosFactorySignatures::kSpriteSetTexture,
        CocosFactorySignatures::kShaderCreate,
        CocosFactorySignatures::kShaderSetFloat,
        CocosFactorySignatures::kShaderSetVec2,
        CocosFactorySignatures::kShaderSetVec4,
        CocosFactorySignatures::kVisibleSize,
        CocosFactorySignatures::kCurrentTimeMs,
        CocosFactorySignatures::kSettingsRowFactory,
        CocosFactorySignatures::kSettingsTabContent,
        CocosFactorySignatures::kTextSetString,
        CocosFactorySignatures::kTextGetString,
        CocosFactorySignatures::kSpriteCreateFile,
        CocosFactorySignatures::kUiButtonCreate,
        CocosFactorySignatures::kWidgetAddClickListener,
    };
    for (const auto& f : kCocosFactories) {
        auto addr = sig.verify_entry(f);
        ARK_CHECK(addr.has_value());
    }

    // Mismatched signature MUST be rejected (prevents version-drift crash)
    VerifiedEntry bad = kEntries[0];
    bad.expected_bytes[0] ^= 0xFF;
    ARK_CHECK(!sig.verify_entry(bad).has_value());

    // Wildcard pattern scan locates song_parser cleanly even with shifted/unknown RVA
    auto hits = sig.scan_pattern("E9 23 B9 6D FD 7B 01 A9 FC 6F ?? A9 FA 67 03 A9");
    ARK_CHECK(!hits.empty());
    bool found_song_parser = false;
    for (auto h : hits) if (h == 0x9AAE78) found_song_parser = true;
    ARK_CHECK(found_song_parser);
}

void test_arm64_binding_relocation() {
    using namespace ark::core;
    using ark::bindings::CocosFactorySignatures;
    class RelocationFixture final : public IBinaryImage {
    public:
        std::string image_name() const override { return "relocation-fixture"; }
        std::string build_id() const override { return "4a7e183af00d1234567890123456789012345678"; }
        uintptr_t base_address() const override { return 0x1000; }
        std::optional<SectionView> text_section() const override {
            return SectionView{".text", 0x2000, code.data(), code.size()};
        }
        std::optional<SectionView> rodata_section() const override {
            return SectionView{".rodata", 0x3000, strings.data(), strings.size()};
        }
        std::optional<SectionView> relro_section() const override { return std::nullopt; }
        std::optional<uintptr_t> read_relro_pointer(uintptr_t) const override { return std::nullopt; }
        void* find_exported_symbol(std::string_view) const override { return nullptr; }

        std::array<uint8_t, 256> code{};
        std::array<uint8_t, 48> strings{};
    } image;

    const auto* baseline = BindingProfileLoader::baseline_profile();
    ARK_CHECK(baseline);
    const auto* visible = baseline->find_symbol(CocosFactorySignatures::kVisibleSize.name);
    ARK_CHECK(visible && visible->relocation);

    constexpr std::array<uint8_t, 24> kTail = {
        0x75, 0x5a, 0x00, 0xd0, 0xa9, 0x56, 0x42, 0xf9, 0xf3, 0x03, 0x08, 0xaa,
        0xe9, 0x01, 0x00, 0xb5, 0xa1, 0x57, 0x00, 0xf0, 0x21, 0x20, 0x44, 0xf9,
    };
    constexpr size_t kShiftedOffset = 0x20;
    constexpr size_t kDuplicateOffset = 0x80;
    constexpr uintptr_t kShiftedRva = 0x1020;
    constexpr uintptr_t kShiftedAddr = 0x2020;
    auto* shifted = image.code.data() + kShiftedOffset;
    auto* duplicate = image.code.data() + kDuplicateOffset;
    std::ranges::copy(visible->expected_bytes, shifted);
    std::ranges::copy(kTail, shifted + visible->expected_bytes.size());
    shifted[16] ^= 0x40; // Only a masked byte changes.

    const auto draft_dir = std::filesystem::temp_directory_path() /
        ("ark_relocation_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    const auto found = BindingProfileLoader::load_for_image(image, "android-arm64", "arm64-v8a", draft_dir.string());
    ARK_CHECK(!found.exact_build_match && found.profile->source == "relocated");
    ARK_CHECK(found.profile->code_patches.empty());
    ARK_CHECK(SignatureResolver(image, found.profile).verify_entry(CocosFactorySignatures::kVisibleSize) == kShiftedAddr);
    constexpr std::string_view kUniqueTailPattern = "35 5A 00 D0";
    ARK_CHECK(SignatureResolver(image).scan_pattern(kUniqueTailPattern, 2).size() == 1u);
    ARK_CHECK(!SignatureResolver(image, found.profile).resolve_or_scan(
        CocosFactorySignatures::kDrawNodeCreate, kUniqueTailPattern));
    const auto draft = draft_dir / ("android-arm64-" + image.build_id() + ".profile.draft.json");
    const auto renamed = draft_dir / ("android-arm64-" + image.build_id() + ".profile.json");
    const auto read_draft = [&] {
        std::ifstream file(draft, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(file), {});
    };
    const auto draft_json = read_draft();
    ARK_CHECK(draft_json.find("\"review_required\":true") != std::string::npos);
    ARK_CHECK(draft_json.find("0x1020") != std::string::npos);
    std::ofstream(renamed, std::ios::binary) << draft_json;
    const auto retried = BindingProfileLoader::load_for_image(image, "android-arm64", "arm64-v8a", draft_dir.string());
    ARK_CHECK(!retried.exact_build_match && retried.profile->source == "relocated");
    ARK_CHECK(read_draft() == draft_json);
    std::filesystem::remove(renamed);
    std::filesystem::remove(draft);
    std::filesystem::remove(draft_dir);
    ARK_CHECK(!BindingProfileLoader::load_for_image(image, "android-arm64", "x86_64").profile->find_symbol(
        CocosFactorySignatures::kVisibleSize.name));
    ARK_CHECK(!found.profile->find_symbol(CocosFactorySignatures::kDrawNodeCreate.name));

    constexpr size_t kSpan = 16 + kTail.size();
    std::copy_n(shifted, kSpan, duplicate);
    const auto rejected = BindingProfileLoader::load_for_image(image, "android-arm64", "arm64-v8a");
    ARK_CHECK(rejected.profile->source == "unmatched");
    const auto* ambiguous = rejected.profile->find_symbol(CocosFactorySignatures::kVisibleSize.name);
    ARK_CHECK(ambiguous && ambiguous->disabled);
    ARK_CHECK(!SignatureResolver(image, rejected.profile).verify_entry(CocosFactorySignatures::kVisibleSize));
    ARK_CHECK(relocate_arm64_binding(image, *visible).evidence == BindingEvidence::Ambiguous);

    // Confirm a string xref inside the masked span. The second candidate points to a suffix.
    const std::array<uint8_t, 8> xref{0x09, 0x00, 0x00, 0xb0, 0x29, 0x41, 0x00, 0x91};
    std::ranges::copy(xref, shifted + 32);
    std::ranges::copy(xref, duplicate + 32);
    duplicate[37] = 0x81; // ADD X9, X9, #0x20.
    std::memcpy(image.strings.data() + 0x10, "anchor", 7);
    std::memcpy(image.strings.data() + 0x1f, "xanchor", 8);
    auto anchored = *visible;
    anchored.relocation->rodata_anchor = "anchor";
    const auto anchored_match = relocate_arm64_binding(image, anchored);
    ARK_CHECK(anchored_match.rva == kShiftedRva && anchored_match.evidence == BindingEvidence::RodataSignature);
    anchored.relocation->rtti_name = "MissingClass";
    ARK_CHECK(!relocate_arm64_binding(image, anchored).rva);

    shifted[0] ^= 1;
    anchored.relocation->rtti_name.clear();
    ARK_CHECK(!relocate_arm64_binding(image, anchored).rva);

    // Validate the runtime matcher against the same clean baseline used by Tier 1.
    const std::string so_path = ark::tests::find_baseline_so_path();
    if (so_path.empty()) {
        ARK_NOTE_SKIPPED_BASELINE_SO("test_arm64_binding_relocation");
        return;
    }
    OfflineElf64Image clean;
    ARK_CHECK(clean.load(so_path));
    RttiResolver rtti(clean);
    ARK_CHECK(rtti.build_index() > 0);
    const auto* sprite = baseline->find_symbol(CocosFactorySignatures::kSpriteSetTexture.name);
    ARK_CHECK(sprite && sprite->relocation);
    const auto rtti_match = relocate_arm64_binding(clean, *sprite, &rtti);
    ARK_CHECK(rtti_match.rva == sprite->rva && rtti_match.evidence == BindingEvidence::RttiSignature);
    ARK_CHECK(!relocate_arm64_binding(clean, *sprite).rva);
}

// -----------------------------------------------------------------------------
// Test 20: OnlineSyncIsolator policy & 7/7 real-binary clean signature verification
// -----------------------------------------------------------------------------
void test_online_sync_isolator_and_real_binary_signatures() {
    using namespace ark::bindings;
    using namespace ark::runtime;

    OnlineSyncIsolator iso;
    ARK_CHECK(!OnlineSyncIsolator::is_valid_song_id("../escape"));
    ARK_CHECK(OnlineSyncIsolator::is_valid_song_id("custom_trial_01"));
    ARK_CHECK(iso.register_protected_song("custom_trial_01"));
    ARK_CHECK(iso.is_protected_song("custom_trial_01"));
    ARK_CHECK(iso.should_exclude_from_cloud_sync("custom_trial_01"));
    ARK_CHECK(!iso.should_exclude_from_cloud_sync("sayonarahatsukoi"));

    // Clean unmodified official run does NOT block online submit
    iso.begin_gameplay_session("sayonarahatsukoi");
    ARK_CHECK(!iso.is_session_modified());
    ARK_CHECK(!iso.should_block_online_submit("sayonarahatsukoi", 0x1337EB0));

    // Gameplay mutation isolates result-upload checks while keeping unrelated RVAs open
    iso.mark_session_modified("custom_hp");
    ARK_CHECK(iso.is_session_modified());
    ARK_CHECK(iso.should_block_online_submit("sayonarahatsukoi", 0x1337EB0));
    ARK_CHECK(iso.should_block_online_submit("sayonarahatsukoi", 0x109B0AC));
    ARK_CHECK(!iso.should_block_online_submit("sayonarahatsukoi", 0xDEADBEEF)); // unrelated network call

    // Isolation remains sticky after end_gameplay_session() through result screen
    iso.end_gameplay_session();
    ARK_CHECK(iso.should_block_online_submit("sayonarahatsukoi", 0x184CE74));

    // Starting a brand-new unmodified official session resets session flags cleanly
    iso.begin_gameplay_session("sayonarahatsukoi");
    ARK_CHECK(!iso.is_session_modified());
    ARK_CHECK(!iso.should_block_online_submit("sayonarahatsukoi", 0x1337EB0));

    // Protected custom song automatically activates isolation on session begin
    iso.begin_gameplay_session("custom_trial_01");
    ARK_CHECK(iso.is_force_not_saved());
    ARK_CHECK(iso.should_block_online_submit("custom_trial_01", 0x0E97EC4));

    // Offline sandbox mode MUST unconditionally block ALL result upload checks across all 8
    // GameResultScene classes (including Course, ParallelLinkPlay, LinkPlay) and direct submits,
    // even for an unmodified official song, while keeping unrelated network checks open!
    iso.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
    iso.begin_gameplay_session("sayonarahatsukoi");
    ARK_CHECK(!iso.is_session_modified());
    ARK_CHECK(iso.should_block_online_submit("sayonarahatsukoi", 0));
    for (uintptr_t rva : OnlineIsolationSignatures::kResultUploadCheckReturnRvas) {
        ARK_CHECK(iso.should_block_online_submit("sayonarahatsukoi", rva));
    }
    ARK_CHECK(OnlineSyncIsolator::is_result_upload_check_rva(0x0B14C80)); // CourseGameResultScene
    ARK_CHECK(OnlineSyncIsolator::is_result_upload_check_rva(0x0FA02A4)); // ParallelLinkPlayGameResultScene
    ARK_CHECK(OnlineSyncIsolator::is_result_upload_check_rva(0x1660FFC)); // LinkPlayGameResultScene
    ARK_CHECK(!iso.should_block_online_submit("sayonarahatsukoi", 0xDEADBEEF));

    // Pre-init GameScene session tracking must preserve NOT SAVED latches recorded during
    // GameScene::init() -> LogicFactory when attach_game_scene() subsequently attaches song_id!
    iso.set_sandbox_mode(ARK_SANDBOX_STANDARD);
    int fake_scene = 0;
    iso.begin_gameplay_session_for_scene(&fake_scene);
    iso.latch_chart_not_saved("chart_pipeline_pre_build");
    iso.begin_gameplay_session("sayonarahatsukoi", &fake_scene);
    ARK_CHECK(iso.active_song_id() == "sayonarahatsukoi");
    ARK_CHECK(iso.is_session_modified());
    ARK_CHECK(iso.should_force_result_not_saved("sayonarahatsukoi"));
    ARK_CHECK(iso.should_block_online_submit("sayonarahatsukoi", 0x1337EB0));

    // Transport-level POST /score/song guard classifier (blocks POST score uploads, allows GET leaderboards)
    ARK_CHECK(OnlineSyncIsolator::is_score_upload_http_request(1, "https://arcapi.lowiro.com/coffee/30/score/song"));
    ARK_CHECK(OnlineSyncIsolator::is_score_upload_http_request(1, "https://example.invalid/v1/score/song?nell_toggle=true"));
    ARK_CHECK(!OnlineSyncIsolator::is_score_upload_http_request(0, "https://arcapi.lowiro.com/coffee/30/score/song/me?song_id=x"));
    ARK_CHECK(!OnlineSyncIsolator::is_score_upload_http_request(0, "https://arcapi.lowiro.com/coffee/30/score/song/friend?song_id=x"));
    ARK_CHECK(!OnlineSyncIsolator::is_score_upload_http_request(1, "https://arcapi.lowiro.com/coffee/30/user/me/save"));

    // Verify all online-isolation signatures directly on clean baseline libcocos2dcpp.so!
    const std::string so_path = ark::tests::find_baseline_so_path();
    if (!so_path.empty()) {
        OfflineElf64Image elf;
        ARK_CHECK(elf.load(so_path));
        auto st = iso.verify_host_signatures(elf);
        ARK_CHECK(st.online_eligible_ok);
        ARK_CHECK(st.cloud_scores_ok);
        ARK_CHECK(st.cloud_clears_ok);
        ARK_CHECK(st.reload_score_rows_ok);
        ARK_CHECK(st.rebuild_score_objects_ok);
        ARK_CHECK(st.normal_submit_ok);
        ARK_CHECK(st.normal_offline_ok);
        ARK_CHECK(st.http_send_ok);
        ARK_CHECK(st.result_submits_matched == 7);
        ARK_CHECK(st.result_offlines_matched == 7);
        ARK_CHECK(st.result_builders_ok);
        ARK_CHECK(st.all_ok());
    } else {
        ARK_NOTE_SKIPPED_BASELINE_SO("test_online_sync_isolator_and_real_binary_signatures");
    }
}

// -----------------------------------------------------------------------------
// Test 24: AArch64 Trampoline Relocator against ALL 12 real libcocos2dcpp.so prologues
// -----------------------------------------------------------------------------
void test_arm64_trampoline_relocator_against_all_12_real_prologues() {
    using namespace ark::core;

    // 1. Verify encode_abs_jump layout (`LDR X16, #8; BR X16; .quad target`)
    uint8_t patch[Arm64TrampolineBuilder::kPatchBytes]{};
    constexpr uint64_t kDst = 0x0000007F8899AABBull;
    Arm64TrampolineBuilder::encode_abs_jump(kDst, patch);
    uint32_t w0 = 0, w1 = 0;
    uint64_t addr = 0;
    std::memcpy(&w0, patch + 0, 4);
    std::memcpy(&w1, patch + 4, 4);
    std::memcpy(&addr, patch + 8, 8);
    ARK_CHECK(w0 == 0x58000050u && w1 == 0xD61F0200u && addr == kDst);

    // 2. Verify full relocation of conditional/test branches (CBZ, B.cond, TBZ) & SIMD literals,
    //    plus safe rejection of reserved SIMD literal encoding (opc=3).
    {
        uint8_t branch_prologue[16]{};
        const uint32_t cbz_ext = 0xB4000200u;  // CBZ X0, +0x40 (external)
        const uint32_t bne_loc = 0x54000041u;  // B.NE +8 (intra-prologue -> insn[3])
        const uint32_t tbz_ext = 0x36080102u;  // TBZ W2, #1, +0x20 (external)
        const uint32_t nop     = 0xD503201Fu;
        std::memcpy(branch_prologue + 0,  &cbz_ext, 4);
        std::memcpy(branch_prologue + 4,  &bne_loc, 4);
        std::memcpy(branch_prologue + 8,  &tbz_ext, 4);
        std::memcpy(branch_prologue + 12, &nop,     4);
        auto b_res = Arm64TrampolineBuilder::build(0x7A00001000ull, branch_prologue, 0x7B00000000ull);
        ARK_CHECK(b_res.ok && b_res.relocated_count == 3);
        ARK_CHECK(b_res.trampoline_code.size() <= Arm64TrampolineBuilder::kMaxTrampolineBytes);
        // Word 0 must be inverted CBNZ X0, +20 (skipping 16B abs jump to 0x7A00001040)
        uint32_t inv_cbz = 0;
        uint64_t cbz_tgt = 0;
        std::memcpy(&inv_cbz, b_res.trampoline_code.data() + 0, 4);
        std::memcpy(&cbz_tgt, b_res.trampoline_code.data() + 12, 8);
        ARK_CHECK(inv_cbz == (0xB5000000u | (5u << 5)));
        ARK_CHECK(cbz_tgt == 0x7A00001040ull);
        // Word at offset 20 is B.NE relocated to jump over TBZ (20B) + itself (4B) = +24B (+6 insns)
        uint32_t rel_bne = 0;
        std::memcpy(&rel_bne, b_res.trampoline_code.data() + 20, 4);
        ARK_CHECK(rel_bne == (0x54000001u | (6u << 5)));

        // Reserved SIMD literal (opc=3) must still be safely rejected
        uint8_t bad_prologue[16]{};
        const uint32_t bad_simd_lit = 0xDC000040u;
        std::memcpy(bad_prologue, &bad_simd_lit, 4);
        auto bad_res = Arm64TrampolineBuilder::build(0x7A00001000ull, bad_prologue, 0x7B00000000ull);
        ARK_CHECK(!bad_res.ok);
    }

    // 3. Verify all 12 real Pillar 3 function prologues + 3 conditional-branch prologues
    //    (Game::currentTimeMs 0x1756F70, Ref::release 0x179BDF0, songsById::destroy 0xE1B374)!
    const std::string so_path = ark::tests::find_baseline_so_path();
    if (so_path.empty()) {
        ARK_NOTE_SKIPPED_BASELINE_SO("test_arm64_trampoline_relocator_against_all_12_real_prologues");
        return;
    }

    OfflineElf64Image elf;
    ARK_CHECK(elf.load(so_path));
    auto text = elf.text_section();
    ARK_CHECK(text.has_value());

    constexpr uint64_t kSimulatedBase = 0x0000007A12340000ull;
    constexpr std::array<uintptr_t, 15> kTargets = {
        0x0A79CD8, 0x0EC97F8, 0x0836494, 0x0FE3514, 0x157157C,
        0x1338F00, 0x0F98D20, 0x184D530, 0x106F5CC, 0x0FDB150,
        0x0BF10F8, 0x11A5D80,
        0x1756F70, 0x179BDF0, 0x0E1B374
    };

    for (uintptr_t rva : kTargets) {
        const uint8_t* ptr = text->vaddr_to_ptr(rva);
        ARK_CHECK(ptr != nullptr);
        auto res = Arm64TrampolineBuilder::build(kSimulatedBase + rva, ptr, 0x0000007B00000000ull);
        ARK_CHECK(res.ok);
        ARK_CHECK(res.trampoline_code.size() >= 32 &&
                  res.trampoline_code.size() <= Arm64TrampolineBuilder::kMaxTrampolineBytes);

        // Tail jump MUST return to kSimulatedBase + rva + 16
        uint64_t ret_target = 0;
        std::memcpy(&ret_target, res.trampoline_code.data() + res.trampoline_code.size() - 8, 8);
        ARK_CHECK(ret_target == kSimulatedBase + rva + 16);

        // Specifically verify ADRP X8, 0x198b000 relocation in online_eligible (0x184D530)!
        if (rva == 0x184D530) {
            ARK_CHECK(res.relocated_count == 1);
            // First 4 instructions = MOVZ X8, h0; MOVK X8, h1, #16; MOVK X8, h2, #32; MOVK X8, h3, #48
            uint64_t reconstructed = 0;
            for (int k = 0; k < 4; ++k) {
                uint32_t insn = 0;
                std::memcpy(&insn, res.trampoline_code.data() + k * 4, 4);
                ARK_CHECK((insn & 0x1Fu) == 8u); // Rd == X8
                uint64_t imm16 = (insn >> 5) & 0xFFFFu;
                reconstructed |= (imm16 << (k * 16));
            }
            ARK_CHECK(reconstructed == kSimulatedBase + 0x198B000ull);
        }
    }
}

// -----------------------------------------------------------------------------
// Test 25: Pillar 3 Signature Verification & Inline Hook Gating (Notes/Settings/Isolator)
// -----------------------------------------------------------------------------
class MockInlineHookBackend final : public ark::core::IHookBackend {
public:
    explicit MockInlineHookBackend(bool allow_inline) : allow_inline_(allow_inline) {}

    bool supports_strategy(ark::core::HookStrategy s) const noexcept override {
        if (s == ark::core::HookStrategy::InlineCode) return allow_inline_;
        return s == ark::core::HookStrategy::VTableSlot || s == ark::core::HookStrategy::ShadowVTable;
    }

    ark::core::HookHandle hook_vtable_slot(void** slot, void* repl) override {
        void* orig = *slot;
        *slot = repl;
        return {next_id_++, ark::core::HookStrategy::VTableSlot, orig};
    }

    ark::core::HookHandle hook_inline(void* target, void* repl) override {
        if (!allow_inline_ || !target || !repl) return {};
        ++inline_installs;
        return {next_id_++, ark::core::HookStrategy::InlineCode, target};
    }

    bool unhook(const ark::core::HookHandle& h) override {
        if (!h.valid()) return false;
        ++unhooks;
        return true;
    }

    int inline_installs = 0;
    int unhooks = 0;

private:
    bool allow_inline_ = false;
    uint64_t next_id_ = 1;
};

void test_pillar3_note_settings_and_isolator_inline_signatures() {
    using namespace ark::runtime;

    const std::string so_path = ark::tests::find_baseline_so_path();
    if (so_path.empty()) {
        ARK_SKIP("clean baseline libcocos2dcpp.so not present");
    }

    OfflineElf64Image elf;
    ARK_CHECK(elf.load(so_path));

    NotePipelineService notes;
    auto note_sigs = notes.verify_host_signatures(elf);
    ARK_CHECK(note_sigs.all_ok());

    SettingsRegistry settings;
    auto set_sigs = settings.verify_host_signatures(elf);
    ARK_CHECK(set_sigs.all_ok());

    OnlineSyncIsolator iso;

    // 1. W^X-restricted iOS backend (InlineCode unsupported) degrades gracefully with 0 crashes!
    MockInlineHookBackend ios_like(false);
    ark::core::NativeHookRegistry ios_reg(&elf, &ios_like);
    ARK_CHECK(!settings.install_inline_hooks(elf, ios_reg));
    ARK_CHECK(!iso.install_chained_hooks(elf, ios_reg));
    ARK_CHECK(ios_like.inline_installs == 0);

    // 2. Android-like inline backend installs verified Settings & OnlineSyncIsolator chained hooks
    MockInlineHookBackend android_like(true);
    ark::core::NativeHookRegistry android_reg(&elf, &android_like);
    ARK_CHECK(settings.install_inline_hooks(elf, android_reg));
    ARK_CHECK(iso.install_chained_hooks(elf, android_reg));
    ARK_CHECK(android_like.inline_installs >= 2);
    const int expected_unhooks = android_like.inline_installs;

    int tab_notifs = 0;
    settings.set_tab_created_listener([&](void* tab, int32_t idx) {
        if (tab != nullptr && idx == 2) ++tab_notifs;
    });
    int dummy_tab = 0;
    settings.notify_tab_created(&dummy_tab, 2);
    ARK_CHECK(tab_notifs == 1);

    settings.uninstall_inline_hooks();
    iso.uninstall_inline_hooks();
    ARK_CHECK(android_like.unhooks == expected_unhooks);
}

void test_hook_continuation_available_during_install() {
    using namespace ark::core;
    using HookFn = int (*)();
    struct TestHook {
        using Service = int;
        static int invoke(int* delta, HookFn next) {
            return next && delta ? next() + *delta : 0;
        }
    };
    class ImmediateHookBackend final : public IHookBackend {
    public:
        bool supports_strategy(HookStrategy strategy) const noexcept override {
            return strategy == HookStrategy::InlineCode || strategy == HookStrategy::VTableSlot;
        }
        HookHandle hook_inline(void* original, void* replacement) override {
            result = reinterpret_cast<HookFn>(replacement)();
            return {1, HookStrategy::InlineCode, original};
        }
        HookHandle hook_vtable_slot(void** slot, void* replacement) override {
            result = reinterpret_cast<HookFn>(replacement)();
            return {2, HookStrategy::VTableSlot, *slot};
        }
        bool unhook(const HookHandle&) override { return true; }
        int result = 0;
    } backend;
    using Pool = TrampolineSlotPool<TestHook, int()>;
    NativeHookRegistry registry(nullptr, &backend);
    int delta = 7;
    void* original = reinterpret_cast<void*>(+[] { return 35; });
    auto inline_lease = Pool::acquire(&delta);
    ARK_CHECK(inline_lease);
    ArkHookResult hook{};
    ARK_CHECK(registry.hook_inline_verified("test.owner", reinterpret_cast<uintptr_t>(original), false,
                                            nullptr, inline_lease.fn_ptr(), 0, &hook, inline_lease.next_slot_sink()));
    ARK_CHECK(backend.result == 42);
    ARK_CHECK(registry.unhook(hook.handle));

    auto vtable_lease = Pool::acquire(&delta);
    ARK_CHECK(vtable_lease);
    ARK_CHECK(registry.hook_vtable_slot("test.owner", &original, vtable_lease.fn_ptr(), 0, &hook,
                                       vtable_lease.next_slot_sink()));
    ARK_CHECK(backend.result == 42);
    ARK_CHECK(registry.unhook(hook.handle));
}

void test_extension_call_gate_drains_and_rejects_stale_callbacks() {
    ark::sdk::ExtensionCallGate<int> gate;
    int first_instance = 1;
    gate.publish(&first_instance);
    auto* first_token = gate.callback_token();
    auto lease = gate.acquire_callback(first_token);
    ARK_CHECK(lease && *lease == 1);

    std::atomic<bool> drained{false};
    std::jthread shutdown([&] {
        gate.close_and_wait();
        drained.store(true, std::memory_order_release);
    });
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (gate.acquire() && std::chrono::steady_clock::now() < deadline) std::this_thread::yield();
    ARK_EXPECT(!gate.acquire());
    ARK_EXPECT(!drained.load(std::memory_order_acquire));
    lease.release();
    shutdown.join();
    ARK_CHECK(drained.load(std::memory_order_acquire));

    int second_instance = 2;
    gate.publish(&second_instance);
    ARK_CHECK(!gate.acquire_callback(first_token));
    auto current = gate.acquire_callback(gate.callback_token());
    ARK_CHECK(current && *current == 2);
    current.release();
    gate.close_and_wait();
}

// -----------------------------------------------------------------------------
// Test 31: DirectorTickService All-Scene Frame Driver & Real Binary RTTI Check
// -----------------------------------------------------------------------------
int g_orig_main_loop_calls = 0;
void mock_director_main_loop(void*) {
    ++g_orig_main_loop_calls;
}

void test_director_tick_service_and_real_binary_vtable() {
    using namespace ark::bindings;
    using namespace ark::core;
    using namespace ark::runtime;

    void* dir_vt[DirectorSlots::kExpectedSlotCount]{};
    dir_vt[DirectorSlots::kMainLoop] = reinterpret_cast<void*>(&mock_director_main_loop);

    DummyBinaryImage img;
    RttiResolver resolver(img);
    WritableVTableHookBackend hooks;
    ark::core::NativeHookRegistry hook_reg(&img, &hooks);
    DirectorTickService dtick(resolver, hook_reg);

    int frame_callbacks = 0;
    float last_dt = 0.0f;
    ARK_CHECK(dtick.install_on_vtable(dir_vt, DirectorSlots::kExpectedSlotCount,
                                      [&](float dt) { ++frame_callbacks; last_dt = dt; }));

    using MainLoopFn = void (*)(void*);
    auto call_loop = reinterpret_cast<MainLoopFn>(dir_vt[DirectorSlots::kMainLoop]);
    int dummy_dir = 0;
    g_orig_main_loop_calls = 0;
    call_loop(&dummy_dir);
    call_loop(&dummy_dir);
    ARK_CHECK(g_orig_main_loop_calls == 2);
    ARK_CHECK(frame_callbacks == 2);
    ARK_CHECK(last_dt >= 0.0005f && last_dt <= 0.05f);
    dtick.uninstall();

    // Verify DisplayLinkDirector & TopBar RTTI against clean baseline libcocos2dcpp.so!
    const std::string so_path = ark::tests::find_baseline_so_path();
    if (!so_path.empty()) {
        OfflineElf64Image elf;
        ARK_CHECK(elf.load(so_path));
        RttiResolver real_rtti(elf);
        ARK_CHECK(real_rtti.build_index() > 0);
        const auto* dir_cls = real_rtti.find_class(CoreTargetNames::kCocosDirector);
        ARK_CHECK(dir_cls != nullptr && dir_cls->vfunc_count() >= DirectorSlots::kExpectedSlotCount);
        const auto* topbar_cls = real_rtti.find_class(CoreTargetNames::kTopBar);
        ARK_CHECK(topbar_cls != nullptr && topbar_cls->vfunc_count() >= CocosNodeSlots::kExpectedSlotCount);
        SignatureResolver sig(elf);
        ARK_CHECK(sig.verify_entry(CocosFactorySignatures::kAudioPlaySfx).has_value());
    } else {
        ARK_NOTE_SKIPPED_BASELINE_SO("test_director_tick_service_and_rtti_slots");
    }
}

// -----------------------------------------------------------------------------
// Test 39 (M1.4): C-ABI v0.2 ArkHostAPI Thunks & Real SongDatabase Signature
// -----------------------------------------------------------------------------
struct MockStorageProvider final : public ark::core::IStorageProvider {
    std::string mods_root_dir() const override { return "/tmp/ark_mods"; }
    std::string logs_dir() const override { return "/tmp/ark_logs"; }
    std::string cache_dir() const override { return "/tmp/ark_cache"; }
    bool file_exists(std::string_view) const override { return false; }
};

void test_c_abi_v0_2_host_api_and_song_db_signature() {
    using namespace ark::bindings;
    using namespace ark::core;
    using namespace ark::runtime;

    auto img = std::make_unique<DummyBinaryImage>();
    auto hooks = std::make_unique<WritableVTableHookBackend>();
    auto logger = std::make_unique<ConsoleLogger>();
    auto storage = std::make_unique<MockStorageProvider>();

    ArkLoader loader(std::move(img), std::move(hooks), std::move(logger), std::move(storage));
    TypedEventBus event_bus;
    CAbiEventProjection event_projection;
    event_projection.bind(event_bus, &loader.scene_handles());
    loader.set_native_event_bridge(&event_projection);
    loader.early_init({});
    const ArkHostAPI& api = loader.host_api();
    ARK_CHECK(api.struct_size == sizeof(ArkHostAPI));
    ARK_CHECK(api.api_version == ARK_API_VERSION_PACKED);
    ARK_CHECK(api.import_mod_api != nullptr);
    const auto* lc = ark::sdk::import_api<ArkHostLifecycleAPI>(&api);
    ARK_CHECK(lc != nullptr);
    ARK_CHECK(lc->subscribe_frame_tick != nullptr);
    ARK_CHECK(lc->unsubscribe_frame_tick != nullptr);

    int sfx_called = 0;
    std::string launched_song;
    GameplayCAbiBridgeConfig bcfg{};
    bcfg.custom_get_snapshot = [](ArkGameplaySnapshot* out) -> bool {
        out->active = 1;
        out->time_ms = 12345;
        out->hp = 88.5f;
        out->score = 9850000;
        out->combo = 412;
        return true;
    };
    bcfg.custom_play_sfx = [&](int32_t id) -> bool {
        sfx_called = id;
        return true;
    };
    bcfg.custom_launch_song = [&](std::string_view sid, int32_t, int32_t) -> bool {
        launched_song = std::string(sid);
        return true;
    };
    GameplayCAbiBridge bridge(std::move(bcfg));
    ARK_CHECK(bridge.export_to_mod_bus(loader.mod_bus()));

    ArkModApiExport gp_exp{};
    ARK_CHECK(api.import_mod_api(ARK_GAMEPLAY_API_MOD_ID, ARK_GAMEPLAY_API_NAME,
                                 ARK_GAMEPLAY_API_VERSION, &gp_exp));
    ARK_CHECK(gp_exp.api_table != nullptr && gp_exp.struct_size == sizeof(ArkGameplayAPI));
    const auto* gp = static_cast<const ArkGameplayAPI*>(gp_exp.api_table);
    ARK_CHECK(gp->subscribe_note_judged != nullptr);
    ARK_CHECK(gp->unsubscribe_note_judged != nullptr);
    ARK_CHECK(gp->get_gameplay_snapshot != nullptr);
    ARK_CHECK(gp->play_sfx != nullptr);
    ARK_CHECK(gp->launch_song != nullptr);

    ArkGameplaySnapshot snap{};
    ARK_CHECK(gp->get_gameplay_snapshot(&snap));
    ARK_CHECK(snap.active == 1 && snap.time_ms == 12345 && snap.score == 9850000 && snap.combo == 412);
    ARK_CHECK(gp->play_sfx(13) && sfx_called == 13);
    ARK_CHECK(gp->launch_song("sayonarahatsukoi", 2, 0) && launched_song == "sayonarahatsukoi");

    int note_cb_delta = 0;
    float frame_dt_sum = 0.0f;
    std::string seen_scene;
    ArkSceneHandle seen_handle = ARK_INVALID_SCENE_HANDLE;
    std::string exited_scene;

    const ArkModContext* test_ctx = loader.issue_test_mod_context("test.host_hooks", ARK_CAP_NONE);
    ARK_CHECK(test_ctx != nullptr);
    ARK_CHECK(std::string(api.get_mod_id(test_ctx)) == "test.host_hooks");

    struct SceneCap {
        std::string* name;
        ArkSceneHandle* handle;
    } enter_cap{&seen_scene, &seen_handle};

    uint64_t h_scene = lc->subscribe_scene_enter(
        test_ctx,
        [](const ArkSceneEventInfo* ev, void* ud) {
            if (!ev || !ud) return;
            auto* cap = static_cast<SceneCap*>(ud);
            *cap->name = ev->scene_name ? ev->scene_name : "";
            *cap->handle = ev->scene_handle;
        },
        &enter_cap);
    uint64_t h_scene_exit = lc->subscribe_scene_exit(
        test_ctx,
        [](const ArkSceneEventInfo* ev, void* ud) {
            if (!ev || !ud) return;
            *static_cast<std::string*>(ud) = ev->scene_name ? ev->scene_name : "";
        },
        &exited_scene);
    uint64_t h_note = gp->subscribe_note_judged(
        [](const ArkNoteJudgedInfo* info, void* ud) {
            if (info) *static_cast<int*>(ud) = info->delta_ms;
        },
        &note_cb_delta);
    uint64_t h_frame = lc->subscribe_frame_tick(
        test_ctx,
        [](float dt, void* ud) {
            *static_cast<float*>(ud) += dt;
        },
        &frame_dt_sum);

    event_bus.publish(SceneEnterEvent{
        RuntimeSceneEvent{"SongSelectScene", reinterpret_cast<void*>(0x1234), 42u, false}});
    const ArkSceneHandle dispatched_h = event_projection.last_entered_scene_handle();
    ARK_CHECK(dispatched_h != ARK_INVALID_SCENE_HANDLE && seen_handle == dispatched_h);
    ARK_CHECK(lc->is_scene_handle_valid(seen_handle));
    ArkNoteJudgedInfo ni{};
    ni.delta_ms = -14;
    ni.has_timing_delta = 1;
    bridge.dispatch_note_judged(ni);
    event_bus.publish(FrameTickEvent{0.016f});

    ARK_CHECK(seen_scene == "SongSelectScene");
    ARK_CHECK(note_cb_delta == -14);
    ARK_CHECK(frame_dt_sum > 0.015f && frame_dt_sum < 0.017f);

    event_bus.publish(SceneExitEvent{
        RuntimeSceneEvent{"SongSelectScene", reinterpret_cast<void*>(0x1234), 42u, false}});
    ARK_CHECK(exited_scene == "SongSelectScene");
    ARK_CHECK(!lc->is_scene_handle_valid(seen_handle));

    lc->unsubscribe_scene_enter(test_ctx, h_scene);
    lc->unsubscribe_scene_exit(test_ctx, h_scene_exit);
    gp->unsubscribe_note_judged(h_note);
    lc->unsubscribe_frame_tick(test_ctx, h_frame);
    loader.revoke_mod_context(test_ctx);
    event_bus.publish(FrameTickEvent{0.5f});
    ARK_CHECK(frame_dt_sum < 0.02f); // Unsubscribed cleanly!

    static int native_frames = 0;
    static int native_shutdowns = 0;
    native_frames = native_shutdowns = 0;
    ModManifest native_manifest;
    native_manifest.id = "demo.native";
    native_manifest.version = {0, 1, 0};
    const auto native_init = +[](const ArkModContext* ctx, const ArkHostAPI* host, const ArkModMetadata** metadata) -> bool {
        static constexpr ArkModMetadata native_meta{"demo.native", "Native", "0.1.0", ARK_CAP_NONE, 0};
        *metadata = &native_meta;
        const auto* lifecycle = ark::sdk::import_api<ArkHostLifecycleAPI>(host);
        return lifecycle && lifecycle->subscribe_frame_tick &&
               lifecycle->subscribe_frame_tick(ctx, [](float, void*) { ++native_frames; }, nullptr) != 0;
    };
    const auto native_shutdown = +[] { ++native_shutdowns; };
    std::string native_error;
    native_manifest.capabilities = ARK_CAP_CUSTOM_CHART;
    ARK_CHECK(!loader.initialize_native_mod(native_manifest, native_init, native_shutdown, native_error));
    event_bus.publish(FrameTickEvent{0.016f});
    ARK_CHECK(native_frames == 0 && native_shutdowns == 1);
    native_manifest.capabilities = ARK_CAP_NONE;
    ARK_CHECK(loader.initialize_native_mod(native_manifest, native_init, native_shutdown, native_error));
    event_bus.publish(FrameTickEvent{0.016f});
    ARK_CHECK(native_frames == 1);
    loader.shutdown_native_mods();
    event_bus.publish(FrameTickEvent{0.016f});
    ARK_CHECK(native_frames == 1 && native_shutdowns == 2);
    loader.set_native_event_bridge(nullptr);
    event_projection.unbind();

    // Verify SongDatabase::getSongById (0x07A68A4) 16-byte signature & SongSelectScene RTTI on real binary!
    const std::string so_path = ark::tests::find_baseline_so_path();
    if (!so_path.empty()) {
        OfflineElf64Image bin;
        ARK_CHECK(bin.load(so_path));
        SignatureResolver sig(bin);
        auto get_song_addr = sig.verify_entry(SongSelectSeams::kSongDbGetById);
        ARK_CHECK(get_song_addr.has_value());
        ARK_CHECK(*get_song_addr == bin.base_address() + 0x07A68A4);

        RttiResolver rtti(bin);
        ARK_CHECK(rtti.build_index() > 0);
        const auto* ss_cls = rtti.find_class(CoreTargetNames::kSongSelectScene);
        ARK_CHECK(ss_cls != nullptr && ss_cls->vfunc_count() >= SongSelectSeams::kSongSelectExpectedSlots);
    } else {
        ARK_NOTE_SKIPPED_BASELINE_SO("test_m1_4_c_abi_host_api_and_song_db_signature");
    }
}


ARK_REGISTER_TEST(core_hooks, test_vfs_normalization_and_layering);
ARK_REGISTER_TEST(core_hooks, test_manifest_resolution_and_sandbox);
ARK_REGISTER_TEST(core_hooks, test_rtti_resolver_against_clean_baseline_so);
ARK_REGISTER_TEST(core_hooks, test_game_std_string_abi_bridge);
ARK_REGISTER_TEST(core_hooks, test_mod_scanner_json_and_directory);
ARK_REGISTER_TEST(core_hooks, test_vfs_hook_service_live_vtable);
ARK_REGISTER_TEST(core_hooks, test_signature_resolver_against_clean_baseline_so);
ARK_REGISTER_TEST(core_hooks, test_arm64_binding_relocation);
ARK_REGISTER_TEST(core_hooks, test_online_sync_isolator_and_real_binary_signatures);
ARK_REGISTER_TEST(core_hooks, test_arm64_trampoline_relocator_against_all_12_real_prologues);
ARK_REGISTER_TEST(core_hooks, test_pillar3_note_settings_and_isolator_inline_signatures);
ARK_REGISTER_TEST(core_hooks, test_hook_continuation_available_during_install);
ARK_REGISTER_TEST(core_hooks, test_extension_call_gate_drains_and_rejects_stale_callbacks);
ARK_REGISTER_TEST(core_hooks, test_director_tick_service_and_real_binary_vtable);
ARK_REGISTER_TEST(core_hooks, test_c_abi_v0_2_host_api_and_song_db_signature);

} // namespace ark::tests
