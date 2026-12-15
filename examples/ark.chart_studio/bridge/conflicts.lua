-- =============================================================================
-- bridge/conflicts.lua — Runtime Mod conflict checker, hook arbitration probe,
-- parser extension audit, and LiveCatalog memory/collision health monitor.
-- =============================================================================

local state = require("core.state")

local M = {}

local KNOWN_CONFLICTING_MODS = {
    ["ark.custom_importer"] = {
        severity = "error",
        message = "与极简歌曲导入器同时启用会导致暂存区与自定义曲包重复注册，建议禁用 ark.custom_importer。",
    },
}

local SONG_SELECT_KEYWORDS = { "songselect", "song_select", "packselect", "pack_select", "chart_manager", "importer" }

function M.scan()
    local findings = {}

    -- 1. Inspect loaded mods via ark.manager.list_mods()
    if ark and ark.manager and ark.manager.list_mods then
        local ok, mods = pcall(ark.manager.list_mods)
        if ok and type(mods) == "table" then
            for _, m in ipairs(mods) do
                local id = tostring(m.id or "")
                local enabled = (m.enabled ~= false) and (m.loaded ~= false)
                if id ~= "" and id ~= state.MOD_ID and enabled then
                    local known = KNOWN_CONFLICTING_MODS[id]
                    if known then
                        findings[#findings + 1] = {
                            severity = known.severity,
                            source = id,
                            message = known.message,
                        }
                    else
                        local low = id:lower()
                        for _, kw in ipairs(SONG_SELECT_KEYWORDS) do
                            if low:find(kw, 1, true) then
                                findings[#findings + 1] = {
                                    severity = "warn",
                                    source = id,
                                    message = "检测到同领域选曲/导入类 Mod，如出现界面重叠请在设置中切换入口模式。",
                                }
                                break
                            end
                        end
                    end
                end
            end
        end
    end

    -- 2. Inspect native hook claims for competition on song_select / main_menu / audio
    if ark and ark.hooks and ark.hooks.active_claim then
        local domains = { "song_select", "main_menu", "pack_select", "live_catalog" }
        for _, dom in ipairs(domains) do
            local ok, claim = pcall(ark.hooks.active_claim, dom)
            if ok and type(claim) == "table" and claim.owner and claim.owner ~= "" and claim.owner ~= state.MOD_ID then
                findings[#findings + 1] = {
                    severity = "warn",
                    source = tostring(claim.owner),
                    message = "钩子域 '" .. dom .. "' 当前由 " .. tostring(claim.owner) .. " 声明占用。",
                }
            end
        end
    end

    -- 3. Inspect registered parser extensions transforming songlist / packlist
    if ark and ark.parser and ark.parser.list then
        local ok, plist = pcall(ark.parser.list)
        if ok and type(plist) == "table" then
            for _, pe in ipairs(plist) do
                local tgt = tostring(pe.target or "")
                local owner = tostring(pe.owner or pe.owner_mod_id or "unknown")
                if (tgt == "song" or tgt == "pack" or tgt == "songlist" or tgt == "packlist") and owner ~= state.MOD_ID then
                    findings[#findings + 1] = {
                        severity = "warn",
                        source = owner,
                        message = "检测到外部解析拓展修改 '" .. tgt .. "' 数据流，导入/编辑时将自动兼容其字段。",
                    }
                end
            end
        end
    end

    -- 4. Inspect LiveCatalog health (collisions & retired index buffer footprint)
    if ark and ark.catalog and ark.catalog.live_status then
        local ok, st = pcall(ark.catalog.live_status)
        if ok and type(st) == "table" then
            if (tonumber(st.collision_count) or 0) > 0 then
                findings[#findings + 1] = {
                    severity = "warn",
                    source = "LiveCatalog",
                    message = "曾检测到 " .. tostring(st.collision_count) .. " 次官方曲目 ID 碰撞并已自动隔离。",
                }
            end
            local retired_mb = (tonumber(st.retired_index_bytes) or 0) / (1024 * 1024)
            if retired_mb > 16.0 then
                findings[#findings + 1] = {
                    severity = "warn",
                    source = "Memory",
                    message = string.format("本次会话热重载索引保留缓冲区已达 %.1f MB，建议重启游戏释放。", retired_mb),
                }
            end
        end
    end

    -- 5. Verify required permissions / SDK availability
    if not (ark and ark.catalog and ark.catalog.set_pack_hidden) then
        findings[#findings + 1] = {
            severity = "warn",
            source = "SDK",
            message = "当前运行时缺少 set_pack_hidden 接口，官方曲包隐藏仅在工坊内生效（原生选包需更新加载器）。",
        }
    end
    if not (ark and ark.platform and ark.platform.copy_import_file) then
        findings[#findings + 1] = {
            severity = "error",
            source = "SDK",
            message = "当前运行时缺少 copy_import_file / store_patch_file 接口，请使用最新 3.1.0+ 运行时。",
        }
    end

    state.runtime.conflicts = findings
    return findings
end

return M
