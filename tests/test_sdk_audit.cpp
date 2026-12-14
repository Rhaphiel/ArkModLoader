#include "support/test_assert.hpp"
#include "support/test_dso.hpp"
#include "support/test_elf.hpp"
#include "support/test_host_fixtures.hpp"
#include "support/test_nodes.hpp"
#include "safety_service/crash_guard.hpp"

#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "ark/core/arm64_trampoline.hpp"
#include "ark/core/binding_profile.hpp"
#include "ark/core/crc32.hpp"
#include "ark/core/json.hpp"
#include "ark_abi_assertions.h"
#include "ark_modes_api.h"
#include "ark_partner_api.h"
#include "ark_story_vn_api.h"
#include "data/zip_archive.hpp"
#include "ark/core/native_hook_registry.hpp"
#include "ark/core/rtti_resolver.hpp"
#include "ark/core/signature_resolver.hpp"
#include "ark/core/vfs.hpp"
#include "cocos312/game_string.hpp"
#include "cocos312/node_abi.hpp"
#include "game/platform_bindings.hpp"
#include "game/targets.hpp"
#include "anomaly_service/anomaly_service.hpp"
#include "anomaly_service/specialscene_manifest.hpp"
#include "audio_service/fmod_audio_service.hpp"
#include "chart_pipeline/chart_compilation_service.hpp"
#include "chart_service/live_catalog_service.hpp"
#include "gameplay_service/gameplay_context.hpp"
#include "gameplay_service/gameplay_telemetry.hpp"
#include "graphics_service/graphics_media_service.hpp"
#include "host/main_thread_dispatcher.hpp"
#include "host/module_registry.hpp"
#include "host/scene_events.hpp"
#include "extensions/first_party_extensions.hpp"
#include "host/runtime_host.hpp"
#include "host/script_engine.hpp"
#include "i18n_theme_service/i18n_theme_service.hpp"
#include "input_pipeline/advanced_input_service.hpp"
#include "ipc_service/ipc_bridge_service.hpp"
#include "lifecycle/director_tick_service.hpp"
#include "mod_discovery/hot_reload_manager.hpp"
#include "mod_discovery/mod_scanner.hpp"
#include "net_service/net_service.hpp"
#include "platform_bridge/platform_bridge_service.hpp"
#include "sandbox_service/online_sync_isolator.hpp"
#include "script_host/lua_script_host.hpp"
#include "support/test_lua_host.hpp"
#include "support/test_files.hpp"
#include "support/test_runtime_config.hpp"
#include "storage_service/mod_storage_service.hpp"
#include "ui_service/cocos_bridge.hpp"
#include "ui_service/native_menu_service.hpp"
#include "ui_service/scene_lifecycle_service.hpp"
#include "storage_service/settings_registry.hpp"
#include "ui_service/touch_router_service.hpp"
#include "ui_service/tween_engine.hpp"

namespace ark::tests {

namespace {

runtime::RuntimeHostConfig make_audit_runtime_cfg(
    const std::filesystem::path& tmp_root,
    std::unique_ptr<core::IBinaryImage> img = nullptr) {
    return make_test_runtime_config(tmp_root, {
        .with_extensions = true,
        .open_extension_dsos = true,
        .image = std::move(img),
    });
}

bool is_early_arm64_terminator(uint32_t insn) noexcept {
    // RET / RET Xn: 1101 0110 0101 1111 0000 00nn nnn0 0000
    if ((insn & 0xFFFFFC1Fu) == 0xD65F0000u) return true;
    // BR Xn: 1101 0110 0001 1111 0000 00nn nnn0 0000
    if ((insn & 0xFFFFFC1Fu) == 0xD61F0000u) return true;
    // Unconditional B imm26: 0001 01ii ...
    if ((insn & 0xFC000000u) == 0x14000000u) return true;
    return false;
}

} // namespace

// -----------------------------------------------------------------------------
// Tier-2 Audit Test 1: Exhaustive ARM64 Inline Trampoline + RTTI Bounds Gate
// Verifies EVERY inline-hooked VerifiedEntry prologue against clean libcocos2dcpp.so
// (signature match, zero early RET/B/BR in insns 0..2, Arm64TrampolineBuilder::build OK)
// and verifies RTTI vtable bounds for all hooked game/engine classes.
// -----------------------------------------------------------------------------
void test_tier2_all_inline_trampolines_and_rtti_bounds() {
    using namespace ark::bindings;
    using namespace ark::core;

    const std::string so_path = ark::tests::find_baseline_so_path();
    if (so_path.empty()) {
        ARK_SKIP("clean baseline libcocos2dcpp.so not present");
    }

    OfflineElf64Image elf;
    ARK_CHECK(elf.load(so_path));
    auto text = elf.text_section();
    ARK_CHECK(text.has_value());
    SignatureResolver sig(elf);

    const std::vector<const VerifiedEntry*> kAllInlineHooks = {
        // ChartCompilationSignatures (14)
        &ChartCompilationSignatures::kParseAst,
        &ChartCompilationSignatures::kAffParse,
        &ChartCompilationSignatures::kAstDestroy,
        &ChartCompilationSignatures::kChartDestroy,
        &ChartCompilationSignatures::kParseStatement,
        &ChartCompilationSignatures::kParseNote,
        &ChartCompilationSignatures::kParseGroup,
        &ChartCompilationSignatures::kStringSplit,
        &ChartCompilationSignatures::kLogicFactory,
        &ChartCompilationSignatures::kGetOrCreateArcGroup,
        &ChartCompilationSignatures::kRenderFactory,
        &ChartCompilationSignatures::kRenderArcTapCtor,
        &ChartCompilationSignatures::kArcMeshInit,
        &ChartCompilationSignatures::kArcMaterial,
        &ChartCompilationSignatures::kArcTapPosition,
        // LiveCatalogSignatures (13)
        &LiveCatalogSignatures::kAffPath,
        &LiveCatalogSignatures::kJacketPath,
        &LiveCatalogSignatures::kAudioPath,
        &LiveCatalogSignatures::kSongGetDifficulty,
        &LiveCatalogSignatures::kDiffUnlocked,
        &LiveCatalogSignatures::kSongUnlocked,
        &LiveCatalogSignatures::kPackOwned,
        &LiveCatalogSignatures::kPackOwnedByPtr,
        &LiveCatalogSignatures::kSongOwned,
        &LiveCatalogSignatures::kFavoriteClick,
        &LiveCatalogSignatures::kCellUpdate,
        &LiveCatalogSignatures::kListUpdate,
        &LiveCatalogSignatures::kListDestroy,
        // GameplayTimelineSignatures (3 inline)
        &GameplayTimelineSignatures::kClockUpdate,
        &GameplayTimelineSignatures::kGameRelaunch,
        &GameplayTimelineSignatures::kLogicChartCreate,
        // AdvancedInputSignatures (3)
        &AdvancedInputSignatures::kTouchMoveActive,
        &AdvancedInputSignatures::kContinuousUpdate,
        &AdvancedInputSignatures::kArcTapHitCheck,
        // CocosFactorySignatures (3 inline)
        &CocosFactorySignatures::kSettingsTabContent,
        &CocosFactorySignatures::kCSLoaderCreateNode,
        &CocosFactorySignatures::kAccelerometerOnSensorChanged,
        // HttpClientSignatures (2)
        &HttpClientSignatures::kSend,
        &HttpClientSignatures::kProcessResponse,
        // OnlineIsolationSignatures (15)
        &OnlineIsolationSignatures::kOnlineEligible,
        &OnlineIsolationSignatures::kResultSubmits[0],
        &OnlineIsolationSignatures::kResultSubmits[1],
        &OnlineIsolationSignatures::kResultSubmits[2],
        &OnlineIsolationSignatures::kResultSubmits[3],
        &OnlineIsolationSignatures::kResultSubmits[4],
        &OnlineIsolationSignatures::kResultSubmits[5],
        &OnlineIsolationSignatures::kResultSubmits[6],
        &OnlineIsolationSignatures::kCloudScores,
        &OnlineIsolationSignatures::kCloudClears,
        &OnlineIsolationSignatures::kResultBuilders[0],
        &OnlineIsolationSignatures::kResultBuilders[1],
        &OnlineIsolationSignatures::kResultBuilders[2],
        &OnlineIsolationSignatures::kResultBuilders[3],
        &OnlineIsolationSignatures::kResultBuilders[4],
        // NativeMenuSignatures (4)
        &NativeMenuSignatures::kSettingsCreate,
        &NativeMenuSignatures::kSettingsTabTitle,
        &NativeMenuSignatures::kSettingsPageAppend,
        &NativeMenuSignatures::kPauseOverlayCtor,
        // NotePipelineSignatures (5)
        &NotePipelineSignatures::kParseNoteDispatch,
        &NotePipelineSignatures::kLogicFactory,
        &NotePipelineSignatures::kRenderFactory,
        &NotePipelineSignatures::kTrackRenderPrepare,
        &NotePipelineSignatures::kTouchStart,
    };

    constexpr uint64_t kSimBase = 0x0000007A12000000ull;
    constexpr uint64_t kTrampPool = 0x0000007B40000000ull;
    for (size_t i = 0; i < kAllInlineHooks.size(); ++i) {
        const auto* entry = kAllInlineHooks[i];
        ARK_CHECK(entry != nullptr);
        auto verified = sig.verify_entry(*entry);
        ARK_CHECK(verified.has_value());

        const uint8_t* bytes = text->vaddr_to_ptr(*verified);
        ARK_CHECK(bytes != nullptr);
        // Guard against hooking <16-byte leaf/thunk functions (would corrupt adjacent function!)
        for (size_t k = 0; k < 3; ++k) {
            uint32_t insn = 0;
            std::memcpy(&insn, bytes + k * 4, 4);
            ARK_CHECK(!is_early_arm64_terminator(insn));
        }

        const auto tramp = Arm64TrampolineBuilder::build(
            kSimBase + *verified, bytes, kTrampPool + i * 256ull);
        ARK_CHECK(tramp.ok);
        ARK_CHECK(tramp.trampoline_code.size() <= Arm64TrampolineBuilder::kMaxTrampolineBytes);
    }

    // Verify RTTI vtables and slot bounds for core hooked classes (including PartnerSelectDialog & VNScript)
    RttiResolver rtti(elf);
    ARK_CHECK(rtti.build_index() > 800);

    auto check_rtti = [&](std::string_view name, size_t min_slots) {
        const auto* cls = rtti.find_class(name);
        ARK_CHECK(cls != nullptr);
        if (cls) {
            ARK_CHECK(cls->vfunc_count() >= min_slots);
        }
    };

    check_rtti(CoreTargetNames::kAppDelegate, AppDelegateSlots::kExpectedSlotCount);
    check_rtti(CoreTargetNames::kFileUtilsAndroid, FileUtilsSlots::kExpectedSlotCount);
    check_rtti(CoreTargetNames::kCocosDirector, DirectorSlots::kExpectedSlotCount);
    check_rtti(CoreTargetNames::kMainMenuScene, CocosNodeSlots::kExpectedSlotCount);
    check_rtti(CoreTargetNames::kSongSelectScene, SongSelectSeams::kSongSelectExpectedSlots);
    check_rtti(CoreTargetNames::kGameScene, GameplaySeams::kGameSceneExpectedSlots);
    check_rtti(CoreTargetNames::kSettingsLayerV2, CocosNodeSlots::kExpectedSlotCount);
    check_rtti(CoreTargetNames::kPartnerSelectDialog, CocosNodeSlots::kExpectedSlotCount);
    check_rtti(CoreTargetNames::kStorySceneV2, StorySeams::kStorySceneExpectedSlots);
    check_rtti(CoreTargetNames::kVNScene, StorySeams::kVNSceneExpectedSlots);
    check_rtti(CoreTargetNames::kVNScript, StorySeams::kVNScriptExpectedSlots);
    check_rtti(CoreTargetNames::kBackgroundCharacter, PartnerAbilitySeams::kBackgroundCharExpectedSlots);
    check_rtti(CoreTargetNames::kMoFileReader, 2);
    check_rtti(CoreTargetNames::kBinLocalizationManager, 4);
    check_rtti("DeformableSprite", CocosNodeSlots::kExpectedSlotCount);
    check_rtti("N7cocos2d6SpriteE", CocosNodeSlots::kExpectedSlotCount);
}

// -----------------------------------------------------------------------------
// Tier-2 Audit Test 2: Hot-Reload Zero-Leak & Teardown Contract Audit
// Mounts resources across runtime services for a mod, unregisters the mod, and
// verifies zero residual modals, tweens, anomaly policies, specialscenes, SFX
// resolvers, native menu pause buttons, or stale Lua callbacks — while verifying
// user-modified settings values persist across reload!
// -----------------------------------------------------------------------------
void test_tier2_hot_reload_zero_leak_audit() {
    using namespace ark::core;
    using namespace ark::runtime;

    const std::string mod_id = "audit.teardown_mod";

    VirtualFileSystem vfs;
    auto mock_ops = std::make_unique<MockNodeOps>();
    auto* raw_ops = mock_ops.get();
    CocosBridge ui(std::move(mock_ops));
    TweenEngine fx(ui);
    DummyBinaryImage dummy_img;
    RttiResolver dummy_rtti(dummy_img);
    WritableVTableHookBackend dummy_hooks;
    ark::core::NativeHookRegistry dummy_reg(&dummy_img, &dummy_hooks);
    TouchRouterService touch(dummy_rtti, dummy_reg, &ui);
    SettingsRegistry settings;
    NativeMenuService native_menu(&settings, &ui);
    FmodAudioService audio;
    OnlineSyncIsolator isolator;
    ChartCompilationService chart_pipe(&isolator);
    AdvancedInputService input_pipe(nullptr, &isolator);
    input_pipe.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
    chart_pipe.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
    AnomalyHookService anomaly(dummy_rtti, dummy_reg);
    SpecialSceneTimelineEngine specialscene;
    I18nThemeService i18n(&vfs);

    // 1. Register resources owned by mod_id across all services
    ARK_CHECK(vfs.mount_file(mod_id, 10, "img/audit.png", "/tmp/audit.png"));
    ARK_CHECK(vfs.resolve("img/audit.png").has_value());

    MockNode* scene_root = raw_ops->alloc_node("AuditScene");
    const ArkNodeHandle root = ui.register_scene_root(scene_root, "AuditScene");
    const ArkNodeHandle box = ui.create_sprite(mod_id, root, "img/audit.png");
    ARK_CHECK(box != kInvalidNodeHandle);

    const ArkTweenHandle tw = fx.fx_fade(box, 255, 0, 1.0f, EaseType::Linear, 0.0f);
    ARK_CHECK(tw != kInvalidTweenHandle);
    fx.tag_owner(tw, mod_id);
    ARK_CHECK(fx.active_count() == 1);

    // Push a mod-owned modal onto TouchRouter (previously caused permanent soft-lock on unload!)
    touch.push_modal("audit_modal", scene_root, mod_id);
    ARK_CHECK(touch.has_active_modal());

    // Register Settings item, mutate value, verify persistence across unregister_mod + re-register
    SettingItemSpec toggle_spec;
    toggle_spec.id = "audit.opt";
    toggle_spec.owner_mod_id = mod_id;
    toggle_spec.category = "mods";
    toggle_spec.title = "Audit Toggle";
    toggle_spec.type = SettingControlType::Toggle;
    toggle_spec.options = {"Off", "On"};
    toggle_spec.default_option = 0;
    ARK_CHECK(settings.register_item(toggle_spec));
    ARK_CHECK(settings.set_option("audit.opt", 1));
    ARK_CHECK(settings.get_option("audit.opt") == 1);

    SettingItemSpec slider_spec;
    slider_spec.id = "audit.slider";
    slider_spec.owner_mod_id = mod_id;
    slider_spec.category = "mods";
    slider_spec.title = "Audit Slider";
    slider_spec.type = SettingControlType::Slider;
    slider_spec.min_value = 0.0f;
    slider_spec.max_value = 10.0f;
    slider_spec.default_float = 1.0f;
    ARK_CHECK(settings.register_item(slider_spec));
    ARK_CHECK(settings.set_float("audit.slider", 7.5f));

    // Register Anomaly, SpecialScene, SFX resolver, PauseButton, I18n
    anomaly.set_policy("SpecialSceneGrievousLadyTrigger", AnomalyPolicy::Suppress, mod_id);
    SpecialSceneSpec sm;
    sm.song_id = "audit_song";
    sm.owner_mod_id = mod_id;
    SpecialSceneAction act_ev;
    act_ev.op = "hud_visible";
    act_ev.enabled = false;
    SpecialSceneEvent ev0;
    ev0.at_ms = 100;
    ev0.actions.push_back(act_ev);
    sm.events.push_back(std::move(ev0));
    ARK_CHECK(specialscene.register_scene(sm));
    ARK_CHECK(specialscene.find_scene("audit_song") != nullptr);

    const uint64_t sfx_h = audio.add_sfx_path_resolver(
        mod_id, [](std::string_view) -> std::optional<std::string> { return std::string("/tmp/x.ogg"); }, 10);
    ARK_CHECK(sfx_h != 0);
    ARK_CHECK(audio.resolve_sfx_path("file:///android_asset/songs/a/b.ogg") == "/tmp/x.ogg");

    const uint64_t pause_btn_h = native_menu.add_pause_button(
        mod_id, "audit.btn", "Audit", [](const std::string&) {});
    ARK_CHECK(pause_btn_h != 0);
    native_menu.on_pause_overlay_exit(nullptr); // Must cleanly clear active pause pointer

    ARK_CHECK(i18n.set_translation(mod_id, "en", "audit.key", "AuditVal"));
    ARK_CHECK(i18n.lookup("audit.key").value_or("") == "AuditVal");

    // 2. Unregister mod_id across every service
    vfs.unmount_mod(mod_id);
    fx.unregister_mod(mod_id);
    ui.remove_nodes_for_mod(mod_id);
    touch.unregister_mod(mod_id);
    settings.unregister_mod(mod_id);
    native_menu.unregister_mod(mod_id);
    audio.unregister_mod(mod_id);
    ARK_CHECK(anomaly.unregister_mod(mod_id) == 1);
    ARK_CHECK(specialscene.unregister_mod(mod_id) == 1);
    chart_pipe.unregister_mod(mod_id);
    input_pipe.unregister_mod(mod_id);
    i18n.unregister_mod(mod_id);

    // 3. Assert ZERO leaks across every service!
    ARK_CHECK(!vfs.resolve("img/audit.png").has_value());
    ARK_CHECK(fx.active_count() == 0);
    ARK_CHECK(!ui.is_valid(box));
    ARK_CHECK(!touch.has_active_modal()); // Modal popped cleanly!
    ARK_CHECK(audio.resolve_sfx_path("file:///android_asset/songs/a/b.ogg") == "file:///android_asset/songs/a/b.ogg");
    ARK_CHECK(specialscene.find_scene("audit_song") == nullptr);
    ARK_CHECK(!i18n.lookup("audit.key").has_value());
    ARK_CHECK(!native_menu.remove_pause_button(pause_btn_h)); // Already removed by unregister_mod!

    // 4. Re-register settings and verify user values persisted across hot-reload!
    ARK_CHECK(settings.register_item(toggle_spec));
    ARK_CHECK(settings.get_option("audit.opt") == 1);
    ARK_CHECK(settings.register_item(slider_spec));
    ARK_CHECK(settings.get_float("audit.slider").has_value() &&
              std::fabs(*settings.get_float("audit.slider") - 7.5f) < 1e-4f);

    // 5. Verify re-entrant unregister inside Lua dispatch_frame does not crash or call removed refs
    ModBus audit_bus;
    ark::tests::TestLuaBindings host_b;
    host_b.settings = &settings;
    host_b.mod_bus = &audit_bus;
    ark::tests::TestLuaHost lua(host_b);
    std::string err;
    ARK_CHECK(lua.execute_script("mod_a", 10, R"(
        _G.calls_a = 0
        _G.b_ticks = 0
        assert(ark.dispatch.register("mod_a:b_tick", function()
            _G.b_ticks = _G.b_ticks + 1
            return _G.b_ticks
        end))
        ark.events.on_frame(function() _G.calls_a = _G.calls_a + 1 end)
    )", &err));
    ARK_CHECK(lua.execute_script("mod_b", 20, R"(
        _G.calls_b = 0
        ark.events.on_frame(function()
            _G.calls_b = _G.calls_b + 1
            ark.dispatch.call("mod_a:b_tick", tostring(_G.calls_b))
        end)
    )", &err));
    lua.dispatch_frame(0.016f);
    ARK_CHECK(lua.execute_script("mod_b", 20, R"(
        assert(_G.calls_b == 1, "expected calls_b==1, got " .. tostring(_G.calls_b))
    )", &err));
    lua.remove_callbacks_for_mod("mod_b");
    lua.dispatch_frame(0.016f);
    ARK_CHECK(lua.execute_script("mod_a", 10, R"(
        assert(_G.calls_a == 2, "expected calls_a==2, got " .. tostring(_G.calls_a))
        assert(_G.b_ticks == 1, "expected b_ticks==1 after mod_b unload, got " .. tostring(_G.b_ticks))
    )", &err));
    // Re-executing mod_b after remove_callbacks_for_mod must get a fresh isolated _ENV.
    ARK_CHECK(lua.execute_script("mod_b", 20, R"(
        assert(_G.calls_b == nil, "expected wiped _ENV after unload")
    )", &err));

    // 6. Standalone partner extension (`ark_partners_ext`) zero-leak unload via C-ABI ModBus
    {
        namespace fs = std::filesystem;
        const fs::path tmp_p = fs::temp_directory_path() / "ark_tier2_partner_leak_audit";
        std::error_code ec;
        fs::remove_all(tmp_p, ec);
        fs::create_directories(tmp_p, ec);

        RuntimeHost host;
        ARK_CHECK(host.start(make_audit_runtime_cfg(tmp_p)).error.empty());
        ArkModApiExport exp{};
        ARK_CHECK(host.loader()->mod_bus().import_native_api(
            ARK_PARTNER_API_MOD_ID, ARK_PARTNER_API_NAME, ARK_PARTNER_API_VERSION, &exp));
        const auto* papi = static_cast<const ArkPartnerSkillAPI*>(exp.api_table);
        ARK_CHECK(papi != nullptr);

        ArkPartnerVisualOverride pov{};
        pov.official_partner_id = 0;
        pov.standing_art_path = "/tmp/p.png";
        ARK_CHECK(papi->register_override(mod_id.c_str(), &pov) != 0);
        ArkPartnerServiceStatus st{};
        papi->get_status(&st);
        ARK_CHECK(st.visual_overrides_count == 1);

        host.module_registry().notify_mod_unload(mod_id);
        papi->get_status(&st);
        ARK_CHECK(st.visual_overrides_count == 0);

        host.shutdown();
        fs::remove_all(tmp_p, ec);
    }
}

// -----------------------------------------------------------------------------
// Tier-2 Audit Test 3: Negative ABI, Fuzz & Sandbox Isolation Contracts
// Regression guards for every critical bug class discovered in the deep audit:
//  - GameStdString null long ptr OOB read
//  - SpecialSceneTimelineEngine::tick_song(0) INT32_MIN - 50 signed overflow UB
//  - TweenEngine NaN/Inf rejection
//  - SettingsRegistry NaN / inverted min>max rejection
//  - GraphicsMediaService non-Sprite quad vertices rejection (prevents heap overflow)
//  - AdvancedInputService & ChartCompilationService sandbox enforcement + NOT SAVED latch
//  - PartnerSkillService pause skip & offline gating
//  - PlatformBridge Lua namespace & path confinement
//  - StoryService skip_segment + persisted list_vars merge
// -----------------------------------------------------------------------------
namespace {
std::string resolve_audit_repo_file(const std::string& rel) {
    if (std::filesystem::exists(rel)) return rel;
    const std::string up = "../" + rel;
    return std::filesystem::exists(up) ? up : rel;
}
} // namespace

void test_tier2_negative_abi_and_service_guards() {
    using namespace ark::bindings;
    using namespace ark::core;
    using namespace ark::runtime;

    // 1. GameStdString with long bit set & null ptr must return size 0 & empty view (no crash/OOB!)
    {
        GameStdString corrupt_long{};
        corrupt_long.l.cap_flag = 0x101u; // bit 0 set => is_long() == true
        corrupt_long.l.size = 42u;
        corrupt_long.l.ptr = nullptr;
        ARK_CHECK(corrupt_long.is_long());
        ARK_CHECK(corrupt_long.size() == 0);
        ARK_CHECK(corrupt_long.view().empty());
    }

    // 2. SpecialSceneTimelineEngine::tick_song(0) right after begin_song() must fire time=0 event without UB
    {
        SpecialSceneTimelineEngine engine;
        int fired = 0;
        engine.set_action_dispatcher([&](std::string_view, const SpecialSceneAction&) { ++fired; });
        SpecialSceneSpec m;
        m.song_id = "ub_test";
        m.owner_mod_id = "audit.ss";
        SpecialSceneAction a0; a0.op = "hud_visible"; a0.enabled = false;
        SpecialSceneAction a1; a1.op = "hud_visible"; a1.enabled = true;
        SpecialSceneEvent e0; e0.at_ms = 0;   e0.actions.push_back(a0);
        SpecialSceneEvent e1; e1.at_ms = 500; e1.actions.push_back(a1);
        m.events.push_back(std::move(e0));
        m.events.push_back(std::move(e1));
        ARK_CHECK(engine.register_scene(m));
        ARK_CHECK(engine.begin_song("ub_test"));
        ARK_CHECK(engine.tick_song(0) == 1);
        ARK_CHECK(fired == 1);
        ARK_CHECK(engine.tick_song(600) == 1);
        ARK_CHECK(fired == 2);
    }

    // 3. TweenEngine must reject NaN / Inf / invalid params cleanly
    {
        auto ops = std::make_unique<MockNodeOps>();
        MockNode* scene_root = ops->alloc_node("TweenScene");
        CocosBridge ui(std::move(ops));
        TweenEngine fx(ui);
        const ArkNodeHandle root = ui.register_scene_root(scene_root, "TweenScene");
        const ArkNodeHandle node = ui.create_sprite("audit", root, "img/t.png");
        const float nan = std::numeric_limits<float>::quiet_NaN();
        const float inf = std::numeric_limits<float>::infinity();
        ARK_CHECK(fx.fx_move(node, nan, 0.0f, 0.5f) == kInvalidTweenHandle);
        ARK_CHECK(fx.fx_scale(node, inf, 1.0f, 0.5f) == kInvalidTweenHandle);
        ARK_CHECK(fx.fx_fade(node, 0, 255, nan) == kInvalidTweenHandle);
        fx.tick(nan);
        fx.tick(inf);
        ARK_CHECK(fx.active_count() == 0);
    }

    // 4. SettingsRegistry must sanitize inverted slider bounds & reject NaN set_float
    {
        SettingsRegistry reg;
        SettingItemSpec s;
        s.id = "audit.bad_slider";
        s.owner_mod_id = "audit";
        s.category = "mods";
        s.title = "Bad Slider";
        s.type = SettingControlType::Slider;
        s.min_value = 10.0f;
        s.max_value = 2.0f; // inverted!
        s.default_float = std::numeric_limits<float>::quiet_NaN();
        ARK_CHECK(reg.register_item(s));
        auto val = reg.get_float("audit.bad_slider");
        ARK_CHECK(val.has_value() && std::isfinite(*val));
        ARK_CHECK(!reg.set_float("audit.bad_slider", std::numeric_limits<float>::quiet_NaN()));
        ARK_CHECK(!reg.set_float("audit.bad_slider", std::numeric_limits<float>::infinity()));
    }

    // 5. GraphicsMediaService must reject set_sprite_quad_vertices on non-Sprite nodes (prevents 96B heap overflow)
    {
        auto ops = std::make_unique<MockNodeOps>();
        MockNode* scene_root = ops->alloc_node("GfxScene");
        CocosBridge ui(std::move(ops));
        GraphicsMediaService gfx(&ui);
        const ArkNodeHandle root = ui.register_scene_root(scene_root, "GfxScene");
        const ArkNodeHandle plain_node = ui.create_sprite("audit", root, "img/t.png");
        ArkQuadVertex3D verts[4]{};
        ARK_CHECK(!gfx.set_sprite_quad_vertices(ui.raw_node_of(plain_node), verts));
        ARK_CHECK(!gfx.get_sprite_quad_vertices(ui.raw_node_of(plain_node), verts));
    }

    // 6. AdvancedInputService & ChartCompilationService sandbox enforcement + NOT SAVED latch
    {
        OnlineSyncIsolator iso;
        AdvancedInputService inp(nullptr, &iso);
        // Default sandbox is STANDARD -> mutations must be blocked and NOT latch
        int dummy_note = 0;
        auto eval = [](int32_t, ArkDynamicAreaBounds&) -> bool { return false; };
        ARK_CHECK(inp.register_lua_dynamic_area("audit", &dummy_note, eval) == 0);
        ARK_CHECK(!inp.set_arctap_horizontal_span("audit", &dummy_note, 0.0f, 50.0f));
        ARK_CHECK(!iso.is_force_not_saved());

        // Switching to OFFLINE allows mutations and latches NOT SAVED
        inp.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
        ARK_CHECK(inp.register_lua_dynamic_area("audit", &dummy_note, eval) != 0);
        ARK_CHECK(iso.is_force_not_saved());
    }

    // 7. PlatformBridge Lua namespace isolation & path confinement
    {
        files::ScopedTempDir tmp_root("ark_tier2_platform_audit");
        std::error_code ec;
        const std::filesystem::path store_root = tmp_root / "store";
        const std::filesystem::path staging_root = tmp_root / "staging";
        std::filesystem::create_directories(store_root, ec);
        std::filesystem::create_directories(staging_root / "tmp_1", ec);

        PlatformBridgeService pb(store_root.string(), staging_root.string());
        ark::tests::TestLuaBindings b;
        b.platform_bridge = &pb;
        ark::tests::TestLuaHost lua(b);
        lua.set_mod_capabilities("mod.a", ARK_CAP_FILE_IMPORT);
        std::string err;
        ARK_CHECK(lua.execute_script("mod.a", 10, R"(
            local list, e1 = ark.platform.store_list("mod.b")
            assert(list == nil and e1 ~= nil, "expected cross-namespace store_list rejection")
            local ok, e2 = ark.platform.store_delete("mod.b", "item1")
            assert(ok == false and e2 ~= nil, "expected cross-namespace store_delete rejection")
            local zok, e3 = ark.platform.extract_zip_secure("/etc/passwd", "/tmp/escape_dir")
            assert(zok == false and e3 ~= nil, "expected extract_zip_secure path escape rejection")
            local h, e4 = ark.platform.sha256_file("/etc/passwd")
            assert(h == nil and e4 ~= nil, "expected sha256_file path escape rejection")
            local own = ark.platform.store_list("mod.a")
            assert(type(own) == "table", "expected own namespace store_list success")
        )", &err));
    }
}

void test_tier2_extension_sandbox_and_boot_ordering() {
    using namespace ark::core;
    using namespace ark::runtime;
    namespace fs = std::filesystem;

    // 1. Standalone ark_partners_ext skips ticks after exit & honors offline sandbox
    {
        files::ScopedTempDir tmp("ark_tier2_partner_tick_audit");
        RuntimeHost host;
        ARK_CHECK(host.start(make_audit_runtime_cfg(tmp)).error.empty());
        ArkModApiExport exp{};
        ARK_CHECK(host.loader()->mod_bus().import_native_api(
            ARK_PARTNER_API_MOD_ID, ARK_PARTNER_API_NAME, ARK_PARTNER_API_VERSION, &exp));
        const auto* papi = static_cast<const ArkPartnerSkillAPI*>(exp.api_table);
        ARK_CHECK(papi != nullptr);

        host.module_registry().notify_sandbox_changed(ARK_SANDBOX_OFFLINE);
        host.lua_host()->set_sandbox_mode(ARK_SANDBOX_OFFLINE);
        host.loader()->set_sandbox_mode(ARK_SANDBOX_OFFLINE);

        int ticks = 0;
        ArkCustomSkillSpec sk{};
        sk.id = "audit.skill";
        sk.name = "Audit Skill";
        sk.initial_hp = 50.0f;
        sk.max_hp = 100.0f;
        auto on_tick_cb = [](float, const ArkSkillTickState*, ArkSkillDecision* dec, void* ud) {
            ++(*static_cast<int*>(ud));
            if (dec) dec->hp_delta = -10.0f;
        };
        ARK_CHECK(papi->register_skill("audit", &sk, nullptr, on_tick_cb, &ticks) != 0);
        ARK_CHECK(papi->set_active_skill("audit.skill") != 0);

        host.module_registry().events().publish(SceneEnterEvent{
            RuntimeSceneEvent{"GameScene", nullptr, kInvalidNodeHandle, true}});
        host.module_registry().notify_frame_tick(0.5f);
        ARK_CHECK(ticks == 1);
        host.module_registry().events().publish(SceneExitEvent{
            RuntimeSceneEvent{"GameScene", nullptr, kInvalidNodeHandle, true}});
        host.module_registry().notify_frame_tick(0.5f);
        ARK_CHECK(ticks == 1);
        host.shutdown();
    }

    // 2. Standalone ark_story_ext skip_segment hook + persisted list_vars merge
    {
        files::ScopedTempDir tmp_dir("ark_tier2_story_audit");
        std::error_code ec;
        fs::create_directories(tmp_dir / "mod_data", ec);
        {
            ModStorageService pre_storage((tmp_dir / "mod_data").generic_string());
            ARK_CHECK(pre_storage.set_string("ark.story_vars", "persisted_flag", "yes"));
            ARK_CHECK(pre_storage.save_mod("ark.story_vars"));
        }

        RuntimeHost host;
        ARK_CHECK(host.start(make_audit_runtime_cfg(tmp_dir)).error.empty());
        auto* lua = host.lua_host();
        lua->set_mod_capabilities("audit.story", ARK_CAP_STORY_SCRIPT);
        std::string err;
        ARK_CHECK(lua->execute_script("audit.story", 10, R"LUA(
            assert(ark.story.get_var("persisted_flag") == "yes", "expected persisted_flag from storage")
            assert(ark.story.register_route({ id = "audit_route", title = "Audit" }))
            assert(ark.story.register_act({ id = "audit_act", route_id = "audit_route", title = "Act 1" }))
            assert(ark.story.register_entry({
                id = "audit_entry", act_id = "audit_act", title = "Entry",
                script = "A: Skip me\nB: Keep me\n"
            }))
            local h = ark.hooks.modify("ark:story.script", function(ctx)
                if ctx.segment_index == 0 then ctx.skip_segment = true end
            end, 10)
            assert(h and h ~= 0)
            assert(ark.story.start_entry("audit_entry"))
            local pb = ark.story.get_playback_state()
            assert(pb and pb.active and pb.segment_index == 1 and pb.text == "Keep me")
        )LUA", &err));
        host.shutdown();
    }

    // 3. Standalone ark_modes_ext fail-closed sandbox, fuzz & teardown
    {
        files::ScopedTempDir tmp_dir("ark_tier2_modes_audit");
        RuntimeHost host;
        ARK_CHECK(host.start(make_audit_runtime_cfg(tmp_dir)).error.empty());
        ArkModApiExport exp{};
        ARK_CHECK(host.loader()->mod_bus().import_native_api(
            ARK_MODES_API_MOD_ID, ARK_MODES_API_NAME, ARK_MODES_API_VERSION, &exp));
        const auto* mapi = static_cast<const ArkModesAPI*>(exp.api_table);
        ARK_CHECK(mapi != nullptr);

        auto* lua = host.lua_host();
        lua->set_mod_capabilities("audit.modes", ARK_CAP_TIMELINE_CONTROL | ARK_CAP_HUD_OVERLAY);
        std::string err;
        ARK_CHECK(!mapi->set_modifier_enabled("ark:autoplay", true, false));
        ARK_CHECK(lua->execute_script("audit.modes", 10, R"LUA(
            assert(ark.modes.register_course({
                id = "audit:course_1", title = "Audit Course",
                stages = { { song_id = "song_x", difficulty = 2 } }
            }))
            assert(not ark.modes.start_course("audit:course_1", { seed = 1, auto_launch = false }))
            assert(not ark.modes.set_modifier_config("ark:sudden_plus", "ratio", "inf"))
        )LUA", &err));
        ARK_CHECK(mapi->course_count() == 1);
        host.module_registry().notify_mod_unload("audit.modes");
        ARK_CHECK(mapi->course_count() == 0);
        host.shutdown();
    }

    // 4. Boot ordering: HotReloadManager propagates ARK_SANDBOX_OFFLINE before running Lua scripts
    {
        files::ScopedTempDir tmp("ark_audit_boot_sandbox");
        files::write_text_file(tmp / "mods" / "audit.offline_boot" / "mod.json",
            R"({"id":"audit.offline_boot","name":"Boot","version":"1.0.0","entry_script":"main.lua","capabilities":["timeline_control","net_route"]})");
        files::write_text_file(tmp / "mods" / "audit.offline_boot" / "main.lua",
            "assert(ark.get_sandbox_mode() == 'offline')\n"
            "assert(ark.world.register_chapter({ id = 'c1', title = 'C' }))\n"
            "assert(ark.world.register_map({ id = 'm1', chapter_id = 'c1', title = 'M', steps = {{ required_steps = 5 }} }))\n"
            "assert(ark.world.reset_progress('m1'))\n"
            "assert(ark.net.register_mock({ endpoint = 'ep', method = 'GET', path = '/ok' }, { status = 200, body = 'hi' }))\n"
            "local rid = assert(ark.net.request({ endpoint = 'ep', method = 'GET', path = '/ok' }))\n"
            "local resp = assert(ark.net.poll(rid))\n"
            "assert(resp.status == 200 and resp.body == 'hi')\n");
        files::write_text_file(tmp / "net_endpoints.cfg", "network_mode offline\n");
        RuntimeHost host;
        const auto summary = host.start(make_audit_runtime_cfg(tmp));
        ARK_CHECK(summary.error.empty() && summary.reload.loaded == 1 &&
                  summary.reload.quarantined == 0 && summary.reload.effective_sandbox == ARK_SANDBOX_OFFLINE);
        host.shutdown();
    }
}

void test_tier2_private_settings_and_zip_archive_security() {
    using namespace ark::core;
    using namespace ark::runtime;

    // Per-mod private settings (`ark.mod_settings`), archive importer security & blank sandbox fail-closed guards
    {
        namespace fs = std::filesystem;
        SettingsRegistry reg;
        auto ops = std::make_unique<MockNodeOps>();
        MockNode* scene_node = ops->alloc_node("MainMenuScene");
        CocosBridge ui(std::move(ops));
        const ArkNodeHandle root = ui.register_scene_root(scene_node, "MainMenuScene");
        DummyBinaryImage img;
        RttiResolver rtti(img);
        WritableVTableHookBackend hooks;
        ark::core::NativeHookRegistry hook_reg(&img, &hooks);
        TouchRouterService touch(rtti, hook_reg, &ui);
        SettingsUiInjector injector(reg, ui, &touch);
        GameplayContext gctx(&ui, nullptr);

        ark::tests::TestLuaBindings sb;
        sb.ui = &ui;
        sb.touch = &touch;
        sb.settings = &reg;
        sb.settings_ui = &injector;
        sb.gameplay = &gctx;
        ark::tests::TestLuaHost lua(std::move(sb));

        std::string err;
        ARK_CHECK(lua.execute_script("audit.priv", 10, R"(
            assert(ark.settings.add_category("c1", "Cat 1", 10))
            assert(ark.settings.add_toggle("t1", "c1", "T1", "", { "Off", "On" }, 0))
            assert(ark.settings.add_slider("s1", "c1", "S1", "", 10.0, 2.0, 0/0))
            local sv = ark.settings.get_float("s1")
            assert(sv ~= nil and sv == sv and sv >= 2.0 and sv <= 10.0)
            assert(ark.settings.set_float("s1", 0/0) == false)
            assert(ark.settings.set_float("s1", math.huge) == false)
            assert(ark.settings.set_float("s1", 6.5) == true)
            assert(ark.settings.set_option("t1", 1) == true)
            -- Strict LUA_TSTRING guard: numeric 2nd/3rd arg must NOT coerce to mod_id "123"
            assert(ark.settings.get_option("t1", 123) == 1)
            assert(ark.settings.add_action("a1", "c1", "Act", "", function() end, 999) == true)
            local items = ark.settings.list_items()
            for _, it in ipairs(items) do
                if it.id == "a1" then assert(#it.options == 0) end
            end
            -- off_change removes listener cleanly
            local hits = 0
            local sub = ark.settings.on_change("t1", function() hits = hits + 1 end)
            assert(sub > 0)
            assert(ark.settings.set_option("t1", 0))
            assert(hits == 1)
            assert(ark.settings.off_change(sub))
            assert(ark.settings.set_option("t1", 1))
            assert(hits == 1)
            -- Blank sandbox & exit_sandbox fail closed in STANDARD sandbox / non-blank state
            assert(ark.game.set_blank_sandbox(true) == false)
            assert(ark.game.exit_sandbox() == false)
        )", &err));

        // Open private config modal -> unregister_mod must close modal, pop TouchRouter modal,
        // and preserve persisted values across hot-reload re-registration!
        ARK_CHECK(injector.open_mod_config("audit.priv", root, "Audit Priv"));
        ARK_CHECK(injector.is_mod_config_open() && touch.has_active_modal());
        injector.unregister_mod("audit.priv");
        reg.unregister_mod("audit.priv");
        ARK_CHECK(!injector.is_mod_config_open() && !touch.has_active_modal());
        ARK_CHECK(!reg.has_mod_config("audit.priv"));

        SettingItemSpec re_t;
        re_t.id = "t1"; re_t.owner_mod_id = "audit.priv"; re_t.category = "c1";
        re_t.title = "T1"; re_t.type = SettingControlType::Toggle;
        re_t.options = {"Off", "On"}; re_t.default_option = 0;
        ARK_CHECK(reg.register_mod_item(re_t));
        ARK_CHECK(reg.get_mod_option("audit.priv", "t1") == 1);

        SettingItemSpec re_s;
        re_s.id = "s1"; re_s.owner_mod_id = "audit.priv"; re_s.category = "c1";
        re_s.title = "S1"; re_s.type = SettingControlType::Slider;
        re_s.min_value = 2.0f; re_s.max_value = 10.0f; re_s.default_float = 2.0f;
        ARK_CHECK(reg.register_mod_item(re_s));
        ARK_CHECK(std::fabs(reg.get_mod_float("audit.priv", "s1").value_or(0.0f) - 6.5f) < 1e-3f);

        // Archive importer security: reject path traversal & ELF magic inside ZIP
        const fs::path tmp_zip = fs::temp_directory_path() / "ark_audit_zip_security";
        std::error_code zec;
        fs::remove_all(tmp_zip, zec);
        fs::create_directories(tmp_zip / "mods", zec);
        auto make_stored_zip = [](const fs::path& dst, const std::vector<std::pair<std::string, std::string>>& ents) {
            auto put16 = [](std::string& s, uint16_t v) {
                s.push_back(static_cast<char>(v & 0xFFu)); s.push_back(static_cast<char>((v >> 8) & 0xFFu));
            };
            auto put32 = [](std::string& s, uint32_t v) {
                for (int k = 0; k < 4; ++k) s.push_back(static_cast<char>((v >> (k * 8)) & 0xFFu));
            };
            auto crc32 = [](const std::string& d) {
                uint32_t c = 0xFFFFFFFFu;
                for (unsigned char b : d) {
                    c ^= b;
                    for (int i = 0; i < 8; ++i) c = (c & 1u) ? ((c >> 1) ^ 0xEDB88320u) : (c >> 1);
                }
                return ~c;
            };
            std::string buf;
            struct Cd { std::string n; uint32_t c, sz, off; };
            std::vector<Cd> cds;
            for (const auto& [n, d] : ents) {
                const uint32_t off = static_cast<uint32_t>(buf.size());
                const uint32_t c = crc32(d);
                const uint32_t sz = static_cast<uint32_t>(d.size());
                put32(buf, 0x04034B50u); put16(buf, 20); put16(buf, 0); put16(buf, 0);
                put16(buf, 0); put16(buf, 0); put32(buf, c); put32(buf, sz); put32(buf, sz);
                put16(buf, static_cast<uint16_t>(n.size())); put16(buf, 0);
                buf.append(n); buf.append(d);
                cds.push_back({n, c, sz, off});
            }
            const uint32_t cd_off = static_cast<uint32_t>(buf.size());
            for (const auto& e : cds) {
                put32(buf, 0x02014B50u); put16(buf, 20); put16(buf, 20); put16(buf, 0); put16(buf, 0);
                put16(buf, 0); put16(buf, 0); put32(buf, e.c); put32(buf, e.sz); put32(buf, e.sz);
                put16(buf, static_cast<uint16_t>(e.n.size())); put16(buf, 0); put16(buf, 0);
                put16(buf, 0); put16(buf, 0); put32(buf, 0); put32(buf, e.off);
                buf.append(e.n);
            }
            const uint32_t cd_sz = static_cast<uint32_t>(buf.size()) - cd_off;
            put32(buf, 0x06054B50u); put16(buf, 0); put16(buf, 0);
            put16(buf, static_cast<uint16_t>(cds.size())); put16(buf, static_cast<uint16_t>(cds.size()));
            put32(buf, cd_sz); put32(buf, cd_off); put16(buf, 0);
            std::ofstream ofs(dst, std::ios::binary | std::ios::trunc);
            ofs.write(buf.data(), static_cast<std::streamsize>(buf.size()));
        };
        HotReloadConfig hrc;
        hrc.mods_root_dir = (tmp_zip / "mods").generic_string();
        hrc.import_dir = (tmp_zip / "import").generic_string();
        hrc.state_file_path = (tmp_zip / "mods_state.dat").generic_string();
        HotReloadManager mgr(std::move(hrc));

        const fs::path trav_zip = tmp_zip / "trav.zip";
        make_stored_zip(trav_zip, {
            {"../escape.txt", "boom"},
            {"mod.json", R"({"id":"bad.trav","name":"T","version":"1.0.0","entry_script":"main.lua"})"},
            {"main.lua", ""},
        });
        const auto rt = mgr.import_mod_archive(trav_zip.generic_string());
        ARK_CHECK(rt.imported_count == 0 && !rt.error.empty());

        const fs::path elf_zip = tmp_zip / "elf.zip";
        make_stored_zip(elf_zip, {
            {"mod.json", R"({"id":"bad.elf","name":"E","version":"1.0.0","entry_script":"main.lua"})"},
            {"main.lua", ""},
            {"payload.bin", std::string("\x7f""ELF\x02\x01\x01\x00", 8)},
        });
        const auto re = mgr.import_mod_archive(elf_zip.generic_string());
        ARK_CHECK(re.imported_count == 0 && !re.error.empty());

        ui.cleanup_scene(scene_node, false);
        fs::remove_all(tmp_zip, zec);
    }
}

// -----------------------------------------------------------------------------
// Tier-2 Regression Lock:
//  1) ark.ext_notes longnote judgement schema (25/50/100/120ms) + noinput active check
//  2) ark.arctap_spans 0x8B9078 probe_x scaling (+0x110==0) + NoteHitbox/enwidencamera sync
//  3) Extended chart rules (scenecontrol/camera/arc colors/+0x110) & Lua Mod
//  4) Story progress locked-entry filter gates (0x7BFB9C/0x126C370/0x128B5C4) & Lua Mod
//  5) Community backend URL router (HttpClient::send prefix rewrite, .lowiro.com guard) & Lua Mod
// -----------------------------------------------------------------------------
void test_longnote_judgement_and_extended_chart_rules() {
    using namespace ark::bindings;
    using namespace ark::core;
    using namespace ark::runtime;

    // 1. ark.ext_notes longnote custom judgement & windows
    {
        auto ops = std::make_unique<MockNodeOps>();
        CocosBridge ui(std::move(ops));
        OnlineSyncIsolator iso;
        NotePipelineService notes;
        ChartCompilationService chart(&iso);
        GameplayContext gctx(&ui, &iso);
        AdvancedInputService input(&gctx, &iso);
        gctx.bind_note_pipeline(&notes);
        gctx.bind_chart_pipeline(&chart);
        gctx.bind_input_delegate(&input);
        input.bind_chart_pipeline(&chart);
        SettingsRegistry settings;
        ark::tests::TestLuaBindings sb{};
        sb.ui = &ui;
        sb.notes = &notes;
        sb.chart_pipeline = &chart;
        sb.input_pipeline = &input;
        sb.gameplay = &gctx;
        sb.settings = &settings;
        ark::tests::TestLuaHost lua(sb);
        lua.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
        chart.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
        gctx.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
        input.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
        lua.set_mod_capabilities("ark.ext_notes", ARK_CAP_CUSTOM_CHART | ARK_CAP_VFS_OVERLAY);

        const std::string ext_src = files::read_text_file(resolve_audit_repo_file("tests/fixtures/mods/legacy_20261016/ark.ext_notes/main.lua"));
        ARK_CHECK(!ext_src.empty());
        std::string err;
        ARK_CHECK(lua.execute_script("ark.ext_notes", 50, ext_src, &err));

        alignas(16) std::array<uint8_t, 0x100> fake_ln{};
        const int32_t note_t = 1000;
        std::memcpy(fake_ln.data() + GameplaySeams::kLogicNoteStartTimeMsOffset, &note_t, sizeof(note_t));
        std::memcpy(fake_ln.data() + GameplaySeams::kLogicNoteEndTimeMsOffset, &note_t, sizeof(note_t));
        fake_ln[GameplaySeams::kLogicNoteActiveFlagOffset] = 1;

        CustomNoteMetadata meta{};
        meta.owner_mod_id = "ark.ext_notes";
        meta.type_keyword = "longnote";
        meta.custom_type = "longnote";
        meta.timing_ms = note_t;
        meta.hitbox = NoteHitbox{NoteHitboxPlane::GroundXZ, -425.0f, 850.0f, -500.0f, 500.0f, 0.0f};
        notes.attach_logic_note(fake_ln.data(), meta);

        const auto win = notes.judgement_window_for_note(fake_ln.data());
        ARK_CHECK(win.has_value() && win->early_ms == 120 && win->late_ms == 120);

        auto d0 = notes.evaluate_custom_judgement(fake_ln.data(), StockNoteKind::Tap, 1000, 0, 0, 0, 0);
        ARK_CHECK(d0.has_value() && d0->judge_type == 0 && d0->early_late == 0 && d0->consume_touch);
        auto d1 = notes.evaluate_custom_judgement(fake_ln.data(), StockNoteKind::Tap, 975, 0, 0, 0, 0);
        ARK_CHECK(d1.has_value() && d1->judge_type == 0 && d1->early_late == 1 && d1->consume_touch);
        auto d2 = notes.evaluate_custom_judgement(fake_ln.data(), StockNoteKind::Tap, 1045, 0, 0, 0, 0);
        ARK_CHECK(d2.has_value() && d2->judge_type == 1 && d2->early_late == 2 && d2->consume_touch);
        auto d3 = notes.evaluate_custom_judgement(fake_ln.data(), StockNoteKind::Tap, 905, 0, 0, 0, 0);
        ARK_CHECK(d3.has_value() && d3->judge_type == 2 && d3->early_late == 1 && d3->consume_touch);
        auto d4 = notes.evaluate_custom_judgement(fake_ln.data(), StockNoteKind::Tap, 885, 0, 0, 0, 0);
        ARK_CHECK(d4.has_value() && d4->judge_type == 3 && d4->early_late == 1 && d4->consume_touch);
        auto d5 = notes.evaluate_custom_judgement(fake_ln.data(), StockNoteKind::Tap, 1121, 0, 0, 0, 0);
        ARK_CHECK(!d5.has_value());
    }

    // 2. Extended Chart Rules & Lua Mod
    {
        OnlineSyncIsolator iso;
        ChartCompilationService chart(&iso);
        SettingsRegistry settings;
        ark::tests::TestLuaBindings sb{};
        sb.chart_pipeline = &chart;
        sb.settings = &settings;
        ark::tests::TestLuaHost lua(sb);
        lua.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
        chart.set_sandbox_mode(ARK_SANDBOX_STANDARD);

        ARK_CHECK(!chart.set_extended_chart_rules("mod.a", {true, true, true, true}));
        ExtendedChartRulesConfig cfg{false, false, true, true};
        ARK_CHECK(chart.set_extended_chart_rules("mod.a", cfg));
        ARK_CHECK(!chart.active_extended_chart_rules().any());

        chart.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
        const auto active = chart.active_extended_chart_rules();
        ARK_CHECK(!active.all_scenecontrol && !active.all_camera && active.extended_arc_colors && active.extended_arc_rules);

        std::vector<uint8_t> fake_chart(0x140, 0);
        chart.dispatch_logic_post_build(fake_chart.data(), nullptr, 0);
        ARK_CHECK(fake_chart[GameplaySeams::kLogicChartSkyInputFlipOffset] == 1);
        ARK_CHECK(iso.is_force_not_saved());

        ARK_CHECK(chart.unregister_mod("mod.a") >= 1);
        ARK_CHECK(!chart.active_extended_chart_rules().any());

        lua.set_mod_capabilities("ark.extended_chart_rules", ARK_CAP_CUSTOM_CHART);
        const std::string src = files::read_text_file(resolve_audit_repo_file("tests/fixtures/mods/ark.extended_chart_rules/main.lua"));
        ARK_CHECK(!src.empty());
        std::string err;
        ARK_CHECK(lua.execute_script("ark.extended_chart_rules", 50, R"(
            local s = ark.chart_pipeline.status()
            assert(s.aff_parse_hooked == false and s.ast_parse_hooked == false)
            assert(s.arc_material_hooked == false and s.arc_mesh_hooked == false)
            assert(s.scene_control_gate_available == false and s.camera_control_gate_available == false)
            assert(s.authored_arctap_gate_available == false)
        )", &err));
        lua.set_mod_experimental_apis("mod.source", true);
        lua.set_mod_capabilities("mod.source", ARK_CAP_CUSTOM_CHART);
        ARK_CHECK(lua.execute_script("mod.source", 1, R"(
            local previous = 0
            assert(ark.chart_pipeline.on_aff_preprocess(function(text, ctx)
                assert(ctx.origin == "native_parse" and ctx.pass_id > previous)
                assert(ctx.song_id == nil and ctx.scene_generation == nil and ctx.difficulty == nil)
                previous = ctx.pass_id
                return text .. tostring(ctx.parse_mode)
            end) > 0)
        )", &err));
        for (uint32_t mode : {0u, 1u}) {
            std::string result;
            ARK_CHECK(chart.run_aff_preprocessors("input", result, {.origin="native_parse", .parse_mode=mode}));
            ARK_CHECK(result == "input" + std::to_string(mode));
        }
        ARK_CHECK(chart.unregister_mod("mod.source") == 1);
        ARK_CHECK(lua.execute_script("ark.extended_chart_rules", 50, src, &err));
        ARK_CHECK(!chart.active_extended_chart_rules().any());
        ARK_CHECK(!chart.is_extended_ast_mode_active());
    }
}

void test_arctap_probe_x_and_enwiden_hitbox_sync() {
    using namespace ark::bindings;
    using namespace ark::core;
    using namespace ark::runtime;

    // ark.arctap_spans 0x8B9078 probe_x math & NoteHitbox / enwidencamera sync
    {
        const float hw_wide = AdvancedInputService::authored_arctap_half_width(850.0f, 1.0f);
        const float hw_narrow = AdvancedInputService::authored_arctap_half_width(170.0f, 1.0f);
        ARK_CHECK(std::fabs(hw_wide - 493.0f) < 0.01f);
        ARK_CHECK(std::fabs(hw_narrow - 170.0f) < 0.01f);
        ARK_CHECK(std::fabs(AdvancedInputService::authored_arctap_half_width(850.0f, 2.0f) - 986.0f) < 0.01f);

        const float pad_wide = 850.0f * (212.0f / 446.25f);
        const float pad_narrow = 170.0f * (212.0f / 446.25f);
        const float target_x = 100.0f;
        // When +0x110 == 0, native 0x8B9078 checks |synth_x - target_x| < 302 * cam_scale.
        const float hit_wide = AdvancedInputService::authored_arctap_probe_x(target_x + 480.0f, target_x, pad_wide, false);
        const float miss_wide = AdvancedInputService::authored_arctap_probe_x(target_x + 500.0f, target_x, pad_wide, false);
        ARK_CHECK(std::fabs(hit_wide - target_x) < 302.0f);
        ARK_CHECK(std::fabs(miss_wide - target_x) > 302.0f);

        // Narrowed ArcTap (< stock 446.25px) rejects touches outside 170px even though < 302px!
        const float hit_narrow = AdvancedInputService::authored_arctap_probe_x(target_x + 165.0f, target_x, pad_narrow, false);
        const float miss_narrow = AdvancedInputService::authored_arctap_probe_x(target_x + 180.0f, target_x, pad_narrow, false);
        ARK_CHECK(std::fabs(hit_narrow - target_x) < 302.0f);
        ARK_CHECK(std::fabs(miss_narrow - target_x) > 302.0f);

        // Camera scale 1.5x cancels identically!
        const float hit_cam = AdvancedInputService::authored_arctap_probe_x(target_x + 730.0f, target_x, pad_wide, false);
        const float miss_cam = AdvancedInputService::authored_arctap_probe_x(target_x + 750.0f, target_x, pad_wide, false);
        ARK_CHECK(std::fabs(hit_cam - target_x) < 302.0f * 1.5f);
        ARK_CHECK(std::fabs(miss_cam - target_x) > 302.0f * 1.5f);

        // When +0x110 != 0, native already honors `pad`, so probe_x passes touch_x untouched.
        ARK_CHECK(AdvancedInputService::authored_arctap_probe_x(target_x + 480.0f, target_x, pad_wide, true) ==
                  target_x + 480.0f);

        // Verify GameplayContext::query_active_notes reflects authored ArcTap width & enwidencamera
        auto ops = std::make_unique<MockNodeOps>();
        CocosBridge ui(std::move(ops));
        OnlineSyncIsolator iso;
        ChartCompilationService chart(&iso);
        chart.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
        GameplayContext gctx(&ui, &iso);
        gctx.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
        gctx.bind_chart_pipeline(&chart);

        using G = GameplaySeams;
        std::vector<uint8_t> scene(G::kGameSceneSizeBytes, 0);
        std::vector<uint8_t> game(0x200, 0);
        std::vector<uint8_t> logic_chart(0x140, 0);
        std::vector<uint8_t> timeline(0x60, 0);
        std::vector<uint8_t> tap_note(0x100, 0);
        std::vector<uint8_t> tap_pos(0x40, 0);
        std::vector<uint8_t> arc_note(0x180, 0);
        std::vector<uint8_t> arc_pos(0x40, 0);
        std::vector<uint8_t> at_note(0x100, 0);

        static uintptr_t kFakeTapVt[4]{};
        static uintptr_t kFakeArcVt[4]{};
        static uintptr_t kFakeAtVt[4]{};
        uintptr_t tap_vt_ptr = reinterpret_cast<uintptr_t>(kFakeTapVt);
        uintptr_t arc_vt_ptr = reinterpret_cast<uintptr_t>(kFakeArcVt);
        uintptr_t at_vt_ptr = reinterpret_cast<uintptr_t>(kFakeAtVt);
        std::memcpy(tap_note.data(), &tap_vt_ptr, sizeof(tap_vt_ptr));
        std::memcpy(arc_note.data(), &arc_vt_ptr, sizeof(arc_vt_ptr));
        std::memcpy(at_note.data(), &at_vt_ptr, sizeof(at_vt_ptr));

        // Build minimal synthetic RTTI is unnecessary if we classify via NoteKind::ArcTap fallback:
        // Directly bind a synthetic GameModel with enwiden_cam = 1.5 and check Tap lane widening!
        const int32_t lane3 = 3; // x in [-425, 0], with enwiden_cam=1.5 widen_shift=106.25 -> [-531.25, +106.25]
        const int32_t t500 = 500;
        const float enwiden = 1.5f;
        const float sky_off = 0.5f; // 850*0.5 - 425 = 0
        std::memcpy(tap_pos.data() + G::kNotePosTouchLaneOffset, &lane3, sizeof(lane3));
        void* tap_pos_ptr = tap_pos.data();
        std::memcpy(tap_note.data() + G::kLogicNoteStartPosOffset, &tap_pos_ptr, sizeof(tap_pos_ptr));
        std::memcpy(tap_note.data() + G::kLogicNoteStartTimeMsOffset, &t500, sizeof(t500));
        std::memcpy(tap_note.data() + G::kLogicNoteEndTimeMsOffset, &t500, sizeof(t500));
        tap_note[G::kLogicNoteActiveFlagOffset] = 1;

        std::memcpy(arc_pos.data() + G::kNotePosSkyTouchOffset, &sky_off, sizeof(sky_off));
        void* arc_pos_ptr = arc_pos.data();
        std::memcpy(arc_note.data() + G::kLogicNoteStartPosOffset, &arc_pos_ptr, sizeof(arc_pos_ptr));
        std::memcpy(arc_note.data() + G::kLogicNoteStartTimeMsOffset, &t500, sizeof(t500));
        std::memcpy(arc_note.data() + G::kLogicNoteEndTimeMsOffset, &t500, sizeof(t500));
        const int32_t void_type = 1;
        std::memcpy(arc_note.data() + G::kLogicArcVoidTypeOffset, &void_type, sizeof(void_type));
        std::array<void*, 1> at_vec = {at_note.data()};
        void* at_begin = at_vec.data();
        void* at_end = at_vec.data() + 1;
        std::memcpy(arc_note.data() + G::kLogicArcArcTapsBeginOffset, &at_begin, sizeof(at_begin));
        std::memcpy(arc_note.data() + G::kLogicArcArcTapsEndOffset, &at_end, sizeof(at_end));

        std::memcpy(at_note.data() + G::kLogicNoteStartTimeMsOffset, &t500, sizeof(t500));
        std::memcpy(at_note.data() + G::kLogicNoteEndTimeMsOffset, &t500, sizeof(t500));
        const float at_x = 100.0f, at_y = 300.0f;
        std::memcpy(at_note.data() + G::kLogicArcTapWorldPosOffset, &at_x, sizeof(at_x));
        std::memcpy(at_note.data() + G::kLogicArcTapWorldPosOffset + 4, &at_y, sizeof(at_y));

        std::array<void*, 2> all_notes = {tap_note.data(), arc_note.data()};
        void* n_begin = all_notes.data();
        void* n_end = all_notes.data() + 2;
        std::memcpy(game.data() + G::kGameNotesVectorBeginOffset, &n_begin, sizeof(n_begin));
        std::memcpy(game.data() + G::kGameNotesVectorEndOffset, &n_end, sizeof(n_end));
        std::memcpy(game.data() + G::kGameEnwidenCamFactorOffset, &enwiden, sizeof(enwiden));
        void* lc_ptr = logic_chart.data();
        void* tl_ptr = timeline.data();
        void* gm_ptr = game.data();
        std::memcpy(game.data() + G::kGameLogicChartOffset, &lc_ptr, sizeof(lc_ptr));
        std::memcpy(game.data() + G::kGameTimelineOffset, &tl_ptr, sizeof(tl_ptr));
        std::memcpy(scene.data() + G::kGameSceneGameModelOffset, &gm_ptr, sizeof(gm_ptr));
        timeline[G::kTimelineUseOverrideOffset] = 1;
        std::memcpy(timeline.data() + G::kTimelineOverrideMsOffset, &t500, sizeof(t500));

        // Bind real RTTI vtables from baseline so classify_logic_note identifies Tap/Arc/ArcTap!
        const std::string so_path = ark::tests::find_baseline_so_path();
        if (!so_path.empty()) {
            OfflineElf64Image elf;
            ARK_CHECK(elf.load(so_path));
            RttiResolver rtti(elf);
            rtti.build_index();
            gctx.bind_note_vtables(rtti);
            const auto* tap_cls = rtti.find_class("LogicTapNote");
            const auto* arc_cls = rtti.find_class("LogicArcNote");
            const auto* at_cls = rtti.find_class("LogicArcTapNote");
            if (tap_cls && arc_cls && at_cls) {
                std::memcpy(tap_note.data(), &tap_cls->vtable_vaddr, sizeof(uintptr_t));
                std::memcpy(arc_note.data(), &arc_cls->vtable_vaddr, sizeof(uintptr_t));
                std::memcpy(at_note.data(), &at_cls->vtable_vaddr, sizeof(uintptr_t));

                // Register authored width via ChartCompilationService (simulate ark.arctap_spans active)
                // Note: authored_arctap_width requires at least one requester; use advanced_input span fallback OR set width
                // when gate isn't installed on Windows host -> test both advanced_input span AND enwidencamera!
                AdvancedInputService input(&gctx, &iso);
                input.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
                gctx.bind_input_delegate(&input);
                ARK_CHECK(input.set_arctap_horizontal_span("ark.arctap_spans", at_note.data(), at_x, hw_wide));

                gctx.attach_game_scene(scene.data(), "test", 2);
                const auto snaps = gctx.query_active_notes(200, 200, true, false);
                bool found_tap = false;
                bool found_at = false;
                for (const auto& s : snaps) {
                    if (s.kind == NoteKind::Tap && s.components.hitbox) {
                        found_tap = true;
                        ARK_CHECK(std::fabs(s.components.hitbox->min_x - (-531.25f)) < 0.01f);
                        ARK_CHECK(std::fabs(s.components.hitbox->max_x - 106.25f) < 0.01f);
                    }
                    if (s.kind == NoteKind::ArcTap && s.components.hitbox) {
                        found_at = true;
                        ARK_CHECK(std::fabs(s.components.hitbox->min_x - (at_x - hw_wide)) < 0.01f);
                        ARK_CHECK(std::fabs(s.components.hitbox->max_x - (at_x + hw_wide)) < 0.01f);
                    }
                }
                ARK_CHECK(found_tap && found_at);
                gctx.detach_game_scene(scene.data());
            }
        } else {
            ARK_NOTE_SKIPPED_BASELINE_SO("test_sdk_audit:arctap_rtti_classification");
        }
    }
}

void test_story_progress_filter_and_backend_url_router() {
    using namespace ark::core;
    using namespace ark::runtime;
    namespace fs = std::filesystem;

    // 1. Story Progress Filter & Lua Mod via standalone ark_story_ext
    {
        const std::string so_path = ark::tests::find_baseline_so_path();
        if (!so_path.empty()) {
            const fs::path tmp_pf = fs::temp_directory_path() / "ark_tier2_story_progress_filter";
            std::error_code ec;
            fs::remove_all(tmp_pf, ec);
            fs::create_directories(tmp_pf, ec);

            struct OfflineInlineCapableBackend final : public core::IHookBackend {
                bool supports_strategy(core::HookStrategy s) const noexcept override {
                    return s == core::HookStrategy::ShadowVTable || s == core::HookStrategy::InlineCode;
                }
                core::HookHandle hook_vtable_slot(void**, void*) override { return {}; }
                bool unhook(const core::HookHandle&) override { return false; }
            };

            // 4a. Houdini / inline-hooking unavailable -> fail closed even if backend reports InlineCode
            {
                auto elf = std::make_unique<OfflineElf64Image>();
                ARK_CHECK(elf->load(so_path));
                auto cfg = make_audit_runtime_cfg(tmp_pf / "no_inline", std::move(elf));
                cfg.platform = "android-arm64";
                cfg.arch = "arm64-v8a";
                cfg.hook_backend = std::make_unique<OfflineInlineCapableBackend>();
                cfg.probe_inline_hooks = [](IHookBackend&, ILogger*) { return false; };
                RuntimeHost host;
                ARK_CHECK(host.start(std::move(cfg)).error.empty());
                auto* lua = host.lua_host();
                lua->set_mod_capabilities("mod.one", ARK_CAP_STORY_SCRIPT);
                std::string err;
                ARK_CHECK(lua->execute_script("mod.one", 10, R"LUA(
                    assert(ark.story.set_hide_locked_progress_entries(true) == false)
                    assert(ark.story.get_hide_locked_progress_entries() == false)
                )LUA", &err));
                host.shutdown();
            }

            // 4b. Native ARM64 inline hooking available -> binds all 3 verified .so gates, ref-counts per mod, runs example mod
            {
                auto elf = std::make_unique<OfflineElf64Image>();
                ARK_CHECK(elf->load(so_path));
                auto cfg = make_audit_runtime_cfg(tmp_pf / "with_inline", std::move(elf));
                cfg.platform = "android-arm64";
                cfg.arch = "arm64-v8a";
                cfg.hook_backend = std::make_unique<OfflineInlineCapableBackend>();
                cfg.probe_inline_hooks = [](IHookBackend&, ILogger*) { return true; };
                RuntimeHost host;
                ARK_CHECK(host.start(std::move(cfg)).error.empty());
                auto* lua = host.lua_host();
                lua->set_mod_capabilities("mod.one", ARK_CAP_STORY_SCRIPT);
                lua->set_mod_capabilities("mod.two", ARK_CAP_STORY_SCRIPT);
                lua->set_mod_capabilities("ark.story_progress_filter", ARK_CAP_STORY_SCRIPT);

                std::string err;
                ARK_CHECK(lua->execute_script("mod.one", 10, R"LUA(
                    assert(ark.story.set_hide_locked_progress_entries(true) == true)
                    assert(ark.story.get_hide_locked_progress_entries() == true)
                )LUA", &err));
                ARK_CHECK(lua->execute_script("mod.two", 10, R"LUA(
                    assert(ark.story.set_hide_locked_progress_entries(true) == true)
                    assert(ark.story.get_hide_locked_progress_entries() == true)
                )LUA", &err));
                host.module_registry().notify_mod_unload("mod.one");
                ARK_CHECK(lua->execute_script("mod.two", 10, R"LUA(
                    assert(ark.story.get_hide_locked_progress_entries() == true)
                )LUA", &err));
                host.module_registry().notify_mod_unload("mod.two");
                ARK_CHECK(lua->execute_script("mod.one", 10, R"LUA(
                    assert(ark.story.get_hide_locked_progress_entries() == false)
                )LUA", &err));

                const std::string src = files::read_text_file(resolve_audit_repo_file("tests/fixtures/mods/ark.story_progress_filter/main.lua"));
                ARK_CHECK(!src.empty());
                ARK_CHECK(lua->execute_script("ark.story_progress_filter", 50, src, &err));
                ARK_CHECK(lua->execute_script("mod.one", 10, R"LUA(
                    assert(ark.story.get_hide_locked_progress_entries() == true)
                )LUA", &err));
                host.module_registry().notify_mod_unload("ark.story_progress_filter");
                ARK_CHECK(lua->execute_script("mod.one", 10, R"LUA(
                    assert(ark.story.get_hide_locked_progress_entries() == false)
                )LUA", &err));
                host.shutdown();
            }

            fs::remove_all(tmp_pf, ec);
        } else {
            ARK_NOTE_SKIPPED_BASELINE_SO("test_sdk_audit:story_progress_filter_gates");
        }
    }

    // --- 5. Community Backend URL Router (.so hunks #13/#14) & Lua Mod ---
    {
        const fs::path tmp_cfg = fs::temp_directory_path() / "ark_test_net_routes.cfg";
        {
            std::ofstream ofs(tmp_cfg, std::ios::trunc);
            ofs << "backend_route https://auth.lowiro.com/ https://cuth.example.test/\n";
        }
        NetService net(tmp_cfg.generic_string(), nullptr);
        std::error_code ec;
        fs::remove(tmp_cfg, ec);

        // User-config route works & enforces boundary safety
        auto r_auth = net.rewrite_url_if_routed("https://auth.lowiro.com/login?foo=1");
        ARK_CHECK(r_auth.has_value() && *r_auth == "https://cuth.example.test/login?foo=1");
        ARK_CHECK(!net.rewrite_url_if_routed("https://auth.lowiro.com.evil.test/login").has_value());

        // Destination targeting lowiro.com MUST be rejected
        std::string err;
        ARK_CHECK(!net.register_backend_route("ark.backend_router",
                                              "https://custom.example.test",
                                              "https://arcapi-v3.lowiro.com/steeptennis/40", err));
        ARK_CHECK(!net.register_backend_route("ark.backend_router",
                                              "https://auth.lowiro.com",
                                              "http://remote-insecure.example.test", err));
        ARK_CHECK(net.register_backend_route("ark.backend_router",
                                             "https://arcapi-v3.lowiro.com/steeptennis/40/",
                                             "http://127.0.0.1:8080/steeptennis/40/", err));
        auto r_api = net.rewrite_url_if_routed("https://arcapi-v3.lowiro.com/steeptennis/40/user/me");
        ARK_CHECK(r_api.has_value() && *r_api == "http://127.0.0.1:8080/steeptennis/40/user/me");

        // Unregistering Mod clears Mod routes while keeping __user_config__ route
        net.unregister_mod("ark.backend_router");
        ARK_CHECK(!net.rewrite_url_if_routed("https://arcapi-v3.lowiro.com/steeptennis/40/user/me").has_value());
        ARK_CHECK(net.rewrite_url_if_routed("https://auth.lowiro.com/login").has_value());

        // Lua capability gate + examples/ark.backend_router/main.lua loads cleanly (defaults OFF)
        SettingsRegistry settings;
        ark::tests::TestLuaBindings sb{};
        sb.net = &net;
        sb.settings = &settings;
        ark::tests::TestLuaHost lua(sb);
        lua.set_mod_capabilities("unprivileged.mod", ARK_CAP_NONE);
        ARK_CHECK(lua.execute_script("unprivileged.mod", 10,
                                     "local ok = ark.net.register_backend_route('https://auth.lowiro.com', 'https://x.test')\n"
                                     "assert(not ok)\n", &err));
        lua.set_mod_capabilities("ark.backend_router", ARK_CAP_NET_ROUTE | ARK_CAP_NET_OBSERVE);
        const std::string src = files::read_text_file(resolve_audit_repo_file("tests/fixtures/mods/ark.backend_router/main.lua"));
        ARK_CHECK(!src.empty());
        ARK_CHECK(lua.execute_script("ark.backend_router", 50, src, &err));
    }
}


ARK_REGISTER_TEST(sdk_audit, test_tier2_all_inline_trampolines_and_rtti_bounds);
ARK_REGISTER_TEST(sdk_audit, test_tier2_hot_reload_zero_leak_audit);
ARK_REGISTER_TEST(sdk_audit, test_tier2_negative_abi_and_service_guards);
ARK_REGISTER_TEST(sdk_audit, test_tier2_extension_sandbox_and_boot_ordering);
ARK_REGISTER_TEST(sdk_audit, test_tier2_private_settings_and_zip_archive_security);
ARK_REGISTER_TEST(sdk_audit, test_longnote_judgement_and_extended_chart_rules);
ARK_REGISTER_TEST(sdk_audit, test_arctap_probe_x_and_enwiden_hitbox_sync);
ARK_REGISTER_TEST(sdk_audit, test_story_progress_filter_and_backend_url_router);

} // namespace ark::tests
