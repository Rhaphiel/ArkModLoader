-- =============================================================================
-- ArkModLoader Built-in Mod Manager — WebView Panel Controller
-- =============================================================================

local common = require("ui.common")

local M = {}

local UI_MODE_STORAGE_KEY = "manager_ui_mode"
local active_handle = 0
local active_settings_handle = 0

function M.get_ui_mode()
    if ark.storage and ark.storage.get then
        local v = ark.storage.get(UI_MODE_STORAGE_KEY)
        if v == "cocos" or v == "webview" or v == "auto" then
            return v
        end
    end
    return "cocos"
end

function M.set_ui_mode(mode)
    if ark.storage and ark.storage.set then
        ark.storage.set(UI_MODE_STORAGE_KEY, mode)
        if ark.storage.save then pcall(ark.storage.save) end
    end
end

function M.should_use_webview()
    if not (ark.webview and ark.webview.is_available and ark.webview.is_available()) then
        return false
    end
    return M.get_ui_mode() == "webview"
end

function M.is_open()
    return active_handle ~= 0 and ark.webview and ark.webview.is_open and ark.webview.is_open(active_handle)
end

function M.close()
    if active_settings_handle ~= 0 and ark.webview and ark.webview.close then
        local sh = active_settings_handle
        active_settings_handle = 0
        pcall(ark.webview.close, sh, "closed_silent")
    else
        active_settings_handle = 0
    end
    if active_handle ~= 0 and ark.webview and ark.webview.close then
        local h = active_handle
        active_handle = 0
        ark.webview.close(h, "closed")
    else
        active_handle = 0
    end
end

local function toolbox_actions()
    return require("ui.toolbox").actions({
        close_panel = M.close,
        is_open = M.is_open,
        rebuild_panel = function()
            if M.is_open() then
                ark.webview.post_message(active_handle, "manager:refresh", {})
            end
        end,
    })
end

local function build_snapshot()
    local ver = (ark.get_version and ark.get_version()) or common.FALLBACK_VERSION
    local safe_mode = (ark.manager and ark.manager.in_safe_mode and ark.manager.in_safe_mode()) == true
    local raw_mods = (ark.manager and ark.manager.list_mods and ark.manager.list_mods()) or {}
    local srv_info = (ark.manager and ark.manager.server_info and ark.manager.server_info()) or { is_official = true, mode = "official" }
    local srv_tag = (srv_info.mode == "offline") and "离线" or (srv_info.is_official and "官方服" or "社区服")
    local mode_tag = safe_mode and "安全模式" or ((ark.get_sandbox_mode and ark.get_sandbox_mode() == "offline") and "离线沙盒" or "标准模式")
    local crash_st = (ark.manager and ark.manager.crash_status and ark.manager.crash_status()) or {}

    local seen_ids = {}
    local insert_pos = 1
    for i, m in ipairs(raw_mods) do
        if type(m.id) == "string" then seen_ids[m.id] = true end
        if m.protected then insert_pos = i + 1 end
    end
    if common.sync_extension_visibility_settings then
        local ext_entries = common.sync_extension_visibility_settings(ver, seen_ids)
        local shown_idx = 0
        for _, ext in ipairs(ext_entries) do
            if common.is_extension_visible(ext.id) then
                shown_idx = shown_idx + 1
                table.insert(raw_mods, insert_pos + shown_idx - 1, ext)
            end
        end
    end

    local mods = {}
    for _, m in ipairs(raw_mods) do
        local disp_code, disp_zh, _, state_tag = common.classify_mod(m)
        local decl_code = (type(m.declared_type) == "string" and m.declared_type ~= "") and m.declared_type or disp_code
        local decl_zh = common.TYPE_LABELS[decl_code] or decl_code

        local perms = {}
        local raw_perms = (type(m.capabilities) == "table" and #m.capabilities > 0) and m.capabilities or m.pending_permissions
        if type(raw_perms) == "table" then
            for _, p in ipairs(raw_perms) do
                perms[#perms + 1] = tostring(p)
            end
        end
        local pending = {}
        local pending_labels = {}
        if type(m.pending_permissions) == "table" then
            for _, p in ipairs(m.pending_permissions) do
                local key = tostring(p)
                pending[#pending + 1] = key
                pending_labels[#pending_labels + 1] = (common.PERM_DESCRIPTIONS and common.PERM_DESCRIPTIONS[key]) or key
            end
        end
        mods[#mods + 1] = {
            id = tostring(m.id or ""),
            name = tostring(m.name or m.id or ""),
            version = tostring(m.version or "0.0.0"),
            author = tostring(m.author or ""),
            description = tostring(m.description or ""),
            manifest_version = tonumber(m.manifest_version) or 1,
            loader_api = tostring(m.loader_api or ""),
            priority = tonumber(m.priority) or 0,
            type = disp_code,
            type_label = disp_zh,
            declared_type = decl_code,
            declared_type_label = decl_zh,
            state_tag = state_tag,
            enabled = m.enabled == true,
            loaded = m.loaded == true,
            protected = m.protected == true,
            quarantined = m.quarantined == true,
            incompatible_api = m.incompatible_api == true,
            requires_restart = m.requires_restart == true,
            is_native = m.is_native == true,
            native_active = m.native_active == true,
            awaiting_consent = (m.awaiting_consent == true) or ((not m.enabled) and #pending > 0),
            sandbox_enforced = m.sandbox_enforced == true,
            sandbox_declared = m.sandbox_declared,
            server_is_official = m.server_is_official == true,
            risk_warning = m.risk_warning == true,
            risk_reason = tostring(m.risk_reason or ""),
            high_risk_capabilities = tonumber(m.high_risk_capabilities) or 0,
            virtual_extension = (m.is_first_party_extension == true) or (m.virtual_extension == true),
            has_config = common.has_mod_config and common.has_mod_config(m) or false,
            permissions = perms,
            pending_permissions = pending,
            pending_permission_labels = pending_labels,
            last_error = tostring(m.last_error or ""),
        }
    end

    local ipc_info = {
        running = false,
        port = 0,
        developer_mode = false,
        token = "",
        token_short = "",
        owner_mod_id = "",
        can_start = type(ark.ipc and ark.ipc.start_server) == "function",
    }
    if ark.ipc and ark.ipc.pairing_info then
        local pair = ark.ipc.pairing_info()
        if type(pair) == "table" then
            ipc_info.running = pair.running == true
            ipc_info.port = tonumber(pair.port) or 0
            ipc_info.developer_mode = pair.developer_mode == true
            ipc_info.token = tostring(pair.token or "")
            ipc_info.token_short = tostring(pair.token_short or "")
            ipc_info.owner_mod_id = tostring(pair.owner_mod_id or "")
        end
    end

    local tools = {}
    for i, action in ipairs(toolbox_actions()) do
        tools[#tools + 1] = {
            id = tostring(i), title = action.title, description = action.sub,
            button = action.btn, style = action.style,
        }
    end
    return {
        version = ver,
        safe_mode = safe_mode,
        safe_mode_exit_scheduled = crash_st.safe_mode_exit_scheduled == true,
        server_tag = srv_tag,
        mode_tag = mode_tag,
        status_text = common.state.status_text or "",
        ipc = ipc_info,
        mods = mods,
        tools = tools,
    }
end

local function find_raw_mod(mod_id)
    local raw_mods = (ark.manager and ark.manager.list_mods and ark.manager.list_mods()) or {}
    for _, m in ipairs(raw_mods) do
        if m.id == mod_id then return m end
    end
    return nil
end

function M.open(fallback_open_cocos)
    if not M.should_use_webview() then
        return false
    end
    if M.is_open() then
        M.close()
        return true
    end

    local h, err = ark.webview.open({
        entry = "web/index.html",
        title = "ArkModLoader Mod Manager",
        mode = "modal",
        width_ratio = 0.92,
        height_ratio = 0.88,
        backdrop_dismiss = true,
        close_on_back = false,
        close_on_gameplay = true,
        allow_vfs_assets = true,
        initial_data = build_snapshot(),
        on_invoke = function(method, payload)
            if method == "get_state" then
                return build_snapshot()
            elseif method == "run_tool" then
                local id = tonumber(payload and payload.id)
                local action = id and toolbox_actions()[id]
                if not action then return nil, "未知工具" end
                action.run()
                return { ok = true, message = common.state.status_text or "" }
            elseif method == "import_mod" then
                local pst = (ark.platform and ark.platform.status) and ark.platform.status() or nil
                if pst and pst.jni_bridge_available and ark.platform.pick_file and ark.manager and ark.manager.import_archive then
                    common.state.status_text = "请在文件选择器中选择 Mod 压缩包 (.zip)..."
                    local req_id, pick_err = ark.platform.pick_file("*/*", function(ok, staged_path, perr)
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
                            common.state.status_text = (perr and perr ~= "")
                                and ("已取消或读取失败: " .. common.truncate_str(perr, 40))
                                or "已取消选择压缩包"
                        else
                            local count, imp_err, _ids, subdir = ark.manager.import_archive(staged_path)
                            release_stage()
                            if count and count > 0 then
                                common.state.status_text = (subdir and subdir ~= "")
                                    and string.format("已导入 %d 个 Mod 至 mods/%s/ 并完成热重载", count, subdir)
                                    or string.format("已导入 %d 个 Mod 至 mods/ 并完成热重载", count)
                            else
                                common.state.status_text = "导入失败: " .. common.truncate_str(imp_err or "压缩包中未发现有效 Mod", 44)
                            end
                        end
                        if common.update_entry_badge then common.update_entry_badge() end
                        if M.is_open() then
                            ark.webview.post_message(active_handle, "manager:refresh", {})
                        end
                    end)
                    if not req_id then
                        common.state.status_text = "无法打开文件选择器: " .. common.truncate_str(pick_err or "未知错误", 40)
                        return nil, common.state.status_text
                    end
                    return { ok = true, pending = true, message = common.state.status_text }
                end

                if not (ark.manager and ark.manager.import_pending) then
                    return nil, "当前宿主不支持导入 Mod"
                end
                local count, ierr = ark.manager.import_pending()
                if count and count > 0 then
                    common.state.status_text = string.format("成功导入 %d 个 Mod 并完成热重载", count)
                else
                    local idir = (ark.manager.get_import_dir and ark.manager.get_import_dir()) or "import/"
                    common.state.status_text = (ierr and ierr ~= "")
                        and ("导入提示: " .. common.truncate_str(ierr, 42))
                        or ("未发现待导入 Mod，请放入: " .. common.truncate_str(idir, 36))
                end
                if common.update_entry_badge then common.update_entry_badge() end
                return { ok = true, message = common.state.status_text }
            elseif method == "toggle_mod" then
                local id = payload and payload.id
                local en = payload and payload.enabled == true
                local grant_consent = payload and payload.grant_consent == true
                if type(id) ~= "string" or id == "" then return nil, "invalid mod id" end
                local m = find_raw_mod(id)
                local mod_name = (m and m.name) or id
                if en and grant_consent and ark.manager and ark.manager.grant_permissions then
                    local gok, gerr = ark.manager.grant_permissions(id, nil, false)
                    if not gok then return nil, tostring(gerr or "permission grant failed") end
                end
                local ok, rerr = ark.manager.set_enabled(id, en)
                if not ok then return nil, tostring(rerr or "toggle failed") end
                if common.update_entry_badge then common.update_entry_badge() end
                local msg
                if grant_consent and en then
                    msg = mod_name .. ((m and m.is_native) and " 已授权，重启后生效" or " 已授权并启用")
                elseif m and m.is_native then
                    msg = mod_name .. " 设置已保存，重启后生效"
                elseif en and m and m.risk_warning and type(m.risk_reason) == "string" and m.risk_reason ~= "" then
                    msg = "风险提醒: " .. m.risk_reason
                elseif m and m.quarantined and en then
                    msg = mod_name .. " 已重试加载"
                else
                    msg = mod_name .. (en and " 已启用并热重载" or " 已禁用并卸载")
                end
                common.state.status_text = msg
                return { ok = true, message = msg }
            elseif method == "uninstall_mod" then
                local id = payload and payload.id
                if type(id) ~= "string" or id == "" then return nil, "invalid mod id" end
                if not (ark.manager and ark.manager.delete_mod) then return nil, "delete unavailable" end
                local ok, rerr = ark.manager.delete_mod(id)
                if not ok then return nil, tostring(rerr or "delete failed") end
                if common.update_entry_badge then common.update_entry_badge() end
                common.state.status_text = "已删除 Mod: " .. id
                return { ok = true, message = common.state.status_text }
            elseif method == "open_config" then
                local id = payload and payload.id
                local name = payload and payload.name
                if type(id) ~= "string" or id == "" then return nil, "invalid mod id" end
                local cfg_h, cerr = ark.webview.open_settings(id, name, {
                    on_close = function()
                        active_settings_handle = 0
                        if M.is_open() then
                            ark.webview.post_message(active_handle, "manager:refresh", {})
                        end
                    end
                })
                if not cfg_h then
                    return nil, tostring(cerr or "无法打开配置")
                end
                active_settings_handle = cfg_h
                return { ok = true, handle = cfg_h }
            elseif method == "ipc_start_debug" then
                local id = payload and payload.id
                if type(id) ~= "string" or id == "" then return nil, "invalid mod id" end
                if not (ark.ipc and ark.ipc.start_server) then return nil, "IPC 调试服务不可用" end
                local started, port = ark.ipc.start_server(24680)
                if not started then
                    common.state.status_text = "无法开启调试：" .. tostring(port)
                    return nil, common.state.status_text
                end
                if ark.ipc.set_dev_mod_scope then ark.ipc.set_dev_mod_scope(id) end
                if ark.ipc.rotate_token then ark.ipc.rotate_token() end
                if ark.ipc.set_developer_mode then ark.ipc.set_developer_mode(true) end
                common.state.status_text = string.format("调试已开启 · 端口 %s · 可在核心详情查看配对令牌", tostring(port))
                return { ok = true, message = common.state.status_text }
            elseif method == "ipc_stop_debug" then
                if not (ark.ipc and ark.ipc.stop_server) then return nil, "IPC 调试服务不可用" end
                if ark.ipc.set_developer_mode then ark.ipc.set_developer_mode(false) end
                if ark.ipc.set_dev_mod_scope then ark.ipc.set_dev_mod_scope({}) end
                local stopped = ark.ipc.stop_server()
                common.state.status_text = stopped and "调试服务已停止" or "无法停止调试服务"
                if not stopped then return nil, common.state.status_text end
                return { ok = true, message = common.state.status_text }
            elseif method == "reload_all" then
                if not (ark.manager and ark.manager.reload_all) then return nil, "reload unavailable" end
                local res = ark.manager.reload_all()
                if common.update_entry_badge then common.update_entry_badge() end
                if not res then return nil, "未收到重载结果" end
                if res.busy then return nil, "其他操作正在进行，请稍后重试" end
                if res.safe_mode then
                    common.state.status_text = res.safe_mode_exit_scheduled
                        and "当前仍处于安全模式，请重启游戏以完成退出并加载 Mod"
                        or "当前处于安全模式，用户 Mod 已暂停；请先退出安全模式并重启"
                    return { ok = true, message = common.state.status_text }
                end
                if res.requires_restart then
                    common.state.status_text = "需要重启后才能完成热重载"
                    return { ok = true, message = common.state.status_text }
                end
                common.state.status_text = string.format("热重载完成：已加载 %d/%d（隔离 %d）",
                    res.loaded or 0, res.discovered or 0, res.quarantined or 0)
                return { ok = true, message = common.state.status_text }
            elseif method == "export_backup" then
                if not (ark.manager and ark.manager.export_backup) then return nil, "backup unavailable" end
                local res = ark.manager.export_backup()
                if res and res.ok then
                    return { ok = true, message = "备份已导出: " .. common.basename_of(res.archive_path or "") }
                end
                return nil, tostring(res and res.error or "备份失败")
            elseif method == "export_logs" then
                if not (ark.manager and ark.manager.export_logs) then return nil, "logs unavailable" end
                local res = ark.manager.export_logs()
                if res and res.ok then
                    return { ok = true, message = "诊断日志已导出: " .. common.basename_of(res.archive_path or "") }
                end
                return nil, tostring(res and res.error or "导出失败")
            elseif method == "exit_safe_mode" then
                if not (ark.manager and ark.manager.exit_safe_mode) then return nil, "exit_safe_mode unavailable" end
                local res = ark.manager.exit_safe_mode()
                if common.update_entry_badge then common.update_entry_badge() end
                if not res then return nil, "未收到退出安全模式的结果" end
                if res.busy then return nil, "其他操作正在进行，请稍后重试" end
                common.state.status_text = res.requires_restart
                    and "已计划下次启动退出安全模式，重启后生效"
                    or "已重置安全模式状态并重新加载用户 Mod"
                return { ok = true, message = common.state.status_text }
            elseif method == "switch_to_cocos" then
                M.set_ui_mode("cocos")
                M.close()
                if type(fallback_open_cocos) == "function" then
                    fallback_open_cocos()
                end
                return { ok = true }
            end
            return nil, "unknown method: " .. tostring(method)
        end,
        on_close = function(reason)
            active_handle = 0
            if active_settings_handle ~= 0 and ark.webview and ark.webview.close then
                local sh = active_settings_handle
                active_settings_handle = 0
                pcall(ark.webview.close, sh, "closed_silent")
            else
                active_settings_handle = 0
            end
            if reason == "render_process_crashed" or reason == "render_process_killed" then
                ark.log("warn", "Mod Manager WebView crashed; falling back to CocosUI")
                if type(fallback_open_cocos) == "function" then
                    fallback_open_cocos()
                end
            end
        end,
    })

    if not h then
        ark.log("warn", "Mod Manager WebView open failed (" .. tostring(err) .. "); falling back to CocosUI")
        return false
    end
    active_handle = h
    return true
end

return M
