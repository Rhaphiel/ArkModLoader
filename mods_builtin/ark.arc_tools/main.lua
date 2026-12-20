-- =============================================================================
-- Arc Tools · iOS in-game helper
--  * Autoplay     : ark.input_pipeline.set_autoplay(enabled, delta_ms)
--  * Speed        : ark.game.set_clock_rate(rate) + optional pitch preservation
--  * Judge range  : ark.input_pipeline.set_timing_windows({max_pure_ms,...})
-- Settings are exposed through ArkModLoader's Mod manager -> this mod -> 配置.
-- =============================================================================

local MOD_ID = "ark.arc_tools"
local pending_game_apply = false
local game_seen = false

local function get_flag(key)
    if ark.settings and ark.settings.get_option then
        return (ark.settings.get_option(key) or 0) == 1
    end
    return false
end

local function get_num(key, fallback)
    if ark.settings and ark.settings.get_float then
        local v = ark.settings.get_float(key)
        if type(v) == "number" then return v end
    end
    return fallback
end

local function round(v)
    return math.floor(tonumber(v) + 0.5)
end

local function clamp(v, lo, hi)
    if v < lo then return lo end
    if v > hi then return hi end
    return v
end

local function current_windows()
    local max_pure = clamp(round(get_num("max_pure", 25)), 5, 80)
    local pure = clamp(round(get_num("pure", 50)), max_pure + 1, 120)
    local far = clamp(round(get_num("far", 100)), pure + 1, 180)
    local lost = clamp(round(get_num("lost", 120)), far + 1, 250)
    return { max_pure_ms = max_pure, pure_ms = pure, far_ms = far, lost_ms = lost }
end

local function in_game()
    if not (ark.game and ark.game.is_active) then return false end
    local ok, active = pcall(ark.game.is_active)
    return ok and active == true
end

local function apply_now()
    if not in_game() then return false end
    local auto = get_flag("autoplay")
    if ark.input_pipeline and ark.input_pipeline.set_autoplay then
        local ok, err = pcall(ark.input_pipeline.set_autoplay, auto, 0)
        if not ok then ark.log("warn", "arc_tools autoplay failed: " .. tostring(err)) end
    end
    local speed = clamp(tonumber(get_num("speed", 1.0)) or 1.0, 0.25, 2.0)
    if ark.game and ark.game.set_clock_rate then
        local ok, err = pcall(ark.game.set_clock_rate, speed)
        if not ok then ark.log("warn", "arc_tools speed failed: " .. tostring(err)) end
    end
    if ark.audio and ark.audio.set_pitch_preserve then
        pcall(ark.audio.set_pitch_preserve, get_flag("pitch_preserve"))
    end
    if ark.input_pipeline and ark.input_pipeline.set_timing_windows then
        if get_flag("custom_range") then
            local w = current_windows()
            local ok, res = pcall(ark.input_pipeline.set_timing_windows, w)
            if not ok then
                ark.log("warn", "arc_tools timing windows failed: " .. tostring(res))
            else
                ark.log("info", string.format("arc_tools range -> maxPure=%d pure=%d far=%d lost=%d (%s)",
                    w.max_pure_ms, w.pure_ms, w.far_ms, w.lost_ms, tostring(res)))
            end
        else
            pcall(ark.input_pipeline.clear_timing_windows)
        end
    end
    return true
end

local function apply_or_pending()
    if apply_now() then pending_game_apply = false
    else pending_game_apply = true end
end

local function reset_gameplay_mods()
    if ark.input_pipeline and ark.input_pipeline.set_autoplay then
        pcall(ark.input_pipeline.set_autoplay, false, 0)
    end
    if ark.input_pipeline and ark.input_pipeline.clear_timing_windows then
        pcall(ark.input_pipeline.clear_timing_windows)
    end
    if ark.game and ark.game.set_clock_rate then pcall(ark.game.set_clock_rate, 1.0) end
    if ark.audio and ark.audio.set_pitch_preserve then pcall(ark.audio.set_pitch_preserve, false) end
end

-- ---------------------------------------------------------------------------
-- Declarative runtime settings UI (rendered by ArkModLoader's config page)
-- ---------------------------------------------------------------------------
if ark.settings then
    if ark.settings.add_category then ark.settings.add_category("arc_tools", "Arc Tools · 游戏内工具", 5) end
    if ark.settings.add_toggle then
        ark.settings.add_toggle("autoplay", "arc_tools", "自动打歌",
            "开启后自动击打 Tap / ArcTap / Hold / Arc；整局锁存 NOT SAVED（不计线上成绩）", {"关闭", "开启"}, 0)
        ark.settings.add_toggle("pitch_preserve", "arc_tools", "变速保持音高",
            "变速时使用 PitchShift DSP 保持原曲音高（默认开启）", {"关闭", "开启"}, 1)
        ark.settings.add_toggle("custom_range", "arc_tools", "启用自定义判定范围",
            "把下面四个阈值应用到当前判定系统的 timing-window override 接口；关闭则恢复 Arcaea 默认", {"关闭", "开启"}, 0)
    end
    if ark.settings.add_slider then
        ark.settings.add_slider("speed", "arc_tools", "谱面播放速度",
            "0.25x–2.00x；修改 Gameplay 时钟并同步音频（实际可用倍率以上限为准）", 0.25, 2.0, 1.0)
        ark.settings.add_slider("max_pure", "arc_tools", "MAX PURE ±ms",
            "默认 25ms，例如改成 40ms 即把 MAX PURE 拓宽到 ±40ms", 5, 80, 25)
        ark.settings.add_slider("pure", "arc_tools", "PURE ±ms",
            "默认 50ms；会约束为大于 MAX PURE", 6, 120, 50)
        ark.settings.add_slider("far", "arc_tools", "FAR ±ms",
            "默认 100ms；会约束为大于 PURE", 7, 180, 100)
        ark.settings.add_slider("lost", "arc_tools", "LOST ±ms",
            "默认 120ms；会约束为大于 FAR", 8, 250, 120)
    end
    if ark.settings.on_change then
        for _, key in ipairs({"autoplay", "pitch_preserve", "speed", "custom_range", "max_pure", "pure", "far", "lost"}) do
            ark.settings.on_change(key, function(_, value)
                if not in_game() then return end
                apply_now()
                if ark.settings and ark.settings.refresh then pcall(ark.settings.refresh) end
            end)
        end
    end
end

ark.events.on_scene_enter(function(scene_name)
    if scene_name == "GameScene" then
        game_seen = true
        pending_game_apply = true
    end
end)

ark.events.on_scene_exit(function(scene_name)
    if scene_name == "GameScene" then
        game_seen = false
        pending_game_apply = false
        reset_gameplay_mods()
    end
end)

ark.events.on_frame(function()
    if pending_game_apply and in_game() then
        if apply_now() then pending_game_apply = false end
    end
end)

ark.log("info", "Arc Tools in-game helper loaded (autoplay / speed / custom range settings)")
