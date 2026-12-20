-- =============================================================================
-- ArkModLoader Built-in Mod Manager UI (Protected System Mod: ark.mod_manager)
--
-- Modular entry point using sandboxed per-mod `require(...)`:
--  * ui/common.lua     — palette, shared state, UTF-8 metrics, buttons & layout
--  * ui/panel.lua      — Safe-Area modal shell & VIEW B (Mod List)
--  * ui/mod_detail.lua — VIEW A (Mod Detail, sandbox/risk/permissions/IPC)
--  * ui/toolbox.lua      — VIEW C (Backup, Restore, Logs, Recovery, Inspector, Perf)
--  * ui/inspector.lua    — Live cross-scene Node Inspector persistent HUD
--  * ui/perf_monitor.lua — Live 120Hz frame budget & texture VRAM persistent HUD
-- =============================================================================

local common    = require("ui.common")
local panel     = require("ui.panel")
local web_panel = require("ui.web_panel")

local state = common.state

local function apply_topbar_brand(root)
    if not root or root == 0 then return false end
    local title_lbl = ark.ui.find_child_recursive(root, "titleLabel", 10)
    if title_lbl ~= 0 then
        local ver = ark.get_version() or common.FALLBACK_VERSION
        common.set_text(title_lbl, "ArkModLoader " .. ver)
        return true
    end
    return false
end

local function create_main_menu_entry(root, allow_without_ref)
    if not root or root == 0 or not ark.ui.is_valid(root) then return end
    if state.ui_hidden then return end

    -- Look up native Customize button ([MainMenuScene + 0x368]) FIRST so orderOfArrival stays
    -- AFTER MainMenu.csb (never buried behind the Network drawer).
    local ref = ark.ui.get_customize_button(root)
    if ref == 0 and not allow_without_ref then
        return
    end

    if state.entry_scene_root == root and state.entry_normal ~= 0 and ark.ui.is_valid(state.entry_normal) then
        if state.entry_mirrored_ref or ref == 0 then
            common.update_entry_badge()
            return
        end
    end

    if state.entry_btn_id ~= 0 then
        ark.ui.unregister_button(state.entry_btn_id)
        state.entry_btn_id = 0
    end
    if state.entry_scene_root == root then
        for _, h in ipairs({state.entry_normal, state.entry_pressed}) do
            if h ~= 0 and ark.ui.is_valid(h) then ark.ui.remove(h) end
        end
    end
    state.entry_scene_root   = root
    state.entry_mirrored_ref = (ref ~= 0)
    state.entry_normal       = 0
    state.entry_pressed      = 0
    state.entry_tag_bg       = 0
    state.entry_shadow       = 0
    state.entry_label        = 0

    local parent     = root
    local ref_z      = 0
    local btn_x      = 208.0
    local btn_y      = 80.0
    local btn_ax     = 0.5
    local btn_ay     = 0.5
    local btn_sx     = 1.0
    local btn_sy     = 1.0
    local vis_w      = 122.67
    local vis_h      = 90.0
    local ribbon_pad = 1.0

    if ref ~= 0 then
        local p = ark.ui.get_parent(ref)
        if p ~= 0 then parent = p end
        ref_z = ark.ui.get_z(ref) or 0
        local rx, ry   = ark.ui.get_pos(ref)
        local rw, rh   = ark.ui.get_content_size(ref)
        local rsx, rsy = ark.ui.get_scale(ref)
        local rax, ray = ark.ui.get_anchor(ref)
        if rx and ry then
            btn_y  = ry
            btn_ax = rax or 0.5
            btn_ay = ray or 0.5
            btn_sx = (rsx and math.abs(rsx) > 0.01) and rsx or 1.0
            btn_sy = (rsy and math.abs(rsy) > 0.01) and rsy or 1.0
            local ref_w = (rw and rw > 1.0) and rw or 122.67
            local ref_h = (rh and rh > 1.0) and rh or 90.0
            vis_w = ref_w * math.abs(btn_sx)
            vis_h = ref_h * math.abs(btn_sy)
            local ref_right = rx + (1.0 - btn_ax) * vis_w
            btn_x = ref_right + ribbon_pad + btn_ax * vis_w
        end
    end

    -- Prefer shared `ark:main-menu/bottom-actions` AxisLayout container so multiple mods never
    -- overlap on the Main Menu; fall back seamlessly to customizeButton's parent when unavailable.
    local action_bar = 0
    if ark.ui.get_by_id then
        local ok_bar, h = pcall(ark.ui.get_by_id, "ark:main-menu/bottom-actions", root)
        if ok_bar and h and h ~= 0 and ark.ui.is_valid(h) then
            action_bar = h
        end
    end
    local mount_parent = (action_bar ~= 0) and action_bar or parent
    local mount_z      = (action_bar ~= 0) and 0 or ref_z

    -- 1. Prefer real native cocos2d::ui::Button
    local native_btn = ark.ui.create_native_button(mount_parent, common.BTN_NORMAL_TEX, common.BTN_PRESSED_TEX, mount_z, function()
        panel.open_panel(false, 0.0, state.scene_root)
    end)

    if native_btn ~= 0 then
        ark.ui.set_anchor(native_btn, btn_ax, btn_ay)
        if action_bar == 0 then
            ark.ui.set_pos(native_btn, btn_x, btn_y)
        end
        ark.ui.set_opacity(native_btn, 255)
        ark.ui.set_cascade_opacity(native_btn, true)

        local bw, bh = ark.ui.get_content_size(native_btn)
        local eff_sx = (bw and bw > 1.0) and (vis_w / bw) or btn_sx
        local eff_sy = (bh and bh > 1.0) and (vis_h / bh) or btn_sy
        ark.ui.set_scale(native_btn, eff_sx, eff_sy)
        if ark.ui.set_node_id then
            ark.ui.set_node_id(native_btn, "ark:main-menu/mod-manager-button")
        end
        if action_bar ~= 0 and ark.ui.update_layout then
            ark.ui.update_layout(action_bar)
        end

        local tag_x  = 61.0
        local tag_bg = ark.ui.create_sprite(native_btn, common.BTN_TAG_BG_TEX, 1)
        if tag_bg ~= 0 then
            ark.ui.set_anchor(tag_bg, 0.5, 0.5)
            ark.ui.set_pos(tag_bg, tag_x, 3.0)
            ark.ui.set_opacity(tag_bg, 220)
        end

        local lbl_scale  = 0.47
        local shadow_lbl = common.create_label(native_btn, "Mod 管理", lbl_scale, 2)
        if shadow_lbl ~= 0 then
            ark.ui.set_anchor(shadow_lbl, 0.5, 0.5)
            ark.ui.set_pos(shadow_lbl, tag_x + 1.0, 6.6)
            ark.ui.set_color(shadow_lbl, 0, 0, 0)
            ark.ui.set_opacity(shadow_lbl, 200)
        end
        local lbl = common.create_label(native_btn, "Mod 管理", lbl_scale, 3)
        if lbl ~= 0 then
            ark.ui.set_anchor(lbl, 0.5, 0.5)
            ark.ui.set_pos(lbl, tag_x, 7.6)
        end

        state.entry_normal = native_btn
        state.entry_tag_bg = tag_bg
        state.entry_shadow = shadow_lbl
        state.entry_label  = lbl
        common.update_entry_badge()
        return
    end

    -- 2. Graceful fallback if ui::Button factory is unavailable
    local normal_sp = ark.ui.create_sprite(mount_parent, common.BTN_NORMAL_TEX, mount_z)
    local prs_tex   = common.BTN_PRESSED_TEX
    if normal_sp == 0 then
        normal_sp = ark.ui.create_sprite(mount_parent, common.BTN_FALLBACK_TEX, mount_z)
        prs_tex   = common.BTN_FALLBACK_PRS_TEX
    end
    if normal_sp == 0 then return end

    ark.ui.set_anchor(normal_sp, btn_ax, btn_ay)
    if action_bar == 0 then
        ark.ui.set_pos(normal_sp, btn_x, btn_y)
    end
    ark.ui.set_cascade_opacity(normal_sp, true)
    local bw, bh = ark.ui.get_content_size(normal_sp)
    local eff_sx = (bw and bw > 1.0) and (vis_w / bw) or btn_sx
    local eff_sy = (bh and bh > 1.0) and (vis_h / bh) or btn_sy
    ark.ui.set_scale(normal_sp, eff_sx, eff_sy)
    if ark.ui.set_node_id then
        ark.ui.set_node_id(normal_sp, "ark:main-menu/mod-manager-button")
    end
    if action_bar ~= 0 and ark.ui.update_layout then
        ark.ui.update_layout(action_bar)
    end

    local pressed_sp = (action_bar == 0) and ark.ui.create_sprite(parent, prs_tex, ref_z) or 0
    local prs_sx, prs_sy = eff_sx, eff_sy
    if pressed_sp ~= 0 then
        ark.ui.set_anchor(pressed_sp, btn_ax, btn_ay)
        ark.ui.set_pos(pressed_sp, btn_x, btn_y)
        local pbw, pbh = ark.ui.get_content_size(pressed_sp)
        prs_sx = (pbw and pbw > 1.0) and (vis_w / pbw) or eff_sx
        prs_sy = (pbh and pbh > 1.0) and (vis_h / pbh) or eff_sy
        ark.ui.set_scale(pressed_sp, prs_sx, prs_sy)
        ark.ui.set_visible(pressed_sp, false)
    end

    local cx_local = (bw and bw > 1.0) and (bw * 0.5) or 61.33
    local tag_bg   = ark.ui.create_sprite(normal_sp, common.BTN_TAG_BG_TEX, 1)
    if tag_bg ~= 0 then
        ark.ui.set_anchor(tag_bg, 0.5, 0.5)
        ark.ui.set_pos(tag_bg, cx_local, 3.0)
        ark.ui.set_opacity(tag_bg, 220)
    end
    local lbl_scale  = 0.47
    local shadow_lbl = common.create_label(normal_sp, "Mod 管理", lbl_scale, 2)
    if shadow_lbl ~= 0 then
        ark.ui.set_anchor(shadow_lbl, 0.5, 0.5)
        ark.ui.set_pos(shadow_lbl, cx_local + 1.0, 6.0)
        ark.ui.set_color(shadow_lbl, 0, 0, 0)
        ark.ui.set_opacity(shadow_lbl, 200)
    end
    local lbl = common.create_label(normal_sp, "Mod 管理", lbl_scale, 3)
    if lbl ~= 0 then
        ark.ui.set_anchor(lbl, 0.5, 0.5)
        ark.ui.set_pos(lbl, cx_local, 7.0)
    end

    state.entry_normal  = normal_sp
    state.entry_pressed = pressed_sp
    state.entry_tag_bg  = tag_bg
    state.entry_shadow  = shadow_lbl
    state.entry_label   = lbl
    common.update_entry_badge()

    state.entry_btn_id = ark.ui.register_button(normal_sp, false, function()
        panel.open_panel(false, 0.0, state.scene_root)
    end, function(pressed)
        if not ark.ui.is_valid(normal_sp) then return end
        local k = pressed and 0.94 or 1.0
        ark.fx.cancel_node(normal_sp)
        if pressed_sp ~= 0 and ark.ui.is_valid(pressed_sp) then
            ark.fx.cancel_node(pressed_sp)
            ark.ui.set_visible(pressed_sp, pressed)
            ark.fx.scale(pressed_sp, prs_sx * k, prs_sy * k, 0.07, "out_quad")
        end
        ark.fx.scale(normal_sp, eff_sx * k, eff_sy * k, 0.07, "out_quad")
    end)
end

local function clear_settings_entry()
    if state.settings_entry_btn_id ~= 0 then
        ark.ui.unregister_button(state.settings_entry_btn_id)
        state.settings_entry_btn_id = 0
    end
    if state.settings_entry_lbl ~= 0 and ark.ui.is_valid(state.settings_entry_lbl) then
        ark.ui.remove(state.settings_entry_lbl)
    end
    if state.settings_entry_btn ~= 0 and ark.ui.is_valid(state.settings_entry_btn) then
        ark.ui.remove(state.settings_entry_btn)
    end
    state.settings_entry_lbl = 0
    state.settings_entry_btn = 0
    state.settings_root      = 0
end

local function create_settings_entry(root)
    if not root or root == 0 or not ark.ui.is_valid(root) then return end
    if state.ui_hidden then return end
    if state.settings_root ~= 0 then
        if state.panel_open and state.panel_host_root == state.settings_root then
            panel.close_panel()
        end
        clear_settings_entry()
    end
    state.settings_root = root

    local vis_ox, vis_oy, vis_w, vis_h = ark.ui.get_visible_rect()
    vis_ox = vis_ox or 0.0
    vis_oy = vis_oy or 0.0
    vis_w  = (vis_w and vis_w > 100.0) and vis_w or 1280.0
    vis_h  = (vis_h and vis_h > 100.0) and vis_h or 720.0

    local _, safe_b, _, safe_r = common.get_safe_area()
    local btn_w = common.clamp(vis_w * 0.140, 152.0, 192.0)
    local btn_h = common.clamp(btn_w * (76.0 / 224.0), 46.0, 58.0)
    local bx    = vis_ox + vis_w - safe_r - btn_w * 0.5 - 28.0
    local by    = vis_oy + safe_b + btn_h * 0.5 + 16.0

    local entry_parent = root
    local local_bx, local_by = bx, by
    if ark.ui.get_dialog_content_container then
        local container = ark.ui.get_dialog_content_container(root)
        if container and container ~= 0 and ark.ui.is_valid(container) then
            local cx, cy = ark.ui.get_pos(container)
            local cw, ch = ark.ui.get_content_size(container)
            local ax, ay = ark.ui.get_anchor(container)
            if cx and cy and cw and ch and cw > 100.0 and ch > 100.0 then
                local ox = cx - (ax or 0.5) * cw
                local oy = cy - (ay or 0.5) * ch
                entry_parent = container
                local_bx = bx - ox
                local_by = by - oy
            end
        end
    end

    local function on_open_from_settings()
        ark.ui.play_sfx(13)
        panel.open_panel(false, 0.0, state.settings_root)
    end

    local btn = ark.ui.create_native_button(entry_parent, common.BTN_PRIMARY_TEX, common.BTN_PRIMARY_PRS_TEX, 180, on_open_from_settings)
    if btn == 0 then
        btn = ark.ui.create_sprite(entry_parent, common.BTN_PRIMARY_TEX, 180)
        if btn == 0 then
            btn = ark.ui.create_sprite(entry_parent, common.DIALOG_TOP_TEX, 180)
        end
        if btn ~= 0 then
            state.settings_entry_btn_id = ark.ui.register_button(btn, false, on_open_from_settings)
        end
    end
    if btn == 0 then return end

    ark.ui.set_anchor(btn, 0.5, 0.5)
    ark.ui.set_cascade_opacity(btn, true)
    ark.ui.size_sprite(btn, btn_w, btn_h)
    ark.ui.set_pos(btn, local_bx, local_by)
    state.settings_entry_btn = btn

    local lbl = common.create_label(entry_parent, "Mod 管理", 0.56, 181)
    if lbl ~= 0 then
        ark.ui.set_anchor(lbl, 0.5, 0.5)
        ark.ui.set_pos(lbl, local_bx, local_by)
        common.set_rgb(lbl, common.COL_WHITE)
        state.settings_entry_lbl = lbl
    end
    common.update_entry_badge()
end

ark.events.on_scene_init(function(scene_name, root)
    if scene_name == "MainMenuScene" then
        state.ui_hidden = false
        if (state.panel_open and state.panel_host_root == state.scene_root)
            or (web_panel and web_panel.is_open and web_panel.is_open()) then
            panel.close_panel()
        end
        state.scene_root = root
        apply_topbar_brand(root)
        create_main_menu_entry(root, true)
    end
end)

ark.events.on_scene_enter(function(scene_name, root)
    if scene_name == "MainMenuScene" then
        state.ui_hidden = false
        state.scene_root = root
        apply_topbar_brand(root)
        if not ark.manager.in_safe_mode() then
            ark.manager.mark_boot_stable()
        end
        create_main_menu_entry(root, false)
    elseif scene_name == "SettingsLayerV2" then
        state.ui_hidden = false
        create_settings_entry(root)
    elseif web_panel and web_panel.is_open and web_panel.is_open() then
        -- Close WebView Mod Manager when entering any non-menu scene (e.g., Chart Studio, SongSelect).
        web_panel.close()
    end
end)

ark.events.on_scene_exit(function(scene_name, root)
    if scene_name == "MainMenuScene" then
        if (state.panel_open and (root == 0 or state.panel_host_root == root))
            or (web_panel and web_panel.is_open and web_panel.is_open()) then
            panel.close_panel()
        end
        -- Scene exit clears TouchRouter registrations even when the Director retains the scene.
        if root == state.entry_scene_root and state.entry_btn_id ~= 0 then
            ark.ui.unregister_button(state.entry_btn_id)
            state.entry_btn_id = 0
            for _, h in ipairs({state.entry_normal, state.entry_pressed}) do
                if h ~= 0 and ark.ui.is_valid(h) then ark.ui.remove(h) end
            end
            state.entry_normal, state.entry_pressed = 0, 0
        end
    elseif scene_name == "SettingsLayerV2" then
        if (state.panel_open and (root == 0 or state.panel_host_root == state.settings_root or state.panel_host_root == root))
            or (web_panel and web_panel.is_open and web_panel.is_open()) then
            panel.close_panel()
        end
        clear_settings_entry()
    end
end)

common.sync_extension_visibility_settings()
ark.log("info", "Built-in Mod Manager UI initialized (version " .. (ark.get_version() or common.FALLBACK_VERSION) .. ")")
