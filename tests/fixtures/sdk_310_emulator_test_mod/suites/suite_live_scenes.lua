-- Suite 4: Live GL / MainMenuScene / SongSelectScene / GameScene Checks on Android Emulator & iOS Simulator
local suite_catalog_and_data = require("suites.suite_catalog_and_data")
local M = {}

function M.register(env)
    local active_game_root = nil
    local game_elapsed = 0.0
    local pending_launch = -1.0
    local auto_launched = false

    ark.events.on_gl_ready(function()
        env.run_phase("gl_ready", {
            {
                name = "visible_rect_and_safe_area",
                fn = function()
                    local ox, oy, vw, vh = ark.ui.get_visible_rect()
                    assert(vw > 100 and vh > 100, string.format("invalid visible_rect %.1fx%.1f", vw, vh))
                    local sa = ark.platform and ark.platform.get_safe_area_insets and ark.platform.get_safe_area_insets() or {}
                    return string.format("rect=(%.0f,%.0f %.0fx%.0f) safe=(%.1f,%.1f,%.1f,%.1f)",
                        ox, oy, vw, vh, sa.top or 0, sa.bottom or 0, sa.left or 0, sa.right or 0)
                end,
            },
            {
                name = "catalog_and_parser_runtime_status",
                fn = function()
                    local packs = ark.catalog.list_packs()
                    local songs = ark.catalog.list_songs()
                    local live = ark.catalog.live_status()
                    local pdesc = ark.parser.describe("song")
                    assert(type(packs) == "table" and type(songs) == "table")
                    return string.format("packs=%d songs=%d live_hooks=%s parser_layers=%d",
                        #packs, #songs, tostring(live and live.hooks_installed),
                        pdesc and type(pdesc.layers) == "table" and #pdesc.layers or 0)
                end,
            },
        })
    end)

    ark.events.on_scene_enter(function(name, root)
        if name == "MainMenuScene" then
            env.run_phase("main_menu", {
                {
                    name = "ui_tree_and_overlay_roundtrip",
                    fn = function()
                        assert(ark.ui.is_valid(root), "MainMenuScene root invalid")
                        local children = ark.ui.tree.children(root)
                        assert(type(children) == "table" and #children > 0, "MainMenuScene has 0 children")
                        local box = ark.ui.tree.create_container(root, 950)
                        assert(box ~= 0 and ark.ui.is_valid(box))
                        local lbl = ark.ui.create_label(box, "3.1.0 EMU TEST OK", 0.5, 1)
                        assert(lbl ~= 0 and ark.ui.is_valid(lbl))
                        assert(ark.ui.remove(box))
                        assert(not ark.ui.is_valid(box), "removed handle still valid")
                        return string.format("children=%d overlay_roundtrip=ok", #children)
                    end,
                },
            })
        elseif name == "SongSelectScene" then
            local ss_cases = {
                {
                    name = "song_select_live_and_parser_consumer_hook",
                    fn = function()
                        assert(ark.ui.is_valid(root), "SongSelectScene root invalid")
                        local songs = ark.song_select.get_visible_songs()
                        local packs = ark.song_select.get_visible_packs()
                        assert(type(songs) == "table" and type(packs) == "table")
                        -- Verify parser on_field_apply consumer hook can register & unregister cleanly in live SongSelect
                        local h = assert(ark.parser.on_field_apply("song", "emu_tag", "song_select_display", function() return nil end))
                        assert(ark.parser.unregister(h) == true)
                        return string.format("songs=%d packs=%d active=%s",
                            #songs, #packs, tostring(ark.song_select.is_active()))
                    end,
                },
            }
            for _, c in ipairs(suite_catalog_and_data.build_live_cases(env)) do
                ss_cases[#ss_cases + 1] = c
            end
            env.run_phase("song_select", ss_cases)
            if not auto_launched and (env.auto_launch_gameplay or (ark.storage and ark.storage.get_bool("auto_launch_gameplay", false))) then
                pending_launch = 2.0
            end
        elseif name == "GameScene" then
            active_game_root = root
            game_elapsed = 0.0
            pending_launch = -1.0
        end
    end)

    ark.events.on_scene_exit(function(name, root)
        if name == "GameScene" and active_game_root == root then
            active_game_root = nil
            game_elapsed = 0.0
        end
    end)

    ark.events.on_frame(function(dt)
        local step = (type(dt) == "number" and dt > 0 and dt < 0.25) and dt or 0.016
        if pending_launch > 0.0 then
            pending_launch = pending_launch - step
            if pending_launch <= 0.0 and not auto_launched then
                auto_launched = true
                local ok, err = ark.play.launch("sayonarahatsukoi", 0)
                ark.log(string.format("ARK_EMU_TEST|INFO|song_select|auto_launch|ok=%s err=%s",
                    tostring(ok), tostring(err or "")))
            end
        end
        if not active_game_root or env.report.phases["gameplay"] then return end
        game_elapsed = game_elapsed + step
        local sc = ark.game.get_scene and ark.game.get_scene(active_game_root) or nil
        local time_ms = ark.game.get_time_ms and ark.game.get_time_ms() or -1
        local layers_ready = sc and sc.hud ~= 0 and ark.ui.is_valid(sc.hud) and
            sc.track ~= 0 and ark.ui.is_valid(sc.track) and time_ms >= 1500
        if not ((layers_ready and game_elapsed >= 1.0) or game_elapsed >= 12.0) then return end
        env.run_phase("gameplay", {
            {
                name = "d1_d3_audio_rate_clock_sample_and_not_saved",
                fn = function()
                    assert(ark.game.is_active(), "game not active")
                    local ns = assert(ark.game.get_not_saved_state())
                    assert(type(ns.online_submit_blocked) == "boolean" and type(ns.not_saved) == "boolean",
                        "invalid get_not_saved_state shape")
                    local net_st = ark.net and ark.net.status and ark.net.status() or nil
                    local is_community = net_st and net_st.mode == "community"
                    if not is_community then
                        assert(ns.online_submit_blocked == true, "offline submit protection not active on official mode")
                    end
                    local rate_st = assert(ark.audio.get_rate_status())
                    assert(type(rate_st.applied_rate) == "number" and type(rate_st.requested_rate) == "number",
                        "invalid get_rate_status fields")
                    local sample = ark.game.get_clock_sample and ark.game.get_clock_sample() or nil
                    assert(sample == nil or type(sample) == "table")
                    return string.format("t=%dms rate=%.2f/%.2f not_saved=%s submit_blocked=%s community=%s clock_sample=%s",
                        math.floor(time_ms), rate_st.requested_rate, rate_st.applied_rate, tostring(ns.not_saved),
                        tostring(ns.online_submit_blocked), tostring(is_community), tostring(sample ~= nil))
                end,
            },
        })
        if auto_launched and layers_ready and ark.game.quit_to_song_select then
            pcall(ark.game.quit_to_song_select)
        end
    end)
end

return M
