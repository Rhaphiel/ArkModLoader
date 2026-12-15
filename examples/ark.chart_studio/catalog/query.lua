-- =============================================================================
-- catalog/query.lua — Cached catalog indexer, multi-dimensional filter/sorter,
-- offline PB/lamp joiner, randomizer, and LRU-cached AFF chart telemetry engine.
-- =============================================================================

local utils = require("core.utils")
local state = require("core.state")
local store = require("catalog.store")

local M = {}

local cache = {
    rev = -999,
    mut = -999,
    packs = {},          -- array of enriched pack views
    pack_by_id = {},
    songs = {},          -- array of enriched song views
    song_by_id = {},
    songs_by_pack = {},  -- pack_id -> array of songs
    pb_by_key = {},      -- "song_id:diff" -> { score, lamp, grade, clear_type }
    pb_loaded = false,
    pb_bulk_loaded = false,
}

-- LRU cache for AFF chart telemetry (max 48 charts to stay lean on RAM)
local aff_cache = {}
local aff_order = {}
local AFF_CACHE_MAX = 48

local LAMP_RANK = { none = 0, fail = 1, clear = 2, fr = 3, pm = 4 }

local function compute_grade(score)
    score = tonumber(score) or 0
    if score <= 0 then return "" end
    if score >= 9900000 then return "EX+" end
    if score >= 9800000 then return "EX" end
    if score >= 9500000 then return "AA" end
    if score >= 9200000 then return "A" end
    if score >= 8900000 then return "B" end
    if score >= 8600000 then return "C" end
    return "D"
end

local function classify_lamp(score, clear_type_or_lamp)
    score = tonumber(score) or 0
    if type(clear_type_or_lamp) == "string" and clear_type_or_lamp ~= "" then
        local s = clear_type_or_lamp:lower()
        if s == "pure_memory" or s == "pm" then return "pm" end
        if s == "full_recall" or s == "fr" then return "fr" end
        if s == "hard_clear" or s == "normal_clear" or s == "easy_clear" or s == "clear" then return "clear" end
        if s == "track_lost" or s == "fail" then return "fail" end
    end
    local ct = tonumber(clear_type_or_lamp)
    if ct ~= nil then
        if ct == 3 then return "pm" end
        if ct == 2 then return "fr" end
        if ct == 1 or ct == 4 or ct == 5 then return "clear" end
        if ct == 0 then return "fail" end
    end
    if score >= 10000000 then return "pm" end
    if score >= 8600000 then return "clear" end
    if score > 0 then return "fail" end
    return "none"
end

local function merge_pb_row(r)
    if type(r) ~= "table" then return end
    local sid = r.song_id or r.id
    local diff = tonumber(r.difficulty or r.rating_class)
    local score = tonumber(r.best_score or r.score) or 0
    if not sid or sid == "" or diff == nil or score <= 0 then return end

    local lamp = classify_lamp(score, r.best_lamp or r.clear_lamp or r.clear_type)
    local grade = tostring(r.best_grade or r.grade or "")
    if grade == "" then grade = compute_grade(score) end
    local k = tostring(sid) .. ":" .. tostring(diff)
    local prev = cache.pb_by_key[k]
    if not prev then
        cache.pb_by_key[k] = {
            score = score,
            clear_type = r.clear_type,
            grade = grade,
            lamp = lamp,
            replay_id = r.replay_id,
        }
        return
    end
    if score > prev.score then
        prev.score = score
        prev.grade = grade
        if r.replay_id then prev.replay_id = r.replay_id end
    end
    if (LAMP_RANK[lamp] or 0) > (LAMP_RANK[prev.lamp] or 0) then
        prev.lamp = lamp
        if r.clear_type ~= nil then prev.clear_type = r.clear_type end
    end
end

function M.refresh_history()
    cache.pb_by_key = {}
    cache.pb_loaded = true
    cache.pb_bulk_loaded = false
    if not ark or not ark.history then return end

    -- 1. Native Arcaea ScoreManager SQLite local scores (all vanilla + local_only custom scores)
    if ark.history.list_native_bests then
        local ok_n, nrows = pcall(ark.history.list_native_bests)
        if ok_n and type(nrows) == "table" then
            for _, r in ipairs(nrows) do merge_pb_row(r) end
        end
    end

    -- 2. ArkModLoader offline history records (merges highest score & best clear lamp)
    local ok, rows = false, nil
    if ark.history.list_bests then
        ok, rows = pcall(ark.history.list_bests)
        if ok and type(rows) == "table" then
            cache.pb_bulk_loaded = true
        end
    elseif ark.history.recent_runs then
        ok, rows = pcall(ark.history.recent_runs, 500)
    end
    if ok and type(rows) == "table" then
        for _, r in ipairs(rows) do merge_pb_row(r) end
    end
end

function M.get_pb(song_id, diff)
    if not cache.pb_loaded then M.refresh_history() end
    local k = tostring(song_id) .. ":" .. tostring(diff or 2)
    local hit = cache.pb_by_key[k]
    if hit then return hit end
    if cache.pb_bulk_loaded then return nil end
    -- On-demand lookup via ark.history.get_best if bulk list_bests was unavailable
    if ark and ark.history and ark.history.get_best then
        local ok, b = pcall(ark.history.get_best, song_id, diff or 2)
        if ok and type(b) == "table" then
            local sc = tonumber(b.best_score or b.score) or 0
            if sc > 0 then
                local g = tostring(b.best_grade or b.grade or "")
                if g == "" then g = compute_grade(sc) end
                hit = {
                    score = sc,
                    clear_type = b.clear_type,
                    grade = g,
                    lamp = classify_lamp(sc, b.best_lamp or b.clear_lamp or b.clear_type),
                    replay_id = b.replay_id,
                }
                cache.pb_by_key[k] = hit
                return hit
            end
        end
    end
    return nil
end

function M.invalidate()
    cache.rev = -999
    cache.mut = -999
    cache.pb_loaded = false
    cache.pb_bulk_loaded = false
end

local function publish_index(index)
    cache = index
end

function M.ensure_index(checkpoint)
    local cur_rev = (ark and ark.catalog and ark.catalog.get_revision and ark.catalog.get_revision()) or 0
    local cur_mut = store.mutation_counter
    if cache.rev == cur_rev and cache.mut == cur_mut then
        return cache
    end

    -- Publish only a complete index. Frame callbacks may query while we yield.
    local cache = {
        rev = cur_rev, mut = cur_mut, packs = {}, pack_by_id = {},
        songs = {}, song_by_id = {}, songs_by_pack = {},
        pb_by_key = cache.pb_by_key, pb_loaded = cache.pb_loaded,
        pb_bulk_loaded = cache.pb_bulk_loaded,
    }

    local hidden_set = {}
    if ark and ark.catalog and ark.catalog.list_hidden_packs then
        local ok, hlist = pcall(ark.catalog.list_hidden_packs)
        if ok and type(hlist) == "table" then
            for _, pid in ipairs(hlist) do hidden_set[pid] = true end
        end
    end
    for pid, v in pairs(state.data.hidden_official_packs) do
        if v then hidden_set[pid] = true end
    end

    local raw_songs = (ark and ark.catalog and ark.catalog.list_songs and ark.catalog.list_songs()) or {}
    for i, s in ipairs(raw_songs) do
        if checkpoint and i % 32 == 0 then checkpoint() end
        local id = tostring(s.id or "")
        if id ~= "" then
            local title = utils.pick_localized(s.title_localized, id)
            local artist = tostring(s.artist or "")
            local pack_id = tostring(s.pack_id or s.set or "")
            local is_custom = (s.is_custom == true) or (state.data.songs[id] ~= nil)
            local diffs_by_rc = {}
            local max_rating = 0
            local min_rating = 99
            local designer_blob = ""
            if type(s.difficulties) == "table" then
                for _, d in ipairs(s.difficulties) do
                    local rc = tonumber(d.rating_class)
                    local r = tonumber(d.rating) or 0
                    -- Skip sentinel missing difficulties (rating < 0, e.g. BYD-only custom charts)
                    if rc ~= nil and r >= 0 then
                        diffs_by_rc[rc] = d
                        if r > 0 then
                            if r > max_rating then max_rating = r end
                            if r < min_rating then min_rating = r end
                        end
                        if d.chart_designer and d.chart_designer ~= "" then
                            designer_blob = designer_blob .. " " .. d.chart_designer
                        end
                        if d.jacket_designer and d.jacket_designer ~= "" then
                            designer_blob = designer_blob .. " " .. d.jacket_designer
                        end
                    end
                end
            end
            if min_rating == 99 then min_rating = 0 end

            -- Build lowercase search haystack covering all localized titles, artist, id, designers, tags
            local parts = { id, title, artist, pack_id, tostring(s.bpm or ""), designer_blob }
            if type(s.title_localized) == "table" then
                for _, v in pairs(s.title_localized) do
                    if type(v) == "string" then parts[#parts + 1] = v end
                end
            end
            local stags = state.data.tags[id]
            if type(stags) == "table" then
                for _, tg in ipairs(stags) do parts[#parts + 1] = tostring(tg) end
            end

            local native_unlocks = nil
            if not is_custom and ark and ark.catalog and ark.catalog.get_difficulty_unlocks then
                local ok_u, u = pcall(ark.catalog.get_difficulty_unlocks, id)
                if ok_u and type(u) == "table" and u.valid then
                    native_unlocks = u
                end
            end

            local diff_lock_map = {}
            local any_diff_playable = false
            local has_vfs_probe = (ark and ark.vfs and ark.vfs.describe_asset ~= nil)
            for rc = 0, 4 do
                if diffs_by_rc[rc] then
                    if is_custom then
                        diff_lock_map[rc] = { unlocked = true, downloaded = true, locked = false, reason = "" }
                        any_diff_playable = true
                    else
                        local unlocked = true
                        if native_unlocks ~= nil then
                            if native_unlocks[rc] ~= nil then
                                unlocked = (native_unlocks[rc] == true)
                            elseif native_unlocks.song_unlocked == false then
                                unlocked = false
                            end
                        end
                        local downloaded = (s.remote_dl ~= true)
                        if has_vfs_probe and (not downloaded or rc >= 3) then
                            local cpath = (ark.catalog and ark.catalog.get_chart_path and ark.catalog.get_chart_path(id, rc))
                                or ("songs/" .. id .. "/" .. tostring(rc) .. ".aff")
                            local ok_d, desc = pcall(ark.vfs.describe_asset, cpath)
                            local exists = (ok_d and type(desc) == "table" and desc.exists == true)
                            if not exists and cpath ~= ("songs/" .. id .. "/" .. tostring(rc) .. ".aff") then
                                local ok_d2, desc2 = pcall(ark.vfs.describe_asset, "songs/" .. id .. "/" .. tostring(rc) .. ".aff")
                                exists = (ok_d2 and type(desc2) == "table" and desc2.exists == true)
                            end
                            downloaded = exists
                        end
                        local locked = (not unlocked) or (not downloaded)
                        local reason = (not downloaded) and "undownloaded" or ((not unlocked) and "locked" or "")
                        diff_lock_map[rc] = {
                            unlocked = unlocked,
                            downloaded = downloaded,
                            locked = locked,
                            reason = reason,
                        }
                        if not locked then any_diff_playable = true end
                    end
                end
            end
            local is_playable = is_custom or any_diff_playable

            local view = {
                id = id,
                title = title,
                artist = artist,
                bpm = tostring(s.bpm or ""),
                bpm_base = tonumber(s.bpm_base) or 0,
                pack_id = pack_id,
                side = tonumber(s.side) or 0,
                bg = tostring(s.bg or ""),
                date = tonumber(s.date) or 0,
                version = tostring(s.version or ""),
                audio_preview = tonumber(s.audio_preview) or 0,
                audio_preview_end = tonumber(s.audio_preview_end) or 0,
                remote_dl = (s.remote_dl == true),
                playable = is_playable,
                is_custom = is_custom,
                favorite = (state.data.favorites[id] == true),
                difficulties = s.difficulties or {},
                diffs_by_rc = diffs_by_rc,
                diff_lock_map = diff_lock_map,
                max_rating = max_rating,
                min_rating = min_rating,
                search_haystack = utils.lower_ascii(table.concat(parts, " ")),
                raw = s,
            }
            cache.songs[#cache.songs + 1] = view
            cache.song_by_id[id] = view
            cache.songs_by_pack[pack_id] = cache.songs_by_pack[pack_id] or {}
            local list = cache.songs_by_pack[pack_id]
            list[#list + 1] = view
        end
    end

    local raw_packs = (ark and ark.catalog and ark.catalog.list_packs and ark.catalog.list_packs()) or {}
    for i, p in ipairs(raw_packs) do
        if checkpoint and i % 32 == 0 then checkpoint() end
        local pid = tostring(p.id or "")
        if pid ~= "" then
            local is_custom = (p.is_custom == true) or (state.data.packs[pid] ~= nil)
            local song_list = cache.songs_by_pack[pid] or {}
            local custom_rec = state.data.packs[pid]
            local pv = {
                id = pid,
                name = utils.pick_localized(p.name_localized, pid),
                description = utils.pick_localized(p.description_localized, ""),
                section = (custom_rec and type(custom_rec.studio_section) == "string" and custom_rec.studio_section ~= "")
                    and custom_rec.studio_section or tostring(p.section or "arcaea"),
                custom_category = tostring(p.custom_category or ""),
                pack_parent = tostring(p.pack_parent or ""),
                is_custom = is_custom,
                is_hidden = (hidden_set[pid] == true),
                song_count = #song_list,
                cover_path = (custom_rec and custom_rec.cover_path) or "",
                raw = p,
            }
            cache.packs[#cache.packs + 1] = pv
            cache.pack_by_id[pid] = pv
        end
    end

    -- Arcaea's Memory Archive (`single`) songs live in songlist with set="single" without always
    -- having an explicit entry in packlist. Synthesize a first-class Memory Archive pack entry so
    -- users can browse or hide it cleanly and total visible song counts always match visible packs!
    if not cache.pack_by_id["single"] and type(cache.songs_by_pack["single"]) == "table" and #cache.songs_by_pack["single"] > 0 then
        local spv = {
            id = "single",
            name = "Memory Archive",
            description = "回忆档案单曲集",
            section = "arcaea",
            custom_category = "",
            pack_parent = "",
            is_custom = false,
            is_hidden = (hidden_set["single"] == true),
            song_count = #cache.songs_by_pack["single"],
            cover_path = "",
            raw = { id = "single", section = "arcaea" },
        }
        cache.packs[#cache.packs + 1] = spv
        cache.pack_by_id["single"] = spv
    end

    -- Honor user-dragged pack order first (synced to Vanilla PackSelect); otherwise custom packs first
    local order_rank = {}
    if type(state.data.pack_order) == "table" then
        for idx_o, pid_o in ipairs(state.data.pack_order) do
            if type(pid_o) == "string" and pid_o ~= "" and not order_rank[pid_o] then
                order_rank[pid_o] = idx_o
            end
        end
    end
    local has_custom_order = next(order_rank) ~= nil
    table.sort(cache.packs, function(a, b)
        if has_custom_order then
            local ra = order_rank[a.id]
            local rb = order_rank[b.id]
            if ra ~= nil and rb ~= nil then return ra < rb end
            if ra ~= nil then return true end
            if rb ~= nil then return false end
        end
        if a.is_custom ~= b.is_custom then return a.is_custom end
        if a.is_hidden ~= b.is_hidden then return not a.is_hidden end
        return a.name:lower() < b.name:lower()
    end)

    publish_index(cache)
    return cache
end

-- Return filtered pack list including synthetic quick-access virtual collections
function M.query_packs(section_filter, include_hidden)
    local idx = M.ensure_index()
    section_filter = section_filter or "all"
    if include_hidden == nil then include_hidden = state.settings.show_hidden_in_studio end

    local out = {}
    local total_visible_songs = 0
    local custom_songs = 0
    local fav_songs = 0
    for _, s in ipairs(idx.songs) do
        local p = idx.pack_by_id[s.pack_id]
        -- Only count songs belonging to an existing visible (non-hidden) pack so the All Tracks
        -- total always equals the exact sum of songs in visible packs!
        local pack_visible = (p ~= nil and p.is_hidden ~= true)
        if pack_visible then
            total_visible_songs = total_visible_songs + 1
            if s.is_custom then custom_songs = custom_songs + 1 end
            if s.favorite then fav_songs = fav_songs + 1 end
        end
    end

    if section_filter == "all" then
        out[#out + 1] = {
            id = "__all__", name = "全部曲目", description = "查看全曲库",
            is_virtual = true, song_count = total_visible_songs, section = "all",
        }
        out[#out + 1] = {
            id = "__custom_all__", name = "全部自制曲", description = "所有已导入自制谱",
            is_virtual = true, is_custom = true, song_count = custom_songs, section = "custom",
        }
        out[#out + 1] = {
            id = "__favorites__", name = "星曜收藏", description = "已标记收藏的曲目",
            is_virtual = true, song_count = fav_songs, section = "fav",
        }
    end

    for _, p in ipairs(idx.packs) do
        local keep = false
        if section_filter == "all" then
            keep = include_hidden or not p.is_hidden
        elseif section_filter == "custom" then
            keep = p.is_custom
        elseif section_filter == "hidden" then
            keep = p.is_hidden
        else
            keep = (p.section == section_filter) and (include_hidden or not p.is_hidden)
        end
        if keep then
            out[#out + 1] = p
        end
    end
    return out
end

-- Return filtered and sorted song list
function M.query_songs(opts)
    local idx = M.ensure_index()
    opts = opts or state.data.ui
    local pack_id = opts.last_pack_id or "__all__"
    local query = utils.lower_ascii(utils.trim(opts.search_query or ""))
    local side_f = tonumber(opts.side_filter) or -1
    local min_r = tonumber(opts.min_rating) or 0
    local max_r = tonumber(opts.max_rating) or 20
    local sort_key = opts.sort_key or "title"
    local asc = (opts.sort_asc ~= false)
    local show_hidden = state.settings.show_hidden_in_studio

    local source
    if pack_id == "__all__" or pack_id == "__custom_all__" or pack_id == "__favorites__" then
        source = idx.songs
    else
        source = idx.songs_by_pack[pack_id] or {}
    end

    local active_diff = tonumber(opts.last_diff) or 2
    local out = {}
    for _, s in ipairs(source) do
        local keep = true
        if pack_id == "__custom_all__" and not s.is_custom then
            keep = false
        elseif pack_id == "__favorites__" and not s.favorite then
            keep = false
        elseif pack_id == "__all__" and not show_hidden then
            local p = idx.pack_by_id[s.pack_id]
            if not p or p.is_hidden then keep = false end
        end

        if keep and (active_diff == 3 or active_diff == 4) then
            if not (s.diffs_by_rc and s.diffs_by_rc[active_diff]) then
                keep = false
            end
        end

        if keep and side_f >= 0 and s.side ~= side_f then
            keep = false
        end
        if keep and (min_r > 0 or max_r < 20) then
            local matched_r = false
            for _, d in ipairs(s.difficulties) do
                local r = tonumber(d.rating) or 0
                if r >= min_r and r <= max_r then
                    matched_r = true
                    break
                end
            end
            if not matched_r then keep = false end
        end
        if keep and query ~= "" then
            if not s.search_haystack:find(query, 1, true) then
                keep = false
            end
        end

        if keep then
            out[#out + 1] = s
        end
    end

    table.sort(out, function(a, b)
        local va, vb
        if sort_key == "artist" then
            va, vb = a.artist:lower(), b.artist:lower()
        elseif sort_key == "bpm" then
            va, vb = a.bpm_base, b.bpm_base
        elseif sort_key == "rating" then
            local da = a.diffs_by_rc[active_diff]
            local db = b.diffs_by_rc[active_diff]
            va = (da and tonumber(da.rating) or a.max_rating) * 10 + ((da and da.rating_plus) and 5 or 0)
            vb = (db and tonumber(db.rating) or b.max_rating) * 10 + ((db and db.rating_plus) and 5 or 0)
        elseif sort_key == "date" then
            va, vb = a.date, b.date
        elseif sort_key == "score" then
            local pa = M.get_pb(a.id, active_diff)
            local pb = M.get_pb(b.id, active_diff)
            va = pa and pa.score or -1
            vb = pb and pb.score or -1
        else
            va, vb = a.title:lower(), b.title:lower()
        end
        if va == vb then
            return a.id < b.id
        end
        if asc then return va < vb else return va > vb end
    end)

    return out
end

function M.pick_random(list, avoid_id)
    if type(list) ~= "table" or #list == 0 then return nil end
    if #list == 1 then return list[1] end
    for _ = 1, 6 do
        local pick = list[math.random(1, #list)]
        if pick and pick.id ~= avoid_id then return pick end
    end
    return list[math.random(1, #list)]
end

function M.get_song(song_id)
    return M.ensure_index().song_by_id[song_id]
end

function M.get_pack(pack_id)
    return M.ensure_index().pack_by_id[pack_id]
end

function M.pick_best_diff(song, preferred)
    if not song or not song.diffs_by_rc then return 2 end
    preferred = tonumber(preferred) or 2
    if song.diffs_by_rc[preferred] then return preferred end
    for _, rc in ipairs({ 2, 3, 4, 1, 0 }) do
        if song.diffs_by_rc[rc] then return rc end
    end
    return 2
end

-- =============================================================================
-- Fast Single-Pass AFF Chart Telemetry Analyzer (LRU Cached)
-- =============================================================================
function M.analyze_aff_text(text)
    if type(text) ~= "string" or text == "" then return nil end
    local offset = tonumber(text:match("AudioOffset%s*:%s*(%-?%d+)")) or 0
    local tap, hold, arc_solid, arctap, skyline = 0, 0, 0, 0, 0
    local timing_cnt, cam_cnt, sc_cnt = 0, 0, 0
    local bpm_min, bpm_max, bpm_main = nil, nil, nil
    local max_t = 0
    local buckets = {} -- 1-second buckets for peak NPS

    local function mark_t(t_ms, count)
        if not t_ms or t_ms < 0 then return end
        if t_ms > max_t then max_t = t_ms end
        local sec = math.floor(t_ms / 1000)
        buckets[sec] = (buckets[sec] or 0) + (count or 1)
    end

    local line_count = 0
    for line in text:gmatch("[^\r\n]+") do
        line_count = line_count + 1
        if line_count % 128 == 0 and coroutine.isyieldable() then coroutine.yield() end
        local trimmed = line:match("^%s*(.-)%s*$")
        local c1 = trimmed:sub(1, 1)
        if c1 == "(" then
            -- Ground tap: (t, lane);
            local t = tonumber(trimmed:match("^%((%d+)%s*,"))
            if t then
                tap = tap + 1
                mark_t(t, 1)
            end
        elseif trimmed:sub(1, 4) == "hold" then
            local t1, t2 = trimmed:match("^hold%((%d+)%s*,%s*(%d+)")
            t1, t2 = tonumber(t1), tonumber(t2)
            if t1 and t2 then
                hold = hold + 1
                mark_t(t1, 1)
                if t2 > max_t then max_t = t2 end
            end
        elseif trimmed:sub(1, 3) == "arc" then
            local t1, t2, rest = trimmed:match("^arc%((%d+)%s*,%s*(%d+)%s*,(.*)")
            t1, t2 = tonumber(t1), tonumber(t2)
            if t1 and t2 then
                local is_void = rest and (rest:find(",true", 1, true) ~= nil)
                if is_void then
                    skyline = skyline + 1
                else
                    arc_solid = arc_solid + 1
                    mark_t(t1, 1)
                end
                if t2 > max_t then max_t = t2 end
                if rest and rest:find("arctap(", 1, true) then
                    for at in rest:gmatch("arctap%((%d+)%)") do
                        arctap = arctap + 1
                        mark_t(tonumber(at), 1)
                    end
                end
            end
        elseif trimmed:sub(1, 6) == "timing" and trimmed:sub(1, 11) ~= "timinggroup" then
            local _, bpm_s = trimmed:match("^timing%((%-?%d+)%s*,%s*(%-?%d+%.?%d*)")
            local bpm = tonumber(bpm_s)
            if bpm then
                timing_cnt = timing_cnt + 1
                local abpm = math.abs(bpm)
                if abpm > 0 then
                    if not bpm_main then bpm_main = abpm end
                    if not bpm_min or abpm < bpm_min then bpm_min = abpm end
                    if not bpm_max or abpm > bpm_max then bpm_max = abpm end
                end
            end
        elseif trimmed:sub(1, 6) == "camera" then
            cam_cnt = cam_cnt + 1
        elseif trimmed:sub(1, 12) == "scenecontrol" then
            sc_cnt = sc_cnt + 1
        end
    end

    local peak_nps = 0
    for _, cnt in pairs(buckets) do
        if cnt > peak_nps then peak_nps = cnt end
    end
    local total_objects = tap + hold + arc_solid + arctap
    local dur_sec = math.max(1.0, max_t / 1000.0)
    return {
        audio_offset = offset,
        tap = tap,
        hold = hold,
        arc = arc_solid,
        arctap = arctap,
        skyline = skyline,
        total_objects = total_objects,
        timing_events = timing_cnt,
        camera_events = cam_cnt,
        scenecontrol_events = sc_cnt,
        bpm_main = bpm_main or 0,
        bpm_min = bpm_min or 0,
        bpm_max = bpm_max or 0,
        duration_ms = max_t,
        avg_nps = total_objects / dur_sec,
        peak_nps = peak_nps,
    }
end

function M.get_aff_telemetry(song_id, diff)
    local key = tostring(song_id) .. ":" .. tostring(diff) .. "@" .. tostring(store.mutation_counter)
    if aff_cache[key] ~= nil then
        return aff_cache[key] or nil
    end
    if not ark or not ark.catalog or not ark.catalog.read_aff then return nil end
    local ok, text = pcall(ark.catalog.read_aff, song_id, diff)
    local info = (ok and type(text) == "string" and text ~= "") and M.analyze_aff_text(text) or false
    aff_cache[key] = info
    aff_order[#aff_order + 1] = key
    if #aff_order > AFF_CACHE_MAX then
        local oldest = table.remove(aff_order, 1)
        aff_cache[oldest] = nil
    end
    return info or nil
end

return M
