-- =============================================================================
-- bridge/main_menu.lua — Non-intrusive MainMenu Play Button Interceptor.
-- Keeps MainMenu & skin-mod (e.g. ark.theme.gemini_hakimi) visuals 100%
-- untouched by mounting an invisible native cocos2d::ui::Button directly over
-- `soloButton` inside its own parent Layer:
--   * Zero native SongSelectScene transition when Play hijack is active
--   * Native z-order automatically respects Settings / Network / Mod Manager
--     and any other upper dialogs without misfiring
--   * Instantly toggles off when `entry_mode == DISABLED` or `native_passthrough`
-- =============================================================================

local state = require("core.state")
local theme = require("core.theme")

local M = {}

local mm = {
    on_open_studio = nil,
    scene_root = 0,
    solo_btn = 0,
    overlay_btn = 0,
    touch_interceptor_id = 0,
    frame_tick = 0,
    recover_tick = 0,
    last_x = nil,
    last_y = nil,
    last_w = nil,
    last_h = nil,
}

function M.set_on_open_studio(fn)
    mm.on_open_studio = fn
end

function M.is_attached_to(root)
    if not root or root == 0 then return false end
    return mm.scene_root == root
        and mm.solo_btn ~= 0
        and ark ~= nil and ark.ui ~= nil and ark.ui.is_valid ~= nil
        and ark.ui.is_valid(root) and ark.ui.is_valid(mm.solo_btn)
end

local function should_intercept()
    return state.settings.entry_mode == state.ENTRY_MODE.HIJACK_PLAY
        and not state.runtime.native_passthrough
        and not state.runtime.studio_open
end

local function clear_touch_interceptor()
    if mm.touch_interceptor_id ~= 0 and ark and ark.ui and ark.ui.remove_node_interceptor then
        pcall(ark.ui.remove_node_interceptor, mm.touch_interceptor_id)
    end
    mm.touch_interceptor_id = 0
end

local function ensure_touch_interceptor()
    if mm.solo_btn == 0 or not ark or not ark.ui then return end
    if not should_intercept() then
        clear_touch_interceptor()
        return
    end
    if not ark.ui.is_valid or not ark.ui.is_valid(mm.solo_btn) then
        clear_touch_interceptor()
        mm.solo_btn = 0
        return
    end
    if mm.touch_interceptor_id ~= 0 then return end
    if ark.ui.intercept_node_tap then
        local ok, id = pcall(ark.ui.intercept_node_tap, mm.solo_btn, function()
            if not should_intercept() then return end
            if type(mm.on_open_studio) == "function" then
                mm.on_open_studio()
            end
        end)
        if ok and tonumber(id) and tonumber(id) ~= 0 then
            mm.touch_interceptor_id = tonumber(id)
            if ark and ark.log then
                ark.log(string.format("[ChartStudio] MainMenu Play GLView interceptor attached (solo=%s id=%d)",
                    tostring(mm.solo_btn), mm.touch_interceptor_id))
            end
        end
    end
end

local function find_solo_button(root)
    if not root or root == 0 or not ark or not ark.ui or not ark.ui.is_valid or not ark.ui.is_valid(root) then
        return 0
    end
    if ark.ui.get_by_id then
        local ok, h = pcall(ark.ui.get_by_id, "ark:main-menu/play-button", root)
        if ok and h and h ~= 0 and ark.ui.is_valid(h) then
            return h
        end
    end
    if ark.ui.find_child_recursive then
        for _, name in ipairs({ "soloButton", "playButton", "play_button", "play" }) do
            local ok, h = pcall(ark.ui.find_child_recursive, root, name, 8)
            if ok and h and h ~= 0 and ark.ui.is_valid(h) then
                return h
            end
        end
    end
    return 0
end

local function sync_overlay_geometry()
    if mm.solo_btn == 0 or not ark or not ark.ui or not ark.ui.is_valid then return end
    if not ark.ui.is_valid(mm.solo_btn) then
        clear_touch_interceptor()
        mm.overlay_btn = 0
        mm.solo_btn = 0
        return
    end
    ensure_touch_interceptor()

    if mm.overlay_btn == 0 then return end
    if not ark.ui.is_valid(mm.overlay_btn) then
        mm.overlay_btn = 0
        return
    end
    local rx, ry = ark.ui.get_pos(mm.solo_btn)
    local rw, rh = ark.ui.get_content_size(mm.solo_btn)
    local rsx, rsy = ark.ui.get_scale(mm.solo_btn)
    local rax, ray = ark.ui.get_anchor(mm.solo_btn)
    local bw, bh = ark.ui.get_content_size(mm.overlay_btn)
    if not rx or not ry then return end

    local sx = (rsx and math.abs(rsx) > 0.01) and math.abs(rsx) or 1.0
    local sy = (rsy and math.abs(rsy) > 0.01) and math.abs(rsy) or 1.0
    local target_w = ((rw and rw > 1.0) and rw or 320.0) * sx * 1.08
    local target_h = ((rh and rh > 1.0) and rh or 160.0) * sy * 1.08

    if mm.last_x ~= rx or mm.last_y ~= ry or mm.last_w ~= target_w or mm.last_h ~= target_h then
        mm.last_x, mm.last_y, mm.last_w, mm.last_h = rx, ry, target_w, target_h
        ark.ui.set_anchor(mm.overlay_btn, rax or 0.5, ray or 0.5)
        ark.ui.set_pos(mm.overlay_btn, rx, ry)
        local base_w = (bw and bw > 0.5) and bw or 1.0
        local base_h = (bh and bh > 0.5) and bh or 1.0
        ark.ui.set_scale(mm.overlay_btn, target_w / base_w, target_h / base_h)
    end
    ark.ui.set_visible(mm.overlay_btn, should_intercept())
end

local function attach_interceptor(root)
    if not ark or not ark.ui then return false end
    local solo = find_solo_button(root)
    if solo == 0 then return false end
    mm.solo_btn = solo

    -- Primary interceptor: GLView-level touch router hook on soloButton (intercepts BEFORE Cocos
    -- EventDispatcher ever delivers touch to soloButton — guarantees 100% 1st-click capture!).
    ensure_touch_interceptor()

    -- Secondary fallback: invisible Cocos button over soloButton when TouchRouter hook is absent.
    if mm.touch_interceptor_id == 0 and ark.ui.create_native_button then
        if mm.overlay_btn == 0 or not (ark.ui.is_valid and ark.ui.is_valid(mm.overlay_btn)) then
            local parent = (ark.ui.get_parent and ark.ui.get_parent(solo)) or 0
            if parent == 0 or not ark.ui.is_valid(parent) then parent = root end
            local solo_z = (ark.ui.get_z and ark.ui.get_z(solo)) or 0
            local tex = theme.TEX.white_px
            local btn = ark.ui.create_native_button(parent, tex, tex, solo_z + 10, function()
                if not should_intercept() then return end
                if type(mm.on_open_studio) == "function" then
                    mm.on_open_studio()
                end
            end)
            if (not btn or btn == 0) and tex ~= "img/white.png" then
                btn = ark.ui.create_native_button(parent, "img/white.png", "img/white.png", solo_z + 10, function()
                    if not should_intercept() then return end
                    if type(mm.on_open_studio) == "function" then
                        mm.on_open_studio()
                    end
                end)
            end
            if btn and btn ~= 0 then
                ark.ui.set_opacity(btn, 0)
                if ark.ui.set_cascade_opacity then pcall(ark.ui.set_cascade_opacity, btn, true) end
                mm.overlay_btn = btn
                mm.last_x, mm.last_y, mm.last_w, mm.last_h = nil, nil, nil, nil
            end
        end
    end

    sync_overlay_geometry()
    return mm.touch_interceptor_id ~= 0 or mm.overlay_btn ~= 0
end

function M.sync()
    ensure_touch_interceptor()
    if mm.overlay_btn ~= 0 and ark and ark.ui and ark.ui.is_valid and ark.ui.is_valid(mm.overlay_btn) then
        ark.ui.set_visible(mm.overlay_btn, should_intercept())
    elseif mm.scene_root ~= 0 and should_intercept() then
        attach_interceptor(mm.scene_root)
    end
end

function M.get_solo_button()
    if mm.solo_btn ~= 0 and ark and ark.ui and ark.ui.is_valid and ark.ui.is_valid(mm.solo_btn) then
        return mm.solo_btn
    end
    local root = mm.scene_root ~= 0 and mm.scene_root or state.runtime.current_scene_root
    if root and root ~= 0 then
        local solo = find_solo_button(root)
        if solo ~= 0 then
            mm.solo_btn = solo
            return solo
        end
    end
    return 0
end

function M.trigger_native_play()
    state.runtime.native_passthrough = true
    clear_touch_interceptor()
    if mm.overlay_btn ~= 0 and ark and ark.ui and ark.ui.is_valid and ark.ui.is_valid(mm.overlay_btn) then
        ark.ui.set_visible(mm.overlay_btn, false)
    end
    local solo = M.get_solo_button()
    if solo ~= 0 and ark and ark.ui and ark.ui.tap_node then
        local ok, tapped = pcall(ark.ui.tap_node, solo)
        if ok and tapped == true then
            return true
        end
    end
    return false
end

function M.apply(scene_root)
    if not scene_root or scene_root == 0 then
        M.teardown()
        return
    end
    if mm.scene_root == scene_root and mm.solo_btn ~= 0
        and ark and ark.ui and ark.ui.is_valid and ark.ui.is_valid(mm.solo_btn) then
        sync_overlay_geometry()
        return
    end
    M.teardown()
    mm.scene_root = scene_root
    mm.frame_tick = 0
    attach_interceptor(scene_root)
end

function M.teardown()
    clear_touch_interceptor()
    if mm.overlay_btn ~= 0 and ark and ark.ui and ark.ui.is_valid and ark.ui.is_valid(mm.overlay_btn) then
        pcall(ark.ui.remove, mm.overlay_btn)
    end
    mm.scene_root = 0
    mm.solo_btn = 0
    mm.overlay_btn = 0
    mm.frame_tick = 0
    mm.last_x, mm.last_y, mm.last_w, mm.last_h = nil, nil, nil, nil
end

function M.on_frame()
    if mm.scene_root == 0 then
        if should_intercept() and ark and ark.scenes and ark.scenes.current then
            mm.recover_tick = mm.recover_tick + 1
            if mm.recover_tick >= 15 then
                mm.recover_tick = 0
                local ok_c, cur = pcall(ark.scenes.current)
                if ok_c and type(cur) == "table" then
                    local nm = tostring(cur.name or "")
                    local rt = tonumber(cur.root) or 0
                    if (nm == "MainMenuScene" or nm == "MainMenu") and rt ~= 0
                        and ark.ui and ark.ui.is_valid and ark.ui.is_valid(rt) then
                        state.runtime.current_scene = "MainMenuScene"
                        state.runtime.current_scene_root = rt
                        M.apply(rt)
                    end
                end
            end
        end
        return
    end
    mm.recover_tick = 0
    if not ark or not ark.ui or not ark.ui.is_valid or not ark.ui.is_valid(mm.scene_root) then
        clear_touch_interceptor()
        mm.scene_root = 0
        mm.solo_btn = 0
        mm.overlay_btn = 0
        return
    end
    if mm.solo_btn == 0 or (mm.touch_interceptor_id == 0 and mm.overlay_btn == 0 and should_intercept()) then
        mm.frame_tick = mm.frame_tick + 1
        if mm.frame_tick <= 6 or (mm.frame_tick % 4 == 0) then
            attach_interceptor(mm.scene_root)
        end
        return
    end
    sync_overlay_geometry()
end

return M
