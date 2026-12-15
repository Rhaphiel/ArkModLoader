-- =============================================================================
-- importer/scanner.lua — Multi-level nested directory & archive structure
-- analyzer. Automatically discovers packlist, shared/per-song songlists,
-- multi-song folders, nested wrappers, covers, charts, audio, jackets & BGs.
-- =============================================================================

local utils = require("core.utils")
local repair = require("importer.songlist_repair")

local M = {}

local MAX_DEPTH = 8
local MAX_DIRS = 512

local IGNORED_NAMES = {
    ["__MACOSX"] = true,
    [".DS_Store"] = true,
    ["Thumbs.db"] = true,
    [".git"] = true,
    [".ark_manifest.sha256"] = true,
}

local IMG_EXT = { jpg = true, jpeg = true, png = true }
local ARCHIVE_EXT = { zip = true, arcpkg = true }

local DIFF_ALIAS = {
    ["0"] = 0, pst = 0, past = 0, easy = 0,
    ["1"] = 1, prs = 1, present = 1, normal = 1,
    ["2"] = 2, ftr = 2, future = 2, hard = 2,
    ["3"] = 3, byd = 3, beyond = 3,
    ["4"] = 4, etr = 4, eternal = 4,
}

local function is_ignored(name)
    if not name or name == "" then return true end
    if IGNORED_NAMES[name] then return true end
    if name:sub(1, 2) == "._" then return true end
    return false
end

local function is_packlist_name(low)
    return low == "packlist" or low == "packlist.json" or low == "packinfo.json"
end

local function is_songlist_name(low)
    return low == "songlist" or low == "songlist.json" or low == "slst" or low == "songinfo.json"
end

-- Classify files inside a single directory into structured Arcaea song assets
local function classify_song_dir(dir_path, file_names)
    local aff_files = {}
    local extra_affs = {}
    local audio_files = {}
    local base_audio = nil
    local preview_audio = nil
    local other_oggs = {}
    local wav_files = {}
    local specialscene_file = nil
    local jacket_files = {}
    local small_jacket_files = {}
    local base_jacket = nil
    local small_jacket = nil
    local bg_file = nil
    local bg_files = {}
    local other_imgs = {}
    local songlist_name = nil

    table.sort(file_names)
    for _, name in ipairs(file_names) do
        local low = utils.lower_ascii(name)
        local ext = utils.ext_lower(low)
        local stem = utils.strip_ext(low)

        if is_songlist_name(low) then
            if not songlist_name or low == "songlist" or low == "songlist.json" then
                songlist_name = name
            end
        elseif ext == "aff" then
            local rc = DIFF_ALIAS[stem]
            if rc ~= nil and not aff_files[rc] then
                aff_files[rc] = name
            else
                -- Check suffix like song_ftr.aff or chart_2.aff
                local tail = stem:match("_([a-z0-9]+)$")
                local rc2 = tail and DIFF_ALIAS[tail]
                if rc2 ~= nil and not aff_files[rc2] then
                    aff_files[rc2] = name
                else
                    extra_affs[#extra_affs + 1] = name
                end
            end
        elseif ext == "ogg" then
            if stem == "base" then
                base_audio = name
            elseif stem == "preview" or stem:find("preview", 1, true) then
                preview_audio = name
            elseif DIFF_ALIAS[stem] ~= nil then
                audio_files[DIFF_ALIAS[stem]] = name
            else
                other_oggs[#other_oggs + 1] = name
            end
        elseif ext == "wav" then
            wav_files[#wav_files + 1] = name
        elseif low == "specialscene.json" or low == "specialscene" then
            specialscene_file = name
        elseif IMG_EXT[ext] then
            if stem == "base" or stem == "1080_base" or stem == "jacket" or stem == "cover" then
                if not base_jacket or stem == "base" or stem == "1080_base" then
                    base_jacket = name
                end
            elseif stem == "base_256" or stem == "1080_base_256" then
                small_jacket = name
            elseif stem:match("^[0-4]_256$") then
                small_jacket_files[tonumber(stem:sub(1, 1))] = name
            elseif stem:match("^1080_[0-4]_256$") then
                small_jacket_files[tonumber(stem:sub(6, 6))] = name
            elseif stem:match("^[0-4]$") then
                jacket_files[tonumber(stem)] = name
            elseif stem:match("^1080_[0-4]$") then
                jacket_files[tonumber(stem:sub(6, 6))] = name
            elseif stem == "bg" or stem == "background" or stem:find("bg", 1, true) == 1 or stem:find("_bg", 1, true) then
                local brc = stem:match("bg_([0-4])$")
                if brc then
                    bg_files[tonumber(brc)] = name
                elseif not bg_file then
                    bg_file = name
                end
            else
                other_imgs[#other_imgs + 1] = name
            end
        end
    end

    -- Assign unrecognized .aff files to FTR(2) -> BYD(3) -> ETR(4) -> PRS(1) -> PST(0)
    local fallback_order = { 2, 3, 4, 1, 0 }
    for _, fname in ipairs(extra_affs) do
        for _, rc in ipairs(fallback_order) do
            if not aff_files[rc] then
                aff_files[rc] = fname
                break
            end
        end
    end

    if not base_audio then
        for _, rc in ipairs({ 2, 0, 1, 3, 4 }) do
            if audio_files[rc] then
                base_audio = audio_files[rc]
                break
            end
        end
    end
    if not base_audio and #other_oggs > 0 then
        base_audio = other_oggs[1]
    end
    if not base_jacket and #other_imgs > 0 then
        base_jacket = other_imgs[1]
    end

    local sfx_files = {}
    for _, fname in ipairs(wav_files) do
        sfx_files[#sfx_files + 1] = fname
    end
    for _, fname in ipairs(other_oggs) do
        if fname ~= base_audio then
            sfx_files[#sfx_files + 1] = fname
        end
    end

    local aff_count = 0
    for rc = 0, 4 do
        if aff_files[rc] then aff_count = aff_count + 1 end
    end

    return {
        dir = dir_path,
        folder_name = utils.basename(dir_path),
        songlist_name = songlist_name,
        aff_count = aff_count,
        aff_files = aff_files,
        audio_file = base_audio,
        preview_audio = preview_audio,
        audio_files = audio_files,
        sfx_files = sfx_files,
        specialscene_file = specialscene_file,
        jacket_file = base_jacket,
        small_jacket_file = small_jacket,
        jacket_files = jacket_files,
        small_jacket_files = small_jacket_files,
        bg_file = bg_file,
        bg_files = bg_files,
    }
end

-- Recursively scan a staged or mod-data directory (using custom reader callbacks for unit-testability!)
-- reader (optional) = { list_entries(dir) -> {[name]="file"|"directory"}, read_text(dir, rel) -> str }
function M.scan_directory(root_dir, reader)
    reader = reader or {
        list_entries = function(d)
            if not ark or not ark.platform or not ark.platform.import_entries then return nil end
            local entries = ark.platform.import_entries(d)
            return entries
        end,
        read_text = function(d, rel)
            if not ark or not ark.platform or not ark.platform.read_import_text then return nil end
            local txt = ark.platform.read_import_text(d, rel)
            return txt
        end,
    }

    root_dir = utils.norm_path(root_dir)
    local result = {
        root_dir = root_dir,
        packlists = {},          -- { { dir, file, parsed, mode, note, packs } }
        shared_songlists = {},   -- { { dir, file, parsed, mode, note, songs } }
        song_dirs = {},          -- array of classified song dir descriptors
        pack_cover_candidates = {}, -- array of { dir, file, full_path, stem }
        nested_archives = {},    -- array of full paths to nested .zip/.arcpkg
        total_files = 0,
        total_dirs = 0,
        warnings = {},
    }

    local queue = { { dir = root_dir, depth = 0 } }
    local head = 1

    while head <= #queue and result.total_dirs < MAX_DIRS do
        local cur = queue[head]
        head = head + 1
        result.total_dirs = result.total_dirs + 1
        if result.total_dirs % 4 == 0 then utils.yield_checkpoint() end

        local entries = reader.list_entries(cur.dir)
        if type(entries) == "table" then
            local subdirs = {}
            local files = {}
            for name, kind in pairs(entries) do
                if not is_ignored(name) then
                    if kind == "directory" then
                        subdirs[#subdirs + 1] = name
                    elseif kind == "file" then
                        files[#files + 1] = name
                        result.total_files = result.total_files + 1
                    end
                end
            end
            table.sort(subdirs)
            table.sort(files)

            -- Check packlist, nested archives, and potential pack covers at this level
            local dir_classified = classify_song_dir(cur.dir, files)
            local is_song_dir = (dir_classified.aff_count > 0)
                or (dir_classified.audio_file ~= nil and dir_classified.songlist_name ~= nil)

            for _, fname in ipairs(files) do
                local low = utils.lower_ascii(fname)
                local ext = utils.ext_lower(low)
                if is_packlist_name(low) then
                    local raw = reader.read_text(cur.dir, fname)
                    local parsed, mode, note = repair.parse_tolerant(raw or "")
                    result.packlists[#result.packlists + 1] = {
                        dir = cur.dir,
                        file = fname,
                        parsed = parsed,
                        mode = mode,
                        note = note,
                        packs = repair.extract_packs(parsed),
                    }
                elseif ARCHIVE_EXT[ext] then
                    result.nested_archives[#result.nested_archives + 1] = utils.join_path(cur.dir, fname)
                elseif IMG_EXT[ext] and not is_song_dir then
                    result.pack_cover_candidates[#result.pack_cover_candidates + 1] = {
                        dir = cur.dir,
                        file = fname,
                        full_path = utils.join_path(cur.dir, fname),
                        stem = utils.strip_ext(low),
                    }
                end
            end

            if is_song_dir then
                -- Per-song folder detected; also parse its local songlist if present
                if dir_classified.songlist_name then
                    local raw = reader.read_text(cur.dir, dir_classified.songlist_name)
                    local parsed, mode, note = repair.parse_tolerant(raw or "")
                    dir_classified.local_songlist = {
                        file = dir_classified.songlist_name,
                        parsed = parsed,
                        mode = mode,
                        note = note,
                        songs = repair.extract_songs(parsed),
                    }
                end
                result.song_dirs[#result.song_dirs + 1] = dir_classified
            elseif dir_classified.songlist_name then
                -- Shared multi-song songlist sitting in parent/songs/ directory
                local raw = reader.read_text(cur.dir, dir_classified.songlist_name)
                local parsed, mode, note = repair.parse_tolerant(raw or "")
                result.shared_songlists[#result.shared_songlists + 1] = {
                    dir = cur.dir,
                    file = dir_classified.songlist_name,
                    parsed = parsed,
                    mode = mode,
                    note = note,
                    songs = repair.extract_songs(parsed),
                }
            end

            if cur.depth < MAX_DEPTH then
                for _, sub in ipairs(subdirs) do
                    queue[#queue + 1] = {
                        dir = utils.join_path(cur.dir, sub),
                        depth = cur.depth + 1,
                    }
                end
            end
        end
    end

    if result.total_dirs >= MAX_DIRS then
        result.warnings[#result.warnings + 1] = "目录数量超过扫描上限 (" .. MAX_DIRS .. ")，部分深层目录已跳过"
    end

    return result
end

-- Match a pack_id to the best candidate cover image discovered during scan
function M.match_pack_cover(pack_id, original_pack_id, cover_candidates)
    if type(cover_candidates) ~= "table" or #cover_candidates == 0 then return nil end
    local targets = {}
    for _, id in ipairs({ original_pack_id, pack_id }) do
        if type(id) == "string" and id ~= "" then
            local lid = utils.lower_ascii(id)
            targets["1080_select_" .. lid] = 100
            targets["select_" .. lid] = 95
            targets[lid] = 90
            targets["pack_" .. lid] = 85
            targets[lid .. "_cover"] = 80
        end
    end
    local best, best_score = nil, 0
    for _, c in ipairs(cover_candidates) do
        local sc = targets[c.stem] or 0
        if sc == 0 and #cover_candidates == 1 and (c.stem == "cover" or c.stem == "pack" or c.stem == "pack_cover") then
            sc = 60
        end
        if sc > best_score then
            best_score = sc
            best = c.full_path
        end
    end
    return best
end

-- Build a complete import plan from a scan result, pairing packlist entries, shared songlist entries,
-- per-song folders, AFF BPM/difficulty inference, and separating directly-importable vs incomplete songs!
function M.build_import_plan(scan, opts)
    opts = opts or {}
    local reader = opts.reader or {
        read_text = function(d, rel)
            if not ark or not ark.platform or not ark.platform.read_import_text then return nil end
            return ark.platform.read_import_text(d, rel)
        end,
    }

    local official_pack_ids = opts.official_pack_ids or {}
    local official_song_ids = opts.official_song_ids or {}
    local existing_custom_pack_ids = opts.existing_custom_pack_ids or {}
    local default_section = opts.default_section or "custom"
    local default_pack_id = opts.default_pack_id or "chart_studio_custom"

    local plan = {
        packs = {},            -- repaired pack plans
        pack_id_remap = {},    -- original_pack_id -> final_pack_id
        ready_songs = {},      -- songs meeting minimum playable requirements
        incomplete_songs = {}, -- songs missing required assets (or zero aff/audio)
        nested_archives = scan.nested_archives or {},
        notes = {},
        has_packlist = #(scan.packlists or {}) > 0,
        packlist_count = #(scan.packlists or {}),
        has_shared_songlist = #(scan.shared_songlists or {}) > 0,
        shared_songlist_count = 0,
        matched_shared_count = 0,
        unmatched_shared_count = 0,
    }

    -- 1. Collect & repair packs from all discovered packlists
    local seen_pack = {}
    for _, pl in ipairs(scan.packlists or {}) do
        if pl.note then plan.notes[#plan.notes + 1] = "packlist: " .. pl.note end
        for _, raw_pack in ipairs(pl.packs or {}) do
            local rep = repair.repair_pack_entry(raw_pack, {
                default_section = default_section,
                official_pack_ids = official_pack_ids,
                fallback_name = utils.basename(pl.dir),
            })
            if not seen_pack[rep.id] then
                seen_pack[rep.id] = true
                if rep.original_id ~= "" then
                    plan.pack_id_remap[rep.original_id] = rep.id
                end
                plan.pack_id_remap[rep.id] = rep.id
                rep.cover_src = M.match_pack_cover(rep.id, rep.original_id, scan.pack_cover_candidates)
                plan.packs[#plan.packs + 1] = rep
            end
        end
    end

    -- 2. Index shared songlist metadata by lowercase id and folder name
    local shared_by_id = {}
    local shared_list_order = {}
    for _, sl in ipairs(scan.shared_songlists or {}) do
        if sl.note then plan.notes[#plan.notes + 1] = "songlist: " .. sl.note end
        for _, s in ipairs(sl.songs or {}) do
            if type(s) == "table" and s.id then
                local key = utils.lower_ascii(tostring(s.id))
                shared_by_id[key] = s
                shared_list_order[#shared_list_order + 1] = s
            end
        end
    end
    plan.shared_songlist_count = #shared_list_order
    if plan.has_packlist and #plan.packs > 1 then
        plan.notes[#plan.notes + 1] = string.format("检测到聚合 packlist（包含 %d 个曲包定义），已自动映射关联曲目", #plan.packs)
    elseif plan.has_packlist and #plan.packs == 1 then
        plan.notes[#plan.notes + 1] = "检测到 packlist 曲包定义: " .. tostring(plan.packs[1].id)
    end
    if plan.shared_songlist_count > 1 then
        plan.notes[#plan.notes + 1] = string.format("检测到多曲目聚合 songlist（共列出 %d 首曲目），已按目录名自动匹配谱面资产", plan.shared_songlist_count)
    end

    local default_pack_for_bundle = (#plan.packs == 1) and plan.packs[1].id or default_pack_id

    -- 3. Process every discovered song folder
    local matched_shared = {}
    for _, sdir in ipairs(scan.song_dirs or {}) do
        utils.yield_checkpoint()
        local raw_meta = nil
        local folder_key = utils.lower_ascii(sdir.folder_name)

        -- Priority A: local songlist inside this song directory
        if sdir.local_songlist and #(sdir.local_songlist.songs or {}) > 0 then
            raw_meta = sdir.local_songlist.songs[1]
            if sdir.local_songlist.note then
                plan.notes[#plan.notes + 1] = sdir.folder_name .. ": " .. sdir.local_songlist.note
            end
        end
        -- Priority B: shared songlist entry matching folder name or sanitized folder name
        if not raw_meta then
            local cand = shared_by_id[folder_key] or shared_by_id[utils.sanitize_id(folder_key, "song")]
            if cand then
                raw_meta = cand
                matched_shared[utils.lower_ascii(tostring(cand.id))] = true
            end
        end
        -- Priority C: single-song shared songlist when there's exactly 1 song dir
        if not raw_meta and #scan.song_dirs == 1 and #shared_list_order == 1 then
            raw_meta = shared_list_order[1]
            matched_shared[utils.lower_ascii(tostring(raw_meta.id))] = true
        end

        -- Read AFF headers/body for BPM & difficulty estimation (bounded to first 128KB per aff)
        local aff_hints = {}
        for rc = 0, 4 do
            local af = sdir.aff_files[rc]
            if af and reader.read_text then
                utils.yield_checkpoint()
                local txt = reader.read_text(sdir.dir, af)
                if type(txt) == "string" and txt ~= "" then
                    aff_hints[rc] = repair.infer_from_aff(txt)
                end
            end
        end

        local eval = repair.repair_and_validate_song(raw_meta, sdir, {
            official_song_ids = official_song_ids,
            official_pack_ids = official_pack_ids,
            existing_custom_pack_ids = existing_custom_pack_ids,
            pack_id_remap = plan.pack_id_remap,
            default_pack_id = default_pack_for_bundle,
            folder_name = sdir.folder_name,
            aff_hints = aff_hints,
        })
        eval.assets = sdir

        -- Ensure referenced pack is planned if songlist named a custom pack not yet in packlist or existing packs
        if eval.pack_id ~= default_pack_id
            and not seen_pack[eval.pack_id]
            and not existing_custom_pack_ids[eval.pack_id]
            and not official_pack_ids[eval.pack_id] then
            seen_pack[eval.pack_id] = true
            local auto_pack = repair.repair_pack_entry({
                id = eval.pack_id,
                name_localized = { en = eval.pack_id },
                section = default_section,
            }, { default_section = default_section, official_pack_ids = official_pack_ids })
            auto_pack.auto_created = true
            auto_pack.notes[#auto_pack.notes + 1] = "由 songlist.set 自动创建对应曲包（可在确认页改选现有曲包）"
            plan.packs[#plan.packs + 1] = auto_pack
        end

        if eval.ok_min_playable then
            plan.ready_songs[#plan.ready_songs + 1] = eval
        else
            plan.incomplete_songs[#plan.incomplete_songs + 1] = eval
        end
    end

    -- 4. Detect orphaned songlist entries with missing folders (prompt user in incomplete queue!)
    for _ in pairs(matched_shared) do
        plan.matched_shared_count = plan.matched_shared_count + 1
    end
    local unmatched_step = 0
    for _, s in ipairs(shared_list_order) do
        unmatched_step = unmatched_step + 1
        if unmatched_step % 16 == 0 then utils.yield_checkpoint() end
        local key = utils.lower_ascii(tostring(s.id or ""))
        if key ~= "" and not matched_shared[key] then
            plan.unmatched_shared_count = plan.unmatched_shared_count + 1
            local eval = repair.repair_and_validate_song(s, {}, {
                official_song_ids = official_song_ids,
                official_pack_ids = official_pack_ids,
                existing_custom_pack_ids = existing_custom_pack_ids,
                pack_id_remap = plan.pack_id_remap,
                default_pack_id = default_pack_for_bundle,
                folder_name = tostring(s.id),
            })
            eval.assets = { dir = scan.root_dir, folder_name = tostring(s.id), aff_files = {} }
            plan.incomplete_songs[#plan.incomplete_songs + 1] = eval
        end
    end
    if plan.unmatched_shared_count > 0 then
        plan.notes[#plan.notes + 1] = string.format(
            "聚合 songlist 中有 %d 首曲目未找到对应谱面目录（已归入待补全队列，其余 %d 首可直接导入）",
            plan.unmatched_shared_count, #plan.ready_songs)
    end

    return plan
end

return M
