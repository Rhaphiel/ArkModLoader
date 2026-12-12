#include "support/test_assert.hpp"
#include "support/test_files.hpp"
#include "support/test_elf.hpp"
#include "support/test_host_fixtures.hpp"
#include "support/test_lua_host.hpp"
#include "support/test_nodes.hpp"
#include "support/test_vfs_fixtures.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "ark/core/manifest.hpp"
#include "ark/core/rtti_resolver.hpp"
#include "ark/core/vfs.hpp"
#include "builtin_mod_bundle.hpp"
#include "data/zip_archive.hpp"
#include "mod_discovery/hot_reload_manager.hpp"
#include "mod_discovery/mod_scanner.hpp"
#include "platform_bridge/platform_bridge_service.hpp"
#include "safety_service/crash_guard.hpp"
#include "script_host/lua_script_host.hpp"
#include "storage_service/mod_storage_service.hpp"
#include "storage_service/settings_registry.hpp"
#include "ui_service/cocos_bridge.hpp"
#include "ui_service/layout_engine.hpp"
#include "ui_service/native_menu_service.hpp"
#include "ui_service/settings_ui_injector.hpp"
#include "ui_service/touch_router_service.hpp"
#include "ui_service/ui_tree_service.hpp"

namespace ark::tests {

namespace fs = std::filesystem;
using files::make_temp_dir;
using files::read_text_file;
using files::write_text_file;

// -----------------------------------------------------------------------------
// Test 1: Native Escape Hatch Flags (One-Shot Safe Mode + Disable Recent Mod)
// -----------------------------------------------------------------------------
void test_escape_hatch_safe_mode_and_disable_recent_mod() {
    using namespace ark::runtime;

    const fs::path tmp = make_temp_dir("ark_escape_hatch");
    const fs::path cache_dir = tmp / "cache";
    const fs::path mods_dir = tmp / "mods";
    const fs::path import_dir = tmp / "import";
    const fs::path state_file = tmp / "mods_state.dat";
    fs::create_directories(cache_dir);
    fs::create_directories(mods_dir);

    // 1. One-shot safe mode via CrashGuard::schedule_one_shot_safe_mode (ARKDOC JSON)
    {
        CrashGuard cg(cache_dir.string());
        ARK_CHECK(cg.schedule_one_shot_safe_mode("Three-finger escape hatch"));
        ARK_CHECK(fs::exists(cg.force_safe_mode_flag_path()));

        const auto boot1 = cg.begin_boot();
        ARK_CHECK(boot1.safe_mode);
        ARK_CHECK(boot1.safe_mode_reason.find("Three-finger") != std::string::npos);
        // Flag must be consumed after the one-shot boot so next boot recovers automatically
        ARK_CHECK(!fs::exists(cg.force_safe_mode_flag_path()));
        cg.mark_boot_stable();

        const auto boot2 = cg.begin_boot();
        ARK_CHECK(!boot2.safe_mode);
        cg.mark_boot_stable();
    }

    // 2. Plain-text force_safe_mode.flag written directly by Java/ObjC fallback when C++ is hung
    {
        CrashGuard cg(cache_dir.string());
        write_text_file(cg.force_safe_mode_flag_path(), "native_ui_escape_hatch\n");
        const auto boot1 = cg.begin_boot();
        ARK_CHECK(boot1.safe_mode);
        ARK_CHECK(!fs::exists(cg.force_safe_mode_flag_path()));
        cg.mark_boot_stable();

        const auto boot2 = cg.begin_boot();
        ARK_CHECK(!boot2.safe_mode);
        cg.mark_boot_stable();
    }

    // 3. Disable most recently modified external mod via escape-hatch flag & direct API
    {
        write_text_file(tmp / "system" / "ark.mod_manager" / "mod.json",
                        R"({"manifest_version":2,"id":"ark.mod_manager","name":"Mgr","version":"1.2.0","loader_api":"^1.0.0","priority":-1000,"entry_script":"main.lua"})");
        write_text_file(tmp / "system" / "ark.mod_manager" / "main.lua", "MGR_OK = true\n");

        write_text_file(mods_dir / "demo.older" / "mod.json",
                        R"({"manifest_version":2,"id":"demo.older","name":"Older","version":"1.0.0","loader_api":"^1.0.0","entry_script":"main.lua"})");
        write_text_file(mods_dir / "demo.older" / "main.lua", "OLDER_OK = true\n");

        std::this_thread::sleep_for(std::chrono::milliseconds(40));

        write_text_file(mods_dir / "demo.newest" / "mod.json",
                        R"({"manifest_version":2,"id":"demo.newest","name":"Newest","version":"1.0.0","loader_api":"^1.0.0","entry_script":"main.lua"})");
        write_text_file(mods_dir / "demo.newest" / "main.lua", "NEWEST_OK = true\n");
        // Ensure deterministic timestamp separation even on coarse filesystems
        std::error_code ec;
        const auto older_t = fs::last_write_time(mods_dir / "demo.older" / "mod.json", ec);
        if (!ec) {
            fs::last_write_time(mods_dir / "demo.newest" / "mod.json", older_t + std::chrono::seconds(10), ec);
            fs::last_write_time(mods_dir / "demo.newest" / "main.lua", older_t + std::chrono::seconds(10), ec);
        }

        CrashGuard cg(cache_dir.string());
        ARK_CHECK(cg.schedule_disable_recent_mod());
        ARK_CHECK(fs::exists(cg.disable_recent_mod_flag_path()));

        core::VirtualFileSystem vfs;
        LuaScriptHost lua;
        HotReloadConfig hrc;
        hrc.base_files_dir = tmp.string();
        hrc.mods_root_dir = mods_dir.string();
        hrc.system_mods_root_dir = (tmp / "system").string();
        hrc.import_dir = import_dir.string();
        hrc.state_file_path = state_file.string();
        hrc.vfs = &vfs;
        hrc.script_engine = &lua;
        hrc.crash_guard = &cg;

        HotReloadManager mgr(std::move(hrc));
        const auto init_res = mgr.load_initial_mods();
        ARK_CHECK(!fs::exists(cg.disable_recent_mod_flag_path()));
        ARK_CHECK(init_res.discovered == 3);

        // demo.newest must have been disabled before loading, while demo.older & ark.mod_manager remain enabled!
        bool older_loaded = false, newest_enabled = true, mgr_loaded = false;
        for (const auto& m : mgr.list_mods()) {
            if (m.id == "demo.older") older_loaded = m.loaded;
            if (m.id == "demo.newest") newest_enabled = m.enabled;
            if (m.id == "ark.mod_manager") mgr_loaded = m.loaded;
        }
        ARK_CHECK(mgr_loaded);
        ARK_CHECK(older_loaded);
        ARK_CHECK(!newest_enabled);

        // Calling disable_most_recent_mod() directly disables demo.older next
        std::string disabled_id, err;
        ARK_CHECK(mgr.disable_most_recent_mod(&disabled_id, &err));
        ARK_CHECK(disabled_id == "demo.older");

        // Now only ark.mod_manager is enabled -> MUST refuse to disable protected manager!
        disabled_id.clear();
        ARK_CHECK(!mgr.disable_most_recent_mod(&disabled_id, &err));
    }

    std::error_code ec;
    fs::remove_all(tmp, ec);
}

// -----------------------------------------------------------------------------
// Test 3: ark.node-ids Semantic Tagging + Inspector hit_test_node
// -----------------------------------------------------------------------------
void test_node_ids_and_hit_test_inspector() {
    using namespace ark::runtime;

    auto ops = std::make_unique<MockNodeOps>();
    MockNodeOps* ops_raw = ops.get();
    CocosBridge bridge(std::move(ops));
    LayoutEngine layout(bridge);
    UiTreeService ui_tree(&bridge);
    ui_tree.set_layout_engine(&layout);
    bridge.set_children_changed_callback([&](ArkNodeHandle p) { layout.on_children_changed(p); });
    bridge.set_node_invalidated_callback([&](ArkNodeHandle h, void* raw) {
        layout.on_node_invalidated(h);
        ui_tree.on_raw_node_invalidated(raw);
    });

    // Build MainMenuScene with TopBar, customizeButton, playButton, and overlapping siblings for hit-test
    MockNode* scene = ops_raw->alloc_node("MainMenuScene");
    scene->ignore_anchor = true;
    scene->size = {1280.0f, 720.0f};

    MockNode* top_bar = ops_raw->alloc_node("TopBar");
    top_bar->size = {1280.0f, 56.0f};
    top_bar->pos = {640.0f, 692.0f};
    ops_raw->add_child(scene, top_bar, 10);
    scene->named_children["TopBar"] = top_bar;

    MockNode* cust_btn = ops_raw->alloc_node("customizeButton");
    cust_btn->size = {122.67f, 90.0f};
    cust_btn->pos = {85.0f, 80.0f};
    ops_raw->add_child(scene, cust_btn, 0);
    scene->named_children["customizeButton"] = cust_btn;

    MockNode* play_btn = ops_raw->alloc_node("playButton");
    play_btn->size = {260.0f, 90.0f};
    play_btn->pos = {640.0f, 360.0f};
    ops_raw->add_child(scene, play_btn, 5);
    scene->named_children["playButton"] = play_btn;

    ArkNodeHandle root = bridge.register_scene_root(scene, "MainMenuScene");
    ui_tree.inject_scene_node_ids("MainMenuScene", root);

    // Core semantic IDs must resolve cleanly without mutating existing Cocos node names!
    const ArkNodeHandle h_root = ui_tree.get_by_id("ark:main-menu/root", root);
    const ArkNodeHandle h_cust = ui_tree.get_by_id("ark:main-menu/customize-button", root);
    const ArkNodeHandle h_play = ui_tree.get_by_id("ark:main-menu/play-button", root);
    const ArkNodeHandle h_bar  = ui_tree.get_by_id("ark:main-menu/bottom-actions", root);
    const ArkNodeHandle h_tb   = ui_tree.get_by_id("ark:top-bar/root", root);
    const ArkNodeHandle h_tbr  = ui_tree.get_by_id("ark:top-bar/right-actions", root);
    ARK_CHECK(h_root == root);
    ARK_CHECK(h_cust != kInvalidNodeHandle && bridge.raw_node_of(h_cust) == cust_btn);
    ARK_CHECK(h_play != kInvalidNodeHandle && bridge.raw_node_of(h_play) == play_btn);
    ARK_CHECK(h_bar != kInvalidNodeHandle);
    ARK_CHECK(h_tb != kInvalidNodeHandle && bridge.raw_node_of(h_tb) == top_bar);
    ARK_CHECK(h_tbr != kInvalidNodeHandle);
    ARK_CHECK(cust_btn->tag == "customizeButton"); // Existing Cocos _name preserved!
    ARK_CHECK(ui_tree.get_node_id(h_play) == "ark:main-menu/play-button");
    ARK_CHECK(ui_tree.list_node_ids(root).size() >= 6);

    // Hit-test z-order precedence + ignoring `ark:inspector/*` HUD nodes!
    ArkNodeHandle lower = bridge.create_sprite("mod.a", root, "img/white.png", 20);
    bridge.set_content_size(lower, 120.0f, 60.0f);
    bridge.set_position(lower, 500.0f, 300.0f);
    ARK_CHECK(ui_tree.set_node_id(lower, "mod.a:panel-lower"));

    ArkNodeHandle upper = bridge.create_sprite("mod.b", root, "img/white.png", 30);
    bridge.set_content_size(upper, 120.0f, 60.0f);
    bridge.set_position(upper, 500.0f, 300.0f);
    ARK_CHECK(ui_tree.set_node_id(upper, "mod.b:panel-upper"));

    ArkNodeHandle inspector_hud = bridge.create_sprite("ark.mod_manager", root, "img/white.png", 999);
    bridge.set_content_size(inspector_hud, 400.0f, 200.0f);
    bridge.set_position(inspector_hud, 500.0f, 300.0f);
    ARK_CHECK(ui_tree.set_node_id(inspector_hud, "ark:inspector/overlay"));

    const auto hit = ui_tree.hit_test_node(500.0f, 300.0f, root);
    ARK_CHECK(hit.has_value());
    ARK_CHECK(hit->node_id == "mod.b:panel-upper"); // Beats lower (z=20) AND skips ark:inspector/overlay (z=999)!

    // SongSelectScene, PauseLayer, SettingsLayerV2, NormalGameResultScene IDs
    for (const auto& [scene_nm, expected_id] : std::vector<std::pair<const char*, const char*>>{
             {"SongSelectScene", "ark:song-select/root"},
             {"PauseLayer", "ark:pause/root"},
             {"SettingsLayerV2", "ark:settings/root"},
             {"NormalGameResultScene", "ark:result/root"},
         }) {
        MockNode* sc = ops_raw->alloc_node(scene_nm);
        ArkNodeHandle sh = bridge.register_scene_root(sc, scene_nm);
        ui_tree.inject_scene_node_ids(scene_nm, sh);
        ARK_CHECK(ui_tree.get_by_id(expected_id, sh) == sh);
        ui_tree.on_scene_will_exit(sc);
        bridge.cleanup_scene(sc, false);
    }

    ui_tree.on_scene_will_exit(scene);
    bridge.cleanup_scene(scene, false);
}

// -----------------------------------------------------------------------------
// Test 4: AxisLayout, AnchorLayout, Safe Area Insets & Multi-Mod Zero Overlap
// -----------------------------------------------------------------------------
void test_axis_anchor_layout_safe_area_and_zero_overlap() {
    using namespace ark::runtime;

    auto ops = std::make_unique<MockNodeOps>();
    MockNodeOps* ops_raw = ops.get();
    CocosBridge bridge(std::move(ops));
    LayoutEngine layout(bridge);
    UiTreeService ui_tree(&bridge);
    ui_tree.set_layout_engine(&layout);
    bridge.set_children_changed_callback([&](ArkNodeHandle p) { layout.on_children_changed(p); });

    // 1. Safe Area Insets override -> PlatformBridgeService -> LayoutEngine + Lua
    const fs::path tmp = make_temp_dir("ark_layout_safe");
    PlatformBridgeService pb((tmp / "store").string(), (tmp / "stage").string());
    pb.set_visible_size_provider([&]() -> std::pair<float, float> {
        const auto sz = bridge.get_visible_size();
        return {sz.x, sz.y};
    });
    pb.set_safe_area_insets_override(SafeAreaInsets{36.0f, 24.0f, 48.0f, 48.0f});
    const auto ins = pb.get_safe_area_insets();
    ARK_CHECK(std::fabs(ins.top - 36.0f) < 0.01f);
    ARK_CHECK(std::fabs(ins.left - 48.0f) < 0.01f);
    layout.set_safe_area_provider([&]() -> LayoutSafeAreaInsets {
        const auto s = pb.get_safe_area_insets();
        return LayoutSafeAreaInsets{s.top, s.bottom, s.left, s.right};
    });

    // 2. AnchorLayout with SafeAreaInsets
    MockNode* scene = ops_raw->alloc_node("MainMenuScene");
    scene->ignore_anchor = true;
    scene->size = {1280.0f, 720.0f};
    ArkNodeHandle root = bridge.register_scene_root(scene, "MainMenuScene");

    ArkNodeHandle hud = ui_tree.create_container("demo.hud", root, 20);
    bridge.set_anchor(hud, 0.0f, 0.0f);
    bridge.set_position(hud, 0.0f, 0.0f);
    bridge.set_content_size(hud, 1280.0f, 720.0f);

    AnchorLayoutSpec anchor_spec{};
    anchor_spec.margin_top = 10.0f;
    anchor_spec.margin_left = 12.0f;
    anchor_spec.margin_right = 12.0f;
    anchor_spec.margin_bottom = 10.0f;
    anchor_spec.respect_safe_area = true;
    ARK_CHECK(layout.set_anchor_layout(hud, anchor_spec, false));

    ArkNodeHandle badge_tl = bridge.create_sprite("demo.hud", hud, "img/white.png", 1);
    bridge.set_content_size(badge_tl, 100.0f, 40.0f);
    ARK_CHECK(layout.set_anchor_child_constraint(hud, badge_tl, AnchorChildConstraint{LayoutAnchor::TopLeft, 0.0f, 0.0f}));
    ARK_CHECK(layout.update_layout(hud));
    const auto tl_pos = bridge.get_position(badge_tl);
    ARK_CHECK(tl_pos.has_value());
    // Left inset (48) + margin (12) + half width (50) = 110; Top: 720 - 36 - 10 - 20 = 654
    ARK_CHECK(std::fabs(tl_pos->x - 110.0f) < 0.5f);
    ARK_CHECK(std::fabs(tl_pos->y - 654.0f) < 0.5f);

    // 3. Multi-Mod Zero-Overlap in `ark:main-menu/bottom-actions`, Early onEnter + CSB Non-Duplication & Idempotent auto_scale!
    // 3a. Simulate Arcaea's actual lifecycle where MainMenuScene::onEnter() runs BEFORE MainMenuScene::init():
    // fallback bar must already sit past customizeButton's native [23.7..146.3] footprint, and loading
    // MainMenu.csb must NOT overwrite `ark:main-menu/root` or spawn a duplicate bar inside the CSB layer.
    ui_tree.inject_scene_node_ids("MainMenuScene", root);
    const ArkNodeHandle early_bar = ui_tree.get_by_id("ark:main-menu/bottom-actions", root);
    ARK_CHECK(early_bar != kInvalidNodeHandle);
    const auto early_bar_pos = bridge.get_position(early_bar);
    ARK_CHECK(early_bar_pos.has_value() && early_bar_pos->x >= 147.0f);

    MockNode* csb_layer = ops_raw->alloc_node("Layer");
    MockNode* solo_btn = ops_raw->alloc_node("soloButton");
    ops_raw->add_child(csb_layer, solo_btn, 0);
    csb_layer->named_children["soloButton"] = solo_btn;
    ui_tree.inject_csb_node_ids("layouts/mainmenu/MainMenu.csb", csb_layer, scene);
    ARK_CHECK(ui_tree.get_by_id("ark:main-menu/root", root) == root);
    ARK_CHECK(ui_tree.get_by_id("ark:main-menu/bottom-actions", root) == early_bar);
    ARK_CHECK(csb_layer->children.size() == 1); // No duplicate bar created inside MainMenu.csb!
    ops_raw->add_child(scene, csb_layer, 0);

    // 3b. Now simulate MainMenuScene::init() completing with customizeButton added after onEnter.
    MockNode* cust = ops_raw->alloc_node("customizeButton");
    cust->size = {122.67f, 90.0f};
    cust->pos = {85.0f, 80.0f};
    ops_raw->add_child(scene, cust, 0);
    scene->named_children["customizeButton"] = cust;
    ui_tree.inject_scene_node_ids("MainMenuScene", root);

    const ArkNodeHandle bar = ui_tree.get_by_id("ark:main-menu/bottom-actions", root);
    ARK_CHECK(bar != kInvalidNodeHandle && bar == early_bar);
    const auto bar_pos = bridge.get_position(bar);
    ARK_CHECK(bar_pos.has_value() && std::fabs(bar_pos->x - 147.335f) < 0.5f && std::fabs(bar_pos->y - 80.0f) < 0.5f);

    // 3c. Explicit set_scale() after child creation must be respected by subsequent update_layout()!
    ArkNodeHandle custom_scaled = bridge.create_sprite("mod.scaled", bar, "img/1080/ark_mod_manager/mod_manager_button.png", 0);
    bridge.set_content_size(custom_scaled, 184.0f, 135.0f);
    bridge.set_scale(custom_scaled, 0.6667f, 0.6667f);
    ARK_CHECK(layout.update_layout(bar));
    const auto kept_scale = bridge.get_scale(custom_scaled);
    ARK_CHECK(kept_scale.has_value() && std::fabs(kept_scale->x - 0.6667f) < 1e-3f && std::fabs(kept_scale->y - 0.6667f) < 1e-3f);
    ARK_CHECK(bridge.remove_node(custom_scaled));

    std::vector<ArkNodeHandle> mod_buttons;
    for (int i = 0; i < 6; ++i) {
        const std::string mid = "mod.btn_" + std::to_string(i);
        ArkNodeHandle btn = bridge.create_sprite(mid, bar, "img/1080/ark_mod_manager/mod_manager_button.png", 0);
        bridge.set_content_size(btn, 140.0f, 80.0f);
        mod_buttons.push_back(btn);
    }
    ARK_CHECK(layout.update_layout(bar));

    // Verify idempotency: repeated update_layout calls MUST NOT shrink scales further!
    const auto first_scale = bridge.get_scale(mod_buttons[0]);
    const auto first_pos = bridge.get_position(mod_buttons[0]);
    ARK_CHECK(first_scale.has_value() && first_pos.has_value());
    ARK_CHECK(first_scale->x > 0.1f && first_scale->x < 1.0f); // Scaled down to fit 6x140 into container!
    for (int rep = 0; rep < 5; ++rep) {
        ARK_CHECK(layout.update_layout(bar));
        const auto s = bridge.get_scale(mod_buttons[0]);
        const auto p = bridge.get_position(mod_buttons[0]);
        ARK_CHECK(s.has_value() && std::fabs(s->x - first_scale->x) < 1e-4f);
        ARK_CHECK(p.has_value() && std::fabs(p->x - first_pos->x) < 1e-4f);
    }

    // Strict zero AABB overlap across all pairs of buttons in the shared container!
    std::vector<NodeBounds> rects;
    for (ArkNodeHandle h : mod_buttons) {
        const auto r = bridge.get_design_bounds(h);
        ARK_CHECK(r.has_value() && r->width > 1.0f && r->height > 1.0f);
        rects.push_back(*r);
    }
    for (size_t i = 0; i < rects.size(); ++i) {
        for (size_t j = i + 1; j < rects.size(); ++j) {
            const float dx = std::fabs(rects[i].cx - rects[j].cx);
            const float min_sep = (rects[i].width + rects[j].width) * 0.5f - 0.5f;
            ARK_CHECK(dx >= min_sep);
        }
    }

    // 4. NativeMenuService::compute_pause_button_row_layout zero overlap for N = 3..7 buttons
    for (size_t n = 3; n <= 7; ++n) {
        const auto placements = NativeMenuService::compute_pause_button_row_layout(
            n, 640.0f, 360.0f, 220.0f, 16.0f, 1.0f, 1184.0f);
        ARK_CHECK(placements.size() == n);
        for (size_t i = 0; i < n; ++i) {
            ARK_CHECK(placements[i].scale > 0.25f && placements[i].scale <= 1.0f);
            ARK_CHECK(placements[i].x - placements[i].effective_width * 0.5f >= 47.0f);
            ARK_CHECK(placements[i].x + placements[i].effective_width * 0.5f <= 1280.0f - 47.0f);
            if (i > 0) {
                const float prev_right = placements[i - 1].x + placements[i - 1].effective_width * 0.5f;
                const float cur_left = placements[i].x - placements[i].effective_width * 0.5f;
                ARK_CHECK(cur_left >= prev_right - 0.5f);
            }
        }
    }

    // 5. Lua bindings check (`ark.platform.get_safe_area_insets`, `ark.ui.set_axis_layout`, `ark.ui.get_by_id`)
    TestLuaBindings lb;
    lb.ui = &bridge;
    lb.ui_tree = &ui_tree;
    lb.platform_bridge = &pb;
    TestLuaHost lua(lb);
    lua.provide_service(&layout);
    lua.set_mod_capabilities("demo.layout_lua", ARK_CAP_HUD_OVERLAY);

    std::string err;
    ARK_CHECK(lua.execute_script("demo.layout_lua", 0, R"LUA(
        local sa = ark.platform.get_safe_area_insets()
        assert(math.abs(sa.top - 36.0) < 0.01 and math.abs(sa.left - 48.0) < 0.01)
        local bar_h = ark.ui.get_by_id("ark:main-menu/bottom-actions")
        assert(bar_h ~= nil and bar_h ~= 0)
        assert(ark.ui.update_layout(bar_h) == true)
    )LUA", &err));

    bridge.cleanup_scene(scene, false);
    std::error_code ec;
    fs::remove_all(tmp, ec);
}

// -----------------------------------------------------------------------------
// Test 5: Declarative mod.json Settings (Pre-Config While Disabled) & Incompatibilities
// -----------------------------------------------------------------------------
void test_declarative_settings_and_incompatibilities() {
    using namespace ark::runtime;

    const fs::path tmp = make_temp_dir("ark_decl_settings");
    const fs::path mods_dir = tmp / "mods";
    const fs::path import_dir = tmp / "import";
    const fs::path state_file = tmp / "mods_state.dat";
    const fs::path settings_file = tmp / "settings.cfg";
    fs::create_directories(mods_dir);

    write_text_file(tmp / "system" / "ark.mod_manager" / "mod.json",
                    R"({"manifest_version":2,"id":"ark.mod_manager","name":"Mgr","version":"1.2.0","loader_api":"^1.0.0","priority":-1000,"entry_script":"main.lua"})");
    write_text_file(tmp / "system" / "ark.mod_manager" / "main.lua", "MGR_OK = true\n");

    // Disabled mod with full declarative SettingV3 definitions (all 7 types)
    write_text_file(mods_dir / "demo.decl_cfg" / "mod.json", R"({
        "manifest_version": 2,
        "id": "demo.decl_cfg",
        "name": "Declarative Config Mod",
        "version": "1.0.0",
        "loader_api": "^1.0.0",
        "enabled": false,
        "entry_script": "main.lua",
        "settings": {
            "sec_visual": {"type": "title", "name": "Visual Options", "category": "visual"},
            "show_hud": {"type": "bool", "name": "Show HUD", "default": true, "category": "visual"},
            "fps_cap": {"type": "int", "name": "FPS Cap", "min": 30, "max": 240, "step": 30, "default": 60, "requires_restart": true, "category": "visual"},
            "opacity": {"type": "float", "name": "Opacity", "min": 0.0, "max": 1.0, "step": 0.25, "default": 0.5, "category": "visual"},
            "label": {"type": "string", "name": "Banner", "default": "Arcaea", "hint": "Enter text", "category": "visual"},
            "theme": {"type": "enum", "name": "Theme", "choices": ["Light", "Conflict", "Prism"], "default": 1, "category": "visual"},
            "custom_bg": {"type": "file", "name": "Background", "mime": "image/*", "default": "", "category": "visual"}
        }
    })");
    write_text_file(mods_dir / "demo.decl_cfg" / "main.lua", R"LUA(
        DECL_HUD = ark.settings.get_option("show_hud")
        DECL_FPS = ark.settings.get_float("fps_cap")
        DECL_OP  = ark.settings.get_float("opacity")
        DECL_LBL = ark.settings.get_text("label")
        DECL_THM = ark.settings.get_option("theme")
        DECL_BG  = ark.settings.get_text("custom_bg")
    )LUA");

    // Two mutually incompatible mods via SemVer `incompatibilities`
    write_text_file(mods_dir / "demo.theme_a" / "mod.json", R"({
        "manifest_version": 2,
        "id": "demo.theme_a",
        "name": "Theme A",
        "version": "2.1.0",
        "loader_api": "^1.0.0",
        "priority": 10,
        "entry_script": "main.lua"
    })");
    write_text_file(mods_dir / "demo.theme_a" / "main.lua", "THEME_A = true\n");

    write_text_file(mods_dir / "demo.theme_b" / "mod.json", R"({
        "manifest_version": 2,
        "id": "demo.theme_b",
        "name": "Theme B",
        "version": "1.0.0",
        "loader_api": "^1.0.0",
        "priority": 20,
        "incompatibilities": {
            "demo.theme_a": "^2.0.0"
        },
        "entry_script": "main.lua"
    })");
    write_text_file(mods_dir / "demo.theme_b" / "main.lua", "THEME_B = true\n");

    core::VirtualFileSystem vfs;
    SettingsRegistry settings;
    settings.set_persistence_path(settings_file.string());
    TestLuaBindings lb;
    lb.settings = &settings;
    TestLuaHost lua(lb);

    HotReloadConfig hrc;
    hrc.base_files_dir = tmp.string();
    hrc.mods_root_dir = mods_dir.string();
    hrc.system_mods_root_dir = (tmp / "system").string();
    hrc.import_dir = import_dir.string();
    hrc.state_file_path = state_file.string();
    hrc.on_mod_discovered = [&](const core::ModManifest& mf) {
        (void)settings.sync_declarative_mod_settings(mf);
    };
    hrc.on_mod_deleted = [&](std::string_view id) {
        settings.clear_declarative_mod_settings(id);
    };
    hrc.vfs = &vfs;
    hrc.script_engine = &lua;

    HotReloadManager mgr(std::move(hrc));
    lua.set_manager_bindings(&mgr, nullptr);

    const auto init_res = mgr.load_initial_mods();
    ARK_CHECK(init_res.discovered == 4);

    // 1. Disabled mod `demo.decl_cfg` MUST already expose config & allow pre-configuration!
    ARK_CHECK(settings.has_mod_config("demo.decl_cfg"));
    const auto items = settings.mod_item_snapshots("demo.decl_cfg");
    ARK_CHECK(items.size() == 7);

    // Step snapping + integer rounding + clamping
    ARK_CHECK(settings.set_mod_float("demo.decl_cfg", "fps_cap", 118.0f));
    ARK_CHECK(std::fabs(*settings.get_mod_float("demo.decl_cfg", "fps_cap") - 120.0f) < 0.01f);
    ARK_CHECK(settings.set_mod_float("demo.decl_cfg", "opacity", 0.72f));
    ARK_CHECK(std::fabs(*settings.get_mod_float("demo.decl_cfg", "opacity") - 0.75f) < 0.01f);
    ARK_CHECK(settings.set_mod_option("demo.decl_cfg", "show_hud", 0));
    ARK_CHECK(settings.set_mod_option("demo.decl_cfg", "theme", 2));
    ARK_CHECK(settings.set_mod_text("demo.decl_cfg", "label", "Custom"));
    ARK_CHECK(settings.set_mod_text("demo.decl_cfg", "custom_bg", "/data/bg.png"));

    // Unregistering the mod must preserve declarative items (so disabled mods stay configurable)
    settings.unregister_mod("demo.decl_cfg");
    ARK_CHECK(settings.has_mod_config("demo.decl_cfg"));

    // Enable `demo.decl_cfg` now -> Lua sees all pre-configured values immediately!
    ARK_CHECK(mgr.set_mod_enabled("demo.decl_cfg", true));
    std::string err;
    ARK_CHECK(lua.execute_script("demo.decl_cfg", 0, R"LUA(
        assert(DECL_HUD == 0)
        assert(math.abs(DECL_FPS - 120.0) < 0.01)
        assert(math.abs(DECL_OP - 0.75) < 0.01)
        assert(DECL_LBL == "Custom")
        assert(DECL_THM == 2)
        assert(DECL_BG == "/data/bg.png")
    )LUA", &err));

    // 2. Verify `incompatibilities`: demo.theme_a loaded, demo.theme_b blocked with clear conflict error!
    bool theme_a_loaded = false, theme_b_loaded = true;
    std::string theme_b_err;
    for (const auto& m : mgr.list_mods()) {
        if (m.id == "demo.theme_a") theme_a_loaded = m.loaded;
        if (m.id == "demo.theme_b") {
            theme_b_loaded = m.loaded;
            theme_b_err = m.last_error;
        }
    }
    ARK_CHECK(theme_a_loaded);
    ARK_CHECK(!theme_b_loaded);
    ARK_CHECK(theme_b_err.find("demo.theme_a") != std::string::npos);

    // Disable demo.theme_a -> demo.theme_b now loads cleanly!
    ARK_CHECK(mgr.set_mod_enabled("demo.theme_a", false));
    bool theme_b_now_loaded = false;
    for (const auto& m : mgr.list_mods()) {
        if (m.id == "demo.theme_b") theme_b_now_loaded = m.loaded;
    }
    ARK_CHECK(theme_b_now_loaded);

    // 3. Verify SettingsUiInjector renders Header, FilePicker, Integer Slider & requires_restart cleanly
    auto ops = std::make_unique<MockNodeOps>();
    MockNodeOps* ops_raw = ops.get();
    CocosBridge bridge(std::move(ops));
    SettingsUiInjector injector(settings, bridge);
    MockNode* host_sc = ops_raw->alloc_node("MainMenuScene");
    ArkNodeHandle host_h = bridge.register_scene_root(host_sc, "MainMenuScene");
    ARK_CHECK(injector.open_mod_config("demo.decl_cfg", host_h, "Declarative Config Mod"));
    ARK_CHECK(injector.rendered_row_count() > 0);
    bool found_restart_badge = false;
    bool found_int_val = false;
    for (const auto& n : ops_raw->owned_nodes) {
        if (!n->detached && n->tag == "label") {
            if (n->text.find("[需重启]") != std::string::npos) found_restart_badge = true;
            if (n->text == "120") found_int_val = true;
        }
    }
    ARK_CHECK(found_restart_badge);
    ARK_CHECK(found_int_val);
    injector.close_modal();

    // 4. Verify Traditional Chinese locale switches SettingsUiInjector labels automatically
    injector.set_locale_provider([]() { return std::string("zh-Hant"); });
    ARK_CHECK(injector.open_mod_config("demo.decl_cfg", host_h, "Declarative Config Mod"));
    bool found_tc_restart = false;
    bool found_tc_close = false;
    for (const auto& n : ops_raw->owned_nodes) {
        if (!n->detached && n->tag == "label") {
            if (n->text.find("[需重啟]") != std::string::npos) found_tc_restart = true;
            if (n->text == "關閉") found_tc_close = true;
        }
    }
    ARK_CHECK(found_tc_restart);
    ARK_CHECK(found_tc_close);
    injector.close_modal();
    bridge.cleanup_scene(host_sc, false);

    std::error_code ec;
    fs::remove_all(tmp, ec);
}

// -----------------------------------------------------------------------------
// Test 6: Sandboxed Per-Mod `require()` & Modular Built-in `ark.mod_manager`
// -----------------------------------------------------------------------------
void test_lua_sandboxed_require_and_modular_manager() {
    using namespace ark::runtime;

    const fs::path tmp = make_temp_dir("ark_lua_require");
    const fs::path mod_dir = tmp / "mods" / "demo.modular";
    const fs::path outside_file = tmp / "secret.lua";
    write_text_file(outside_file, "return { leaked = true }\n");

    write_text_file(mod_dir / "lib" / "math_util.lua", R"LUA(
        local M = { calls = 0 }
        function M.add(a, b)
            M.calls = M.calls + 1
            return a + b
        end
        return M
    )LUA");
    write_text_file(mod_dir / "pkg" / "init.lua", R"LUA(
        local mu = require("lib.math_util")
        return { sum = mu.add(20, 22) }
    )LUA");
    write_text_file(mod_dir / "cyc_a.lua", "require('cyc_b'); return 1\n");
    write_text_file(mod_dir / "cyc_b.lua", "require('cyc_a'); return 1\n");
    // Fake Lua 5.4 bytecode signature (`\x1bLua`) MUST be rejected by text-only `"t"` loader!
    write_text_file(mod_dir / "compiled.lua", std::string("\x1bLua\x54\x00", 6));

    write_text_file(mod_dir / "main.lua", R"LUA(
        assert(os == nil and io == nil and dofile == nil and loadfile == nil and load == nil and package == nil)
        local m1 = require("lib.math_util")
        local m2 = require("lib/math_util")
        assert(m1 == m2, "require cache must normalize . and /")
        local p = require("pkg")
        assert(p.sum == 42 and m1.calls == 1)

        -- Security boundaries: path traversal, absolute path, cycle, bytecode MUST all error!
        assert(pcall(require, "../secret") == false)
        assert(pcall(require, "../../secret") == false)
        assert(pcall(require, "/etc/passwd") == false)
        assert(pcall(require, "C:/Windows/win.ini") == false)
        assert(pcall(require, "cyc_a") == false)
        assert(pcall(require, "compiled") == false)
        REQUIRE_ALL_OK = true
    )LUA");

    LuaScriptHost lua;
    std::string err;
    ARK_CHECK(lua.execute_file("demo.modular", 0, (mod_dir / "main.lua").string(), &err));
    ARK_CHECK(lua.execute_script("demo.modular", 0, "assert(REQUIRE_ALL_OK == true)", &err));
    ARK_CHECK(lua.execute_script("demo.modular", 0, R"LUA(
        local worker = coroutine.wrap(function()
            coroutine.yield("first")
            return "second"
        end)
        assert(worker() == "first" and worker() == "second")
        local ok, first, second = pcall(function() return 1, 2 end)
        assert(ok and first == 1 and second == 2)
        local success, handled = xpcall(function() error("example") end, function() return "handled" end)
        assert(not success and handled == "handled")
        assert(type(collectgarbage("count")) == "number")
        assert(collectgarbage("stop") == nil)
        -- Visual/UI-tree mods legitimately execute hundreds of short literal substring checks per frame.
        local hits = 0
        for i = 1, 1000 do
            local rtti = (i % 50 == 0) and "packlistlayer" or "n7cocos2d2ui6buttone"
            if rtti:find("packlist") or rtti:find("packchoice") or rtti:find("selectedsong") then
                hits = hits + 1
            end
        end
        assert(hits == 20)
        local big = string.rep("a", 500000)
        local ok_pat, pat_err = pcall(function() return big:find("a*a*a*a*a*a*a*a*a*b") end)
        assert(not ok_pat and tostring(pat_err):find("complexity limit", 1, true) ~= nil)
    )LUA", &err));

    // Verify bundled modular ark.mod_manager extracts all split ui/*.lua modules AND boots cleanly!
    const fs::path bundled_mods = tmp / "bundled_mods";
    ARK_CHECK(extract_builtin_mods(bundled_mods.string(), true));
    ARK_CHECK(fs::is_regular_file(bundled_mods / "ark.mod_manager" / "main.lua"));
    ARK_CHECK(fs::is_regular_file(bundled_mods / "ark.mod_manager" / "ui" / "common.lua"));
    ARK_CHECK(fs::is_regular_file(bundled_mods / "ark.mod_manager" / "ui" / "l10n.lua"));
    ARK_CHECK(fs::is_regular_file(bundled_mods / "ark.mod_manager" / "ui" / "panel.lua"));
    ARK_CHECK(fs::is_regular_file(bundled_mods / "ark.mod_manager" / "ui" / "mod_detail.lua"));
    ARK_CHECK(fs::is_regular_file(bundled_mods / "ark.mod_manager" / "ui" / "toolbox.lua"));
    ARK_CHECK(fs::is_regular_file(bundled_mods / "ark.mod_manager" / "ui" / "inspector.lua"));
    // Verify bundled Mod Manager SemiBold CJK font is preserved and redundant/superseded fonts are gone.
    ARK_CHECK(fs::is_regular_file(bundled_mods / "ark.mod_manager" / "assets" / "Fonts" / "L2-Semibold.ttf"));
    ARK_CHECK(!fs::exists(bundled_mods / "ark.mod_manager" / "assets" / "Fonts" / "L2-Regular.ttf"));
    ARK_CHECK(!fs::exists(bundled_mods / "ark.mod_manager" / "assets" / "Fonts" / "NotoSansCJKtc-Regular.otf"));

    std::error_code ec;
    fs::remove_all(tmp, ec);
}

ARK_REGISTER_TEST(UxLayoutSettings, test_escape_hatch_safe_mode_and_disable_recent_mod);
ARK_REGISTER_TEST(UxLayoutSettings, test_node_ids_and_hit_test_inspector);
ARK_REGISTER_TEST(UxLayoutSettings, test_axis_anchor_layout_safe_area_and_zero_overlap);
ARK_REGISTER_TEST(UxLayoutSettings, test_declarative_settings_and_incompatibilities);
ARK_REGISTER_TEST(UxLayoutSettings, test_lua_sandboxed_require_and_modular_manager);

} // namespace ark::tests
