-- =============================================================================
-- importer/pipeline.lua — Chunked frame-budget import pipeline: ZIP extraction,
-- asset staging via copy_import_file, placeholder cover generation, SHA-256
-- asset store commit, live catalog registration, dropzone watch & repair queue.
-- =============================================================================

local utils = require("core.utils")
local state = require("core.state")
local store = require("catalog.store")
local query = require("catalog.query")
local scanner = require("importer.scanner")
local repair = require("importer.songlist_repair")

local M = {}

local job_seq = 0

local function collect_official_sets()
    local official_packs, official_songs, existing_custom_packs = {}, {}, {}
    local idx = query.ensure_index(utils.yield_checkpoint)
    utils.yield_checkpoint()
    for pid, p in pairs(idx.pack_by_id) do
        if p.is_custom then
            existing_custom_packs[pid] = true
        else
            official_packs[pid] = true
        end
    end
    for pid in pairs(state.data.packs or {}) do
        existing_custom_packs[pid] = true
    end
    for sid, s in pairs(idx.song_by_id) do
        if not s.is_custom then official_songs[sid] = true end
    end
    official_packs.base = true
    official_packs.single = true
    official_packs.favorite = true
    official_packs.arcaea = true
    return official_packs, official_songs, existing_custom_packs
end

local function list_visible_target_packs()
    local idx = query.ensure_index(utils.yield_checkpoint)
    utils.yield_checkpoint()
    local out = {}
    local seen = {}
    local function push_pack(id, name, is_custom, section, song_count)
        if not id or id == "" or seen[id] then return end
        seen[id] = true
        out[#out + 1] = {
            id = id,
            name = name or id,
            is_custom = is_custom == true,
            section = section or (is_custom and "custom" or "arcaea"),
            song_count = tonumber(song_count) or 0,
        }
    end
    -- 1. User-created custom packs first (from both live index and persisted registry so newly
    --    created empty packs are ALWAYS immediately selectable!)
    local user_custom = {}
    for _, p in ipairs(idx.packs) do
        if not p.is_hidden and p.is_custom and p.id ~= store.DEFAULT_PACK_ID then
            user_custom[#user_custom + 1] = p
        end
    end
    for _, p in ipairs(user_custom) do
        push_pack(p.id, p.name, true, p.section, p.song_count)
    end
    local extra_custom = {}
    for pid, rec in pairs(state.data.packs or {}) do
        if pid ~= store.DEFAULT_PACK_ID and not seen[pid] then
            local pobj = type(rec.pack_json) == "string" and utils.json_decode(rec.pack_json) or nil
            local nm = (pobj and utils.pick_localized(pobj.name_localized, pid)) or pid
            local sec = (type(rec.studio_section) == "string" and rec.studio_section ~= "") and rec.studio_section or "custom"
            extra_custom[#extra_custom + 1] = { id = pid, name = nm, section = sec }
        end
    end
    table.sort(extra_custom, function(a, b) return a.name:lower() < b.name:lower() end)
    for _, p in ipairs(extra_custom) do
        push_pack(p.id, p.name, true, p.section, 0)
    end
    -- 2. Default Chart Studio custom pack
    local def_p = idx.pack_by_id[store.DEFAULT_PACK_ID]
    push_pack(store.DEFAULT_PACK_ID, (def_p and def_p.name) or "星曜自制谱集 (Chart Studio)", true, "custom", def_p and def_p.song_count or 0)
    -- 3. Visible (non-hidden) official packs
    for _, p in ipairs(idx.packs) do
        if not p.is_hidden and not p.is_custom then
            push_pack(p.id, p.name, false, p.section, p.song_count)
        end
    end
    return out
end

local function make_work_dir(tag)
    job_seq = job_seq + 1
    local data_dir = ark and ark.storage and ark.storage.data_dir and ark.storage.data_dir() or ""
    if data_dir == "" and ark and ark.platform and ark.platform.status then
        local st = ark.platform.status()
        data_dir = st and st.staging_root or ""
    end
    return utils.join_path(data_dir, string.format("studio_work/%s_%d_%d", tag or "job", utils.now_ms(), job_seq))
end

-- Stage a single song plan into a clean canonical directory and commit to SHA-256 Asset Store
local function stage_and_commit_song(song_plan)
    local assets = song_plan.assets or {}
    local src_dir = assets.dir or ""
    local sid = song_plan.song_id
    local stage_dir = make_work_dir("stage_" .. sid)

    local copied_any = false
    local function copy_rel(src_name, dst_name)
        if not src_name or src_name == "" then return nil end
        local src_full = (src_name:find("/", 1, true) or src_name:find(":", 1, true))
            and src_name or utils.join_path(src_dir, src_name)
        local dst_full = utils.join_path(stage_dir, dst_name)
        local ok, err = ark.platform.copy_import_file(src_full, dst_full)
        if not ok then return nil, err end
        copied_any = true
        return dst_name
    end

    -- 1. Copy AFF charts
    local staged_affs = {}
    for rc = 0, 4 do
        local af = assets.aff_files and assets.aff_files[rc]
        if af and af ~= "" then
            local dst, err = copy_rel(af, tostring(rc) .. ".aff")
            if not dst then return nil, "复制谱面失败 (" .. af .. "): " .. tostring(err) end
            staged_affs[rc] = dst
        end
    end

    -- 2. Copy base audio, preview audio, & difficulty audio overrides
    local staged_audio = nil
    if assets.audio_file and assets.audio_file ~= "" then
        local dst, err = copy_rel(assets.audio_file, "base.ogg")
        if not dst then return nil, "复制音频失败: " .. tostring(err) end
        staged_audio = dst
    end
    local staged_preview = nil
    if assets.preview_audio and assets.preview_audio ~= "" then
        staged_preview = copy_rel(assets.preview_audio, "preview.ogg")
    end
    local staged_audio_map = {}
    if type(assets.audio_files) == "table" then
        for rc, fname in pairs(assets.audio_files) do
            local dst = copy_rel(fname, tostring(rc) .. ".ogg")
            if dst then staged_audio_map[rc] = dst end
        end
    end
    -- 2b. Copy custom ArcTap / song SFX audio files (.wav & extra .ogg) + specialscene metadata
    if type(assets.sfx_files) == "table" and #assets.sfx_files > 0 then
        local reserved_audio = {
            ["base.ogg"] = true, ["preview.ogg"] = true,
            ["0.ogg"] = true, ["1.ogg"] = true, ["2.ogg"] = true, ["3.ogg"] = true, ["4.ogg"] = true,
        }
        local copied_sfx = {}
        for _, fname in ipairs(assets.sfx_files) do
            if type(fname) == "string" and fname ~= "" then
                local base_name = utils.basename(fname)
                local low_name = utils.lower_ascii(base_name)
                if base_name ~= "" and not reserved_audio[low_name] then
                    if not copied_sfx[base_name] then
                        copy_rel(fname, base_name)
                        copied_sfx[base_name] = true
                    end
                    -- Also emit lowercase alias on case-sensitive filesystems (Android/iOS) so AFF `_wav`/`_ogg` matches cleanly
                    if low_name ~= base_name and not copied_sfx[low_name] then
                        copy_rel(fname, low_name)
                        copied_sfx[low_name] = true
                    end
                end
            end
        end
    end
    if type(assets.specialscene_file) == "string" and assets.specialscene_file ~= "" then
        copy_rel(assets.specialscene_file, utils.basename(assets.specialscene_file))
    end

    -- 3. Copy jacket & small jacket (or render placeholder if missing)
    local staged_jacket = nil
    if assets.jacket_file and assets.jacket_file ~= "" then
        local ext = utils.ext_lower(assets.jacket_file)
        if ext ~= "png" then ext = "jpg" end
        staged_jacket = copy_rel(assets.jacket_file, "base." .. ext)
    end
    if not staged_jacket and ark.platform and ark.platform.render_placeholder_cover then
        local ph_path = utils.join_path(stage_dir, "base.png")
        local title = utils.pick_localized(song_plan.song_obj and song_plan.song_obj.title_localized, sid)
        local artist = (song_plan.song_obj and song_plan.song_obj.artist) or ""
        pcall(ark.platform.render_placeholder_cover, ph_path, {
            title = title,
            subtitle = artist,
            width = 512,
            height = 512,
            bg_top_color = "#1E2548",
            bg_bottom_color = "#12152C",
            accent_color = "#6CE4FF",
            style = "jacket_square",
        })
        -- On host/fallback render_placeholder_cover runs synchronously before callback; check file presence
        staged_jacket = "base.png"
    end

    local staged_small = nil
    if assets.small_jacket_file and assets.small_jacket_file ~= "" then
        local ext = utils.ext_lower(assets.small_jacket_file)
        if ext ~= "png" then ext = "jpg" end
        staged_small = copy_rel(assets.small_jacket_file, "base_256." .. ext)
    end

    local staged_jacket_map = {}
    if type(assets.jacket_files) == "table" then
        for rc, fname in pairs(assets.jacket_files) do
            local ext = utils.ext_lower(fname) == "png" and "png" or "jpg"
            local dst = copy_rel(fname, tostring(rc) .. "." .. ext)
            if dst then staged_jacket_map[rc] = dst end
        end
    end

    -- 4. Copy custom background(s) if included
    local staged_bg = nil
    if assets.bg_file and assets.bg_file ~= "" then
        local ext = utils.ext_lower(assets.bg_file) == "png" and "png" or "jpg"
        staged_bg = copy_rel(assets.bg_file, "bg." .. ext)
    end
    local staged_bg_map = {}
    if type(assets.bg_files) == "table" then
        for rc, fname in pairs(assets.bg_files) do
            local ext = utils.ext_lower(fname) == "png" and "png" or "jpg"
            local dst = copy_rel(fname, "bg_" .. tostring(rc) .. "." .. ext)
            if dst then staged_bg_map[rc] = dst end
        end
    end

    if not copied_any then
        return nil, "未发现可复制的谱面或音频文件"
    end

    -- 5. Commit staged directory to immutable SHA-256 revisioned asset store
    local store_item_id = "song_" .. sid
    local rec, cerr = ark.platform.store_commit(state.MOD_ID, store_item_id, stage_dir)
    if not rec then
        return nil, "提交资产库失败: " .. tostring(cerr)
    end
    if ark.platform.store_gc then
        pcall(ark.platform.store_gc, state.MOD_ID, store_item_id)
    end

    return {
        id = sid,
        pack_id = song_plan.pack_id,
        allow_existing_official_pack = (song_plan.allow_existing_official_pack == true),
        song_obj = song_plan.song_obj,
        store_item_id = store_item_id,
        directory = rec.root_dir,
        revision = rec.revision,
        aff_files = staged_affs,
        audio_filename = staged_audio or "",
        preview_audio_filename = staged_preview or "",
        audio_files = next(staged_audio_map) and staged_audio_map or nil,
        jacket_filename = staged_jacket or "",
        small_jacket_filename = staged_small or "",
        jacket_files = next(staged_jacket_map) and staged_jacket_map or nil,
        background_filename = staged_bg or "",
        background_files = next(staged_bg_map) and staged_bg_map or nil,
        rating_class = song_plan.rating_class or 2,
        declared_class_mask = song_plan.declared_class_mask or 0,
        keep_local_scores = (state.settings.score_policy ~= "not_saved"),
    }
end

-- Execute a prebuilt import plan cooperatively across frames
function M.execute_plan(plan, opts, on_complete)
    opts = opts or {}
    local q = state.runtime.frame_queue
    state.runtime.import_busy = true
    state.runtime.import_progress = 0
    state.runtime.import_status = "正在准备导入..."

    local summary = {
        packs_imported = 0,
        songs_imported = 0,
        songs_incomplete = 0,
        failed = {},
        notes = utils.shallow_copy(plan.notes or {}),
    }

    local total_steps = math.max(1, #plan.packs + #plan.ready_songs + 1)
    local done_steps = 0

    -- Step 1: Register packs (1 per frame)
    for _, pack_plan in ipairs(plan.packs) do
        q:push(function()
            done_steps = done_steps + 1
            state.runtime.import_progress = math.floor((done_steps / total_steps) * 100)
            state.runtime.import_status = "导入曲包: " .. pack_plan.id
            local ok, err = store.upsert_pack({
                id = pack_plan.id,
                pack_obj = pack_plan.pack_obj,
                custom_category = store.CUSTOM_CATEGORY_ID,
                after_pack_id = "base",
            })
            if ok then
                summary.packs_imported = summary.packs_imported + 1
                if pack_plan.cover_src and pack_plan.cover_src ~= "" then
                    store.patch_pack_cover(pack_plan.id, pack_plan.cover_src)
                end
            else
                summary.failed[#summary.failed + 1] = pack_plan.id .. ": " .. tostring(err)
            end
        end, "import_pack_" .. pack_plan.id)
    end

    -- Step 2: Stage + commit + hot-register ready songs (1 per frame to stay under 120Hz budget!)
    for _, song_plan in ipairs(plan.ready_songs) do
        q:push(function()
            done_steps = done_steps + 1
            state.runtime.import_progress = math.floor((done_steps / total_steps) * 100)
            state.runtime.import_status = "导入曲目: " .. song_plan.song_id
            local staged_rec, serr = stage_and_commit_song(song_plan)
            if not staged_rec then
                summary.failed[#summary.failed + 1] = song_plan.song_id .. ": " .. tostring(serr)
                return
            end
            local ok, uerr = store.upsert_song(staged_rec, false)
            if ok then
                summary.songs_imported = summary.songs_imported + 1
            else
                summary.failed[#summary.failed + 1] = song_plan.song_id .. ": " .. tostring(uerr)
            end
        end, "import_song_" .. song_plan.song_id)
    end

    -- Step 3: Enqueue incomplete songs into persistent completion queue & finalize
    q:push(function()
        for _, inc in ipairs(plan.incomplete_songs or {}) do
            summary.songs_incomplete = summary.songs_incomplete + 1
            state.data.incomplete_queue[#state.data.incomplete_queue + 1] = {
                id = inc.song_id,
                pack_id = inc.pack_id,
                song_obj = inc.song_obj,
                assets = inc.assets,
                missing_required = inc.missing_required,
                repair_notes = inc.repair_notes,
                created_at = utils.now_ms(),
            }
        end

        state.save(true)
        query.invalidate()
        state.runtime.import_busy = false
        state.runtime.import_progress = 100
        state.runtime.import_status = ""

        if opts.release_stage and ark.platform and ark.platform.release_import_stage then
            pcall(ark.platform.release_import_stage, opts.release_stage)
        end

        if #plan.nested_archives > 0 and not opts.no_recurse_zip then
            -- Queue nested archives inside the folder automatically
            for _, zpath in ipairs(plan.nested_archives) do
                M.import_zip(zpath, { no_recurse_zip = true })
            end
        end

        local msg = string.format("导入完成：%d 曲包，%d 曲目", summary.packs_imported, summary.songs_imported)
        if summary.songs_incomplete > 0 then
            msg = msg .. string.format("，%d 首待补全", summary.songs_incomplete)
        end
        if #summary.failed > 0 then
            msg = msg .. string.format("，%d 失败", #summary.failed)
        end
        state.notify(msg, 3.5)
        if on_complete then on_complete(summary) end
    end, "import_finalize")
end

-- Build JSON-serializable preview payload for interactive Import Confirmation & Pack Selection Modal
function M.build_preview_payload(plan_id, plan, source_label)
    local diff_names = { [0] = "PST", [1] = "PRS", [2] = "FTR", [3] = "BYD", [4] = "ETR" }
    local function summarize_song(ev)
        local obj = ev.song_obj or {}
        local diffs = {}
        for _, d in ipairs(obj.difficulties or {}) do
            local rc = tonumber(d.ratingClass or d.rating_class) or 2
            local r = tonumber(d.rating)
            if r == nil or r >= 0 then
                local rp = (d.ratingPlus == true or d.rating_plus == true)
                local alias = tonumber(d.ratingClassAlias or d.rating_class_alias) or 0
                local dname = (rc == 3 and alias == 1) and "INS" or (diff_names[rc] or tostring(rc))
                diffs[#diffs + 1] = {
                    rc = rc,
                    alias = (alias ~= 0) and alias or nil,
                    name = dname,
                    label = utils.format_rating(r or 0, rp),
                }
            end
        end
        local a = ev.assets or {}
        return {
            song_id = ev.song_id,
            title = utils.pick_localized(obj.title_localized, ev.song_id),
            artist = tostring(obj.artist or "Unknown Artist"),
            bpm = tostring(obj.bpm or "?"),
            side = tonumber(obj.side) or 0,
            diffs = diffs,
            raw_set = tostring(ev.raw_set or ""),
            target_pack_id = tostring(ev.pack_id or store.DEFAULT_PACK_ID),
            set_status = tostring(ev.set_status or "existing"),
            repair_notes = ev.repair_notes or {},
            missing_required = ev.missing_required or {},
            has_jacket = (type(a.jacket_file) == "string" and a.jacket_file ~= ""),
            has_audio = (type(a.audio_file) == "string" and a.audio_file ~= ""),
            has_preview = (type(a.preview_audio) == "string" and a.preview_audio ~= ""),
        }
    end

    local packs_out = {}
    for _, pk in ipairs(plan.packs or {}) do
        local pobj = pk.pack_obj or {}
        packs_out[#packs_out + 1] = {
            id = pk.id,
            name = utils.pick_localized(pobj.name_localized, pk.id),
            section = tostring(pobj.section or "custom"),
            auto_created = (pk.auto_created == true),
            has_cover = (type(pk.cover_src) == "string" and pk.cover_src ~= ""),
            notes = pk.notes or {},
        }
    end
    local ready_out = {}
    for _, s in ipairs(plan.ready_songs or {}) do
        ready_out[#ready_out + 1] = summarize_song(s)
    end
    local inc_out = {}
    for _, s in ipairs(plan.incomplete_songs or {}) do
        inc_out[#inc_out + 1] = summarize_song(s)
    end
    local total_songs = #ready_out + #inc_out
    return {
        plan_id = plan_id,
        source_label = tostring(source_label or ""),
        is_single_song = (total_songs == 1 and not plan.has_packlist),
        has_packlist = (plan.has_packlist == true),
        has_shared_songlist = (plan.has_shared_songlist == true),
        shared_songlist_count = tonumber(plan.shared_songlist_count) or 0,
        matched_shared_count = tonumber(plan.matched_shared_count) or 0,
        unmatched_shared_count = tonumber(plan.unmatched_shared_count) or 0,
        nested_archive_count = #(plan.nested_archives or {}),
        packs = packs_out,
        ready_songs = ready_out,
        incomplete_songs = inc_out,
        notes = plan.notes or {},
        available_packs = list_visible_target_packs(),
    }
end

-- Prepare an import plan for interactive user review (instead of blindly committing!)
function M.prepare_plan_from_directory(dir_path, opts, on_ready)
    opts = opts or {}
    if not dir_path or dir_path == "" then
        if on_ready then on_ready(nil, "目录路径为空") end
        return false
    end
    state.runtime.import_busy = true
    state.runtime.import_status = "正在扫描曲目与曲包信息..."
    state.runtime.import_progress = 20

    state.runtime.frame_queue:push(function()
        local official_packs, official_songs, existing_custom_packs = collect_official_sets()
        utils.yield_checkpoint()
        local scan = scanner.scan_directory(dir_path)
        utils.yield_checkpoint()
        local plan = scanner.build_import_plan(scan, {
            official_pack_ids = official_packs,
            official_song_ids = official_songs,
            existing_custom_pack_ids = existing_custom_packs,
            default_section = state.settings.default_pack_section or "custom",
            default_pack_id = store.DEFAULT_PACK_ID,
        })
        utils.yield_checkpoint()
        state.runtime.import_busy = false
        state.runtime.import_status = ""
        state.runtime.import_progress = 0

        if #plan.packs == 0 and #plan.ready_songs == 0 and #plan.incomplete_songs == 0 and #plan.nested_archives == 0 then
            if opts.release_stage and ark.platform and ark.platform.release_import_stage then
                pcall(ark.platform.release_import_stage, opts.release_stage)
            end
            state.notify("未在所选内容中发现谱面 (.aff)、曲目或压缩包", 3.0)
            if on_ready then on_ready(nil, "未发现可导入的谱面或曲目") end
            return
        end

        job_seq = job_seq + 1
        local pid = "plan_" .. tostring(utils.now_ms()) .. "_" .. tostring(job_seq)
        local src_label = opts.source_label or utils.basename(dir_path)
        local preview = M.build_preview_payload(pid, plan, src_label)
        state.runtime.pending_import_plan = {
            id = pid,
            plan = plan,
            opts = opts,
            source_label = src_label,
            preview = preview,
        }
        if on_ready then on_ready(preview, nil) end
    end, "prepare_import_dir", function(err)
        state.runtime.import_busy = false
        state.runtime.import_status = ""
        state.runtime.import_progress = 0
        if on_ready then on_ready(nil, "扫描曲目出错: " .. tostring(err)) end
    end)
    return true
end

function M.prepare_plan_from_zip(zip_path, opts, on_ready)
    opts = opts or {}
    if not zip_path or zip_path == "" then
        if on_ready then on_ready(nil, "压缩包路径为空") end
        return false
    end
    if not ark.platform or not ark.platform.extract_zip_secure then
        state.notify("当前运行时缺少 extract_zip_secure", 3.0)
        if on_ready then on_ready(nil, "缺少 extract_zip_secure") end
        return false
    end
    state.runtime.import_busy = true
    state.runtime.import_status = "正在安全解压并解析曲目信息..."
    state.runtime.import_progress = 12

    state.runtime.frame_queue:push(function()
        local extract_dir = make_work_dir("unzip")
        local ok, fcount_or_err = ark.platform.extract_zip_secure(zip_path, extract_dir)
        if not ok then
            state.runtime.import_busy = false
            state.runtime.import_status = ""
            state.runtime.import_progress = 0
            state.notify("解压失败: " .. tostring(fcount_or_err), 3.5)
            if on_ready then on_ready(nil, "解压失败: " .. tostring(fcount_or_err)) end
            return
        end
        opts.source_label = opts.source_label or utils.basename(zip_path)
        M.prepare_plan_from_directory(extract_dir, opts, on_ready)
    end, "prepare_import_zip", function(err)
        state.runtime.import_busy = false
        state.runtime.import_status = ""
        state.runtime.import_progress = 0
        if on_ready then on_ready(nil, "解压出错: " .. tostring(err)) end
    end)
    return true
end

function M.commit_pending_plan(plan_id, overrides, on_complete)
    local pending = state.runtime.pending_import_plan
    if not pending or (plan_id and plan_id ~= "" and pending.id ~= plan_id) then
        return false, "待确认的导入任务已过期，请重新选择文件"
    end
    state.runtime.pending_import_plan = nil
    overrides = type(overrides) == "table" and overrides or {}

    local plan = pending.plan
    local opts = pending.opts or {}
    local idx = query.ensure_index(utils.yield_checkpoint)
    local official_packs = collect_official_sets()

    -- Optional inline new pack creation right from the Import Confirmation modal
    local chosen_global = tostring(overrides.target_pack_id or "")
    if type(overrides.create_pack) == "table" and tostring(overrides.create_pack.id or "") ~= "" then
        local np = overrides.create_pack
        local new_pid = utils.sanitize_id(tostring(np.id), "pack")
        if new_pid ~= "" and not official_packs[new_pid] then
            local ok_cp, err_cp = store.upsert_pack({
                id = new_pid,
                pack_obj = {
                    id = new_pid,
                    name_localized = { en = tostring(np.name or new_pid), ["zh-Hans"] = tostring(np.name or new_pid) },
                    description_localized = { en = "Imported via Chart Studio", ["zh-Hans"] = "星曜曲库导入创建" },
                    section = tostring(np.section or "custom"),
                },
            })
            if not ok_cp then return false, tostring(err_cp or "创建目标曲包失败") end
            chosen_global = new_pid
        end
    end

    local per_song = type(overrides.song_pack_overrides) == "table" and overrides.song_pack_overrides or {}
    local referenced_packs = {}

    local function apply_override(ev)
        local ov = per_song[ev.song_id]
        if type(ov) ~= "string" or ov == "" then ov = chosen_global end
        if ov ~= "" and ov ~= "__keep_planned__" then
            ev.pack_id = ov
            if ev.song_obj then ev.song_obj.set = ov end
            -- Allow placing custom song directly into an existing non-hidden official pack when explicitly selected!
            local pk = idx.pack_by_id[ov]
            if pk and not pk.is_custom and not pk.is_hidden then
                ev.allow_existing_official_pack = true
            end
        end
        referenced_packs[ev.pack_id] = true
    end

    for _, s in ipairs(plan.ready_songs or {}) do apply_override(s) end
    for _, s in ipairs(plan.incomplete_songs or {}) do apply_override(s) end

    -- Prune auto_created packs that the user redirected away from (never create unused ghost packs!)
    local kept_packs = {}
    for _, pk in ipairs(plan.packs or {}) do
        if not pk.auto_created or referenced_packs[pk.id] then
            kept_packs[#kept_packs + 1] = pk
        end
    end
    plan.packs = kept_packs

    if referenced_packs[store.DEFAULT_PACK_ID] then
        store.ensure_default_pack()
    end

    M.execute_plan(plan, opts, on_complete)
    return true
end

function M.cancel_pending_plan(plan_id)
    local pending = state.runtime.pending_import_plan
    if not pending then return true end
    if plan_id and plan_id ~= "" and pending.id ~= plan_id then return true end
    state.runtime.pending_import_plan = nil
    if pending.opts and pending.opts.release_stage and ark.platform and ark.platform.release_import_stage then
        pcall(ark.platform.release_import_stage, pending.opts.release_stage)
    end
    return true
end

-- Import an extracted or user-picked directory (non-interactive / dropzone path)
function M.import_directory(dir_path, opts, on_complete)
    if not dir_path or dir_path == "" then
        if on_complete then on_complete({ failed = { "目录路径为空" } }) end
        return false
    end
    state.runtime.import_busy = true
    state.runtime.import_status = "正在分析目录结构..."

    state.runtime.frame_queue:push(function()
        local official_packs, official_songs, existing_custom_packs = collect_official_sets()
        utils.yield_checkpoint()
        local scan = scanner.scan_directory(dir_path)
        utils.yield_checkpoint()
        local plan = scanner.build_import_plan(scan, {
            official_pack_ids = official_packs,
            official_song_ids = official_songs,
            existing_custom_pack_ids = existing_custom_packs,
            default_section = state.settings.default_pack_section or "custom",
            default_pack_id = store.DEFAULT_PACK_ID,
        })
        utils.yield_checkpoint()
        if #plan.packs == 0 and #plan.ready_songs == 0 and #plan.incomplete_songs == 0 and #plan.nested_archives == 0 then
            state.runtime.import_busy = false
            state.runtime.import_status = ""
            state.notify("未在目录中发现谱面 (.aff)、曲目或压缩包", 3.0)
            if on_complete then on_complete({ packs_imported = 0, songs_imported = 0, songs_incomplete = 0, failed = {} }) end
            return
        end
        if #plan.packs == 0 and #plan.ready_songs > 0 then
            store.ensure_default_pack()
        end
        M.execute_plan(plan, opts, on_complete)
    end, "scan_dir")
    return true
end

-- Extract a ZIP / .arcpkg securely and run smart import
function M.import_zip(zip_path, opts, on_complete)
    if not zip_path or zip_path == "" then return false end
    if not ark.platform or not ark.platform.extract_zip_secure then
        state.notify("当前运行时缺少 extract_zip_secure", 3.0)
        return false
    end
    state.runtime.import_busy = true
    state.runtime.import_status = "正在安全解压压缩包..."

    state.runtime.frame_queue:push(function()
        local extract_dir = make_work_dir("unzip")
        local ok, fcount_or_err = ark.platform.extract_zip_secure(zip_path, extract_dir)
        if not ok then
            state.runtime.import_busy = false
            state.runtime.import_status = ""
            state.notify("解压失败: " .. tostring(fcount_or_err), 3.5)
            if on_complete then on_complete({ failed = { tostring(fcount_or_err) } }) end
            return
        end
        M.import_directory(extract_dir, opts, on_complete)
    end, "extract_zip")
    return true
end

-- Complete an entry from state.data.incomplete_queue after user supplies missing info/assets
function M.complete_incomplete(draft_index, updates, on_complete)
    local draft = state.data.incomplete_queue[draft_index]
    if not draft then return false, "待补全条目不存在" end

    local song_obj = utils.deep_copy(draft.song_obj or {})
    local assets = utils.deep_copy(draft.assets or { aff_files = {} })

    if updates then
        if updates.song_id and updates.song_id ~= "" then song_obj.id = updates.song_id end
        if updates.title and updates.title ~= "" then
            song_obj.title_localized = song_obj.title_localized or {}
            song_obj.title_localized.en = updates.title
            song_obj.title_localized["zh-Hans"] = updates.title
        end
        if updates.artist and updates.artist ~= "" then song_obj.artist = updates.artist end
        if updates.bpm and updates.bpm ~= "" then
            song_obj.bpm = updates.bpm
            song_obj.bpm_base = tonumber(updates.bpm:match("(%d+%.?%d*)")) or song_obj.bpm_base or 120
        end
        if updates.pack_id and updates.pack_id ~= "" then song_obj.set = updates.pack_id end
        if updates.aff_path and updates.aff_path ~= "" then
            assets.aff_files = assets.aff_files or {}
            assets.aff_files[updates.rating_class or 2] = updates.aff_path
        end
        if updates.audio_path and updates.audio_path ~= "" then
            assets.audio_file = updates.audio_path
        end
        if updates.jacket_path and updates.jacket_path ~= "" then
            assets.jacket_file = updates.jacket_path
        end
    end

    local official_packs, official_songs = collect_official_sets()
    local eval = repair.repair_and_validate_song(song_obj, assets, {
        official_song_ids = official_songs,
        official_pack_ids = official_packs,
        default_pack_id = store.DEFAULT_PACK_ID,
        folder_name = song_obj.id or draft.id,
    })
    eval.assets = assets

    if not eval.ok_min_playable then
        draft.song_obj = eval.song_obj
        draft.assets = assets
        draft.missing_required = eval.missing_required
        state.save(true)
        return false, "仍缺少必要文件: " .. table.concat(eval.missing_required, " / ")
    end

    store.ensure_default_pack()
    local staged_rec, serr = stage_and_commit_song(eval)
    if not staged_rec then return false, serr end
    local ok, uerr = store.upsert_song(staged_rec, false)
    if not ok then return false, uerr end

    table.remove(state.data.incomplete_queue, draft_index)
    state.save(true)
    query.invalidate()
    state.notify("已补全并导入曲目: " .. eval.song_id, 2.8)
    if on_complete then on_complete(eval) end
    return true, eval
end

-- Dropzone management + watch_store auto-detection
function M.ensure_dropzone()
    if not ark or not ark.platform or not ark.platform.ensure_import_dropzone then return "" end
    local ok, dz = pcall(ark.platform.ensure_import_dropzone)
    if ok and type(dz) == "string" and dz ~= "" then
        state.runtime.dropzone_path = dz
        return dz
    end
    return ""
end

function M.count_dropzone_items()
    local dz = state.runtime.dropzone_path
    if dz == "" then dz = M.ensure_dropzone() end
    if dz == "" or not ark.platform.import_entries then return 0, {} end
    local entries = ark.platform.import_entries(dz)
    if type(entries) ~= "table" then return 0, {} end
    local items = {}
    for name, kind in pairs(entries) do
        if name:sub(1, 1) ~= "." and name ~= "__MACOSX" then
            items[#items + 1] = { name = name, kind = kind, path = utils.join_path(dz, name) }
        end
    end
    table.sort(items, function(a, b) return a.name < b.name end)
    state.runtime.dropzone_pending_count = #items
    return #items, items
end

function M.import_dropzone(on_complete)
    local count, items = M.count_dropzone_items()
    if count == 0 then
        state.notify("暂存目录 (dropzone) 中暂无待导入文件", 2.5)
        if on_complete then on_complete({ packs_imported = 0, songs_imported = 0, songs_incomplete = 0, failed = {} }) end
        return false
    end
    local has_loose = false
    for _, it in ipairs(items) do
        local ext = utils.ext_lower(it.name)
        if it.kind == "file" and (ext == "zip" or ext == "arcpkg") then
            M.import_zip(it.path, {}, on_complete)
        else
            has_loose = true
        end
    end
    if has_loose then
        M.import_directory(state.runtime.dropzone_path, {}, on_complete)
    end
    return true
end

function M.setup_dropzone_watch(on_change)
    M.teardown_dropzone_watch()
    if not state.settings.watch_dropzone then return end
    if not ark or not ark.platform or not ark.platform.watch_store then return end
    local dz = M.ensure_dropzone()
    if dz == "" then return end
    M.count_dropzone_items()
    local ok, wid = pcall(ark.platform.watch_store, {
        key = "chart_studio_dropzone",
        path = dz,
        poll_interval_ms = 2000,
        recursive = false,
        emit_initial = false,
    }, function(ev)
        M.count_dropzone_items()
        if ev and type(ev.added) == "table" and #ev.added > 0 then
            state.notify("检测到 dropzone 新增 " .. #ev.added .. " 个待导入项，可在导入中心一键导入", 3.5)
            if on_change then on_change(ev) end
        end
    end)
    if ok and wid and wid ~= 0 then
        state.runtime.dropzone_watch_id = wid
    end
end

function M.teardown_dropzone_watch()
    if state.runtime.dropzone_watch_id ~= 0 and ark and ark.platform and ark.platform.unwatch_store then
        pcall(ark.platform.unwatch_store, state.runtime.dropzone_watch_id)
    end
    state.runtime.dropzone_watch_id = 0
end

-- Interactive OS pickers (SAF / iOS Files)
function M.pick_and_import_zip(on_complete)
    if not ark.platform or not ark.platform.pick_file then
        state.notify("当前平台不支持系统文件选择器，请将压缩包放入 dropzone", 3.5)
        return
    end
    ark.platform.pick_file("*/*", function(ok, staged_path, err)
        if not ok or not staged_path or staged_path == "" then
            if err and err ~= "" then state.notify("文件选择已取消: " .. tostring(err), 2.5) end
            return
        end
        M.import_zip(staged_path, { release_stage = utils.dirname(staged_path) }, on_complete)
    end)
end

function M.pick_and_import_directory(on_complete)
    if not ark.platform or not ark.platform.pick_directory then
        state.notify("当前平台不支持目录选择器，请将曲包文件夹放入 dropzone", 3.5)
        return
    end
    ark.platform.pick_directory(function(ok, staged_dir, err)
        if not ok or not staged_dir or staged_dir == "" then
            if err and err ~= "" then state.notify("目录选择已取消: " .. tostring(err), 2.5) end
            return
        end
        M.import_directory(staged_dir, { release_stage = staged_dir }, on_complete)
    end)
end

function M.pick_and_prepare_zip(on_ready)
    if not ark.platform or not ark.platform.pick_file then
        state.notify("当前平台不支持系统文件选择器，请将压缩包放入 dropzone", 3.5)
        return
    end
    ark.platform.pick_file("*/*", function(ok, staged_path, err)
        if not ok or not staged_path or staged_path == "" then
            if err and err ~= "" then state.notify("文件选择已取消: " .. tostring(err), 2.5) end
            return
        end
        M.prepare_plan_from_zip(staged_path, {
            release_stage = utils.dirname(staged_path),
            source_label = utils.basename(staged_path),
        }, on_ready)
    end)
end

function M.pick_and_prepare_directory(on_ready)
    if not ark.platform or not ark.platform.pick_directory then
        state.notify("当前平台不支持目录选择器，请将曲包文件夹放入 dropzone", 3.5)
        return
    end
    ark.platform.pick_directory(function(ok, staged_dir, err)
        if not ok or not staged_dir or staged_dir == "" then
            if err and err ~= "" then state.notify("目录选择已取消: " .. tostring(err), 2.5) end
            return
        end
        M.prepare_plan_from_directory(staged_dir, {
            release_stage = staged_dir,
            source_label = utils.basename(staged_dir),
        }, on_ready)
    end)
end

return M
