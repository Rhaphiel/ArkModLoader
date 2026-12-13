-- 实时判定条示例 Mod（v2.x 范式：声明式配置 + ark_stdlib Safe Area + ark.ui.fields + Event v2）
-- 仅使用 hud_overlay 权限，在标准模式下运行，不修改玩法逻辑。
-- 通过原生 cocos2d::DrawNode（ark.ui.create_draw_node）绘制矢量元素，
-- 并监听 ark.events.on_note_judged 获取 delta_ms 与 unstable_rate。

local ok_ev, std_ev = pcall(require, "ark_stdlib.event_helpers")
local ok_lp, layout = pcall(require, "ark_stdlib.layout_presets")
local ok_tk, theme_kit = pcall(require, "ark_stdlib.theme_kit")

local MAX_WINDOW_MS = 100.0  -- Arcaea FAR boundary (±100ms)
local PURE_WINDOW_MS = 50.0  -- Arcaea PURE boundary (±50ms)
local MAX_PURE_MS = 25.0     -- Arcaea MAX PURE boundary (±25ms)
local BAR_W = 280.0
local BAR_H = 14.0
local MAX_TICKS = 24

local scene_root = 0
local fallback_state = {}

local function get_state(root)
    if ok_tk and theme_kit.scene_state and root and root ~= 0 then
        return theme_kit.scene_state(root, "jbar")
    end
    return fallback_state
end

local function open_calibration_sandbox()
    if ark.settings and ark.settings.close_config then
        ark.settings.close_config(false)
    end
    if not ark.game or not ark.game.spawn_sandbox then return end
    local ok, err = ark.game.spawn_sandbox({
        title = "判定条位置校准",
        artist = "拖动判定条调整位置",
        difficulty_text = "校准模式",
        blank = true,
        suppress_finish = true
    })
    if not ok then
        ark.log("warn", "Calibration sandbox unavailable: " .. tostring(err))
    end
end

local function reset_bar_position()
    ark.storage.remove("bar_x")
    ark.storage.remove("bar_y")
    ark.storage.save()
end

-- Unified Per-Mod Config UI registration (actions + declarative mod.json settings)
if ark.settings then
    ark.settings.add_category("calibration", "位置校准", 10)
    ark.settings.add_category("appearance", "外观显示", 20)
    ark.settings.add_action("open_sandbox", "calibration", "校准判定条位置",
        "打开空白校准场景拖拽判定条并保存位置", open_calibration_sandbox, "校准")
    ark.settings.add_action("reset_pos", "calibration", "重置判定条位置",
        "恢复判定条默认坐标", reset_bar_position, "重置")
    ark.settings.add_toggle("show_ur", "appearance", "显示 UR / 平均偏移",
        "在判定条下方显示实时 UR 与平均误差", { "隐藏", "显示" }, 1)
    ark.settings.add_slider("bg_alpha", "appearance", "背景底板不透明度",
        "调整判定条底板透明度 (0.2 ~ 1.0)", 0.2, 1.0, 0.7)
end

local function bar_origin()
    local ox, oy, vw, vh = ark.ui.get_visible_rect()
    local cx = ark.storage.get_num("bar_x", ox + vw * 0.5)
    local cy = ark.storage.get_num("bar_y", oy + vh * 0.14)
    return cx, cy
end

local function clamp_bar_pos(x, y)
    -- Allow full-screen calibration across the entire visible rect (including notch/Dynamic Island
    -- margins where Arcaea's own HUD sits) while keeping the bar plate and UR label on-screen.
    local ox, oy, vw, vh = ark.ui.get_visible_rect()
    local half_w = BAR_W * 0.5 + 6.0
    local min_x = ox + half_w
    local max_x = ox + vw - half_w
    local min_y = oy + 30.0
    local max_y = oy + vh - (BAR_H * 0.5 + 8.0)
    return math.max(min_x, math.min(max_x, x)), math.max(min_y, math.min(max_y, y))
end

local function redraw_bar(st, stats)
    local draw_node = st and st.draw_node or 0
    if draw_node == 0 or not ark.ui.is_valid(draw_node) then
        return
    end
    ark.ui.draw_clear(draw_node)

    local cx, cy = bar_origin()
    local x0 = cx - BAR_W * 0.5
    local y0 = cy - BAR_H * 0.5

    local bg_ratio = (ark.settings and ark.settings.get_float and ark.settings.get_float("bg_alpha")) or 0.7
    local bg_a = math.max(30, math.min(255, math.floor(bg_ratio * 255)))
    ark.ui.draw_solid_rect(draw_node, x0 - 6, y0 - 8, BAR_W + 12, BAR_H + 16, 16, 16, 26, bg_a)

    local far_h = 4.0
    local band_y = cy - far_h * 0.5
    ark.ui.draw_solid_rect(draw_node, x0, band_y, BAR_W, far_h, 235, 165, 60, 210)

    local pure_w = BAR_W * (PURE_WINDOW_MS / MAX_WINDOW_MS)
    ark.ui.draw_solid_rect(draw_node, cx - pure_w * 0.5, band_y, pure_w, far_h, 90, 215, 255, 230)

    local max_w = BAR_W * (MAX_PURE_MS / MAX_WINDOW_MS)
    ark.ui.draw_solid_rect(draw_node, cx - max_w * 0.5, band_y, max_w, far_h, 220, 175, 255, 245)

    ark.ui.draw_solid_rect(draw_node, cx - 1.0, y0 - 4.0, 2.0, BAR_H + 8.0, 255, 255, 255, 240)

    local recent_hits = st.recent_hits or {}
    local count = #recent_hits
    for i = 1, count do
        local h = recent_hits[i]
        local clamped = math.max(-MAX_WINDOW_MS, math.min(MAX_WINDOW_MS, h.delta_ms))
        local tx = cx + (clamped / MAX_WINDOW_MS) * (BAR_W * 0.5)
        local alpha = math.floor(70 + (i / count) * 185)
        local r, g, b = 230, 190, 255
        if h.judge == ark.JUDGE_PURE then
            r, g, b = 95, 225, 255
        elseif h.judge == ark.JUDGE_FAR then
            r, g, b = 250, 175, 70
        end
        ark.ui.draw_solid_rect(draw_node, tx - 1.5, y0, 3.0, BAR_H, r, g, b, alpha)
    end

    if stats and stats.timed_hits and stats.timed_hits > 0 then
        local avg = math.max(-MAX_WINDOW_MS, math.min(MAX_WINDOW_MS, stats.mean_delta_ms))
        local ax = cx + (avg / MAX_WINDOW_MS) * (BAR_W * 0.5)
        ark.ui.draw_poly(draw_node, {
            { ax, y0 + BAR_H + 2.0 },
            { ax - 5.0, y0 + BAR_H + 9.0 },
            { ax + 5.0, y0 + BAR_H + 9.0 }
        }, 255, 255, 255, 240)
    end
end

local function attach_overlay()
    if scene_root == 0 then return nil end
    local st = get_state(scene_root)
    if st.draw_node and st.draw_node ~= 0 then return st end
    local ui_layer = ark.game.get_ui_layer()
    if not ark.ui.is_valid(ui_layer) then return st end
    st.draw_node = ark.ui.create_draw_node(ui_layer, 20)
    if st.draw_node == 0 then return st end
    st.recent_hits = st.recent_hits or {}
    local cx, cy = bar_origin()
    st.ur_label = ark.ui.create_label(ui_layer, "UR 0.00 | 0.0ms", 0.52, 21)
    ark.log("debug", string.format("GameScene overlay: root=%d hud=%d draw=%d label=%d",
        scene_root, ui_layer, st.draw_node, st.ur_label))
    if st.ur_label ~= 0 then
        ark.ui.set_pos(st.ur_label, cx, cy - 22.0)
        local show_ur = (ark.settings and ark.settings.get_option and ark.settings.get_option("show_ur"))
        if show_ur == 0 and not (ark.game and ark.game.is_blank_sandbox and ark.game.is_blank_sandbox()) then
            ark.ui.set_visible(st.ur_label, false)
        end
    end
    redraw_bar(st, nil)
    return st
end

local function ensure_calibration_drag(st)
    if scene_root == 0 or not st or not st.draw_node or st.draw_node == 0 or not ark.ui.register_drag_rect then return end
    local is_blank = ark.game and ark.game.is_blank_sandbox and ark.game.is_blank_sandbox()
    if is_blank and not st.calibration_active then
        st.calibration_active = true
        st.drag_ignored = false
        local ox, oy, vw, vh = ark.ui.get_visible_rect()
        st.drag_id = ark.ui.register_drag_rect(scene_root, ox + vw * 0.5, oy + vh * 0.5, vw, vh, false,
            function(phase, x, y, dx, dy)
                if phase == 0 then
                    st.drag_ignored = (x > ox + vw - 150.0 and y > oy + vh - 86.0)
                    if st.drag_ignored then return false end
                    return true
                end
                if st.drag_ignored then
                    if phase >= 2 then st.drag_ignored = false end
                    return
                end
                if phase == 1 then
                    local cx, cy = bar_origin()
                    cx, cy = clamp_bar_pos(cx + dx, cy + dy)
                    ark.storage.set_num("bar_x", cx)
                    ark.storage.set_num("bar_y", cy)
                    redraw_bar(st, nil)
                    if st.ur_label and st.ur_label ~= 0 and ark.ui.is_valid(st.ur_label) then
                        ark.ui.set_pos(st.ur_label, cx, cy - 22.0)
                        ark.ui.set_text(st.ur_label, string.format("校准中 | 坐标 (%.0f, %.0f)", cx, cy))
                    end
                elseif phase == 2 then
                    ark.storage.save()
                end
            end)
        local cx, cy = bar_origin()
        if st.ur_label and st.ur_label ~= 0 and ark.ui.is_valid(st.ur_label) then
            ark.ui.set_visible(st.ur_label, true)
            ark.ui.set_text(st.ur_label, string.format("拖动调整位置 | 坐标 (%.0f, %.0f)", cx, cy))
        end
    elseif not is_blank and st.calibration_active then
        st.calibration_active = false
        st.drag_ignored = false
        if st.drag_id and st.drag_id ~= 0 and ark.ui.unregister_drag_area then
            ark.ui.unregister_drag_area(st.drag_id)
            st.drag_id = 0
        end
    end
end

local function on_game_enter(_, root)
    scene_root = root
    local st = get_state(root)
    st.draw_node, st.ur_label, st.drag_id = 0, 0, 0
    st.calibration_active = false
    st.drag_ignored = false
    st.recent_hits = {}
    attach_overlay()
    ensure_calibration_drag(st)
end

local function on_game_init(_, root)
    if root == scene_root then
        local st = attach_overlay()
        ensure_calibration_drag(st)
    end
end

local function on_game_exit(_, root)
    if root == scene_root then
        local st = get_state(root)
        if st.calibration_active then
            ark.storage.save()
            st.calibration_active = false
        end
        if st.drag_id and st.drag_id ~= 0 and ark.ui.unregister_drag_area then
            ark.ui.unregister_drag_area(st.drag_id)
            st.drag_id = 0
        end
        st.draw_node, st.ur_label = 0, 0
        st.recent_hits = {}
        if ok_tk and theme_kit.clear_scene_state then theme_kit.clear_scene_state(root) end
        scene_root = 0
    end
end

local function on_frame()
    if scene_root == 0 then return end
    local st = attach_overlay()
    ensure_calibration_drag(st)
end

local function on_note_judged(judge, _early_late, stats, ev)
    if scene_root == 0 or not ev or not ev.has_timing_delta then
        return
    end
    local st = attach_overlay()
    if not st then return end
    st.recent_hits = st.recent_hits or {}
    st.recent_hits[#st.recent_hits + 1] = { delta_ms = ev.delta_ms, judge = judge }
    if #st.recent_hits > MAX_TICKS then
        table.remove(st.recent_hits, 1)
    end
    redraw_bar(st, stats)
    if st.ur_label and st.ur_label ~= 0 and ark.ui.is_valid(st.ur_label) then
        ark.ui.set_text(st.ur_label, string.format("UR %.2f | %+.1fms", stats.unstable_rate, stats.mean_delta_ms))
    end
end

if ok_ev and std_ev.on_scene then
    std_ev.on_scene("GameScene", {
        on_enter = on_game_enter,
        on_init = on_game_init,
        on_exit = on_game_exit,
    }, { priority = 80 })
    std_ev.on_game_frame(on_frame, { priority = 80 })
    std_ev.on_note_judged(on_note_judged, { priority = 80 })
else
    ark.events.on_scene_enter(function(name, root) if name == "GameScene" then on_game_enter(name, root) end end)
    ark.events.on_scene_init(function(name, root) if name == "GameScene" then on_game_init(name, root) end end)
    ark.events.on_scene_exit(function(name, root) if name == "GameScene" then on_game_exit(name, root) end end)
    ark.events.on_frame(on_frame)
    ark.events.on_note_judged(on_note_judged)
end

ark.log("debug", "Judgement bar v2 loaded")
