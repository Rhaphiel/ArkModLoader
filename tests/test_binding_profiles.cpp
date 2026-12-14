#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "anomaly_service/anomaly_service.hpp"
#include "anomaly_service/specialscene_manifest.hpp"
#include "ark/core/arm64_trampoline.hpp"
#include "ark/core/binding_profile.hpp"
#include "ark/core/code_patch_service.hpp"
#include "ark/core/crash_breadcrumb.hpp"
#include "ark/core/crc32.hpp"
#include "ark/core/crypto.hpp"
#include "ark/core/ios_static_bridge.hpp"
#include "ark/core/json.hpp"
#include "ark/core/loader.hpp"
#include "ark/core/native_hook_registry.hpp"
#include "ark/core/rtti_resolver.hpp"
#include "ark/core/signature_resolver.hpp"
#include "ark/core/trampoline_slot_pool.hpp"
#include "ark/core/vfs.hpp"
#include "ark_abi_assertions.h"
#include "ark_api.h"
#include "ark_gameplay_api.h"
#include "data/zip_archive.hpp"
#include "ark_input_pipeline_api.h"
#include "ark_live_art_api.h"
#include "ark_modes_api.h"
#include "ark_partner_api.h"
#include "ark_replay_api.h"
#include "ark_runtime_services_api.h"
#include "ark_story_vn_api.h"
#include "ark_ui_tree_api.h"
#include "audio_service/audio_port.hpp"
#include "audio_service/fmod_audio_service.hpp"
#include "chart_pipeline/chart_compilation_service.hpp"
#include "chart_service/catalog_port.hpp"
#include "chart_service/live_catalog_service.hpp"
#include "cocos312/game_string.hpp"
#include "cocos312/node_abi.hpp"
#include "data/amod_package.hpp"
#include "data/atomic_document_store.hpp"
#include "data/zip_archive.hpp"
#include "extensions/first_party_extensions.hpp"
#include "game/platform_bindings.hpp"
#include "game/resolved_bindings.hpp"
#include "game/targets.hpp"
#include "game/views.hpp"
#include "game/views/gameplay_views.hpp"
#include "gameplay_service/gameplay_context.hpp"
#include "gameplay_service/gameplay_events.hpp"
#include "gameplay_service/gameplay_port.hpp"
#include "gameplay_service/gameplay_telemetry.hpp"
#include "graphics_service/graphics_media_service.hpp"
#include "history_service/history_service.hpp"
#include "host/gameplay_probe.hpp"
#include "host/kernel_modules.hpp"
#include "host/main_thread_dispatcher.hpp"
#include "host/module_manifests.generated.hpp"
#include "host/module_registry.hpp"
#include "host/runtime_host.hpp"
#include "host/scene_events.hpp"
#include "host/script_engine.hpp"
#include "host/service_locator.hpp"
#include "host/typed_event_bus.hpp"
#include "host/vfs_cache_port.hpp"
#include "i18n_theme_service/i18n_theme_service.hpp"
#include "input_pipeline/advanced_input_service.hpp"
#include "ipc_service/ipc_bridge_service.hpp"
#include "lifecycle/director_tick_service.hpp"
#include "mod_discovery/hot_reload_manager.hpp"
#include "mod_discovery/mod_scanner.hpp"
#include "net_service/net_service.hpp"
#include "platform_bridge/platform_bridge_service.hpp"
#include "registry_service/registry_port.hpp"
#include "registry_service/registry_service.hpp"
#include "safety_service/crash_guard.hpp"
#include "sandbox_service/isolation_port.hpp"
#include "sandbox_service/online_sync_isolator.hpp"
#include "script_host/bindings/lua_bindings.hpp"
#include "script_host/lua_script_host.hpp"
#include "song_select_service/song_select_port.hpp"
#include "storage_service/mod_storage_service.hpp"
#include "storage_service/settings_registry.hpp"
#include "support/test_assert.hpp"
#include "support/test_dso.hpp"
#include "support/test_elf.hpp"
#include "support/test_files.hpp"
#include "support/test_host_fixtures.hpp"
#include "support/test_lua_host.hpp"
#include "support/test_nodes.hpp"
#include "support/test_runtime_config.hpp"
#include "ui_service/cocos_bridge.hpp"
#include "ui_service/native_menu_service.hpp"
#include "ui_service/scene_lifecycle_port.hpp"
#include "ui_service/scene_lifecycle_service.hpp"
#include "ui_service/touch_router_service.hpp"
#include "ui_service/tween_engine.hpp"
#include "ui_service/ui_bridge_port.hpp"
#include "vfs_service/vfs_hook_service.hpp"

namespace ark::tests {

namespace {

namespace fs = std::filesystem;

class ShiftedProfileImage final : public core::IBinaryImage {
public:
    explicit ShiftedProfileImage(std::string build_id) : build_id_(std::move(build_id)) {}
    std::string image_name() const override { return "shifted-test.so"; }
    std::string build_id() const override { return build_id_; }
    uintptr_t base_address() const override { return 0x10000000u; }
    std::optional<core::SectionView> text_section() const override { return std::nullopt; }
    std::optional<core::SectionView> rodata_section() const override { return std::nullopt; }
    std::optional<core::SectionView> relro_section() const override { return std::nullopt; }
    void* find_exported_symbol(std::string_view) const override { return nullptr; }
    std::optional<uintptr_t> read_relro_pointer(uintptr_t) const override { return std::nullopt; }

private:
    std::string build_id_;
};

int g_shifted_finish_calls = 0;
void* g_shifted_finish_scene = nullptr;
bool g_shifted_finish_lost = false;

void fake_shifted_finish(void* scene, bool lost) {
    ++g_shifted_finish_calls;
    g_shifted_finish_scene = scene;
    g_shifted_finish_lost = lost;
}

int g_shifted_mainloop_orig_calls = 0;
void fake_shifted_director_main_loop(void* /*self*/) {
    ++g_shifted_mainloop_orig_calls;
}

int g_baseline_mainloop_orig_calls = 0;
void fake_baseline_director_main_loop(void* /*self*/) {
    ++g_baseline_mainloop_orig_calls;
}

} // namespace

void test_runtime_binding_profile_loader() {
    using namespace ark::core;
    using namespace ark::runtime;
    namespace fs = std::filesystem;

    // 1. Embedded baseline profile matches Android arm64 baseline Build-ID & round-trips JSON cleanly
    {
        const auto& embedded = BindingProfileLoader::load_embedded_profiles();
        ARK_CHECK(!embedded.empty());

        const auto full_res = BindingProfileLoader::load_for_target(
            "android-arm64", "arm64-v8a", ark::bindings::kAndroidArm64BaselineBuildId);
        ARK_CHECK(full_res.exact_build_match && !full_res.loaded_from_external && full_res.profile != nullptr);
        ARK_CHECK(full_res.profile->profile_id == "android-arm64-74c3213a");
        ARK_CHECK(full_res.profile->source == "embedded");
        ARK_CHECK(full_res.profile->symbols.size() >= 180);
        ARK_CHECK(full_res.profile->vtable_slots.size() >= 40);
        ARK_CHECK(full_res.profile->struct_offsets.size() >= 150);
        ARK_CHECK(full_res.profile->rtti_name("file_utils", "") == "N7cocos2d16FileUtilsAndroidE");
        ARK_CHECK(full_res.profile->platform_symbol("audio_provider_lib", "") == "libfmodProvider.so");
        ARK_CHECK(full_res.profile->find_symbol(ark::bindings::HttpClientSignatures::kSend.name) != nullptr);
        ARK_CHECK(full_res.profile->vtable_slot("GameplaySeams.GameSceneFinishSlot", 0) == 168);
        ARK_CHECK(full_res.profile->network_environment.has_value());
        ARK_CHECK(full_res.profile->network_environment->official_api_origin == "https://arcapi-v3.lowiro.com");
        ARK_CHECK(full_res.profile->network_environment->official_auth_origin == "https://auth.lowiro.com");
        ARK_CHECK(full_res.profile->network_environment->official_api_path_prefix == "/steeptennis/40");

        ARK_CHECK(!BindingProfileLoader::load_for_target("android-arm64", "arm64-v8a", "74c3213a").exact_build_match);
        ARK_CHECK(!BindingProfileLoader::load_for_target(
            "android-arm64", "x86_64", ark::bindings::kAndroidArm64BaselineBuildId).exact_build_match);
        ARK_CHECK(!BindingProfileLoader::load_for_target(
            "ios-arm64", "arm64-v8a", ark::bindings::kAndroidArm64BaselineBuildId).exact_build_match);

        // JSON serialize -> parse round-trip preserves counts, lookup values, and Schema v3.1 network_environment
        const std::string dumped = full_res.profile->to_json();
        std::string parse_err;
        const auto reparsed = BindingProfile::parse_json(dumped, &parse_err);
        ARK_CHECK(reparsed.has_value());
        ARK_CHECK(reparsed->symbols.size() == full_res.profile->symbols.size());
        ARK_CHECK(reparsed->vtable_slots.size() == full_res.profile->vtable_slots.size());
        ARK_CHECK(reparsed->struct_offsets.size() == full_res.profile->struct_offsets.size());
        ARK_CHECK(reparsed->rtti_aliases == full_res.profile->rtti_aliases);
        ARK_CHECK(reparsed->network_environment.has_value());
        ARK_CHECK(reparsed->network_environment->official_api_origin == "https://arcapi-v3.lowiro.com");
        ARK_CHECK(reparsed->network_environment->official_api_path_prefix == "/steeptennis/40");

        // Reject malformed network_environment metadata
        const std::string net_base = R"({"schema_version":2,"platform":"android-arm64","arch":"arm64-v8a","build_id":")" +
            std::string(ark::bindings::kAndroidArm64BaselineBuildId) + R"(","symbols":{},"network_environment":)";
        ARK_CHECK(!BindingProfile::parse_json(net_base + R"({"official_api_origin":"http://arcapi-v4.lowiro.com"}})"));
        ARK_CHECK(!BindingProfile::parse_json(net_base + R"({"official_api_path_prefix":"concentrateavailable/43"}})"));
        ARK_CHECK(!BindingProfile::parse_json(net_base + R"({"official_api_path_prefix":"/a/../b"}})"));
        ARK_CHECK(!BindingProfile::parse_json(net_base + R"({"unknown_key":"x"}})"));
        ARK_CHECK(!BindingProfile::parse_json(net_base + R"({"edition_tags":["Bad Tag!"]}})"));

        // Unmatched Build-ID degrades cleanly instead of crashing
        const auto miss = BindingProfileLoader::load_for_target("android-arm64", "arm64-v8a", "00000000ffffffff");
        ARK_CHECK(!miss.exact_build_match && miss.profile != nullptr && miss.profile->source == "unmatched");

        // All 3 7.3.1 profiles must carry verified partner unlock + video path bindings
        struct ProfileExpectation {
            const char* platform;
            const char* arch;
            const char* build_id;
            const char* profile_id;
        };
        const std::array<ProfileExpectation, 3> kCommunity731Profiles{{
            {"android-arm64", "arm64-v8a", "831159a0f34cdb35295c9c190968ac75686ed23c", "android-arm64-831159a0"},
            {"android-arm64", "arm64-v8a", "bddf738970cd6fb180628876195edd550cf1f763", "android-arm64-bddf7389"},
            {"ios-arm64", "arm64", "e0598f23b9ad36739b2f86feeeea682a", "ios-arm64-e0598f23"},
        }};
        for (const auto& exp : kCommunity731Profiles) {
            const auto res = BindingProfileLoader::load_for_target(exp.platform, exp.arch, exp.build_id);
            ARK_CHECK(res.exact_build_match && res.profile != nullptr);
            ARK_CHECK(res.profile->profile_id == exp.profile_id);
            ARK_CHECK(res.profile->find_symbol("CommunityMode::getSongVideoPath") != nullptr);
            ARK_CHECK(res.profile->find_symbol("CommunityMode::isSongWorldUnlocked") != nullptr);
            ARK_CHECK(res.profile->find_symbol("CommunityMode::isUnlockSatisfied") != nullptr);
            ARK_CHECK(res.profile->find_symbol("CommunityMode::updateCharacterUi") != nullptr);
            ARK_CHECK(res.profile->find_code_patch("CommunityMode.offline_partner_ui") != nullptr);
            ARK_CHECK(res.profile->find_symbol("CommunityMode::getCharacterManager") != nullptr);
            ARK_CHECK(res.profile->find_symbol("CommunityMode::setOwnedCharacters") != nullptr);
            ARK_CHECK(res.profile->find_symbol("CommunityMode::initCharacter") != nullptr);
            ARK_CHECK(res.profile->find_symbol("CommunityMode::setCharacterSkillId") != nullptr);
            ARK_CHECK(res.profile->find_symbol("CommunityMode::initCharacterFilenames") != nullptr);
            ARK_CHECK(res.profile->struct_offset("CommunityMode.CharacterManagerOwnedIdsOffset", 9999) == 0);
            ARK_CHECK(res.profile->struct_offset("CommunityMode.CharacterManagerAllCharsOffset", 9999) == 24);
            ARK_CHECK(res.profile->struct_offset("CommunityMode.CharacterIdOffset", 9999) == 12);
            ARK_CHECK(res.profile->struct_offset("CommunityMode.CharacterLevelOffset", 9999) == 192);
            ARK_CHECK(res.profile->struct_offset("CommunityMode.CharacterUncappedOffset", 9999) == 201);
            ARK_CHECK(res.profile->struct_offset("CommunityMode.CharacterAbilityOffset", 9999) == 208);
            ARK_CHECK(res.profile->struct_offset("CommunityMode.CharacterCanUncapOffset", 9999) == 280);
            ARK_CHECK(res.profile->network_environment.has_value());
            ARK_CHECK(res.profile->network_environment->official_api_origin == "https://arcapi-v4.lowiro.com");
            ARK_CHECK(res.profile->network_environment->official_auth_origin == "https://auth-v2.lowiro.com");
            ARK_CHECK(res.profile->network_environment->official_api_path_prefix == "/concentrateavailable/43");
            if (std::string_view(exp.profile_id) == "android-arm64-bddf7389") {
                ARK_CHECK(res.profile->network_environment->has_edition_tag("china_content_bundle"));
            }
        }
    }

    // 2. External JSON controls named bindings, including the native hook entry point
    const fs::path tmp = fs::temp_directory_path() / "ark_m710_binding_profile_test";
    std::error_code ec;
    fs::remove_all(tmp, ec);
    const fs::path prof_dir = tmp / "profiles";
    fs::create_directories(prof_dir, ec);

    {
        const std::string target = R"({"schema_version":2,"platform":"android-arm64","arch":"arm64-v8a","build_id":")" +
            std::string(ark::bindings::kAndroidArm64BaselineBuildId) + "\",\"symbols\":";
        const fs::path overlay = prof_dir / "0-baseline.profile.json";
        std::ofstream(overlay) << target << R"({"bad":{"rva":"-1","bytes":"00000000000000000000000000000000"}}})";
        const auto fallback = BindingProfileLoader::load_for_target(
            "android-arm64", "arm64-v8a", ark::bindings::kAndroidArm64BaselineBuildId, prof_dir.generic_string());
        ARK_CHECK(fallback.exact_build_match && fallback.profile->source == "embedded");
        ARK_CHECK(!BindingProfile::parse_json(target + R"({"bad":{"rva":1.5,"bytes":"00000000000000000000000000000000"}}})"));
        ARK_CHECK(!BindingProfile::parse_json(target + R"({"bad":{"disabled":true},"bad":{"disabled":true}}})"));

        std::ofstream(overlay) << target << R"({"cocos2d::network::HttpClient::send":{"disabled":true}}})";
        const auto overlaid = BindingProfileLoader::load_for_target(
            "android-arm64", "arm64-v8a", ark::bindings::kAndroidArm64BaselineBuildId, prof_dir.generic_string());
        ARK_CHECK(overlaid.loaded_from_external);
        const auto* send = overlaid.profile->find_symbol(ark::bindings::HttpClientSignatures::kSend.name);
        ARK_CHECK(send && send->disabled);
        ARK_CHECK(overlaid.profile->find_symbol("DrawNode::create") != nullptr);
        ARK_CHECK(overlaid.profile->rtti_aliases == fallback.profile->rtti_aliases);
        ARK_CHECK(overlaid.profile->platform_symbols == fallback.profile->platform_symbols);
    }

    {
        class ShiftedSyntheticImage final : public IBinaryImage {
        public:
            std::vector<uint8_t> text_buf;
            std::string bid;
            ShiftedSyntheticImage(std::string build_id) : text_buf(0x4000, 0x00), bid(std::move(build_id)) {}
            std::string image_name() const override { return "libsynthetic.so"; }
            std::string build_id() const override { return bid; }
            uintptr_t base_address() const override { return 0x100000; }
            std::optional<SectionView> text_section() const override {
                return SectionView{".text", base_address(), text_buf.data(), text_buf.size()};
            }
            std::optional<SectionView> rodata_section() const override { return std::nullopt; }
            std::optional<SectionView> relro_section() const override { return std::nullopt; }
            void* find_exported_symbol(std::string_view) const override { return nullptr; }
            std::optional<uintptr_t> read_relro_pointer(uintptr_t) const override { return std::nullopt; }
        };

        const std::array<uint8_t, 16> kFnBytes = {
            0xFF, 0x43, 0x03, 0xD1, 0xFD, 0x7B, 0x0B, 0xA9,
            0xF4, 0x4F, 0x0A, 0xA9, 0xA8, 0x11, 0x22, 0x33};
        const std::array<uint8_t, 16> kShiftedBytes = {
            0xDE, 0xAD, 0xBE, 0xEF, 0x10, 0x20, 0x30, 0x40,
            0x55, 0x66, 0x77, 0x88, 0xC0, 0x03, 0x5F, 0xD6};

        ShiftedSyntheticImage img("deadbeef99887766554433221100aabbccddeeff");
        std::memcpy(img.text_buf.data() + 0x2000, kShiftedBytes.data(), kShiftedBytes.size());
        std::memcpy(img.text_buf.data() + 0x1400, kFnBytes.data(), kFnBytes.size());
        std::memcpy(img.text_buf.data() + 0x1800, kFnBytes.data(), kFnBytes.size());

        const VerifiedEntry kCompileBaseline{"Demo::shifted_fn", 0x1000, kFnBytes};
        const VerifiedEntry kDisabledBaseline{"Demo::disabled_fn", 0x1400, kFnBytes};
        const VerifiedEntry kMismatchBaseline{"Demo::mismatch_fn", 0x1800, kFnBytes};
        const VerifiedEntry kFallbackBaseline{"Demo::fallback_fn", 0x1800, kFnBytes};
        const VerifiedEntry kOverflowBaseline{"Demo::overflow_fn", 0x1800, kFnBytes};

        // Without profile: shifted_fn misses, disabled_fn matches baseline
        {
            SignatureResolver raw_sig(img);
            ARK_CHECK(!raw_sig.verify_entry(kCompileBaseline).has_value());
            ARK_CHECK(raw_sig.verify_entry(kDisabledBaseline) == std::optional<uintptr_t>(0x101400));
        }

        // Invalid files are skipped even when they sort before the matching profile.
        std::ofstream(prof_dir / "0-invalid.profile.json") << R"({"schema_version": 2, "symbols": []})";
        {
            std::ofstream ofs(prof_dir / "android-arm64-deadbeef.profile.json", std::ios::binary | std::ios::trunc);
            ofs << R"({
                "schema_version": 2,
                "profile_id": "android-arm64-deadbeef-hotfix",
                "platform": "android-arm64",
                "arch": "arm64-v8a",
                "build_id": "DEADBEEF99887766554433221100AABBCCDDEEFF",
                "rtti_aliases": { "file_utils": "N7cocos2d14FileUtilsAppleE" },
                "vtable_slots": { "GameplaySeams.GameSceneFinishSlot": 170 },
                "struct_offsets": { "GameplaySeams.GameSceneIsPausedOffset": 1208 },
                "symbols": {
                    "Demo::shifted_fn": {
                        "rva": "0x2000",
                        "bytes": "de ad be ef 10 20 30 40 55 66 77 88 c0 03 5f d6"
                    },
                    "Demo::disabled_fn": {
                        "rva": "0x1400",
                        "disabled": true
                    },
                    "Demo::mismatch_fn": {
                        "rva": "0x2000",
                        "bytes": "00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00"
                    },
                    "Demo::overflow_fn": {
                        "rva": "0xfffffffffff01800",
                        "bytes": "ff 43 03 d1 fd 7b 0b a9 f4 4f 0a a9 a8 11 22 33"
                    }
                }
            })";
        }

        const auto loaded = BindingProfileLoader::load_for_image(
            img, "android-arm64", "arm64-v8a", prof_dir.generic_string());
        ARK_CHECK(loaded.exact_build_match && loaded.loaded_from_external && loaded.profile != nullptr);
        ARK_CHECK(loaded.profile->profile_id == "android-arm64-deadbeef-hotfix");
        ARK_CHECK(loaded.profile->rtti_name("file_utils", "") == "N7cocos2d14FileUtilsAppleE");
        ARK_CHECK(loaded.profile->vtable_slot("GameplaySeams.GameSceneFinishSlot", 168) == 170);
        ARK_CHECK(loaded.profile->struct_offset("GameplaySeams.GameSceneIsPausedOffset", 0x4b0) == 1208);

        img.set_binding_profile(loaded.profile);
        SignatureResolver prof_sig(img);
        ARK_CHECK(prof_sig.verify_entry(kCompileBaseline) == std::optional<uintptr_t>(0x102000));
        ARK_CHECK(prof_sig.verify_entry(kFallbackBaseline) == std::optional<uintptr_t>(0x101800));
        ARK_CHECK(!prof_sig.verify_entry(kDisabledBaseline));
        ARK_CHECK(!prof_sig.verify_entry(kMismatchBaseline));
        ARK_CHECK(!prof_sig.verify_entry(kOverflowBaseline));
        ARK_CHECK(!prof_sig.resolve_or_scan(kDisabledBaseline, "FF 43 03 D1"));

        class RecordingBackend final : public IHookBackend {
        public:
            bool supports_strategy(HookStrategy strategy) const noexcept override {
                return strategy == HookStrategy::InlineCode;
            }
            ark::core::HookHandle hook_vtable_slot(void**, void*) override { return {}; }
            ark::core::HookHandle hook_inline(void* target, void*) override {
                address = reinterpret_cast<uintptr_t>(target);
                return {1, HookStrategy::InlineCode, target};
            }
            bool unhook(const ark::core::HookHandle&) override { return true; }

            uintptr_t address = 0;
        } backend;
        NativeHookRegistry registry(&img, &backend);
        registry.set_inline_hooking_enabled(true);
        void* detour = reinterpret_cast<void*>(+[] {});
        ARK_CHECK(registry.resolve_verified_entry(kCompileBaseline) == std::optional<uintptr_t>(0x102000));
        ARK_CHECK(!registry.hook_inline_verified("demo", kDisabledBaseline, detour, 0, nullptr));
        ARK_CHECK(!registry.hook_inline_verified("demo", kMismatchBaseline, detour, 0, nullptr));
        ARK_CHECK(!registry.hook_inline_verified("demo", kOverflowBaseline, detour, 0, nullptr));
        ARK_CHECK(backend.address == 0);
        ARK_CHECK(registry.hook_inline_verified("demo", kCompileBaseline, detour, 0, nullptr));
        ARK_CHECK(backend.address == 0x102000);
        img.text_buf[0x2000] ^= 0xff; // Simulate live code patched by the first hook.
        ARK_CHECK(registry.resolve_verified_entry(kCompileBaseline) == std::optional<uintptr_t>(0x102000));
        ARK_CHECK(registry.hook_inline_verified("demo.second", kCompileBaseline, detour, 0, nullptr));
        img.set_binding_profile(nullptr);
        ARK_CHECK(img.binding_profile() == nullptr);
    }

    // 3. Full RuntimeHost automatically loads external profile & publishes it in HostProfile + Lua
    {
        fs::create_directories(tmp / "mods", ec);
        RuntimeHostConfig cfg;
        ark::runtime::configure_first_party_extensions(cfg);
        cfg.platform = "android-arm64";
        cfg.arch = "arm64-v8a";
        cfg.base_files_dir = tmp.generic_string();
        cfg.profiles_dir = prof_dir.generic_string();
        cfg.auto_provision_builtin_manager = false;
        cfg.image = std::make_unique<DummyBinaryImage>(
            "deadbeef99887766554433221100aabbccddeeff", "libhost_m710.so");
        const IBinaryImage* raw_img = cfg.image.get();
        cfg.hook_backend = std::make_unique<WritableVTableHookBackend>();
        cfg.logger = std::make_unique<ConsoleLogger>();
        cfg.storage = std::make_unique<TempDirectoryStorage>(tmp, true);
        cfg.create_node_ops = [](const IBinaryImage&, ILogger*, const RttiResolver*) {
            return std::make_unique<MockNodeOps>();
        };

        RuntimeHost host;
        const auto summary = host.start(std::move(cfg));
        ARK_CHECK(host.is_started());
        ARK_CHECK(summary.binding_profile_id == "android-arm64-deadbeef-hotfix");
        ARK_CHECK(summary.binding_profile_source == "external");
        ARK_CHECK(host.binding_profile() != nullptr &&
                  raw_img->binding_profile() == host.binding_profile());

        std::string err;
        ARK_CHECK(host.lua_host()->execute_script("mod.m710", 10, R"LUA(
            local p = ark.registry.host_profile()
            assert(p.binding_profile_id == "android-arm64-deadbeef-hotfix")
            assert(p.binding_profile_source == "external")
            for _, capability in ipairs(p.capabilities) do
                assert(capability ~= "gameplay_preview")
            end
        )LUA", &err));

        host.shutdown();
        ARK_CHECK(raw_img->binding_profile() == nullptr);
    }

    fs::remove_all(tmp, ec);
}

void test_platform_binding_boundary() {
    using namespace ark::core;
    using ark::runtime::FmodAudioService;
    class PlatformImage final : public IBinaryImage {
    public:
        std::string image_name() const override { return "platform-fixture"; }
        std::string build_id() const override { return "7c000077"; }
        uintptr_t base_address() const override { return 0x1000; }
        bool supports_native_game_abi() const noexcept override { return live; }
        std::optional<SectionView> text_section() const override {
            return SectionView{".text", base_address(), reinterpret_cast<const uint8_t*>(words.data()), sizeof(words)};
        }
        std::optional<SectionView> rodata_section() const override { return std::nullopt; }
        std::optional<SectionView> relro_section() const override { return std::nullopt; }
        std::optional<uintptr_t> read_relro_pointer(uintptr_t) const override { return std::nullopt; }
        void* find_exported_symbol(std::string_view) const override { return nullptr; }
        uintptr_t find_module_base(std::string_view module) const override {
            return loaded && (module == "audio-fixture" || module == "provider-fixture") ? 0x5000 : 0;
        }
        void* find_module_symbol(std::string_view module, std::string_view name) const override {
            if (!find_module_base(module)) return nullptr;
            const auto entry = exports.find(name);
            return entry == exports.end() ? nullptr : entry->second;
        }

        bool loaded = false;
        bool live = false;
        std::array<uint32_t, 2> words{10, 20};
        std::unordered_map<std::string_view, void*> exports;
    } image;

    auto profile = std::make_shared<BindingProfile>();
    profile->platform_symbols = {
        {"fmod_lib", "audio-fixture"}, {"audio_provider_lib", "provider-fixture"},
        {"audio_provider_play_sfx", "fx_play"}, {"audio_provider_preload_sfx", "fx_preload"},
        {"audio_provider_stop_sfx", "fx_stop"},
    };
    image.set_binding_profile(profile);
    const auto stub_float_set = +[](void*, float) { return 0; };
    const auto stub_float_get = +[](void*, float*) { return 0; };
    const auto stub_position_set = +[](void*, uint32_t, uint32_t) { return 0; };
    const auto stub_position_get = +[](void*, uint32_t*, uint32_t) { return 0; };
    const auto stub_paused_set = +[](void*, int) { return 0; };
    const auto stub_paused_get = +[](void*, int*) { return 0; };
    const auto stub_fx_path = +[](void*, const char*) {};
    const auto record_fx = +[](void* self, const char*, bool, bool, float, int, int) {
        ++*static_cast<int*>(self);
    };
    image.exports = {
        {"FMOD_Channel_SetFrequency", reinterpret_cast<void*>(stub_float_set)},
        {"FMOD_Channel_GetFrequency", reinterpret_cast<void*>(stub_float_get)},
        {"FMOD_Channel_SetPosition", reinterpret_cast<void*>(stub_position_set)},
        {"FMOD_Channel_GetPosition", reinterpret_cast<void*>(stub_position_get)},
        {"FMOD_Channel_SetPaused", reinterpret_cast<void*>(stub_paused_set)},
        {"FMOD_Channel_GetPaused", reinterpret_cast<void*>(stub_paused_get)},
        {"fx_play", reinterpret_cast<void*>(record_fx)},
        {"fx_preload", reinterpret_cast<void*>(stub_fx_path)},
        {"fx_stop", reinterpret_cast<void*>(stub_fx_path)},
    };
    FmodAudioService audio;
    ARK_CHECK(!audio.bind_game_image(image));
    image.loaded = true;

    class CodeWriter final : public IHookBackend {
    public:
        explicit CodeWriter(PlatformImage& image) : image_(image) {}
        bool supports_strategy(HookStrategy strategy) const noexcept override { return strategy == HookStrategy::InlineCode; }
        HookHandle hook_vtable_slot(void**, void*) override { return {}; }
        bool unhook(const HookHandle&) override { return false; }
        bool replace_code_words(std::span<const CodeWordChange> changes) override {
            ++writes;
            for (const auto& change : changes) {
                image_.words.at((change.address - image_.base_address()) / sizeof(uint32_t)) = change.replacement;
            }
            return true;
        }
        int writes = 0;
    private:
        PlatformImage& image_;
    } backend(image);
    NativeHookRegistry registry(&image, &backend);
    registry.set_inline_hooking_enabled(false);
    ARK_CHECK(!audio.install_provider_hooks(registry));
    ARK_CHECK(audio.ready() && audio.provider_ready());
    int plays = 0;
    audio.set_provider_override(&plays);
    ARK_CHECK(audio.play_sfx_file("fixture.ogg") && plays == 1);
    ARK_CHECK(audio.resolve_active_channel_group() == nullptr);

    const CodeWordChange stock[] = {{0x1000, 10, 11}, {0x1004, 20, 21}};
    ARK_CHECK(!registry.replace_code_words(stock));
    registry.set_inline_hooking_enabled(true);
    ARK_CHECK(!registry.replace_code_words(stock));
    image.live = true;
    const CodeWordChange mismatch[] = {{0x1000, 10, 11}, {0x1004, 99, 21}};
    const CodeWordChange outside[] = {{0x1008, 20, 21}};
    ARK_CHECK(!registry.replace_code_words(mismatch) && !registry.replace_code_words(outside));
    ARK_CHECK(backend.writes == 0 && image.words[0] == 10 && image.words[1] == 20);
    ARK_CHECK(registry.replace_code_words(stock) && backend.writes == 1);
    ARK_CHECK(image.words[0] == 11 && image.words[1] == 21);

    const std::string so_path = ark::tests::find_baseline_so_path();
    if (so_path.empty()) {
        ARK_NOTE_SKIPPED_BASELINE_SO("test_m7_12_runtime_cross_platform_hygiene");
        return;
    }
    OfflineElf64Image clean;
    ARK_CHECK(clean.load(so_path));
    RttiResolver resolver(clean);
    ARK_CHECK(resolver.build_index() > 0);
    using Targets = ark::bindings::CoreTargetNames;
    const auto* primary = ark::bindings::PlatformBindings(clean).find_file_utils(resolver);
    ARK_CHECK(primary && primary->rtti_name == Targets::kFileUtilsAndroid);
    auto override = std::make_shared<BindingProfile>();
    override->rtti_aliases["file_utils"] = Targets::kCocosFileUtils;
    clean.set_binding_profile(override);
    const auto* selected = ark::bindings::PlatformBindings(clean).find_file_utils(resolver);
    ARK_CHECK(selected && selected->rtti_name == Targets::kCocosFileUtils);
    ARK_CHECK(!ark::bindings::has_baseline_game_layout(clean));
}

void test_typed_native_views_and_profile_driven_layout() {
    using namespace ark::core;
    using namespace ark::bindings;
    using namespace ark::runtime;

    // 1. Verify embedded baseline profile carries full layout metadata (vtable_slots, struct_offsets, data_rvas)
    //    and survives JSON serialization round-trip cleanly.
    const BindingProfile* baseline = BindingProfileLoader::baseline_profile();
    ARK_CHECK(baseline != nullptr);
    ARK_CHECK(baseline->vtable_slots.size() == 169u);
    ARK_CHECK(baseline->struct_offsets.size() == 355u);
    ARK_CHECK(baseline->struct_offset("GameplaySeams.ArcColorTouchOwnerOffset", 0) == 0x28u);
    ARK_CHECK(baseline->struct_offset("GameplaySeams.ArcColorReleaseTimeOffset", 0) == 0x2cu);
    ARK_CHECK(baseline->vtable_slot("GameplaySeams.RenderArcEnableClipSlot", 0) == 166u);
    ARK_CHECK(baseline->struct_offset("GameplaySeams.RenderArcForceClipOffset", 0) == 0x2f8u);
    ARK_CHECK(baseline->struct_offset("GameplaySeams.TimingGroupRenderEndMsOffset", 0) == 4u);
    ARK_CHECK(baseline->struct_offset("GameplaySeams.TrackLayerRenderTimeMsOffset", 0) == 0x2e8u);
    ARK_CHECK(baseline->struct_offset("AudioManagerOffsets.HitSfxHistoryOffset", 0) == 0x2d0u);
    ARK_CHECK(baseline->struct_offset("AudioManagerOffsets.HoldSfxHistoryOffset", 0) == 0x2e8u);
    ARK_CHECK(baseline->struct_offset("GameplaySeams.LogicArcGroupPtrOffset", 0) == 0xd8u);
    ARK_CHECK(baseline->vtable_slot("GLViewImplSlots.HandleTouchesCancel", 0) == 31u);
    ARK_CHECK(baseline->struct_offset("GameplaySeams.GameSceneNoFailOffset", 0) == 0x34du);
    ARK_CHECK(baseline->struct_offset("GameplaySeams.GameStateLostShadowOffset", 0) == 0x7cu);
    ARK_CHECK(baseline->data_rvas.size() == 23u);
    ARK_CHECK(baseline->code_patches.size() == 4u);

    auto legacy_profile = *baseline;
    legacy_profile.struct_offsets.erase("GameplaySeams.GameStateLostShadowOffset");
    legacy_profile.struct_offsets["GameplaySeams.GameStateFarShadowOffset"] = 56u;
    legacy_profile.struct_offsets["GameplaySeams.GameStateFarLateOffset"] = 64u;
    ARK_CHECK(ResolvedBindings::from_profile(&legacy_profile)->gameplay.score_state_lost_shadow_offset == 60u);
    legacy_profile.struct_offsets["GameplaySeams.GameStateFarLateOffset"] = 68u;
    ARK_CHECK(ResolvedBindings::from_profile(&legacy_profile)->gameplay.score_state_lost_shadow_offset == 0u);

    std::string parse_err;
    const auto roundtripped = BindingProfile::parse_json(baseline->to_json(), &parse_err);
    ARK_CHECK(roundtripped.has_value());
    ARK_CHECK(roundtripped->symbols.size() == baseline->symbols.size());
    ARK_CHECK(roundtripped->vtable_slots.size() == baseline->vtable_slots.size());
    ARK_CHECK(roundtripped->struct_offsets.size() == baseline->struct_offsets.size());
    ARK_CHECK(roundtripped->data_rvas.size() == baseline->data_rvas.size());
    ARK_CHECK(roundtripped->data_rva("AudioManagerOffsets.GameManagerGlobalRva", 0) == 0x19EB9A8u);

    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const fs::path tmp = fs::temp_directory_path() / ("ark_m8_3_profiles_" + std::to_string(stamp));
    std::error_code ec;
    fs::remove_all(tmp, ec);
    fs::create_directories(tmp, ec);

    // 2. Verify external overlay for baseline Build-ID merges overrides while preserving untouched keys.
    {
        const fs::path overlay_path = tmp / "overlay-baseline.profile.json";
        std::ofstream ofs(overlay_path, std::ios::binary);
        ofs << R"JSON({
  "schema_version": 2,
  "profile_id": "android-arm64-74c3213a-overlay",
  "platform": "android-arm64",
  "arch": "arm64-v8a",
  "build_id": "74c3213a586506c8178cce7b5e21e6abe2cc01df",
  "symbols": {},
  "vtable_slots": {
    "DirectorSlots.MainLoop": 9
  },
  "struct_offsets": {
    "GameplaySeams.GameSceneLogicChartOffset": 1024
  },
  "data_rvas": {
    "AudioManagerOffsets.GameManagerGlobalRva": "0x1a00100"
  }
})JSON";
    }
    const auto overlay_res = BindingProfileLoader::load_for_target(
        "android-arm64", "arm64-v8a", kAndroidArm64BaselineBuildId, tmp.generic_string());
    ARK_CHECK(overlay_res.profile != nullptr);
    ARK_CHECK(overlay_res.loaded_from_external);
    ARK_CHECK(overlay_res.exact_build_match);
    ARK_CHECK(overlay_res.profile->symbols.size() == baseline->symbols.size());
    ARK_CHECK(overlay_res.profile->vtable_slots.size() == baseline->vtable_slots.size());
    ARK_CHECK(overlay_res.profile->struct_offsets.size() == baseline->struct_offsets.size());
    ARK_CHECK(overlay_res.profile->data_rvas.size() == baseline->data_rvas.size());
    const auto overlay_rb = ResolvedBindings::from_profile(overlay_res.profile.get());
    ARK_CHECK(overlay_rb->director.main_loop_slot == 9u);
    ARK_CHECK(overlay_rb->gameplay.game_scene_logic_chart_offset == 1024u);
    ARK_CHECK(overlay_rb->audio.game_manager_global_rva == 0x1a00100u);
    // Untouched baseline entries remain intact:
    ARK_CHECK(overlay_rb->gameplay.game_scene_game_model_offset == 0x3e0u);
    ARK_CHECK(overlay_rb->cocos_node.set_visible_slot == 42u);
    ARK_CHECK(overlay_rb->online_isolation.game_manager_singleton_rva == 0x19EB9A8u);

    // 3. Proof without recompiling: load an external profile for a synthetic future build ID with
    //    SHIFTED struct offsets & SHIFTED vtable slots, and verify runtime services obey them!
    const std::string shifted_build_id = "deadbeef00001111222233334444555566667777";
    {
        const fs::path shifted_path = tmp / "android-arm64-shifted.profile.json";
        std::ofstream ofs(shifted_path, std::ios::binary);
        ofs << R"JSON({
  "schema_version": 2,
  "profile_id": "android-arm64-shifted-test",
  "platform": "android-arm64",
  "arch": "arm64-v8a",
  "build_id": "deadbeef00001111222233334444555566667777",
  "symbols": {},
  "vtable_slots": {
    "GameplaySeams.GameSceneFinishSlot": 12,
    "DirectorSlots.ExpectedSlotCount": 16,
    "DirectorSlots.MainLoop": 11
  },
  "struct_offsets": {
    "GameplaySeams.GameSceneGameModelOffset": 1024,
    "GameplaySeams.GameSceneLogicChartOffset": 1040,
    "GameplaySeams.GameSceneIsFinishedOffset": 1216,
    "GameplaySeams.GameSceneIsPausedOffset": 1224,
    "GameplaySeams.LogicChartIsMirrorOffset": 228,
    "GameplaySeams.GameTimelineOffset": 72,
    "GameplaySeams.GameStateOffset": 80,
    "GameplaySeams.GameIsPausedOffset": 336,
    "GameplaySeams.TimelineUseOverrideOffset": 53,
    "GameplaySeams.TimelineAudioOffsetMsOffset": 48,
    "GameplaySeams.TimelineOverrideMsOffset": 40,
    "GameplaySeams.GameStateScoreOffset": 32,
    "GameplaySeams.GameStateHpOffset": 40,
    "GameplaySeams.GameStateComboOffset": 104,
    "GLViewOffsets.DesignWidth": 36,
    "GLViewOffsets.DesignHeight": 40,
    "GLViewOffsets.ScaleX": 88,
    "GLViewOffsets.ScaleY": 92,
    "OnlineIsolationSignatures.ResultSceneHolderOffset": 776,
    "OnlineIsolationSignatures.ResultHolderDataOffset": 40,
    "OnlineIsolationSignatures.ResultDataNotSavedOffset": 196
  },
  "data_rvas": {
    "AudioManagerOffsets.GameManagerGlobalRva": "0x2000400"
  }
})JSON";
    }

    ShiftedProfileImage shifted_img(shifted_build_id);
    const auto shifted_load = BindingProfileLoader::load_for_image(
        shifted_img, "android-arm64", "arm64-v8a", tmp.generic_string());
    ARK_CHECK(shifted_load.profile != nullptr);
    ARK_CHECK(shifted_load.loaded_from_external);
    ARK_CHECK(shifted_load.exact_build_match);
    shifted_img.set_binding_profile(shifted_load.profile);

    const auto rb = ResolvedBindings::from_image(shifted_img);
    ARK_CHECK(rb->profile_id == "android-arm64-shifted-test");
    ARK_CHECK(rb->gameplay.game_scene_game_model_offset == 1024u);
    ARK_CHECK(rb->gameplay.game_scene_finish_slot == 12u);
    ARK_CHECK(rb->director.main_loop_slot == 11u);
    ARK_CHECK(rb->audio.game_manager_global_rva == 0x2000400u);

    // 3a. Live GameplayContext driven by shifted offsets & shifted finish vtable slot (NO recompile)
    alignas(16) uint8_t scene_buf[0x540]{};
    alignas(16) uint8_t model_buf[0x200]{};
    alignas(16) uint8_t chart_buf[0x120]{};
    alignas(16) uint8_t timeline_buf[0x80]{};
    alignas(16) uint8_t score_buf[0x120]{};
    void* scene_vtable[GameplaySeams::kGameSceneExpectedSlots]{};
    scene_vtable[12] = reinterpret_cast<void*>(&fake_shifted_finish);

    void* scene_vt_ptr = scene_vtable;
    std::memcpy(scene_buf + 0, &scene_vt_ptr, sizeof(void*));
    void* model_ptr = model_buf;
    void* chart_ptr = chart_buf;
    void* timeline_ptr = timeline_buf;
    void* score_ptr = score_buf;
    std::memcpy(scene_buf + 1024, &model_ptr, sizeof(void*));
    std::memcpy(scene_buf + 1040, &chart_ptr, sizeof(void*));
    chart_buf[228] = 1; // shifted LogicChartIsMirrorOffset
    std::memcpy(model_buf + 72, &timeline_ptr, sizeof(void*));
    std::memcpy(model_buf + 80, &score_ptr, sizeof(void*));
    timeline_buf[53] = 1; // shifted TimelineUseOverrideOffset
    const int32_t audio_off = 55;
    const int32_t override_ms = 12400; // effective_time_ms = 12400 - 55 = 12345
    std::memcpy(timeline_buf + 48, &audio_off, sizeof(audio_off));
    std::memcpy(timeline_buf + 40, &override_ms, sizeof(override_ms));
    const int32_t init_score = 9876543;
    const float init_hp = 82.5f;
    const int32_t init_combo = 321;
    std::memcpy(score_buf + 32, &init_score, sizeof(init_score));
    std::memcpy(score_buf + 40, &init_hp, sizeof(init_hp));
    std::memcpy(score_buf + 104, &init_combo, sizeof(init_combo));

    GameplayContext gp(nullptr, nullptr, nullptr);
    gp.set_bindings(rb);
    gp.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
    gp.attach_game_scene(scene_buf);

    ARK_CHECK(gp.chart_is_mirrored());
    const auto st = gp.read_state();
    ARK_CHECK(st.active);
    ARK_CHECK(!st.finished);
    ARK_CHECK(!st.paused);
    ARK_CHECK(st.time_ms == 12345);
    ARK_CHECK(st.score == 9876543);
    ARK_CHECK(st.hp == 82.5f);
    ARK_CHECK(st.combo == 321);

    // Mutate HP via GameplayContext: must write to shifted offset 40 and leave baseline offset 0x1c (28) zero!
    ARK_CHECK(gp.set_hp(64.25f));
    float shifted_hp_read = 0.0f;
    float baseline_hp_read = -1.0f;
    std::memcpy(&shifted_hp_read, score_buf + 40, sizeof(float));
    std::memcpy(&baseline_hp_read, score_buf + 0x1c, sizeof(float));
    ARK_CHECK(shifted_hp_read == 64.25f);
    ARK_CHECK(baseline_hp_read == 0.0f);

    // End game via GameplayContext: must dispatch through shifted slot[12]!
    g_shifted_finish_calls = 0;
    g_shifted_finish_scene = nullptr;
    g_shifted_finish_lost = false;
    ARK_CHECK(gp.end_game(true));
    ARK_CHECK(g_shifted_finish_calls == 1);
    ARK_CHECK(g_shifted_finish_scene == scene_buf);
    ARK_CHECK(g_shifted_finish_lost);
    gp.detach_game_scene(scene_buf);

    // 3b. Typed ResultSceneView & GLViewView respect shifted offsets from the same ResolvedBindings
    alignas(16) uint8_t res_scene[0x340]{};
    alignas(16) uint8_t res_holder[0x40]{};
    alignas(16) uint8_t res_data[0x100]{};
    void* holder_ptr = res_holder;
    void* data_ptr = res_data;
    std::memcpy(res_scene + 776, &holder_ptr, sizeof(void*));
    std::memcpy(res_holder + 40, &data_ptr, sizeof(void*));
    ResultSceneView(res_scene, *rb).holder().data().set_not_saved(1);
    ARK_CHECK(res_data[196] == 1);
    ARK_CHECK(res_data[0xAC] == 0);

    alignas(16) uint8_t gl_buf[0x80]{};
    const float dw = 1920.0f, dh = 1080.0f, sx = 1.5f, sy = 1.5f;
    std::memcpy(gl_buf + 36, &dw, sizeof(float));
    std::memcpy(gl_buf + 40, &dh, sizeof(float));
    std::memcpy(gl_buf + 88, &sx, sizeof(float));
    std::memcpy(gl_buf + 92, &sy, sizeof(float));
    const GLViewView glv(gl_buf, *rb);
    ARK_CHECK(glv.design_width() == 1920.0f);
    ARK_CHECK(glv.design_height() == 1080.0f);
    ARK_CHECK(glv.scale_x() == 1.5f);
    ARK_CHECK(glv.scale_y() == 1.5f);

    // 3c. Live DirectorTickService hooks shifted slot[11] from ShiftedProfileImage, leaving baseline slot[7] untouched!
    RttiResolver resolver(shifted_img);
    WritableVTableHookBackend hook_backend;
    NativeHookRegistry hook_registry(&shifted_img, &hook_backend);
    DirectorTickService tick_svc(resolver, hook_registry);

    void* dir_vt[16]{};
    dir_vt[7] = reinterpret_cast<void*>(&fake_baseline_director_main_loop);
    dir_vt[11] = reinterpret_cast<void*>(&fake_shifted_director_main_loop);
    int frame_callbacks = 0;
    ARK_CHECK(tick_svc.install_on_vtable(dir_vt, 16, [&](float) { ++frame_callbacks; }));
    ARK_CHECK(dir_vt[7] == reinterpret_cast<void*>(&fake_baseline_director_main_loop));
    ARK_CHECK(dir_vt[11] != reinterpret_cast<void*>(&fake_shifted_director_main_loop));

    g_shifted_mainloop_orig_calls = 0;
    g_baseline_mainloop_orig_calls = 0;
    using MainLoopFn = void (*)(void*);
    reinterpret_cast<MainLoopFn>(dir_vt[11])(nullptr);
    ARK_CHECK(frame_callbacks == 1);
    ARK_CHECK(g_shifted_mainloop_orig_calls == 1);
    ARK_CHECK(g_baseline_mainloop_orig_calls == 0);

    tick_svc.uninstall();
    ARK_CHECK(dir_vt[11] == reinterpret_cast<void*>(&fake_shifted_director_main_loop));

    fs::remove_all(tmp, ec);
}

void test_test_blindspot_closure_and_binding_facts() {
    using namespace ark::core;
    using namespace ark::core::crypto;
    namespace fs = std::filesystem;

    // 1. Honest CTest SKIP_RETURN_CODE contract
    static_assert(ark::tests::kTestSkipReturnCode == 77);

    // 2. Load committed non-proprietary binding fact snapshot (works cleanly in CI with NO .so!)
    fs::path facts_path = "bindings/profiles/android-arm64-74c3213a.facts.json";
    if (!fs::is_regular_file(facts_path)) {
        facts_path = "../bindings/profiles/android-arm64-74c3213a.facts.json";
    }
    ARK_CHECK(fs::is_regular_file(facts_path));

    std::ifstream ifs(facts_path, std::ios::binary);
    ARK_CHECK(ifs.good());
    const std::string raw((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
    std::string err;
    const auto parsed = json::parse(raw, &err);
    ARK_CHECK(parsed && parsed->is_obj());

    const auto* baseline = BindingProfileLoader::baseline_profile();
    ARK_CHECK(baseline != nullptr);

    ARK_CHECK(parsed->find("facts_schema") && parsed->find("facts_schema")->as_int(0) == 1);
    ARK_CHECK(parsed->find("profile_id") && parsed->find("profile_id")->as_str() == baseline->profile_id);
    ARK_CHECK(parsed->find("build_id") && parsed->find("build_id")->as_str() == baseline->build_id);

    // 3. Verify counts and 1:1 non-proprietary SHA-256 prologue digests for EVERY baseline symbol
    const auto* counts = parsed->find("counts");
    ARK_CHECK(counts && counts->is_obj());
    ARK_CHECK(counts->find("profile_symbols") &&
              static_cast<size_t>(counts->find("profile_symbols")->as_int(0)) == baseline->symbols.size());
    ARK_CHECK(counts->find("vtable_slots") &&
              static_cast<size_t>(counts->find("vtable_slots")->as_int(0)) == baseline->vtable_slots.size());
    ARK_CHECK(counts->find("struct_offsets") &&
              static_cast<size_t>(counts->find("struct_offsets")->as_int(0)) == baseline->struct_offsets.size());
    ARK_CHECK(counts->find("data_rvas") &&
              static_cast<size_t>(counts->find("data_rvas")->as_int(0)) == baseline->data_rvas.size());
    ARK_CHECK(counts->find("core_target_names") && counts->find("core_target_names")->as_int(0) >= 68);
    ARK_CHECK(counts->find("vn_script_classes") && counts->find("vn_script_classes")->as_int(0) >= 17);
    ARK_CHECK(counts->find("total_rtti_classes") && counts->find("total_rtti_classes")->as_int(0) >= 900);

    const auto* entries = parsed->find("verified_entries");
    ARK_CHECK(entries && entries->is_obj() && entries->as_obj()->size() == baseline->symbols.size());
    for (const auto& [sym, b_entry] : baseline->symbols) {
        const auto* f_entry = entries->find(sym);
        ARK_CHECK(f_entry && f_entry->is_obj());
        // Must contain ZERO raw proprietary instruction bytes
        ARK_CHECK(f_entry->find("bytes") == nullptr);
        ARK_CHECK(f_entry->find("expected_bytes") == nullptr);
        ARK_CHECK(f_entry->find("mask") == nullptr);

        const auto* rva_v = f_entry->find("rva");
        const auto* sha_v = f_entry->find("prologue_sha256");
        ARK_CHECK(rva_v && rva_v->is_str() && sha_v && sha_v->is_str());
        const uint64_t f_rva = std::stoull(rva_v->as_str(), nullptr, 0);
        ARK_CHECK(f_rva == b_entry.rva);

        const std::string expected_sha =
            sha256_hex(b_entry.expected_bytes.data(), b_entry.expected_bytes.size());
        ARK_CHECK(sha_v->as_str() == expected_sha);
    }

    // 4. Verify critical RTTI classes are recorded as present in the snapshot
    const auto* rtti = parsed->find("rtti_classes");
    ARK_CHECK(rtti && rtti->is_obj());
    const char* kCriticalClasses[] = {
        "AppDelegate", "AudioManager", "GameScene", "N7cocos2d16FileUtilsAndroidE",
        "StorySceneV2", "VNScriptSay", "CourseSelectScene",
    };
    for (const char* cls : kCriticalClasses) {
        const auto* rec = rtti->find(cls);
        ARK_CHECK(rec && rec->is_obj() && rec->find("present") && rec->find("present")->as_bool(false));
    }
}

void test_multi_build_id_profiles_and_version_adaptation() {
    using namespace ark::core;
    using namespace ark::bindings;
    namespace fs = std::filesystem;

    constexpr std::string_view kBuildId731 = "831159a0f34cdb35295c9c190968ac75686ed23c";
    constexpr std::string_view kBuildId731c = "bddf738970cd6fb180628876195edd550cf1f763";

    // 1. All three embedded Android ARM64 profiles (6.x baseline, 7.3.1, 7.3.1c) must load cleanly.
    const auto& embedded = BindingProfileLoader::load_embedded_profiles();
    ARK_CHECK(embedded.size() >= 3u);

    const auto res_base = BindingProfileLoader::load_for_target(
        "android-arm64", "arm64-v8a", kAndroidArm64BaselineBuildId);
    const auto res_731 = BindingProfileLoader::load_for_target(
        "android-arm64", "arm64-v8a", kBuildId731);
    const auto res_731c = BindingProfileLoader::load_for_target(
        "android-arm64", "arm64-v8a", kBuildId731c);
    const auto res_unknown = BindingProfileLoader::load_for_target(
        "android-arm64", "arm64-v8a", "00112233445566778899aabbccddeeff00112233");

    ARK_CHECK(res_base.exact_build_match && res_base.profile && res_base.profile->profile_id == "android-arm64-74c3213a");
    ARK_CHECK(res_731.exact_build_match && res_731.profile && res_731.profile->profile_id == "android-arm64-831159a0");
    ARK_CHECK(res_731c.exact_build_match && res_731c.profile && res_731c.profile->profile_id == "android-arm64-bddf7389");
    ARK_CHECK(!res_unknown.exact_build_match && res_unknown.profile && res_unknown.profile->source == "unmatched");

    // 2. Multi-Build-ID layout guard honors exact embedded & external profiles, fails closed on relocated/unmatched.
    const auto rb_base = ResolvedBindings::from_profile(res_base.profile.get(), kAndroidArm64BaselineBuildId);
    const auto rb_731 = ResolvedBindings::from_profile(res_731.profile.get(), kBuildId731);
    const auto rb_731c = ResolvedBindings::from_profile(res_731c.profile.get(), kBuildId731c);
    const auto rb_unknown = ResolvedBindings::from_profile(res_unknown.profile.get(), "00112233445566778899aabbccddeeff00112233");
    ARK_CHECK(rb_base && rb_base->verified_layout);
    ARK_CHECK(rb_731 && rb_731->verified_layout);
    ARK_CHECK(rb_731c && rb_731c->verified_layout);
    ARK_CHECK(rb_unknown && !rb_unknown->verified_layout);

    BindingProfile relocated_prof = *res_731.profile;
    relocated_prof.source = "relocated";
    const auto rb_relocated = ResolvedBindings::from_profile(&relocated_prof, kBuildId731);
    ARK_CHECK(rb_relocated && !rb_relocated->verified_layout);

    BindingProfile ext_prof = *res_731.profile;
    ext_prof.source = "external";
    ext_prof.build_id = "fedcba9876543210fedcba9876543210fedcba98";
    const auto rb_ext = ResolvedBindings::from_profile(&ext_prof, ext_prof.build_id);
    ARK_CHECK(rb_ext && rb_ext->verified_layout);
    ARK_CHECK(!has_verified_game_profile(&ext_prof, "1111111111111111111111111111111111111111"));

    // 3. Verify 7.3.1 / 7.3.1c shifted vtable slots, struct offsets, and data RVAs are resolved cleanly.
    for (const auto& rb : {rb_731, rb_731c}) {
        ARK_CHECK(rb->song_select.expected_slots == 197u);
        ARK_CHECK(rb->song_select.on_diff_changed_slot == 172u);
        ARK_CHECK(rb->song_select.song_selected_slot == 190u);
        ARK_CHECK(rb->song_select.select_song_slot == 191u);
        ARK_CHECK(rb->song_select.selected_song_ptr_offset == 1040u);
        ARK_CHECK(rb->song_select.selected_difficulty_offset == 1048u);
        ARK_CHECK(rb->partner.character_ability_expected_slots == 37u);
        ARK_CHECK(rb->story.vn_scene_expected_slots == 164u);
        ARK_CHECK(rb->course_mode.course_select_expected_slots == 186u);
        ARK_CHECK(rb->gameplay.game_scene_size_bytes == 1264u);
        ARK_CHECK(rb->gameplay.track_layer_size_bytes == 1008u);
        ARK_CHECK(rb->gameplay.track_layer_flag_3c0_offset == 984u);
        ARK_CHECK(rb->gameplay.track_layer_tail_3c4_offset == 988u);
        ARK_CHECK(rb->gameplay.logic_arc_color_offset == 348u);
        ARK_CHECK(rb->gameplay.score_state_combo_offset == 28u);
        ARK_CHECK(rb->gameplay.score_state_final_score_ptr_offset == 104u);
        ARK_CHECK(rb->gameplay.score_state_lifebar_vec_begin_offset == 160u);
        ARK_CHECK(rb->gameplay.lifebar_state_hp_offset == 16u);
        ARK_CHECK(rb->gameplay.lifebar_state_initial_hp_offset == 72u);
        ARK_CHECK(rb->online_isolation.result_data_not_saved_offset == 180u);
    }
    ARK_CHECK(rb_731->audio.game_manager_global_rva == 0x1c92968u);
    ARK_CHECK(rb_731c->audio.game_manager_global_rva == 0x1c74e00u);
    ARK_CHECK(rb_731->online_isolation.result_upload_check_return_rvas[0] == 0x18413dcu);
    ARK_CHECK(rb_731c->online_isolation.result_upload_check_return_rvas[0] == 0x1ac596cu);

    // 4. ScoreStateView transparent HP indirection: 6.x inline HP vs 7.3.1+ LifeBarState vector.
    {
        std::array<uint8_t, 256> ss6{};
        ScoreStateView v6(ss6.data(), *rb_base);
        v6.set_hp(64.5f);
        v6.set_initial_hp(100.0f);
        ARK_CHECK(std::fabs(v6.hp() - 64.5f) < 1e-4f);
        ARK_CHECK(std::fabs(v6.initial_hp() - 100.0f) < 1e-4f);

        std::array<uint8_t, 256> ss7{};
        std::array<uint8_t, 128> lb0{};
        std::array<uint8_t, 128> lb1{};
        void* bars[2] = {lb0.data(), lb1.data()};
        int32_t active_idx = 1;
        void* const* vec_begin = bars;
        void* const* vec_end = bars + 2;
        std::memcpy(ss7.data() + 156, &active_idx, sizeof(active_idx));
        std::memcpy(ss7.data() + 160, &vec_begin, sizeof(vec_begin));
        std::memcpy(ss7.data() + 168, &vec_end, sizeof(vec_end));

        ScoreStateView v7(ss7.data(), *rb_731);
        v7.set_hp(82.25f);
        v7.set_initial_hp(50.0f);
        ARK_CHECK(std::fabs(v7.hp() - 82.25f) < 1e-4f);
        ARK_CHECK(std::fabs(v7.initial_hp() - 50.0f) < 1e-4f);
        float raw_lb1_hp = 0.0f;
        float raw_lb1_init = 0.0f;
        std::memcpy(&raw_lb1_hp, lb1.data() + 16, sizeof(raw_lb1_hp));
        std::memcpy(&raw_lb1_init, lb1.data() + 72, sizeof(raw_lb1_init));
        ARK_CHECK(std::fabs(raw_lb1_hp - 82.25f) < 1e-4f);
        ARK_CHECK(std::fabs(raw_lb1_init - 50.0f) < 1e-4f);

        // Null/empty LifeBarState vector fails safely to 0.0f without dereferencing null.
        std::array<uint8_t, 256> ss7_empty{};
        ScoreStateView v7_empty(ss7_empty.data(), *rb_731);
        ARK_CHECK(v7_empty.hp() == 0.0f);
        ARK_CHECK(v7_empty.initial_hp() == 0.0f);
        v7_empty.set_hp(10.0f);
        ARK_CHECK(v7_empty.hp() == 0.0f);
    }

    // 5. Optional live offline ELF verification against local 7.3.1 & 7.3.1c binaries when present.
    struct TargetBinaryCheck {
        const char* rel_path;
        std::string_view expected_build_id;
        std::string_view expected_profile_id;
    };
    constexpr TargetBinaryCheck kTargets[] = {
        {"OtherGameLibVersion/Android/7.3.1/arm64-v8a/libcocos2dcpp.so", kBuildId731, "android-arm64-831159a0"},
        {"OtherGameLibVersion/Android/7.3.1c/arm64-v8a/libcocos2dcpp.so", kBuildId731c, "android-arm64-bddf7389"},
    };
    const auto resolve_repo_file = [](const char* rel) -> fs::path {
        std::error_code ec;
        fs::path cur = fs::current_path(ec);
        for (int depth = 0; depth < 6 && !cur.empty(); ++depth) {
            for (const fs::path cand : {cur / rel, cur / "Others" / "game_binaries" / rel}) {
                if (fs::is_regular_file(cand, ec)) {
                    return cand;
                }
            }
            fs::path parent = cur.parent_path();
            if (parent == cur) break;
            cur = std::move(parent);
        }
        return {};
    };
    size_t verified_live_binaries = 0;
    for (const auto& t : kTargets) {
        const fs::path so_path = resolve_repo_file(t.rel_path);
        if (so_path.empty()) {
            continue;
        }
        ++verified_live_binaries;
        OfflineElf64Image img;
        ARK_CHECK(img.load(so_path.generic_string()));
        ARK_CHECK(img.build_id() == t.expected_build_id);

        RttiResolver rtti(img);
        const size_t rtti_count = rtti.build_index();
        ARK_CHECK(rtti_count >= 1080u);
        ARK_CHECK(rtti.find_class("LifeBarState") != nullptr);
        ARK_CHECK(rtti.find_class("KonzetsuChallengeHubLayer") != nullptr);
        ARK_CHECK(rtti.find_classes_with_prefix("SpecialScene").size() == 30u);

        const auto loaded = BindingProfileLoader::load_for_image(
            img, "android-arm64", "arm64-v8a", {}, nullptr, &rtti);
        ARK_CHECK(loaded.exact_build_match);
        ARK_CHECK(loaded.profile && loaded.profile->profile_id == t.expected_profile_id);
        img.set_binding_profile(loaded.profile);

        // Verify 100% of all 183 profile symbols match exact ELF prologues & build clean ARM64 trampolines!
        SignatureResolver sig(img, loaded.profile);
        size_t verified_count = 0;
        for (const auto& [sym_name, entry] : loaded.profile->symbols) {
            if (entry.disabled) continue;
            const VerifiedEntry ve{sym_name.c_str(), entry.rva, entry.expected_bytes};
            const auto addr = sig.verify_entry(ve);
            ARK_CHECK(addr.has_value());
            if (addr) {
                ++verified_count;
            }
        }
        ARK_CHECK(verified_count == loaded.profile->symbols.size());
        ARK_CHECK(verified_count >= 188u);

        // Verify key inline-hooked prologues build valid ARM64 trampolines on 7.3.1 / 7.3.1c
        const auto check_trampoline = [&](const VerifiedEntry& ve) {
            const auto addr = sig.verify_entry(ve);
            ARK_CHECK(addr.has_value());
            if (!addr) return;
            std::array<uint8_t, 16> raw_code{};
            const auto* ent = loaded.profile->find_symbol(ve.name);
            ARK_CHECK(ent != nullptr);
            if (!ent) return;
            raw_code = ent->expected_bytes;
            const auto built = Arm64TrampolineBuilder::build(*addr, raw_code.data(), 0x7000000000ULL);
            ARK_CHECK(built.ok);
        };
        check_trampoline(GameplayTimelineSignatures::kClockUpdate);
        check_trampoline(OnlineIsolationSignatures::kOnlineEligible);
        check_trampoline(ChartCompilationSignatures::kArcTapPosition);
        check_trampoline(LiveCatalogSignatures::kCellUpdate);

        // Also verify all 3 relocation seeds resolve uniquely via relocate_arm64_binding() on 7.3.1 & 7.3.1c!
        const auto* base_prof = BindingProfileLoader::baseline_profile();
        ARK_CHECK(base_prof != nullptr);
        if (base_prof) {
            size_t seed_count = 0;
            for (const auto& [sym_name, base_entry] : base_prof->symbols) {
                if (!base_entry.relocation.has_value()) continue;
                ++seed_count;
                const auto reloc = relocate_arm64_binding(img, base_entry, &rtti);
                const auto* target_entry = loaded.profile->find_symbol(sym_name);
                ARK_CHECK(target_entry != nullptr);
                ARK_CHECK(reloc.rva.has_value());
                if (reloc.rva && target_entry) {
                    ARK_CHECK(*reloc.rva == target_entry->rva);
                }
            }
            ARK_CHECK(seed_count >= 3u);
        }
        std::cout << "  [M9.5] Verified live ELF " << t.expected_profile_id
                  << " (" << rtti_count << " RTTI classes, " << verified_count << " symbols)\n";
    }
    if (baseline_so_required_by_env() && !resolve_repo_file(kTargets[0].rel_path).empty()) {
        ARK_CHECK(verified_live_binaries == 2u);
    }
}

namespace {

static constexpr std::array<std::string_view, 1> kSpyReqBindings = {"symbol:GameModel::seek"};
static constexpr std::array<std::string_view, 1> kSpyDeclaredCaps = {"m96_spy_cap"};
static constexpr runtime::ModuleManifest kSpyManifest = {
    "m96_spy",
    runtime::ModuleKind::Kernel,
    "",
    false,
    {}, {}, {}, {},
    std::span<const std::string_view>{kSpyReqBindings},
    std::span<const std::string_view>{kSpyDeclaredCaps},
    {},
    {},
};

class SpyBindingModule final : public runtime::ManifestRuntimeModule {
public:
    explicit SpyBindingModule(bool* hooks_called_out)
        : ManifestRuntimeModule(kSpyManifest), hooks_called_(hooks_called_out) {}
    bool install_hooks(runtime::RuntimeContext&) override {
        if (hooks_called_) *hooks_called_ = true;
        return true;
    }

private:
    bool* hooks_called_ = nullptr;
};

runtime::RuntimeHostConfig make_coverage_host_cfg(const std::filesystem::path& sub,
                                                  std::unique_ptr<core::IBinaryImage> img,
                                                  bool with_extensions = false,
                                                  const std::filesystem::path& profiles_dir = {}) {
    auto cfg = make_test_runtime_config(sub, {
        .with_extensions = with_extensions,
        .open_extension_dsos = with_extensions,
        .writable_vtable_hooks = false,
        .platform = "android-arm64",
        .image = std::move(img),
    });
    cfg.arch = "arm64-v8a";
    if (!profiles_dir.empty()) cfg.profiles_dir = profiles_dir.generic_string();
    return cfg;
}

} // namespace

void test_binding_coverage_partial_profile_degradation() {
    using namespace ark::core;
    using namespace ark::runtime;
    namespace fs = std::filesystem;

    files::ScopedTempDir tmp("ark_m9_6_partial");
    const BindingProfile* base_prof = BindingProfileLoader::baseline_profile();
    ARK_CHECK(base_prof != nullptr);

    // Enforced partial profile on a synthetic host image (runs in CI even without libcocos2dcpp.so).
    {
        const fs::path sub = tmp / "partial_synthetic";
        const fs::path prof_dir = sub / "profiles";
        std::error_code ec;
        fs::create_directories(prof_dir, ec);

        BindingProfile partial = *base_prof;
        partial.profile_id = "android-arm64-m96-partial";
        partial.build_id = "aabbccddeeff00112233445566778899aabbccdd";
        partial.symbols["GameModel::seek"].disabled = true;
        partial.symbols["ChartCompile::aff_parse"].disabled = true;
        files::write_text_file(prof_dir / "partial.profile.json", partial.to_json());

        bool spy_hooks_called = false;
        auto cfg = make_coverage_host_cfg(
            sub, std::make_unique<DummyBinaryImage>(partial.build_id, "libcocos2dcpp.so"), true, prof_dir);
        cfg.enforce_binding_coverage = true;
        cfg.register_extensions = [&](ModuleRegistry& reg, std::string& err) {
            return reg.register_module(std::make_unique<SpyBindingModule>(&spy_hooks_called), &err);
        };

        RuntimeHost host;
        const auto summary = host.start(std::move(cfg));
        ARK_CHECK(host.is_started());
        ARK_CHECK(summary.capability_graph.binding_enforcement_active);
        ARK_CHECK(summary.binding_coverage_ratio() > 0.0 && summary.binding_coverage_ratio() < 1.0);
        ARK_CHECK(summary.modules_degraded_bindings >= 3u);
        ARK_CHECK(!spy_hooks_called);

        const auto* spy_st = summary.capability_graph.find_module("m96_spy");
        ARK_CHECK(spy_st && spy_st->state == ModuleActivationState::DegradedMissingBindings);
        ARK_CHECK(spy_st && spy_st->missing_bindings.size() == 1u &&
                  spy_st->missing_bindings[0] == "symbol:GameModel::seek");
        ARK_CHECK(!summary.has_capability("m96_spy_cap"));
        ARK_CHECK(summary.capability_graph.is_capability_degraded("m96_spy_cap"));

        const auto* timing_st = summary.capability_graph.find_module("timing");
        ARK_CHECK(timing_st && timing_st->state == ModuleActivationState::DegradedMissingBindings);
        ARK_CHECK(timing_st && std::ranges::find(timing_st->missing_bindings, "symbol:GameModel::seek") !=
                                   timing_st->missing_bindings.end());
        ARK_CHECK(!summary.has_capability("gameplay_timeline"));
        ARK_CHECK(summary.capability_graph.is_capability_degraded("gameplay_timeline"));

        const auto* cp_st = summary.capability_graph.find_module("chart_pipeline");
        ARK_CHECK(cp_st && cp_st->state == ModuleActivationState::DegradedMissingBindings);
        ARK_CHECK(!summary.has_capability("chart_pipeline"));
        ARK_CHECK(summary.capability_graph.is_capability_degraded("chart_pipeline"));

        // Modules whose required symbol keys are all enabled remain active!
        ARK_CHECK(summary.is_module_active("ui_bridge"));
        ARK_CHECK(summary.is_module_active("platform_bridge"));
        ARK_CHECK(summary.has_capability("platform_bridge"));
        ARK_CHECK(summary.is_module_active("net"));
        ARK_CHECK(summary.has_capability("net_route"));
        ARK_CHECK(summary.is_module_active("vfs"));

        // M10.3: First-party Manifest v3 extensions with unsatisfied required_binding_keys
        // degrade BEFORE dlopen, while binding-free extensions stay active.
#if ARK_EXT_PRESENTATION
        const auto* story_st = summary.capability_graph.find_module("ark.story");
        ARK_CHECK(story_st && story_st->state == ModuleActivationState::DegradedMissingBindings);
        ARK_CHECK(story_st && !story_st->missing_bindings.empty());
        ARK_CHECK(!summary.has_capability("story_graph_injection"));
        ARK_CHECK(summary.capability_graph.is_capability_degraded("story_graph_injection"));
        // ark.partners no longer requires dead BackgroundCharacter RTTI (removed in WP-2.3.0-D);
        // ark.story still degrades before load when StorySceneV2/VNScene/VNScript are missing.
        ARK_CHECK(summary.is_module_active("ark.partners"));
        ARK_CHECK(summary.is_module_active("ark.live_art"));
        ARK_CHECK(summary.is_module_active("ark.world"));
#endif
#if ARK_EXT_PLAY
        ARK_CHECK(summary.is_module_active("ark.modes"));
        ARK_CHECK(summary.is_module_active("ark.replay"));
#endif

        // Verify Lua ark.registry.host_profile() exposes exact degraded capability graph
        std::string err;
        ARK_CHECK(host.lua_host()->execute_script("test.m9_6.lua", 10, R"LUA(
            local hp = assert(ark.registry.host_profile())
            assert(hp.binding_enforcement_active == true)
            assert(hp.binding_coverage_ratio > 0 and hp.binding_coverage_ratio < 1)
            assert(hp.required_bindings_total > 0 and hp.required_bindings_satisfied < hp.required_bindings_total)
            local has_cap = function(list, name)
                for _, v in ipairs(list or {}) do if v == name then return true end end
                return false
            end
            assert(not has_cap(hp.capabilities, "m96_spy_cap"))
            assert(not has_cap(hp.capabilities, "gameplay_timeline"))
            assert(not has_cap(hp.capabilities, "chart_pipeline"))
            assert(has_cap(hp.capabilities, "platform_bridge"))
            assert(has_cap(hp.capabilities, "net_route"))
            assert(has_cap(hp.degraded_capabilities, "m96_spy_cap"))
            assert(has_cap(hp.degraded_capabilities, "gameplay_timeline"))
            assert(has_cap(hp.degraded_capabilities, "chart_pipeline"))
            assert(has_cap(hp.degraded_modules, "timing"))
            assert(has_cap(hp.degraded_modules, "chart_pipeline"))
            assert(has_cap(hp.degraded_modules, "m96_spy"))
            local mc = assert(hp.module_capabilities)
            assert(mc.timing.state == "degraded_missing_bindings" and mc.timing.active == false)
            assert(mc.ui_bridge.state == "active" and mc.ui_bridge.active == true)
            assert(mc.platform_bridge.state == "active" and mc.platform_bridge.active == true)
            assert(mc.m96_spy.missing_bindings[1] == "symbol:GameModel::seek")
        )LUA", &err));
        if (!err.empty()) std::cerr << err << "\n";

        // Verify Native C-ABI ark:runtime_services v1.1 probing agrees 100% with Lua & CapabilityGraph
        ArkModApiExport rs_exp{};
        ARK_CHECK(host.loader()->mod_bus().import_native_api(
            ARK_RUNTIME_SERVICES_API_MOD_ID, ARK_RUNTIME_SERVICES_API_NAME,
            ARK_RUNTIME_SERVICES_API_VERSION, &rs_exp));
        ARK_CHECK(rs_exp.api_version >= ARK_RUNTIME_SERVICES_API_VERSION);
        const auto* rs_api = static_cast<const ArkRuntimeServicesAPI*>(rs_exp.api_table);
        ARK_CHECK(rs_api != nullptr);
        ARK_CHECK(rs_api->registry_has_capability("platform_bridge"));
        ARK_CHECK(rs_api->registry_has_capability("net_route"));
        ARK_CHECK(!rs_api->registry_has_capability("m96_spy_cap"));
        ARK_CHECK(!rs_api->registry_has_capability("gameplay_timeline"));
        ARK_CHECK(!rs_api->registry_has_capability("chart_pipeline"));
        ARK_CHECK(rs_api->registry_is_module_active("ui_bridge"));
        ARK_CHECK(rs_api->registry_is_module_active("platform_bridge"));
        ARK_CHECK(!rs_api->registry_is_module_active("timing"));
        ARK_CHECK(!rs_api->registry_is_module_active("chart_pipeline"));
        ARK_CHECK(!rs_api->registry_is_module_active("m96_spy"));

        auto* registry = host.module_registry().service<IRegistryPort>();
        ARK_CHECK(registry);
        ARK_CHECK(registry->host_profile().supported_capabilities == summary.capability_graph.active_capabilities);
        const auto* world_play = summary.capability_graph.find_capability("world_play");
        ARK_CHECK(world_play && world_play->active == rs_api->registry_has_capability("world_play"));

        // A capability can disappear entirely between module graph rebuilds.
        for (int phase = 0; phase < 3; ++phase) {
            const bool available = phase != 1;
            ModuleCapabilityStatus probe;
            probe.module_id = "test.snapshot_provider";
            if (available) probe.active_capabilities.emplace_back("snapshot_probe");
            host.module_registry().record_external_capability_node(std::move(probe));
            registry->add_host_capabilities({"snapshot_refresh_" + std::to_string(phase)});

            const auto updated = host.summary();
            const auto profile = registry->host_profile();
            ARK_CHECK(updated.has_capability("snapshot_probe") == available);
            ARK_CHECK(rs_api->registry_has_capability("snapshot_probe") == available);
            ARK_CHECK(profile.supported_capabilities == updated.capability_graph.active_capabilities);
            ARK_CHECK((updated.capability_graph.find_capability("snapshot_probe") != nullptr) == available);
        }

        size_t sat = 0, tot = 0;
        const double cov = rs_api->registry_get_binding_coverage(&sat, &tot);
        ARK_CHECK(tot > 0 && sat < tot && cov > 0.0 && cov < 1.0);

        std::vector<std::string> degraded_via_cabi;
        const size_t n_deg = rs_api->registry_list_capabilities(
            true,
            [](const char* cap, void* ud) -> bool {
                static_cast<std::vector<std::string>*>(ud)->emplace_back(cap);
                return true;
            },
            &degraded_via_cabi);
        ARK_CHECK(n_deg == degraded_via_cabi.size() && n_deg >= 3u);
        ARK_CHECK(std::ranges::find(degraded_via_cabi, "gameplay_timeline") != degraded_via_cabi.end());
        ARK_CHECK(std::ranges::find(degraded_via_cabi, "chart_pipeline") != degraded_via_cabi.end());
        ARK_CHECK(std::ranges::find(degraded_via_cabi, "m96_spy_cap") != degraded_via_cabi.end());

        host.shutdown();
    }
}

void test_binding_coverage_safe_mode_degradation() {
    using namespace ark::core;
    using namespace ark::runtime;
    namespace fs = std::filesystem;

    files::ScopedTempDir tmp("ark_m9_6_safe_mode");
    std::error_code ec;
    const fs::path safe_sub = tmp / "safe_mode_cap_graph";
    fs::create_directories(safe_sub / "cache", ec);
    for (uint32_t i = 0; i < CrashGuard::kSafeModeThreshold; ++i) {
        CrashGuard g((safe_sub / "cache").generic_string());
        (void)g.begin_boot();
    }
    auto cfg = make_test_runtime_config(safe_sub, {.writable_vtable_hooks = false});
    RuntimeHost host;
    const auto summary = host.start(std::move(cfg));
    ARK_CHECK(host.is_started() && summary.safe_mode);
    ARK_CHECK(summary.modules_skipped_safe_mode > 0u);
    const auto* timing_st = summary.capability_graph.find_module("timing");
    ARK_CHECK(timing_st && timing_st->state == ModuleActivationState::DegradedSafeMode);
    ARK_CHECK(!host.registry_service()->has_host_capability("gameplay_timeline"));
    ARK_CHECK(summary.capability_graph.is_capability_degraded("gameplay_timeline"));
    ARK_CHECK(host.registry_service()->has_host_capability("platform_bridge"));
    host.shutdown();
}

void test_binding_coverage_baseline_elf_verification() {
    using namespace ark::core;
    using namespace ark::runtime;
    namespace fs = std::filesystem;

    const std::string baseline_so = find_baseline_so_path();
    if (baseline_so.empty()) {
        ARK_SKIP("clean baseline libcocos2dcpp.so not present");
    }
    const BindingProfile* base_prof = BindingProfileLoader::baseline_profile();
    ARK_CHECK(base_prof != nullptr);
    files::ScopedTempDir tmp("ark_m9_6_elf");
    std::error_code ec;

    auto count_kernel_unique_binding_keys = []() -> size_t {
        std::unordered_set<std::string_view> uniq;
        for (const ModuleManifest* mf : manifests::kAllManifests) {
            if (!mf || mf->kind != ModuleKind::Kernel) continue;
            for (const std::string_view k : mf->required_binding_keys) uniq.insert(k);
            for (const auto& cb : mf->capability_binding_keys) {
                for (const std::string_view k : cb.required_binding_keys) uniq.insert(k);
            }
        }
        return uniq.size();
    };
    const size_t expected_unique_keys = count_kernel_unique_binding_keys();
    ARK_CHECK(expected_unique_keys >= 188u);

    // 1. Full coverage on real baseline ELF
    {
        const fs::path sub = tmp / "real_full";
        fs::create_directories(sub, ec);
        auto elf = std::make_unique<OfflineElf64Image>();
        ARK_CHECK(elf->load(baseline_so));

        bool spy_called = false;
        auto cfg = make_coverage_host_cfg(sub, std::move(elf));
        cfg.register_extensions = [&](ModuleRegistry& reg, std::string& err) {
            return reg.register_module(std::make_unique<SpyBindingModule>(&spy_called), &err);
        };

        RuntimeHost host;
        const auto summary = host.start(std::move(cfg));
        ARK_CHECK(host.is_started() && summary.capability_graph.binding_enforcement_active);
        ARK_CHECK(summary.modules_degraded_bindings == 0u);
        ARK_CHECK(summary.capability_graph.total_required_bindings == expected_unique_keys);
        ARK_CHECK(summary.capability_graph.satisfied_required_bindings == expected_unique_keys);
        ARK_CHECK(std::fabs(summary.binding_coverage_ratio() - 1.0) < 1e-9);
        ARK_CHECK(spy_called && summary.has_capability("m96_spy_cap"));
        host.shutdown();
    }

    // 2. Partial/drifted external overlay on real baseline ELF
    {
        const fs::path sub = tmp / "real_degraded";
        const fs::path prof_dir = sub / "profiles";
        fs::create_directories(prof_dir, ec);

        BindingProfile drifted = *base_prof;
        drifted.profile_id = "android-arm64-74c3213a-drifted";
        drifted.symbols["GameModel::seek"].disabled = true;
        drifted.symbols["ChartCompile::aff_parse"].disabled = true;
        drifted.symbols["SongDatabase::getSongById"].expected_bytes[0] ^= 0xFFu;
        files::write_text_file(prof_dir / "drifted.profile.json", drifted.to_json());

        auto elf = std::make_unique<OfflineElf64Image>();
        ARK_CHECK(elf->load(baseline_so));

        bool spy_called = false;
        auto cfg = make_coverage_host_cfg(sub, std::move(elf), false, prof_dir);
        cfg.register_extensions = [&](ModuleRegistry& reg, std::string& err) {
            return reg.register_module(std::make_unique<SpyBindingModule>(&spy_called), &err);
        };

        RuntimeHost host;
        const auto summary = host.start(std::move(cfg));
        ARK_CHECK(host.is_started() && summary.capability_graph.binding_enforcement_active);
        ARK_CHECK(summary.capability_graph.total_required_bindings == expected_unique_keys);
        ARK_CHECK(summary.capability_graph.satisfied_required_bindings == expected_unique_keys - 3u);
        ARK_CHECK(summary.modules_degraded_bindings == 4u && !spy_called);

        for (const char* mod_id : {"timing", "chart_pipeline", "song_select", "m96_spy"}) {
            const auto* st = summary.capability_graph.find_module(mod_id);
            ARK_CHECK(st && st->state == ModuleActivationState::DegradedMissingBindings);
            ARK_CHECK(!host.registry_service()->is_host_module_active(mod_id));
        }
        const auto* ss_st = summary.capability_graph.find_module("song_select");
        ARK_CHECK(ss_st && ss_st->missing_bindings.size() == 1u &&
                  ss_st->missing_bindings[0] == "symbol:SongDatabase::getSongById");

        ARK_CHECK(!host.registry_service()->has_host_capability("gameplay_timeline"));
        ARK_CHECK(!host.registry_service()->has_host_capability("chart_pipeline"));
        ARK_CHECK(!host.registry_service()->has_host_capability("song_select"));
        ARK_CHECK(!host.registry_service()->has_host_capability("world_play"));
        ARK_CHECK(host.registry_service()->has_host_capability("ui_tree"));
        host.shutdown();
    }

    // 3. Real baseline ELF + all 6 Manifest v3 first-party extensions & pre-dlopen degradation
    {
        const fs::path sub_ok = tmp / "real_ext_v3_full";
        fs::create_directories(sub_ok, ec);
        auto elf_ok = std::make_unique<OfflineElf64Image>();
        ARK_CHECK(elf_ok->load(baseline_so));

        RuntimeHost host_ok;
        const auto sum_ok = host_ok.start(make_coverage_host_cfg(sub_ok, std::move(elf_ok), true));
        ARK_CHECK(host_ok.is_started());
        for (const char* eid : {"ark.live_art", "ark.world", "ark.partners", "ark.story", "ark.modes", "ark.replay"}) {
            ARK_CHECK(sum_ok.is_module_active(eid));
        }
        ARK_CHECK(sum_ok.has_capability("story_graph_injection") && sum_ok.has_capability("partners"));
        host_ok.shutdown();

        const fs::path sub_deg = tmp / "real_ext_v3_deg";
        const fs::path prof_dir = sub_deg / "profiles";
        fs::create_directories(prof_dir, ec);
        BindingProfile drifted = *base_prof;
        drifted.profile_id = "android-arm64-74c3213a-story-deg";
        drifted.symbols["StoryProgress::act_selection_gate"].disabled = true;
        files::write_text_file(prof_dir / "story_deg.profile.json", drifted.to_json());

        auto elf_deg = std::make_unique<OfflineElf64Image>();
        ARK_CHECK(elf_deg->load(baseline_so));
        bool story_opened = false;
        auto real_opener = make_test_first_party_dso_opener();
        auto cfg_deg = make_coverage_host_cfg(sub_deg, std::move(elf_deg), true, prof_dir);
        cfg_deg.open_first_party_extension = [&](const core::ModManifest& mf,
                                                 LoadedFirstPartyExtension& out,
                                                 std::string& err) {
            if (mf.id == "ark.story") story_opened = true;
            return real_opener(mf, out, err);
        };

        RuntimeHost host_deg;
        const auto sum_deg = host_deg.start(std::move(cfg_deg));
        ARK_CHECK(host_deg.is_started() && !story_opened);
        const auto* st = sum_deg.capability_graph.find_module("ark.story");
        ARK_CHECK(st && st->state == ModuleActivationState::DegradedMissingBindings);
        ARK_CHECK(st && st->missing_bindings.size() == 1u &&
                  st->missing_bindings[0] == "code_patch:StoryProgress.hide_locked_entries");
        ARK_CHECK(!sum_deg.has_capability("story_graph_injection"));
        ARK_CHECK(sum_deg.capability_graph.is_capability_degraded("story_graph_injection"));
        ARK_CHECK(sum_deg.is_module_active("ark.live_art") && sum_deg.is_module_active("ark.partners"));
        host_deg.shutdown();
    }
}

void test_profile_code_patch_descriptors() {
    using namespace ark::core;
    using namespace ark::runtime;
    namespace fs = std::filesystem;

    // 1. BindingProfile JSON round-trip & negative validation for code_patches (M10.4)
    {
        BindingProfile p;
        p.profile_id = "test-code-patch";
        p.platform = "android-arm64";
        p.arch = "arm64-v8a";
        p.build_id = "0123456789abcdef0123456789abcdef";

        BindingSymbolEntry s1;
        s1.rva = 0x100;
        s1.expected_bytes = {
            0x88, 0x00, 0x00, 0x34, 0xe0, 0x03, 0x15, 0xaa,
            0x84, 0x8e, 0x40, 0x94, 0x00, 0xff, 0x07, 0x36,
        };
        p.symbols["TestGate::site_a"] = s1;

        BindingCodePatchEntry cp;
        cp.safe_mode_required = true;
        cp.sites.push_back(BindingCodePatchSite{"TestGate::site_a", 0u, 0x34000088u, 0xd503201fu});
        p.code_patches["TestGate.patch"] = cp;

        const std::string json = p.to_json();
        std::string err;
        const auto parsed = BindingProfile::parse_json(json, &err);
        ARK_CHECK(parsed.has_value());
        if (!parsed) return;
        const auto* found = parsed->find_code_patch("TestGate.patch");
        ARK_CHECK(found != nullptr && !found->disabled && found->safe_mode_required && found->sites.size() == 1u);
        ARK_CHECK(found->sites[0].symbol == "TestGate::site_a");
        ARK_CHECK(found->sites[0].word_offset == 0u);
        ARK_CHECK(found->sites[0].expected_word == 0x34000088u);
        ARK_CHECK(found->sites[0].replacement_word == 0xd503201fu);

        // Negative: unaligned word_offset must be rejected
        const std::string bad_align = R"JSON({
            "schema_version": 2,
            "platform": "android-arm64",
            "arch": "arm64-v8a",
            "build_id": "0123456789abcdef0123456789abcdef",
            "symbols": {},
            "code_patches": {
                "bad": { "sites": [{ "symbol": "s", "word_offset": 2, "expected_word": "0x34000088", "replacement_word": "0xd503201f" }] }
            }
        })JSON";
        ARK_CHECK(!BindingProfile::parse_json(bad_align, &err).has_value());

        // Negative: enabled code_patch with empty sites must be rejected
        const std::string bad_empty = R"JSON({
            "schema_version": 2,
            "platform": "android-arm64",
            "arch": "arm64-v8a",
            "build_id": "0123456789abcdef0123456789abcdef",
            "symbols": {},
            "code_patches": { "empty": { "sites": [] } }
        })JSON";
        ARK_CHECK(!BindingProfile::parse_json(bad_empty, &err).has_value());
    }

    // 2. Live memory key-addressed patching via ArkLoader + ark:runtime_services v1.2
    {
        struct LiveCodePatchImage final : public IBinaryImage {
            std::vector<uint8_t> text;

            LiveCodePatchImage() : text(0x200, 0x00) {
                const uint8_t s1[16] = {
                    0x88, 0x00, 0x00, 0x34, 0xe0, 0x03, 0x15, 0xaa,
                    0x84, 0x8e, 0x40, 0x94, 0x00, 0xff, 0x07, 0x36,
                };
                const uint8_t s2[16] = {
                    0x88, 0x00, 0x00, 0x34, 0xe0, 0x03, 0x18, 0xaa,
                    0x8f, 0xdc, 0x15, 0x94, 0x00, 0xff, 0x07, 0x36,
                };
                std::memcpy(text.data() + 0x40, s1, 16);
                std::memcpy(text.data() + 0x80, s2, 16);

                auto prof = std::make_shared<BindingProfile>();
                prof->profile_id = "live-code-patch";
                prof->platform = "android-arm64";
                prof->arch = "arm64-v8a";
                prof->build_id = "0123456789abcdef0123456789abcdef";

                BindingSymbolEntry e1;
                e1.rva = 0x40;
                std::memcpy(e1.expected_bytes.data(), s1, 16);
                BindingSymbolEntry e2;
                e2.rva = 0x80;
                std::memcpy(e2.expected_bytes.data(), s2, 16);
                prof->symbols["TestGate::g1"] = e1;
                prof->symbols["TestGate::g2"] = e2;

                BindingCodePatchEntry patch;
                patch.sites = {
                    BindingCodePatchSite{"TestGate::g1", 0u, 0x34000088u, 0xd503201fu},
                    BindingCodePatchSite{"TestGate::g2", 0u, 0x34000088u, 0xd503201fu},
                };
                prof->code_patches["TestGate.hide"] = patch;

                BindingCodePatchEntry mismatched;
                mismatched.sites = {
                    BindingCodePatchSite{"TestGate::g1", 0u, 0x11223344u, 0xd503201fu},
                };
                prof->code_patches["TestGate.bad_expected"] = mismatched;
                set_binding_profile(std::move(prof));
            }

            uintptr_t base_address() const override { return reinterpret_cast<uintptr_t>(text.data()); }
            bool supports_native_game_abi() const noexcept override { return true; }
            std::string image_name() const override { return "live_code_patch.so"; }
            std::string build_id() const override { return "0123456789abcdef0123456789abcdef"; }
            std::optional<SectionView> text_section() const override {
                return SectionView{".text", base_address(), text.data(), text.size()};
            }
            std::optional<SectionView> rodata_section() const override { return std::nullopt; }
            std::optional<SectionView> relro_section() const override { return std::nullopt; }
            void* find_exported_symbol(std::string_view) const override { return nullptr; }
            std::optional<uintptr_t> read_relro_pointer(uintptr_t) const override { return std::nullopt; }
        };

        struct LiveCodePatchBackend final : public IHookBackend {
            int apply_calls = 0;
            bool supports_strategy(HookStrategy s) const noexcept override {
                return s == HookStrategy::InlineCode;
            }
            core::HookHandle hook_vtable_slot(void**, void*) override { return {}; }
            bool unhook(const core::HookHandle&) override { return true; }
            bool replace_code_words(std::span<const CodeWordChange> changes) override {
                for (const auto& c : changes) {
                    uint32_t cur = 0;
                    std::memcpy(&cur, reinterpret_cast<const void*>(c.address), sizeof(cur));
                    if (cur != c.expected) return false;
                }
                for (const auto& c : changes) {
                    std::memcpy(reinterpret_cast<void*>(c.address), &c.replacement, sizeof(c.replacement));
                }
                ++apply_calls;
                return true;
            }
        };

        const fs::path tmp = fs::temp_directory_path() / "ark_test_code_patch_m104";
        std::error_code ec;
        fs::remove_all(tmp, ec);
        const fs::path prof_dir = tmp / "profiles";
        fs::create_directories(prof_dir, ec);

        auto img = std::make_unique<LiveCodePatchImage>();
        auto* raw_img = img.get();
        {
            std::ofstream ofs(prof_dir / "live_code_patch.profile.json");
            ofs << raw_img->binding_profile()->to_json();
        }
        auto backend = std::make_unique<LiveCodePatchBackend>();
        auto* raw_backend = backend.get();

        RuntimeHostConfig cfg;
        cfg.platform = "android-arm64";
        cfg.arch = "arm64-v8a";
        cfg.base_files_dir = tmp.generic_string();
        cfg.profiles_dir = prof_dir.generic_string();
        cfg.image = std::move(img);
        cfg.hook_backend = std::move(backend);
        cfg.logger = std::make_unique<ConsoleLogger>();
        cfg.storage = std::make_unique<TempDirectoryStorage>(tmp);
        cfg.auto_provision_builtin_manager = false;
        cfg.probe_inline_hooks = [](IHookBackend&, ILogger*) { return true; };

        RuntimeHost host;
        ARK_CHECK(host.start(std::move(cfg)).error.empty());
        auto* loader = host.loader();
        ARK_CHECK(loader != nullptr);

        ArkModApiExport rs_exp{};
        ARK_CHECK(loader->host_api().import_mod_api(ARK_RUNTIME_SERVICES_API_MOD_ID, ARK_RUNTIME_SERVICES_API_NAME,
                                                    ARK_RUNTIME_SERVICES_API_VERSION, &rs_exp));
        const auto* rs = static_cast<const ArkRuntimeServicesAPI*>(rs_exp.api_table);
        ARK_CHECK(rs != nullptr && ARK_API_HAS_FIELD(rs, ArkRuntimeServicesAPI, binding_restore_code_patch));

        const ArkModContext* unpriv_ctx = loader->issue_test_mod_context("mod.unpriv", ARK_CAP_STORY_SCRIPT, false);
        const ArkModContext* mod_a = loader->issue_test_mod_context("mod.patcher_a", ARK_CAP_NATIVE_HOOK, false);
        const ArkModContext* mod_b = loader->issue_test_mod_context("mod.patcher_b", ARK_CAP_NATIVE_HOOK, false);
        ARK_CHECK(unpriv_ctx && mod_a && mod_b);

        // Security: reject null ctx & missing ARK_CAP_NATIVE_HOOK
        ARK_CHECK(!rs->binding_has_code_patch(nullptr, "TestGate.hide"));
        ARK_CHECK(!rs->binding_has_code_patch(unpriv_ctx, "TestGate.hide"));
        ARK_CHECK(!rs->binding_apply_code_patch(unpriv_ctx, "TestGate.hide"));

        // Safety: reject mismatched expected_word
        ARK_CHECK(!rs->binding_has_code_patch(mod_a, "TestGate.bad_expected"));
        ARK_CHECK(!rs->binding_apply_code_patch(mod_a, "TestGate.bad_expected"));

        // Safety: reject when inline hooking disabled (Houdini fail-closed)
        loader->set_inline_hooking_enabled(false);
        ARK_CHECK(!rs->binding_has_code_patch(mod_a, "TestGate.hide"));
        ARK_CHECK(!rs->binding_apply_code_patch(mod_a, "TestGate.hide"));
        loader->set_inline_hooking_enabled(true);

        auto read_word = [&](size_t off) -> uint32_t {
            uint32_t w = 0;
            std::memcpy(&w, raw_img->text.data() + off, sizeof(w));
            return w;
        };

        // Apply via mod_a + refcount via mod_b -> writes only once, patches both sites
        ARK_CHECK(rs->binding_has_code_patch(mod_a, "TestGate.hide"));
        ARK_CHECK(rs->binding_apply_code_patch(mod_a, "TestGate.hide"));
        ARK_CHECK(raw_backend->apply_calls == 1);
        ARK_CHECK(read_word(0x40) == 0xd503201fu && read_word(0x80) == 0xd503201fu);

        // Still reports available while applied; second owner increments refcount without double-write
        ARK_CHECK(rs->binding_has_code_patch(mod_b, "TestGate.hide"));
        ARK_CHECK(rs->binding_apply_code_patch(mod_b, "TestGate.hide"));
        ARK_CHECK(raw_backend->apply_calls == 1);

        // Restoring mod_a keeps patch active while mod_b still owns it
        ARK_CHECK(rs->binding_restore_code_patch(mod_a, "TestGate.hide"));
        ARK_CHECK(read_word(0x40) == 0xd503201fu && read_word(0x80) == 0xd503201fu);

        // Revoking mod_b auto-restores stock instruction words cleanly
        loader->revoke_mod_context(mod_b);
        ARK_CHECK(raw_backend->apply_calls == 2);
        ARK_CHECK(read_word(0x40) == 0x34000088u && read_word(0x80) == 0x34000088u);

        loader->revoke_mod_context(mod_a);
        loader->revoke_mod_context(unpriv_ctx);
        host.shutdown();
        fs::remove_all(tmp, ec);
    }
}

void test_multi_version_gate_patches_and_upload_rvas() {
    using namespace ark::core;
    using namespace ark::bindings;
    using namespace ark::runtime;

    // 1. OnlineSyncIsolator::is_result_upload_check_rva honors profile-shifted return RVAs
    {
        const auto res_base = BindingProfileLoader::load_for_target(
            "android-arm64", "arm64-v8a", kAndroidArm64BaselineBuildId);
        const auto res_731c = BindingProfileLoader::load_for_target(
            "android-arm64", "arm64-v8a", "bddf738970cd6fb180628876195edd550cf1f763");
        ARK_CHECK(res_base.profile && res_731c.profile);
        const auto rb_base = ResolvedBindings::from_profile(res_base.profile.get());
        const auto rb_731c = ResolvedBindings::from_profile(res_731c.profile.get());
        ARK_CHECK(rb_base && rb_731c);

        const uintptr_t rva_base = rb_base->online_isolation.result_upload_check_return_rvas[0];
        const uintptr_t rva_731c = rb_731c->online_isolation.result_upload_check_return_rvas[0];
        ARK_CHECK(rva_base != rva_731c);
        ARK_CHECK(OnlineSyncIsolator::is_result_upload_check_rva(rva_base, *rb_base));
        ARK_CHECK(!OnlineSyncIsolator::is_result_upload_check_rva(rva_731c, *rb_base));
        ARK_CHECK(OnlineSyncIsolator::is_result_upload_check_rva(rva_731c, *rb_731c));
        ARK_CHECK(!OnlineSyncIsolator::is_result_upload_check_rva(rva_base, *rb_731c));

        ShiftedProfileImage img_731c("bddf738970cd6fb180628876195edd550cf1f763");
        img_731c.set_binding_profile(res_731c.profile);
        WritableVTableHookBackend iso_backend;
        NativeHookRegistry iso_reg(&img_731c, &iso_backend);
        OnlineSyncIsolator iso;
        (void)iso.install_chained_hooks(img_731c, iso_reg);
        iso.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
        ARK_CHECK(iso.should_block_online_submit("any_song", rva_731c));
        ARK_CHECK(!iso.should_block_online_submit("any_song", rva_base));
    }

    // 2. All embedded profiles declare all 3 ChartCompile.*_gate code_patches + 5 NativeMenu/Text UI symbols
    {
        const char* kGateKeys[] = {
            "ChartCompile.authored_arctap_gate",
            "ChartCompile.scenecontrol_gate",
            "ChartCompile.camera_control_gate",
        };
        const char* kUiSyms[] = {
            "cocos2d::ui::Button::setTitleText",
            "cocos2d::ui::Button::setTitleFontName",
            "cocos2d::ui::Button::setTitleFontSize",
            "cocos2d::ui::Widget::updateSizeAndPosition",
            "ui::Text::setFontName",
        };
        for (const auto& prof : BindingProfileLoader::load_embedded_profiles()) {
            const bool is_ios_vtable_only =
                (prof.platform == "ios-arm64" && prof.profile_id == "ios-arm64-c2e0da47");
            for (const char* key : kGateKeys) {
                const auto* cp = prof.find_code_patch(key);
                if (is_ios_vtable_only) {
                    // Legacy VTable-only iOS profile keeps code patches explicitly disabled.
                    ARK_CHECK(cp != nullptr && cp->disabled && cp->sites.empty());
                } else {
                    ARK_CHECK(cp != nullptr && !cp->disabled && cp->sites.size() == 1u);
                    if (cp && !cp->sites.empty()) {
                        const uint32_t rw = cp->sites[0].replacement_word;
                        const bool is_nop_or_b = (rw == 0xd503201fu) || ((rw & 0xfc000000u) == 0x14000000u);
                        ARK_CHECK(is_nop_or_b);
                    }
                }
            }
            for (const char* sym : kUiSyms) {
                const auto* s = prof.find_symbol(sym);
                ARK_CHECK(s != nullptr && !s->disabled && s->rva != 0u);
            }
            // Verify GameModelDelegate::onNoteJudged thunk prologue is sub x0, x0, #imm (0xd1......)
            const auto* thunk = prof.find_symbol("GameModelDelegate::onNoteJudged thunk");
            ARK_CHECK(thunk != nullptr && thunk->rva != 0u);
            if (thunk) {
                uint32_t w0 = 0;
                std::memcpy(&w0, thunk->expected_bytes.data(), sizeof(w0));
                ARK_CHECK((w0 & 0xff0003ffu) == 0xd1000000u);
            }
        }
    }

    // 3. ChartCompilationService resolves non-baseline ChartCompile.*_gate words solely from active BindingProfile
    {
        struct SyntheticGateImage final : public IBinaryImage {
            std::vector<uint8_t> text;

            explicit SyntheticGateImage(bool missing_camera_patch = false) : text(0x300, 0x00) {
                const auto put_word = [&](size_t off, uint32_t w) {
                    std::memcpy(text.data() + off, &w, sizeof(w));
                    const uint32_t tail[3] = {0xd503201fu, 0xd503201fu, 0xd65f03c0u};
                    std::memcpy(text.data() + off + 4, tail, sizeof(tail));
                };
                put_word(0x40, 0x34001429u);
                put_word(0x80, 0x34002568u);
                const auto* base = BindingProfileLoader::baseline_profile();
                const auto baseline_camera_word = base->find_code_patch("ChartCompile.camera_control_gate")->sites.front().expected_word;
                put_word(0xc0, missing_camera_patch ? baseline_camera_word : 0x34ffc133u);

                auto prof = std::make_shared<BindingProfile>();
                prof->profile_id = "synthetic-gate-test";
                prof->platform = "android-arm64";
                prof->arch = "arm64-v8a";
                prof->build_id = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";

                auto add_sym = [&](std::string_view name, size_t off) {
                    BindingSymbolEntry e{};
                    e.rva = off;
                    std::memcpy(e.expected_bytes.data(), text.data() + off, 16);
                    prof->symbols[std::string(name)] = e;
                };
                add_sym(ChartCompilationSignatures::kAuthoredArcTapGate.name, 0x40);
                add_sym(ChartCompilationSignatures::kSceneControlGate.name, 0x80);
                add_sym(ChartCompilationSignatures::kCameraControlGate.name, 0xc0);

                prof->code_patches["ChartCompile.authored_arctap_gate"] = BindingCodePatchEntry{
                    false,
                    {BindingCodePatchSite{
                        std::string(ChartCompilationSignatures::kAuthoredArcTapGate.name), 0u, 0x34001429u, 0xd503201fu}}};
                prof->code_patches["ChartCompile.scenecontrol_gate"] = BindingCodePatchEntry{
                    false,
                    {BindingCodePatchSite{
                        std::string(ChartCompilationSignatures::kSceneControlGate.name), 0u, 0x34002568u, 0xd503201fu}}};
                prof->code_patches["ChartCompile.camera_control_gate"] = BindingCodePatchEntry{
                    false,
                    {BindingCodePatchSite{
                        std::string(ChartCompilationSignatures::kCameraControlGate.name), 0u, 0x34ffc133u, 0xd503201fu}}};
                if (missing_camera_patch) prof->code_patches.erase("ChartCompile.camera_control_gate");
                set_binding_profile(std::move(prof));
            }

            uintptr_t base_address() const override { return reinterpret_cast<uintptr_t>(text.data()); }
            bool supports_native_game_abi() const noexcept override { return true; }
            std::string image_name() const override { return "synthetic_gate.so"; }
            std::string build_id() const override { return "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"; }
            std::optional<SectionView> text_section() const override {
                return SectionView{".text", base_address(), text.data(), text.size()};
            }
            std::optional<SectionView> rodata_section() const override { return std::nullopt; }
            std::optional<SectionView> relro_section() const override { return std::nullopt; }
            void* find_exported_symbol(std::string_view) const override { return nullptr; }
            std::optional<uintptr_t> read_relro_pointer(uintptr_t) const override { return std::nullopt; }
        };

        SyntheticGateImage img;
        WritableVTableHookBackend backend;
        NativeHookRegistry reg(&img, &backend);
        ChartCompilationService svc;
        (void)svc.install(img, reg, nullptr);
        ARK_CHECK(svc.status().camera_control_gate_available && svc.status().scene_control_gate_available);
        ARK_CHECK(!svc.status().aff_parse_hooked && !svc.status().arc_material_hooked);

        svc.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
        ExtendedChartRulesConfig rules{};
        rules.all_scenecontrol = true;
        rules.all_camera = true;
        ARK_CHECK(svc.set_extended_chart_rules("test.mod", rules));

        const auto sc_patch = svc.scene_control_gate_patch();
        const auto cam_patch = svc.camera_control_gate_patch();
        ARK_CHECK(sc_patch.has_value());
        ARK_CHECK(cam_patch.has_value());
        if (sc_patch) {
            ARK_CHECK(sc_patch->address == img.base_address() + 0x80u);
            ARK_CHECK(sc_patch->expected == 0x34002568u);
            ARK_CHECK(sc_patch->replacement == 0xd503201fu);
        }
        if (cam_patch) {
            ARK_CHECK(cam_patch->address == img.base_address() + 0xc0u);
            ARK_CHECK(cam_patch->expected == 0x34ffc133u);
            ARK_CHECK(cam_patch->replacement == 0xd503201fu);
        }
        svc.uninstall();

        ARK_CHECK(!svc.status().camera_control_gate_available && !svc.status().scene_control_gate_available);
        SyntheticGateImage incomplete(true);
        class InlineCapableBackend final : public IHookBackend {
        public:
            bool supports_strategy(HookStrategy strategy) const noexcept override {
                return strategy == HookStrategy::InlineCode;
            }
            core::HookHandle hook_vtable_slot(void**, void*) override { return {}; }
            bool unhook(const core::HookHandle&) override { return false; }
        } inline_backend;
        NativeHookRegistry incomplete_reg(&incomplete, &inline_backend);
        CodePatchService patches(&incomplete, &incomplete_reg);
        ARK_CHECK(patches.has_patch("ChartCompile.scenecontrol_gate"));
        ARK_CHECK(!patches.has_patch("ChartCompile.camera_control_gate"));
        ARK_CHECK(!patches.apply_patch("test.mod", "ChartCompile.camera_control_gate"));
        (void)svc.install(incomplete, incomplete_reg, nullptr);
        ARK_CHECK(!svc.status().camera_control_gate_available && svc.status().scene_control_gate_available);
        ARK_CHECK(!svc.set_extended_chart_rules("test.mod", rules));
        ARK_CHECK(!svc.camera_control_gate_patch());
        svc.uninstall();
    }
}

void test_vcall_preferred_native_views_over_raw_offsets() {
    using namespace ark::bindings;
    const auto& b = ResolvedBindings::baseline();

    // 1. CocosNodeView & CocosWidgetView prefer populated virtual getters over stale raw-offset bytes
    alignas(16) uint8_t node_buf[0x240]{};
    static int g_parent_sentinel = 7;
    static int g_children_sentinel = 11;
    static bindings::RawColor3B g_color{12, 34, 56};
    static bindings::GameStdString g_name{};
    g_name.s.size_shifted = static_cast<uint8_t>(4u << 1);
    std::memcpy(g_name.s.chars, "hero", 5);

    auto vt_get_parent = +[](void*) -> void* { return &g_parent_sentinel; };
    auto vt_get_children = +[](void*) -> void* { return &g_children_sentinel; };
    auto vt_get_tag = +[](void*) -> int { return 777; };
    auto vt_get_name = +[](void*) -> const bindings::GameStdString* { return &g_name; };
    auto vt_get_px = +[](void*) -> float { return 123.5f; };
    auto vt_get_py = +[](void*) -> float { return -45.25f; };
    auto vt_get_sx = +[](void*) -> float { return 2.5f; };
    auto vt_get_sy = +[](void*) -> float { return 3.5f; };
    auto vt_get_sz = +[](void*) -> float { return 4.5f; };
    auto vt_get_skx = +[](void*) -> float { return 0.25f; };
    auto vt_get_sky = +[](void*) -> float { return 0.75f; };
    auto vt_get_rot = +[](void*) -> float { return 90.0f; };
    auto vt_is_vis = +[](void*) -> bool { return true; };
    auto vt_get_op = +[](void*) -> uint8_t { return 180u; };
    auto vt_get_col = +[](void*) -> const bindings::RawColor3B* { return &g_color; };
    auto vt_is_touch = +[](void*) -> bool { return true; };

    std::array<void*, 185> node_vt{};
    node_vt[b.cocos_node.get_parent_slot] = reinterpret_cast<void*>(vt_get_parent);
    node_vt[b.cocos_node.get_children_slot] = reinterpret_cast<void*>(vt_get_children);
    node_vt[b.cocos_node.get_tag_slot] = reinterpret_cast<void*>(vt_get_tag);
    node_vt[b.cocos_node.get_name_slot] = reinterpret_cast<void*>(vt_get_name);
    node_vt[b.cocos_node.get_position_x_slot] = reinterpret_cast<void*>(vt_get_px);
    node_vt[b.cocos_node.get_position_y_slot] = reinterpret_cast<void*>(vt_get_py);
    node_vt[b.cocos_node.get_scale_x_slot] = reinterpret_cast<void*>(vt_get_sx);
    node_vt[b.cocos_node.get_scale_y_slot] = reinterpret_cast<void*>(vt_get_sy);
    node_vt[b.cocos_node.get_scale_z_slot] = reinterpret_cast<void*>(vt_get_sz);
    node_vt[b.cocos_node.get_skew_x_slot] = reinterpret_cast<void*>(vt_get_skx);
    node_vt[b.cocos_node.get_skew_y_slot] = reinterpret_cast<void*>(vt_get_sky);
    node_vt[b.cocos_node.get_rotation_slot] = reinterpret_cast<void*>(vt_get_rot);
    node_vt[b.cocos_node.is_visible_slot] = reinterpret_cast<void*>(vt_is_vis);
    node_vt[b.cocos_node.get_opacity_slot] = reinterpret_cast<void*>(vt_get_op);
    node_vt[b.cocos_node.get_color_slot] = reinterpret_cast<void*>(vt_get_col);
    node_vt[b.cocos_widget.is_touch_enabled_slot] = reinterpret_cast<void*>(vt_is_touch);

    // Leave all raw struct offset fields zeroed (stale) while vtable getters return live values
    void* vt_ptr = node_vt.data();
    std::memcpy(node_buf, &vt_ptr, sizeof(vt_ptr));
    const bindings::CocosWidgetView wv(node_buf, b);
    ARK_CHECK(wv.parent() == &g_parent_sentinel);
    ARK_CHECK(wv.children_vector() == &g_children_sentinel);
    ARK_CHECK(wv.tag() == 777);
    ARK_CHECK(wv.name_view().value_or("") == "hero");
    ARK_CHECK(std::abs(wv.position().x - 123.5f) < 1e-4f);
    ARK_CHECK(std::abs(wv.position().y - (-45.25f)) < 1e-4f);
    ARK_CHECK(std::abs(wv.scale_x() - 2.5f) < 1e-4f);
    ARK_CHECK(std::abs(wv.scale_y() - 3.5f) < 1e-4f);
    ARK_CHECK(std::abs(wv.scale_z() - 4.5f) < 1e-4f);
    ARK_CHECK(std::abs(wv.skew_x() - 0.25f) < 1e-4f);
    ARK_CHECK(std::abs(wv.skew_y() - 0.75f) < 1e-4f);
    ARK_CHECK(std::abs(wv.rotation() - 90.0f) < 1e-4f);
    ARK_CHECK(wv.visible());
    ARK_CHECK(wv.opacity() == 180u);
    ARK_CHECK(wv.color().r == 12 && wv.color().g == 34 && wv.color().b == 56);
    ARK_CHECK(wv.touch_enabled());

    // Clear vtable pointer: falls back cleanly to raw profile offsets
    std::memset(node_buf, 0, sizeof(vt_ptr));
    const int32_t raw_tag = 42;
    std::memcpy(node_buf + b.cocos_node.tag_offset, &raw_tag, sizeof(raw_tag));
    ARK_CHECK(wv.tag() == 42);
    ARK_CHECK(!wv.visible());

    // 2. GameSceneView::is_finished() & RenderNoteView::logic_note() prefer vcalls over raw offsets
    alignas(16) uint8_t gs_buf[0x500]{};
    std::array<void*, GameplaySeams::kGameSceneExpectedSlots> gs_vt{};
    auto vt_is_fin = +[](void*) -> bool { return true; };
    gs_vt[b.gameplay.game_scene_is_finished_slot] = reinterpret_cast<void*>(vt_is_fin);
    void* gs_vt_ptr = gs_vt.data();
    std::memcpy(gs_buf, &gs_vt_ptr, sizeof(gs_vt_ptr));
    const bindings::GameSceneView gsv(gs_buf, b);
    ARK_CHECK(gsv.is_finished());
    gs_vt[b.gameplay.game_scene_is_finished_slot] = nullptr;
    ARK_CHECK(!gsv.is_finished());
    gs_buf[b.gameplay.game_scene_is_finished_offset] = 1;
    ARK_CHECK(gsv.is_finished());

    alignas(16) uint8_t rn_buf[0x300]{};
    static int g_logic_sentinel = 99;
    std::array<void*, 170> rn_vt{};
    auto vt_get_ln = +[](void*) -> void* { return &g_logic_sentinel; };
    rn_vt[b.gameplay.render_note_get_logic_note_slot] = reinterpret_cast<void*>(vt_get_ln);
    void* rn_vt_ptr = rn_vt.data();
    std::memcpy(rn_buf, &rn_vt_ptr, sizeof(rn_vt_ptr));
    const bindings::RenderNoteView rnv(rn_buf, b);
    ARK_CHECK(rnv.logic_note() == &g_logic_sentinel);
    rn_vt[b.gameplay.render_note_get_logic_note_slot] = nullptr;
    ARK_CHECK(rnv.logic_note() == nullptr);
}

void test_gameplay_capability_granular_degradation() {
    using namespace ark::core;
    using namespace ark::runtime;
    namespace fs = std::filesystem;

    // Minimal writable in-memory image hosting verified .text symbol prologues + Itanium RTTI
    // vtables so gameplay & scene_lifecycle capability degradation is tested deterministically
    // across all embedded profiles without requiring a proprietary libcocos2dcpp.so on disk.
    class SyntheticGameplayImage final : public IBinaryImage {
    public:
        SyntheticGameplayImage(std::string build_id, BindingProfile& profile)
            : build_id_(std::move(build_id)) {
            constexpr size_t kSlotStride = 32u;
            const size_t text_bytes = std::max<size_t>(4096u, (profile.symbols.size() + 8u) * kSlotStride);
            text_.assign(text_bytes, 0x1Fu);
            rodata_.assign(4096u, 0u);
            relro_.assign(128u * 1024u, 0u);

            const uintptr_t text_base = reinterpret_cast<uintptr_t>(text_.data());
            const uintptr_t rodata_base = reinterpret_cast<uintptr_t>(rodata_.data());
            const uintptr_t relro_base = reinterpret_cast<uintptr_t>(relro_.data());

            // Populate every profile symbol into .text with matching expected_bytes.
            size_t next_text = 0x40u;
            for (auto& [name, sym] : profile.symbols) {
                (void)name;
                if (sym.rva == 0) continue;
                sym.rva = next_text;
                if (!sym.expected_bytes.empty()) {
                    const size_t n = std::min(sym.expected_bytes.size(), kSlotStride);
                    std::memcpy(text_.data() + next_text, sym.expected_bytes.data(), n);
                }
                next_text += kSlotStride;
            }
            const uintptr_t dummy_vfunc = text_base + 0x10u;

            // Emit Itanium RTTI + 180-slot vtables for scene_lifecycle & gameplay classes.
            static constexpr const char* kClasses[] = {
                "GameScene", "ChapterSelectScene", "CourseGameResultScene", "CourseSelectScene",
                "FinaleSongIntroLayer", "HiddenSongIntroLayer", "MainMenuScene", "MapScene",
                "MapSelectScene", "NormalGameResultScene", "PartnerSelectDialog", "PauseLayer",
                "SettingsLayerV2", "SongSelectScene", "StartScene", "StorySceneV2", "TopBar",
                "VNScene", "WorldGameResultScene", "BackgroundImage",
                "GameSceneVisualControlHandler", "LogicCameraControl", "LogicSceneControl",
                "ScoreState", "TrackBase", "UILayer",
            };
            constexpr size_t kPtr = sizeof(uintptr_t);
            constexpr size_t kVfuncSlots = 180u;
            size_t ro_cursor = 16u;
            size_t rel_cursor = 16u;
            for (const char* cname : kClasses) {
                const std::string zts = std::to_string(std::strlen(cname)) + cname;
                const uintptr_t zts_addr = rodata_base + ro_cursor;
                std::memcpy(rodata_.data() + ro_cursor, zts.c_str(), zts.size() + 1u);
                ro_cursor += zts.size() + 2u;

                // TypeInfo object: [vptr=0, name_ptr=zts_addr]
                const uintptr_t ti_addr = relro_base + rel_cursor;
                uintptr_t zero = 0;
                std::memcpy(relro_.data() + rel_cursor, &zero, kPtr);
                std::memcpy(relro_.data() + rel_cursor + kPtr, &zts_addr, kPtr);
                rel_cursor += 4u * kPtr;

                // Primary VTable: [offset_to_top=0, ti_addr, vfunc[0..kVfuncSlots-1]]
                std::memcpy(relro_.data() + rel_cursor, &zero, kPtr);
                std::memcpy(relro_.data() + rel_cursor + kPtr, &ti_addr, kPtr);
                for (size_t s = 0; s < kVfuncSlots; ++s) {
                    std::memcpy(relro_.data() + rel_cursor + (2u + s) * kPtr, &dummy_vfunc, kPtr);
                }
                rel_cursor += (3u + kVfuncSlots) * kPtr;
            }
        }

        std::string image_name() const override { return "libcocos2dcpp.so"; }
        std::string build_id() const override { return build_id_; }
        uintptr_t base_address() const override { return reinterpret_cast<uintptr_t>(text_.data()); }
        std::optional<SectionView> text_section() const override {
            return SectionView{".text", base_address(), text_.data(), text_.size()};
        }
        std::optional<SectionView> rodata_section() const override {
            return SectionView{".rodata", reinterpret_cast<uintptr_t>(rodata_.data()), rodata_.data(), rodata_.size()};
        }
        std::optional<SectionView> relro_section() const override {
            return SectionView{".data.rel.ro", reinterpret_cast<uintptr_t>(relro_.data()), relro_.data(), relro_.size()};
        }
        void* find_exported_symbol(std::string_view) const override { return nullptr; }
        std::optional<uintptr_t> read_relro_pointer(uintptr_t vaddr) const override {
            const uintptr_t base = reinterpret_cast<uintptr_t>(relro_.data());
            if (vaddr < base || vaddr + sizeof(uintptr_t) > base + relro_.size()) return std::nullopt;
            uintptr_t val = 0;
            std::memcpy(&val, relro_.data() + (vaddr - base), sizeof(val));
            return val;
        }

    private:
        std::string build_id_;
        std::vector<uint8_t> text_;
        std::vector<uint8_t> rodata_;
        std::vector<uint8_t> relro_;
    };

    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const fs::path tmp = fs::temp_directory_path() / ("ark-gameplay-cap-granular-" + std::to_string(stamp));
    std::error_code ec;
    fs::remove_all(tmp, ec);
    fs::create_directories(tmp, ec);

    auto run_scenario = [&](std::string_view tag,
                            const BindingProfile& source_profile,
                            const std::function<void(BindingProfile&)>& mutate_profile,
                            bool supports_draw_node,
                            const std::function<void(RuntimeHost&, const RuntimeHostSummary&)>& verify) {
        const fs::path sub = tmp / std::string(tag);
        const fs::path prof_dir = sub / "profiles";
        fs::create_directories(prof_dir, ec);

        BindingProfile prof = source_profile;
        prof.profile_id = std::string(source_profile.profile_id) + "-" + std::string(tag);
        prof.build_id = "cafe000011112222333344445555666677778888";
        if (mutate_profile) mutate_profile(prof);

        auto image = std::make_unique<SyntheticGameplayImage>(prof.build_id, prof);
        {
            std::ofstream ofs(prof_dir / "scenario.profile.json");
            ofs << prof.to_json();
        }

        RuntimeHostConfig cfg;
        cfg.platform = prof.platform;
        cfg.arch = prof.arch;
        cfg.base_files_dir = sub.generic_string();
        cfg.profiles_dir = prof_dir.generic_string();
        cfg.auto_provision_builtin_manager = false;
        cfg.enforce_binding_coverage = true;
        cfg.image = std::move(image);
        cfg.hook_backend = std::make_unique<WritableVTableHookBackend>();
        cfg.logger = std::make_unique<ConsoleLogger>();
        cfg.storage = std::make_unique<TempDirectoryStorage>(sub);
        cfg.create_node_ops = [supports_draw_node](const IBinaryImage&, ILogger*, const RttiResolver*) {
            auto ops = std::make_unique<MockNodeOps>();
            ops->draw_node_supported = supports_draw_node;
            return ops;
        };

        RuntimeHost host;
        const auto summary = host.start(std::move(cfg));
        ARK_CHECK(host.is_started());
        verify(host, summary);
        host.shutdown();
    };

    // 1. Verify all 5 embedded Build ID profiles (3 Android + 2 iOS) satisfy gameplay_camera,
    //    track_mesh_3d & track_lanes 100%; Android profiles additionally satisfy gameplay_preview.
    const auto& embedded = BindingProfileLoader::load_embedded_profiles();
    ARK_CHECK(embedded.size() >= 5u);
    for (const auto& prof : embedded) {
        const bool is_ios = (prof.platform == "ios-arm64");
        run_scenario(
            "embedded_" + prof.profile_id, prof, nullptr, true,
            [is_ios](RuntimeHost& host, const RuntimeHostSummary& summary) {
                ARK_CHECK(summary.is_module_active("gameplay"));
                ARK_CHECK(summary.has_capability("gameplay_camera"));
                ARK_CHECK(summary.has_capability("track_mesh_3d"));
                ARK_CHECK(summary.has_capability("track_lanes"));
                if (!is_ios) {
                    ARK_CHECK(summary.has_capability("gameplay_preview"));
                }
                const auto* cam = summary.capability_graph.find_capability("gameplay_camera");
                const auto* m3d = summary.capability_graph.find_capability("track_mesh_3d");
                ARK_CHECK(cam && cam->active && cam->missing_bindings.empty() && cam->missing_prerequisites.empty());
                ARK_CHECK(m3d && m3d->active && m3d->missing_bindings.empty() && m3d->missing_prerequisites.empty());
                ARK_CHECK(host.module_registry().flag("gameplay_camera_available"));
                ARK_CHECK(host.module_registry().flag("track_mesh_3d_available"));
                ARK_CHECK(host.module_registry().flag("track_lanes_available"));
            });
    }

    const BindingProfile* base_prof = BindingProfileLoader::baseline_profile();
    ARK_CHECK(base_prof != nullptr);

    // 2. Scenario A: Missing DrawNode::create degrades track_mesh_3d & track_lanes ONLY;
    //    gameplay module, gameplay_camera, and gameplay_preview remain Active!
    run_scenario(
        "missing_draw_node", *base_prof,
        [](BindingProfile& p) { p.symbols["DrawNode::create"].disabled = true; },
        true,
        [](RuntimeHost& host, const RuntimeHostSummary& summary) {
            ARK_CHECK(summary.is_module_active("gameplay"));
            ARK_CHECK(summary.has_capability("gameplay_camera"));
            ARK_CHECK(summary.has_capability("gameplay_preview"));
            ARK_CHECK(!summary.has_capability("track_mesh_3d"));
            ARK_CHECK(summary.capability_graph.is_capability_degraded("track_mesh_3d"));
            ARK_CHECK(!summary.has_capability("track_lanes"));
            ARK_CHECK(host.module_registry().flag("gameplay_camera_available"));
            ARK_CHECK(!host.module_registry().flag("track_mesh_3d_available"));

            const auto* m3d = summary.capability_graph.find_capability("track_mesh_3d");
            ARK_CHECK(m3d && !m3d->active && m3d->missing_bindings.size() == 1u &&
                      m3d->missing_bindings[0] == "symbol:DrawNode::create");

            std::string err;
            ARK_CHECK(host.lua_host()->execute_script("test.granular.draw_node", 0, R"LUA(
                local hp = assert(ark.registry.host_profile())
                local cs = assert(hp.capability_statuses)
                assert(cs.gameplay_camera.active == true)
                assert(cs.track_mesh_3d.active == false)
                assert(cs.track_mesh_3d.missing_bindings[1] == "symbol:DrawNode::create")
                assert(hp.module_capabilities.gameplay.active == true)
                assert(hp.module_capabilities.gameplay.capability_statuses.track_mesh_3d.active == false)
                assert(ark.game.register_mesh_3d(1, "m3d") == 0)
            )LUA", &err));

            ArkModApiExport geo_exp{};
            ARK_CHECK(host.loader()->mod_bus().import_native_api(
                ARK_GEOMETRY_API_MOD_ID, ARK_GEOMETRY_API_NAME, ARK_GEOMETRY_API_VERSION, &geo_exp));
            const auto* geo = static_cast<const ArkGeometryAPI*>(geo_exp.api_table);
            ARK_CHECK(geo && geo->register_track_mesh_3d(1, "mod.test", "mesh") == 0u);
        });

    // 3. Scenario B: Missing CocosCameraOffsets.CameraFlag degrades gameplay_camera & track_lanes ONLY;
    //    gameplay module and track_mesh_3d remain Active!
    run_scenario(
        "missing_camera_flag", *base_prof,
        [](BindingProfile& p) { p.struct_offsets.erase("CocosCameraOffsets.CameraFlag"); },
        true,
        [](RuntimeHost& host, const RuntimeHostSummary& summary) {
            ARK_CHECK(summary.is_module_active("gameplay"));
            ARK_CHECK(!summary.has_capability("gameplay_camera"));
            ARK_CHECK(summary.capability_graph.is_capability_degraded("gameplay_camera"));
            ARK_CHECK(summary.has_capability("track_mesh_3d"));
            ARK_CHECK(!summary.has_capability("track_lanes"));
            ARK_CHECK(!host.module_registry().flag("gameplay_camera_available"));
            ARK_CHECK(host.module_registry().flag("track_mesh_3d_available"));

            const auto* cam = summary.capability_graph.find_capability("gameplay_camera");
            ARK_CHECK(cam && !cam->active && cam->missing_bindings.size() == 1u &&
                      cam->missing_bindings[0] == "struct_offset:CocosCameraOffsets.CameraFlag");

            std::string err;
            ARK_CHECK(host.lua_host()->execute_script("test.granular.camera_flag", 0, R"LUA(
                local hp = assert(ark.registry.host_profile())
                assert(hp.capability_statuses.gameplay_camera.active == false)
                assert(hp.capability_statuses.gameplay_camera.missing_bindings[1] == "struct_offset:CocosCameraOffsets.CameraFlag")
                assert(hp.capability_statuses.track_mesh_3d.active == true)
                assert(ark.game.get_track_camera_mask() == 0)
            )LUA", &err));
        });

    // 4. Scenario C: Missing shared key ViewProjectionMat4 degrades BOTH gameplay_camera & track_mesh_3d,
    //    while gameplay module and gameplay_preview remain Active.
    run_scenario(
        "missing_view_projection", *base_prof,
        [](BindingProfile& p) { p.struct_offsets.erase("CocosCameraOffsets.ViewProjectionMat4"); },
        true,
        [](RuntimeHost& host, const RuntimeHostSummary& summary) {
            ARK_CHECK(summary.is_module_active("gameplay"));
            ARK_CHECK(summary.has_capability("gameplay_preview"));
            ARK_CHECK(!summary.has_capability("gameplay_camera"));
            ARK_CHECK(!summary.has_capability("track_mesh_3d"));
            const auto* cam = summary.capability_graph.find_capability("gameplay_camera");
            const auto* m3d = summary.capability_graph.find_capability("track_mesh_3d");
            ARK_CHECK(cam && !cam->active && cam->missing_bindings.size() == 1u &&
                      cam->missing_bindings[0] == "struct_offset:CocosCameraOffsets.ViewProjectionMat4");
            ARK_CHECK(m3d && !m3d->active && m3d->missing_bindings.size() == 1u &&
                      m3d->missing_bindings[0] == "struct_offset:CocosCameraOffsets.ViewProjectionMat4");

            ArkModApiExport geo_exp{};
            ARK_CHECK(!host.loader()->mod_bus().import_native_api(
                ARK_GEOMETRY_API_MOD_ID, ARK_GEOMETRY_API_NAME, ARK_GEOMETRY_API_VERSION, &geo_exp));
        });

    // 5. Scenario D: Missing unrelated preview symbol GameScene::swapModel degrades gameplay_preview ONLY;
    //    BOTH gameplay_camera & track_mesh_3d stay Active!
    run_scenario(
        "missing_swap_model", *base_prof,
        [](BindingProfile& p) { p.symbols["GameScene::swapModel"].disabled = true; },
        true,
        [](RuntimeHost&, const RuntimeHostSummary& summary) {
            ARK_CHECK(summary.is_module_active("gameplay"));
            ARK_CHECK(!summary.has_capability("gameplay_preview"));
            ARK_CHECK(summary.has_capability("gameplay_camera"));
            ARK_CHECK(summary.has_capability("track_mesh_3d"));
            const auto* prev = summary.capability_graph.find_capability("gameplay_preview");
            ARK_CHECK(prev && !prev->active && prev->missing_bindings.size() == 1u &&
                      prev->missing_bindings[0] == "symbol:GameScene::swapModel");
        });

    // 6. Scenario E: Missing common module prerequisite GameSceneTrackLayerOffset degrades entire gameplay module.
    run_scenario(
        "missing_common_track_offset", *base_prof,
        [](BindingProfile& p) { p.struct_offsets.erase("GameplaySeams.GameSceneTrackLayerOffset"); },
        true,
        [](RuntimeHost&, const RuntimeHostSummary& summary) {
            const auto* mod = summary.capability_graph.find_module("gameplay");
            ARK_CHECK(mod && mod->state == ModuleActivationState::DegradedMissingBindings);
            ARK_CHECK(!summary.is_module_active("gameplay"));
            for (const char* cap : {"gameplay_camera", "track_mesh_3d", "track_lanes",
                                    "track_touches", "gameplay_preview", "custom_note_judgement"}) {
                ARK_CHECK(!summary.has_capability(cap));
                ARK_CHECK(summary.capability_graph.is_capability_degraded(cap));
            }
        });

    // 7. Scenario F: All bindings valid, but runtime INodeOps::supports_draw_node() == false ->
    //    gameplay_camera stays Active while track_mesh_3d degrades with runtime:draw_node!
    run_scenario(
        "runtime_no_draw_node", *base_prof, nullptr, false,
        [](RuntimeHost& host, const RuntimeHostSummary& summary) {
            ARK_CHECK(summary.is_module_active("gameplay"));
            ARK_CHECK(summary.has_capability("gameplay_camera"));
            ARK_CHECK(!summary.has_capability("track_mesh_3d"));
            const auto* m3d = summary.capability_graph.find_capability("track_mesh_3d");
            ARK_CHECK(m3d && !m3d->active && m3d->missing_bindings.empty());
            ARK_CHECK(std::ranges::find(m3d->missing_prerequisites, "runtime:draw_node") !=
                      m3d->missing_prerequisites.end());

            std::string err;
            ARK_CHECK(host.lua_host()->execute_script("test.granular.runtime_draw_node", 0, R"LUA(
                local hp = assert(ark.registry.host_profile())
                assert(hp.capability_statuses.gameplay_camera.active == true)
                assert(hp.capability_statuses.track_mesh_3d.active == false)
                assert(hp.capability_statuses.track_mesh_3d.missing_prerequisites[1] == "runtime:draw_node")
            )LUA", &err));
        });

    // 8. Live baseline libcocos2dcpp.so check when present:
    //    Verifies 100% binding satisfaction for gameplay_camera & track_mesh_3d and accurate
    //    runtime:scene_hooks reporting under NullHookBackend.
    const std::string baseline_so = find_baseline_so_path();
    if (!baseline_so.empty()) {
        const fs::path sub = tmp / "live_elf_check";
        fs::create_directories(sub, ec);
        auto elf = std::make_unique<OfflineElf64Image>();
        ARK_CHECK(elf->load(baseline_so));

        RuntimeHostConfig cfg;
        cfg.platform = "android-arm64";
        cfg.arch = "arm64-v8a";
        cfg.base_files_dir = sub.generic_string();
        cfg.auto_provision_builtin_manager = false;
        cfg.image = std::move(elf);
        cfg.hook_backend = std::make_unique<NullHookBackend>();
        cfg.logger = std::make_unique<ConsoleLogger>();
        cfg.storage = std::make_unique<TempDirectoryStorage>(sub);
        cfg.create_node_ops = [](const IBinaryImage&, ILogger*, const RttiResolver*) {
            return std::make_unique<MockNodeOps>();
        };

        RuntimeHost host;
        const auto summary = host.start(std::move(cfg));
        ARK_CHECK(host.is_started());
        ARK_CHECK(summary.is_module_active("gameplay"));
        const auto* cam = summary.capability_graph.find_capability("gameplay_camera");
        const auto* m3d = summary.capability_graph.find_capability("track_mesh_3d");
        ARK_CHECK(cam && cam->missing_bindings.empty());
        ARK_CHECK(m3d && m3d->missing_bindings.empty());
        ARK_CHECK(std::ranges::find(cam->missing_prerequisites, "runtime:scene_hooks") !=
                  cam->missing_prerequisites.end());
        ARK_CHECK(std::ranges::find(m3d->missing_prerequisites, "runtime:scene_hooks") !=
                  m3d->missing_prerequisites.end());
        host.shutdown();
    }

    fs::remove_all(tmp, ec);
}

void test_ios_non_unique_rtti_and_embedded_profiles() {
    using namespace ark::core;
    using namespace ark::bindings;

    // 1. Embedded iOS 7.3.1 & 6.15.0 binding profiles load and expose iOS-specific layout & aliases
    {
        const auto p731 = BindingProfileLoader::load_for_target(
            "ios-arm64", "arm64", "e0598f23b9ad36739b2f86feeeea682a");
        ARK_CHECK(p731.exact_build_match && p731.profile != nullptr);
        ARK_CHECK(p731.profile->profile_id == "ios-arm64-e0598f23");
        ARK_CHECK(p731.profile->rtti_name("file_utils", "") == "N7cocos2d14FileUtilsAppleE");
        ARK_CHECK(p731.profile->vtable_slot("GLViewImplSlots.ExpectedSlotCount", 0) == 34);
        ARK_CHECK(p731.profile->vtable_slot("GLViewImplSlots.HandleTouchesBegin", 0) == 29);
        ARK_CHECK(p731.profile->struct_offset("GLViewImplSlots.GetDesignResolutionSize", 0) == 23);
        ARK_CHECK(p731.profile->struct_offset("GameplaySeams.GameSceneGameModelOffset", 0) == 0x3a0);
        ARK_CHECK(p731.profile->struct_offset("GameplaySeams.GameModelDelegateOffset", 0) == 0x2a8);
        ARK_CHECK(p731.profile->struct_offset("CocosDrawNodeOffsets.Dirty", 0) == 0x370);
        ARK_CHECK(p731.profile->data_rva("AudioManagerOffsets.GameManagerGlobalRva", 0) == 0x16e3ee8);
        ARK_CHECK(p731.profile->platform_symbol("fmod_lib", "") == "Arc-mobile");

        const auto p615 = BindingProfileLoader::load_for_target(
            "ios-arm64", "arm64", "c2e0da47ca7635848133fdd35226366f");
        ARK_CHECK(p615.exact_build_match && p615.profile != nullptr);
        ARK_CHECK(p615.profile->profile_id == "ios-arm64-c2e0da47");
        ARK_CHECK(p615.profile->rtti_name("file_utils", "") == "N7cocos2d14FileUtilsAppleE");
        ARK_CHECK(p615.profile->data_rva("AudioManagerOffsets.GameManagerGlobalRva", 0) == 0x14d50b8);
    }

    // 2. Apple ARM64 non-unique RTTI bit 63 (_LIBCXXABI_NON_UNIQUE_RTTI_BIT) decoding in RttiResolver
    if constexpr (sizeof(uintptr_t) == 8) {
        constexpr uintptr_t kTextBase   = 0x100000;
        constexpr uintptr_t kRodataBase = 0x200000;
        constexpr uintptr_t kRelroBase  = 0x300000;

        class SyntheticAppleRttiImage final : public IBinaryImage {
        public:
            SyntheticAppleRttiImage() {
                text_buf.resize(0x200, 0);
                rodata_buf.resize(0x200, 0);
                relro_buf.resize(0x200, 0);

                // Place Itanium _ZTS name at rodata + 0x20
                const std::string zts = "15SettingsLayerV2";
                std::memcpy(rodata_buf.data() + 0x20, zts.data(), zts.size() + 1);
                const uintptr_t zts_vaddr = kRodataBase + 0x20;
                const uintptr_t tagged_zts = zts_vaddr | (uintptr_t{1} << 63);

                // Place typeinfo at relro + 0x20: [+0] vptr(0), [+8] tagged __type_name
                const uintptr_t ti_vaddr = kRelroBase + 0x20;
                std::memcpy(relro_buf.data() + 0x28, &tagged_zts, sizeof(uintptr_t));

                // Place vtable at relro + 0x60: [+0] offset_to_top(0), [+8] typeinfo, [+16..+24] 2 vfuncs in text
                const uintptr_t fn0 = kTextBase + 0x10;
                const uintptr_t fn1 = kTextBase + 0x40;
                std::memcpy(relro_buf.data() + 0x68, &ti_vaddr, sizeof(uintptr_t));
                std::memcpy(relro_buf.data() + 0x70, &fn0, sizeof(uintptr_t));
                std::memcpy(relro_buf.data() + 0x78, &fn1, sizeof(uintptr_t));
            }

            std::string image_name() const override { return "Arc-mobile"; }
            std::string build_id() const override { return "e0598f23b9ad36739b2f86feeeea682a"; }
            uintptr_t base_address() const override { return kTextBase; }
            std::optional<SectionView> text_section() const override {
                return SectionView{"__TEXT,__text", kTextBase, text_buf.data(), text_buf.size()};
            }
            std::optional<SectionView> rodata_section() const override {
                return SectionView{"__TEXT,__const", kRodataBase, rodata_buf.data(), rodata_buf.size()};
            }
            std::optional<SectionView> relro_section() const override {
                return SectionView{"__DATA_CONST,__const", kRelroBase, relro_buf.data(), relro_buf.size()};
            }
            void* find_exported_symbol(std::string_view) const override { return nullptr; }
            std::optional<uintptr_t> read_relro_pointer(uintptr_t vaddr) const override {
                if (vaddr < kRelroBase || vaddr + sizeof(uintptr_t) > kRelroBase + relro_buf.size()) {
                    return std::nullopt;
                }
                uintptr_t v = 0;
                std::memcpy(&v, relro_buf.data() + (vaddr - kRelroBase), sizeof(v));
                return v;
            }

            std::vector<uint8_t> text_buf;
            std::vector<uint8_t> rodata_buf;
            std::vector<uint8_t> relro_buf;
        } apple_img;

        RttiResolver resolver(apple_img);
        ARK_CHECK(resolver.build_index() == 1);
        const auto* cls = resolver.find_class("SettingsLayerV2");
        ARK_CHECK(cls != nullptr);
        ARK_CHECK(cls->vtable_vaddr == kRelroBase + 0x70);
        ARK_CHECK(cls->vfunc_count() == 2);
    }
}

void test_ios_static_bridge_table_and_parity() {
    using namespace ark::core;

    // 1. Verify ios-arm64-e0598f23 (7.3.1 AOT Static Bridge) embeds full parity symbols, patches & offsets
    {
        const auto p731 = BindingProfileLoader::load_for_target(
            "ios-arm64", "arm64", "e0598f23b9ad36739b2f86feeeea682a");
        ARK_CHECK(p731.exact_build_match && p731.profile != nullptr);
        const auto& prof = *p731.profile;

        size_t active_syms = 0;
        for (const auto& [name, entry] : prof.symbols) {
            (void)name;
            if (!entry.disabled && entry.rva != 0u) ++active_syms;
        }
        ARK_CHECK(active_syms >= 199u);
        ARK_CHECK(prof.data_rvas.size() >= 23u);
        ARK_CHECK(prof.struct_offset("OnlineIsolationSignatures.ScoreManagerScoresVecOffset", 0) == 0xb0);
        ARK_CHECK(prof.struct_offset("OnlineIsolationSignatures.ScoreManagerClearsVecOffset", 0) == 0xc8);
        ARK_CHECK(prof.struct_offset("ChartCompilationSignatures.RenderArcMeshChildOffset", 0) == 0x278);
        ARK_CHECK(prof.struct_offset("ChartCompilationSignatures.RenderArcTapMayaHiddenOffset", 0) == 0x299);
        ARK_CHECK(prof.struct_offset("LiveCatalogOffsets.SongListStateHandleOffset", 0) == 0x7e0);
        ARK_CHECK(prof.struct_offset("AudioManagerOffsets.AudioProviderFieldOffset", 0) == 0x280);
        ARK_CHECK(prof.struct_offset("StorySeams.VNSceneScriptPtrOffset", 0) == 0x310);
        ARK_CHECK(prof.struct_offset("StorySeams.VNSceneEntryPtrOffset", 0) == 0x378);
        ARK_CHECK(prof.find_symbol("cocos2d::ui::Button::setTitleFontName")->rva == 0xee6c18u);
        ARK_CHECK(prof.find_symbol("ChartCompile::render_factory")->rva == 0xb4a5e0u);
        ARK_CHECK(prof.find_symbol("NotePipeline::logic_factory")->rva == 0x92f9c4u);
        ARK_CHECK(prof.find_symbol("ChartCompile::ast_destroy")->rva == 0x17ef3cu);
        ARK_CHECK(prof.find_symbol("UserData::isPackOwned")->rva == 0xc11ab8u);

        for (const char* k : {"ChartCompile.authored_arctap_gate", "ChartCompile.camera_control_gate",
                              "ChartCompile.scenecontrol_gate", "StoryProgress.hide_locked_entries"}) {
            const auto* cp = prof.find_code_patch(k);
            ARK_CHECK(cp != nullptr && !cp->disabled && cp->sites.size() == 1u);
        }
        ARK_CHECK(prof.data_rva("NativeMenuOffsets.AutoCalAudioIdxWordRva", 0) == 0xc895c8u);
        ARK_CHECK(prof.data_rva("NativeMenuOffsets.PerfVisualIdxWordRva", 0) == 0xc89688u);
        ARK_CHECK(prof.data_rva("NativeMenuOffsets.PerfVisualPagePtrWordRva", 0) == 0xc896a8u);
    }

    // 2. Exercise StaticBridgeTable end-to-end with SignatureResolver, NativeHookRegistry & CodePatchService
    {
        std::vector<uint8_t> text_buf(0x400, 0x00);
        const auto write_u32 = [&](size_t off, uint32_t w) {
            std::memcpy(text_buf.data() + off, &w, sizeof(w));
        };

        // Original 16-byte prologues (inline target @ 0x40, gate @ 0x80, MOVZ @ 0x100, LDR64 @ 0x120)
        constexpr uint32_t kInlineOrig = 0xa9be4ff4u; // stp x20, x19, [sp, #-0x20]!
        constexpr uint32_t kGateOrig   = 0x37006e68u; // tbnz w8, #0, ...
        constexpr uint32_t kGateRepl   = 0x14000373u; // b target (iOS 7.3.1 scenecontrol_gate)
        constexpr uint32_t kMovzBase   = 0x52800021u; // mov w1, #1
        constexpr uint32_t kLdrBase    = 0xf9400900u; // ldr x0, [x8, #0x10]
        constexpr uint32_t kStubBranch = 0x14001000u; // synthetic AOT `b stub` placed in __TEXT

        std::array<uint8_t, 16> inline_prologue{};
        const uint32_t inline_words[4] = {kInlineOrig, 0xa9017bfdu, 0x910043fdu, 0xd65f03c0u};
        std::memcpy(inline_prologue.data(), inline_words, 16);
        std::memcpy(text_buf.data() + 0x40, inline_words, 16);

        std::array<uint8_t, 16> gate_prologue{};
        const uint32_t gate_words[4] = {kGateOrig, 0xd503201fu, 0xd503201fu, 0xd65f03c0u};
        std::memcpy(gate_prologue.data(), gate_words, 16);
        std::memcpy(text_buf.data() + 0x80, gate_words, 16);

        // Overwrite first 4 bytes in __TEXT with AOT `b stub` (simulating patched Arc-mobile!)
        write_u32(0x40, kStubBranch);
        write_u32(0x80, kStubBranch);
        write_u32(0x100, kStubBranch);
        write_u32(0x120, kStubBranch);

        // Build RW __ARK_DATA blob matching ArkStaticBridgeHeader ABI
        struct alignas(8) BridgeBlob {
            ArkStaticBridgeHeader hdr{};
            ArkStaticInlineEntry inl{};
            ArkStaticGateEntry gate{};
            ArkStaticImmEntry imm[2]{};
        } blob{};

        static constexpr uint8_t kTestUuid[16] = {
            0xe0, 0x59, 0x8f, 0x23, 0xb9, 0xad, 0x36, 0x73,
            0x9b, 0x2f, 0x86, 0xfe, 0xee, 0xea, 0x68, 0x2a,
        };
        blob.hdr.magic = kStaticBridgeMagic;
        blob.hdr.version = kStaticBridgeVersion;
        blob.hdr.header_size = sizeof(ArkStaticBridgeHeader);
        blob.hdr.inline_offset = static_cast<uint32_t>(offsetof(BridgeBlob, inl));
        blob.hdr.inline_count = 1;
        blob.hdr.gate_offset = static_cast<uint32_t>(offsetof(BridgeBlob, gate));
        blob.hdr.gate_count = 1;
        blob.hdr.imm_offset = static_cast<uint32_t>(offsetof(BridgeBlob, imm));
        blob.hdr.imm_count = 2;
        blob.hdr.text_rva = 0x200;
        blob.hdr.text_size = 0x100;
        blob.hdr.bridge_flags = kStaticBridgeMachO;
        blob.hdr.target_build_id_len = sizeof(kTestUuid);
        std::memcpy(blob.hdr.target_build_id, kTestUuid, sizeof(kTestUuid));

        blob.inl.head_slot_ptr = 0;
        blob.inl.target_rva = 0x40;
        blob.inl.trampoline_rva = 0x240;
        blob.inl.orig_word = kInlineOrig;

        blob.gate.active_flag = 0;
        blob.gate.target_rva = 0x80;
        blob.gate.orig_word = kGateOrig;
        blob.gate.repl_word = kGateRepl;

        blob.imm[0].delta = 0;
        blob.imm[0].target_rva = 0x100;
        blob.imm[0].base_word = kMovzBase;
        blob.imm[0].kind = static_cast<uint32_t>(StaticImmKind::MovzW);

        blob.imm[1].delta = 0;
        blob.imm[1].target_rva = 0x120;
        blob.imm[1].base_word = kLdrBase;
        blob.imm[1].kind = static_cast<uint32_t>(StaticImmKind::Ldr64);

        const uintptr_t base = reinterpret_cast<uintptr_t>(text_buf.data());
        auto table = std::make_shared<StaticBridgeTable>();
        // Mismatched UUID must fail bind
        ARK_CHECK(!table->bind(base, &blob, sizeof(blob), "00000000000000000000000000000000"));
        ARK_CHECK(!table->valid());
        // Matching UUID binds cleanly
        ARK_CHECK(table->bind(base, &blob, sizeof(blob), "e0598f23b9ad36739b2f86feeeea682a"));
        ARK_CHECK(table->valid() && table->inline_count() == 1 && table->gate_count() == 1 && table->imm_count() == 2);

        struct BridgeImage final : public IBinaryImage {
            uintptr_t base_addr;
            const std::vector<uint8_t>& text;
            std::shared_ptr<StaticBridgeTable> bridge;

            BridgeImage(uintptr_t b, const std::vector<uint8_t>& t, std::shared_ptr<StaticBridgeTable> br)
                : base_addr(b), text(t), bridge(std::move(br)) {}

            std::string image_name() const override { return "Arc-mobile"; }
            std::string build_id() const override { return "e0598f23b9ad36739b2f86feeeea682a"; }
            uintptr_t base_address() const override { return base_addr; }
            bool supports_native_game_abi() const noexcept override { return true; }
            std::optional<SectionView> text_section() const override {
                return SectionView{"__TEXT,__text", base_addr, text.data(), text.size()};
            }
            std::optional<SectionView> rodata_section() const override { return std::nullopt; }
            std::optional<SectionView> relro_section() const override { return std::nullopt; }
            void* find_exported_symbol(std::string_view) const override { return nullptr; }
            std::optional<uintptr_t> read_relro_pointer(uintptr_t) const override { return std::nullopt; }

            bool read_pristine_code(uintptr_t vaddr, uint8_t* out_buf, size_t len) const override {
                if (!IBinaryImage::read_pristine_code(vaddr, out_buf, len)) return false;
                if (bridge && bridge->valid()) bridge->overlay_pristine_code(vaddr, out_buf, len);
                return true;
            }
            std::optional<uint32_t> read_effective_code_word(uintptr_t vaddr) const override {
                if (bridge && bridge->valid()) {
                    if (auto eff = bridge->read_effective_code_word(vaddr)) return eff;
                }
                return IBinaryImage::read_effective_code_word(vaddr);
            }
        } img(base, text_buf, table);

        struct BridgeBackend final : public IHookBackend {
            std::shared_ptr<StaticBridgeTable> bridge;
            uint64_t next_id = 1;
            std::unordered_map<uint64_t, void*> targets;
            explicit BridgeBackend(std::shared_ptr<StaticBridgeTable> br) : bridge(std::move(br)) {}

            bool supports_strategy(HookStrategy s) const noexcept override {
                return s == HookStrategy::InlineCode || s == HookStrategy::VTableSlot;
            }
            HookHandle hook_vtable_slot(void**, void*) override { return {}; }
            HookHandle hook_inline_indirect(void* target_fn, std::atomic<void*>* head_slot) override {
                auto tr = bridge->install_inline_indirect(target_fn, head_slot);
                if (!tr) return {};
                const uint64_t id = next_id++;
                targets[id] = target_fn;
                return HookHandle{id, HookStrategy::InlineCode, *tr};
            }
            bool replace_code_words(std::span<const CodeWordChange> changes) override {
                return bridge->replace_code_words(changes);
            }
            bool unhook(const HookHandle& h) override {
                const auto it = targets.find(h.id);
                if (it == targets.end()) return false;
                (void)bridge->clear_inline_slot(it->second);
                targets.erase(it);
                return true;
            }
        } backend(table);

        // Attach synthetic profile matching our inline & gate sites
        auto prof = std::make_shared<BindingProfile>();
        prof->profile_id = "synth-ios-bridge";
        prof->platform = "ios-arm64";
        prof->arch = "arm64";
        prof->build_id = "e0598f23b9ad36739b2f86feeeea682a";
        prof->symbols["Test::inline_fn"] = BindingSymbolEntry{0x40, inline_prologue, false, std::nullopt};
        prof->symbols["Test::gate_site"] = BindingSymbolEntry{0x80, gate_prologue, false, std::nullopt};
        prof->code_patches["Test.gate"] = BindingCodePatchEntry{
            false, {BindingCodePatchSite{"Test::gate_site", 0, kGateOrig, kGateRepl}}};
        img.set_binding_profile(prof);

        // A. SignatureResolver::verify_entry sees pristine bytes despite `B stub` in __TEXT
        SignatureResolver sig(img);
        const VerifiedEntry ve_inline{"Test::inline_fn", 0x40, inline_prologue};
        ARK_CHECK(sig.verify_entry(ve_inline).value_or(0) == base + 0x40);

        // B. Multi-mod indirect inline hooking via NativeHookRegistry (zero __TEXT writes!)
        NativeHookRegistry reg(&img, &backend);
        ArkHookResult h1{}, h2{};
        void* detour1 = reinterpret_cast<void*>(uintptr_t{0x111100});
        void* detour2 = reinterpret_cast<void*>(uintptr_t{0x222200});
        ARK_CHECK(reg.hook_inline_verified("mod.a", ve_inline, detour1, 10, &h1));
        ARK_CHECK(h1.original_fn == reinterpret_cast<void*>(base + 0x240));
        ARK_CHECK(blob.inl.head_slot_ptr != 0);
        auto* head_slot = reinterpret_cast<std::atomic<void*>*>(static_cast<uintptr_t>(blob.inl.head_slot_ptr));
        ARK_CHECK(head_slot->load() == detour1);

        ARK_CHECK(reg.hook_inline_verified("mod.b", ve_inline, detour2, 20, &h2));
        ARK_CHECK(head_slot->load() == detour2);
        ARK_CHECK(*h2.next_fn_slot == detour1);
        ARK_CHECK(*h1.next_fn_slot == reinterpret_cast<void*>(base + 0x240));

        // Pristine read still returns original prologue bytes even after both AOT + runtime hooks
        std::array<uint8_t, 16> read_back{};
        ARK_CHECK(reg.read_pristine_bytes(base + 0x40, read_back.data(), 16));
        ARK_CHECK(read_back == inline_prologue);

        ARK_CHECK(reg.unhook(h2.handle, "mod.b"));
        ARK_CHECK(head_slot->load() == detour1);
        ARK_CHECK(reg.unhook(h1.handle, "mod.a"));
        ARK_CHECK(head_slot->load() == reinterpret_cast<void*>(base + 0x240));

        // C. CodePatchService gate toggle (0 -> 1 -> 0) via RW active_flag
        CodePatchService cps(&img, &reg);
        ARK_CHECK(cps.has_patch("Test.gate"));
        ARK_CHECK(cps.apply_patch("mod.story", "Test.gate"));
        ARK_CHECK(blob.gate.active_flag == 1u);
        ARK_CHECK(img.read_effective_code_word(base + 0x80).value_or(0) == kGateRepl);
        uint32_t pristine_gate = 0;
        ARK_CHECK(reg.read_pristine_bytes(base + 0x80, reinterpret_cast<uint8_t*>(&pristine_gate), 4));
        ARK_CHECK(pristine_gate == kGateOrig);
        ARK_CHECK(cps.restore_patch("mod.story", "Test.gate"));
        ARK_CHECK(blob.gate.active_flag == 0u);
        ARK_CHECK(img.read_effective_code_word(base + 0x80).value_or(0) == kGateOrig);

        // D. Dynamic immediate relocation (MOVZ W1 + LDR X0,[X8,#16]) with transactional rollback
        const uint32_t movz_plus2 = (kMovzBase & ~(0xFFFFu << 5)) | (3u << 5);   // #1 -> #3
        const uint32_t ldr_plus2  = (kLdrBase & ~(0xFFFu << 10)) | (4u << 10);   // #2*8 -> #4*8
        const CodeWordChange apply_imm[] = {
            {base + 0x100, kMovzBase, movz_plus2},
            {base + 0x120, kLdrBase, ldr_plus2},
        };
        ARK_CHECK(reg.replace_code_words(apply_imm));
        ARK_CHECK(blob.imm[0].delta == 2 && blob.imm[1].delta == 2);
        ARK_CHECK(img.read_effective_code_word(base + 0x100).value_or(0) == movz_plus2);
        ARK_CHECK(img.read_effective_code_word(base + 0x120).value_or(0) == ldr_plus2);

        // Bad batch (second entry mismatched expected) must NOT partially mutate first entry
        const CodeWordChange bad_batch[] = {
            {base + 0x100, movz_plus2, kMovzBase},
            {base + 0x120, 0xdeadbeefu, kLdrBase},
        };
        ARK_CHECK(!reg.replace_code_words(bad_batch));
        ARK_CHECK(blob.imm[0].delta == 2 && blob.imm[1].delta == 2);

        // Restore back to 0
        const CodeWordChange restore_imm[] = {
            {base + 0x100, movz_plus2, kMovzBase},
            {base + 0x120, ldr_plus2, kLdrBase},
        };
        ARK_CHECK(reg.replace_code_words(restore_imm));
        ARK_CHECK(blob.imm[0].delta == 0 && blob.imm[1].delta == 0);

        // Verify __TEXT bytes were NEVER modified at runtime (100% W^X compliant)
        uint32_t raw_word = 0;
        std::memcpy(&raw_word, text_buf.data() + 0x40, 4);
        ARK_CHECK(raw_word == kStubBranch);
        std::memcpy(&raw_word, text_buf.data() + 0x80, 4);
        ARK_CHECK(raw_word == kStubBranch);
    }
}

void test_bundled_auto_adapt_profiles_and_apk_zip_reader() {
    using namespace ark::core;
    using namespace ark::runtime;
    namespace fs = std::filesystem;

    const fs::path root = fs::temp_directory_path() / "ark_test_bundled_auto_adapt_profiles";
    std::error_code ec;
    fs::remove_all(root, ec);
    const fs::path user_dir = root / "user_profiles";
    const fs::path bundled_dir = root / "Frameworks" / "ark_profiles";
    fs::create_directories(user_dir, ec);
    fs::create_directories(bundled_dir, ec);

    const std::string bid = "abcdef0123456789abcdef0123456789abcdef01";
    const std::string bundled_json = R"JSON({
        "schema_version": 2,
        "profile_id": "auto-abcdef01",
        "platform": "ios-arm64",
        "arch": "arm64",
        "build_id": "abcdef0123456789abcdef0123456789abcdef01",
        "game_version": "7.9.0",
        "symbols": {
            "GameScene::init": { "rva": "0x12340", "bytes": "ff 83 00 d1 fd 7b 01 a9 fd 43 00 91 f3 03 00 aa" },
            "Unverified::fn": { "disabled": true }
        },
        "vtable_slots": { "CocosNodeSlots.GetTag": 11 },
        "struct_offsets": { "CocosNodeOffsets.Tag": 360 }
    })JSON";
    {
        std::ofstream ofs(bundled_dir / "auto-abcdef01.profile.json", std::ios::binary);
        ofs << bundled_json;
    }

    // 1. Directory-backed bundled profile (iOS Frameworks/ark_profiles) loads when no user/embedded profile matches
    {
        const auto res = BindingProfileLoader::load_for_target(
            "ios-arm64", "arm64", bid, user_dir.generic_string(), nullptr, nullptr,
            bundled_dir.generic_string());
        ARK_CHECK(res.exact_build_match);
        ARK_CHECK(res.profile && res.profile->profile_id == "auto-abcdef01");
        ARK_CHECK(res.profile->source == "bundled");
        ARK_CHECK(BindingProfileLoader::has_verified_profile(res.profile.get(), bid));
        const auto* ok_sym = res.profile->find_symbol("GameScene::init");
        const auto* dis_sym = res.profile->find_symbol("Unverified::fn");
        ARK_CHECK(ok_sym && !ok_sym->disabled && ok_sym->rva == 0x12340u);
        ARK_CHECK(dis_sym && dis_sym->disabled);
        ARK_CHECK(res.profile->struct_offset("CocosNodeOffsets.Tag", 0u) == 360u);
    }

    // 2. ZIP-backed bundled profile reader (Android APK assets/ark_profiles/auto-*.profile.json)
    {
        auto write_stored_zip = [](const fs::path& zip_path,
                                   const std::vector<std::pair<std::string, std::string>>& entries) {
            std::string out;
            auto put16 = [&](uint16_t v) {
                out.push_back(static_cast<char>(v & 0xFFu));
                out.push_back(static_cast<char>((v >> 8) & 0xFFu));
            };
            auto put32 = [&](uint32_t v) {
                for (int i = 0; i < 4; ++i) out.push_back(static_cast<char>((v >> (8 * i)) & 0xFFu));
            };
            std::vector<uint32_t> offsets;
            std::vector<uint32_t> crcs;
            for (const auto& [name, data] : entries) {
                offsets.push_back(static_cast<uint32_t>(out.size()));
                const uint32_t crc = crc32_compute(reinterpret_cast<const uint8_t*>(data.data()), data.size());
                crcs.push_back(crc);
                put32(0x04034B50u);
                put16(20u); put16(0u); put16(0u); put16(0u); put16(0u);
                put32(crc);
                put32(static_cast<uint32_t>(data.size()));
                put32(static_cast<uint32_t>(data.size()));
                put16(static_cast<uint16_t>(name.size()));
                put16(0u);
                out.append(name);
                out.append(data);
            }
            const uint32_t cd_off = static_cast<uint32_t>(out.size());
            for (size_t i = 0; i < entries.size(); ++i) {
                const auto& [name, data] = entries[i];
                put32(0x02014B50u);
                put16(20u); put16(20u); put16(0u); put16(0u); put16(0u); put16(0u);
                put32(crcs[i]);
                put32(static_cast<uint32_t>(data.size()));
                put32(static_cast<uint32_t>(data.size()));
                put16(static_cast<uint16_t>(name.size()));
                put16(0u); put16(0u); put16(0u); put16(0u);
                put32(0u);
                put32(offsets[i]);
                out.append(name);
            }
            const uint32_t cd_sz = static_cast<uint32_t>(out.size()) - cd_off;
            put32(0x06054B50u);
            put16(0u); put16(0u);
            put16(static_cast<uint16_t>(entries.size()));
            put16(static_cast<uint16_t>(entries.size()));
            put32(cd_sz);
            put32(cd_off);
            put16(0u);
            std::ofstream ofs(zip_path, std::ios::binary | std::ios::trunc);
            ofs.write(out.data(), static_cast<std::streamsize>(out.size()));
        };

        const std::string android_bid = "fedcba9876543210fedcba9876543210fedcba98";
        const std::string apk_json = R"JSON({
            "schema_version": 2,
            "profile_id": "auto-fedcba98",
            "platform": "android-arm64",
            "arch": "arm64-v8a",
            "build_id": "fedcba9876543210fedcba9876543210fedcba98",
            "symbols": { "GameScene::init": { "rva": "0x24680", "bytes": "ff 83 00 d1 fd 7b 01 a9 fd 43 00 91 f3 03 00 aa" } }
        })JSON";
        const fs::path apk_path = root / "patched.apk";
        write_stored_zip(apk_path, {
            {"assets/ark_profiles/auto-fedcba98.profile.json", apk_json},
            {"assets/other.txt", "ignored"},
        });

        const auto reader = [&]() {
            return SecureZipExtractor::read_matching_entries(
                apk_path.generic_string(), "assets/ark_profiles/", ".profile.json");
        };
        const auto res = BindingProfileLoader::load_for_target(
            "android-arm64", "arm64-v8a", android_bid, user_dir.generic_string(), nullptr, nullptr, {}, reader);
        ARK_CHECK(res.exact_build_match);
        ARK_CHECK(res.profile && res.profile->profile_id == "auto-fedcba98");
        ARK_CHECK(res.profile->source == "bundled");
        ARK_CHECK(res.loaded_path == "assets/ark_profiles/auto-fedcba98.profile.json");
    }

    // 3. User/signed external override profile takes priority over bundled profile for the same build_id
    {
        const std::string user_override = R"JSON({
            "schema_version": 2,
            "profile_id": "user-reviewed-abcdef01",
            "platform": "ios-arm64",
            "arch": "arm64",
            "build_id": "abcdef0123456789abcdef0123456789abcdef01",
            "symbols": { "GameScene::init": { "rva": "0x99990", "bytes": "ff 83 00 d1 fd 7b 01 a9 fd 43 00 91 f3 03 00 aa" } }
        })JSON";
        std::ofstream ofs(user_dir / "user-abcdef01.profile.json", std::ios::binary);
        ofs << user_override;
        ofs.close();

        const auto res = BindingProfileLoader::load_for_target(
            "ios-arm64", "arm64", bid, user_dir.generic_string(), nullptr, nullptr,
            bundled_dir.generic_string());
        ARK_CHECK(res.exact_build_match);
        ARK_CHECK(res.profile && res.profile->profile_id == "user-reviewed-abcdef01");
        ARK_CHECK(res.profile->source == "external");
        ARK_CHECK(res.profile->find_symbol("GameScene::init")->rva == 0x99990u);
    }

    fs::remove_all(root, ec);
}

ARK_REGISTER_TEST(binding_profiles, test_runtime_binding_profile_loader);
ARK_REGISTER_TEST(binding_profiles, test_platform_binding_boundary);
ARK_REGISTER_TEST(binding_profiles, test_typed_native_views_and_profile_driven_layout);
ARK_REGISTER_TEST(binding_profiles, test_profile_code_patch_descriptors);
ARK_REGISTER_TEST(binding_profiles, test_test_blindspot_closure_and_binding_facts);
ARK_REGISTER_TEST(binding_profiles, test_multi_build_id_profiles_and_version_adaptation);
ARK_REGISTER_TEST(binding_profiles, test_binding_coverage_partial_profile_degradation);
ARK_REGISTER_TEST(binding_profiles, test_binding_coverage_safe_mode_degradation);
ARK_REGISTER_TEST(binding_profiles, test_binding_coverage_baseline_elf_verification);
ARK_REGISTER_TEST(binding_profiles, test_multi_version_gate_patches_and_upload_rvas);
ARK_REGISTER_TEST(binding_profiles, test_vcall_preferred_native_views_over_raw_offsets);
ARK_REGISTER_TEST(binding_profiles, test_gameplay_capability_granular_degradation);
ARK_REGISTER_TEST(binding_profiles, test_ios_non_unique_rtti_and_embedded_profiles);
ARK_REGISTER_TEST(binding_profiles, test_ios_static_bridge_table_and_parity);
ARK_REGISTER_TEST(binding_profiles, test_bundled_auto_adapt_profiles_and_apk_zip_reader);

} // namespace ark::tests
