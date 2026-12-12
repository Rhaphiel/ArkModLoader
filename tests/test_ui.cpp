#include "host/wasm_host_imports.hpp"
#include "wasm_host/wasm_host_service.hpp"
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
#include "builtin_mod_bundle.hpp"
#include "chart_service/catalog_service.hpp"
#include "cocos312/node_abi.hpp"
#include "game/targets.hpp"
#include "gameplay_service/gameplay_context.hpp"
#include "mod_discovery/hot_reload_manager.hpp"
#include "mod_discovery/mod_scanner.hpp"
#include "script_host/lua_script_host.hpp"
#include "support/test_lua_host.hpp"
#include "storage_service/mod_storage_service.hpp"
#include "ui_service/cocos_bridge.hpp"
#include "ui_service/scene_lifecycle_service.hpp"
#include "storage_service/settings_registry.hpp"
#include "ui_service/settings_ui_injector.hpp"
#include "ui_service/touch_router_service.hpp"
#include "ui_service/tween_engine.hpp"

namespace ark::tests {

// -----------------------------------------------------------------------------
// Test 16: CocosBridge managed handles, custom bar & automatic scene cleanup
// -----------------------------------------------------------------------------
void test_cocos_bridge_handles_bar_and_scene_cleanup() {
    using namespace ark::runtime;

    auto ops = std::make_unique<MockNodeOps>();
    MockNodeOps* ops_raw = ops.get();
    MockNode* scene_node = ops_raw->alloc_node("GameScene");
    MockNode* hp_bar = ops_raw->alloc_node("hpBar");
    scene_node->named_children["hpBar"] = hp_bar;

    CocosBridge bridge(std::move(ops));
    ArkNodeHandle root = bridge.register_scene_root(scene_node, "GameScene");
    ARK_CHECK(bridge.is_valid(root));

    ArkNodeHandle found_hp = bridge.find_child(root, "hpBar");
    ARK_CHECK(bridge.is_valid(found_hp));
    ARK_CHECK(bridge.find_child(root, "nonexistent") == kInvalidNodeHandle);

    ArkNodeHandle csb = bridge.load_csb("mod.ui", root, "layouts/custom_hud.csb", 20);
    ArkNodeHandle bar = bridge.create_custom_bar("mod.ui", root, "bg.png", "fill.png", 30.0f, 200.0f, false, 30);
    ARK_CHECK(bridge.is_valid(csb) && bridge.is_valid(bar));
    ARK_CHECK(bridge.set_bar_progress(bar, 0.65f));
    auto prog = bridge.get_bar_progress(bar);
    ARK_CHECK(prog.has_value() && *prog > 0.64f && *prog < 0.66f);

    // Removing a container node MUST recursively invalidate all descendant handles!
    ArkNodeHandle container = bridge.create_sprite("mod.ui", root, "panel.png", 40);
    ArkNodeHandle child_btn = bridge.create_sprite("mod.ui", container, "btn.png", 1);
    ArkNodeHandle child_lbl = bridge.create_label("mod.ui", container, "Click", 1.0f, 2);
    ARK_CHECK(bridge.is_valid(container) && bridge.is_valid(child_btn) && bridge.is_valid(child_lbl));
    ARK_CHECK(bridge.remove_node(container));
    ARK_CHECK(!bridge.is_valid(container) && !bridge.is_valid(child_btn) && !bridge.is_valid(child_lbl));
    ARK_CHECK(!bridge.set_scale(child_btn, 0.9f, 0.9f)); // Prevents TweenEngine UAF on freed children!

    // On scene exit: top-level Mod-owned nodes (csb + bar root = 2; bar fill is a child of bar)
    // are detached once, native scene/hpBar are NOT, and ALL remaining handles are invalidated!
    const int detaches_before_exit = ops_raw->detach_calls;
    const size_t invalidated = bridge.cleanup_scene(scene_node);
    ARK_CHECK(invalidated == 5);
    ARK_CHECK(ops_raw->detach_calls - detaches_before_exit == 2);
    ARK_CHECK(!scene_node->detached && !hp_bar->detached);
    ARK_CHECK(!bridge.is_valid(root) && !bridge.is_valid(found_hp) && !bridge.is_valid(bar));
    ARK_CHECK(!bridge.set_position(bar, 10.0f, 20.0f)); // Stale handle safely rejected!
    ARK_CHECK(bridge.live_handle_count() == 0);
}

// -----------------------------------------------------------------------------
// Test 17: TweenEngine easings, visual FX presets & scene-exit auto-cancel
// -----------------------------------------------------------------------------
void test_tween_engine_easings_effects_and_scene_cancel() {
    using namespace ark::runtime;

    auto ops = std::make_unique<MockNodeOps>();
    MockNodeOps* ops_raw = ops.get();
    MockNode* scene_node = ops_raw->alloc_node("GameScene");

    CocosBridge bridge(std::move(ops));
    TweenEngine fx(bridge);

    ArkNodeHandle root = bridge.register_scene_root(scene_node, "GameScene");
    ArkNodeHandle sp = bridge.create_sprite("mod.fx", root, "fx.png", 5);
    ArkNodeHandle bar = bridge.create_custom_bar("mod.fx", root, "bg.png", "fill.png", 200.0f, 20.0f, true, 10);
    bridge.set_position(sp, 100.0f, 100.0f);

    // Test move, fade, bar_to, shader_float, flash (ping-pong) & infinite pulse
    fx.fx_move(sp, 300.0f, 200.0f, 0.5f, EaseType::OutCubic, 0.0f);
    fx.fx_bar_to(bar, 0.8f, 0.4f, EaseType::Linear);
    fx.fx_shader_float(sp, "u_glitch", 0.0f, 1.0f, 0.5f, EaseType::Linear);
    ArkTweenHandle pulse_id = fx.fx_pulse(sp, 0.9f, 1.1f, 0.25f);
    ARK_CHECK(pulse_id != kInvalidTweenHandle);
    ARK_CHECK(fx.active_count() == 4);

    // Advance 0.5s in 10 steps
    for (int i = 0; i < 10; ++i) fx.tick(0.05f);

    auto p = bridge.get_position(sp);
    auto bp = bridge.get_bar_progress(bar);
    ARK_CHECK(p && p->x > 299.0f && p->y > 199.0f);
    ARK_CHECK(bp && *bp > 0.79f);
    // Only the infinite pulse should remain active
    ARK_CHECK(fx.active_count() == 1);

    // Scene exit cancels infinite pulse cleanly
    ARK_CHECK(fx.cancel_for_scene(scene_node) == 1);
    ARK_CHECK(fx.active_count() == 0);
}

// -----------------------------------------------------------------------------
// Test 18: SceneLifecycleService live VTable hooks + SettingsRegistry persistence
// -----------------------------------------------------------------------------
int g_orig_init_calls = 0;
int g_orig_enter_calls = 0;
int g_orig_exit_calls = 0;
int g_orig_cleanup_calls = 0;
bool mock_scene_init(void*) { ++g_orig_init_calls; return true; }
void mock_scene_on_enter(void*) { ++g_orig_enter_calls; }
void mock_scene_on_exit(void*) { ++g_orig_exit_calls; }
void mock_scene_cleanup(void*) { ++g_orig_cleanup_calls; }

void test_scene_lifecycle_and_settings_registry() {
    using namespace ark::bindings;
    using namespace ark::core;
    using namespace ark::runtime;
    namespace fs = std::filesystem;

    // 1. Live VTable hooks on init[155], onEnter[96], onExit[98], cleanup[100]
    void* gs_vt[GameplaySeams::kGameSceneExpectedSlots]{};
    gs_vt[CocosNodeSlots::kInit]    = reinterpret_cast<void*>(&mock_scene_init);
    gs_vt[CocosNodeSlots::kOnEnter] = reinterpret_cast<void*>(&mock_scene_on_enter);
    gs_vt[CocosNodeSlots::kOnExit]  = reinterpret_cast<void*>(&mock_scene_on_exit);
    gs_vt[CocosNodeSlots::kCleanup] = reinterpret_cast<void*>(&mock_scene_cleanup);

    struct FakeSceneObj { void** vptr; };
    FakeSceneObj fake_scene{gs_vt};

    auto ops = std::make_unique<MockNodeOps>();
    MockNodeOps* ops_raw = ops.get();
    CocosBridge bridge(std::move(ops));
    TweenEngine fx(bridge);
    DummyBinaryImage img;
    RttiResolver resolver(img);
    WritableVTableHookBackend hooks;
    ark::core::NativeHookRegistry hook_reg(&img, &hooks);
    SceneLifecycleService lifecycle(resolver, hook_reg, bridge, fx);

    ARK_CHECK(lifecycle.install_scene_vtable("GameScene", gs_vt, GameplaySeams::kGameSceneExpectedSlots));
    {
        SceneLifecycleService competitor(resolver, hook_reg, bridge, fx);
        ARK_CHECK(!competitor.install_scene_vtable("GameScene", gs_vt, GameplaySeams::kGameSceneExpectedSlots));
    }

    ArkNodeHandle init_root = kInvalidNodeHandle;
    ArkNodeHandle enter_root = kInvalidNodeHandle;
    ArkNodeHandle created_overlay = kInvalidNodeHandle;
    lifecycle.add_init_listener([&](std::string_view name, ArkNodeHandle root) {
        if (name == "GameScene") {
            init_root = root;
            created_overlay = bridge.create_sprite("mod.hud", root, "hud.png", 10);
        }
    });
    lifecycle.add_enter_listener([&](std::string_view name, ArkNodeHandle root) {
        if (name == "GameScene") {
            enter_root = root;
            fx.fx_pulse(created_overlay, 0.95f, 1.05f, 0.5f);
        }
    });

    using InitFn = bool (*)(void*);
    using Fn = void (*)(void*);
    g_orig_init_calls = g_orig_enter_calls = g_orig_exit_calls = g_orig_cleanup_calls = 0;

    ARK_CHECK(!lifecycle.is_scene_initialized(&fake_scene));
    ARK_CHECK(reinterpret_cast<InitFn>(gs_vt[CocosNodeSlots::kInit])(&fake_scene));
    ARK_CHECK(lifecycle.is_scene_initialized(&fake_scene));
    ARK_CHECK(g_orig_init_calls == 1);
    ARK_CHECK(init_root != kInvalidNodeHandle && bridge.is_valid(created_overlay));

    reinterpret_cast<Fn>(gs_vt[CocosNodeSlots::kOnEnter])(&fake_scene);
    ARK_CHECK(g_orig_enter_calls == 1);
    ARK_CHECK(enter_root == init_root); // Reuses handle created during init!
    ARK_CHECK(fx.active_count() == 1);

    // onExit cancels tweens while keeping native children intact across pushScene/popScene
    reinterpret_cast<Fn>(gs_vt[CocosNodeSlots::kOnExit])(&fake_scene);
    ARK_CHECK(g_orig_exit_calls == 1);
    ARK_CHECK(fx.active_count() == 0);
    ARK_CHECK(bridge.is_valid(created_overlay));

    enter_root = kInvalidNodeHandle;
    reinterpret_cast<Fn>(gs_vt[CocosNodeSlots::kOnEnter])(&fake_scene);
    ARK_CHECK(g_orig_init_calls == 1 && g_orig_enter_calls == 2);
    ARK_CHECK(enter_root == init_root && lifecycle.is_scene_initialized(&fake_scene));

    // cleanup() invalidates handles BEFORE Cocos ~Node() without manual removeFromParent (detach_calls == 0)
    reinterpret_cast<Fn>(gs_vt[CocosNodeSlots::kCleanup])(&fake_scene);
    ARK_CHECK(g_orig_cleanup_calls == 1);
    ARK_CHECK(!lifecycle.is_scene_initialized(&fake_scene));
    ARK_CHECK(!bridge.is_valid(created_overlay));
    ARK_CHECK(ops_raw->detach_calls == 0);

    lifecycle.uninstall();
    ARK_CHECK(gs_vt[CocosNodeSlots::kInit]    == reinterpret_cast<void*>(&mock_scene_init));
    ARK_CHECK(gs_vt[CocosNodeSlots::kOnEnter] == reinterpret_cast<void*>(&mock_scene_on_enter));
    ARK_CHECK(gs_vt[CocosNodeSlots::kOnExit]  == reinterpret_cast<void*>(&mock_scene_on_exit));
    ARK_CHECK(gs_vt[CocosNodeSlots::kCleanup] == reinterpret_cast<void*>(&mock_scene_cleanup));
    {
        SceneLifecycleService next(resolver, hook_reg, bridge, fx);
        ARK_CHECK(next.install_scene_vtable("GameScene", gs_vt, GameplaySeams::kGameSceneExpectedSlots));
        init_root = kInvalidNodeHandle;
        ARK_CHECK(reinterpret_cast<InitFn>(gs_vt[CocosNodeSlots::kInit])(&fake_scene));
        ARK_CHECK(next.is_scene_initialized(&fake_scene) && !lifecycle.is_scene_initialized(&fake_scene));
        ARK_CHECK(init_root == kInvalidNodeHandle);
        reinterpret_cast<Fn>(gs_vt[CocosNodeSlots::kCleanup])(&fake_scene);
    }

    // 2. SettingsRegistry multi-mod categories, callbacks & file persistence
    SettingsRegistry reg;
    ARK_CHECK(reg.register_category({"mods", "Mods", 90, SettingTarget::NativeSettings, ""}));
    int changed_to = -1;
    SettingItemSpec toggle;
    toggle.id = "demo.gauge";
    toggle.owner_mod_id = "demo";
    toggle.category = "mods";
    toggle.title = "Custom Gauge";
    toggle.type = SettingControlType::Toggle;
    toggle.options = {"Off", "On"};
    toggle.default_option = 0;
    toggle.on_option_changed = [&](int32_t v) { changed_to = v; };
    ARK_CHECK(reg.register_item(toggle));
    ARK_CHECK(reg.set_option("demo.gauge", 1));
    ARK_CHECK(changed_to == 1);

    const fs::path cfg_path = fs::temp_directory_path() / "ark_test_settings.cfg";
    ARK_CHECK(reg.save_to_file(cfg_path.generic_string()));

    SettingsRegistry reg2;
    ARK_CHECK(reg2.register_item(toggle));
    ARK_CHECK(reg2.load_from_file(cfg_path.generic_string()));
    ARK_CHECK(reg2.get_option("demo.gauge") == 1);
    std::error_code ec;
    fs::remove(cfg_path, ec);
}

// -----------------------------------------------------------------------------
// Test 19: Real Lua 5.4 Custom Gauge Overlay Mod (examples/custom_gauge_overlay_mod/main.lua)
// -----------------------------------------------------------------------------
void test_lua54_custom_gauge_overlay_mod_end_to_end() {
    using namespace ark::runtime;

    auto ops = std::make_unique<MockNodeOps>();
    MockNodeOps* ops_raw = ops.get();
    MockNode* main_menu = ops_raw->alloc_node("MainMenuScene");
    MockNode* play_btn = ops_raw->alloc_node("playButton");
    main_menu->named_children["playButton"] = play_btn;
    MockNode* game_scene = ops_raw->alloc_node("GameScene");

    CocosBridge bridge(std::move(ops));
    TweenEngine fx(bridge);
    SettingsRegistry settings;
    ConsoleLogger logger;

    ark::tests::TestLuaBindings sb;
    sb.ui = &bridge;
    sb.fx = &fx;
    sb.settings = &settings;
    sb.logger = &logger;
    sb.sandbox_mode = ARK_SANDBOX_STANDARD;
    sb.build_id = "74c3213a";

    ark::tests::TestLuaHost lua(std::move(sb));
    std::string err;
    const bool loaded =
        lua.execute_file("example.custom_gauge_overlay", 120,
                         "tests/fixtures/mods/custom_gauge_overlay_mod/main.lua", &err) ||
        lua.execute_file("example.custom_gauge_overlay", 120,
                         "../tests/fixtures/mods/custom_gauge_overlay_mod/main.lua", &err);
    ARK_CHECK(loaded);

    // 1. Settings toggle registered by Lua mod (unified per-mod settings store)
    ARK_CHECK(settings.get_mod_option("example.custom_gauge_overlay", "custom_gauge.enabled") == 1);

    // 2. MainMenuScene enter finds playButton & starts pulse FX
    ArkNodeHandle mm_root = bridge.register_scene_root(main_menu, "MainMenuScene");
    const std::string probe = "local handle = " + std::to_string(mm_root) + R"(
        local width, height = ark.ui.get_content_size(handle)
        assert(width == 100 and height == 100)
        assert(select("#", ark.ui.get_content_size(0)) == 1)
        assert(ark.ui.get_content_size(0) == nil)
        local x, y, visible_width, visible_height = ark.ui.get_visible_rect()
        assert(x == 0 and y == 0 and visible_width == 1280 and visible_height == 720)
        assert(not pcall(ark.ui.get_content_size, {}))
    )";
    ARK_CHECK(lua.execute_script("demo.ui_marshalling", 0, probe, &err));
    lua.dispatch_scene_enter("MainMenuScene", mm_root);
    ARK_CHECK(fx.active_count() == 1);
    fx.cancel_for_scene(main_menu);
    bridge.cleanup_scene(main_menu);

    // 3. GameScene enter creates custom bar + flash sprite beside HPBar & animates fade-in
    ArkNodeHandle gs_root = bridge.register_scene_root(game_scene, "GameScene");
    lua.dispatch_scene_enter("GameScene", gs_root);
    ARK_CHECK(bridge.live_handle_count() == 4); // gs_root + bar_root + bar_fill + flash_overlay

    // Simulate 15 PURE judgements -> bar fills to 1.0 and triggers flash + gold tint!
    GameplayTelemetry stats{};
    for (int i = 1; i <= 15; ++i) {
        stats.pure_count = static_cast<uint32_t>(i);
        stats.current_combo = static_cast<uint32_t>(i);
        lua.dispatch_note_judged(ark::bindings::GameplaySeams::kJudgeMaxPure, 0, stats);
        fx.tick(0.05f);
    }
    for (int i = 0; i < 10; ++i) fx.tick(0.05f);

    // Trigger LOST hit -> starts shake FX
    stats.lost_count = 1;
    stats.current_combo = 0;
    lua.dispatch_note_judged(ark::bindings::GameplaySeams::kJudgeLost, 0, stats);
    ARK_CHECK(fx.active_count() >= 1);

    // 4. Exit GameScene -> automatic cleanup leaves 0 live handles & 0 active tweens!
    lua.dispatch_scene_exit("GameScene", gs_root);
    fx.cancel_for_scene(game_scene);
    bridge.cleanup_scene(game_scene);
    ARK_CHECK(bridge.live_handle_count() == 0);
    ARK_CHECK(fx.active_count() == 0);
    ARK_CHECK(ops_raw->detach_calls == 2); // bar_root (carries bar_fill) + flash_overlay
}

// -----------------------------------------------------------------------------
// Test 28: TouchRouterService GLViewImpl VTable Hook, Viewport Math & Modal Swallow
// -----------------------------------------------------------------------------
int g_orig_touch_begin_calls = 0;
void mock_glview_touch_begin(void*, int, void*, float*, float*, void*, float*, void*) {
    ++g_orig_touch_begin_calls;
}
void mock_glview_touch_move(void*, int, void*, float*, float*, void*, float*, void*) {}
void mock_glview_touch_end(void*, int, void*, float*, float*, void*, float*, void*) {}

void test_touch_router_glview_transform_and_modal_swallow() {
    using namespace ark::bindings;
    using namespace ark::core;
    using namespace ark::runtime;

    void* glview_vt[GLViewImplSlots::kExpectedSlotCount]{};
    glview_vt[GLViewImplSlots::kHandleTouchesBegin] = reinterpret_cast<void*>(&mock_glview_touch_begin);
    glview_vt[GLViewImplSlots::kHandleTouchesMove]  = reinterpret_cast<void*>(&mock_glview_touch_move);
    glview_vt[GLViewImplSlots::kHandleTouchesEnd]   = reinterpret_cast<void*>(&mock_glview_touch_end);

    // Verify audited GLViewOffsets match Cocos2d-x 3.12 disassembly (0xAE5CA4, 0x10D1234, 0xB5D8CC)
    static_assert(GLViewOffsets::kViewportX == 0x1C);
    static_assert(GLViewOffsets::kViewportY == 0x20);
    static_assert(GLViewOffsets::kScaleX == 0x48);
    static_assert(GLViewOffsets::kScaleY == 0x4C);
    static_assert(GLViewOffsets::kResolutionPolicy == 0x50);

    // 0a. NO_BORDER 16:9 (2560x1440 surface, 1280x800 design, vp_y = -80, scale = 2.0):
    //     Negative vp_y MUST NOT be clamped! Center of physical screen (1280, 720) -> design (640, 400)!
    std::vector<uint8_t> nb_glview(0x60, 0);
    auto put_nb = [&](size_t off, float v) { std::memcpy(nb_glview.data() + off, &v, sizeof(v)); };
    put_nb(GLViewOffsets::kSurfaceWidth, 2560.0f);
    put_nb(GLViewOffsets::kSurfaceHeight, 1440.0f);
    put_nb(GLViewOffsets::kDesignWidth, 1280.0f);
    put_nb(GLViewOffsets::kDesignHeight, 800.0f);
    put_nb(GLViewOffsets::kViewportX, 0.0f);
    put_nb(GLViewOffsets::kViewportY, -80.0f);
    put_nb(GLViewOffsets::kViewportWidth, 2560.0f);
    put_nb(GLViewOffsets::kViewportHeight, 1600.0f);
    put_nb(GLViewOffsets::kScaleX, 2.0f);
    put_nb(GLViewOffsets::kScaleY, 2.0f);
    float dx = 0.0f, dy = 0.0f;
    ARK_CHECK(TouchRouterService::surface_to_design(nb_glview.data(), 1280.0f, 720.0f, dx, dy));
    ARK_CHECK(std::fabs(dx - 640.0f) < 0.5f && std::fabs(dy - 400.0f) < 0.5f);

    // 0b. SHOW_ALL 21:9 ultrawide (2520x1080 surface, 1280x720 design, vp_x = +300, scale = 1.5)
    put_nb(GLViewOffsets::kSurfaceWidth, 2520.0f);
    put_nb(GLViewOffsets::kSurfaceHeight, 1080.0f);
    put_nb(GLViewOffsets::kDesignWidth, 1280.0f);
    put_nb(GLViewOffsets::kDesignHeight, 720.0f);
    put_nb(GLViewOffsets::kViewportX, 300.0f);
    put_nb(GLViewOffsets::kViewportY, 0.0f);
    put_nb(GLViewOffsets::kViewportWidth, 1920.0f);
    put_nb(GLViewOffsets::kViewportHeight, 1080.0f);
    put_nb(GLViewOffsets::kScaleX, 1.5f);
    put_nb(GLViewOffsets::kScaleY, 1.5f);
    ARK_CHECK(TouchRouterService::surface_to_design(nb_glview.data(), 300.0f, 540.0f, dx, dy));
    ARK_CHECK(std::fabs(dx - 0.0f) < 0.5f && std::fabs(dy - 360.0f) < 0.5f);

    // 0c. NO_BORDER 4:3 tablet (2048x1536 surface, 1280x800 design, vp_x = -204.8, scale = 1.92)
    put_nb(GLViewOffsets::kSurfaceWidth, 2048.0f);
    put_nb(GLViewOffsets::kSurfaceHeight, 1536.0f);
    put_nb(GLViewOffsets::kDesignWidth, 1280.0f);
    put_nb(GLViewOffsets::kDesignHeight, 800.0f);
    put_nb(GLViewOffsets::kViewportX, -204.8f);
    put_nb(GLViewOffsets::kViewportY, 0.0f);
    put_nb(GLViewOffsets::kViewportWidth, 2457.6f);
    put_nb(GLViewOffsets::kViewportHeight, 1536.0f);
    put_nb(GLViewOffsets::kScaleX, 1.92f);
    put_nb(GLViewOffsets::kScaleY, 1.92f);
    ARK_CHECK(TouchRouterService::surface_to_design(nb_glview.data(), 1024.0f, 768.0f, dx, dy));
    ARK_CHECK(std::fabs(dx - 640.0f) < 0.5f && std::fabs(dy - 400.0f) < 0.5f);

    // Fake GLView memory: 2560x1440 surface -> 1280x720 design (factor = 2.0)
    std::vector<uint8_t> fake_glview(0x60, 0);
    auto put_f = [&](size_t off, float v) { std::memcpy(fake_glview.data() + off, &v, sizeof(v)); };
    put_f(GLViewOffsets::kSurfaceWidth, 2560.0f);
    put_f(GLViewOffsets::kSurfaceHeight, 1440.0f);
    put_f(GLViewOffsets::kDesignWidth, 1280.0f);
    put_f(GLViewOffsets::kDesignHeight, 720.0f);
    put_f(GLViewOffsets::kViewportX, 0.0f);
    put_f(GLViewOffsets::kViewportY, 0.0f);
    put_f(GLViewOffsets::kViewportWidth, 2560.0f);
    put_f(GLViewOffsets::kViewportHeight, 1440.0f);
    put_f(GLViewOffsets::kScaleX, 2.0f);
    put_f(GLViewOffsets::kScaleY, 2.0f);

    ARK_CHECK(TouchRouterService::surface_to_design(fake_glview.data(), 2300.0f, 104.0f, dx, dy));
    // sx=2300 -> dx=1150, sy=104 (top-down) -> dy = 720 - 52 = 668!
    ARK_CHECK(dx > 1149.5f && dx < 1150.5f && dy > 667.5f && dy < 668.5f);

    DummyBinaryImage img;
    RttiResolver resolver(img);
    WritableVTableHookBackend hooks;
    ark::core::NativeHookRegistry hook_reg(&img, &hooks);
    auto ops = std::make_unique<MockNodeOps>();
    MockNodeOps* ops_raw = ops.get();
    MockNode* scene_node = ops_raw->alloc_node("Scene");
    scene_node->ignore_anchor = true;
    scene_node->size = {1280.0f, 720.0f};
    CocosBridge bridge(std::move(ops));
    ArkNodeHandle scene_h = bridge.register_scene_root(scene_node, "Scene");

    // Visually scale a 395x58 button_dual sprite down to 160x44 -> hit bounds MUST be 160x44, NOT 395x58!
    ArkNodeHandle scaled_btn = bridge.create_sprite("mod_a", scene_h, "layouts/dialog/button_dual.png", 10);
    bridge.set_position(scaled_btn, 640.0f, 360.0f);
    bridge.size_sprite(scaled_btn, 160.0f, 44.0f);
    auto live_b = bridge.get_design_bounds(scaled_btn);
    ARK_CHECK(live_b.has_value());
    ARK_CHECK(std::fabs(live_b->cx - 640.0f) < 0.5f && std::fabs(live_b->cy - 360.0f) < 0.5f);
    ARK_CHECK(std::fabs(live_b->width - 160.0f) < 0.5f && std::fabs(live_b->height - 44.0f) < 0.5f);

    TouchRouterService router(resolver, hook_reg, &bridge);
    ARK_CHECK(router.install_on_vtable(glview_vt, GLViewImplSlots::kExpectedSlotCount));

    int bg_clicks = 0;
    int bg_press_on = 0;
    int bg_press_off = 0;
    int modal_clicks = 0;
    float scrolled_total = 0.0f;

    router.register_button(
        "mod_a", scene_node, kInvalidNodeHandle,
        DesignRect{1150.0f, 668.0f, 180.0f, 52.0f}, false,
        [&]() { ++bg_clicks; },
        [&](bool p) { if (p) ++bg_press_on; else ++bg_press_off; });
    router.register_button(
        "mod_a", scene_node, scaled_btn,
        DesignRect{0.0f, 0.0f, 10.0f, 10.0f}, true,
        [&]() { ++modal_clicks; });
    router.register_scroll_area(
        "mod_a", scene_node, kInvalidNodeHandle,
        DesignRect{640.0f, 360.0f, 400.0f, 300.0f}, true,
        [&](float sdy) { scrolled_total += sdy; });

    using TouchFn = void (*)(void*, int, void*, float*, float*, void*, float*, void*);
    auto call_begin = reinterpret_cast<TouchFn>(glview_vt[GLViewImplSlots::kHandleTouchesBegin]);
    auto call_move  = reinterpret_cast<TouchFn>(glview_vt[GLViewImplSlots::kHandleTouchesMove]);
    auto call_end   = reinterpret_cast<TouchFn>(glview_vt[GLViewImplSlots::kHandleTouchesEnd]);

    g_orig_touch_begin_calls = 0;
    // 1a. Press inside bg button, slide OUTSIDE, release -> MUST cancel click and restore unpressed state!
    float sx = 2300.0f, sy = 104.0f;
    call_begin(fake_glview.data(), 1, nullptr, &sx, &sy, nullptr, nullptr, nullptr);
    ARK_CHECK(bg_press_on == 1 && bg_clicks == 0 && g_orig_touch_begin_calls == 0);
    sx = 400.0f; sy = 400.0f;
    call_move(fake_glview.data(), 1, nullptr, &sx, &sy, nullptr, nullptr, nullptr);
    call_end(fake_glview.data(), 1, nullptr, &sx, &sy, nullptr, nullptr, nullptr);
    ARK_CHECK(bg_press_off == 1 && bg_clicks == 0);

    // 1b. Press & release STILL inside bg button -> clicks cleanly!
    sx = 2300.0f; sy = 104.0f;
    call_begin(fake_glview.data(), 1, nullptr, &sx, &sy, nullptr, nullptr, nullptr);
    call_end(fake_glview.data(), 1, nullptr, &sx, &sy, nullptr, nullptr, nullptr);
    ARK_CHECK(bg_clicks == 1 && bg_press_on == 2 && bg_press_off == 2);

    // 2. Tap empty area at surface (400, 400) -> passed through to original game!
    struct ForwardedTouchCapture {
        std::array<int64_t, 2> seen_touch_ids{};
        size_t seen_touch_count = 0;
        Vec2f last_forwarded_touch{};
    } touch_cap{};
    ForwardedTouchObserver touch_obs{};
    touch_obs.user_data = &touch_cap;
    touch_obs.callback = [](ArkTrackTouchPhase phase, int64_t id, float x, float y, void* ud) {
        auto* c = static_cast<ForwardedTouchCapture*>(ud);
        if (phase == ARK_TRACK_TOUCH_BEGIN && c->seen_touch_count < c->seen_touch_ids.size()) {
            c->seen_touch_ids[c->seen_touch_count] = id;
        }
        ++c->seen_touch_count;
        c->last_forwarded_touch = {x, y};
    };
    ARK_CHECK(router.set_forwarded_touch_observer(touch_obs));
    std::array<int64_t, 2> touch_ids{10, 20};
    std::array<float, 2> xs{400.0f, 600.0f}, ys{400.0f, 500.0f};
    call_begin(fake_glview.data(), 2, touch_ids.data(), xs.data(), ys.data(), nullptr, nullptr, nullptr);
    ARK_CHECK(g_orig_touch_begin_calls == 1 && touch_cap.seen_touch_count == 2 &&
              touch_cap.seen_touch_ids == touch_ids);
    ARK_CHECK(touch_cap.last_forwarded_touch.x == 300.0f && touch_cap.last_forwarded_touch.y == 470.0f);

    // 3. Push modal: background button swallowed; clicking at (640+95, 360) MISSES 160px scaled button;
    //    clicking & releasing at (640+70, 360) HITS!
    router.push_modal("test_modal", scene_node);
    sx = 2300.0f; sy = 104.0f;
    call_begin(fake_glview.data(), 1, touch_ids.data(), &sx, &sy, nullptr, nullptr, nullptr);
    call_end(fake_glview.data(), 1, touch_ids.data(), &sx, &sy, nullptr, nullptr, nullptr);
    ARK_CHECK(bg_clicks == 1 && g_orig_touch_begin_calls == 1 && touch_cap.seen_touch_count == 2);

    // Miss outside visually scaled width (640 + 95 = 735 -> sx = 1470)
    ARK_CHECK(router.dispatch_design_touch(0, 735.0f, 360.0f));
    ARK_CHECK(router.dispatch_design_touch(2, 735.0f, 360.0f));
    ARK_CHECK(modal_clicks == 0);

    // Hit inside visually scaled width (640 + 70 = 710)
    ARK_CHECK(router.dispatch_design_touch(0, 710.0f, 360.0f));
    ARK_CHECK(router.dispatch_design_touch(2, 710.0f, 360.0f));
    ARK_CHECK(modal_clicks == 1);

    // Vertical drag inside scroll area cancels button click and scrolls!
    ARK_CHECK(router.dispatch_design_touch(0, 640.0f, 360.0f));
    ARK_CHECK(router.dispatch_design_touch(1, 640.0f, 400.0f));
    ARK_CHECK(router.dispatch_design_touch(2, 640.0f, 400.0f));
    ARK_CHECK(modal_clicks == 1); // Drag did NOT click button!
    ARK_CHECK(scrolled_total > 39.0f && scrolled_total < 41.0f);

    router.cleanup_scene(scene_node);
    ARK_CHECK(!router.has_active_modal());
    router.uninstall();
}

// -----------------------------------------------------------------------------
// Test 33 (M1.1): DrawNode 2D vector graphics & Judgement Error Bar Lua mod E2E
// -----------------------------------------------------------------------------
void test_draw_node_vector_graphics_and_judgement_bar_mod() {
    using namespace ark::bindings;
    using namespace ark::core;
    using namespace ark::runtime;
    namespace fs = std::filesystem;

    auto ops = std::make_unique<MockNodeOps>();
    MockNodeOps* ops_raw = ops.get();
    MockNode* scene_root = ops_raw->alloc_node("GameScene");
    MockNode* ui_layer = ops_raw->alloc_node("UILayer");

    CocosBridge bridge(std::move(ops));
    (void)bridge.register_scene_root(scene_root, "GameScene");
    ArkNodeHandle ui_h = bridge.wrap_borrowed_node(ui_layer, scene_root);

    // 1. Direct C++ CocosBridge DrawNode primitives + type safety guard
    ArkNodeHandle dn = bridge.create_draw_node("test.draw", ui_h, 50);
    ARK_CHECK(dn != kInvalidNodeHandle && bridge.is_valid(dn));
    // Non-DrawNode handle MUST be safely rejected!
    ARK_CHECK(!bridge.draw_solid_rect(ui_h, 0, 0, 10, 10, {255, 255, 255, 255}));
    ARK_CHECK(!bridge.draw_clear(ui_h));

    ARK_CHECK(bridge.draw_solid_rect(dn, 10, 20, 100, 40, {255, 0, 0, 200}));
    ARK_CHECK(bridge.draw_vertex_count(dn) == 6);
    ARK_CHECK(bridge.draw_rect(dn, 0, 0, 50, 50, 2.0f, {0, 255, 0, 255}));
    ARK_CHECK(bridge.draw_vertex_count(dn) == 30);
    ARK_CHECK(bridge.draw_line(dn, 0, 0, 100, 0, 4.0f, {0, 0, 255, 255}));
    ARK_CHECK(bridge.draw_vertex_count(dn) == 36);
    ARK_CHECK(bridge.draw_solid_circle(dn, 50, 50, 20, {255, 255, 0, 255}, 12));
    ARK_CHECK(bridge.draw_vertex_count(dn) == 72);
    ARK_CHECK(bridge.draw_solid_poly(dn, {{0, 0}, {10, 0}, {10, 10}, {0, 10}}, {255, 255, 255, 255}));
    ARK_CHECK(bridge.draw_vertex_count(dn) == 78);
    ARK_CHECK(bridge.draw_poly_outline(dn, {{0, 0}, {10, 0}, {10, 10}}, 2.0f, {128, 128, 128, 255}, true));
    ARK_CHECK(bridge.draw_vertex_count(dn) == 96);
    ARK_CHECK(bridge.draw_clear(dn));
    ARK_CHECK(bridge.draw_vertex_count(dn) == 0);
    ARK_CHECK(bridge.remove_node(dn));
    ARK_CHECK(!bridge.is_valid(dn));

    const ArkNodeHandle reload_node = bridge.create_draw_node("test.reload", ui_h, -10);
    MockNode* native_reload_node = ops_raw->owned_nodes.back().get();
    ARK_CHECK(native_reload_node->retained_refs == 1);
    ops_raw->remove_from_parent(native_reload_node);
    ARK_CHECK(native_reload_node->retained_refs == 1);
    ARK_CHECK(bridge.remove_nodes_for_mod("test.reload") == 1);
    ARK_CHECK(native_reload_node->retained_refs == 0 && !bridge.is_valid(reload_node));

    // 2. End-to-end Lua 5.4 test of examples/judgement_bar_mod/main.lua
    const fs::path tmp_dir = fs::temp_directory_path() / "ark_test_judge_bar_e2e";
    std::error_code ec;
    fs::remove_all(tmp_dir, ec);
    ModStorageService storage((tmp_dir / "mod_data").generic_string());
    GameplayContext gameplay(&bridge, nullptr);

    std::vector<uint8_t> fake_gs(0x500, 0);
    std::memcpy(fake_gs.data() + GameplaySeams::kGameSceneUILayerOffset, &ui_layer, sizeof(ui_layer));
    gameplay.attach_game_scene(fake_gs.data(), "test_song");

    ConsoleLogger logger;
    ark::tests::TestLuaBindings sb;
    sb.ui = &bridge;
    sb.gameplay = &gameplay;
    sb.storage = &storage;
    sb.logger = &logger;
    sb.sandbox_mode = ARK_SANDBOX_STANDARD;
    sb.build_id = "74c3213a";

    ark::tests::TestLuaHost lua(std::move(sb));
    std::string err;
    const fs::path examples = fs::exists("examples") ? fs::path("examples") : fs::path("../examples");
    const auto mods = ModScanner::scan_directory(examples.generic_string());
    const auto manifest = std::find_if(mods.begin(), mods.end(),
        [](const auto& mod) { return mod.id == "demo.judgement_bar"; });
    ARK_CHECK(manifest != mods.end() && !manifest->entry_script.empty());
    ARK_CHECK(lua.execute_file(manifest->id, manifest->priority, manifest->entry_script, &err));

    ArkNodeHandle gs_h = bridge.register_scene_root(fake_gs.data(), "GameScene");
    lua.dispatch_scene_enter("GameScene", gs_h);

    MockNode* bar_dn = nullptr;
    MockNode* ur_lbl = nullptr;
    for (const auto& n : ops_raw->owned_nodes) {
        if (n->parent == ui_layer && n->tag == "drawnode") bar_dn = n.get();
        if (n->parent == ui_layer && n->tag == "label") ur_lbl = n.get();
    }
    ARK_CHECK(bar_dn != nullptr && ur_lbl != nullptr);
    const size_t initial_verts = bar_dn->draw_verts.size();
    ARK_CHECK(initial_verts == 30); // backing + 3 bands + center tick = 5 quads = 30 verts

    // Feed two timed notes (-15ms EARLY PURE, +25ms LATE PURE) -> ticks + mean triangle + UR label update!
    GameplayTelemetry stats{};
    stats.timed_hit_count = 1;
    stats.last_delta_ms = -15;
    stats.mean_delta_ms = -15.0;
    stats.unstable_rate = 0.0;
    NoteJudgedEvent ev1{};
    ev1.judge_type = GameplaySeams::kJudgePure;
    ev1.early_late = GameplaySeams::kEarlyLateEarly;
    ev1.note_kind = NoteKind::Tap;
    ev1.delta_ms = -15;
    ev1.has_timing_delta = true;
    lua.dispatch_note_judged(ev1.judge_type, ev1.early_late, stats, &ev1);

    stats.timed_hit_count = 2;
    stats.last_delta_ms = 25;
    stats.mean_delta_ms = 5.0;
    stats.unstable_rate = 200.0;
    NoteJudgedEvent ev2{};
    ev2.judge_type = GameplaySeams::kJudgePure;
    ev2.early_late = GameplaySeams::kEarlyLateLate;
    ev2.note_kind = NoteKind::ArcTap;
    ev2.delta_ms = 25;
    ev2.has_timing_delta = true;
    lua.dispatch_note_judged(ev2.judge_type, ev2.early_late, stats, &ev2);

    // 5 static quads (30 verts) + 2 hit ticks (12 verts) + 1 mean indicator triangle (3 verts) = 45 verts!
    ARK_CHECK(bar_dn->draw_verts.size() == 45);
    ARK_CHECK(ur_lbl->text.find("200.00") != std::string::npos);
    ARK_CHECK(ur_lbl->text.find("+5.0ms") != std::string::npos);

    // Retry enters the new scene before the old scene exits. Its HUD is ready later.
    std::vector<uint8_t> retry_gs(0x500, 0);
    ArkNodeHandle retry_h = bridge.register_scene_root(retry_gs.data(), "GameScene");
    gameplay.attach_game_scene(retry_gs.data(), "test_song");
    lua.dispatch_scene_enter("GameScene", retry_h);
    lua.dispatch_scene_exit("GameScene", gs_h);
    gameplay.detach_game_scene(fake_gs.data());
    bridge.cleanup_scene(fake_gs.data());
    MockNode* retry_ui = ops_raw->alloc_node("UILayer");
    std::memcpy(retry_gs.data() + GameplaySeams::kGameSceneUILayerOffset, &retry_ui, sizeof(retry_ui));
    lua.dispatch_scene_init("GameScene", retry_h);

    MockNode* retry_bar = nullptr;
    MockNode* retry_label = nullptr;
    for (const auto& node : ops_raw->owned_nodes) {
        if (node->parent == retry_ui && node->tag == "drawnode") retry_bar = node.get();
        if (node->parent == retry_ui && node->tag == "label") retry_label = node.get();
    }
    ARK_CHECK(retry_bar && retry_label && retry_bar->draw_verts.size() == 30);
    stats.timed_hit_count = 1;
    stats.mean_delta_ms = 25.0;
    lua.dispatch_note_judged(ev2.judge_type, ev2.early_late, stats, &ev2);
    ARK_CHECK(retry_bar->draw_verts.size() == 39);
    ARK_CHECK(retry_label->text.find("+25.0ms") != std::string::npos);

    lua.dispatch_scene_exit("GameScene", retry_h);
    gameplay.detach_game_scene(retry_gs.data());
    bridge.cleanup_scene(retry_gs.data());
    bridge.cleanup_scene(scene_root);
    ARK_CHECK(bridge.live_handle_count() == 0);
    fs::remove_all(tmp_dir, ec);
}

// -----------------------------------------------------------------------------
// Test 34 (M1.2): SettingsUiInjector on SettingsLayerV2 & extended Lua settings
// -----------------------------------------------------------------------------
void test_settings_ui_injector_and_extended_settings_lua() {
    using namespace ark::core;
    using namespace ark::runtime;
    namespace fs = std::filesystem;

    const fs::path tmp_dir = fs::temp_directory_path() / "ark_test_m1_2_settings";
    std::error_code ec;
    fs::remove_all(tmp_dir, ec);
    fs::create_directories(tmp_dir, ec);
    const std::string cfg_path = (tmp_dir / "settings.cfg").generic_string();

    auto ops = std::make_unique<MockNodeOps>();
    MockNodeOps* ops_raw = ops.get();
    MockNode* settings_layer = ops_raw->alloc_node("SettingsLayerV2");
    settings_layer->ignore_anchor = true;
    MockNode* dialog_content = ops_raw->alloc_node("DialogLayerV2::content");
    dialog_content->anchor = {0.5f, 0.5f};
    dialog_content->size = {1280.0f, 720.0f};
    dialog_content->pos = {640.0f, 360.0f};
    ops_raw->add_child(settings_layer, dialog_content, 0);
    ops_raw->dialog_v2_content_map[settings_layer] = dialog_content;

    CocosBridge bridge(std::move(ops));
    DummyBinaryImage img;
    RttiResolver resolver(img);
    WritableVTableHookBackend hooks;
    ark::core::NativeHookRegistry hook_reg(&img, &hooks);
    TouchRouterService touch(resolver, hook_reg, &bridge);
    SettingsRegistry registry;
    registry.set_persistence_path(cfg_path);
    SettingsUiInjector injector(registry, bridge, &touch);

    ConsoleLogger logger;
    ark::tests::TestLuaBindings sb;
    sb.ui = &bridge;
    sb.touch = &touch;
    sb.settings = &registry;
    sb.logger = &logger;
    ark::tests::TestLuaHost lua(std::move(sb));

    // Register Toggle + Slider + ActionButton + on_change listener via unified Lua ark.settings
    std::string err;
    ARK_CHECK(lua.execute_script("demo.settings_mod", 50, R"(
        _G.change_log = {}
        _G.action_hits = 0
        assert(ark.settings.add_category("mods", "Mod 设定", 80))
        assert(ark.settings.add_toggle("s.theme", "mods", "主题风格", "切换预设皮肤", {"原版", "暗夜", "极简"}, 0))
        assert(ark.settings.add_slider("s.bar_alpha", "mods", "判定条透明度", "0.0 ~ 1.0", 0.0, 1.0, 0.5))
        assert(ark.settings.add_action("s.reset", "mods", "重置布局", "恢复默认坐标", function()
            _G.action_hits = _G.action_hits + 1
        end))
        assert(ark.settings.on_change("s.theme", function(id, opt, _f)
            _G.change_log[#_G.change_log + 1] = id .. ":" .. tostring(opt)
        end) > 0)
        local cats = ark.settings.list_categories()
        local items = ark.settings.list_items(nil, "mods")
        assert(#cats == 1 and #items == 3)
        assert(ark.settings.get_float("s.bar_alpha") > 0.49)
    )", &err));

    // Also populate native_store_ with 3 items so SettingsUiInjector's SettingsLayerV2 entry button modal renders them
    ARK_CHECK(registry.register_category({"mods", "Mod 设定", 80, SettingTarget::NativeSettings, ""}));
    {
        SettingItemSpec t{};
        t.id = "n.theme"; t.owner_mod_id = "demo.settings_mod"; t.category = "mods";
        t.title = "主题风格"; t.type = SettingControlType::Toggle; t.options = {"原版", "暗夜", "极简"};
        ARK_CHECK(registry.register_item(std::move(t)));
        SettingItemSpec s{};
        s.id = "n.alpha"; s.owner_mod_id = "demo.settings_mod"; s.category = "mods";
        s.title = "判定条透明度"; s.type = SettingControlType::Slider; s.min_value = 0.0f; s.max_value = 1.0f; s.default_float = 0.5f;
        ARK_CHECK(registry.register_item(std::move(s)));
        SettingItemSpec a{};
        a.id = "n.reset"; a.owner_mod_id = "demo.settings_mod"; a.category = "mods";
        a.title = "重置布局"; a.type = SettingControlType::ActionButton;
        ARK_CHECK(registry.register_item(std::move(a)));
    }

    // Enter SettingsLayerV2 -> entry button injected
    ArkNodeHandle root_h = bridge.register_scene_root(settings_layer, "SettingsLayerV2");
    injector.on_scene_enter("SettingsLayerV2", root_h);
    ARK_CHECK(injector.entry_button_handle() != kInvalidNodeHandle);
    ARK_CHECK(!injector.is_modal_open());

    // Simulate clicking native entry button -> opens Mod Settings modal with 3 rows + modal touch capture!
    // Entry button & label must attach to DialogLayerV2's animated content node with cascade_opacity enabled.
    MockNode* entry_btn_node = nullptr;
    for (const auto& n : ops_raw->owned_nodes) {
        if (n->parent == dialog_content && n->tag.rfind("uibtn:", 0) == 0) {
            entry_btn_node = n.get();
            break;
        }
    }
    ARK_CHECK(entry_btn_node != nullptr);
    ARK_CHECK(entry_btn_node->cascade_opacity);
    ops_raw->simulate_native_click(entry_btn_node);
    ARK_CHECK(injector.is_modal_open());
    ARK_CHECK(touch.has_active_modal());
    ARK_CHECK(injector.rendered_row_count() == 3);

    // Verify dialogbase container is centered with (0.5, 0.5) anchor, dialogtop uses (0.5, 1.0),
    // and slider +/- labels use dark readable ink (not invisible white-on-white).
    MockNode* dialog_base = nullptr;
    MockNode* dialog_top = nullptr;
    bool found_minus_dark = false;
    bool found_plus_dark = false;
    for (const auto& n : ops_raw->owned_nodes) {
        if (n->detached) continue;
        if (n->tag == "sprite:layouts/dialog/dialogbase.png") {
            dialog_base = n.get();
        } else if (n->tag == "sprite:layouts/dialog/dialogtop.png") {
            dialog_top = n.get();
        } else if (n->tag == "label" && n->text == "-") {
            found_minus_dark = (n->color.r < 120 && n->color.g < 120 && n->color.b < 120);
        } else if (n->tag == "label" && n->text == "+") {
            found_plus_dark = (n->color.r < 120 && n->color.g < 120 && n->color.b < 120);
        }
    }
    ARK_CHECK(dialog_base != nullptr);
    ARK_CHECK(std::fabs(dialog_base->anchor.x - 0.5f) < 1e-3f && std::fabs(dialog_base->anchor.y - 0.5f) < 1e-3f);
    ARK_CHECK(std::fabs(dialog_base->pos.x - 640.0f) < 1.0f);
    ARK_CHECK(dialog_top != nullptr && dialog_top->parent == dialog_base);
    ARK_CHECK(std::fabs(dialog_top->anchor.x - 0.5f) < 1e-3f && std::fabs(dialog_top->anchor.y - 1.0f) < 1e-3f);
    ARK_CHECK(found_minus_dark && found_plus_dark);

    // Add a second category with 6 items so category tabs & scrolling both activate
    ARK_CHECK(registry.register_category({"custom", "自定义", 30, SettingTarget::NativeSettings, ""}));
    for (int i = 0; i < 6; ++i) {
        SettingItemSpec item{};
        item.id = "c.item_" + std::to_string(i);
        item.owner_mod_id = "demo.settings_mod";
        item.category = "custom";
        item.title = "自制项 " + std::to_string(i);
        item.description = "测试描述";
        item.type = SettingControlType::Toggle;
        item.options = {"关闭", "打开"};
        item.default_option = 0;
        ARK_CHECK(registry.register_item(std::move(item)));
    }
    injector.close_modal();
    ARK_CHECK(!injector.is_modal_open());
    ARK_CHECK(injector.open_modal());
    // 9 total items -> viewport shows 6 rows cleanly
    ARK_CHECK(injector.rendered_row_count() == 6);

    // Dragging scroll area must move rows without allocating new nodes (zero-allocation scroll!)
    const size_t nodes_before_scroll = ops_raw->owned_nodes.size();
    ARK_CHECK(touch.dispatch_design_touch(0, 640.0f, 360.0f));
    ARK_CHECK(touch.dispatch_design_touch(1, 640.0f, 460.0f));
    ARK_CHECK(touch.dispatch_design_touch(2, 640.0f, 460.0f));
    ARK_CHECK(ops_raw->owned_nodes.size() == nodes_before_scroll);

    // Category filter narrows list to the selected category
    injector.set_active_category("mods");
    ARK_CHECK(injector.active_category() == "mods");
    ARK_CHECK(injector.rendered_row_count() == 3);
    injector.set_active_category("custom");
    ARK_CHECK(injector.rendered_row_count() == 6);
    injector.set_active_category("");
    ARK_CHECK(injector.rendered_row_count() == 6);

    // Trigger toggle option change, slider change, and action button -> verify callbacks & auto-save!
    ARK_CHECK(registry.set_mod_option("demo.settings_mod", "s.theme", 2));
    ARK_CHECK(registry.set_mod_float("demo.settings_mod", "s.bar_alpha", 0.8f));
    ARK_CHECK(registry.trigger_mod_action("demo.settings_mod", "s.reset"));

    ARK_CHECK(lua.execute_script("demo.settings_mod", 50, R"(
        assert(#_G.change_log == 1 and _G.change_log[1] == "s.theme:2")
        assert(_G.action_hits == 1)
        assert(ark.settings.get_option("s.theme") == 2)
        assert(ark.settings.get_float("s.bar_alpha") > 0.79)
    )", &err));

    // Verify auto-persisted settings.cfg reloads cleanly into a fresh registry!
    SettingsRegistry reloaded;
    {
        SettingItemSpec theme_item{};
        theme_item.id = "s.theme";
        theme_item.owner_mod_id = "demo.settings_mod";
        theme_item.category = "mods";
        theme_item.title = "主题风格";
        theme_item.type = SettingControlType::Toggle;
        theme_item.options = {"原版", "暗夜", "极简"};
        reloaded.register_mod_item(std::move(theme_item));

        SettingItemSpec alpha_item{};
        alpha_item.id = "s.bar_alpha";
        alpha_item.owner_mod_id = "demo.settings_mod";
        alpha_item.category = "mods";
        alpha_item.title = "判定条透明度";
        alpha_item.type = SettingControlType::Slider;
        alpha_item.min_value = 0.0f;
        alpha_item.max_value = 1.0f;
        alpha_item.default_float = 0.5f;
        reloaded.register_mod_item(std::move(alpha_item));
    }
    ARK_CHECK(reloaded.load_from_file(cfg_path));
    ARK_CHECK(reloaded.get_mod_option("demo.settings_mod", "s.theme") == 2);
    ARK_CHECK(reloaded.get_mod_float("demo.settings_mod", "s.bar_alpha").value_or(0.0f) > 0.79f);

    // Exit SettingsLayerV2 -> closes modal, pops touch capture, removes all injected nodes!
    injector.on_scene_exit("SettingsLayerV2", root_h);
    ARK_CHECK(!injector.is_modal_open());
    ARK_CHECK(!touch.has_active_modal());
    bridge.cleanup_scene(settings_layer);
    ARK_CHECK(bridge.live_handle_count() == 0);

    fs::remove_all(tmp_dir, ec);
}

// -----------------------------------------------------------------------------
// Test 43 (M2.0): Lifetime-Bound SceneHandle (Retry Safety) & Canonical Ownership
// -----------------------------------------------------------------------------
void test_lifetime_bound_scene_handles_and_canonical_properties() {
    using namespace ark::core;
    using namespace ark::runtime;
    using namespace ark::bindings;

    auto put_ptr = [](std::vector<uint8_t>& buf, size_t off, const void* p) {
        std::memcpy(buf.data() + off, &p, sizeof(p));
    };
    auto put_i32 = [](std::vector<uint8_t>& buf, size_t off, int32_t v) {
        std::memcpy(buf.data() + off, &v, sizeof(v));
    };
    auto put_f32 = [](std::vector<uint8_t>& buf, size_t off, float v) {
        std::memcpy(buf.data() + off, &v, sizeof(v));
    };

    auto ops = std::make_unique<MockNodeOps>();
    MockNodeOps* ops_raw = ops.get();

    auto make_scene = [&](const char* title, const char* artist, int32_t score) {
        struct SceneFixture {
            std::vector<uint8_t> scene_buf;
            std::vector<uint8_t> game_buf;
            std::vector<uint8_t> state_buf;
            MockNode* ui_layer = nullptr;
            MockNode* track_layer = nullptr;
            MockNode* title_lbl = nullptr;
            MockNode* artist_lbl = nullptr;
            MockNode* jacket_img = nullptr;
        };
        auto f = std::make_unique<SceneFixture>();
        f->scene_buf.assign(0x500, 0);
        f->game_buf.assign(0x200, 0);
        f->state_buf.assign(0x200, 0);
        f->ui_layer = ops_raw->alloc_node("UILayer");
        f->track_layer = ops_raw->alloc_node("TrackLayer");
        f->title_lbl = ops_raw->alloc_node("titleLabel-fullnolocalize");
        f->artist_lbl = ops_raw->alloc_node("artistLabel-fullnolocalize");
        f->jacket_img = ops_raw->alloc_node("jacketImage");
        f->title_lbl->text = title;
        f->artist_lbl->text = artist;
        ops_raw->add_child(f->ui_layer, f->title_lbl, 1);
        ops_raw->add_child(f->ui_layer, f->artist_lbl, 1);
        ops_raw->add_child(f->ui_layer, f->jacket_img, 1);

        put_i32(f->state_buf, GameplaySeams::kGameStateScoreOffset, score);
        put_f32(f->state_buf, GameplaySeams::kGameStateHpOffset, 88.5f);
        put_ptr(f->game_buf, GameplaySeams::kGameStateOffset, f->state_buf.data());
        put_ptr(f->scene_buf, GameplaySeams::kGameSceneGameModelOffset, f->game_buf.data());
        put_ptr(f->scene_buf, GameplaySeams::kGameSceneUILayerOffset, f->ui_layer);
        put_ptr(f->scene_buf, GameplaySeams::kGameSceneTrackLayerOffset, f->track_layer);
        return f;
    };

    auto s1 = make_scene("Tempestissimo", "t+pazolite", 9900000);
    auto s2 = make_scene("Tempestissimo", "t+pazolite", 123456);

    CocosBridge bridge(std::move(ops));
    const ArkNodeHandle root1 = bridge.register_scene_root(s1->scene_buf.data(), "GameScene");
    const ArkNodeHandle root2 = bridge.register_scene_root(s2->scene_buf.data(), "GameScene");
    MockNode* results_node = ops_raw->alloc_node("NormalGameResultScene");
    const ArkNodeHandle res_root = bridge.register_scene_root(results_node, "NormalGameResultScene");

    CatalogService catalog;
    catalog.set_asset_reader([](std::string_view vpath) -> std::optional<std::string> {
        if (vpath == "songs/packlist") return R"({"packs":[{"id":"blackfate","name_localized":{"en":"Black Fate"}}]})";
        if (vpath == "songs/songlist") {
            return R"({"songs":[{"id":"tempestissimo","title_localized":{"en":"Tempestissimo"},"artist":"t+pazolite","bpm":"231","bpm_base":231.0,"set":"blackfate","difficulties":[{"ratingClass":2,"rating":10}]}]})";
        }
        return std::nullopt;
    });
    ARK_CHECK(catalog.reload());

    GameplayContext gctx(&bridge);
    gctx.attach_game_scene(s1->scene_buf.data(), "tempestissimo", 2);

    ConsoleLogger logger;
    ark::tests::TestLuaBindings sb;
    sb.ui = &bridge;
    sb.catalog = &catalog;
    sb.gameplay = &gctx;
    sb.logger = &logger;
    ark::tests::TestLuaHost lua(std::move(sb));

    lua.dispatch_scene_enter("GameScene", root1);

    std::string err;
    ARK_CHECK(lua.execute_script("demo.lifecycle", 10, R"LUA(
        -- Legacy top-level scene globals are removed; use direct domain APIs + ark.scenes.{current,of,list}
        assert(ark.GameScene == nil and ark.Now == nil and ark.Results == nil)

        h1 = ark.scenes.current()
        assert(h1 and h1.valid == true and h1.name == "GameScene" and h1.custom == false)
        local gsc1 = assert(ark.game.get_scene(h1.root))
        assert(gsc1.root == h1.root and gsc1.track ~= 0 and gsc1.state.score == 9900000)
        local by_root = ark.scenes.of(h1.root)
        assert(by_root and by_root.valid == true and by_root.root == h1.root)

        -- Mutate HUD display via ark.game.set_metadata while catalog metadata remains immutable
        assert(ark.game.set_metadata(nil, "HUD Display Override", nil, "mod_assets/custom_cover.jpg"))
        assert(gsc1.chart.song_id == "tempestissimo" and gsc1.chart.difficulty == 2)
        assert(gsc1.chart.bpm_base == 231.0)
        local song = assert(ark.catalog.get_song("tempestissimo"))
        assert(song.artist == "t+pazolite")
        assert(ark.catalog.get_jacket_path("tempestissimo", 2) == "songs/tempestissimo/base.jpg")
    )LUA", &err));
    ARK_CHECK(s1->artist_lbl->text == "HUD Display Override");
    ARK_CHECK(s1->jacket_img->texture == "mod_assets/custom_cover.jpg");

    // Overlapping Retry: Scene 2 attaches and enters BEFORE Scene 1 exits!
    gctx.attach_game_scene(s2->scene_buf.data(), "tempestissimo", 2);
    lua.dispatch_scene_enter("GameScene", root2);

    ARK_CHECK(lua.execute_script("demo.lifecycle", 10, R"LUA(
        -- Old scene root h1.root MUST immediately fail lookup on ark.scenes.of & ark.game.get_scene!
        assert(ark.scenes.of(h1.root) == nil)
        assert(ark.game.get_scene(h1.root) == nil)

        -- New scene h2 works cleanly on Scene 2!
        h2 = ark.scenes.current()
        assert(h2 and h2.valid == true and h2.name == "GameScene" and h2.root ~= h1.root)
        local gsc2 = assert(ark.game.get_scene(h2.root))
        assert(gsc2.state.score == 123456)
        assert(ark.game.set_metadata(nil, "Run 2 Artist", nil, nil))
    )LUA", &err));
    ARK_CHECK(s2->artist_lbl->text == "Run 2 Artist");

    // Finish overlapping exit of Scene 1, then exit Scene 2 and enter NormalGameResultScene -> canonical "Results"!
    lua.dispatch_scene_exit("GameScene", root1);
    lua.dispatch_scene_exit("GameScene", root2);
    gctx.detach_game_scene(s2->scene_buf.data());
    lua.dispatch_scene_enter("NormalGameResultScene", res_root);

    ARK_CHECK(lua.execute_script("demo.lifecycle", 10, R"LUA(
        assert(ark.scenes.of(h2.root) == nil)
        assert(ark.game.get_scene() == nil)
        local cur = assert(ark.scenes.current())
        assert(cur.name == "Results" and cur.valid == true)
        local active = ark.scenes.list()
        assert(#active == 1 and active[1].name == "Results" and active[1].valid == true)
    )LUA", &err));

    lua.dispatch_scene_exit("NormalGameResultScene", res_root);
    bridge.cleanup_scene(results_node, false);
    bridge.cleanup_scene(s2->scene_buf.data(), false);
    bridge.cleanup_scene(s1->scene_buf.data(), false);
}

// -----------------------------------------------------------------------------
// Separate Native Settings UI (ark.settings) vs Per-Mod Private Config UI (ark.mod_settings)
// -----------------------------------------------------------------------------
void test_separate_native_vs_mod_private_settings_ui() {
    using namespace ark::core;
    using namespace ark::runtime;
    namespace fs = std::filesystem;

    const fs::path tmp_dir = fs::temp_directory_path() / "ark_test_sep_settings_ui";
    std::error_code ec;
    fs::remove_all(tmp_dir, ec);
    fs::create_directories(tmp_dir, ec);
    const std::string cfg_path = (tmp_dir / "settings.cfg").generic_string();

    auto ops = std::make_unique<MockNodeOps>();
    MockNodeOps* ops_raw = ops.get();
    MockNode* main_menu = ops_raw->alloc_node("MainMenuScene");
    MockNode* settings_layer = ops_raw->alloc_node("SettingsLayerV2");
    CocosBridge bridge(std::move(ops));
    const ArkNodeHandle menu_root = bridge.register_scene_root(main_menu, "MainMenuScene");
    const ArkNodeHandle settings_root = bridge.register_scene_root(settings_layer, "SettingsLayerV2");

    DummyBinaryImage img;
    RttiResolver resolver(img);
    WritableVTableHookBackend hooks;
    ark::core::NativeHookRegistry hook_reg(&img, &hooks);
    TouchRouterService touch(resolver, hook_reg, &bridge);
    SettingsRegistry registry;
    registry.set_persistence_path(cfg_path);
    SettingsUiInjector injector(registry, bridge, &touch);
    ConsoleLogger logger;

    ark::tests::TestLuaBindings sb;
    sb.ui = &bridge;
    sb.touch = &touch;
    sb.settings = &registry;
    sb.settings_ui = &injector;
    sb.logger = &logger;
    ark::tests::TestLuaHost lua(std::move(sb));

    // Mod Alpha registers per-mod settings via unified ark.settings; C++ native_store_ stays isolated
    ARK_CHECK(registry.register_category({"alpha_native", "Alpha Native", 50, SettingTarget::NativeSettings, ""}));
    {
        SettingItemSpec ns{};
        ns.id = "shared_key"; ns.owner_mod_id = "mod.alpha"; ns.category = "alpha_native";
        ns.title = "Native Toggle"; ns.type = SettingControlType::Toggle; ns.options = {"Off", "On"};
        ARK_CHECK(registry.register_item(std::move(ns)));
        ARK_CHECK(registry.set_option("shared_key", 1));
    }
    std::string err;
    ARK_CHECK(lua.execute_script("mod.alpha", 10, R"LUA(
        assert(ark.settings.add_category("cat_a", "常规", 10))
        assert(ark.settings.add_category("cat_b", "高级", 20))
        assert(ark.settings.add_toggle("shared_key", "cat_a", "私有开关", "仅属 mod.alpha", {"关", "开"}, 0))
        assert(ark.settings.add_slider("scale", "cat_b", "缩放比例", "", 0.5, 2.0, 1.0))
        alpha_action_hits = 0
        alpha_change_hits = 0
        assert(ark.settings.add_action("do_thing", "cat_b", "立即执行", "", function()
            alpha_action_hits = alpha_action_hits + 1
        end, "测试"))
        assert(ark.settings.on_change("shared_key", function(id, opt, _f)
            if id == "shared_key" then alpha_change_hits = alpha_change_hits + opt end
        end) > 0)

        assert(ark.settings.has_config() == true)
        assert(ark.settings.has_config("mod.alpha") == true)
        assert(ark.settings.has_config("mod.none") == false)
    )LUA", &err));

    // Mod Beta uses the EXACT same item IDs ("shared_key", "scale") -> ZERO cross-mod or native collision!
    ARK_CHECK(lua.execute_script("mod.beta", 20, R"LUA(
        assert(ark.settings.add_category("main", "主配置", 10))
        assert(ark.settings.add_toggle("shared_key", "main", "Beta 开关", "", {"否", "是"}, 1))
        assert(ark.settings.add_slider("scale", "main", "Beta 缩放", "", 0.5, 2.0, 1.75))

        -- Mutate Alpha's private setting vs Beta's private setting independently
        assert(ark.settings.set_option("shared_key", 0))
        assert(ark.settings.set_option("shared_key", 1, "mod.alpha"))
        assert(ark.settings.set_float("scale", 1.25, "mod.alpha"))

        assert(ark.settings.get_option("shared_key", "mod.alpha") == 1)
        assert(ark.settings.get_option("shared_key", "mod.beta") == 0)
        assert(math.abs(ark.settings.get_float("scale", "mod.alpha") - 1.25) < 1e-4)
        assert(math.abs(ark.settings.get_float("scale", "mod.beta") - 1.75) < 1e-4)
        assert(ark.settings.trigger_action("do_thing", "mod.alpha") == true)
    )LUA", &err));

    ARK_CHECK(lua.execute_script("mod.alpha", 10, R"LUA(
        assert(alpha_change_hits == 1)
        assert(alpha_action_hits == 1)
    )LUA", &err));

    // Verify persistence roundtrip keeps Native (I:/F:) and Per-Mod Private (MI:/MF:) cleanly separated!
    SettingsRegistry reloaded;
    reloaded.register_category({"alpha_native", "Alpha Native", 50, SettingTarget::NativeSettings, ""});
    {
        SettingItemSpec s;
        s.id = "shared_key"; s.owner_mod_id = "mod.alpha"; s.category = "alpha_native";
        s.title = "Native"; s.type = SettingControlType::Toggle; s.options = {"Off", "On"};
        reloaded.register_item(s);
    }
    {
        SettingItemSpec s;
        s.id = "shared_key"; s.owner_mod_id = "mod.alpha"; s.category = "cat_a"; s.title = "Alpha";
        s.type = SettingControlType::Toggle; s.options = {"关", "开"}; s.default_option = 0;
        reloaded.register_mod_item(s);
        SettingItemSpec f;
        f.id = "scale"; f.owner_mod_id = "mod.alpha"; f.category = "cat_b"; f.title = "Alpha Scale";
        f.type = SettingControlType::Slider; f.min_value = 0.5f; f.max_value = 2.0f; f.default_float = 1.0f;
        reloaded.register_mod_item(f);
    }
    {
        SettingItemSpec s;
        s.id = "shared_key"; s.owner_mod_id = "mod.beta"; s.category = "main"; s.title = "Beta";
        s.type = SettingControlType::Toggle; s.options = {"否", "是"}; s.default_option = 1;
        reloaded.register_mod_item(s);
        SettingItemSpec f;
        f.id = "scale"; f.owner_mod_id = "mod.beta"; f.category = "main"; f.title = "Beta Scale";
        f.type = SettingControlType::Slider; f.min_value = 0.5f; f.max_value = 2.0f; f.default_float = 1.75f;
        reloaded.register_mod_item(f);
    }
    ARK_CHECK(reloaded.load_from_file(cfg_path));
    ARK_CHECK(reloaded.get_option("shared_key") == 1);
    ARK_CHECK(reloaded.get_mod_option("mod.alpha", "shared_key") == 1);
    ARK_CHECK(reloaded.get_mod_option("mod.beta", "shared_key") == 0);
    ARK_CHECK(std::fabs(reloaded.get_mod_float("mod.alpha", "scale").value_or(0.0f) - 1.25f) < 1e-3f);
    ARK_CHECK(std::fabs(reloaded.get_mod_float("mod.beta", "scale").value_or(0.0f) - 1.75f) < 1e-3f);

    // Test SettingsUiInjector: disabling bottom-right button suppresses SettingsLayerV2 floating entry
    injector.set_native_settings_button_enabled(false);
    injector.on_scene_enter("SettingsLayerV2", settings_root);
    ARK_CHECK(injector.entry_button_handle() == kInvalidNodeHandle);

    // Open Mod Alpha's private 2-level config modal on MainMenuScene via Lua ark.settings.open_config!
    ARK_CHECK(lua.execute_script("ark.mod_manager", -1000, R"LUA(
        closed_cb_hits = 0
        local ok = ark.settings.open_config("mod.alpha", )LUA" + std::to_string(menu_root) + R"LUA(, "Mod Alpha", function()
            closed_cb_hits = closed_cb_hits + 1
        end)
        assert(ok == true)
        local is_open, active_id = ark.settings.is_config_open()
        assert(is_open == true and active_id == "mod.alpha")
        local cats = ark.settings.list_categories("mod.alpha")
        assert(#cats == 2 and cats[1].id == "cat_a" and cats[2].id == "cat_b")
        local items_b = ark.settings.list_items("mod.alpha", "cat_b")
        assert(#items_b == 2)
    )LUA", &err));
    ARK_CHECK(injector.is_mod_config_open());
    ARK_CHECK(injector.active_mod_config_id() == "mod.alpha");
    ARK_CHECK(injector.rendered_row_count() == 3); // All 3 items of mod.alpha (zero leak from mod.beta!)
    ARK_CHECK(touch.has_active_modal());

    // Switch category tab inside Mod Alpha's private modal -> shows only cat_b (2 rows)
    injector.set_active_category("cat_b");
    ARK_CHECK(injector.rendered_row_count() == 2);

    // Close modal with invoke_on_close=true -> fires Lua callback cleanly!
    injector.close_modal(true);
    ARK_CHECK(!injector.is_mod_config_open());
    ARK_CHECK(!touch.has_active_modal());
    ARK_CHECK(lua.execute_script("ark.mod_manager", -1000, "assert(closed_cb_hits == 1)", &err));

    // Re-open and verify unregister_mod("mod.alpha") closes modal & removes ONLY mod.alpha's items
    ARK_CHECK(injector.open_mod_config("mod.alpha", menu_root, "Mod Alpha"));
    ARK_CHECK(injector.is_mod_config_open());
    injector.unregister_mod("mod.alpha");
    registry.unregister_mod("mod.alpha");
    ARK_CHECK(!injector.is_mod_config_open());
    ARK_CHECK(!registry.has_mod_config("mod.alpha"));
    ARK_CHECK(registry.has_mod_config("mod.beta"));

    bridge.cleanup_scene(settings_layer, false);
    bridge.cleanup_scene(main_menu, false);
    fs::remove_all(tmp_dir, ec);
}

void test_touch_drag_passthrough_blank_exit_and_settings_mod_manager() {
    using namespace ark::core;
    using namespace ark::runtime;
    namespace fs = std::filesystem;

    // 1. TouchRouterService generic drag filter passthrough + button priority over full-screen drag_rect
    {
        auto ops = std::make_unique<MockNodeOps>();
        MockNodeOps* ops_raw = ops.get();
        ops_raw->visible_size = {1280.0f, 720.0f};
        CocosBridge ui(std::move(ops));
        DummyBinaryImage img;
        RttiResolver resolver(img);
        WritableVTableHookBackend hooks;
        ark::core::NativeHookRegistry hook_reg(&img, &hooks);
        TouchRouterService touch(resolver, hook_reg, &ui);
        MockNode* scene = ops_raw->alloc_node("GameScene");
        scene->ignore_anchor = true;
        const ArkNodeHandle root_h = ui.register_scene_root(scene, "GameScene");
        ARK_CHECK(root_h != kInvalidNodeHandle);

        ark::tests::TestLuaBindings bindings;
        bindings.ui = &ui;
        bindings.touch = &touch;
        ark::tests::TestLuaHost lua(std::move(bindings));

        // Full-screen drag_rect that returns false in top-right corner [x >= 1100, y >= 620]
        // (matching judgement_bar_mod calibration drag passthrough!)
        std::string err;
        ARK_CHECK(lua.execute_script("demo.drag_mod", 10,
            "local root = " + std::to_string(root_h) + "\n" + R"LUA(
            _G.drag_hits = 0
            _G.passthrough_hits = 0
            _G.drag_id = ark.ui.register_drag_rect(root, 640, 360, 1280, 720, false, function(phase, x, y, _dx, _dy)
                if phase == 0 and x >= 1100 and y >= 620 then
                    _G.passthrough_hits = _G.passthrough_hits + 1
                    return false
                end
                _G.drag_hits = _G.drag_hits + 1
            end)
            assert(_G.drag_id > 0)
        )LUA", &err));

        // Tap inside passthrough corner BEFORE any button is registered -> MUST NOT consume!
        ARK_CHECK(!touch.dispatch_design_touch(0, 1200.0f, 680.0f));
        ARK_CHECK(!touch.dispatch_design_touch(2, 1200.0f, 680.0f));

        // Tap center -> MUST consume and fire drag callback!
        ARK_CHECK(touch.dispatch_design_touch(0, 640.0f, 360.0f));
        ARK_CHECK(touch.dispatch_design_touch(1, 640.0f, 400.0f));
        ARK_CHECK(touch.dispatch_design_touch(2, 640.0f, 400.0f));
        ARK_CHECK(lua.execute_script("demo.drag_mod", 10,
            "assert(_G.passthrough_hits == 1 and _G.drag_hits == 3)", &err));

        // Now register a TouchRouterService button at top-right (just like GameplayContext blank sandbox Exit!)
        // Even if a mod's full-screen drag_rect does NOT return false, the button MUST win!
        int exit_clicks = 0;
        const ArkNodeHandle exit_btn = ui.create_sprite("ark:blank_sandbox", root_h, "btn_danger.png", 120);
        ui.set_position(exit_btn, 1206.0f, 680.0f);
        ui.set_content_size(exit_btn, 112.0f, 44.0f);
        const uint64_t exit_tid = touch.register_button(
            "ark:blank_sandbox", scene, exit_btn, DesignRect{1206.0f, 680.0f, 112.0f, 44.0f}, false,
            [&]() { ++exit_clicks; });
        ARK_CHECK(exit_tid != 0);

        // Register a second greedy full-screen drag_rect that ALWAYS returns true
        int greedy_drags = 0;
        const uint64_t greedy_id = touch.register_drag_area(
            "demo.greedy_drag", scene, kInvalidNodeHandle, DesignRect{640.0f, 360.0f, 1280.0f, 720.0f}, false,
            [&](int, float, float, float, float) { ++greedy_drags; });
        ARK_CHECK(greedy_id != 0);

        // Tap top-right Exit button -> Exit button wins, greedy drag NOT invoked!
        ARK_CHECK(touch.dispatch_design_touch(0, 1206.0f, 680.0f));
        ARK_CHECK(touch.dispatch_design_touch(2, 1206.0f, 680.0f));
        ARK_CHECK(exit_clicks == 1);
        ARK_CHECK(greedy_drags == 0);

        // Tap center -> greedy drag wins!
        ARK_CHECK(touch.dispatch_design_touch(0, 500.0f, 300.0f));
        ARK_CHECK(touch.dispatch_design_touch(2, 500.0f, 300.0f));
        ARK_CHECK(greedy_drags == 2);

        touch.unregister_button(exit_tid);
        touch.unregister_scroll_area(greedy_id);
        ui.cleanup_scene(scene, false);
    }

    // 2. Built-in ark.mod_manager injects "Mod 管理" into SettingsLayerV2 animated container,
    //    opens Mod Manager hosted on SettingsLayerV2, renders "配置" button, and cleans up on exit!
    {
        const fs::path tmp = fs::temp_directory_path() / "ark_test_settings_mod_manager";
        std::error_code ec;
        fs::remove_all(tmp, ec);
        const fs::path mods_dir = tmp / "mods";
        const fs::path demo_dir = mods_dir / "demo.cfg_mod";
        fs::create_directories(demo_dir, ec);
        {
            std::ofstream(demo_dir / "mod.json") << R"({
                "id": "demo.cfg_mod",
                "name": "Demo Configurable Mod",
                "version": "1.0.0",
                "entry_script": "main.lua",
                "priority": 10
            })";
            std::ofstream(demo_dir / "main.lua") << R"LUA(
                ark.settings.add_category("general", "常规", 10)
                ark.settings.add_toggle("enabled", "general", "启用功能", "", {"关", "开"}, 1)
            )LUA";
        }

        auto ops = std::make_unique<MockNodeOps>();
        MockNodeOps* ops_raw = ops.get();
        ops_raw->visible_size = {1280.0f, 720.0f};
        MockNode* settings_layer = ops_raw->alloc_node("SettingsLayerV2");
        settings_layer->ignore_anchor = true;
        MockNode* dialog_content = ops_raw->alloc_node("DialogV2Content");
        dialog_content->pos = {640.0f, 360.0f};
        dialog_content->size = {1280.0f, 720.0f};
        ops_raw->add_child(settings_layer, dialog_content, 0);
        ops_raw->dialog_v2_content_map[settings_layer] = dialog_content;

        CocosBridge ui(std::move(ops));
        TweenEngine fx(ui);
        DummyBinaryImage img;
        RttiResolver resolver(img);
        WritableVTableHookBackend hooks;
        ark::core::NativeHookRegistry hook_reg(&img, &hooks);
        TouchRouterService touch(resolver, hook_reg, &ui);
        SettingsRegistry reg;
        SettingsUiInjector injector(reg, ui, &touch);
        injector.set_native_settings_button_enabled(false);
        VirtualFileSystem vfs(nullptr);
        CrashGuard cg((tmp / "cache").generic_string());
        cg.begin_boot();

        ark::tests::TestLuaBindings bindings;
        bindings.ui = &ui;
        bindings.fx = &fx;
        bindings.touch = &touch;
        bindings.settings = &reg;
        bindings.settings_ui = &injector;
        bindings.vfs = &vfs;
        bindings.crash_guard = &cg;

        ark::tests::TestLuaHost lua(std::move(bindings));

        HotReloadConfig hrc;
        hrc.mods_root_dir = mods_dir.generic_string();
        hrc.state_file_path = (tmp / "mods_state.dat").generic_string();
        hrc.system_mods_root_dir = (tmp / "system").generic_string();
        hrc.provision_builtin_manager = [](std::string_view dir) {
            return extract_builtin_mods(std::string(dir), false);
        };
        hrc.on_mod_unload = [&](std::string_view mid) {
            ui.remove_nodes_for_mod(mid);
            fx.unregister_mod(mid);
            touch.unregister_mod(mid);
            reg.unregister_mod(mid);
            injector.unregister_mod(mid);
        };
        hrc.vfs = &vfs;
        hrc.crash_guard = &cg;
        hrc.script_engine = &lua;
        HotReloadManager mgr(std::move(hrc));
        lua.set_manager_bindings(&mgr, &cg);

        // Load mods including auto-provisioned built-in ark.mod_manager (v0.4.0)
        const auto init_res = mgr.load_initial_mods();
        ARK_CHECK(init_res.loaded >= 2);
        ARK_CHECK(reg.has_mod_config("demo.cfg_mod"));

        // Enter SettingsLayerV2 -> ark.mod_manager must inject "Mod 管理" button inside dialog_content!
        const ArkNodeHandle settings_h = ui.register_scene_root(settings_layer, "SettingsLayerV2");
        lua.dispatch_scene_enter("SettingsLayerV2", settings_h);

        MockNode* mod_mgr_entry_btn = nullptr;
        bool found_mod_mgr_label = false;
        for (const auto& n : ops_raw->owned_nodes) {
            if (n->detached) continue;
            if (n->tag.find("uibtn:img/1080/ark_mod_manager/btn_primary") != std::string::npos &&
                n->parent == dialog_content) {
                mod_mgr_entry_btn = n.get();
            }
            if (n->tag == "label" && n->text == "Mod 管理" && n->parent == dialog_content) {
                found_mod_mgr_label = true;
            }
        }
        ARK_CHECK(mod_mgr_entry_btn != nullptr);
        ARK_CHECK(found_mod_mgr_label);
        ARK_CHECK(!touch.has_active_modal());

        // Tap "Mod 管理" -> opens Mod Manager modal directly on top of SettingsLayerV2!
        ops_raw->simulate_native_click(mod_mgr_entry_btn);
        ARK_CHECK(touch.has_active_modal());
        bool found_cfg_label = false;
        for (const auto& n : ops_raw->owned_nodes) {
            if (!n->detached && n->tag == "label" && n->text == "配置") {
                found_cfg_label = true;
                break;
            }
        }
        ARK_CHECK(found_cfg_label);

        // Exit SettingsLayerV2 -> closes Mod Manager modal & removes entry button cleanly!
        lua.dispatch_scene_exit("SettingsLayerV2", settings_h);
        ARK_CHECK(!touch.has_active_modal());
        ARK_CHECK(mod_mgr_entry_btn->detached);

        ui.cleanup_scene(settings_layer, false);
        fs::remove_all(tmp, ec);
    }
}


ARK_REGISTER_TEST(ui_ipc, test_cocos_bridge_handles_bar_and_scene_cleanup);
ARK_REGISTER_TEST(ui_ipc, test_tween_engine_easings_effects_and_scene_cancel);
ARK_REGISTER_TEST(ui_ipc, test_scene_lifecycle_and_settings_registry);
ARK_REGISTER_TEST(ui_ipc, test_lua54_custom_gauge_overlay_mod_end_to_end);
ARK_REGISTER_TEST(ui_ipc, test_touch_router_glview_transform_and_modal_swallow);

void test_wasm_draw_batch_benchmark() {
    using namespace ark::runtime;
    using Clock = std::chrono::steady_clock;
    auto ops = std::make_unique<MockNodeOps>();
    auto* scene = ops->alloc_node("DrawBenchmark");
    CocosBridge bridge(std::move(ops));
    const auto root = bridge.register_scene_root(scene, "DrawBenchmark");
    const auto node = bridge.create_draw_node("draw.bench", root, 0);
    ARK_CHECK(node != kInvalidNodeHandle);

    // run(low, high) submits a 20,400-byte linear-memory buffer as 1,020 vertices.
    auto bytes = std::vector<uint8_t>{0, 'a', 's', 'm', 1, 0, 0, 0,
        1, 14, 2, 0x60, 3, 0x7e, 0x7f, 0x7f, 1, 0x7f, 0x60, 2, 0x7f, 0x7f, 1, 0x7f,
        2, 30, 1, 3, 'a', 'r', 'k', 22};
    const std::string_view name = "draw_replace_triangles";
    bytes.insert(bytes.end(), name.begin(), name.end());
    const uint8_t tail[] = {0, 0, 3, 2, 1, 1, 5, 4, 1, 1, 1, 1, 7, 7, 1, 3, 'r', 'u', 'n', 0, 1,
        10, 22, 1, 20, 0, 0x20, 0, 0xad, 0x20, 1, 0xad, 0x42, 32, 0x86, 0x84,
        0x41, 0, 0x41, 0xb0, 0x9f, 0x01, 0x10, 0, 0x0b};
    bytes.insert(bytes.end(), std::begin(tail), std::end(tail));
    WasmImportBindings imports;
    imports.handle = make_wasm_domain_handler({.ui = &bridge});
    imports.on_main_thread = [] { return true; };
    WasmHostService wasm(IWasmHostPort::kDefaultFuel, std::move(imports));
    std::string error;
    ARK_CHECK(wasm.load_bytes("draw.bench", std::move(bytes), 1, error, ARK_CAP_PLATFORM_UI));

    ark::tests::TestLuaBindings bindings;
    bindings.ui = &bridge;
    ark::tests::TestLuaHost lua(std::move(bindings));
    constexpr int kSamples = 48;
    const std::string script = "local node=" + std::to_string(node) + R"(
        local points = {{x=0,y=0}, {x=1,y=0}, {x=0,y=1}}
        for _ = 1, 48 do
            assert(ark.ui.draw_clear(node))
            for i = 1, 340 do assert(ark.ui.draw_poly(node, points, 255, 255, 255, 255)) end
        end
    )";
    const std::array args{static_cast<uint32_t>(node), static_cast<uint32_t>(node >> 32)};
    uint32_t result = 0;
    bool trapped = false;
    ARK_CHECK(wasm.call_i32("draw.bench", "run", args, result, trapped, error) && result == 1);
    ARK_CHECK(bridge.draw_vertex_count(node) == 1020);
    const auto wasm_start = Clock::now();
    for (int i = 0; i < kSamples; ++i) {
        ARK_CHECK(wasm.call_i32("draw.bench", "run", args, result, trapped, error) && result == 1);
    }
    const auto wasm_time = Clock::now() - wasm_start;
    const auto lua_start = Clock::now();
    ARK_CHECK(lua.execute_script("draw.bench", 0, script, &error));
    const auto lua_time = Clock::now() - lua_start;
    ARK_CHECK(bridge.draw_vertex_count(node) == 1020);
    const auto wasm_us = std::chrono::duration<double, std::micro>(wasm_time).count() / kSamples;
    const auto lua_us = std::chrono::duration<double, std::micro>(lua_time).count() / kSamples;
    std::cout << "DrawNode host mock, 1020 vertices per frame: WASM " << wasm_us
              << " us, Lua tables " << lua_us << " us, " << lua_us / wasm_us << "x\n";
}

ARK_REGISTER_TEST(ui_ipc, test_draw_node_vector_graphics_and_judgement_bar_mod);
ARK_REGISTER_TEST(ui_ipc, test_wasm_draw_batch_benchmark);
ARK_REGISTER_TEST(ui_ipc, test_settings_ui_injector_and_extended_settings_lua);
ARK_REGISTER_TEST(ui_ipc, test_lifetime_bound_scene_handles_and_canonical_properties);
ARK_REGISTER_TEST(ui_ipc, test_separate_native_vs_mod_private_settings_ui);
ARK_REGISTER_TEST(ui_ipc, test_touch_drag_passthrough_blank_exit_and_settings_mod_manager);

} // namespace ark::tests
