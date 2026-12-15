-- =============================================================================
-- main.lua — 星曜曲库 (ark.chart_studio) Lightweight Orchestrator
--
-- Architecture:
--   core/      -> utils, theme (Frosted Starlight Prism + Arcaea dual-font), state
--   catalog/   -> store (LiveCatalog CRUD + pack hiding + restore), query (index + AFF telemetry)
--   importer/  -> songlist_repair, scanner (nested/multi-pack), pipeline (chunked import + dropzone)
--   bridge/    -> main_menu (zero-conflict), extensions, mod_dock, conflicts, audio_preview
--   ui/        -> shell (WebView host controller), web_shell (JSON-RPC bridge)
-- =============================================================================

local utils = require("core.utils")
local state = require("core.state")
local store = require("catalog.store")
local query = require("catalog.query")
local pipeline = require("importer.pipeline")
local extensions = require("bridge.extensions")
local conflicts = require("bridge.conflicts")
local mod_dock = require("bridge.mod_dock")
local main_menu = require("bridge.main_menu")
local audio_preview = require("bridge.audio_preview")
local shell = require("ui.shell")
local web_shell = require("ui.web_shell")

local scene_type_registered = false
local key_event_handle = 0
local settings_poll_accum = 0
local last_watch_dropzone = nil
local last_score_policy = nil
local reopen_retry_count = 0

local function normalize_scene_name(nm)
    local s = tostring(nm or "")
    if s == "MainMenu" then return "MainMenuScene" end
    if s == "SongSelect" then return "SongSelectScene" end
    if s == "PackSelect" then return "PackSelectScene" end
    if s == "Results" then return "ResultsScene" end
    return s
end

local function open_standalone_studio_scene()
    if state.runtime.studio_open and web_shell.is_open() then return true end
    state.runtime.studio_open = false
    local origin = normalize_scene_name(state.runtime.current_scene)
    local root = state.runtime.current_scene_root

    -- Refresh live scene info if root wasn't cached or was invalidated across transitions
    if (not root or root == 0 or not (ark and ark.ui and ark.ui.is_valid and ark.ui.is_valid(root)))
        and ark and ark.scenes and ark.scenes.current then
        local ok_c, cur = pcall(ark.scenes.current)
        if ok_c and type(cur) == "table" then
            if type(cur.name) == "string" and cur.name ~= "" then
                origin = normalize_scene_name(cur.name)
                state.runtime.current_scene = origin
            end
            if tonumber(cur.root) and tonumber(cur.root) ~= 0 then
                root = tonumber(cur.root)
                state.runtime.current_scene_root = root
            end
        end
    end

    if origin ~= state.SCENE_TYPE then
        state.runtime.studio_origin_scene = origin
    end

    if not web_shell.should_use_webview() then
        state.notify("当前运行时不支持 WebView，无法打开星曜曲库", 3.0)
        return false
    end

    -- WebView runs in the OS native overlay layer above Cocos2d-x: mount directly over the live
    -- scene even if Cocos scene_root hasn't settled yet (never fail with "场景尚未就绪"!).
    extensions.probe_all()
    local host_mode = (origin == "MainMenuScene") and "main_menu_overlay"
        or ((origin == "SongSelectScene") and "song_select_overlay" or "scene_overlay")
    local ok_mount = shell.mount(root or 0, host_mode)
    if ok_mount then
        main_menu.sync()
        return true
    end

    state.notify("打开星曜曲库失败，请稍后重试", 3.0)
    return false
end

local function register_custom_scene_type()
    if scene_type_registered then return end
    if not ark or not ark.scenes or not ark.scenes.register_type then return end
    local ok = pcall(ark.scenes.register_type, state.SCENE_LOCAL_NAME, {
        description = "星曜曲库独立选曲与自制谱管理场景",
        on_enter = function(scene_proxy)
            local root = (type(scene_proxy) == "table" and scene_proxy.root)
                or (type(scene_proxy) == "number" and scene_proxy) or 0
            if root == 0 then return end
            state.runtime.current_scene = state.SCENE_TYPE
            state.runtime.current_scene_root = root
            state.runtime.pending_open_studio_at = 0
            state.runtime.return_to_studio_scene = false
            extensions.probe_all()
            shell.mount(root, "custom_scene")
        end,
        on_exit = function()
            shell.unmount(false)
        end,
    })
    if ok then scene_type_registered = true end
end

local function register_settings_actions()
    local s = ark and ark.settings
    if not s or not s.add_action then return end
    local function run_from_cfg(fn)
        return function()
            if s.close_config then pcall(s.close_config, false) end
            fn()
        end
    end
    pcall(s.add_category, "quick", "快捷操作", 5)
    pcall(s.add_action, "open_studio", "quick", "打开星曜曲库",
        "随时以独立场景方式进入星曜曲库",
        run_from_cfg(open_standalone_studio_scene), "进入")
    pcall(s.add_action, "import_zip", "quick", "导入压缩包",
        "选择 ZIP 或 ARCPKG 导入单曲与曲包",
        run_from_cfg(function() pipeline.pick_and_import_zip() end), "选择")
    pcall(s.add_action, "import_dropzone", "quick", "扫描暂存目录",
        "一键导入 dropzone 中的所有自制谱",
        run_from_cfg(function() pipeline.import_dropzone() end), "扫描")
    pcall(s.add_action, "restore_hidden", "quick", "恢复已隐藏官方包",
        "取消隐藏所有已隐藏的官方曲包",
        run_from_cfg(function()
            local count = 0
            for pid, v in pairs(state.data.hidden_official_packs) do
                if v then
                    store.set_pack_hidden(pid, false)
                    count = count + 1
                end
            end
            state.notify("已恢复 " .. count .. " 个官方曲包显示", 2.5)
        end), "恢复")
end

local function sync_dynamic_settings()
    local prev_mode = state.settings.entry_mode
    local prev_compact = state.settings.compact_density
    local prev_dock = state.settings.enable_mod_dock
    local prev_show_hidden = state.settings.show_hidden_in_studio

    state.refresh_settings()

    if last_score_policy ~= state.settings.score_policy then
        last_score_policy = state.settings.score_policy
        store.apply_score_policy()
    end

    if last_watch_dropzone ~= state.settings.watch_dropzone then
        last_watch_dropzone = state.settings.watch_dropzone
        if state.settings.watch_dropzone then
            pipeline.setup_dropzone_watch()
        else
            pipeline.teardown_dropzone_watch()
        end
    end

    if state.runtime.studio_open and web_shell.is_open() then
        if prev_compact ~= state.settings.compact_density
            or prev_dock ~= state.settings.enable_mod_dock
            or prev_show_hidden ~= state.settings.show_hidden_in_studio then
            -- Never destroy & recreate WebView while settings modal is open (causes flicker + phantom BGM)!
            query.invalidate()
            web_shell.push_refresh("settings_changed")
        end
    end

    if prev_mode ~= state.settings.entry_mode then
        if state.settings.entry_mode == state.ENTRY_MODE.DISABLED then
            state.runtime.pending_open_studio_at = 0
            if state.runtime.studio_open then
                if state.runtime.studio_host_mode == "custom_scene" then
                    shell.close_custom_scene(true)
                else
                    shell.unmount(true)
                end
            end
        end
        main_menu.sync()
    end

    -- Self-heal stale studio_open / scene state so MainMenu Play takeover never silently drops
    if state.runtime.studio_open and not web_shell.is_open() then
        state.runtime.studio_open = false
        state.runtime.studio_host_mode = nil
        state.runtime.launching_gameplay = false
        state.runtime.launching_since_ms = 0
        main_menu.sync()
    end
    if ark and ark.scenes and ark.scenes.current then
        local ok_c, cur = pcall(ark.scenes.current)
        if ok_c and type(cur) == "table" then
            local nm = normalize_scene_name(cur.name)
            local rt = tonumber(cur.root) or 0
            if nm == "MainMenuScene" and rt ~= 0 then
                local returned_to_menu = (state.runtime.current_scene ~= "MainMenuScene")
                state.runtime.current_scene = "MainMenuScene"
                state.runtime.current_scene_root = rt
                if returned_to_menu then
                    state.runtime.native_passthrough = false
                    state.runtime.switching_to_native = false
                    state.runtime.switching_to_native_since = 0
                end
                if not main_menu.is_attached_to(rt) then
                    main_menu.apply(rt)
                else
                    main_menu.sync()
                end
            end
        end
    end
end

local function sync_active_scene_if_needed()
    if not ark or not ark.scenes or not ark.scenes.current then return end
    local ok_c, cur = pcall(ark.scenes.current)
    if not ok_c or type(cur) ~= "table" then return end
    local nm = normalize_scene_name(cur.name)
    local rt = tonumber(cur.root) or 0
    if nm ~= "" then
        state.runtime.current_scene = nm
    end
    if rt ~= 0 then
        state.runtime.current_scene_root = rt
    end
    if nm == "MainMenuScene" and rt ~= 0 then
        main_menu.apply(rt)
    end
end

local function bootstrap_once()
    if state.runtime.bootstrapped then return end
    state.runtime.bootstrapped = true

    state.load()
    state.refresh_settings()
    last_score_policy = state.settings.score_policy
    last_watch_dropzone = state.settings.watch_dropzone

    register_custom_scene_type()
    register_settings_actions()
    mod_dock.setup_rpc()
    main_menu.set_on_open_studio(open_standalone_studio_scene)
    shell.set_conflict_scanner(conflicts.scan)
    shell.set_reopen_callback(open_standalone_studio_scene)

    if ark and ark.ui and ark.ui.on_key_event and key_event_handle == 0 then
        local ok_k, h = pcall(ark.ui.on_key_event, function(ev)
            if type(ev) ~= "table" then return false end
            local is_down = (ev.action == "down" or ev.action == 0 or ev.pressed == true)
            local is_back = (ev.key_code == 4 or ev.key_name == "BACK" or ev.key_name == "ESCAPE" or ev.key_code == 27)
            if is_down and is_back and state.runtime.studio_open then
                return shell.on_back_key()
            end
            return false
        end)
        if ok_k and h then key_event_handle = h end
    end

    extensions.probe_all()
    conflicts.scan()

    store.enqueue_startup_restore(function(n_packs, n_songs)
        query.invalidate()
        if n_packs > 0 or n_songs > 0 then
            if ark and ark.log then
                ark.log(string.format("[ChartStudio] Restored %d packs & %d custom songs", n_packs, n_songs))
            end
        end
    end)

    if state.settings.watch_dropzone then
        pipeline.setup_dropzone_watch()
    end

    -- When hot-reloaded or re-enabled while already on MainMenuScene, on_scene_enter has
    -- already fired before this script loaded: bind the active scene immediately!
    sync_active_scene_if_needed()
end

-- =============================================================================
-- Lifecycle Event Subscriptions (ark.events.*)
-- =============================================================================

local events = ark and ark.events

if events and events.on_gl_ready then
    events.on_gl_ready(function()
        state.runtime.gl_ready = true
        bootstrap_once()
    end)
end

if events and events.on_scene_init then
    events.on_scene_init(function(scene_name, root)
        bootstrap_once()
        if scene_name == "MainMenuScene" and root and root ~= 0 then
            state.runtime.current_scene = "MainMenuScene"
            state.runtime.current_scene_root = root
            state.runtime.native_passthrough = false
            main_menu.apply(root)
        elseif scene_name == "GameScene" then
            if state.runtime.launching_gameplay and web_shell.is_open() then
                local elapsed = utils.now_ms() - (tonumber(state.runtime.launching_since_ms) or 0)
                if elapsed >= 420 then
                    web_shell.close("gameplay_entered")
                end
            end
        end
    end)
end

if events and events.on_scene_enter then
    events.on_scene_enter(function(scene_name, root)
        bootstrap_once()
        state.runtime.current_scene = tostring(scene_name or "")
        state.runtime.current_scene_root = root or 0

        if scene_name == "MainMenuScene" then
            state.runtime.launching_gameplay = false
            state.runtime.launching_since_ms = 0
            state.runtime.switching_to_native = false
            state.runtime.switching_to_native_since = 0
            state.runtime.returning_to_main_menu = false
            state.runtime.pending_second_back_at = 0
            state.runtime.native_passthrough = false
            state.runtime.pending_open_studio_at = 0
            state.runtime.pending_launch = nil
            reopen_retry_count = 0
            if not web_shell.is_open() then
                state.runtime.studio_open = false
                state.runtime.studio_host_mode = nil
            end
            shell.clear_passthrough_pill()
            extensions.probe_all()
            local menu_root = root
            if (not menu_root or menu_root == 0) and ark and ark.scenes and ark.scenes.current then
                local ok_c, cur = pcall(ark.scenes.current)
                if ok_c and type(cur) == "table" and tonumber(cur.root) and tonumber(cur.root) ~= 0 then
                    menu_root = tonumber(cur.root)
                    state.runtime.current_scene_root = menu_root
                end
            end
            if menu_root and menu_root ~= 0 then
                main_menu.apply(menu_root)
            else
                main_menu.sync()
            end
            -- Return directly to Chart Studio after finishing gameplay OR exiting calibration sandbox!
            if state.runtime.return_to_studio_scene
                and state.settings.entry_mode ~= state.ENTRY_MODE.DISABLED then
                state.runtime.return_to_studio_scene = false
                if not state.runtime.open_initial_view then
                    state.runtime.open_initial_view = "songs"
                end
                if state.runtime.open_initial_view == "songs" then
                    state.runtime.auto_preview_on_open = true
                end
                query.invalidate()
                state.runtime.pending_open_studio_at = utils.now_ms() + 240
                reopen_retry_count = 5
            end
        elseif scene_name == "SongSelectScene" then
            state.runtime.launching_gameplay = false
            state.runtime.launching_since_ms = 0
            reopen_retry_count = 0
            main_menu.teardown()

            if state.runtime.switching_to_native then
                state.runtime.switching_to_native = false
                state.runtime.switching_to_native_since = 0
                state.runtime.native_passthrough = true
                if state.runtime.studio_open then
                    shell.unmount(false)
                end
                shell.mount_passthrough_pill(root)
                return
            end

            -- 1. Deferred song launch popped from standalone Studio scene
            local pl = state.runtime.pending_launch
            if type(pl) == "table" and pl.song_id then
                state.runtime.pending_launch = nil
                state.runtime.pending_open_studio_at = 0
                local target_song = pl.song_id
                local target_diff = pl.diff
                -- Let SongSelectScene finish 2 frames of onEnter before invoking native songSelected
                state.runtime.frame_queue:push(function()
                    state.runtime.frame_queue:push(function()
                        if ark and ark.song_select and ark.song_select.select_song then
                            pcall(ark.song_select.select_song, target_song, target_diff, false)
                        end
                        if ark and ark.play and ark.play.launch then
                            local ok, res, err = pcall(ark.play.launch, target_song, target_diff)
                            if not ok or res == false then
                                state.notify("启动游玩失败: " .. tostring(err or res), 3.0)
                            end
                        end
                    end, "deferred_play_launch_exec")
                end, "deferred_play_launch_settle")
                return
            end

            -- 2. Auto-open Studio overlay when returning to SongSelectScene with Play hijack enabled
            if state.runtime.return_to_studio_scene and state.settings.entry_mode ~= state.ENTRY_MODE.DISABLED then
                state.runtime.return_to_studio_scene = false
                state.runtime.native_passthrough = false
                if not state.runtime.open_initial_view then
                    state.runtime.open_initial_view = "songs"
                end
                if state.runtime.open_initial_view == "songs" then
                    state.runtime.auto_preview_on_open = true
                end
                query.invalidate()
                state.runtime.pending_open_studio_at = utils.now_ms() + 240
                reopen_retry_count = 5
            elseif state.runtime.returning_to_main_menu then
                shell.clear_passthrough_pill()
            elseif state.settings.entry_mode == state.ENTRY_MODE.HIJACK_PLAY then
                if state.runtime.native_passthrough then
                    -- User chose native SongSelect: show minimal non-blocking re-entry pill only!
                    shell.mount_passthrough_pill(root)
                else
                    -- Defer briefly so SongSelectScene finishes enter transition before crystal curtain
                    state.runtime.pending_open_studio_at = utils.now_ms() + 180
                    reopen_retry_count = 4
                end
            else
                shell.clear_passthrough_pill()
            end
        elseif scene_name == "GameScene" then
            -- If a calibration sandbox (e.g. demo.judgement_bar) or another mod launched GameScene
            -- directly from inside Chart Studio, remember to return cleanly to Chart Studio on exit!
            if state.runtime.studio_open or web_shell.is_open() then
                state.runtime.return_to_studio_scene = true
                if not state.runtime.open_initial_view then
                    state.runtime.open_initial_view = "packs"
                end
            end
            -- Immediately stop any preview BGM and release takeover so gameplay OR calibration
            -- sandbox NEVER mixes preview music with gameplay audio!
            audio_preview.stop()
            audio_preview.release_control()
            -- Keep launching_gameplay active while WebView holds cover over MainMenuScene during
            -- vanilla's ~0.5s shutter close; web_shell.on_frame() clears it when dismissing at 480ms.
            if not web_shell.is_open() then
                state.runtime.launching_gameplay = false
                state.runtime.launching_since_ms = 0
            end
            state.runtime.switching_to_native = false
            state.runtime.switching_to_native_since = 0
            state.runtime.pending_open_studio_at = 0
            reopen_retry_count = 0
        elseif scene_name == "ResultsScene"
            or (type(scene_name) == "string" and scene_name:find("ResultScene", 1, true) ~= nil) then
            audio_preview.stop()
            audio_preview.release_control()
            state.runtime.launching_gameplay = false
            state.runtime.launching_since_ms = 0
            state.runtime.pending_open_studio_at = 0
            reopen_retry_count = 0
            query.invalidate()
            query.refresh_history()
        end
    end)
end

if events and events.on_scene_exit then
    events.on_scene_exit(function(scene_name)
        if scene_name == "MainMenuScene" then
            -- Guard against an older MainMenuScene::onExit firing during a TransitionScene AFTER
            -- the replacement MainMenuScene already initialized and attached our interceptor!
            local still_live_menu = (state.runtime.current_scene == "MainMenuScene")
                and main_menu.is_attached_to(state.runtime.current_scene_root)
            if not still_live_menu then
                main_menu.teardown()
            end
            if state.runtime.launching_gameplay and web_shell.is_open() then
                local elapsed = utils.now_ms() - (tonumber(state.runtime.launching_since_ms) or 0)
                if elapsed >= 450 then
                    web_shell.close("gameplay_entered")
                end
                return
            end
            if state.runtime.switching_to_native then
                -- Vanilla shutter is now fully closed over MainMenuScene: unmount our WebView cleanly
                -- right before SongSelectScene enters so there is ZERO MainMenu flash and ZERO double curtain!
                state.runtime.switching_to_native = false
                state.runtime.switching_to_native_since = 0
                shell.unmount(false)
            elseif state.runtime.studio_host_mode == "main_menu_overlay" then
                shell.unmount(false)
            end
        elseif scene_name == "SongSelectScene" then
            state.runtime.pending_open_studio_at = 0
            state.runtime.pending_second_back_at = 0
            state.runtime.returning_to_main_menu = false
            shell.clear_passthrough_pill()
            if state.runtime.studio_host_mode == "song_select_takeover"
                or state.runtime.studio_host_mode == "song_select_overlay" then
                shell.unmount(true)
            end
        end
    end)
end

if events and events.on_frame then
    events.on_frame(function(dt)
        -- Advance monotonic ms clock every frame (sandbox strips os.clock!)
        utils.tick_clock(dt)
        if state.runtime.current_scene == "" then
            sync_active_scene_if_needed()
        end
        state.runtime.frame_queue:step(2)
        state.flush_if_dirty()

        -- Second TopBar leftButton tap when returning from SongSelectScene Song List -> Pack List -> MainMenuScene
        if (tonumber(state.runtime.pending_second_back_at) or 0) > 0
            and utils.now_ms() >= tonumber(state.runtime.pending_second_back_at) then
            state.runtime.pending_second_back_at = 0
            if state.runtime.returning_to_main_menu and state.runtime.current_scene == "SongSelectScene" then
                web_shell.tap_native_back(state.runtime.current_scene_root)
            end
        end

        -- Deferred Studio open after MainMenu / SongSelect transition settles (with automatic retry)
        if state.runtime.pending_open_studio_at > 0 and utils.now_ms() >= state.runtime.pending_open_studio_at then
            state.runtime.pending_open_studio_at = 0
            if (state.runtime.current_scene == "SongSelectScene" or state.runtime.current_scene == "MainMenuScene")
                and not state.runtime.studio_open
                and not state.runtime.native_passthrough
                and not state.runtime.returning_to_main_menu
                and state.settings.entry_mode ~= state.ENTRY_MODE.DISABLED then
                local ok_open = open_standalone_studio_scene()
                if not ok_open and reopen_retry_count > 0 then
                    reopen_retry_count = reopen_retry_count - 1
                    state.runtime.pending_open_studio_at = utils.now_ms() + 260
                else
                    reopen_retry_count = 0
                end
            end
        end

        settings_poll_accum = settings_poll_accum + (tonumber(dt) or 0.016)
        if settings_poll_accum >= 0.5 then
            settings_poll_accum = 0
            sync_dynamic_settings()
        end

        shell.on_frame(dt)
        main_menu.on_frame()
    end)
end

if ark and ark.ui and ark.ui.get_visible_size then
    local ok, w = pcall(ark.ui.get_visible_size)
    if ok and w and w > 0 then
        bootstrap_once()
    end
end
