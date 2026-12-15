-- =============================================================================
-- ui/shell.lua — WebView-Only Studio Shell Controller.
-- Delegates all Studio UI rendering exclusively to the offline WebView
-- frontend (`ui/web_shell.lua`) and maintains only the minimal floating
-- re-entry pill on native SongSelectScene when the user switches to vanilla.
-- =============================================================================

local utils = require("core.utils")
local state = require("core.state")
local theme = require("core.theme")
local audio_preview = require("bridge.audio_preview")
local main_menu = require("bridge.main_menu")
local web_shell = require("ui.web_shell")

local M = {}

local shell = {
    scene_root = 0,
    host_mode = nil,
    passthrough_nodes = {},
    passthrough_btns = {},
    rescan_conflicts_cb = nil,
    reopen_studio_cb = nil,
}

function M.set_conflict_scanner(fn)
    shell.rescan_conflicts_cb = fn
end

function M.set_reopen_callback(fn)
    shell.reopen_studio_cb = fn
end

function M.clear_passthrough_pill()
    theme.clear_handles(shell.passthrough_btns, nil)
    for i = #shell.passthrough_nodes, 1, -1 do
        local h = shell.passthrough_nodes[i]
        if h and h ~= 0 and ark and ark.ui and ark.ui.is_valid and ark.ui.is_valid(h) then
            pcall(ark.ui.remove, h)
        end
        shell.passthrough_nodes[i] = nil
    end
end

local function get_layout()
    local vis_ox, vis_oy, vis_w, vis_h = 0, 0, 1280, 720
    if ark and ark.ui and ark.ui.get_visible_rect then
        local ok, ox, oy, w, h = pcall(ark.ui.get_visible_rect)
        if ok and w and w > 100 and h and h > 100 then
            vis_ox, vis_oy, vis_w, vis_h = ox or 0, oy or 0, w, h
        end
    elseif ark and ark.ui and ark.ui.get_visible_size then
        local ok, w, h = pcall(ark.ui.get_visible_size)
        if ok and w and w > 100 and h and h > 100 then
            vis_w, vis_h = w, h
        end
    end
    local insets = {}
    if ark and ark.platform and ark.platform.get_safe_area_insets then
        local ok, ins = pcall(ark.platform.get_safe_area_insets)
        if ok and type(ins) == "table" then insets = ins end
    end
    return utils.compute_layout(vis_w, vis_h, insets, state.settings.compact_density, vis_ox, vis_oy)
end

-- Show minimal floating "星曜曲库" pill when user switches to native SongSelect
function M.mount_passthrough_pill(scene_root)
    M.clear_passthrough_pill()
    if not scene_root or scene_root == 0 or not ark or not ark.ui or not ark.ui.is_valid(scene_root) then return end
    local L = get_layout()
    local pill = theme.make_button(scene_root, {
        x = L.safe.x + L.safe.w - 134,
        y = L.safe.y + L.safe.h - 106,
        w = 126, h = 36, z = 160, raw_z = true,
        modal_only = false,
        style = "primary", icon = theme.TEX.icon.native, icon_size = 16,
        text = "星曜曲库", text_scale = 0.56, font_role = "ui",
        registry = shell.passthrough_btns,
        on_click = function()
            state.runtime.native_passthrough = false
            M.clear_passthrough_pill()
            if shell.reopen_studio_cb then
                shell.reopen_studio_cb()
            else
                M.mount(scene_root, "song_select_overlay")
            end
        end,
    })
    for _, h in ipairs({ pill.bg, pill.bg_prs, pill.icon, pill.label }) do
        if h and h ~= 0 then shell.passthrough_nodes[#shell.passthrough_nodes + 1] = h end
    end
end

-- Mount the Studio WebView overlay onto scene_root (WebView-only; no CocosUI fallback).
-- WebView runs in the OS overlay window, so scene_root may be 0 if scene metadata hasn't settled yet.
function M.mount(scene_root, host_mode)
    local valid_root = (scene_root and scene_root ~= 0 and ark and ark.ui and ark.ui.is_valid and ark.ui.is_valid(scene_root))
        and scene_root or 0
    web_shell.close("remount")
    M.clear_passthrough_pill()

    shell.scene_root = valid_root
    shell.host_mode = host_mode or "main_menu_overlay"

    if not web_shell.should_use_webview() then
        state.notify("当前环境不支持 WebView，无法打开星曜曲库", 3.0)
        shell.scene_root = 0
        shell.host_mode = nil
        return false
    end

    local opened = web_shell.mount(valid_root, shell.host_mode, {
        close_custom_scene = M.close_custom_scene,
        unmount = M.unmount,
        rescan_conflicts = function()
            if shell.rescan_conflicts_cb then shell.rescan_conflicts_cb() end
        end,
        mount_passthrough_pill = M.mount_passthrough_pill,
    })
    if not opened then
        shell.scene_root = 0
        shell.host_mode = nil
        return false
    end
    return true
end

function M.unmount(_restore_native_song_select)
    audio_preview.stop()
    audio_preview.release_control()
    web_shell.close("unmount")
    shell.scene_root = 0
    shell.host_mode = nil
    state.runtime.studio_open = false
    state.runtime.studio_host_mode = nil
    main_menu.sync()
end

function M.close_custom_scene(keep_passthrough)
    audio_preview.stop()
    audio_preview.release_control()
    if keep_passthrough ~= nil then
        state.runtime.native_passthrough = (keep_passthrough == true)
    end
    M.unmount(false)
    if ark and ark.scenes and ark.scenes.close then
        pcall(ark.scenes.close)
    end
end

function M.on_frame(dt)
    audio_preview.tick(dt)
    if state.runtime.toast_text ~= "" and (tonumber(state.runtime.toast_until) or 0) > 0
        and utils.now_ms() >= tonumber(state.runtime.toast_until) then
        state.runtime.toast_text = ""
        state.runtime.toast_until = 0
    end
    if not state.runtime.studio_open then return end
    if web_shell.is_open() then
        web_shell.on_frame(dt)
        return
    end
    -- Reconcile stale studio_open state if the WebView closed outside M.unmount (prevents lost MainMenu takeover)
    M.unmount(false)
end

function M.on_back_key()
    if not state.runtime.studio_open then return false end
    if web_shell.is_open() then
        return web_shell.on_back_key()
    end
    M.unmount(false)
    return false
end

return M
