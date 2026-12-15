-- =============================================================================
-- importer/songlist_repair.lua — High-compatibility tolerant JSON parser,
-- structural salvager for broken/incomplete songlist & packlist files,
-- Arcaea 7.x packlist section fixer, AFF metadata inferrer & minimum validator.
-- =============================================================================

local utils = require("core.utils")
local theme = require("core.theme")

local M = {}

local SECTION_ALIASES = {
    arcaea = "arcaea",
    free = "arcaea",
    custom = "arcaea",
    fanmade = "arcaea",
    default = "arcaea",
    base = "arcaea",
    mainstory = "mainstory",
    main = "mainstory",
    story = "mainstory",
    mainstory2 = "mainstory2",
    main2 = "mainstory2",
    story2 = "mainstory2",
    sidestory = "sidestory",
    side = "sidestory",
    collab = "collab",
    collaboration = "collab",
    variety = "variety",
    extend = "variety",
    memory = "variety",
    single = "variety",
    archive = "variety",
}

-- Strip UTF-8 BOM, C/JS comments (safely skipping quoted strings), and trailing commas
function M.clean_json_text(raw)
    if type(raw) ~= "string" then return "" end
    local s = raw
    if s:sub(1, 3) == "\239\187\191" then
        s = s:sub(4)
    end
    -- Strip comments while respecting string literals
    local out = {}
    local i, n = 1, #s
    local in_str = false
    local step_cnt = 0
    while i <= n do
        step_cnt = step_cnt + 1
        if step_cnt % 2048 == 0 then utils.yield_checkpoint() end
        local ch = s:sub(i, i)
        local nxt = (i < n) and s:sub(i + 1, i + 1) or ""
        if in_str then
            out[#out + 1] = ch
            if ch == "\\" and i < n then
                out[#out + 1] = nxt
                i = i + 2
            else
                if ch == '"' then in_str = false end
                i = i + 1
            end
        elseif ch == '"' then
            in_str = true
            out[#out + 1] = ch
            i = i + 1
        elseif ch == "/" and nxt == "/" then
            i = i + 2
            while i <= n and s:sub(i, i) ~= "\n" do i = i + 1 end
        elseif ch == "/" and nxt == "*" then
            i = i + 2
            while i < n and not (s:sub(i, i) == "*" and s:sub(i + 1, i + 1) == "/") do
                i = i + 1
            end
            i = i + 2
        else
            out[#out + 1] = ch
            i = i + 1
        end
    end
    local cleaned = table.concat(out)
    -- Remove trailing commas before closing } or ]
    cleaned = cleaned:gsub(",%s*([}%]])", "%1")
    return utils.trim(cleaned)
end

-- Extract a balanced JSON object/array slice or salvage key-value pairs from broken JSON
local function salvage_kv_object(text)
    local obj = {}
    local found_any = false

    local function grab_str(key)
        local v = text:match('"' .. key .. '"%s*:%s*"([^"\r\n]*)"')
        if v and v ~= "" then
            found_any = true
            return v
        end
        return nil
    end

    local function grab_num(key)
        local v = text:match('"' .. key .. '"%s*:%s*(%-?%d+%.?%d*)')
        if v then
            found_any = true
            return tonumber(v)
        end
        return nil
    end

    local id = grab_str("id")
    if id then obj.id = id end
    local set_id = grab_str("set")
    if set_id then obj.set = set_id end
    local artist = grab_str("artist")
    if artist then obj.artist = artist end
    local bpm = grab_str("bpm")
    if bpm then obj.bpm = bpm end
    local bpm_base = grab_num("bpm_base")
    if bpm_base then obj.bpm_base = bpm_base end
    local side = grab_num("side")
    if side then obj.side = math.floor(side) end
    local bg = grab_str("bg")
    if bg then obj.bg = bg end
    local ap = grab_num("audioPreview")
    if ap then obj.audioPreview = math.floor(ap) end
    local ape = grab_num("audioPreviewEnd")
    if ape then obj.audioPreviewEnd = math.floor(ape) end
    local sec = grab_str("section")
    if sec then obj.section = sec end

    -- Salvage localized blocks (title_localized / name_localized / description_localized)
    for _, loc_key in ipairs({ "title_localized", "name_localized", "description_localized" }) do
        local block = text:match('"' .. loc_key .. '"%s*:%s*(%b{})')
        if block then
            local loc = {}
            for k, v in block:gmatch('"([A-Za-z0-9_%-]+)"%s*:%s*"([^"\r\n]*)"') do
                loc[k] = v
                found_any = true
            end
            if next(loc) then obj[loc_key] = loc end
        end
    end

    -- Fallback single string title/name
    if not obj.title_localized then
        local t = grab_str("title")
        if t then obj.title_localized = { en = t } end
    end
    if not obj.name_localized then
        local nm = grab_str("name")
        if nm then obj.name_localized = { en = nm } end
    end

    -- Salvage difficulties array objects
    local dblock = text:match('"difficulties"%s*:%s*(%b[])')
    if dblock then
        local diffs = {}
        for item in dblock:gmatch("(%b{})") do
            local rc = tonumber(item:match('"ratingClass"%s*:%s*(%d+)'))
            if rc and rc >= 0 and rc <= 4 then
                local r = tonumber(item:match('"rating"%s*:%s*(%-?%d+)')) or 0
                local rp = (item:match('"ratingPlus"%s*:%s*true') ~= nil)
                local cd = item:match('"chartDesigner"%s*:%s*"([^"\r\n]*)"') or ""
                local jd = item:match('"jacketDesigner"%s*:%s*"([^"\r\n]*)"') or ""
                diffs[#diffs + 1] = {
                    ratingClass = rc,
                    rating = r,
                    ratingPlus = rp,
                    chartDesigner = cd,
                    jacketDesigner = jd,
                    jacketOverride = (item:match('"jacketOverride"%s*:%s*true') ~= nil),
                    audioOverride = (item:match('"audioOverride"%s*:%s*true') ~= nil),
                }
                found_any = true
            end
        end
        if #diffs > 0 then obj.difficulties = diffs end
    end

    return found_any and obj or nil
end

-- Tolerant parse of JSON text (supports array root, object root, single entry, or broken fragments)
-- Returns: parsed_table_or_nil, mode ("strict"|"cleaned"|"salvaged"|"failed"), note
function M.parse_tolerant(raw_text)
    if type(raw_text) ~= "string" or utils.trim(raw_text) == "" then
        return nil, "failed", "空 JSON 文本"
    end

    local strict = utils.json_decode(raw_text)
    if type(strict) == "table" then
        return strict, "strict", nil
    end

    -- Fast C-pattern cleanup for UTF-8 BOM + trailing commas before invoking byte-by-byte comment stripper
    local fast_clean = raw_text
    if fast_clean:sub(1, 3) == "\239\187\191" then fast_clean = fast_clean:sub(4) end
    fast_clean = utils.trim(fast_clean:gsub(",%s*([}%]])", "%1"))
    local fast_dec = utils.json_decode(fast_clean)
    if type(fast_dec) == "table" then
        return fast_dec, "cleaned", "已自动清理 BOM/尾部多余逗号"
    end

    local cleaned = M.clean_json_text(raw_text)
    local dec = utils.json_decode(cleaned)
    if type(dec) == "table" then
        return dec, "cleaned", "已自动清理 BOM/注释/尾部多余逗号"
    end

    -- Some fanmade single-song songlists are bare objects without outer { ... } or missing closing braces
    if cleaned:sub(1, 1) == '"' then
        local wrapped = utils.json_decode("{" .. cleaned .. "}")
        if type(wrapped) == "table" then
            return wrapped, "cleaned", "已自动补全外层花括号"
        end
    end

    -- Try extracting multiple song/pack objects from a partially corrupted list
    local salvaged_list = {}
    local list_key = cleaned:find('"packs"', 1, true) and "packs"
        or (cleaned:find('"songs"', 1, true) and "songs" or nil)

    if list_key then
        -- Extract inner objects that contain "id"
        for blk in cleaned:gmatch("(%b{})") do
            if blk:find('"id"', 1, true) and not blk:find('"' .. list_key .. '"', 1, true) then
                local item = utils.json_decode(blk) or salvage_kv_object(blk)
                if type(item) == "table" and item.id then
                    salvaged_list[#salvaged_list + 1] = item
                end
            end
        end
        if #salvaged_list > 0 then
            return { [list_key] = salvaged_list }, "salvaged", "从损坏的 " .. list_key .. " 中抢救出 " .. #salvaged_list .. " 条记录"
        end
    end

    local single = salvage_kv_object(cleaned)
    if single then
        return single, "salvaged", "JSON 语法有误，已通过容错字段提取抢救元数据"
    end

    return nil, "failed", "无法解析 JSON 结构"
end

-- Extract array of pack objects from a parsed packlist document
function M.extract_packs(parsed)
    if type(parsed) ~= "table" then return {} end
    if type(parsed.packs) == "table" then return parsed.packs end
    if parsed[1] and type(parsed[1]) == "table" then return parsed end
    if parsed.id or parsed.name_localized then return { parsed } end
    return {}
end

-- Extract array of song objects from a parsed songlist document
function M.extract_songs(parsed)
    if type(parsed) ~= "table" then return {} end
    if type(parsed.songs) == "table" then return parsed.songs end
    if parsed[1] and type(parsed[1]) == "table" then return parsed end
    if parsed.id or parsed.title_localized or parsed.difficulties then return { parsed } end
    return {}
end

-- Fix Arcaea 7.x packlist section & required fields
function M.repair_pack_entry(raw_pack, opts)
    opts = opts or {}
    local default_section = opts.default_section or "arcaea"
    if not theme.VALID_SECTIONS[default_section] then default_section = "arcaea" end
    local official_pack_ids = opts.official_pack_ids or {}
    local notes = {}

    local p = type(raw_pack) == "table" and utils.deep_copy(raw_pack) or {}
    local orig_id = tostring(p.id or "")
    local pid = utils.sanitize_id(orig_id ~= "" and orig_id or opts.fallback_name or "pack", "pack")

    if orig_id ~= "" and pid ~= orig_id then
        notes[#notes + 1] = "曲包 ID 已规范化: " .. orig_id .. " -> " .. pid
    end
    if official_pack_ids[pid] or pid == "base" or pid == "single" or pid == "favorite" then
        local renamed = "custom_" .. pid
        notes[#notes + 1] = "曲包 ID 与官方冲突，自动重命名: " .. pid .. " -> " .. renamed
        pid = renamed
    end
    p.id = pid

    -- Fix section (Arcaea 7.x valid enum: arcaea | mainstory | mainstory2 | sidestory | collab | variety)
    local raw_sec = utils.lower_ascii(utils.trim(tostring(p.section or "")))
    local mapped = SECTION_ALIASES[raw_sec]
    if not mapped or not theme.VALID_SECTIONS[mapped] then
        if raw_sec ~= "" then
            notes[#notes + 1] = "修正非法 section '" .. raw_sec .. "' -> '" .. default_section .. "'"
        else
            notes[#notes + 1] = "补全缺失 section -> '" .. default_section .. "'"
        end
        p.section = default_section
    elseif mapped ~= raw_sec then
        notes[#notes + 1] = "映射兼容 section '" .. raw_sec .. "' -> '" .. mapped .. "'"
        p.section = mapped
    else
        p.section = mapped
    end

    if type(p.name_localized) ~= "table" then
        p.name_localized = { en = tostring(p.name or opts.fallback_name or pid) }
        notes[#notes + 1] = "补全 name_localized"
    end
    if not p.name_localized.en or utils.trim(p.name_localized.en) == "" then
        p.name_localized.en = utils.pick_localized(p.name_localized, opts.fallback_name or pid)
    end

    if type(p.description_localized) ~= "table" then
        p.description_localized = { en = "Imported via Chart Studio" }
    elseif not p.description_localized.en or p.description_localized.en == "" then
        p.description_localized.en = utils.pick_localized(p.description_localized, "Imported via Chart Studio")
    end

    if p.plus_character == nil then p.plus_character = -1 end
    if p.custom_banner == nil then p.custom_banner = true end
    -- Strip dangerous/dangling pack_parent pointing to nonexistent packs unless preserved by caller
    if type(p.pack_parent) == "string" and p.pack_parent == pid then
        p.pack_parent = nil
    end

    return {
        original_id = orig_id,
        id = pid,
        pack_obj = p,
        notes = notes,
    }
end

-- Inspect AFF content quickly to infer BPM, audio offset, and rough difficulty rating
function M.infer_from_aff(aff_text)
    if type(aff_text) ~= "string" or aff_text == "" then return {} end
    -- Bound scan size so massive storyboard / SC charts never stall or hit Lua instruction budget
    local sample = (#aff_text > 196608) and aff_text:sub(1, 196608) or aff_text
    local bpm_first, bpm_min, bpm_max = nil, nil, nil
    local notes_cnt, max_t = 0, 0
    local line_cnt = 0
    for line in sample:gmatch("[^\r\n]+") do
        line_cnt = line_cnt + 1
        if line_cnt % 256 == 0 then utils.yield_checkpoint() end
        if line_cnt > 4500 then break end
        local t = line:match("^%s*(.-)%s*$")
        if t:sub(1, 6) == "timing" and t:sub(1, 11) ~= "timinggroup" then
            local _, bs = t:match("^timing%((%-?%d+)%s*,%s*(%-?%d+%.?%d*)")
            local bv = tonumber(bs)
            if bv and math.abs(bv) > 0 then
                local ab = math.abs(bv)
                if not bpm_first then bpm_first = ab end
                if not bpm_min or ab < bpm_min then bpm_min = ab end
                if not bpm_max or ab > bpm_max then bpm_max = ab end
            end
        elseif t:sub(1, 1) == "(" then
            local ms = tonumber(t:match("^%((%d+)"))
            if ms then
                notes_cnt = notes_cnt + 1
                if ms > max_t then max_t = ms end
            end
        elseif t:sub(1, 4) == "hold" or t:sub(1, 3) == "arc" then
            local ms1, ms2 = t:match("%((%d+)%s*,%s*(%d+)")
            ms1, ms2 = tonumber(ms1), tonumber(ms2)
            if ms1 then
                notes_cnt = notes_cnt + 1
                if ms2 and ms2 > max_t then max_t = ms2 end
            end
        end
    end

    local dur_sec = math.max(10.0, max_t / 1000.0)
    local nps = notes_cnt / dur_sec
    local est_rating = utils.clamp(math.floor(nps * 1.45 + 3.0), 1, 11)
    local bpm_str
    if bpm_min and bpm_max then
        if math.abs(bpm_max - bpm_min) < 0.5 then
            bpm_str = tostring(math.floor(bpm_first + 0.5))
        else
            bpm_str = string.format("%d-%d", math.floor(bpm_min + 0.5), math.floor(bpm_max + 0.5))
        end
    end
    return {
        bpm = bpm_str,
        bpm_base = bpm_first,
        est_rating = est_rating,
        notes_cnt = notes_cnt,
        duration_ms = max_t,
    }
end

-- Repair & validate a song candidate combining songlist metadata + discovered folder files + AFF hints.
-- Returns: { ok_min_playable, song_id, pack_id, song_obj, rating_class, declared_class_mask,
--            missing_required, repair_notes, warnings }
function M.repair_and_validate_song(raw_song, assets, opts)
    opts = opts or {}
    assets = assets or {}
    local official_song_ids = opts.official_song_ids or {}
    local pack_id_remap = opts.pack_id_remap or {}
    local default_pack_id = opts.default_pack_id or "chart_studio_custom"
    local folder_name = opts.folder_name or "custom_song"
    local aff_hints = opts.aff_hints or {} -- map rc -> infer_from_aff result

    local missing_required = {}
    local repair_notes = {}
    local warnings = {}

    local obj = type(raw_song) == "table" and utils.deep_copy(raw_song) or {}

    -- 1. Check minimum playable media requirements: at least 1 AFF + at least 1 OGG audio
    local aff_map = assets.aff_files or {}
    local has_aff = false
    local first_rc = nil
    local mask = 0
    for rc = 0, 4 do
        if aff_map[rc] and aff_map[rc] ~= "" then
            has_aff = true
            mask = mask | (1 << rc)
            if first_rc == nil then first_rc = rc end
        end
    end
    if not has_aff then
        missing_required[#missing_required + 1] = "缺少谱面文件 (*.aff)"
    end

    local has_audio = (assets.audio_file and assets.audio_file ~= "")
    if not has_audio and type(assets.audio_files) == "table" then
        for _, v in pairs(assets.audio_files) do
            if v and v ~= "" then has_audio = true break end
        end
    end
    if not has_audio then
        missing_required[#missing_required + 1] = "缺少音频文件 (base.ogg / *.ogg)"
    end

    -- 2. Resolve safe unique non-official song_id
    local orig_id = tostring(obj.id or "")
    local sid = utils.sanitize_id(orig_id ~= "" and orig_id or folder_name, "song")
    if orig_id == "" then
        repair_notes[#repair_notes + 1] = "缺少 song_id，已从目录名推断: " .. sid
    elseif orig_id ~= sid then
        repair_notes[#repair_notes + 1] = "song_id 已规范化: " .. orig_id .. " -> " .. sid
    end
    if official_song_ids[sid] then
        local renamed = "cs_" .. sid
        repair_notes[#repair_notes + 1] = "song_id 与官方曲目冲突，已自动隔离: " .. sid .. " -> " .. renamed
        sid = renamed
    end
    obj.id = sid

    -- 3. Resolve target pack_id (honoring packlist remap & diagnosing missing/arcaea sets!)
    local raw_set = tostring(obj.set or opts.pack_id or "")
    local low_set = utils.lower_ascii(raw_set)
    local is_official_or_arcaea = (low_set == "arcaea" or low_set == "base" or low_set == "single" or low_set == "favorite")
        or (opts.official_pack_ids and opts.official_pack_ids[raw_set] == true)
    local existing_custom = opts.existing_custom_pack_ids or {}
    local target_pack = pack_id_remap[raw_set] or (raw_set ~= "" and raw_set) or default_pack_id
    local set_status = "existing"
    if raw_set == "" then
        target_pack = default_pack_id
        set_status = "unset"
    elseif pack_id_remap[raw_set] then
        target_pack = pack_id_remap[raw_set]
        set_status = "planned_packlist"
    elseif is_official_or_arcaea then
        target_pack = default_pack_id
        set_status = "official_or_arcaea"
        repair_notes[#repair_notes + 1] = "songlist 指向官方/Arcaea 曲包 (" .. raw_set .. ")，默认归入自制包（可在导入确认中改选目标曲包）"
    elseif existing_custom[raw_set] then
        target_pack = raw_set
        set_status = "existing"
    else
        set_status = "missing"
        repair_notes[#repair_notes + 1] = "songlist 指定的曲包 '" .. raw_set .. "' 当前不存在，可选择现有曲包或自动创建"
    end
    obj.set = target_pack

    -- 4. Title & Artist repair
    if type(obj.title_localized) ~= "table" or utils.pick_localized(obj.title_localized, "") == "" then
        local inferred_title = utils.trim(folder_name:gsub("_", " "))
        if inferred_title == "" then inferred_title = sid end
        obj.title_localized = { en = inferred_title }
        repair_notes[#repair_notes + 1] = "缺少曲名，已自动补全: " .. inferred_title
    elseif not obj.title_localized.en or obj.title_localized.en == "" then
        obj.title_localized.en = utils.pick_localized(obj.title_localized, sid)
    end

    if type(obj.artist) ~= "string" or utils.trim(obj.artist) == "" then
        obj.artist = "Unknown Artist"
        repair_notes[#repair_notes + 1] = "缺少曲师，已设为 Unknown Artist"
    end

    -- 5. BPM repair from AFF timing()
    local hint_any = aff_hints[2] or aff_hints[3] or aff_hints[4] or aff_hints[1] or aff_hints[0] or {}
    local bpm_base = tonumber(obj.bpm_base)
    if not bpm_base or bpm_base <= 0 then
        local from_str = tonumber(tostring(obj.bpm or ""):match("(%d+%.?%d*)"))
        bpm_base = from_str or hint_any.bpm_base or 120
        obj.bpm_base = bpm_base
        repair_notes[#repair_notes + 1] = "补全 bpm_base = " .. tostring(math.floor(bpm_base + 0.5))
    end
    if type(obj.bpm) ~= "string" or utils.trim(obj.bpm) == "" then
        obj.bpm = hint_any.bpm or tostring(math.floor(bpm_base + 0.5))
        repair_notes[#repair_notes + 1] = "补全 bpm = " .. obj.bpm
    end

    -- 6. Side, BG, audioPreview, date, version + auto-unlock flags (matching ark.custom_importer for instant BYD play!)
    obj.idx = nil
    obj.deleted = nil
    obj.purchase = ""
    local side = tonumber(obj.side)
    if side == nil or side < 0 or side > 7 then
        obj.side = 0
    else
        obj.side = math.floor(side)
    end
    if type(obj.bg) ~= "string" or obj.bg == "" then
        obj.bg = (obj.side == 1) and "base_conflict" or "base_light"
    end
    local ap = tonumber(obj.audioPreview) or 0
    local ape = tonumber(obj.audioPreviewEnd) or 0
    if ape <= ap then
        local dur = hint_any.duration_ms or 120000
        ap = math.min(math.floor(dur * 0.25), 30000)
        ape = math.min(dur, ap + 25000)
    end
    obj.audioPreview = math.max(0, math.floor(ap))
    obj.audioPreviewEnd = math.max(obj.audioPreview + 5000, math.floor(ape))
    if not tonumber(obj.date) then obj.date = os and os.time and os.time() or 1700000000 end
    if type(obj.version) ~= "string" or obj.version == "" then obj.version = "Studio" end
    obj.remote_dl = false
    obj.world_unlock = false
    obj.byd_local_unlock = true

    -- 7. Difficulties reconciliation: ensure every present .aff has a difficulty entry & vice versa
    local existing_by_rc = {}
    if type(obj.difficulties) == "table" then
        for _, d in ipairs(obj.difficulties) do
            if type(d) == "table" then
                local rc = tonumber(d.ratingClass ~= nil and d.ratingClass or d.rating_class)
                if rc and rc >= 0 and rc <= 4 then
                    existing_by_rc[rc] = d
                end
            end
        end
    end

    local repaired_diffs = {}
    local preferred_rc = (aff_map[2] and 2) or (aff_map[3] and 3) or (aff_map[4] and 4) or first_rc or 2
    -- Arcaea expects difficulties 0, 1, 2 to exist (or at least every playable class); populate 0..2 + any 3/4 present
    for rc = 0, 4 do
        local has_this_aff = (aff_map[rc] ~= nil and aff_map[rc] ~= "")
        local ed = existing_by_rc[rc]
        if has_this_aff or rc <= 2 then
            local hint = aff_hints[rc] or {}
            local rating = ed and tonumber(ed.rating) or 0
            local rating_plus = (ed and (ed.ratingPlus == true or ed.rating_plus == true)) or false
            if not has_this_aff then
                -- Match ark.custom_importer: mark missing PST/PRS/FTR slots as -1 so BYD-only charts
                -- (like Gray Heaven BYD 12) launch directly into BYD without bogus empty difficulties!
                rating = -1
                rating_plus = false
            elseif rating <= 0 then
                rating = hint.est_rating or (rc == 0 and 3 or (rc == 1 and 6 or 9))
                repair_notes[#repair_notes + 1] = string.format("估算 %s 定级 = %d", theme.DIFF_NAMES[rc], rating)
            else
                rating = math.floor(rating)
            end
            local d_entry = {
                ratingClass = rc,
                chartDesigner = (ed and tostring(ed.chartDesigner or ed.chart_designer or "")) or "",
                jacketDesigner = (ed and tostring(ed.jacketDesigner or ed.jacket_designer or "")) or "",
                rating = rating,
                ratingPlus = rating_plus,
                world_unlock = false,
                hidden_until = "",
            }
            if ed and tonumber(ed.ratingClassAlias or ed.rating_class_alias) then
                d_entry.ratingClassAlias = math.floor(tonumber(ed.ratingClassAlias or ed.rating_class_alias))
            end
            if ed and (ed.jacketOverride or ed.jacket_override) then d_entry.jacketOverride = true end
            if ed and (ed.audioOverride or ed.audio_override) then d_entry.audioOverride = true end
            if ed and type(ed.bg) == "string" and ed.bg ~= "" then d_entry.bg = ed.bg end
            if ed and type(ed.title_localized) == "table" then d_entry.title_localized = ed.title_localized end
            if ed and type(ed.artist) == "string" and ed.artist ~= "" then d_entry.artist = ed.artist end
            if ed and type(ed.bpm) == "string" and ed.bpm ~= "" then d_entry.bpm = ed.bpm end
            repaired_diffs[#repaired_diffs + 1] = d_entry
        end
    end
    obj.difficulties = repaired_diffs

    if not assets.jacket_file or assets.jacket_file == "" then
        warnings[#warnings + 1] = "缺少曲绘图片，将自动生成占位曲绘"
    end

    return {
        ok_min_playable = (#missing_required == 0),
        song_id = sid,
        original_id = orig_id,
        pack_id = target_pack,
        raw_set = raw_set,
        set_status = set_status,
        song_obj = obj,
        rating_class = preferred_rc,
        declared_class_mask = mask,
        missing_required = missing_required,
        repair_notes = repair_notes,
        warnings = warnings,
    }
end

return M
