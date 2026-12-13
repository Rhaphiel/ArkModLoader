-- Practice Mode v2.x: declarative mod.json settings + ark_stdlib (practice_kit/layout_presets/theme_kit)
-- + ark.node-ids + ark.ui.fields + typed ark.dispatch RPC (`ark.practice:get_range`).
local ok_pk, practice_kit = pcall(require, "ark_stdlib.practice_kit")
local ok_lp, layout_presets = pcall(require, "ark_stdlib.layout_presets")
local ok_tk, theme_kit = pcall(require, "ark_stdlib.theme_kit")

local enabled = "enabled"
local pitch_preserve_opt = "pitch_preserve"
local loop_in_place_opt = "loop_in_place"
local lead_ms = 3000
local end_guard_ms = 1000
local default_b_runway_ms = 30000
local rate_min = 0.25
local rate_max = 2.50
local rate_step = 0.05
local time_step_ms = 1000

-- Unified Per-Mod Settings (backed by declarative mod.json `settings.enabled` & `settings.pitch_preserve`)
if ark.settings then
    ark.settings.add_category("general", "练习模式", 10)
    ark.settings.add_toggle(enabled, "general", "练习模式",
        "开启后在暂停界面显示 A-B 循环 / 倍速 / 流速保持面板，整局不计成绩", {"关闭", "打开"}, 0)
    ark.settings.add_toggle(pitch_preserve_opt, "general", "变速音高补偿",
        "倍速练习时保持原曲音高（默认关闭，开启将启用 PitchShift DSP 补偿）", {"关闭", "打开"}, 0)
    ark.settings.add_toggle(loop_in_place_opt, "general", "实验性：不重建场景的情况下回跳",
        "到达 B 点后在同一 GameScene 内回跳。原地回跳失败时重建场景。", {"关闭", "打开"}, 0)
    if ark.settings.enable_native_page_injection then
        ark.settings.enable_native_page_injection(true)
    end
end

local root, pause_button, length_ms = 0, 0, 0
local range = { a = 0, b = 0, rate = 1.0, loop = false, speed_hold = false }
local built_state = range
local restarting = false
local pending_segment = false
local segment_wait_started = nil
local loop_relaunch_failed = false
local panel_node = 0
local hidden_pause_node = 0
local drag_ids = {}
local preview_return_ms = nil
local preview_last_ms = -1
local preview_last_t = -1
local preview_seq = 0
local active_scene_gen = 0
local ui_clock_s = 0.0
local prior_pitch_preserve
local MODAL_ID = "ark.practice.panel"

local function is_pitch_preserve_enabled()
    if ark.settings and ark.settings.get_option then
        return ark.settings.get_option(pitch_preserve_opt) == 1
    end
    return false
end

if ark.settings and ark.settings.on_change then
    ark.settings.on_change(pitch_preserve_opt, function(_, opt)
        if root ~= 0 and ark.audio and ark.audio.set_pitch_preserve then
            ark.audio.set_pitch_preserve(tonumber(opt) == 1)
        end
    end)
end

local function alert(message)
    ark.platform.show_alert("练习模式", message, "确定")
end

local function refresh_length()
    if ark.audio and ark.audio.get_length_ms then
        local length = ark.audio.get_length_ms()
        if length and length > 0 then length_ms = length end
    end
end

local function range_max_ms(cur_ms)
    if length_ms > end_guard_ms then
        return length_ms - end_guard_ms
    end
    return math.max((cur_ms or 0) + 30000, 180000)
end

local function fmt_time(ms)
    if not ms or ms < 0 then ms = 0 end
    local m = math.floor(ms / 60000)
    local s = math.floor((ms % 60000) / 1000)
    local rem = math.floor(ms % 1000)
    return string.format("%d:%02d.%03d", m, s, rem)
end

local function discard_preview()
    preview_return_ms = nil
    preview_last_ms = -1
    preview_last_t = -1
end

local function end_preview()
    local back = preview_return_ms
    discard_preview()
    if back ~= nil and ark.game then
        if ark.game.cancel_preview then
            ark.game.cancel_preview(back)
        elseif ark.game.seek_to then
            ark.game.seek_to(back, true)
        end
    end
end

local function close_panel(restore_preview)
    if restore_preview then
        end_preview()
    else
        discard_preview()
    end
    if #drag_ids > 0 and ark.ui and ark.ui.unregister_drag_area then
        for _, id in ipairs(drag_ids) do
            ark.ui.unregister_drag_area(id)
        end
    end
    drag_ids = {}
    if panel_node ~= 0 then
        if ark.ui and ark.ui.pop_modal then ark.ui.pop_modal(MODAL_ID) end
        if ark.ui and ark.ui.remove and (not ark.ui.is_valid or ark.ui.is_valid(panel_node)) then
            ark.ui.remove(panel_node)
        end
        panel_node = 0
    end
    if hidden_pause_node ~= 0 then
        if ark.ui and ark.ui.set_visible and (not ark.ui.is_valid or ark.ui.is_valid(hidden_pause_node)) then
            ark.ui.set_visible(hidden_pause_node, true)
        end
        hidden_pause_node = 0
    end
end

local function set_loop_cutoffs()
    ark.game.set_note_hide_before_ms(range.loop and range.a or nil)
    if ark.game.set_note_hide_after_ms then
        ark.game.set_note_hide_after_ms(range.loop and range.b or nil)
    end
end

local function loop_seek_target()
    return range.a - math.floor(lead_ms * range.rate + 0.5)
end

local function loop_in_place_enabled()
    return ark.settings.get_option(loop_in_place_opt) == 1
end

local function prepare_loop()
    if ark.game.prepare_segment then
        return ark.game.prepare_segment(range.a, {
            lead_real_ms = lead_ms, freeze_enwiden = true, suppress_until_start = true,
            strict_end_ms = range.b,
        })
    end
    return ark.game.seek_to and ark.game.seek_to(math.max(-lead_ms, loop_seek_target()), true)
end

local function rebuild_scene(anchor_ms)
    restarting = true
    pending_segment = range.loop
    segment_wait_started = nil
    set_loop_cutoffs()
    local native_start = anchor_ms or -lead_ms
    if range.loop then
        -- A native mid-start skips the entire entry presentation, including its sound.
        native_start = math.max(1 - lead_ms, loop_seek_target())
        if native_start == 0 then native_start = 1 end
    end
    if ark.game.restart_at(native_start) then return true end
    restarting = false
    pending_segment = false
    return false
end

local function apply_values(a_ms, b_ms, rate, loop_enabled, speed_hold, allow_no_reload, anchor_ms)
    local limit = math.max(0, length_ms - end_guard_ms)
    if rate < rate_min or rate > rate_max or a_ms < 0 or b_ms < 0 then
        alert("请设置有效时间及 0.25x ~ 2.50x 倍率。")
        return false
    end
    if loop_enabled and (a_ms >= b_ms or (limit > 0 and b_ms > limit)) then
        alert("开启 A-B 循环要求 A 小于 B，且 B 距曲尾至少 1 秒。")
        return false
    end
    local hold = speed_hold == true
    if restarting then return false end
    local previous = range
    range = { a = a_ms, b = b_ms, rate = rate, loop = loop_enabled, speed_hold = hold }
    ark.game.set_clock_rate(rate)
    if ark.audio and ark.audio.get_rate_status then
        local rst = ark.audio.get_rate_status()
        if rst and rst.fallback_active and rst.applied_rate then
            range.rate = rst.applied_rate
            ark.log("warn", "Practice 2.01x-2.50x dual DSP fallback to " .. string.format("%.2fx", rst.applied_rate)
                .. " (" .. tostring(rst.diagnostic_code) .. ")")
        end
    end
    if ark.game.set_preserve_scroll_speed then
        ark.game.set_preserve_scroll_speed(hold)
    end

    local rebuild_scroll = hold ~= built_state.speed_hold
        or ((hold or built_state.speed_hold) and math.abs(range.rate - built_state.rate) > 1e-4)
    local rebuild_loop = loop_enabled ~= built_state.loop
        or (loop_enabled and (a_ms ~= built_state.a or b_ms ~= built_state.b))
    if rebuild_loop or rebuild_scroll or (not allow_no_reload and not loop_enabled) then
        local pos = allow_no_reload and math.max(0, anchor_ms or ark.game.get_chart_time_ms()) or nil
        if rebuild_scene(pos) then return true end
    elseif not loop_enabled then
        return true
    elseif loop_in_place_enabled() and prepare_loop() then
        pending_segment = false
        loop_relaunch_failed = false
        return true
    elseif rebuild_scene() then
        return true
    end

    range = previous
    ark.game.set_clock_rate(range.rate)
    if ark.game.set_preserve_scroll_speed then ark.game.set_preserve_scroll_speed(range.speed_hold) end
    set_loop_cutoffs()
    alert("当前宿主无法重建谱面以应用练习设置。")
    return false
end

local function open_text_input()
    refresh_length()
    local scene = root
    local offset = math.max(0, ark.game.get_chart_time_ms()) / 1000
    local limit = math.max(0, length_ms - end_guard_ms)
    local default_b = range.b > 0 and range.b / 1000 or limit / 1000
    local initial = string.format("%.3f, %.3f, %.2f, %d", range.a / 1000, default_b,
        range.rate, range.loop and 1 or 0)
    local hint = string.format("当前位置 %.3f 秒。格式：A秒, B秒, 倍速(0.25-2.5), 循环(1或0)", offset)
    local request = ark.platform.show_input("练习模式", hint, initial, "应用", "取消",
        function(accepted, value)
            if not accepted or scene ~= root or ark.get_sandbox_mode() ~= "offline" then return end
            local a, b, rate, loop = value:match("^%s*([%d.]+)%s*,%s*([%d.]+)%s*,%s*([%d.]+)%s*,%s*([01])%s*$")
            a, b, rate = tonumber(a), tonumber(b), tonumber(rate)
            if not a or not b or not rate or rate < rate_min or rate > rate_max
                or a > 2147483 or b > 2147483 then
                alert("请填写有效时间及 0.25 到 2.5 倍之间的倍率。")
                return
            end
            a, b = math.floor(a * 1000 + 0.5), math.floor(b * 1000 + 0.5)
            apply_values(a, b, rate, loop == "1", range.speed_hold, false, nil)
        end)
    if not request or request == 0 then
        ark.log("warn", "Practice requires the Android dialog bridge")
    end
end

local function open_native_panel()
    close_panel(false)
    refresh_length()
    local cur_ms = math.max(0, ark.game.get_chart_time_ms())
    local max_ms = range_max_ms(cur_ms)
    local init_a = math.min(range.a, max_ms)
    local init_b = range.b
    if init_b <= 0 or init_b > max_ms then
        init_b = math.min(max_ms, math.max(init_a, cur_ms) + default_b_runway_ms)
    end
    if init_b < init_a then init_b = init_a end

    local draft = {
        a = init_a,
        b = init_b,
        rate = range.rate,
        loop = range.loop,
        speed_hold = range.speed_hold,
    }

    -- Hide the stock PauseOverlay subtree while the practice overlay is open so
    -- the 3D track & notes stay unobstructed behind our translucent dark scrim.
    -- Prefer semantic `ark.node-ids` (`ark:pause/root`) before falling back to name lookup.
    local pause_root = (ok_lp and layout_presets.find_slot)
        and layout_presets.find_slot("ark:pause/root", root, 0) or 0
    if pause_root ~= 0 and pause_root ~= root and ark.ui.set_visible then
        ark.ui.set_visible(pause_root, false)
        hidden_pause_node = pause_root
    elseif ark.ui.find_child_recursive and ark.ui.get_parent then
        local pt = ark.ui.find_child_recursive(root, "pauseText")
        if pt and pt ~= 0 then
            local p = ark.ui.get_parent(pt)
            if p and p ~= 0 and p ~= root then
                ark.ui.set_visible(p, false)
                hidden_pause_node = p
            end
        end
    end

    local ox, oy, vw, vh = 0, 0, 1280, 720
    if ark.ui.get_visible_rect then
        local rx, ry, rw, rh = ark.ui.get_visible_rect()
        if rw and rh and rw > 0 and rh > 0 then
            ox, oy, vw, vh = rx, ry, rw, rh
        end
    elseif ark.ui.get_visible_size then
        local rw, rh = ark.ui.get_visible_size()
        if rw and rh and rw > 0 and rh > 0 then
            vw, vh = rw, rh
        end
    end

    -- Cover the full viewport, including the area behind the display cutout.
    local panel = ark.ui.create_draw_node(root, 900)
    if not panel or panel == 0 then
        if hidden_pause_node ~= 0 then
            ark.ui.set_visible(hidden_pause_node, true)
            hidden_pause_node = 0
        end
        open_text_input()
        return
    end
    panel_node = panel
    ark.ui.draw_solid_rect(panel, ox, oy, vw, vh, 8, 10, 18, 155)
    if ark.ui.push_modal then
        ark.ui.push_modal(MODAL_ID, {
            owner = root,
            on_back_key = function() close_panel(true) end,
        })
    end

    -- Only interactive content needs to stay inside the safe area.
    if ok_lp and layout_presets.safe_rect and ark.ui.get_visible_rect then
        local sr = layout_presets.safe_rect(0)
        if sr.width > 0 and sr.height > 0 then
            ox, oy, vw, vh = sr.x, sr.y, sr.width, sr.height
        end
    end
    local fx = ox + (vw - 1280) * 0.5
    local fy = oy + (vh - 720) * 0.5

    local title_y  = fy + 668
    local time_y   = fy + 616
    local row_a_y  = fy + 536
    local row_b_y  = fy + 444
    local toggle_y = fy + 352
    local row_r_y  = fy + 266
    local range_y  = fy + 218
    local hint_y   = fy + 156
    local action_y = fy + 74

    local name_x   = fx + 122
    local val_x    = fx + 264
    local left_x   = fx + 358
    local right_x  = fx + 1126
    local track_l  = fx + 408
    local track_r  = fx + 1076
    local track_w  = track_r - track_l
    local track_cx = (track_l + track_r) * 0.5
    local track_h  = 22
    local knob_w   = 20
    local knob_h   = 36

    -- Subtle header rule
    ark.ui.draw_line(panel, fx + 240, fy + 644, fx + 1040, fy + 644, 1.5, 255, 255, 255, 70)

    local fill_draw = ark.ui.create_draw_node(panel, 12)
    local btn_tex = "layouts/1080/pause/button.png"
    local track_tex = "layouts/songselect/settings_grad.png"
    local knob_tex = "img/note.png"

    local function make_label(text, x, y, scale, z, r, g, b)
        local lbl = ark.ui.create_label(panel, text, scale, z or 25)
        if lbl and lbl ~= 0 then
            ark.ui.set_pos(lbl, x, y)
            if r and ark.ui.set_color then
                ark.ui.set_color(lbl, r, g, b)
            end
        end
        return lbl
    end

    make_label("练习设置", fx + 640, title_y, 1.05, 25, 255, 255, 255)
    local lbl_time = make_label("目前时间  " .. fmt_time(cur_ms), fx + 640, time_y, 0.86, 25, 235, 240, 255)

    local scene = ark.game and ark.game.get_scene and ark.game.get_scene(root)
    local chart = scene and scene.chart
    if chart and chart.song_id and ark.audio.extract_waveform then
        local waveform = ark.ui.create_draw_node(panel, 9)
        if waveform and waveform ~= 0 then
            ark.audio.extract_waveform({song_id = chart.song_id, difficulty = chart.difficulty}, {bins = 128},
                function(result)
                    if panel_node ~= panel or not result.ok or not ark.ui.is_valid(waveform) then return end
                    local bins = result.bins
                    local y = fy + 579
                    for i, value in ipairs(bins) do
                        local x = track_l + (i - 0.5) * track_w / #bins
                        ark.ui.draw_line(waveform, x, y - value * 18, x, y + value * 18,
                            1.5, 145, 192, 247, 190)
                    end
                end)
        end
    end
    local slider_rows = {
        { name = "A 起点", y = row_a_y, fill = {130, 175, 255, 215} },
        { name = "B 终点", y = row_b_y, fill = {245, 130, 200, 215} },
        { name = "倍率",   y = row_r_y, fill = {115, 225, 210, 215} },
    }
    local slider_ui = {}
    for i, info in ipairs(slider_rows) do
        make_label(info.name, name_x, info.y, 0.88, 25, 255, 255, 255)
        local val_lbl = make_label("", val_x, info.y, 0.85, 25, 245, 248, 255)

        local track_sp = ark.ui.create_sprite(panel, track_tex, 10)
        if track_sp and track_sp ~= 0 then
            ark.ui.set_pos(track_sp, track_cx, info.y)
            ark.ui.size_sprite(track_sp, track_w, track_h)
            if ark.ui.set_opacity then ark.ui.set_opacity(track_sp, 185) end
        end

        local knob_sp = ark.ui.create_sprite(panel, knob_tex, 20)
        if knob_sp and knob_sp ~= 0 then
            ark.ui.set_pos(knob_sp, track_cx, info.y)
            ark.ui.size_sprite(knob_sp, knob_w, knob_h)
        end

        slider_ui[i] = { val = val_lbl, knob = knob_sp, y = info.y, fill = info.fill }
    end

    make_label("0.25x", track_l + 18, range_y, 0.72, 25, 195, 205, 225)
    make_label("2.50x", track_r - 18, range_y, 0.72, 25, 195, 205, 225)
    make_label("开启循环并应用后，会重新载入歌曲并从 A 起点前 3 秒开始。练习成绩不会保存。",
        fx + 640, hint_y, 0.74, 25, 210, 218, 235)

    local apply_error = false

    local function preview_chart(target_ms, force)
        if not draft.loop then return end
        if not ark.game then return end
        if preview_return_ms == nil then
            preview_return_ms = cur_ms
        end
        if not force then
            if preview_last_ms >= 0 and math.abs(target_ms - preview_last_ms) < 150 then return end
            if preview_last_t >= 0 and (ui_clock_s - preview_last_t) < 0.045 then return end
        end
        preview_last_ms = target_ms
        preview_last_t = ui_clock_s
        if ark.game.preview_seek then
            preview_seq = preview_seq + 1
            ark.game.preview_seek({
                preview_id = preview_seq,
                target_ms = target_ms,
                scene_generation = active_scene_gen,
                keep_audio_paused = true,
                reset_notes = true,
            })
        elseif ark.game.seek_to then
            ark.game.seek_to(target_ms, true)
        end
    end

    local function clamp_draft()
        if draft.a < 0 then draft.a = 0 end
        if draft.a > max_ms then draft.a = max_ms end
        if draft.b < 0 then draft.b = 0 end
        if draft.b > max_ms then draft.b = max_ms end
        local snapped = rate_min + math.floor((draft.rate - rate_min) / rate_step + 0.5) * rate_step
        draft.rate = math.max(rate_min, math.min(rate_max, math.floor(snapped * 100 + 0.5) / 100))
    end

    local lbl_loop, lbl_speed

    local function sync_ui()
        clamp_draft()
        local ta = max_ms > 0 and (draft.a / max_ms) or 0
        local tb = max_ms > 0 and (draft.b / max_ms) or 0
        local tr = (draft.rate - rate_min) / (rate_max - rate_min)
        local fracs = { ta, tb, tr }

        if fill_draw and fill_draw ~= 0 then
            ark.ui.draw_clear(fill_draw)
            for i = 1, 3 do
                local ui_row = slider_ui[i]
                local f = math.max(0, math.min(1, fracs[i]))
                local kx = track_l + f * track_w
                -- Crisp rail outline + colored active fill bar
                ark.ui.draw_rect(fill_draw, track_l, ui_row.y - track_h * 0.5, track_w, track_h, 1.5, 255, 255, 255, 110)
                if f > 0.002 then
                    local c = ui_row.fill
                    ark.ui.draw_solid_rect(fill_draw, track_l + 1.5, ui_row.y - track_h * 0.5 + 1.5,
                        math.max(2, f * track_w - 3), track_h - 3, c[1], c[2], c[3], c[4])
                end
                if ui_row.knob and ui_row.knob ~= 0 then
                    ark.ui.set_pos(ui_row.knob, kx, ui_row.y)
                end
            end
        end

        ark.ui.set_text(slider_ui[1].val, fmt_time(draft.a))
        ark.ui.set_text(slider_ui[2].val, fmt_time(draft.b))
        ark.ui.set_text(slider_ui[3].val, string.format("%.2fx", draft.rate))

        if lbl_loop and lbl_loop ~= 0 then
            ark.ui.set_text(lbl_loop, draft.loop and "A-B 循环：开" or "A-B 循环：关")
        end
        if lbl_speed and lbl_speed ~= 0 then
            ark.ui.set_text(lbl_speed, draft.speed_hold and "流速保持：开" or "流速保持：关")
        end

        if apply_error and (not draft.loop or draft.b > draft.a) then
            apply_error = false
        end
        if apply_error then
            ark.ui.set_text(lbl_time, "B 必须大于 A，未应用")
            if ark.ui.set_color then ark.ui.set_color(lbl_time, 255, 115, 115) end
        else
            ark.ui.set_text(lbl_time, "目前时间  " .. fmt_time(cur_ms))
            if ark.ui.set_color then ark.ui.set_color(lbl_time, 235, 240, 255) end
        end
    end

    local function apply_slider_t(idx, t, is_final)
        t = math.max(0, math.min(1, t))
        if idx == 1 then
            draft.a = math.floor(t * max_ms + 0.5)
            if draft.b < draft.a then draft.b = draft.a end
            preview_chart(draft.a, is_final)
        elseif idx == 2 then
            draft.b = math.max(draft.a, math.floor(t * max_ms + 0.5))
            preview_chart(draft.b, is_final)
        else
            draft.rate = rate_min + t * (rate_max - rate_min)
        end
        sync_ui()
    end

    -- Register real touch-drag sliders + `<` / `>` fine-nudge buttons for A, B, and Rate
    for i = 1, 3 do
        local row_y = slider_ui[i].y
        if ark.ui.register_drag_rect then
            local did = ark.ui.register_drag_rect(panel, track_cx, row_y, track_w + 44, 68, true,
                function(phase, x)
                    if panel_node == 0 or phase == 3 then return end
                    local t = (x - track_l) / track_w
                    apply_slider_t(i, t, phase == 2)
                end)
            if did and did ~= 0 then drag_ids[#drag_ids + 1] = did end
        end

        ark.ui.create_button(panel, btn_tex, "<", left_x, row_y, 58, 48, 30, function()
            if i == 1 then
                draft.a = math.max(0, draft.a - time_step_ms)
                preview_chart(draft.a, true)
            elseif i == 2 then
                draft.b = math.max(draft.a, draft.b - time_step_ms)
                preview_chart(draft.b, true)
            else
                draft.rate = math.max(rate_min, draft.rate - rate_step)
            end
            sync_ui()
        end, true)

        ark.ui.create_button(panel, btn_tex, ">", right_x, row_y, 58, 48, 30, function()
            if i == 1 then
                draft.a = math.min(max_ms, draft.a + time_step_ms)
                if draft.b < draft.a then draft.b = draft.a end
                preview_chart(draft.a, true)
            elseif i == 2 then
                draft.b = math.min(max_ms, draft.b + time_step_ms)
                preview_chart(draft.b, true)
            else
                draft.rate = math.min(rate_max, draft.rate + rate_step)
            end
            sync_ui()
        end, true)
    end

    -- Symmetric Toggle Row: [A-B 循环：开/关]  [流速保持：开/关]
    ark.ui.create_button(panel, btn_tex, "", fx + 470, toggle_y, 300, 56, 30, function()
        draft.loop = not draft.loop
        if not draft.loop then
            end_preview()
        end
        sync_ui()
    end, true)
    lbl_loop = make_label("", fx + 470, toggle_y, 0.86, 35, 255, 255, 255)

    ark.ui.create_button(panel, btn_tex, "", fx + 810, toggle_y, 300, 56, 30, function()
        draft.speed_hold = not draft.speed_hold
        sync_ui()
    end, true)
    lbl_speed = make_label("", fx + 810, toggle_y, 0.86, 35, 255, 255, 255)

    -- Bottom Action Row: [取消]  [精准输入]  [应用]
    ark.ui.create_button(panel, btn_tex, "取消", fx + 330, action_y, 240, 58, 30, function()
        close_panel(true)
    end, true)

    ark.ui.create_button(panel, btn_tex, "精准输入", fx + 640, action_y, 210, 52, 30, function()
        close_panel(true)
        open_text_input()
    end, true)

    ark.ui.create_button(panel, btn_tex, "应用", fx + 950, action_y, 240, 58, 30, function()
        clamp_draft()
        if draft.loop and draft.b <= draft.a then
            apply_error = true
            sync_ui()
            return
        end
        local anchor = preview_return_ms ~= nil and preview_return_ms or cur_ms
        close_panel(true)
        apply_values(draft.a, draft.b, draft.rate, draft.loop, draft.speed_hold, true, anchor)
    end, true)

    sync_ui()
end

local function configure()
    if root == 0 or ark.get_sandbox_mode() ~= "offline" then return end
    if ark.game.get_eligibility then
        local elig = ark.game.get_eligibility()
        if elig and not elig.practice_eligible then
            alert("当前对局不支持练习模式：" .. tostring(elig.deny_reason or elig.deny_code or elig.mode))
            return
        end
    end
    if not ark.game.timeline_ready() then
        alert("当前宿主的谱面时钟不可用。")
        return
    end
    if ark.ui and ark.ui.create_draw_node and ark.ui.create_button and ark.ui.create_label then
        open_native_panel()
    else
        open_text_input()
    end
end

local function teardown_practice_session()
    if prior_pitch_preserve ~= nil then
        ark.audio.set_pitch_preserve(prior_pitch_preserve)
        prior_pitch_preserve = nil
    end
    close_panel(false)
    root = 0
    if pause_button ~= 0 then
        ark.ui.remove_pause_button(pause_button)
        pause_button = 0
    end
    if ark.game.set_no_fail then ark.game.set_no_fail(false) end
    ark.game.set_clock_rate(1)
    if ark.game.set_preserve_scroll_speed then
        ark.game.set_preserve_scroll_speed(false)
    end
    ark.game.set_note_hide_before_ms(nil)
    if ark.game.set_note_hide_after_ms then ark.game.set_note_hide_after_ms(nil) end
end

local function activate_game_scene(node, from_init)
    if ark.get_sandbox_mode() ~= "offline" or ark.settings.get_option(enabled) ~= 1 then return end
    if ark.game.get_eligibility then
        local elig = ark.game.get_eligibility()
        if elig and elig.active then
            if not elig.practice_eligible then
                if root == node then
                    ark.log("warn", "Practice disabled after scene init: " .. tostring(elig.deny_code) .. " (" .. tostring(elig.deny_reason) .. ")")
                    teardown_practice_session()
                elseif from_init or elig.deny_code ~= "mode_degraded" then
                    ark.log("warn", "Practice ineligible: " .. tostring(elig.deny_code) .. " (" .. tostring(elig.deny_reason) .. ")")
                end
                return
            end
            active_scene_gen = elig.scene_generation or 0
        end
    end
    if root == node then
        -- Already activated on on_scene_enter; ensure no_fail remains set after GameScene::init().
        if from_init and ark.game.set_no_fail then ark.game.set_no_fail(true) end
        return
    end
    local safety = ark.game.get_not_saved_state()
    if safety.builders_hooked ~= 5 or not safety.online_eligible_hooked or not safety.normal_submit_hooked then
        ark.log("warn", "Practice requires native result isolation")
        return
    end
    root = node
    length_ms = 0
    if active_scene_gen == 0 and ark.game.get_scene_generation then
        active_scene_gen = ark.game.get_scene_generation() or 0
    end
    if ok_tk and theme_kit.scene_state then
        local scene_bag = theme_kit.scene_state(node, "practice")
        scene_bag.active = true
        scene_bag.rate = range.rate
    end
    built_state = range
    restarting = false
    loop_relaunch_failed = false
    ark.game.set_not_saved(true)
    if ark.game.set_no_fail then ark.game.set_no_fail(true) end
    if ark.audio.is_pitch_preserve and ark.audio.set_pitch_preserve then
        prior_pitch_preserve = ark.audio.is_pitch_preserve()
        ark.audio.set_pitch_preserve(is_pitch_preserve_enabled())
    end
    if ark.game.timeline_ready() then
        if ark.game.set_timing_policy then
            ark.game.set_timing_policy({ scale_device_offset = true, smooth_audio_sync = true })
        end
        ark.game.set_clock_rate(range.rate)
        if ark.game.set_preserve_scroll_speed then
            ark.game.set_preserve_scroll_speed(range.speed_hold)
        end
        set_loop_cutoffs()
    end
    if pause_button == 0 then
        pause_button = ark.ui.add_pause_button("ark.practice.open", "练习", configure)
    end
end

ark.events.on_scene_enter(function(name, node)
    if name ~= "GameScene" then return end
    activate_game_scene(node, false)
end)

if ark.events.on_scene_init then
    ark.events.on_scene_init(function(name, node)
        if name ~= "GameScene" then return end
        activate_game_scene(node, true)
    end)
end

ark.events.on_frame(function(dt, run)
    ui_clock_s = ui_clock_s + (dt or 0.016)
    if root == 0 or not ark.game.timeline_ready() then return end
    if panel_node ~= 0 and run and not run.paused then
        close_panel(true)
    end
    if not run or run.active == false or run.paused or run.finished or restarting then return end
    local time = ark.game.get_chart_time_ms()
    if pending_segment then
        segment_wait_started = segment_wait_started or ui_clock_s
        local elapsed = ui_clock_s - segment_wait_started
        if prepare_loop() then
            pending_segment = false
            ark.log("info", "Practice seeked after rebuild in " ..
                string.format("%.2f", elapsed) .. "s")
        elseif elapsed >= 15.0 then
            pending_segment = false
            loop_relaunch_failed = true
            ark.log("warn", "Practice could not seek after rebuilding the chart")
        end
        return
    end
    if not range.loop or time < range.b or loop_relaunch_failed then return end
    if loop_in_place_enabled() and prepare_loop() then return end
    if not rebuild_scene() then
        ark.log("warn", "Practice could not restart the current chart")
        -- Avoid repeatedly requesting a failed relaunch at the same boundary.
        loop_relaunch_failed = true
    end
end)

ark.events.on_scene_exit(function(name, node)
    if name ~= "GameScene" or node ~= root then return end
    if prior_pitch_preserve ~= nil then
        ark.audio.set_pitch_preserve(prior_pitch_preserve)
        prior_pitch_preserve = nil
    end
    close_panel(false)
    root = 0
    if pause_button ~= 0 then
        ark.ui.remove_pause_button(pause_button)
        pause_button = 0
    end
    local relaunching = ark.game.is_relaunching and ark.game.is_relaunching() == true
    if restarting or relaunching then
        -- Preserve clock_rate, 流速保持 (preserve_scroll_speed), and lead-in note cutoff across
        -- GameScene::relaunch so LogicChart::create and LogicFactory receive them on reload.
        pending_segment = range.loop
        segment_wait_started = nil
    else
        pending_segment = false
        segment_wait_started = nil
        ark.game.set_clock_rate(1)
        if ark.game.set_preserve_scroll_speed then
            ark.game.set_preserve_scroll_speed(false)
        end
        ark.game.set_note_hide_before_ms(nil)
        if ark.game.set_note_hide_after_ms then ark.game.set_note_hide_after_ms(nil) end
    end
end)

local EXIT_DESTINATION_SCENES = {
    StartScene = true,
    MainMenuScene = true,
    SongSelectScene = true,
    NormalGameResultScene = true,
    CourseGameResultScene = true,
    WorldGameResultScene = true,
    StorySceneV2 = true,
    VNScene = true,
    ChapterSelectScene = true,
    MapSelectScene = true,
    MapScene = true,
    CourseSelectScene = true,
}

ark.events.on_scene_enter(function(name)
    if EXIT_DESTINATION_SCENES[name] then
        range = { a = 0, b = 0, rate = 1.0, loop = false, speed_hold = false }
        built_state = range
        restarting = false
        loop_relaunch_failed = false
        pending_segment = false
        segment_wait_started = nil
        if ark.game and ark.game.set_clock_rate then ark.game.set_clock_rate(1) end
        if ark.game and ark.game.set_preserve_scroll_speed then ark.game.set_preserve_scroll_speed(false) end
        if ark.game and ark.game.set_note_hide_before_ms then ark.game.set_note_hide_before_ms(nil) end
        if ark.game and ark.game.set_note_hide_after_ms then ark.game.set_note_hide_after_ms(nil) end
    end
end)

-- Export typed cross-mod RPC via `ark.dispatch` so HUD/replay mods can inspect active practice settings.
if ok_pk and practice_kit.export_range_rpc and ark.dispatch and ark.dispatch.register then
    practice_kit.export_range_rpc("ark.practice:get_range", function()
        return {
            active = (root ~= 0),
            a_ms = range.a,
            b_ms = range.b,
            rate = range.rate,
            loop = range.loop,
            speed_hold = range.speed_hold,
            pitch_preserve = is_pitch_preserve_enabled(),
        }
    end)
end
