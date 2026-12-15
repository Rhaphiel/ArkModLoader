-- =============================================================================
-- ArkModLoader Example Mod: WebView UI Showcase (`ark.webview_demo`)
--
-- Demonstrates:
--  1. Modal WebView popup (`ark.webview.open`) with strict offline assets
--  2. Bidirectional JS <-> Lua JSON-RPC (`on_invoke`, `on_message`, `post_message`)
--  3. Live settings popup (`ark.webview.open_settings`)
--  4. Transparent Hybrid Scene (`ark.webview.open_scene`, Cocos + WebView HUD)
--  5. Graceful fallback when OS WebView backend is unavailable
-- =============================================================================

local MOD_ID = "ark.webview_demo"
local modal_handle = 0
local scene_handle = 0
local click_counter = 0

local function read_theme_index()
    if ark.settings and ark.settings.get_mod_option then
        return ark.settings.get_mod_option(MOD_ID, "accent_theme") or 0
    end
    return 0
end

local function read_greeting()
    if ark.settings and ark.settings.get_mod_text then
        return ark.settings.get_mod_text(MOD_ID, "greeting_note") or "Hello from ArkWeb!"
    end
    return "Hello from ArkWeb!"
end

local function open_hybrid_scene()
    if not (ark.webview and ark.webview.is_available and ark.webview.is_available()) then
        return nil, "WebView backend unavailable"
    end
    if scene_handle ~= 0 and ark.webview.is_open(scene_handle) then
        ark.webview.close(scene_handle, "reopen")
        scene_handle = 0
    end

    local h, scene_root = ark.webview.open_scene({
        entry = "ui/scene.html",
        scene_id = MOD_ID .. ":hybrid_stage",
        title = "WebView Hybrid Scene",
        mode = "hybrid_scene",
        transparent = true,
        push = true,
        close_on_back = true,
        close_on_gameplay = true,
        initial_data = {
            theme = read_theme_index(),
            greeting = read_greeting(),
            counter = click_counter,
        },
        on_invoke = function(method, payload)
            if method == "bump" then
                click_counter = click_counter + 1
                return { counter = click_counter }
            end
            return nil, "unknown scene RPC: " .. tostring(method)
        end,
        on_close = function(reason)
            scene_handle = 0
            ark.log("info", "[ark.webview_demo] Hybrid scene closed: " .. tostring(reason))
        end,
    })

    if not h then
        return nil, tostring(scene_root or "open_scene failed")
    end
    scene_handle = h

    -- Because this is a Hybrid Scene, Cocos nodes can be attached to `scene_root`
    -- underneath the transparent WebView overlay!
    if scene_root and scene_root ~= 0 and ark.ui and ark.ui.create_label then
        local bg_lbl = ark.ui.create_label(scene_root, "Cocos2d-x Native Backdrop Layer", 0.72, 1)
        if bg_lbl ~= 0 then
            ark.ui.set_pos(bg_lbl, 640.0, 96.0)
            ark.ui.set_opacity(bg_lbl, 160)
        end
    end
    return h
end

local function open_demo_modal()
    if not (ark.webview and ark.webview.is_available and ark.webview.is_available()) then
        ark.log("warn", "[ark.webview_demo] WebView backend unavailable on this platform")
        return false
    end
    if modal_handle ~= 0 and ark.webview.is_open(modal_handle) then
        ark.webview.close(modal_handle, "toggle")
        modal_handle = 0
        return true
    end

    local h, err = ark.webview.open({
        entry = "ui/index.html",
        title = "WebView UI 演示",
        mode = "modal",
        width_ratio = 0.86,
        height_ratio = 0.82,
        backdrop_dismiss = true,
        close_on_back = false,
        close_on_gameplay = true,
        initial_data = {
            version = ark.get_version and ark.get_version() or "dev",
            theme = read_theme_index(),
            greeting = read_greeting(),
            counter = click_counter,
            status = ark.webview.status and ark.webview.status() or {},
        },
        on_ready = function(handle)
            ark.webview.post_message(handle, "host:ready_ack", {
                message = "Lua bridge connected",
                counter = click_counter,
            })
        end,
        on_message = function(event_name, payload, handle)
            if event_name == "ping" then
                click_counter = click_counter + 1
                ark.webview.post_message(handle, "pong", {
                    echo = payload,
                    counter = click_counter,
                })
            end
        end,
        on_invoke = function(method, payload)
            if method == "get_state" then
                return {
                    version = ark.get_version and ark.get_version() or "dev",
                    theme = read_theme_index(),
                    greeting = read_greeting(),
                    counter = click_counter,
                }
            elseif method == "save_greeting" then
                local text = type(payload) == "table" and tostring(payload.text or "") or ""
                if ark.settings and ark.settings.set_mod_text then
                    ark.settings.set_mod_text(MOD_ID, "greeting_note", text)
                    if ark.settings.save then ark.settings.save() end
                end
                return { ok = true, greeting = read_greeting() }
            elseif method == "open_settings" then
                local sh, serr = ark.webview.open_settings(MOD_ID, "WebView 演示配置", {
                    on_close = function()
                        if modal_handle ~= 0 and ark.webview.is_open(modal_handle) then
                            ark.webview.post_message(modal_handle, "settings:updated", {
                                theme = read_theme_index(),
                                greeting = read_greeting(),
                            })
                        end
                    end,
                })
                if not sh then return nil, tostring(serr or "failed") end
                return { ok = true, handle = sh }
            elseif method == "open_hybrid_scene" then
                if modal_handle ~= 0 then
                    ark.webview.close(modal_handle, "switch_scene")
                    modal_handle = 0
                end
                local sh, serr = open_hybrid_scene()
                if not sh then return nil, tostring(serr) end
                return { ok = true, handle = sh }
            end
            return nil, "unknown method: " .. tostring(method)
        end,
        on_close = function(reason)
            modal_handle = 0
            ark.log("info", "[ark.webview_demo] Modal closed: " .. tostring(reason))
        end,
    })

    if not h then
        ark.log("warn", "[ark.webview_demo] Failed to open modal: " .. tostring(err))
        return false
    end
    modal_handle = h
    return true
end

-- Register a declarative Settings action so users can launch the demo right from Mod Config
if ark.settings and ark.settings.register_mod_item then
    ark.settings.register_mod_item({
        id = "launch_demo_modal",
        category = "general",
        type = "action",
        title = "启动 WebView 演示弹窗",
        description = "展示离线前端界面、JSON-RPC 与透明混合场景",
        options = { "打开演示" },
        order = 30,
        on_change = function()
            open_demo_modal()
        end,
    })
end

ark.log("info", "[ark.webview_demo] Loaded (WebView available=" ..
    tostring(ark.webview and ark.webview.is_available and ark.webview.is_available() or false) .. ")")
