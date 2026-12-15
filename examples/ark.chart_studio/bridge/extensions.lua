-- =============================================================================
-- bridge/extensions.lua — Automatic installation probe and graceful degradation
-- wrappers for all 8 first-party ArkModLoader extensions.
-- =============================================================================

local state = require("core.state")

local M = {}

local function safe_call(fn, ...)
    if type(fn) ~= "function" then return false, nil end
    return pcall(fn, ...)
end

function M.probe_all()
    local ext = {}
    local installed_mod_ids = {}
    if ark and ark.manager and ark.manager.list_mods then
        local ok, mods = pcall(ark.manager.list_mods)
        if ok and type(mods) == "table" then
            for _, m in ipairs(mods) do
                if m.id and (m.enabled ~= false) then
                    installed_mod_ids[m.id] = m
                end
            end
        end
    end

    -- 1. ark.modes (Courses / Custom Play Modifiers)
    do
        local avail = type(ark and ark.modes) == "table"
        local summary = "就绪"
        local action, action_label = nil, nil
        if avail then
            local ok_c, courses = safe_call(ark.modes.list_courses)
            local ok_m, mods = safe_call(ark.modes.list_modifiers)
            local ok_a, active = safe_call(ark.modes.get_active_modifiers)
            local c_n = (ok_c and type(courses) == "table") and #courses or 0
            local m_n = (ok_m and type(mods) == "table") and #mods or 0
            local a_n = (ok_a and type(active) == "table") and #active or 0
            summary = string.format("%d 修饰器 (已启用 %d) · %d 段位", m_n, a_n, c_n)
            if a_n > 0 and ark.modes.set_modifier_enabled then
                action_label = "清空修饰"
                action = function()
                    for _, mid in ipairs(active) do
                        local id = type(mid) == "table" and mid.id or mid
                        if id then pcall(ark.modes.set_modifier_enabled, id, false) end
                    end
                    return "已清空全部已启用游玩修饰器"
                end
            end
        end
        ext.modes = { installed = avail, summary = summary, action = action, action_label = action_label }
    end

    -- 2. ark.replay (Local Replay Recording & Playback)
    do
        local avail = type(ark and ark.replay) == "table"
        local summary = "就绪"
        if avail then
            local ok_l, list = safe_call(ark.replay.list)
            local n = (ok_l and type(list) == "table") and #list or 0
            summary = string.format("本地已存 %d 份录像", n)
        end
        ext.replay = { installed = avail, summary = summary }
    end

    -- 3. ark.partners (Custom & Vanilla Partner Management)
    do
        local avail = type(ark and ark.partners) == "table"
        local summary = "就绪"
        if avail then
            local ok_p, list = safe_call(ark.partners.list_custom)
            local n = (ok_p and type(list) == "table") and #list or 0
            local cur = ""
            if ark.partners.get_selected_custom then
                local ok_s, sel = safe_call(ark.partners.get_selected_custom)
                if ok_s and type(sel) == "table" and (sel.name or sel.id) then
                    cur = " · 当前: " .. tostring(sel.name or sel.id)
                elseif ok_s and type(sel) == "string" and sel ~= "" then
                    cur = " · 当前: " .. sel
                end
            end
            summary = string.format("%d 位自定义搭档%s", n, cur)
        end
        ext.partners = { installed = avail, summary = summary }
    end

    -- 4. ark.world (World Mode Maps & Stamina)
    do
        local avail = type(ark and ark.world) == "table"
        local summary = "就绪"
        if avail then
            local ok_m, maps = safe_call(ark.world.list_maps)
            local n = (ok_m and type(maps) == "table") and #maps or 0
            summary = string.format("检测到 %d 张世界地图", n)
        end
        ext.world = { installed = avail, summary = summary }
    end

    -- 5. ark.story (Visual Novel Story Extension)
    do
        local avail = type(ark and ark.story) == "table"
        local summary = "就绪"
        if avail then
            local ok_s, list = safe_call(ark.story.list_entries)
            local n = (ok_s and type(list) == "table") and #list or 0
            summary = n > 0 and ("自定义剧情 " .. n .. " 节") or "剧情脚本引擎就绪"
        end
        ext.story = { installed = avail, summary = summary }
    end

    -- 6. ark.live_art (Dynamic Live2D / Spine / Video Partner Art)
    do
        local avail = type(ark and ark.live_art) == "table" or (installed_mod_ids["ark.ext.live_art"] ~= nil)
        local summary = avail and "已自动启用主菜单避让层" or "未安装"
        ext.live_art = { installed = avail, summary = summary }
    end

    -- 7. ark.diagnostics (Crash & Perf Diagnostics)
    do
        local avail = type(ark and ark.diagnostics) == "table"
        local summary = "就绪"
        local action, action_label = nil, nil
        if avail then
            action_label = "导出日志"
            action = function()
                if ark.diagnostics.export_logs then
                    local ok, res = pcall(ark.diagnostics.export_logs)
                    return ok and ("诊断日志已导出: " .. tostring(res)) or ("导出失败: " .. tostring(res))
                end
                return "诊断拓展已连接"
            end
        end
        ext.diagnostics = { installed = avail, summary = summary, action = action, action_label = action_label }
    end

    -- 8. ark.updater (Self-Update & Integrity Service)
    do
        local avail = type(ark and ark.updater) == "table"
        local summary = avail and "更新服务可用" or "未安装"
        ext.updater = { installed = avail, summary = summary }
    end

    state.runtime.extensions = ext
    return ext
end

return M
