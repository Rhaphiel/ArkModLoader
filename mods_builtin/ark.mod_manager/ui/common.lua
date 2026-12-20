-- =============================================================================
-- ArkModLoader Built-in Mod Manager — Shared Constants, State & UI Helpers
-- =============================================================================

local l10n = require("ui.l10n")

local M = {}

M.t = l10n.t
M.is_traditional_chinese = l10n.is_traditional_chinese

function M.create_label(parent, text, scale, z)
    return ark.ui.create_label(parent, l10n.t(text), scale, z)
end

function M.set_text(lbl, text)
    return ark.ui.set_text(lbl, l10n.t(text))
end

M.FALLBACK_VERSION     = "2.8.1-beta"
M.MOD_MODAL_ID         = "ark.mod_manager.modal"
M.BTN_NORMAL_TEX       = "img/1080/ark_mod_manager/mod_manager_button.png"
M.BTN_PRESSED_TEX      = "img/1080/ark_mod_manager/mod_manager_button_pressed.png"
M.BTN_TAG_BG_TEX       = "img/1080/customize/theme-custom-tag.png"
M.BTN_FALLBACK_TEX     = "img/1080/customize/themes-btn.png"
M.BTN_FALLBACK_PRS_TEX = "img/1080/customize/themes-btn-pressed.png"

-- Dedicated 1:1 Arcaea-styled Mod Manager UI kit (frosted lavender crystal + dark plum)
M.ROW_CARD_TEX             = "img/1080/ark_mod_manager/mod_row_card.png"
M.STATUS_GEM_TEX           = "img/1080/ark_mod_manager/mod_status_gem.png"
M.BTN_PRIMARY_TEX          = "img/1080/ark_mod_manager/btn_primary.png"
M.BTN_PRIMARY_PRS_TEX      = "img/1080/ark_mod_manager/btn_primary_pressed.png"
M.BTN_SECONDARY_TEX        = "img/1080/ark_mod_manager/btn_secondary.png"
M.BTN_SECONDARY_PRS_TEX    = "img/1080/ark_mod_manager/btn_secondary_pressed.png"
M.BTN_DANGER_TEX           = "img/1080/ark_mod_manager/btn_danger.png"
M.BTN_DANGER_PRS_TEX       = "img/1080/ark_mod_manager/btn_danger_pressed.png"
M.BTN_DANGER_SOLID_TEX     = "img/1080/ark_mod_manager/btn_danger_solid.png"
M.BTN_DANGER_SOLID_PRS_TEX = "img/1080/ark_mod_manager/btn_danger_solid_pressed.png"
M.BTN_LOCKED_TEX           = "img/1080/ark_mod_manager/btn_locked.png"
M.FOOTER_PRIMARY_TEX       = "img/1080/ark_mod_manager/footer_primary.png"
M.FOOTER_PRIMARY_PRS_TEX   = "img/1080/ark_mod_manager/footer_primary_pressed.png"
M.FOOTER_SECONDARY_TEX     = "img/1080/ark_mod_manager/footer_secondary.png"
M.FOOTER_SECONDARY_PRS_TEX = "img/1080/ark_mod_manager/footer_secondary_pressed.png"

M.DIALOG_BASE_TEX = "layouts/dialog/dialogbase.png"
M.DIALOG_TOP_TEX  = "layouts/dialog/dialogtop.png"
M.WHITE_TEX       = "img/white.png"

-- Color palette calibrated to native Dialog.csb (frosted light lavender base + dark plum header)
M.COL_WHITE          = {250, 248, 255}
M.COL_INK_PRIMARY    = {48, 36, 66}
M.COL_INK_MUTED      = {102, 90, 124}
M.COL_BADGE_CORE     = {96, 58, 162}
M.COL_BADGE_ENABLED  = {30, 134, 82}
M.COL_BADGE_DISABLED = {120, 112, 138}
M.COL_BADGE_WARN     = {172, 102, 22}
M.COL_BADGE_ERROR    = {186, 42, 68}
M.COL_SAFE_TINT      = {255, 206, 206}

M.BUTTON_STYLES = {
    primary          = { norm = M.BTN_PRIMARY_TEX,      prs = M.BTN_PRIMARY_PRS_TEX,      col = M.COL_WHITE },
    secondary        = { norm = M.BTN_SECONDARY_TEX,    prs = M.BTN_SECONDARY_PRS_TEX,    col = M.COL_INK_PRIMARY },
    danger           = { norm = M.BTN_DANGER_TEX,       prs = M.BTN_DANGER_PRS_TEX,       col = M.COL_BADGE_ERROR },
    danger_solid     = { norm = M.BTN_DANGER_SOLID_TEX, prs = M.BTN_DANGER_SOLID_PRS_TEX, col = M.COL_WHITE },
    locked           = { norm = M.BTN_LOCKED_TEX,       prs = M.BTN_LOCKED_TEX,           col = M.COL_BADGE_CORE },
    footer_primary   = { norm = M.FOOTER_PRIMARY_TEX,   prs = M.FOOTER_PRIMARY_PRS_TEX,   col = M.COL_WHITE },
    footer_secondary = { norm = M.FOOTER_SECONDARY_TEX, prs = M.FOOTER_SECONDARY_PRS_TEX, col = M.COL_INK_PRIMARY },
}

M.PERM_DESCRIPTIONS = {
    native_hook      = "native_hook（原生 Hook / 底层引擎拦截，强制离线沙盒）",
    net_route        = "net_route（网络路由 / 自定义端点，官方服零污染隔离）",
    community_server = "community_server（社区服务器配置与切换）",
    file_import      = "file_import（文件选择器导入与 ZIP 解压）",
    timeline_control = "timeline_control（谱面时间轴跳转/倒带，强制离线沙盒）",
    local_ipc        = "local_ipc（本地回环 TCP/WebSocket IPC 服务）",
}

M.TYPE_LABELS = {
    HACK = "作弊",
    FUN  = "功能",
    FIX  = "修复",
    HELP = "辅助",
    VIS  = "视觉",
    EDIT = "修改",
}

M.FIRST_PARTY_EXT_META = {
    ["ark.updater"] = {
        name = "社区自更新扩展",
        display_type = "FUN",
        order = 10,
        description = "检查社区发布源 Ed25519 签名版本清单，支持 .amod 热更新与本机重打包更新。",
    },
    ["ark.diagnostics"] = {
        name = "诊断日志与崩溃汇报",
        display_type = "FIX",
        order = 20,
        description = "保留双会话启动与崩溃日志，支持一键导出分享与 HTTPS 分片崩溃上报。",
    },
    ["ark.modes"] = {
        name = "扩展玩法与内置修改器",
        display_type = "FUN",
        order = 30,
        description = "管理 Sudden+、Hidden+、Mirror、Random、Autoplay、Strict Timing 等内置玩法修改器。",
    },
    ["ark.replay"] = {
        name = "回放录制与幽灵进度",
        display_type = "HELP",
        order = 40,
        description = "管理自动录制回放、回放路径设置、自动加载 PB 幽灵进度与局内幽灵 HUD 显示。",
    },
    ["ark.live_art"] = {
        name = "动态立绘与视差渲染",
        display_type = "VIS",
        order = 50,
        description = "管理动态搭档立绘的陀螺仪/重力视差反馈与运行状态查看。",
    },
    ["ark.world"] = {
        name = "离线世界模式扩展",
        display_type = "FUN",
        order = 60,
        description = "离线自定义世界地图与进度扩展配置。",
    },
    ["ark.partners"] = {
        name = "自定义搭档技能扩展",
        display_type = "FUN",
        order = 70,
        description = "自定义搭档与多态技能扩展配置。",
    },
    ["ark.story"] = {
        name = "故事模式与原生 VN 扩展",
        display_type = "VIS",
        order = 80,
        description = "自定义剧情章节与原生 VN 脚本扩展配置。",
    },
}

M.state = {
    scene_root            = 0,
    ui_hidden             = false,
    panel_host_root       = 0,
    settings_root         = 0,
    settings_entry_btn    = 0,
    settings_entry_lbl    = 0,
    settings_entry_btn_id = 0,
    entry_scene_root      = 0,
    entry_mirrored_ref    = false,
    entry_normal          = 0,
    entry_pressed         = 0,
    entry_tag_bg          = 0,
    entry_shadow          = 0,
    entry_label           = 0,
    entry_btn_id          = 0,
    panel_open            = false,
    rebuilding            = false,
    dialog_root           = 0,
    dim_backdrop          = 0,
    base_node             = 0,
    panel_scale           = 1.0,
    base_w                = 801.0,
    base_h                = 691.0,
    list_top              = 599.0,
    list_bottom           = 104.0,
    scroll_offset         = 0.0,
    max_scroll            = 0.0,
    scroll_area_id        = 0,
    scroll_viewport       = 0,
    scrollbar_track       = 0,
    scrollbar_thumb       = 0,
    status_label          = 0,
    status_text           = "",
    toolbox_open          = false,
    detail_mod_id         = nil,
    saved_list_scroll     = 0.0,
    pending_delete_id     = nil,
    pending_consent_id    = nil,
    modal_btn_ids         = {},
    row_widgets           = {},
    detail_scroll_items   = {},
    panel_nodes           = {},
    inspector             = {
        active       = false,
        overlay      = 0,
        draw         = 0,
        hud_bg       = 0,
        hud_title    = 0,
        hud_info     = 0,
        close_btn_id = 0,
        drag_id      = 0,
    },
    perf_monitor          = {
        active       = false,
        frame_hooked = false,
        accum_dt     = 0.0,
        overlay      = 0,
        hud_bg       = 0,
        bar_draw     = 0,
        bar_x        = 0.0,
        bar_y        = 0.0,
        bar_w        = 0.0,
        bar_h        = 8.0,
        text_max_w   = 380.0,
        lbl_title    = 0,
        lbl_frame    = 0,
        lbl_hot      = 0,
        lbl_vram     = 0,
        gc_btn_id    = 0,
        close_btn_id = 0,
    },
}

function M.format_pending_permissions(perms)
    if type(perms) ~= "table" or #perms == 0 then return "" end
    local lines = {}
    for _, p in ipairs(perms) do
        table.insert(lines, "• " .. (M.PERM_DESCRIPTIONS[p] or tostring(p)))
    end
    return table.concat(lines, "\n")
end

function M.set_rgb(h, c)
    if h ~= 0 and c then
        ark.ui.set_color(h, c[1], c[2], c[3])
    end
end

function M.clamp(v, lo, hi)
    if v < lo then return lo end
    if v > hi then return hi end
    return v
end

function M.get_safe_area()
    if ark.platform and ark.platform.get_safe_area_insets then
        local ok, ins = pcall(ark.platform.get_safe_area_insets)
        if ok and type(ins) == "table" then
            return ins.top or 0.0, ins.bottom or 0.0, ins.left or 0.0, ins.right or 0.0
        end
    end
    return 0.0, 0.0, 0.0, 0.0
end

function M.basename_of(path)
    if type(path) ~= "string" then return "" end
    return path:match("([^/\\]+)$") or path
end

function M.truncate_str(s, max_cols)
    if not s then return "" end
    local cols = 0
    local i = 1
    local len = #s
    local cut_pos = 0
    while i <= len do
        local c = string.byte(s, i)
        local clen, w = 1, 1
        if c < 0x80 then
            clen, w = 1, 1
        elseif c < 0xE0 then
            clen, w = 2, 1
        elseif c < 0xF0 then
            clen, w = 3, 2
        else
            clen, w = 4, 2
        end
        if i + clen - 1 > len then break end
        if cols + w > max_cols then
            return string.sub(s, 1, cut_pos) .. "..."
        end
        cols = cols + w
        i = i + clen
        if cols + 3 <= max_cols then
            cut_pos = i - 1
        end
    end
    return s
end

function M.utf8_char_bounds(s)
    local bounds = { 0 }
    local i = 1
    local len = #s
    while i <= len do
        local c = string.byte(s, i)
        local clen = 1
        if c < 0x80 then
            clen = 1
        elseif c < 0xE0 then
            clen = 2
        elseif c < 0xF0 then
            clen = 3
        else
            clen = 4
        end
        if i + clen - 1 > len then break end
        i = i + clen
        table.insert(bounds, i - 1)
    end
    return bounds
end

-- Measures actual rendered label width via Cocos getContentSize() and trims with "..." ONLY
-- when the string truly exceeds max_px (never squishes X scale, never prematurely truncates).
function M.fit_label_text(lbl, text, scale, max_px, fallback_cols)
    if lbl == 0 or not text or text == "" then return text or "" end
    text = l10n.t(text)
    ark.ui.set_text(lbl, text)
    local cw = ark.ui.get_content_size(lbl)
    if not cw or cw <= 1.0 then
        if fallback_cols and fallback_cols > 0 then
            local trimmed = M.truncate_str(text, fallback_cols)
            if trimmed ~= text then ark.ui.set_text(lbl, trimmed) end
            return trimmed
        end
        return text
    end
    local eff_scale = (scale and scale > 0.01) and scale or 1.0
    if cw * eff_scale <= max_px then
        return text
    end
    local bounds = M.utf8_char_bounds(text)
    local lo, hi = 1, #bounds - 1
    local best = 1
    while lo <= hi do
        local mid = math.floor((lo + hi) * 0.5)
        local cand = string.sub(text, 1, bounds[mid]) .. "..."
        ark.ui.set_text(lbl, cand)
        local w = ark.ui.get_content_size(lbl) or 0.0
        if w * eff_scale <= max_px then
            best = mid
            lo = mid + 1
        else
            hi = mid - 1
        end
    end
    local final_txt = string.sub(text, 1, bounds[best]) .. "..."
    ark.ui.set_text(lbl, final_txt)
    return final_txt
end

-- Wraps arbitrary UTF-8 (CJK + ASCII) text into lines fitting within max_px using real glyph metrics.
function M.wrap_text_lines(probe_lbl, text, scale, max_px, fallback_cols)
    local out = {}
    if not text or text == "" then return out end
    text = l10n.t(text)
    local eff_scale = (scale and scale > 0.01) and scale or 1.0
    local function measure_w(s)
        if probe_lbl == 0 then return nil end
        ark.ui.set_text(probe_lbl, s)
        local cw = ark.ui.get_content_size(probe_lbl)
        if not cw or cw <= 1.0 then return nil end
        return cw * eff_scale
    end

    local probe_w = measure_w("测试Aa")
    local has_real_metrics = (probe_w ~= nil and probe_w > 1.0)
    local max_c = fallback_cols or 56

    local pos = 1
    local tlen = #text
    while pos <= tlen + 1 do
        local nl = string.find(text, "\n", pos, true)
        local para = nl and string.sub(text, pos, nl - 1) or string.sub(text, pos)
        if para == "" then
            table.insert(out, "")
        elseif not has_real_metrics then
            local bounds = M.utf8_char_bounds(para)
            local start_idx = 1
            while start_idx < #bounds do
                local cols = 0
                local end_idx = start_idx
                for k = start_idx + 1, #bounds do
                    local ch_byte = string.byte(para, bounds[k - 1] + 1)
                    local w = (ch_byte and ch_byte >= 0xE0) and 2 or 1
                    if cols + w > max_c and end_idx > start_idx then break end
                    cols = cols + w
                    end_idx = k
                end
                if end_idx == start_idx then end_idx = start_idx + 1 end
                table.insert(out, string.sub(para, bounds[start_idx] + 1, bounds[end_idx]))
                start_idx = end_idx
            end
        else
            local w_all = measure_w(para) or 0.0
            if w_all <= max_px then
                table.insert(out, para)
            else
                local bounds = M.utf8_char_bounds(para)
                local start_idx = 1
                while start_idx < #bounds do
                    local rest = string.sub(para, bounds[start_idx] + 1)
                    if (measure_w(rest) or 0.0) <= max_px then
                        table.insert(out, rest)
                        break
                    end
                    local lo, hi = start_idx + 1, #bounds
                    local best = start_idx + 1
                    while lo <= hi do
                        local mid = math.floor((lo + hi) * 0.5)
                        local cand = string.sub(para, bounds[start_idx] + 1, bounds[mid])
                        if (measure_w(cand) or 0.0) <= max_px then
                            best = mid
                            lo = mid + 1
                        else
                            hi = mid - 1
                        end
                    end
                    local chosen = best
                    if chosen > start_idx + 4 and chosen < #bounds then
                        local min_back = math.max(start_idx + 4, chosen - 12)
                        for k = chosen, min_back, -1 do
                            local b = string.byte(para, bounds[k])
                            if b == 32 or b == 47 or b == 44 or b == 59 then
                                chosen = k
                                break
                            end
                        end
                    end
                    local line = string.sub(para, bounds[start_idx] + 1, bounds[chosen])
                    line = line:gsub("%s+$", "")
                    table.insert(out, line)
                    start_idx = chosen
                    while start_idx < #bounds and string.byte(para, bounds[start_idx] + 1) == 32 do
                        start_idx = start_idx + 1
                    end
                end
            end
        end
        if not nl then break end
        pos = nl + 1
    end
    return out
end

-- Creates an Arcaea-styled panel button whose normal/pressed scales & touch bounds match 1:1.
function M.create_panel_button(opts)
    local state      = M.state
    local parent     = opts.parent
    local x          = opts.x
    local y          = opts.y
    local w          = opts.w
    local h          = opts.h
    local z          = opts.z or 20
    local style_key  = opts.style or (opts.primary ~= false and "primary" or "secondary")
    local style      = M.BUTTON_STYLES[style_key] or M.BUTTON_STYLES.secondary
    local text       = opts.text or ""
    local font_scale = opts.font_scale or 0.62
    local text_color = opts.text_color or style.col
    local on_click   = opts.on_click

    local bg = ark.ui.create_sprite(parent, style.norm, z)
    if bg == 0 then return nil end
    ark.ui.set_anchor(bg, 0.5, 0.5)
    ark.ui.set_pos(bg, x, y)
    ark.ui.size_sprite(bg, w, h)
    local base_sx, base_sy = ark.ui.get_scale(bg)
    base_sx = base_sx or 1.0
    base_sy = base_sy or 1.0

    local prs = 0
    local prs_sx, prs_sy = base_sx, base_sy
    if style.prs and style.prs ~= style.norm then
        prs = ark.ui.create_sprite(parent, style.prs, z + 1)
        if prs ~= 0 then
            ark.ui.set_anchor(prs, 0.5, 0.5)
            ark.ui.set_pos(prs, x, y)
            ark.ui.size_sprite(prs, w, h)
            local sx, sy = ark.ui.get_scale(prs)
            prs_sx = sx or base_sx
            prs_sy = sy or base_sy
            ark.ui.set_visible(prs, false)
        end
    end

    local lbl = 0
    if text ~= "" then
        lbl = M.create_label(parent, text, font_scale, z + 2)
        if lbl ~= 0 then
            ark.ui.set_anchor(lbl, 0.5, 0.5)
            ark.ui.set_pos(lbl, x, y)
            M.set_rgb(lbl, text_color)
            M.fit_label_text(lbl, text, font_scale, math.max(32.0, w - 16.0), nil)
        end
    end

    local btn_id = 0
    if on_click then
        btn_id = ark.ui.register_button(bg, true, function()
            if state.rebuilding then return end
            ark.ui.play_sfx(13)
            on_click()
        end, function(pressed)
            if not ark.ui.is_valid(bg) then return end
            local k = pressed and 0.94 or 1.0
            ark.fx.cancel_node(bg)
            if prs ~= 0 and ark.ui.is_valid(prs) then
                ark.fx.cancel_node(prs)
                ark.ui.set_opacity(bg, pressed and 0 or 255)
                ark.ui.set_visible(prs, pressed)
                ark.fx.scale(prs, prs_sx * k, prs_sy * k, 0.06, "out_quad")
            end
            ark.fx.scale(bg, base_sx * k, base_sy * k, 0.06, "out_quad")
            if lbl ~= 0 and ark.ui.is_valid(lbl) then
                ark.fx.cancel_node(lbl)
                ark.fx.scale(lbl, font_scale * k, font_scale * k, 0.06, "out_quad")
            end
        end)
        table.insert(state.modal_btn_ids, btn_id)
    end

    return {
        bg = bg, prs = prs, lbl = lbl, btn_id = btn_id,
        x = x, y = y,
        base_sx = base_sx, base_sy = base_sy,
        prs_sx = prs_sx, prs_sy = prs_sy,
        font_scale = font_scale,
    }
end

function M.clear_modal_buttons()
    local state = M.state
    for _, bid in ipairs(state.modal_btn_ids) do
        if bid ~= 0 then
            ark.ui.unregister_button(bid)
        end
    end
    state.modal_btn_ids = {}
    if state.scroll_area_id ~= 0 then
        ark.ui.unregister_scroll_area(state.scroll_area_id)
        state.scroll_area_id = 0
    end
end

function M.update_scrollbar()
    local state = M.state
    if state.scrollbar_track == 0 or state.scrollbar_thumb == 0 then return end
    local show = (state.max_scroll > 0.5)
    ark.ui.set_visible(state.scrollbar_track, show)
    ark.ui.set_visible(state.scrollbar_thumb, show)
    if not show then return end
    local vp_h = math.max(80.0, state.list_top - state.list_bottom)
    local track_h = math.max(24.0, vp_h - 16.0)
    local total_h = vp_h + state.max_scroll
    local thumb_h = M.clamp(track_h * (vp_h / math.max(vp_h, total_h)), 36.0, track_h)
    local frac = M.clamp(state.scroll_offset / math.max(1.0, state.max_scroll), 0.0, 1.0)
    local top_edge = (state.list_top - 8.0) - thumb_h * 0.5
    local bot_edge = (state.list_bottom + 8.0) + thumb_h * 0.5
    local ty = top_edge - frac * math.max(0.0, top_edge - bot_edge)
    ark.ui.size_sprite(state.scrollbar_thumb, 5.0, thumb_h)
    ark.ui.set_pos(state.scrollbar_thumb, state.base_w - 14.0, ty)
end

function M.layout_detail_scroll_items()
    local state = M.state
    local top_y = state.list_top - 4.0
    local bot_y = state.list_bottom + 4.0
    for _, item in ipairs(state.detail_scroll_items) do
        local ry = item.base_y + state.scroll_offset
        local hh = item.half_h or 12.0
        local vis = ((ry + hh) <= top_y) and ((ry - hh) >= bot_y)
        if item.node ~= 0 then
            ark.ui.set_pos(item.node, item.x, ry)
            ark.ui.set_visible(item.node, vis)
        end
    end
    M.update_scrollbar()
end

function M.layout_scroll_rows()
    local state = M.state
    local top_y = state.list_top
    local bot_y = state.list_bottom
    local row_step = 80.0
    local first_row_y = top_y - 42.0
    local half_vis = 34.0

    for i, row in ipairs(state.row_widgets) do
        local ry = first_row_y - (i - 1) * row_step + state.scroll_offset
        local vis = ((ry + half_vis) <= top_y) and ((ry - half_vis) >= bot_y)

        if row.card ~= 0 then
            ark.ui.set_pos(row.card, row.card_x, ry)
            ark.ui.set_visible(row.card, vis)
        end
        if row.gem ~= 0 then
            ark.ui.set_pos(row.gem, row.gem_x, ry)
            ark.ui.set_visible(row.gem, vis)
        end
        if row.title_lbl ~= 0 then
            ark.ui.set_pos(row.title_lbl, row.title_x, ry + 14.0)
            ark.ui.set_visible(row.title_lbl, vis)
        end
        if row.sub_lbl ~= 0 then
            ark.ui.set_pos(row.sub_lbl, row.sub_x, ry - 14.0)
            ark.ui.set_visible(row.sub_lbl, vis)
        end
        for _, b in ipairs(row.buttons) do
            if b.bg ~= 0 then
                ark.ui.set_pos(b.bg, b.x, ry)
                ark.ui.set_visible(b.bg, vis)
            end
            if b.prs ~= 0 then
                ark.ui.set_pos(b.prs, b.x, ry)
                if not vis then ark.ui.set_visible(b.prs, false) end
            end
            if b.lbl ~= 0 then
                ark.ui.set_pos(b.lbl, b.x, ry)
                ark.ui.set_visible(b.lbl, vis)
            end
        end
    end
    M.update_scrollbar()
end

function M.update_entry_badge()
    local state = M.state
    local safe_mode = ark.manager.in_safe_mode()
    local label_txt = l10n.t(safe_mode and "安全模式" or "Mod 管理")
    if state.entry_shadow ~= 0 and ark.ui.is_valid(state.entry_shadow) then
        ark.ui.set_text(state.entry_shadow, label_txt)
    end
    if state.entry_label ~= 0 and ark.ui.is_valid(state.entry_label) then
        ark.ui.set_text(state.entry_label, label_txt)
        M.set_rgb(state.entry_label, safe_mode and M.COL_SAFE_TINT or M.COL_WHITE)
    end
    if state.settings_entry_lbl ~= 0 and ark.ui.is_valid(state.settings_entry_lbl) then
        ark.ui.set_text(state.settings_entry_lbl, label_txt)
        M.set_rgb(state.settings_entry_lbl, safe_mode and M.COL_SAFE_TINT or M.COL_WHITE)
    end
end

function M.classify_mod(m)
    local disp_code = (type(m.display_type) == "string" and m.display_type ~= "") and m.display_type or "VIS"
    local disp_zh   = M.TYPE_LABELS[disp_code] or disp_code
    local tags = { disp_zh }
    if m.sandbox_enforced then table.insert(tags, "沙盒") end
    if m.risk_warning then table.insert(tags, "风险") end
    local compact_tags = table.concat(tags, "·")

    local state_tag = "已禁用"
    local badge_col = m.risk_warning and M.COL_BADGE_WARN or M.COL_BADGE_DISABLED
    local sub_text  = ""
    if m.is_first_party_extension then
        state_tag = "第一方扩展"
        badge_col = M.COL_BADGE_CORE
        sub_text  = (M.has_mod_config(m) and "[第一方扩展 · 内置配置]  " or "[第一方扩展]  ") .. m.id
    elseif m.protected then
        state_tag = "核心内置"
        badge_col = M.COL_BADGE_CORE
        sub_text  = "[核心内置 · 不可禁用/删除]  " .. m.id
    elseif m.incompatible_api then
        state_tag = "API 不兼容"
        badge_col = M.COL_BADGE_ERROR
        sub_text  = "[API 不兼容]  点击卡片查看完整报错"
    elseif m.awaiting_consent then
        state_tag = "待授权"
        badge_col = M.COL_BADGE_WARN
        sub_text  = "[待授权]  " .. compact_tags .. "  ·  点击查看高危权限"
    elseif m.quarantined then
        state_tag = "已隔离"
        badge_col = M.COL_BADGE_ERROR
        sub_text  = "[已隔离]  " .. compact_tags .. "  ·  点击查看异常详情"
    elseif m.requires_restart then
        state_tag = "需重启生效"
        badge_col = M.COL_BADGE_WARN
        sub_text  = "[需重启生效]  " .. compact_tags .. "  ·  " .. m.id
    elseif m.loaded then
        state_tag = "已启用"
        if disp_code == "EDIT" or disp_code == "HACK" then
            badge_col = M.COL_BADGE_ERROR
        elseif m.risk_warning then
            badge_col = M.COL_BADGE_WARN
        else
            badge_col = M.COL_BADGE_ENABLED
        end
        sub_text = "[已启用]  " .. compact_tags .. "  ·  " .. m.id
    else
        sub_text = "[已禁用]  " .. compact_tags .. "  ·  " .. m.id
    end
    return disp_code, disp_zh, compact_tags, state_tag, badge_col, sub_text
end

-- Supports pre-configuration of disabled mods that declare mod.json `settings`.
function M.has_mod_config(m)
    return ark.settings and ark.settings.has_config
           and ark.settings.has_config(m.id) or false
end

local function ext_visibility_item_id(ext_id)
    return "show_ext_" .. tostring(ext_id):gsub("[^%w_]", "_")
end

function M.discover_first_party_extensions(ver, exclude_ids)
    local ext_entries = {}
    if not (ark.registry and ark.registry.host_profile) then
        return ext_entries
    end
    local hp = ark.registry.host_profile()
    local mcs = (type(hp) == "table" and type(hp.module_capabilities) == "table")
        and hp.module_capabilities or nil
    if not mcs then return ext_entries end

    for ext_id, mc in pairs(mcs) do
        if type(ext_id) == "string"
            and ext_id:sub(1, 4) == "ark."
            and ext_id ~= "ark.mod_manager"
            and not (exclude_ids and exclude_ids[ext_id])
            and type(mc) == "table"
            and mc.active == true then
            local meta = M.FIRST_PARTY_EXT_META[ext_id]
            local caps = type(mc.active_capabilities) == "table" and mc.active_capabilities or {}
            table.insert(ext_entries, {
                id = ext_id,
                name = (meta and meta.name) or ext_id,
                version = ver or (ark.get_version() or M.FALLBACK_VERSION),
                display_type = (meta and meta.display_type) or "FUN",
                description = (meta and meta.description)
                    or ("第一方独立扩展（" .. ext_id .. "）。"),
                protected = true,
                is_first_party_extension = true,
                loaded = true,
                enabled = true,
                sandbox_enforced = false,
                risk_warning = false,
                capabilities = caps,
                _sort_order = (meta and meta.order) or 999,
            })
        end
    end
    table.sort(ext_entries, function(a, b)
        if a._sort_order ~= b._sort_order then
            return a._sort_order < b._sort_order
        end
        return a.id < b.id
    end)
    return ext_entries
end

function M.default_extension_visible(ext_id)
    return M.has_mod_config({ id = ext_id })
end

function M.is_extension_visible(ext_id)
    if ark.settings and ark.settings.get_option then
        local opt = ark.settings.get_option(ext_visibility_item_id(ext_id))
        if opt ~= nil then
            return opt ~= 0
        end
    end
    return M.default_extension_visible(ext_id)
end

function M.sync_extension_visibility_settings(ver, exclude_ids)
    local ext_entries = M.discover_first_party_extensions(ver, exclude_ids)
    if not (ark.settings and ark.settings.add_category and ark.settings.add_toggle) then
        return ext_entries
    end
    if ark.settings.clear_items then
        ark.settings.clear_items("extensions")
    end
    if #ext_entries > 0 then
        ark.settings.add_category("extensions", l10n.t("第一方扩展显示"), 10)
        for _, ext in ipairs(ext_entries) do
            local has_cfg = M.has_mod_config(ext)
            local default_opt = has_cfg and 1 or 0
            local desc = has_cfg
                and ("控制在 Mod 管理列表中是否显示「" .. ext.name .. "」（" .. ext.id .. "）。")
                or ("控制在 Mod 管理列表中是否显示「" .. ext.name .. "」（" .. ext.id .. "，无内置配置项，默认隐藏）。")
            ark.settings.add_toggle(
                ext_visibility_item_id(ext.id),
                "extensions",
                l10n.t("显示 " .. ext.name),
                l10n.t(desc),
                { l10n.t("隐藏"), l10n.t("显示") },
                default_opt
            )
        end
    end
    return ext_entries
end

function M.apply_panel_intro_anim(base, panel_scale, skip_intro_anim)
    if skip_intro_anim then
        ark.ui.set_scale(base, panel_scale, panel_scale)
        ark.ui.set_opacity(base, 255)
    else
        ark.ui.set_scale(base, panel_scale * 0.90, panel_scale * 0.90)
        ark.ui.set_opacity(base, 0)
        ark.fx.scale(base, panel_scale, panel_scale, 0.22, "out_back")
        ark.fx.fade(base, 0, 255, 0.18, "out_quad")
    end
end

return M
