-- =============================================================================
-- ArkModLoader Built-in Mod Manager — Modal Panel Shell & VIEW B: Mod List
-- =============================================================================

local common     = require("ui.common")
local toolbox    = require("ui.toolbox")
local mod_detail = require("ui.mod_detail")
local web_panel  = require("ui.web_panel")

local M = {}

-- Like the PJSK Celestial overlay's Hide button: close the modal and hide the
-- Mod Manager entry buttons until the menu/settings scene is entered again
-- (returning to the menu or reactivating the app scene restores the entry).
function M.hide_to_restore()
    local state = common.state
    state.ui_hidden = true
    if state.entry_btn_id ~= 0 then
        ark.ui.unregister_button(state.entry_btn_id)
        state.entry_btn_id = 0
    end
    for _, h in ipairs({state.entry_normal, state.entry_pressed, state.entry_tag_bg, state.entry_shadow, state.entry_label}) do
        if h ~= 0 and ark.ui.is_valid(h) then ark.ui.set_visible(h, false) end
    end
    if state.settings_entry_btn_id ~= 0 then
        ark.ui.unregister_button(state.settings_entry_btn_id)
        state.settings_entry_btn_id = 0
    end
    for _, h in ipairs({state.settings_entry_btn, state.settings_entry_lbl}) do
        if h ~= 0 and ark.ui.is_valid(h) then ark.ui.set_visible(h, false) end
    end
    M.close_panel()
end

function M.close_panel()
    if web_panel and web_panel.is_open and web_panel.is_open() then
        web_panel.close()
    end
    local state = common.state
    common.clear_modal_buttons()
    ark.ui.pop_modal(common.MOD_MODAL_ID)
    for _, row in ipairs(state.row_widgets) do
        for _, b in ipairs(row.buttons) do
            if b.bg ~= 0 then ark.fx.cancel_node(b.bg) end
            if b.prs ~= 0 then ark.fx.cancel_node(b.prs) end
            if b.lbl ~= 0 then ark.fx.cancel_node(b.lbl) end
        end
    end
    if state.base_node ~= 0 then
        ark.fx.cancel_node(state.base_node)
        if ark.ui.is_valid(state.base_node) then
            ark.ui.remove(state.base_node)
        end
    end
    if state.dim_backdrop ~= 0 then
        ark.fx.cancel_node(state.dim_backdrop)
        if ark.ui.is_valid(state.dim_backdrop) then
            ark.ui.remove(state.dim_backdrop)
        end
    end
    state.dialog_root         = 0
    state.dim_backdrop        = 0
    state.base_node           = 0
    state.scroll_viewport     = 0
    state.scrollbar_track     = 0
    state.scrollbar_thumb     = 0
    state.status_label        = 0
    state.row_widgets         = {}
    state.detail_scroll_items = {}
    state.panel_nodes         = {}
    state.toolbox_open        = false
    state.detail_mod_id       = nil
    state.saved_list_scroll   = 0.0
    state.pending_delete_id   = nil
    state.pending_consent_id  = nil
    state.panel_open          = false
    state.panel_host_root     = 0
end

function M.rebuild_panel(keep_scroll)
    local state = common.state
    local host_root = state.panel_host_root ~= 0 and state.panel_host_root or state.scene_root
    if state.rebuilding or not state.panel_open or host_root == 0 then return end
    state.rebuilding = true
    local saved_scroll      = keep_scroll and state.scroll_offset or 0.0
    local saved_status      = state.status_text
    local saved_toolbox     = state.toolbox_open
    local saved_detail_id   = state.detail_mod_id
    local saved_list_scroll = state.saved_list_scroll
    local saved_del         = state.pending_delete_id
    local saved_consent     = state.pending_consent_id
    M.close_panel()
    state.status_text        = saved_status
    state.toolbox_open       = saved_toolbox
    state.detail_mod_id      = saved_detail_id
    state.saved_list_scroll  = saved_list_scroll
    state.pending_delete_id  = saved_del
    state.pending_consent_id = saved_consent
    M.open_panel(true, saved_scroll, host_root, true)
    state.rebuilding = false
end

function M.open_panel(skip_intro_anim, initial_scroll, host_root_override, force_cocos)
    local state = common.state
    if state.ui_hidden then return end
    local host_root = host_root_override or (state.panel_host_root ~= 0 and state.panel_host_root or state.scene_root)
    if web_panel and web_panel.is_open and web_panel.is_open() then
        web_panel.close()
        return
    end
    if not force_cocos and not state.rebuilding and web_panel and web_panel.should_use_webview and web_panel.should_use_webview() then
        local opened = web_panel.open(function()
            M.open_panel(false, 0.0, host_root, true)
        end)
        if opened then
            return
        end
    end
    if host_root == 0 or not ark.ui.is_valid(host_root) then return end
    if state.panel_open then
        M.close_panel()
        return
    end

    local safe_mode = ark.manager.in_safe_mode()
    local mods      = ark.manager.list_mods() or {}
    local ver       = ark.get_version() or common.FALLBACK_VERSION

    local hidden_ext_count = 0
    do
        local seen_ids = {}
        local insert_pos = 1
        for i, m in ipairs(mods) do
            if type(m.id) == "string" then seen_ids[m.id] = true end
            if m.protected then insert_pos = i + 1 end
        end

        local ext_entries = common.sync_extension_visibility_settings(ver, seen_ids)
        local shown_idx = 0
        for _, ext in ipairs(ext_entries) do
            if common.is_extension_visible(ext.id) then
                shown_idx = shown_idx + 1
                table.insert(mods, insert_pos + shown_idx - 1, ext)
            else
                hidden_ext_count = hidden_ext_count + 1
            end
        end
    end

    local vis_ox, vis_oy, vis_w, vis_h = ark.ui.get_visible_rect()
    vis_ox = vis_ox or 0.0
    vis_oy = vis_oy or 0.0
    vis_w  = (vis_w and vis_w > 100.0) and vis_w or 1280.0
    vis_h  = (vis_h and vis_h > 100.0) and vis_h or 720.0
    local screen_cx = vis_ox + vis_w * 0.5
    local screen_cy = vis_oy + vis_h * 0.5

    local dim = ark.ui.create_sprite(host_root, common.WHITE_TEX, 200)
    if dim ~= 0 then
        ark.ui.set_anchor(dim, 0.5, 0.5)
        ark.ui.set_pos(dim, screen_cx, screen_cy)
        ark.ui.size_sprite(dim, vis_w + 32.0, vis_h + 32.0)
        ark.ui.set_color(dim, 16, 12, 26)
        ark.ui.set_opacity(dim, skip_intro_anim and 155 or 0)
        if not skip_intro_anim then
            ark.fx.fade(dim, 0, 155, 0.16, "out_quad")
        end
        state.dim_backdrop = dim
    end

    local base = ark.ui.create_sprite(host_root, common.DIALOG_BASE_TEX, 201)
    if base == 0 then
        if dim ~= 0 then ark.ui.remove(dim) end
        state.dim_backdrop = 0
        ark.log("error", "Failed to create panel base sprite: " .. common.DIALOG_BASE_TEX)
        return
    end
    state.dialog_root     = base
    state.base_node       = base
    state.panel_open      = true
    state.panel_host_root = host_root
    ark.ui.push_modal(common.MOD_MODAL_ID, host_root)

    local bw, bh = ark.ui.get_content_size(base)
    if not bw or bw < 200.0 then bw = 801.0 end
    if not bh or bh < 200.0 then bh = 691.0 end
    state.base_w = bw
    state.base_h = bh

    -- Safe-Area-aware centered layout (identical to 1280x720 center when insets are 0)
    local safe_t, safe_b, safe_l, safe_r = common.get_safe_area()
    local avail_w       = math.max(360.0, vis_w - safe_l - safe_r)
    local avail_h       = math.max(320.0, vis_h - safe_t - safe_b)
    local safe_cx       = vis_ox + safe_l + avail_w * 0.5
    local safe_cy       = vis_oy + safe_b + avail_h * 0.5
    local top_overhang  = 72.0
    local total_panel_h = bh + top_overhang
    local panel_scale   = common.clamp(
        math.min(0.84, (avail_w - 44.0) / bw, (avail_h - 48.0) / total_panel_h),
        0.42, 1.0)
    state.panel_scale = panel_scale

    ark.ui.set_anchor(base, 0.5, 0.5)
    ark.ui.set_pos(base, safe_cx, safe_cy - (top_overhang * 0.5 * panel_scale))

    local top_bar = ark.ui.create_sprite(base, common.DIALOG_TOP_TEX, 10)
    if top_bar ~= 0 then
        ark.ui.set_anchor(top_bar, 0.5, 1.0)
        ark.ui.set_pos(top_bar, bw * 0.5, bh + top_overhang)
        local tw, th = ark.ui.get_content_size(top_bar)
        local target_tw = bw + 4.0
        if tw and tw > 1.0 and th and th > 1.0 then
            ark.ui.size_sprite(top_bar, target_tw, th * (target_tw / tw))
        end
    end

    local function open_mod_config_ui(m)
        local mod_id       = m.id
        local mod_name     = m.name or m.id
        local saved_scroll = state.scroll_offset
        local saved_detail = state.detail_mod_id
        local saved_list_s = state.saved_list_scroll
        local cur_root     = state.panel_host_root ~= 0 and state.panel_host_root or state.scene_root
        M.close_panel()
        local function reopen_after_cfg()
            if (cur_root == state.scene_root or cur_root == state.settings_root)
                and ark.ui.is_valid(cur_root) then
                state.detail_mod_id     = saved_detail
                state.saved_list_scroll = saved_list_s
                M.open_panel(true, saved_scroll, cur_root)
            end
        end
        local ok = ark.settings.open_config(mod_id, cur_root, common.t(mod_name), reopen_after_cfg)
        if not ok then
            state.status_text = "无法打开 " .. mod_name .. " 配置界面"
            reopen_after_cfg()
        end
    end

    local function build_toggle_spec(m)
        local mod_id        = m.id
        local mod_name      = m.name or m.id
        local pending_perms = m.pending_permissions or {}
        local needs_consent = (m.awaiting_consent == true) or
                              ((not m.enabled) and type(pending_perms) == "table" and #pending_perms > 0)
        local target_en          = m.quarantined or not m.enabled
        local confirming_consent = (state.pending_consent_id == mod_id)
        local is_primary_tog     = (not m.enabled) or m.quarantined or needs_consent
        local toggle_txt = m.incompatible_api and "不兼容"
            or (confirming_consent and "确认授权")
            or (needs_consent and "授权启用")
            or (m.quarantined and "重试")
            or (m.enabled and "禁用" or "启用")
        local tog_style = m.incompatible_api and "locked"
            or (confirming_consent and "danger_solid")
            or (is_primary_tog and "primary" or "secondary")
        local tog_font = (confirming_consent or needs_consent or m.incompatible_api) and 0.48 or 0.58

        local function grant_and_enable()
            local ok, err = ark.manager.grant_permissions(mod_id, nil, false)
            if ok then ok, err = ark.manager.set_enabled(mod_id, true) end
            state.status_text = ok and (mod_name .. (m.is_native and " 已授权，重启后生效" or " 已授权并启用"))
                or ("授权启用 " .. mod_name .. " 失败" .. (err and (" · " .. err) or ""))
        end

        local function on_toggle()
            state.pending_delete_id = nil
            if m.incompatible_api then
                state.pending_consent_id = nil
                state.status_text = mod_name .. " API 不兼容: " .. common.truncate_str(m.last_error or "", 42)
                if state.status_label ~= 0 and ark.ui.is_valid(state.status_label) then
                    common.fit_label_text(state.status_label, state.status_text, 0.54, bw - 64.0, 54)
                end
                return
            end
            if needs_consent then
                local pst = (ark.platform and ark.platform.status) and ark.platform.status() or nil
                if pst and pst.jni_bridge_available and ark.platform.show_confirm then
                    state.pending_consent_id = nil
                    local body = string.format(
                        "Mod「%s」(%s) 请求以下高危权限，确认后将持久授权并启用：\n\n%s",
                        mod_name, mod_id, common.format_pending_permissions(pending_perms))
                    ark.platform.show_confirm(common.t("高危权限授权确认"), common.t(body), common.t("同意授权"), common.t("拒绝"), function(accepted)
                        if accepted then
                            grant_and_enable()
                        else
                            state.status_text = "已拒绝 " .. mod_name .. " 的高危权限请求"
                        end
                        common.update_entry_badge()
                        if state.panel_open then M.rebuild_panel(true) end
                    end)
                    return
                end
                if state.pending_consent_id ~= mod_id then
                    state.pending_consent_id = mod_id
                    state.status_text = "再次点击「确认授权」同意 " .. mod_name .. " 请求权限: " ..
                                        table.concat(pending_perms, ", ")
                    M.rebuild_panel(true)
                    return
                end
                state.pending_consent_id = nil
                grant_and_enable()
                common.update_entry_badge()
                M.rebuild_panel(true)
                return
            end
            state.pending_consent_id = nil
            local ok, err = ark.manager.set_enabled(mod_id, target_en)
            if ok and m.is_native then
                state.status_text = mod_name .. " 设置已保存，重启后生效"
            elseif ok and target_en and m.risk_warning and type(m.risk_reason) == "string" and m.risk_reason ~= "" then
                state.status_text = "风险提醒: " .. m.risk_reason
            else
                state.status_text = ok
                    and (mod_name .. (target_en and " 已启用并热重载" or " 已禁用并卸载"))
                    or ("无法更改 " .. mod_name .. " 状态" .. (err and (" · " .. err) or ""))
            end
            common.update_entry_badge()
            M.rebuild_panel(true)
        end

        return toggle_txt, tog_style, tog_font, on_toggle
    end

    local detail_mod = nil
    if state.detail_mod_id ~= nil then
        for _, m in ipairs(mods) do
            if m.id == state.detail_mod_id then detail_mod = m; break end
        end
        if not detail_mod then state.detail_mod_id = nil end
    end

    state.list_top    = bh - 92.0
    state.list_bottom = 104.0
    local vp_h  = state.list_top - state.list_bottom
    local vp_cy = state.list_bottom + vp_h * 0.5

    local div_top = ark.ui.create_sprite(base, common.WHITE_TEX, 10)
    if div_top ~= 0 then
        ark.ui.set_anchor(div_top, 0.5, 0.5)
        ark.ui.set_pos(div_top, bw * 0.5, state.list_top + 4.0)
        ark.ui.size_sprite(div_top, bw - 56.0, 2.0)
        ark.ui.set_color(div_top, 148, 134, 174)
        ark.ui.set_opacity(div_top, 135)
    end
    local div_bot = ark.ui.create_sprite(base, common.WHITE_TEX, 10)
    if div_bot ~= 0 then
        ark.ui.set_anchor(div_bot, 0.5, 0.5)
        ark.ui.set_pos(div_bot, bw * 0.5, state.list_bottom - 4.0)
        ark.ui.size_sprite(div_bot, bw - 56.0, 2.0)
        ark.ui.set_color(div_bot, 148, 134, 174)
        ark.ui.set_opacity(div_bot, 135)
    end

    local vp_node = ark.ui.create_sprite(base, common.WHITE_TEX, 5)
    if vp_node ~= 0 then
        ark.ui.set_anchor(vp_node, 0.5, 0.5)
        ark.ui.set_pos(vp_node, bw * 0.5, vp_cy)
        ark.ui.size_sprite(vp_node, bw - 44.0, vp_h)
        ark.ui.set_opacity(vp_node, 0)
        state.scroll_viewport = vp_node
    end

    local sb_track = ark.ui.create_sprite(base, common.WHITE_TEX, 18)
    if sb_track ~= 0 then
        ark.ui.set_anchor(sb_track, 0.5, 0.5)
        ark.ui.set_pos(sb_track, bw - 14.0, vp_cy)
        ark.ui.size_sprite(sb_track, 5.0, math.max(24.0, vp_h - 16.0))
        ark.ui.set_color(sb_track, 148, 134, 174)
        ark.ui.set_opacity(sb_track, 65)
        ark.ui.set_visible(sb_track, false)
        state.scrollbar_track = sb_track
    end
    local sb_thumb = ark.ui.create_sprite(base, common.WHITE_TEX, 19)
    if sb_thumb ~= 0 then
        ark.ui.set_anchor(sb_thumb, 0.5, 0.5)
        ark.ui.set_pos(sb_thumb, bw - 14.0, vp_cy)
        ark.ui.size_sprite(sb_thumb, 5.0, 48.0)
        common.set_rgb(sb_thumb, common.COL_BADGE_CORE)
        ark.ui.set_opacity(sb_thumb, 180)
        ark.ui.set_visible(sb_thumb, false)
        state.scrollbar_thumb = sb_thumb
    end

    local footer_y = 54.0
    local footer_h = 46.0
    local ctx = {
        base               = base,
        bw                 = bw,
        bh                 = bh,
        vp_h               = vp_h,
        vp_cy              = vp_cy,
        footer_y           = footer_y,
        footer_h           = footer_h,
        initial_scroll     = initial_scroll,
        close_panel        = M.close_panel,
        open_panel         = M.open_panel,
        rebuild_panel      = M.rebuild_panel,
        open_mod_config_ui = open_mod_config_ui,
        build_toggle_spec  = build_toggle_spec,
    }

    -- VIEW C: Backup, Recovery & Node Inspector Toolbox
    if state.toolbox_open and not detail_mod then
        toolbox.render(ctx)
        common.apply_panel_intro_anim(base, panel_scale, skip_intro_anim)
        return
    end

    -- VIEW A: In-Panel Mod Detail View
    if detail_mod then
        mod_detail.render(ctx, detail_mod)
        common.apply_panel_intro_anim(base, panel_scale, skip_intro_anim)
        return
    end

    -- VIEW B: Spacious Mod List View
    local srv_info = (ark.manager.server_info and ark.manager.server_info()) or { is_official = true, mode = "official" }
    local srv_tag  = (srv_info.mode == "offline") and "离线" or (srv_info.is_official and "官方服" or "社区服")
    local mode_tag = safe_mode and "安全模式" or ((ark.get_sandbox_mode() == "offline") and "离线沙盒" or "标准模式")
    local header_title = "ArkModLoader " .. ver .. "  [" .. srv_tag .. " · " .. mode_tag .. "]"
    local title_lbl = common.create_label(base, header_title, 0.80, 15)
    if title_lbl ~= 0 then
        ark.ui.set_anchor(title_lbl, 0.5, 0.5)
        ark.ui.set_pos(title_lbl, bw * 0.5, bh + 35.0)
        common.set_rgb(title_lbl, common.COL_WHITE)
        common.fit_label_text(title_lbl, header_title, 0.80, bw - 80.0, 38)
    end

    local active_count, user_count, ext_count = 0, 0, 0
    for _, m in ipairs(mods) do
        if m.loaded then active_count = active_count + 1 end
        if m.is_first_party_extension then
            ext_count = ext_count + 1
        elseif not m.protected then
            user_count = user_count + 1
        end
    end

    local crash_st       = (ark.manager.crash_status and ark.manager.crash_status()) or {}
    local exit_scheduled = (crash_st.safe_mode_exit_scheduled == true)

    local summary_text
    if safe_mode and exit_scheduled then
        summary_text = "已计划下次启动退出安全模式：当前进程仍处于安全模式，请重启游戏生效"
    elseif safe_mode then
        summary_text = ext_count > 0
            and string.format("安全模式：已保留 %d 个运维扩展可配置/导日志，处理异常后退出重启", ext_count)
            or "检测到启动崩溃保护：已暂停扩展与用户 Mod，处理异常项后退出并重启"
    elseif ext_count > 0 and hidden_ext_count > 0 then
        summary_text = string.format("第一方扩展 %d（已隐藏 %d） · 用户 Mod %d  |  点击卡片看详情", ext_count, hidden_ext_count, user_count)
    elseif ext_count > 0 then
        summary_text = string.format("第一方扩展 %d · 用户 Mod %d  |  运行中 %d  |  点击卡片看详情", ext_count, user_count, active_count)
    elseif hidden_ext_count > 0 then
        summary_text = string.format("共 %d 个 Mod（已隐藏 %d 个扩展）  |  运行中 %d  |  可在内置管理器配置中开启显示", #mods, hidden_ext_count, active_count)
    else
        summary_text = string.format("共 %d 个 Mod（用户 %d）  |  运行中 %d  |  点击卡片查看详情", #mods, user_count, active_count)
    end
    local summary_lbl = common.create_label(base, summary_text, 0.62, 12)
    if summary_lbl ~= 0 then
        ark.ui.set_anchor(summary_lbl, 0.5, 0.5)
        ark.ui.set_pos(summary_lbl, bw * 0.5, bh - 34.0)
        common.set_rgb(summary_lbl, safe_mode and common.COL_BADGE_ERROR or common.COL_INK_PRIMARY)
        common.fit_label_text(summary_lbl, summary_text, 0.62, bw - 64.0, 52)
    end

    local ipc_pair = (ark.ipc and ark.ipc.pairing_info) and ark.ipc.pairing_info() or nil
    local default_hint = "点击 Mod 卡片查看完整详情、风险说明与删除  |  上下滑动列表浏览"
    if ipc_pair and ipc_pair.running and type(ipc_pair.token_short) == "string" and ipc_pair.token_short ~= "" then
        default_hint = string.format("IPC :%d | 令牌: %s | 开发模式: %s | 点击卡片看详情",
            ipc_pair.port or 0, ipc_pair.token_short, ipc_pair.developer_mode and "开" or "关")
    end
    local status_msg = (state.status_text ~= "" and state.status_text) or default_hint
    local status_lbl = common.create_label(base, status_msg, 0.54, 12)
    if status_lbl ~= 0 then
        ark.ui.set_anchor(status_lbl, 0.5, 0.5)
        ark.ui.set_pos(status_lbl, bw * 0.5, bh - 64.0)
        common.set_rgb(status_lbl, common.COL_INK_MUTED)
        common.fit_label_text(status_lbl, status_msg, 0.54, bw - 64.0, 58)
        state.status_label = status_lbl
    end

    state.row_widgets = {}
    state.detail_scroll_items = {}
    local row_step = 80.0
    local card_w   = 744.0
    local card_h   = 72.0
    local gem_x    = 44.0
    local left_x   = 60.0

    for _, m in ipairs(mods) do
        local row = {
            card = 0, card_x = bw * 0.5,
            gem = 0, gem_x = gem_x,
            title_lbl = 0, title_x = left_x,
            sub_lbl = 0, sub_x = left_x,
            buttons = {},
        }
        local mod_id = m.id
        local function open_detail()
            state.saved_list_scroll  = state.scroll_offset
            state.detail_mod_id      = mod_id
            state.pending_delete_id  = nil
            state.pending_consent_id = nil
            state.status_text        = ""
            M.rebuild_panel(false)
        end

        local card = ark.ui.create_sprite(base, common.ROW_CARD_TEX, 12)
        if card ~= 0 then
            ark.ui.set_anchor(card, 0.5, 0.5)
            ark.ui.size_sprite(card, card_w, card_h)
            row.card = card
            local card_bid = ark.ui.register_button(card, true, function()
                if state.rebuilding then return end
                ark.ui.play_sfx(13)
                open_detail()
            end, function(pressed)
                if not ark.ui.is_valid(card) then return end
                ark.ui.set_opacity(card, pressed and 220 or 255)
            end)
            if card_bid ~= 0 then table.insert(state.modal_btn_ids, card_bid) end
        end

        local _, _, _, _, badge_col, sub_text = common.classify_mod(m)
        local has_cfg = common.has_mod_config(m)

        local gem = ark.ui.create_sprite(base, common.STATUS_GEM_TEX, 14)
        if gem ~= 0 then
            ark.ui.set_anchor(gem, 0.5, 0.5)
            ark.ui.size_sprite(gem, 6.0, 44.0)
            common.set_rgb(gem, badge_col)
            row.gem = gem
        end

        local right_buttons_left_x = m.protected
            and (has_cfg and (bw - 254.0) or (bw - 170.0))
            or (bw - 246.0)
        local text_max_px = math.max(240.0, right_buttons_left_x - left_x - 14.0)

        local full_title = (m.name or m.id) .. "  v" .. (m.version or "0.0.0")
        local t_lbl = common.create_label(base, full_title, 0.66, 16)
        if t_lbl ~= 0 then
            ark.ui.set_anchor(t_lbl, 0.0, 0.5)
            common.set_rgb(t_lbl, common.COL_INK_PRIMARY)
            common.fit_label_text(t_lbl, full_title, 0.66, text_max_px, 34)
            row.title_lbl = t_lbl
        end

        local s_lbl = common.create_label(base, sub_text, 0.52, 16)
        if s_lbl ~= 0 then
            ark.ui.set_anchor(s_lbl, 0.0, 0.5)
            common.set_rgb(s_lbl, badge_col)
            common.fit_label_text(s_lbl, sub_text, 0.52, text_max_px, 48)
            row.sub_lbl = s_lbl
        end

        if m.protected then
            if has_cfg then
                local cfg_btn = common.create_panel_button({
                    parent = base, x = bw - 208.0, y = vp_cy,
                    w = 92.0, h = 38.0, z = 18,
                    style = "primary", text = "配置", font_scale = 0.58,
                    on_click = function()
                        state.pending_delete_id = nil
                        open_mod_config_ui(m)
                    end,
                })
                if cfg_btn then table.insert(row.buttons, cfg_btn) end
            end

            local lock_btn = common.create_panel_button({
                parent = base, x = has_cfg and (bw - 98.0) or (bw - 104.0), y = vp_cy,
                w = has_cfg and 112.0 or 128.0, h = 38.0, z = 18,
                style = "locked",
                text = m.is_first_party_extension and "扩展详情" or "核心详情",
                font_scale = 0.52, text_color = common.COL_BADGE_CORE,
                on_click = open_detail,
            })
            if lock_btn then table.insert(row.buttons, lock_btn) end
        else
            local toggle_txt, tog_style, tog_font, on_toggle = build_toggle_spec(m)
            local tog_btn = common.create_panel_button({
                parent = base, x = bw - 196.0, y = vp_cy,
                w = 98.0, h = 38.0, z = 18,
                style = tog_style, text = toggle_txt, font_scale = tog_font,
                on_click = on_toggle,
            })
            if tog_btn then table.insert(row.buttons, tog_btn) end

            if has_cfg then
                local cfg_btn = common.create_panel_button({
                    parent = base, x = bw - 90.0, y = vp_cy,
                    w = 92.0, h = 38.0, z = 18,
                    style = "primary", text = "配置", font_scale = 0.58,
                    on_click = function()
                        state.pending_delete_id = nil
                        state.pending_consent_id = nil
                        open_mod_config_ui(m)
                    end,
                })
                if cfg_btn then table.insert(row.buttons, cfg_btn) end
            else
                local detail_btn = common.create_panel_button({
                    parent = base, x = bw - 90.0, y = vp_cy,
                    w = 92.0, h = 38.0, z = 18,
                    style = "locked", text = "详情", font_scale = 0.56,
                    text_color = common.COL_BADGE_CORE, on_click = open_detail,
                })
                if detail_btn then table.insert(row.buttons, detail_btn) end
            end
        end

        table.insert(state.row_widgets, row)
    end

    if user_count == 0 and #state.row_widgets <= 1 then
        local empty_lbl = common.create_label(
            base, "暂无外部 Mod · 点击下方「导入 Mod」选择 ZIP 压缩包导入", 0.54, 14)
        if empty_lbl ~= 0 then
            ark.ui.set_anchor(empty_lbl, 0.5, 0.5)
            ark.ui.set_pos(empty_lbl, bw * 0.5, state.list_top - 134.0)
            common.set_rgb(empty_lbl, common.COL_INK_MUTED)
        end
    end

    local total_list_h = (#state.row_widgets) * row_step + 12.0
    state.max_scroll = math.max(0.0, total_list_h - vp_h)
    state.scroll_offset = common.clamp(initial_scroll or 0.0, 0.0, state.max_scroll)

    if state.scroll_viewport ~= 0 then
        state.scroll_area_id = ark.ui.register_scroll_area(state.scroll_viewport, true, function(dy)
            if state.max_scroll <= 0.5 then return end
            local local_dy = dy / math.max(0.1, state.panel_scale)
            state.scroll_offset = common.clamp(state.scroll_offset + local_dy, 0.0, state.max_scroll)
            common.layout_scroll_rows()
        end)
    end
    common.layout_scroll_rows()

    local function on_import()
        state.pending_delete_id = nil
        local pst = (ark.platform and ark.platform.status) and ark.platform.status() or nil
        if pst and pst.jni_bridge_available and ark.platform.pick_file and ark.manager.import_archive then
            state.status_text = "请在文件选择器中选择 Mod 压缩包 (.zip)..."
            if state.status_label ~= 0 and ark.ui.is_valid(state.status_label) then
                common.set_text(state.status_label, state.status_text)
            end
            local req_id, pick_err = ark.platform.pick_file("*/*", function(ok, staged_path, err)
                local function release_stage()
                    if ark.platform and ark.platform.release_import_stage
                        and type(staged_path) == "string" and staged_path ~= "" then
                        local stage_dir = staged_path:match("^(.*)[/\\][^/\\]+$")
                        if stage_dir and stage_dir ~= "" then
                            pcall(ark.platform.release_import_stage, stage_dir)
                        end
                    end
                end
                if not ok or type(staged_path) ~= "string" or staged_path == "" then
                    release_stage()
                    state.status_text = (err and err ~= "")
                        and ("已取消或读取失败: " .. common.truncate_str(err, 40))
                        or "已取消选择压缩包"
                else
                    local count, imp_err, _ids, subdir = ark.manager.import_archive(staged_path)
                    release_stage()
                    if count and count > 0 then
                        state.status_text = (subdir and subdir ~= "")
                            and string.format("已导入 %d 个 Mod 至 mods/%s/ 并完成热重载", count, subdir)
                            or string.format("已导入 %d 个 Mod 至 mods/ 并完成热重载", count)
                    else
                        state.status_text = "导入失败: " .. common.truncate_str(imp_err or "压缩包中未发现有效 Mod", 44)
                    end
                end
                common.update_entry_badge()
                if state.panel_open then M.rebuild_panel(false) end
            end)
            if not req_id then
                state.status_text = "无法打开文件选择器: " .. common.truncate_str(pick_err or "未知错误", 40)
                if state.status_label ~= 0 and ark.ui.is_valid(state.status_label) then
                    common.set_text(state.status_label, state.status_text)
                end
            end
            return
        end

        local count, err = ark.manager.import_pending()
        if count and count > 0 then
            state.status_text = string.format("成功导入 %d 个 Mod 并完成热重载", count)
        else
            local idir = ark.manager.get_import_dir() or "import/"
            state.status_text = (err and err ~= "")
                and ("导入提示: " .. common.truncate_str(err, 42))
                or ("未发现待导入 Mod，请放入: " .. common.truncate_str(idir, 36))
        end
        common.update_entry_badge()
        M.rebuild_panel(false)
    end

    local function on_reload()
        state.pending_delete_id = nil
        local res = ark.manager.reload_all()
        if res and res.busy then
            state.status_text = "其他操作正在进行，本次未重载，请稍后重试"
        elseif res and res.safe_mode then
            state.status_text = res.safe_mode_exit_scheduled
                and "当前仍处于安全模式，请重启游戏以完成退出并加载 Mod"
                or "当前处于安全模式，用户 Mod 已暂停；请先退出安全模式并重启"
        elseif res and res.requires_restart then
            state.status_text = "需要重启后才能完成热重载"
        elseif res then
            state.status_text = string.format("热重载完成：已加载 %d/%d（隔离 %d）",
                res.loaded or 0, res.discovered or 0, res.quarantined or 0)
        else
            state.status_text = "未收到重载结果"
        end
        common.update_entry_badge()
        M.rebuild_panel(true)
    end

    local function on_exit_safe()
        state.pending_delete_id = nil
        local res = ark.manager.exit_safe_mode()
        if not res then
            state.status_text = "未收到退出安全模式的结果"
        elseif res.busy then
            state.status_text = "其他操作正在进行，未退出安全模式，请稍后重试"
        elseif res.requires_restart then
            state.status_text = "已计划下次启动退出安全模式，请重启游戏生效（已隔离 Mod 仍保持隔离）"
        else
            state.status_text = "已重置安全模式状态并重新加载用户 Mod"
        end
        common.update_entry_badge()
        M.rebuild_panel(false)
    end

    local function on_open_toolbox()
        state.pending_delete_id  = nil
        state.pending_consent_id = nil
        state.saved_list_scroll  = state.scroll_offset
        state.toolbox_open       = true
        state.status_text        = ""
        M.rebuild_panel(false)
    end

    if safe_mode then
        local sf_actions = {
            { style = "footer_primary",   text = exit_scheduled and "待重启退出" or "退出安全模式", font = 0.48, cb = on_exit_safe },
            { style = "footer_secondary", text = "导入 Mod", font = 0.54, cb = on_import },
            { style = "footer_secondary", text = "工具箱",   font = 0.54, cb = on_open_toolbox },
            { style = "footer_primary",   text = "热重载",   font = 0.54, cb = on_reload },
            { style = "footer_secondary", text = "隐藏",     font = 0.54, cb = M.hide_to_restore },
        }
        local n_sf    = #sf_actions
        local bw_btn  = 140.0
        local gap     = 8.0
        local total_w = n_sf * bw_btn + (n_sf - 1) * gap
        local start_x = (bw - total_w) * 0.5 + bw_btn * 0.5
        for idx, act in ipairs(sf_actions) do
            common.create_panel_button({
                parent = base, x = start_x + (idx - 1) * (bw_btn + gap), y = footer_y,
                w = bw_btn, h = footer_h, z = 25,
                style = act.style, text = act.text, font_scale = act.font, on_click = act.cb,
            })
        end
    else
        common.create_panel_button({
            parent = base, x = bw * 0.160, y = footer_y, w = 170.0, h = footer_h, z = 25,
            style = "footer_secondary", text = "导入 Mod", font_scale = 0.60, on_click = on_import,
        })
        common.create_panel_button({
            parent = base, x = bw * 0.387, y = footer_y, w = 170.0, h = footer_h, z = 25,
            style = "footer_secondary", text = "工具箱", font_scale = 0.60, on_click = on_open_toolbox,
        })
        common.create_panel_button({
            parent = base, x = bw * 0.613, y = footer_y, w = 170.0, h = footer_h, z = 25,
            style = "footer_primary", text = "热重载", font_scale = 0.60, on_click = on_reload,
        })
        common.create_panel_button({
            parent = base, x = bw * 0.840, y = footer_y, w = 170.0, h = footer_h, z = 25,
            style = "footer_secondary", text = "隐藏", font_scale = 0.60, on_click = M.hide_to_restore,
        })
    end

    common.apply_panel_intro_anim(base, panel_scale, skip_intro_anim)
end

return M
