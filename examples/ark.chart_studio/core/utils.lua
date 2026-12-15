-- =============================================================================
-- core/utils.lua — UTF-8 text helpers, Safe-Area responsive layout, path/ID
-- sanitizers, formatting, and frame-budget cooperative task scheduler.
-- =============================================================================

local M = {}

local floor = math.floor
local max = math.max
local min = math.min

function M.clamp(v, lo, hi)
    if v < lo then return lo end
    if v > hi then return hi end
    return v
end

function M.trim(s)
    if type(s) ~= "string" then return "" end
    return (s:gsub("^%s+", ""):gsub("%s+$", ""))
end

function M.lower_ascii(s)
    if type(s) ~= "string" then return "" end
    return string.lower(s)
end

-- Normalize slashes to forward slashes and strip trailing slash (unless root)
function M.norm_path(p)
    if type(p) ~= "string" then return "" end
    local s = p:gsub("\\", "/"):gsub("/+", "/")
    if #s > 1 and s:sub(-1) == "/" then
        s = s:sub(1, -2)
    end
    return s
end

function M.join_path(a, b)
    a = M.norm_path(a)
    b = M.norm_path(b)
    if a == "" then return b end
    if b == "" then return a end
    if b:sub(1, 1) == "/" then b = b:sub(2) end
    return a .. "/" .. b
end

function M.basename(p)
    p = M.norm_path(p)
    local name = p:match("([^/]+)$")
    return name or p
end

function M.dirname(p)
    p = M.norm_path(p)
    local dir = p:match("^(.*)/[^/]+$")
    return dir or ""
end

function M.ext_lower(p)
    local b = M.basename(p)
    local ext = b:match("%.([^%.]+)$")
    return ext and string.lower(ext) or ""
end

function M.strip_ext(p)
    local b = M.basename(p)
    return (b:gsub("%.[^%.]+$", ""))
end

-- Sanitize arbitrary folder/title strings into safe Arcaea/ArkModLoader IDs
function M.sanitize_id(raw, prefix)
    prefix = prefix or "custom"
    local s = tostring(raw or "")
    s = s:lower():gsub("[^a-z0-9_%-]+", "_"):gsub("^_+", ""):gsub("_+$", ""):gsub("_+", "_")
    if s == "" or #s < 2 then
        local h = 5381
        for i = 1, #tostring(raw or "") do
            h = (h * 33 + string.byte(tostring(raw), i)) % 2147483647
        end
        s = string.format("%s_%08x", prefix, h)
    end
    if not s:match("^[a-z0-9]") then
        s = prefix .. "_" .. s
    end
    if #s > 56 then
        s = s:sub(1, 56):gsub("_+$", "")
    end
    return s
end

-- Deterministic hash string for deduping & unique staging folders
function M.hash_str(s)
    s = tostring(s or "")
    local h1, h2 = 5381, 2166136261
    for i = 1, #s do
        local b = string.byte(s, i)
        h1 = (h1 * 33 + b) % 4294967296
        h2 = ((h2 ~ b) * 16777619) % 4294967296
    end
    return string.format("%08x%08x", h1, h2)
end

-- UTF-8 character byte length & visual display units (CJK = 2, ASCII = 1)
local function utf8_char_len(b)
    if b < 0x80 then return 1
    elseif b < 0xE0 then return 2
    elseif b < 0xF0 then return 3
    else return 4 end
end

function M.utf8_units(s)
    if type(s) ~= "string" then return 0 end
    local i, n, units = 1, #s, 0
    while i <= n do
        local b = string.byte(s, i)
        local cl = utf8_char_len(b)
        units = units + (cl >= 3 and 1.9 or 1.0)
        i = i + cl
    end
    return units
end

function M.utf8_truncate(s, max_units)
    if type(s) ~= "string" then return "" end
    if not max_units or max_units <= 2 then return s end
    if M.utf8_units(s) <= max_units then return s end
    local i, n, units = 1, #s, 0
    local limit = max_units - 2.0
    local cut = 0
    while i <= n do
        local b = string.byte(s, i)
        local cl = utf8_char_len(b)
        local w = (cl >= 3) and 1.9 or 1.0
        if units + w > limit then break end
        units = units + w
        cut = i + cl - 1
        i = i + cl
    end
    if cut <= 0 then return "..." end
    return s:sub(1, cut) .. ".."
end

-- Estimate label pixel width at given font_scale (L2-Semibold ~14px per ASCII unit at scale 1.0)
function M.truncate_px(s, max_px, font_scale)
    if not max_px or max_px <= 0 then return tostring(s or "") end
    local unit_px = 13.5 * (font_scale or 0.72)
    if unit_px <= 0 then return tostring(s or "") end
    return M.utf8_truncate(tostring(s or ""), max(3, floor(max_px / unit_px)))
end

function M.deep_copy(v, seen)
    if type(v) ~= "table" then return v end
    seen = seen or {}
    if seen[v] then return seen[v] end
    local out = {}
    seen[v] = out
    for k, val in pairs(v) do
        out[M.deep_copy(k, seen)] = M.deep_copy(val, seen)
    end
    return out
end

function M.shallow_copy(t)
    if type(t) ~= "table" then return {} end
    local out = {}
    for k, v in pairs(t) do out[k] = v end
    return out
end

function M.json_encode(tbl)
    if not ark or not ark.json or not ark.json.encode then return nil end
    local ok, res = pcall(ark.json.encode, tbl)
    return ok and res or nil
end

function M.json_decode(str)
    if type(str) ~= "string" or str == "" then return nil end
    if not ark or not ark.json or not ark.json.decode then return nil end
    local ok, res = pcall(ark.json.decode, str)
    return ok and res or nil
end

function M.pick_localized(tbl, fallback)
    if type(tbl) == "string" and tbl ~= "" then return tbl end
    if type(tbl) ~= "table" then return fallback or "" end
    local prefs = { "zh-Hans", "zh_CN", "zh-CN", "zh-Hant", "en", "ja", "ko" }
    for _, lang in ipairs(prefs) do
        local v = tbl[lang]
        if type(v) == "string" and v ~= "" then return v end
    end
    for _, v in pairs(tbl) do
        if type(v) == "string" and v ~= "" then return v end
    end
    return fallback or ""
end

function M.format_score(score)
    score = floor(tonumber(score) or 0)
    if score <= 0 then return "--------" end
    local s = string.format("%08d", score)
    return s:sub(1, 2) .. "'" .. s:sub(3, 5) .. "'" .. s:sub(6, 8)
end

function M.format_duration(ms)
    local sec = max(0, floor((tonumber(ms) or 0) / 1000))
    return string.format("%d:%02d", floor(sec / 60), sec % 60)
end

function M.format_rating(rating, rating_plus)
    local r = tonumber(rating) or 0
    if r <= 0 then return "?" end
    return tostring(r) .. (rating_plus and "+" or "")
end

-- Monotonic millisecond clock driven by on_frame(dt).
-- Necessary because the Lua sandbox strips `os.clock`, which would otherwise freeze timers at 0!
local mono_clock_ms = 1000.0
local mono_clock_ticked = false

function M.tick_clock(dt)
    local step = tonumber(dt)
    if not step or step <= 0 or step > 0.5 then
        step = 0.016
    end
    mono_clock_ms = mono_clock_ms + step * 1000.0
    mono_clock_ticked = true
    return floor(mono_clock_ms)
end

function M.now_ms()
    if mono_clock_ticked then
        return floor(mono_clock_ms)
    end
    if os and os.clock then
        return 1000 + floor(os.clock() * 1000)
    end
    return floor(mono_clock_ms)
end

-- Safe-Area adaptive layout solver (handles 16:9, 21:9 notched phones, 4:3 iPads, desktop)
function M.compute_layout(vis_w, vis_h, insets, compact, vis_ox, vis_oy)
    vis_ox = tonumber(vis_ox) or 0
    vis_oy = tonumber(vis_oy) or 0
    vis_w = (vis_w and vis_w > 100) and vis_w or 1280
    vis_h = (vis_h and vis_h > 100) and vis_h or 720
    insets = insets or {}
    local pad_l = max(12, tonumber(insets.left) or 0)
    local pad_r = max(12, tonumber(insets.right) or 0)
    local pad_t = max(10, tonumber(insets.top) or 0)
    local pad_b = max(10, tonumber(insets.bottom) or 0)

    local safe_x = vis_ox + pad_l
    local safe_y = vis_oy + pad_b
    local safe_w = max(320, vis_w - pad_l - pad_r)
    local safe_h = max(240, vis_h - pad_t - pad_b)

    local aspect = safe_w / safe_h
    local tier = "desktop"
    if safe_w < 780 or aspect < 1.25 then
        tier = "phone"
    elseif safe_w < 1020 or aspect < 1.55 then
        tier = "tablet"
    end

    local top_h = (tier == "phone") and 54 or 58
    local dock_h = (tier == "phone") and 50 or 54
    local gap = (tier == "phone") and 8 or 12
    local body_y = safe_y + dock_h + gap
    local body_h = max(180, safe_h - top_h - dock_h - gap * 2)

    local pack_rect, song_rect, detail_rect
    if tier == "phone" then
        -- Two-column / tabbed mode on narrow screens: left (list) 54%, right (detail) 46%
        local left_w = floor((safe_w - gap) * 0.54)
        local right_w = safe_w - gap - left_w
        pack_rect = { x = safe_x, y = body_y, w = left_w, h = body_h }
        song_rect = { x = safe_x, y = body_y, w = left_w, h = body_h }
        detail_rect = { x = safe_x + left_w + gap, y = body_y, w = right_w, h = body_h }
    elseif tier == "tablet" then
        local pw = floor((safe_w - gap * 2) * 0.25)
        local sw = floor((safe_w - gap * 2) * 0.39)
        local dw = safe_w - gap * 2 - pw - sw
        pack_rect = { x = safe_x, y = body_y, w = pw, h = body_h }
        song_rect = { x = safe_x + pw + gap, y = body_y, w = sw, h = body_h }
        detail_rect = { x = safe_x + pw + sw + gap * 2, y = body_y, w = dw, h = body_h }
    else
        local pw = floor(M.clamp(safe_w * 0.23, 240, 320))
        local dw = floor(M.clamp(safe_w * 0.33, 330, 440))
        local sw = max(260, safe_w - gap * 2 - pw - dw)
        pack_rect = { x = safe_x, y = body_y, w = pw, h = body_h }
        song_rect = { x = safe_x + pw + gap, y = body_y, w = sw, h = body_h }
        detail_rect = { x = safe_x + pw + sw + gap * 2, y = body_y, w = dw, h = body_h }
    end

    local scale_k = M.clamp(safe_h / 720.0, 0.78, 1.15)
    local row_h_pack = floor((compact and 54 or 64) * scale_k)
    local row_h_song = floor((compact and 58 or 70) * scale_k)

    return {
        vis_ox = vis_ox,
        vis_oy = vis_oy,
        vis_w = vis_w,
        vis_h = vis_h,
        tier = tier,
        scale = scale_k,
        gap = gap,
        safe = { x = safe_x, y = safe_y, w = safe_w, h = safe_h },
        top = { x = safe_x, y = safe_y + safe_h - top_h, w = safe_w, h = top_h },
        dock = { x = safe_x, y = safe_y, w = safe_w, h = dock_h },
        pack = pack_rect,
        song = song_rect,
        detail = detail_rect,
        row_h_pack = row_h_pack,
        row_h_song = row_h_song,
    }
end

function M.yield_checkpoint()
    if coroutine and coroutine.isyieldable and coroutine.isyieldable() then
        coroutine.yield()
    end
end

-- =============================================================================
-- Cooperative FrameQueue: executes chunked coroutine work within frame budget
-- so heavy import scans / AFF inference / index rebuilds NEVER hit Lua watchdog.
-- =============================================================================
function M.new_frame_queue(budget_ms)
    local q = {
        items = {},
        head = 1,
        tail = 0,
        budget_sec = (budget_ms or 1.2) / 1000.0,
    }

    function q:push(fn, label, on_error)
        self.tail = self.tail + 1
        self.items[self.tail] = { fn = fn, label = label or "task", co = nil, on_error = on_error }
    end

    function q:clear()
        self.items = {}
        self.head = 1
        self.tail = 0
    end

    function q:pending()
        return max(0, self.tail - self.head + 1)
    end

    function q:step(max_tasks)
        max_tasks = max_tasks or 4
        if self.head > self.tail then return 0 end
        local t0 = os and os.clock and os.clock() or 0
        local ran = 0
        while self.head <= self.tail and ran < max_tasks do
            local job = self.items[self.head]
            if not job or not job.fn then
                self.items[self.head] = nil
                self.head = self.head + 1
                if self.head > self.tail then self.head = 1; self.tail = 0 end
            else
                if not job.co then
                    job.co = coroutine.create(job.fn)
                end
                local ok, err = coroutine.resume(job.co)
                ran = ran + 1
                if not ok then
                    if ark and ark.log then
                        ark.log("[ChartStudio] FrameQueue error (" .. tostring(job.label) .. "): " .. tostring(err))
                    end
                    if type(job.on_error) == "function" then
                        pcall(job.on_error, err)
                    end
                    self.items[self.head] = nil
                    self.head = self.head + 1
                    if self.head > self.tail then self.head = 1; self.tail = 0 end
                elseif coroutine.status(job.co) == "dead" then
                    self.items[self.head] = nil
                    self.head = self.head + 1
                    if self.head > self.tail then self.head = 1; self.tail = 0 end
                else
                    -- Coroutine yielded at a checkpoint: stop this frame so it resumes next frame
                    -- with a completely fresh Lua watchdog instruction budget!
                    break
                end
            end
            if t0 > 0 and (os.clock() - t0) >= self.budget_sec then
                break
            end
        end
        return ran
    end

    return q
end

return M
