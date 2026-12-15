-- =============================================================================
-- ArkModLoader Built-in Mod Manager — VIEW C: Backup, Recovery & Inspector Toolbox
-- =============================================================================

local common       = require("ui.common")
local inspector    = require("ui.inspector")
local perf_monitor = require("ui.perf_monitor")
local web_panel    = require("ui.web_panel")

local M = {}

local function try_share_zip(zip_path, title, ctx_rebuild, is_open)
    if type(zip_path) ~= "string" or zip_path == "" then return end
    local state = common.state
    local pst = (ark.platform and ark.platform.status) and ark.platform.status() or nil
    if pst and pst.jni_bridge_available and ark.platform.export_file_to_directory then
        local fname = common.basename_of(zip_path)
        local req_id = ark.platform.export_file_to_directory(
            zip_path, fname, "application/zip",
            function(ok, exported_path, err)
                if ok and type(exported_path) == "string" and exported_path ~= "" then
                    state.status_text = (title or "导出") .. "已保存至: " .. common.truncate_str(exported_path, 48)
                elseif err and err ~= "" and err ~= "Cancelled" then
                    state.status_text = "自选目录导出失败，已保留默认路径: " .. common.basename_of(zip_path)
                end
                if ctx_rebuild and ((is_open and is_open()) or state.panel_open) then ctx_rebuild(true) end
            end)
        if req_id then return end
    end
    if ark.platform and ark.platform.share_file then
        pcall(ark.platform.share_file, zip_path, "application/zip", title or "ArkModLoader")
    end
end

function M.actions(ctx)
    local state = common.state
    local function is_open()
        return (ctx.is_open and ctx.is_open()) or state.panel_open
    end
    local insp_active = inspector.is_active()
    local perf_active = perf_monitor.is_active()
    local sec_status  = (ark.manager and ark.manager.platform_security_status)
        and ark.manager.platform_security_status() or nil
    local dcl_allowed = (sec_status and sec_status.allow_unbundled_native_extensions == true)
        or ((ark.manager and ark.manager.allow_unbundled_native_extensions)
            and ark.manager.allow_unbundled_native_extensions() == true) or false
    local dcl_avail   = sec_status and sec_status.private_dcl_available == true or false
    local dcl_staged  = sec_status and (tonumber(sec_status.staged_dcl_count) or 0) or 0
    local ios_dbg     = sec_status and sec_status.ios_cs_debugged == true or false
    local ios_mode    = sec_status and tostring(sec_status.ios_execution_mode or "standard") or "standard"
    local tex_stats   = (ark.ui and ark.ui.get_texture_stats) and ark.ui.get_texture_stats() or nil
    local tex_mb      = tex_stats and string.format("%.1f", (tonumber(tex_stats.total_bytes) or 0) / (1024.0 * 1024.0)) or "0.0"
    local tex_cnt     = tex_stats and (tonumber(tex_stats.texture_count) or 0) or 0
    local tools = {
        {
            title = "一键导出全量备份 (.zip)",
            sub   = "打包 mods/、mods_state.dat、settings.cfg、mod_data/ 与 profiles/",
            col   = common.COL_BADGE_ENABLED,
            btn   = "立即备份",
            style = "primary",
            run   = function()
                if not (ark.manager and ark.manager.export_backup) then
                    state.status_text = "当前宿主不支持备份接口"
                    ctx.rebuild_panel(true)
                    return
                end
                local res = ark.manager.export_backup()
                if res and res.ok then
                    state.status_text = string.format("备份成功：%s（%d 个文件，%d 个 Mod）",
                        common.basename_of(res.archive_path), res.file_count or 0, #(res.included_mods or {}))
                    try_share_zip(res.archive_path, "ArkModLoader 全量备份", ctx.rebuild_panel, ctx.is_open)
                else
                    state.status_text = "备份失败: " .. common.truncate_str((res and res.error) or "未知错误", 42)
                end
                ctx.rebuild_panel(true)
            end,
        },
        {
            title = "从备份 ZIP 恢复环境",
            sub   = "校验 ARK_BACKUP_MANIFEST 后覆盖还原全部 Mod 与配置并热重载",
            col   = common.COL_BADGE_CORE,
            btn   = "选择备份",
            style = "secondary",
            run   = function()
                if not (ark.manager and ark.manager.restore_backup) then
                    state.status_text = "当前宿主不支持备份恢复接口"
                    ctx.rebuild_panel(true)
                    return
                end
                local pst = (ark.platform and ark.platform.status) and ark.platform.status() or nil
                if not (pst and pst.jni_bridge_available and ark.platform.pick_file) then
                    state.status_text = "当前环境未连接系统文件选择器，无法选取备份包"
                    ctx.rebuild_panel(true)
                    return
                end
                state.status_text = "请选择之前导出的 ArkModLoader 备份 ZIP..."
                if state.status_label ~= 0 and ark.ui.is_valid(state.status_label) then
                    common.set_text(state.status_label, state.status_text)
                end
                ark.platform.pick_file("application/zip", function(ok, staged_path, err)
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
                            or "已取消选择备份文件"
                        if is_open() then ctx.rebuild_panel(true) end
                        return
                    end
                    local function do_restore()
                        local r = ark.manager.restore_backup(staged_path)
                        release_stage()
                        if r and r.ok then
                            local inactive = 0
                            for _, mod in ipairs(ark.manager.list_mods() or {}) do
                                if not mod.protected and mod.enabled and not mod.loaded then
                                    inactive = inactive + 1
                                end
                            end
                            state.status_text = string.format("已恢复 %d 个文件（%d 个 Mod）",
                                r.restored_files or 0, r.restored_mods or 0)
                            if inactive > 0 then
                                state.status_text = state.status_text .. string.format("，%d 个已启用 Mod 未启动，请查看详情", inactive)
                            end
                        else
                            state.status_text = "恢复失败: " .. common.truncate_str((r and r.error) or "清单无效", 44)
                        end
                        common.update_entry_badge()
                        if is_open() then ctx.rebuild_panel(false) end
                    end
                    if ark.platform.show_confirm then
                        ark.platform.show_confirm(
                            common.t("确认恢复全量备份"),
                            common.t("恢复备份将覆盖当前用户 Mod 列表、启用状态与配置文件（受保护核心不受影响），是否继续？"),
                            common.t("确认恢复"), common.t("取消"),
                            function(accepted)
                                if accepted then
                                    do_restore()
                                else
                                    release_stage()
                                    state.status_text = "已取消恢复备份"
                                    if is_open() then ctx.rebuild_panel(true) end
                                end
                            end)
                    else
                        do_restore()
                    end
                end)
            end,
        },
        {
            title = "导出启动与崩溃诊断日志",
            sub   = "打包 CrashGuard 哨兵记录、运行日志与当前 Mod 状态快照",
            col   = common.COL_BADGE_CORE,
            btn   = "导出日志",
            style = "secondary",
            run   = function()
                if not (ark.manager and ark.manager.export_logs) then
                    state.status_text = "当前宿主不支持日志导出接口"
                    ctx.rebuild_panel(true)
                    return
                end
                local res = ark.manager.export_logs()
                if res and res.ok then
                    state.status_text = string.format("日志已导出：%s（%d 个文件）",
                        common.basename_of(res.archive_path), res.file_count or 0)
                    try_share_zip(res.archive_path, "ArkModLoader 诊断日志", ctx.rebuild_panel, ctx.is_open)
                else
                    state.status_text = "导出日志失败: " .. common.truncate_str((res and res.error) or "未知错误", 42)
                end
                ctx.rebuild_panel(true)
            end,
        },
        {
            title = "节点树 Inspector 浮窗",
            sub   = insp_active
                and "运行中：点击任意场景节点高亮包围盒并显示 ark.node-ids 语义 ID"
                or "开启跨场景调试浮窗，点击界面实时拾取 node_id、RTTI 类名与坐标",
            col   = insp_active and common.COL_BADGE_ENABLED or common.COL_BADGE_CORE,
            btn   = insp_active and "关闭浮窗" or "开启浮窗",
            style = insp_active and "danger" or "primary",
            run   = function()
                if inspector.is_active() then
                    inspector.destroy()
                    state.status_text = "已关闭节点树 Inspector 浮窗"
                    ctx.rebuild_panel(true)
                else
                    local ok, err = inspector.start()
                    if ok then
                        ctx.close_panel()
                    else
                        state.status_text = "无法开启 Inspector: " .. common.truncate_str(err or "", 40)
                        ctx.rebuild_panel(true)
                    end
                end
            end,
        },
        {
            title = "120Hz 性能与纹理显存监控浮窗",
            sub   = perf_active
                and string.format("运行中 · 当前纹理 %s MB (%d 张)，实时监测单 Mod >2.0ms 帧预算告警", tex_mb, tex_cnt)
                or string.format("常驻 120Hz (8.33ms) 帧预算与纹理显存浮窗（当前 %s MB / %d 张）", tex_mb, tex_cnt),
            col   = perf_active and common.COL_BADGE_ENABLED or common.COL_BADGE_CORE,
            btn   = perf_active and "关闭监控" or "开启监控",
            style = perf_active and "danger" or "primary",
            run   = function()
                if perf_monitor.is_active() then
                    perf_monitor.destroy()
                    state.status_text = "已关闭 120Hz 性能与纹理监控浮窗"
                    ctx.rebuild_panel(true)
                else
                    local ok, err = perf_monitor.start()
                    if ok then
                        ctx.close_panel()
                    else
                        state.status_text = "无法开启性能监控: " .. common.truncate_str(err or "", 40)
                        ctx.rebuild_panel(true)
                    end
                end
            end,
        },
        {
            title = "主动释放未引用纹理缓存",
            sub   = string.format("立即回收未引用 Mod 贴图并触发 Cocos 纹理 GC（当前估算 %s MB / %d 张）", tex_mb, tex_cnt),
            col   = common.COL_BADGE_CORE,
            btn   = "清理纹理",
            style = "secondary",
            run   = function()
                local evicted = (ark.ui and ark.ui.purge_unused_textures) and (ark.ui.purge_unused_textures() or 0) or 0
                if ark.scenes and ark.scenes.purge_caches then pcall(ark.scenes.purge_caches) end
                state.status_text = string.format("已清理 %d 项未引用纹理并触发纹理缓存回收", evicted)
                ctx.rebuild_panel(true)
            end,
        },
        {
            title = "允许未内置签名原生扩展（高风险）",
            sub   = dcl_avail
                and (dcl_allowed
                    and string.format("已开启 · Android 0400 只读私有 DCL（已缓存 %d 份 Ed25519 签名库，需重启生效）", dcl_staged)
                    or "已关闭（默认安全）· 开启后允许加载可信 Ed25519 签名 .amod 中的 lib*.so（锁定 0400 只读）")
                or (ios_dbg
                    and string.format("当前平台运行态：%s（已探测 iOS CS_DEBUGGED 自适应模式）", ios_mode)
                    or string.format("当前平台运行态：%s（仅 Android 应用私有目录支持 0400 DCL）", ios_mode)),
            col   = dcl_allowed and common.COL_BADGE_WARN or common.COL_BADGE_CORE,
            btn   = dcl_allowed and "关闭授权" or "开启授权",
            style = dcl_allowed and "danger" or "secondary",
            run   = function()
                if not (ark.manager and ark.manager.set_allow_unbundled_native_extensions) then
                    state.status_text = "当前宿主不支持私有 DCL 授权开关"
                    ctx.rebuild_panel(true)
                    return
                end
                local apply_toggle = function(next_val)
                    local ok, err = ark.manager.set_allow_unbundled_native_extensions(next_val)
                    if ok then
                        state.status_text = next_val
                            and "已开启未内置签名原生扩展授权（0400 只读 DCL），重启游戏后生效"
                            or "已关闭未内置签名原生扩展授权，重启游戏后生效"
                    else
                        state.status_text = "保存授权失败: " .. common.truncate_str(err or "未知错误", 40)
                    end
                    ctx.rebuild_panel(true)
                end
                if not dcl_allowed and ark.platform and ark.platform.show_confirm then
                    ark.platform.show_confirm(
                        common.t("高风险授权确认"),
                        common.t("开启后将允许从应用私有目录（0400 只读）加载通过 Ed25519 签名与 SHA-256 校验的未内置原生 .so 扩展。原生代码不受 Lua/Wasm 沙盒隔离，仅在完全信任发布者时开启。是否继续？"),
                        common.t("确认开启"), common.t("取消"),
                        function(accepted)
                            if accepted then
                                apply_toggle(true)
                            else
                                state.status_text = "已取消开启未内置签名原生扩展授权"
                                if is_open() then ctx.rebuild_panel(true) end
                            end
                        end)
                else
                    apply_toggle(not dcl_allowed)
                end
            end,
        },
        {
            title = "禁用最近安装的 Mod",
            sub   = "快速停用最近写入的外部 Mod（与启动逃生舱一致的急救操作）",
            col   = common.COL_BADGE_WARN,
            btn   = "一键禁用",
            style = "danger",
            run   = function()
                if not (ark.manager and ark.manager.disable_recent_mod) then
                    state.status_text = "当前宿主不支持快捷禁用"
                    ctx.rebuild_panel(true)
                    return
                end
                local ok, disabled_id, err = ark.manager.disable_recent_mod()
                if ok then
                    state.status_text = "已禁用最近安装的 Mod: " .. tostring(disabled_id)
                else
                    state.status_text = "操作未生效: " .. common.truncate_str(err or "无启用中的外部 Mod", 42)
                end
                common.update_entry_badge()
                ctx.rebuild_panel(true)
            end,
        },
        {
            title = "下次启动进入单次安全模式",
            sub   = "预约下次冷启动暂停全部用户 Mod；启动一次后自动清除标志",
            col   = common.COL_BADGE_WARN,
            btn   = "预约安全模式",
            style = "secondary",
            run   = function()
                if not (ark.manager and ark.manager.schedule_safe_mode) then
                    state.status_text = "当前宿主不支持预约安全模式"
                    ctx.rebuild_panel(true)
                    return
                end
                local ok = ark.manager.schedule_safe_mode("Scheduled from ark.mod_manager toolbox")
                state.status_text = ok and "已预约：下次启动将进入单次安全模式（重启游戏生效）"
                    or "无法写入安全模式预约标志"
                ctx.rebuild_panel(true)
            end,
        },
    }

    return tools
end

function M.render(ctx)
    local state         = common.state
    local base          = ctx.base
    local bw            = ctx.bw
    local bh            = ctx.bh
    local vp_h          = ctx.vp_h
    local vp_cy         = ctx.vp_cy
    local footer_y      = ctx.footer_y
    local footer_h      = ctx.footer_h
    local initial_scroll = ctx.initial_scroll

    local header_title = "ArkModLoader 工具箱  ·  备份 / 恢复 / 调试"
    local title_lbl = common.create_label(base, header_title, 0.78, 15)
    if title_lbl ~= 0 then
        ark.ui.set_anchor(title_lbl, 0.5, 0.5)
        ark.ui.set_pos(title_lbl, bw * 0.5, bh + 35.0)
        common.set_rgb(title_lbl, common.COL_WHITE)
        common.fit_label_text(title_lbl, header_title, 0.78, bw - 80.0, 36)
    end

    local summary_text = "整机备份覆盖全部用户 Mod、启用状态、配置与数据目录"
    local summary_lbl = common.create_label(base, summary_text, 0.58, 12)
    if summary_lbl ~= 0 then
        ark.ui.set_anchor(summary_lbl, 0.5, 0.5)
        ark.ui.set_pos(summary_lbl, bw * 0.5, bh - 34.0)
        common.set_rgb(summary_lbl, common.COL_INK_PRIMARY)
        common.fit_label_text(summary_lbl, summary_text, 0.58, bw - 64.0, 50)
    end

    local tb_hint = (state.status_text ~= "" and state.status_text)
        or "提示：启动前 3 秒内三指长按 1.2s 或左上角连点 5 次可唤起底层逃生舱"
    local status_lbl = common.create_label(base, tb_hint, 0.52, 12)
    if status_lbl ~= 0 then
        ark.ui.set_anchor(status_lbl, 0.5, 0.5)
        ark.ui.set_pos(status_lbl, bw * 0.5, bh - 64.0)
        common.set_rgb(status_lbl, common.COL_INK_MUTED)
        common.fit_label_text(status_lbl, tb_hint, 0.52, bw - 64.0, 58)
        state.status_label = status_lbl
    end

    local tools = M.actions(ctx)

    if ark.webview and ark.webview.is_available and ark.webview.is_available() then
        table.insert(tools, 1, {
            title = "切换为 WebView 现代管理界面",
            sub   = "启用基于系统原生 WebView 的现代管理面板与设置页（随时可切回经典 CocosUI）",
            col   = common.COL_BADGE_ENABLED,
            btn   = "立即切换",
            style = "primary",
            run   = function()
                web_panel.set_ui_mode("webview")
                local host_root_cur = state.panel_host_root ~= 0 and state.panel_host_root or state.scene_root
                ctx.close_panel()
                web_panel.open(function()
                    ctx.open_panel(false, 0.0, host_root_cur, true)
                end)
            end,
        })
    end

    state.row_widgets = {}
    state.detail_scroll_items = {}
    local row_step    = 80.0
    local card_w      = 744.0
    local card_h      = 72.0
    local gem_x       = 44.0
    local left_x      = 60.0
    local text_max_px = math.max(240.0, (bw - 186.0) - left_x - 14.0)

    for _, t in ipairs(tools) do
        local row = {
            card = 0, card_x = bw * 0.5,
            gem = 0, gem_x = gem_x,
            title_lbl = 0, title_x = left_x,
            sub_lbl = 0, sub_x = left_x,
            buttons = {},
        }
        local card = ark.ui.create_sprite(base, common.ROW_CARD_TEX, 12)
        if card ~= 0 then
            ark.ui.set_anchor(card, 0.5, 0.5)
            ark.ui.size_sprite(card, card_w, card_h)
            row.card = card
        end
        local gem = ark.ui.create_sprite(base, common.STATUS_GEM_TEX, 14)
        if gem ~= 0 then
            ark.ui.set_anchor(gem, 0.5, 0.5)
            ark.ui.size_sprite(gem, 6.0, 44.0)
            common.set_rgb(gem, t.col)
            row.gem = gem
        end
        local t_lbl = common.create_label(base, t.title, 0.64, 16)
        if t_lbl ~= 0 then
            ark.ui.set_anchor(t_lbl, 0.0, 0.5)
            common.set_rgb(t_lbl, common.COL_INK_PRIMARY)
            common.fit_label_text(t_lbl, t.title, 0.64, text_max_px, 34)
            row.title_lbl = t_lbl
        end
        local s_lbl = common.create_label(base, t.sub, 0.50, 16)
        if s_lbl ~= 0 then
            ark.ui.set_anchor(s_lbl, 0.0, 0.5)
            common.set_rgb(s_lbl, common.COL_INK_MUTED)
            common.fit_label_text(s_lbl, t.sub, 0.50, text_max_px, 48)
            row.sub_lbl = s_lbl
        end
        local act_btn = common.create_panel_button({
            parent = base,
            x = bw - 108.0, y = vp_cy,
            w = 136.0, h = 40.0, z = 18,
            style = t.style,
            text = t.btn,
            font_scale = 0.54,
            on_click = t.run,
        })
        if act_btn then table.insert(row.buttons, act_btn) end
        table.insert(state.row_widgets, row)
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

    common.create_panel_button({
        parent = base, x = bw * 0.31, y = footer_y, w = 240.0, h = footer_h, z = 25,
        style = "footer_secondary", text = "< 返回 Mod 列表", font_scale = 0.60,
        on_click = function()
            local restore_s = state.saved_list_scroll or 0.0
            state.toolbox_open = false
            state.status_text = ""
            local host_root_cur = state.panel_host_root ~= 0 and state.panel_host_root or state.scene_root
            ctx.close_panel()
            ctx.open_panel(true, restore_s, host_root_cur)
        end,
    })
    common.create_panel_button({
        parent = base, x = bw * 0.69, y = footer_y, w = 240.0, h = footer_h, z = 25,
        style = "footer_secondary", text = "关闭", font_scale = 0.62,
        on_click = ctx.close_panel,
    })
end

return M
