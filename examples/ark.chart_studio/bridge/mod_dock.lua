-- =============================================================================
-- bridge/mod_dock.lua — Standardized portable entry dock for third-party Mods
-- and detected first-party extensions.
--
-- Third-party Mod integration protocol:
--   1) RPC: ark.dispatch.call("ark.chart_studio.register_dock_entry", {
--          id = "my_mod.tool", title = "工具", icon = "...", order = 50,
--          rpc = "my_mod.open_ui", payload = {}
--      })
--   2) Registry: ark.registry.set("chart_studio.dock", "my_mod.tool", { ... })
-- =============================================================================

local state = require("core.state")
local theme = require("core.theme")

local M = {}

local dynamic_entries = {} -- id -> entry
local rpc_registered = false
local on_change_cb = nil

function M.set_on_change(cb)
    on_change_cb = cb
end

local function notify_changed()
    if on_change_cb then pcall(on_change_cb) end
end

function M.register_entry(spec)
    if type(spec) ~= "table" then return false, "entry must be a table" end
    local id = tostring(spec.id or "")
    if id == "" then return false, "entry.id is required" end
    dynamic_entries[id] = {
        id = id,
        owner = tostring(spec.owner or "external"),
        title = tostring(spec.title or id),
        icon = (type(spec.icon) == "string" and spec.icon ~= "") and spec.icon or theme.TEX.icon.dock,
        order = tonumber(spec.order) or 50,
        rpc = type(spec.rpc) == "string" and spec.rpc or nil,
        payload = spec.payload,
        on_click = type(spec.on_click) == "function" and spec.on_click or nil,
        badge = spec.badge,
    }
    notify_changed()
    return true
end

function M.unregister_entry(id)
    if not id or not dynamic_entries[id] then return false end
    dynamic_entries[id] = nil
    notify_changed()
    return true
end

function M.setup_rpc()
    if rpc_registered or not ark or not ark.dispatch or not ark.dispatch.register then return end
    pcall(ark.dispatch.register, "ark.chart_studio.register_dock_entry", function(spec)
        local ok, err = M.register_entry(spec)
        return { ok = ok, error = err }
    end)
    pcall(ark.dispatch.register, "ark.chart_studio.unregister_dock_entry", function(id_or_tbl)
        local id = type(id_or_tbl) == "table" and id_or_tbl.id or id_or_tbl
        return { ok = M.unregister_entry(id) }
    end)
    pcall(ark.dispatch.register, "ark.chart_studio.list_dock_entries", function()
        local out = {}
        for _, e in pairs(dynamic_entries) do
            out[#out + 1] = { id = e.id, title = e.title, owner = e.owner, order = e.order }
        end
        return out
    end)
    rpc_registered = true
end

function M.teardown_rpc()
    -- Dispatch channels registered by this mod are automatically cleaned up by runtime on ModUnloadEvent.
    rpc_registered = false
end

-- Build ordered dock items merging built-in studio/extension shortcuts + registry + dynamic RPC mods
function M.collect_items(callbacks)
    callbacks = callbacks or {}
    local items = {}
    local seen = {}

    local function push(entry)
        if not entry or not entry.id or seen[entry.id] then return end
        seen[entry.id] = true
        items[#items + 1] = entry
    end

    -- 1. Built-in interactive extension quick-config panels (auto-hidden if extension absent)
    local ext = state.runtime.extensions or {}

    if ext.modes and ext.modes.installed then
        push({
            id = "builtin.modes",
            title = "模式/修饰",
            icon = theme.TEX.icon.dock,
            order = 10,
            on_click = function() if callbacks.open_modal then callbacks.open_modal("ext_modes") end end,
        })
    end
    if ext.partners and ext.partners.installed then
        push({
            id = "builtin.partners",
            title = "搭档切换",
            icon = theme.TEX.icon.star,
            order = 15,
            on_click = function() if callbacks.open_modal then callbacks.open_modal("ext_partners") end end,
        })
    end
    if ext.replay and ext.replay.installed then
        push({
            id = "builtin.replay",
            title = "回放控制",
            icon = theme.TEX.icon.play,
            order = 20,
            on_click = function() if callbacks.open_modal then callbacks.open_modal("ext_replay") end end,
        })
    end
    if (ext.world and ext.world.installed) or (ext.story and ext.story.installed) then
        push({
            id = "builtin.world_story",
            title = "世界/剧情",
            icon = theme.TEX.icon.pack,
            order = 25,
            on_click = function() if callbacks.open_modal then callbacks.open_modal("ext_world") end end,
        })
    end
    if ext.diagnostics and ext.diagnostics.installed then
        push({
            id = "builtin.diag",
            title = "诊断导出",
            icon = theme.TEX.icon.settings,
            order = 30,
            on_click = function() if callbacks.open_modal then callbacks.open_modal("ext_diag") end end,
        })
    end

    -- 2. Third-party mods discovered via ark.registry ("chart_studio.dock")
    if ark and ark.registry and ark.registry.list then
        local ok, reg_list = pcall(ark.registry.list, "chart_studio.dock")
        if ok and type(reg_list) == "table" then
            for k, v in pairs(reg_list) do
                if type(v) == "table" then
                    local id = tostring(v.id or k)
                    push({
                        id = id,
                        title = tostring(v.title or id),
                        icon = (type(v.icon) == "string" and v.icon ~= "") and v.icon or theme.TEX.icon.dock,
                        order = tonumber(v.order) or 60,
                        rpc = type(v.rpc) == "string" and v.rpc or nil,
                        payload = v.payload,
                    })
                end
            end
        end
    end

    -- 3. Third-party mods registered dynamically via ark.dispatch
    for _, e in pairs(dynamic_entries) do
        push(e)
    end

    -- 4. Always provide 1-tap All-Mod Settings Launcher + Conflict Health entry
    push({
        id = "builtin.mod_settings",
        title = "Mod 设置",
        icon = theme.TEX.icon.settings,
        order = 85,
        on_click = function() if callbacks.open_modal then callbacks.open_modal("mod_settings", 1) end end,
    })

    local conflict_n = #(state.runtime.conflicts or {})
    push({
        id = "builtin.conflicts",
        title = conflict_n > 0 and ("冲突(" .. conflict_n .. ")") or "健康体检",
        icon = conflict_n > 0 and theme.TEX.icon.conflict or theme.TEX.icon.dock,
        order = 92,
        on_click = function() if callbacks.open_modal then callbacks.open_modal("conflicts") end end,
    })

    table.sort(items, function(a, b)
        if (a.order or 50) ~= (b.order or 50) then return (a.order or 50) < (b.order or 50) end
        return tostring(a.id) < tostring(b.id)
    end)

    return items
end

function M.invoke(item, context)
    if not item then return end
    if type(item.on_click) == "function" then
        local ok, err = pcall(item.on_click, context)
        if not ok then state.notify("入口调用失败: " .. tostring(err), 3.0) end
        return
    end
    if type(item.rpc) == "string" and item.rpc ~= "" and ark and ark.dispatch and ark.dispatch.call then
        local payload = item.payload or context or {}
        local ok, res = pcall(ark.dispatch.call, item.rpc, payload)
        if not ok then
            state.notify("Mod 入口 RPC 失败: " .. tostring(res), 3.0)
        end
        return
    end
    state.notify("入口未绑定回调: " .. tostring(item.title), 2.2)
end

return M
