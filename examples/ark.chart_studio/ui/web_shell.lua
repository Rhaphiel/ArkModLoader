-- =============================================================================
-- ui/web_shell.lua — Native Offline WebView Controller & JSON-RPC Bridge
-- for 星曜曲库 (ark.chart_studio).
--
-- Reuses 100% of core/*, catalog/*, importer/*, and bridge/* business logic,
-- exposing a lean JSON-RPC surface (`window.arkWeb.invoke` / `on`) to the
-- modern HTML5/CSS3/JS frontend in `web/`.
-- =============================================================================

local utils = require("core.utils")
local state = require("core.state")
local theme = require("core.theme")
local store = require("catalog.store")
local query = require("catalog.query")
local pipeline = require("importer.pipeline")
local audio_preview = require("bridge.audio_preview")
local extensions = require("bridge.extensions")
local main_menu = require("bridge.main_menu")
local mod_dock = require("bridge.mod_dock")

local M = {}

local web = {
    handle = 0,
    scene_root = 0,
    host_mode = nil,
    close_custom_scene_cb = nil,
    unmount_cb = nil,
    rescan_conflicts_cb = nil,
    mount_passthrough_pill_cb = nil,
    last_toast_pushed = "",
    last_import_sig = "",
    last_catalog_rev = -1,
    last_mutation = -1,
    last_audio_push_ms = 0,
    last_audio_playing = false,
    dock_map = {},
    sfx_resolved = {},
    jobs = {},
}

local SEMANTIC_SFX_CANDIDATES = {
    pack_open = { "audio/item_click.wav" },
    start     = { "audio/start.wav", "audio/shutter_close.wav", "audio/item_click.wav" },
    back      = { "audio/cancel.wav", "audio/item_click.wav" },
    song      = { "audio/song_select.wav", "audio/item_click.wav" },
    diff      = { "audio/item_click.wav" },
    fav       = { "audio/item_click.wav" },
    modal     = { "audio/item_click.wav" },
    tap       = { "audio/item_click.wav" },
    error     = { "audio/cancel.wav", "audio/item_click.wav" },
}

local function resolve_native_sfx_file(kind)
    local cached = web.sfx_resolved[kind]
    if cached ~= nil then
        return cached ~= false and cached or nil
    end
    local cands = SEMANTIC_SFX_CANDIDATES[kind] or SEMANTIC_SFX_CANDIDATES.tap
    if ark and ark.vfs and (ark.vfs.resolve_host_path or ark.vfs.describe_asset) then
        for _, vpath in ipairs(cands) do
            if ark.vfs.resolve_host_path then
                local ok, hp = pcall(ark.vfs.resolve_host_path, vpath)
                if ok and type(hp) == "string" and hp ~= "" then
                    if hp:sub(1, 7) == "assets/" then hp = "file:///android_asset/" .. hp:sub(8) end
                    web.sfx_resolved[kind] = hp
                    return hp
                end
            end
            if ark.vfs.describe_asset then
                local ok, desc = pcall(ark.vfs.describe_asset, vpath)
                if ok and type(desc) == "table" and desc.exists then
                    local hp = (type(desc.host_path) == "string" and desc.host_path ~= "") and desc.host_path or ("file:///android_asset/" .. vpath)
                    if hp:sub(1, 7) == "assets/" then hp = "file:///android_asset/" .. hp:sub(8) end
                    web.sfx_resolved[kind] = hp
                    return hp
                end
            end
        end
    end
    web.sfx_resolved[kind] = false
    return nil
end

local function play_semantic_sfx(payload)
    if state.data.ui.web_sfx == "off" then return end
    local vol_pct = tonumber(payload and payload.volume)
    if vol_pct == nil then
        vol_pct = (tonumber(state.data.ui.web_sfx_volume) or 75) / 100.0
    end
    vol_pct = utils.clamp(vol_pct, 0.0, 1.5)
    if vol_pct <= 0.005 then return end
    local kind = (type(payload) == "table" and type(payload.kind) == "string" and payload.kind) or "tap"
    local fallback_id = (type(payload) == "table" and tonumber(payload.id)) or 13
    if ark and ark.audio and ark.audio.play_sfx_file then
        local path = resolve_native_sfx_file(kind)
        if path then
            local base = (kind == "start") and 1.35 or 1.05
            local ok, played = pcall(ark.audio.play_sfx_file, path, false, utils.clamp(base * vol_pct, 0.0, 2.5))
            if ok and played then return end
        end
    end
    if ark and ark.ui and ark.ui.play_sfx then
        pcall(ark.ui.play_sfx, fallback_id)
    end
end

function M.get_ui_mode()
    return "webview"
end

function M.should_use_webview()
    return (ark and ark.webview and ark.webview.is_available and ark.webview.is_available()) == true
end

function M.is_open()
    return web.handle ~= 0 and ark and ark.webview and ark.webview.is_open and ark.webview.is_open(web.handle)
end

function M.handle()
    return web.handle
end

local function post_event(ev, payload)
    if M.is_open() and ark.webview.post_message then
        pcall(ark.webview.post_message, web.handle, ev, payload or {})
    end
end

function M.push_refresh(reason)
    post_event("studio:refresh", { reason = tostring(reason or "refresh") })
end

-- Build ordered VFS candidate URLs for song jackets (resolved by WebViewService /_ark/vfs/)
local function build_song_jacket_urls(song, diff, thumb)
    local sid = song.id
    local rc = tonumber(diff) or 2
    local rev = tostring(store.mutation_counter)
    local urls = {}
    local seen = {}
    local function add_vfs(vpath)
        if not vpath or vpath == "" or seen[vpath] then return end
        seen[vpath] = true
        urls[#urls + 1] = "../_ark/vfs/" .. vpath .. "?r=" .. rev
    end

    local d_info = song.diffs_by_rc and song.diffs_by_rc[rc]
    local has_override = (d_info and d_info.jacket_override) or (rc == 3)
    if has_override then
        local ds = tostring(rc)
        if thumb then
            add_vfs("songs/" .. sid .. "/1080_" .. ds .. "_256.jpg")
            add_vfs("songs/" .. sid .. "/" .. ds .. "_256.jpg")
            add_vfs("songs/dl_" .. sid .. "/1080_" .. ds .. "_256.jpg")
        end
        add_vfs("songs/" .. sid .. "/1080_" .. ds .. ".jpg")
        add_vfs("songs/" .. sid .. "/" .. ds .. ".jpg")
        add_vfs("songs/dl_" .. sid .. "/1080_" .. ds .. ".jpg")
    end

    if thumb then
        add_vfs("songs/" .. sid .. "/1080_base_256.jpg")
        add_vfs("songs/" .. sid .. "/base_256.jpg")
        add_vfs("songs/" .. sid .. "/base_256.png")
        add_vfs("songs/dl_" .. sid .. "/1080_base_256.jpg")
        add_vfs("songs/dl_" .. sid .. "/base_256.jpg")
    end
    add_vfs("songs/" .. sid .. "/1080_base.jpg")
    add_vfs("songs/" .. sid .. "/base.jpg")
    add_vfs("songs/" .. sid .. "/base.png")
    add_vfs("songs/dl_" .. sid .. "/1080_base.jpg")
    add_vfs("songs/dl_" .. sid .. "/base.jpg")
    urls[#urls + 1] = "art/cover_default.jpg"
    return urls
end

local function serialize_difficulties(song)
    local out = {}
    local lock_map = song.diff_lock_map or {}
    for rc = 0, 4 do
        local d = song.diffs_by_rc and song.diffs_by_rc[rc]
        if d then
            local ls = lock_map[rc]
            local alias = tonumber(d.rating_class_alias or d.ratingClassAlias) or 0
            out[#out + 1] = {
                rating_class = rc,
                rating_class_alias = alias,
                name = theme.diff_name(rc, alias),
                rating = tonumber(d.rating) or 0,
                rating_plus = (d.rating_plus == true or d.ratingPlus == true),
                label = utils.format_rating(d.rating, d.rating_plus or d.ratingPlus),
                chart_designer = tostring(d.chart_designer or d.chartDesigner or ""),
                jacket_designer = tostring(d.jacket_designer or d.jacketDesigner or ""),
                jacket_override = (d.jacket_override == true or d.jacketOverride == true),
                audio_override = (d.audio_override == true or d.audioOverride == true),
                unlocked = (not ls) or (ls.unlocked ~= false),
                downloaded = (not ls) or (ls.downloaded ~= false),
                locked = (ls ~= nil and ls.locked == true),
                lock_reason = (ls and ls.reason) or "",
            }
        end
    end
    return out
end

local function serialize_song_summary(s, active_diff)
    local best_diff = query.pick_best_diff(s, active_diff)
    local pb = query.get_pb(s.id, best_diff)
    local pb_by_diff = {}
    local has_any_pb = false
    local lock_map = s.diff_lock_map or {}
    local diffs = {}
    for rc = 0, 4 do
        local d = s.diffs_by_rc and s.diffs_by_rc[rc]
        if d then
            local jo = (d.jacket_override == true or d.jacketOverride == true)
            local ls = lock_map[rc]
            local alias = tonumber(d.rating_class_alias or d.ratingClassAlias) or 0
            local dpb = query.get_pb(s.id, rc)
            if dpb then
                has_any_pb = true
                pb_by_diff[tostring(rc)] = {
                    score = dpb.score,
                    score_text = utils.format_score(dpb.score),
                    grade = dpb.grade or "",
                    lamp = dpb.lamp or "none",
                }
            end
            diffs[#diffs + 1] = {
                rc = rc,
                alias = (alias ~= 0) and alias or nil,
                name = theme.diff_name(rc, alias),
                rating = tonumber(d.rating) or 0,
                plus = (d.rating_plus == true or d.ratingPlus == true),
                label = utils.format_rating(d.rating, d.rating_plus or d.ratingPlus),
                jacket_override = jo or nil,
                unlocked = (not ls) or (ls.unlocked ~= false),
                downloaded = (not ls) or (ls.downloaded ~= false),
                locked = (ls ~= nil and ls.locked == true) or nil,
                lock_reason = (ls and ls.reason ~= "" and ls.reason) or nil,
            }
        end
    end
    local song_tags = state.data.tags[s.id]
    return {
        id = s.id,
        title = s.title,
        artist = s.artist,
        bpm = s.bpm,
        bpm_base = s.bpm_base,
        pack_id = s.pack_id,
        side = s.side,
        side_name = theme.side_name(s.side),
        date = s.date,
        is_custom = s.is_custom == true,
        remote_dl = s.remote_dl == true,
        playable = (s.playable ~= false),
        locked = (s.playable == false),
        favorite = s.favorite == true,
        max_rating = s.max_rating,
        min_rating = s.min_rating,
        diffs = diffs,
        best_diff = best_diff,
        pb = pb and {
            score = pb.score,
            score_text = utils.format_score(pb.score),
            grade = pb.grade or "",
            lamp = pb.lamp or "none",
        } or nil,
        pb_by_diff = has_any_pb and pb_by_diff or nil,
        tags = (type(song_tags) == "table" and #song_tags > 0) and song_tags or nil,
    }
end

local function build_song_detail(song_id, preferred_diff)
    local s = query.get_song(song_id)
    if not s then return nil end
    local diff = query.pick_best_diff(s, preferred_diff or state.data.ui.last_diff)
    local pk = query.get_pack(s.pack_id)
    local pb = query.get_pb(s.id, diff)
    local tele = query.get_aff_telemetry(s.id, diff)

    local editable_obj = nil
    local custom_rec = state.data.songs[s.id]
    if custom_rec and type(custom_rec.song_json) == "string" and custom_rec.song_json ~= "" then
        editable_obj = utils.json_decode(custom_rec.song_json)
    end
    if not editable_obj and s.is_custom and ark and ark.catalog and ark.catalog.read_record_json then
        local ok, raw = pcall(ark.catalog.read_record_json, "song", s.id)
        if ok and type(raw) == "string" and raw ~= "" then
            editable_obj = utils.json_decode(raw)
        end
    end

    local has_replay = false
    local ext = state.runtime.extensions or {}
    if ext.replay and ext.replay.installed and ark and ark.replay then
        if ark.replay.get_pb then
            local ok, rpb = pcall(ark.replay.get_pb, s.id, diff)
            if ok and type(rpb) == "table" and (rpb.id or rpb.replay_id or rpb.path) then
                has_replay = true
            end
        end
    end

    local active_ls = s.diff_lock_map and s.diff_lock_map[diff] or nil
    local active_downloaded = (s.is_custom == true) or (tele ~= nil) or (not active_ls) or (active_ls.downloaded ~= false)
    local active_unlocked = (s.is_custom == true) or (not active_ls) or (active_ls.unlocked ~= false)
    local active_playable = active_downloaded and active_unlocked
    local active_lock_reason = (not active_downloaded) and "undownloaded" or ((not active_unlocked) and "locked" or "")

    return {
        id = s.id,
        title = s.title,
        artist = s.artist,
        bpm = s.bpm,
        bpm_base = s.bpm_base,
        pack_id = s.pack_id,
        pack_name = pk and pk.name or s.pack_id,
        pack_hidden = pk and pk.is_hidden == true or false,
        side = s.side,
        side_name = theme.side_name(s.side),
        bg = s.bg,
        version = s.version,
        date = s.date,
        audio_preview = s.audio_preview,
        audio_preview_end = s.audio_preview_end,
        audio_preview_text = utils.format_duration(s.audio_preview) .. " - " .. utils.format_duration(s.audio_preview_end),
        remote_dl = s.remote_dl == true,
        playable = active_playable,
        locked = not active_playable,
        lock_reason = active_lock_reason,
        is_custom = s.is_custom == true,
        favorite = s.favorite == true,
        active_diff = diff,
        difficulties = serialize_difficulties(s),
        pb = pb and {
            score = pb.score,
            score_text = utils.format_score(pb.score),
            grade = pb.grade or "",
            lamp = pb.lamp or "none",
            replay_id = pb.replay_id,
        } or nil,
        telemetry = tele and {
            audio_offset = tele.audio_offset,
            tap = tele.tap,
            hold = tele.hold,
            arc = tele.arc,
            arctap = tele.arctap,
            skyline = tele.skyline,
            total_objects = tele.total_objects,
            timing_events = tele.timing_events,
            camera_events = tele.camera_events,
            scenecontrol_events = tele.scenecontrol_events,
            bpm_main = tele.bpm_main,
            bpm_min = tele.bpm_min,
            bpm_max = tele.bpm_max,
            duration_ms = tele.duration_ms,
            duration_text = utils.format_duration(tele.duration_ms),
            avg_nps = math.floor((tele.avg_nps or 0) * 100 + 0.5) / 100,
            peak_nps = tele.peak_nps,
        } or nil,
        has_replay = has_replay,
        tags = state.data.tags[s.id] or {},
        jacket_urls = build_song_jacket_urls(s, diff, false),
        editable_song_obj = editable_obj,
        has_asset_store = (custom_rec ~= nil and type(custom_rec.store_item_id) == "string" and custom_rec.store_item_id ~= ""),
    }
end

local function build_dock_items()
    local items = mod_dock.collect_items({})
    web.dock_map = {}
    local active_mod_count = 0
    if ark and ark.modes and ark.modes.get_active_modifiers then
        local ok_m, mods = pcall(ark.modes.get_active_modifiers)
        if ok_m and type(mods) == "table" then active_mod_count = #mods end
    end
    local custom_partner_name = ""
    if ark and ark.partners and ark.partners.get_selected_custom then
        local ok_p, sel = pcall(ark.partners.get_selected_custom)
        if ok_p then
            if type(sel) == "table" then custom_partner_name = tostring(sel.name or sel.id or "")
            elseif type(sel) == "string" then custom_partner_name = sel end
        end
    end
    local auto_rec_on = false
    if ark and ark.replay and ark.replay.is_auto_record then
        local ok_r, v = pcall(ark.replay.is_auto_record)
        if ok_r then auto_rec_on = (v == true) end
    end
    local conflict_count = type(state.runtime.conflicts) == "table" and #state.runtime.conflicts or 0

    local out = {}
    for _, it in ipairs(items) do
        web.dock_map[it.id] = it
        local modal_kind = nil
        local badge = ""
        local active = false
        if it.id == "builtin.modes" then
            modal_kind = "ext_modes"
            if active_mod_count > 0 then badge = tostring(active_mod_count); active = true end
        elseif it.id == "builtin.partners" then
            modal_kind = "ext_partners"
            if custom_partner_name ~= "" then badge = "ON"; active = true end
        elseif it.id == "builtin.replay" then
            modal_kind = "ext_replay"
            if auto_rec_on then badge = "REC"; active = true end
        elseif it.id == "builtin.world_story" then
            modal_kind = "ext_world"
        elseif it.id == "builtin.diag" then
            modal_kind = "ext_diag"
        elseif it.id == "builtin.mod_settings" then
            modal_kind = "mod_settings"
        elseif it.id == "builtin.conflicts" then
            modal_kind = "conflicts"
            if conflict_count > 0 then badge = tostring(conflict_count); active = true end
        end
        out[#out + 1] = {
            id = it.id,
            title = tostring(it.title or it.id),
            order = tonumber(it.order) or 50,
            modal_kind = modal_kind,
            is_external = (modal_kind == nil),
            badge = badge,
            active = active,
        }
    end
    return out
end

local function build_incomplete_list()
    local out = {}
    for i, d in ipairs(state.data.incomplete_queue or {}) do
        local obj = d.song_obj or {}
        out[#out + 1] = {
            index = i,
            id = tostring(d.id or obj.id or ("draft_" .. i)),
            pack_id = tostring(d.pack_id or obj.set or store.DEFAULT_PACK_ID),
            title = utils.pick_localized(obj.title_localized, tostring(d.id or "")),
            artist = tostring(obj.artist or ""),
            bpm = tostring(obj.bpm or ""),
            missing_required = d.missing_required or {},
            repair_notes = d.repair_notes or {},
            has_aff = type(d.assets and d.assets.aff_files) == "table" and next(d.assets.aff_files) ~= nil,
            has_audio = type(d.assets and d.assets.audio_file) == "string" and d.assets.audio_file ~= "",
            has_jacket = type(d.assets and d.assets.jacket_file) == "string" and d.assets.jacket_file ~= "",
        }
    end
    return out
end

local function snapshot_checkpoint()
    if coroutine.isyieldable() then coroutine.yield() end
end

local function build_snapshot()
    query.refresh_history()
    local idx = query.ensure_index(snapshot_checkpoint)
    snapshot_checkpoint()
    local active_diff = tonumber(state.data.ui.last_diff) or 2

    local custom_section_labels = {}
    if type(state.data.ui.section_tabs) == "table" then
        for _, tab in ipairs(state.data.ui.section_tabs) do
            if type(tab) == "table" and type(tab.id) == "string" and tab.id ~= "" and type(tab.label) == "string" and tab.label ~= "" then
                custom_section_labels[tab.id] = tab.label
            end
        end
    end

    local visible_pack_ids = {}
    local visible_pack_count, visible_song_count = 0, 0
    local custom_song_count, custom_pack_count, hidden_pack_count = 0, 0, 0
    for _, p in ipairs(idx.packs) do
        if p.is_custom then custom_pack_count = custom_pack_count + 1 end
        if p.is_hidden then
            hidden_pack_count = hidden_pack_count + 1
        else
            visible_pack_count = visible_pack_count + 1
            visible_pack_ids[p.id] = true
        end
    end
    for _, s in ipairs(idx.songs) do
        if visible_pack_ids[s.pack_id] then
            visible_song_count = visible_song_count + 1
            if s.is_custom then custom_song_count = custom_song_count + 1 end
        end
    end

    local packs = {}
    local raw_packs = query.query_packs("all", true)
    for i, p in ipairs(raw_packs) do
        if i % 24 == 0 then snapshot_checkpoint() end
        local edit_obj = nil
        if p.is_custom and not p.is_virtual and state.data.packs[p.id] then
            edit_obj = utils.json_decode(state.data.packs[p.id].pack_json or "")
            if type(edit_obj) == "table" and type(p.section) == "string" and p.section ~= "" then
                edit_obj.section = p.section
            end
        end
        packs[#packs + 1] = {
            id = p.id,
            name = p.name,
            description = p.description or "",
            section = p.section or "arcaea",
            section_label = custom_section_labels[p.section or "arcaea"] or theme.SECTION_NAMES[p.section or "arcaea"] or (p.section or ""),
            is_virtual = p.is_virtual == true,
            is_custom = p.is_custom == true,
            is_hidden = p.is_hidden == true,
            song_count = p.song_count or 0,
            editable_pack_obj = edit_obj,
        }
    end

    local songs = {}
    for i, s in ipairs(idx.songs) do
        if i % 32 == 0 then snapshot_checkpoint() end
        songs[#songs + 1] = serialize_song_summary(s, active_diff)
    end

    -- Ensure a valid selected song
    local sel_id = state.data.ui.last_song_id or ""
    if sel_id == "" or not idx.song_by_id[sel_id] then
        local filtered = query.query_songs(state.data.ui)
        if filtered[1] then
            sel_id = filtered[1].id
            state.data.ui.last_song_id = sel_id
        elseif idx.songs[1] then
            sel_id = idx.songs[1].id
            state.data.ui.last_song_id = sel_id
        else
            sel_id = ""
        end
    end

    local dz_count = pipeline.count_dropzone_items()
    local dz_path = state.runtime.dropzone_path ~= "" and state.runtime.dropzone_path or pipeline.ensure_dropzone()

    local live_st = (ark and ark.catalog and ark.catalog.live_status and ark.catalog.live_status()) or {}
    local ext_summary = {}
    for k, v in pairs(state.runtime.extensions or {}) do
        ext_summary[k] = {
            installed = v.installed == true,
            summary = tostring(v.summary or ""),
            action_label = v.action_label,
        }
    end

    local initial_view = state.runtime.open_initial_view or "packs"
    state.runtime.open_initial_view = nil
    local auto_preview_on_open = (state.runtime.auto_preview_on_open == true)
    state.runtime.auto_preview_on_open = false

    return {
        stats = {
            total_packs = visible_pack_count,
            custom_packs = custom_pack_count,
            hidden_packs = hidden_pack_count,
            total_songs = visible_song_count,
            custom_songs = custom_song_count,
            mutation = store.mutation_counter,
        },
        initial_view = initial_view,
        auto_preview_on_open = auto_preview_on_open,
        settings = utils.shallow_copy(state.settings),
        ui = utils.shallow_copy(state.data.ui),
        packs = packs,
        songs = songs,
        selected_detail = (sel_id ~= "") and build_song_detail(sel_id, active_diff) or nil,
        audio = audio_preview.get_status(),
        dropzone = {
            path = dz_path or "",
            pending_count = dz_count or 0,
        },
        incomplete_queue = build_incomplete_list(),
        import_state = {
            busy = state.runtime.import_busy == true,
            status = state.runtime.import_status or "",
            progress = tonumber(state.runtime.import_progress) or 0,
        },
        dock_items = build_dock_items(),
        extensions = ext_summary,
        conflicts = state.runtime.conflicts or {},
        live_status = {
            live_song_count = tonumber(live_st.live_song_count) or #idx.songs,
            active_custom_songs = tonumber(live_st.active_custom_songs) or custom_song_count,
            live_pack_count = tonumber(live_st.live_pack_count) or #idx.packs,
            active_custom_packs = tonumber(live_st.active_custom_packs) or custom_pack_count,
            hidden_count = type(live_st.hidden_packs) == "table" and #live_st.hidden_packs or hidden_pack_count,
            index_swaps = tonumber(live_st.index_swaps) or 0,
            revision = tonumber(live_st.revision) or 0,
        },
        ui_mode = M.get_ui_mode(),
        host_mode = web.host_mode or "main_menu_overlay",
    }
end

local function is_chart_locally_playable(song, diff)
    if not song then return false end
    if song.is_custom then return true end
    if ark and ark.catalog and ark.catalog.read_aff then
        local ok, raw = pcall(ark.catalog.read_aff, song.id, diff)
        if ok and type(raw) == "string" and #raw > 0 then
            return true
        end
        return false
    end
    return not song.remote_dl
end

local function launch_song_from_web(song_id, diff)
    local song = query.get_song(song_id)
    if not song then return nil, "未找到曲目: " .. tostring(song_id) end
    diff = tonumber(diff) or state.data.ui.last_diff or 2
    if not song.diffs_by_rc or not song.diffs_by_rc[diff] then
        return nil, "该曲目不含所选难度谱面"
    end
    local ls = song.diff_lock_map and song.diff_lock_map[diff]
    if not song.is_custom and ls and ls.unlocked == false then
        return nil, "该难度尚未解锁，请先前往原版选曲解锁"
    end
    audio_preview.stop()
    audio_preview.release_control()

    if web.host_mode == "custom_scene"
        and state.runtime.studio_origin_scene == "SongSelectScene"
        and web.close_custom_scene_cb then
        state.runtime.pending_launch = { song_id = song.id, diff = diff }
        state.runtime.native_passthrough = false
        web.close_custom_scene_cb(false)
        return { ok = true, mode = "deferred" }
    end

    if not is_chart_locally_playable(song, diff) then
        return nil, "该官方曲目尚未下载至本地，请先切回原生选曲下载曲包"
    end

    if ark and ark.play and ark.play.launch then
        state.runtime.launching_gameplay = true
        state.runtime.launching_since_ms = utils.now_ms()
        state.runtime.return_to_studio_scene = true
        state.runtime.open_initial_view = "songs"
        state.runtime.auto_preview_on_open = true
        local ok, res, err = pcall(ark.play.launch, song.id, diff)
        if ok and res ~= false then
            -- Keep Chart Studio covering MainMenuScene while vanilla Arcaea's ~0.5s shutter closes
            -- underneath; M.on_frame() / MainMenuScene::onExit() will cleanly dismiss the WebView
            -- once vanilla's shutter covers the screen so MainMenuScene NEVER flashes through!
            return { ok = true, mode = "direct" }
        end
        state.runtime.launching_gameplay = false
        state.runtime.launching_since_ms = 0
        state.runtime.return_to_studio_scene = false
        state.runtime.auto_preview_on_open = false
        return nil, "启动游玩失败: " .. tostring(err or res)
    end
    return nil, "当前运行时缺少 ark.play.launch"
end

local function launch_replay_from_web(song_id, diff, replay_id)
    local ext = state.runtime.extensions or {}
    if not (ext.replay and ext.replay.installed and ark and ark.replay) then
        return nil, "未安装 ark.replay 回放拓展"
    end
    if not replay_id or replay_id == "" then
        if ark.replay.get_pb then
            local ok, pb = pcall(ark.replay.get_pb, song_id, diff)
            if ok and type(pb) == "table" then replay_id = pb.id or pb.replay_id or pb.path end
        end
    end
    if (not replay_id or replay_id == "") and ark.replay.list then
        local ok, list = pcall(ark.replay.list)
        if ok and type(list) == "table" then
            for _, r in ipairs(list) do
                if r.song_id == song_id and tonumber(r.difficulty) == tonumber(diff) then
                    replay_id = r.id or r.replay_id or r.path
                    break
                end
            end
        end
    end
    if replay_id and replay_id ~= "" and ark.replay.start_playback then
        audio_preview.stop()
        audio_preview.release_control()
        state.runtime.launching_gameplay = true
        state.runtime.launching_since_ms = utils.now_ms()
        state.runtime.return_to_studio_scene = true
        state.runtime.open_initial_view = "songs"
        state.runtime.auto_preview_on_open = true
        local ok, err = pcall(ark.replay.start_playback, replay_id)
        if not ok then
            state.runtime.launching_gameplay = false
            state.runtime.launching_since_ms = 0
            state.runtime.return_to_studio_scene = false
            state.runtime.auto_preview_on_open = false
            return nil, "播放回放失败: " .. tostring(err)
        end
        return { ok = true }
    end
    return nil, "该曲目当前难度暂无本地回放记录"
end

local function build_mod_settings_list()
    local mods = {}
    mods[#mods + 1] = {
        id = state.MOD_ID,
        name = "星曜曲库 (Chart Studio)",
        version = "1.3.0",
        has_cfg = true,
        is_self = true,
    }
    if ark and ark.manager and ark.manager.list_mods then
        local ok, list = pcall(ark.manager.list_mods)
        if ok and type(list) == "table" then
            for _, m in ipairs(list) do
                if type(m) == "table" and m.id and m.id ~= state.MOD_ID and m.enabled ~= false then
                    local has_cfg = false
                    if ark.settings and ark.settings.has_config then
                        local ok_h, h = pcall(ark.settings.has_config, m.id)
                        has_cfg = ok_h and (h == true)
                    end
                    mods[#mods + 1] = {
                        id = tostring(m.id),
                        name = tostring(m.name or m.id),
                        version = tostring(m.version or ""),
                        has_cfg = has_cfg,
                        is_self = false,
                    }
                end
            end
        end
    end
    return { mods = mods }
end

local function open_mod_config_from_web(mod_id, title)
    if type(mod_id) ~= "string" or mod_id == "" then
        return nil, "mod_id 无效"
    end
    local on_cfg_close = function()
        state.refresh_settings()
        post_event("studio:refresh", { reason = "settings_closed" })
    end
    if ark.webview and ark.webview.open_settings then
        local studio_theme = (state.data.ui.web_theme == "dark") and "studio_dark" or "studio_light"
        local h, err = ark.webview.open_settings(mod_id, title or "Mod 配置", {
            theme = studio_theme,
            on_close = on_cfg_close,
        })
        if h then return { ok = true, handle = h } end
        return nil, tostring(err or "无法打开设置")
    end
    if ark and ark.settings and ark.settings.open_config then
        local ok, opened = pcall(ark.settings.open_config, mod_id, web.scene_root, title or "", on_cfg_close)
        if ok and opened then
            return { ok = true }
        end
        return nil, "该 Mod 暂无可配置项: " .. mod_id
    end
    return nil, "当前运行时不支持打开该 Mod 配置"
end

local function build_ext_panel(kind)
    extensions.probe_all()
    if kind == "ext_modes" then
        if not (ark and ark.modes) then return { installed = false } end
        local mods_list = {}
        local active_set = {}
        if ark.modes.get_active_modifiers then
            local ok, a = pcall(ark.modes.get_active_modifiers)
            if ok and type(a) == "table" then
                for _, it in ipairs(a) do
                    local id = type(it) == "table" and it.id or it
                    if id then active_set[tostring(id)] = true end
                end
            end
        end
        if ark.modes.list_modifiers then
            local ok, l = pcall(ark.modes.list_modifiers)
            if ok and type(l) == "table" then
                for _, m in ipairs(l) do
                    local mid = type(m) == "table" and tostring(m.id or "") or tostring(m)
                    local mname = (type(m) == "table" and (m.name or m.title or m.id)) or mid
                    local is_on = active_set[mid] == true
                    if not is_on and ark.modes.is_modifier_enabled then
                        local ok_e, e = pcall(ark.modes.is_modifier_enabled, mid)
                        if ok_e and e == true then is_on = true end
                    end
                    mods_list[#mods_list + 1] = {
                        id = mid,
                        name = tostring(mname),
                        description = type(m) == "table" and tostring(m.description or "") or "",
                        enabled = is_on,
                    }
                end
            end
        end
        local courses = {}
        if ark.modes.list_courses then
            local ok, c = pcall(ark.modes.list_courses)
            if ok and type(c) == "table" then
                for _, it in ipairs(c) do
                    local cid = type(it) == "table" and tostring(it.id or "") or tostring(it)
                    local cname = (type(it) == "table" and (it.name or it.title or it.id)) or cid
                    courses[#courses + 1] = { id = cid, name = tostring(cname) }
                end
            end
        end
        return { installed = true, modifiers = mods_list, courses = courses }
    elseif kind == "ext_partners" then
        if not (ark and ark.partners) then return { installed = false } end
        local cur_id = ""
        if ark.partners.get_selected_custom then
            local ok_s, sel = pcall(ark.partners.get_selected_custom)
            if ok_s then
                if type(sel) == "table" then cur_id = tostring(sel.id or sel.name or "")
                elseif type(sel) == "string" then cur_id = sel end
            end
        end
        local plist = {}
        if ark.partners.list_custom then
            local ok_p, list = pcall(ark.partners.list_custom)
            if ok_p and type(list) == "table" then
                for _, p in ipairs(list) do
                    local pid = type(p) == "table" and tostring(p.id or "") or tostring(p)
                    local pname = (type(p) == "table" and (p.name or p.title or p.id)) or pid
                    plist[#plist + 1] = { id = pid, name = tostring(pname), selected = (pid ~= "" and pid == cur_id) }
                end
            end
        end
        return { installed = true, current_id = cur_id, partners = plist }
    elseif kind == "ext_replay" then
        if not (ark and ark.replay) then return { installed = false } end
        local auto_rec = false
        if ark.replay.is_auto_record then
            local ok, v = pcall(ark.replay.is_auto_record)
            if ok then auto_rec = (v == true) end
        end
        local rlist = {}
        if ark.replay.list then
            local ok, l = pcall(ark.replay.list)
            if ok and type(l) == "table" then
                for i = 1, math.min(#l, 40) do
                    local r = l[i]
                    local rc = tonumber(r.difficulty) or 2
                    rlist[#rlist + 1] = {
                        id = tostring(r.id or r.replay_id or r.path or ""),
                        song_id = tostring(r.song_id or "?"),
                        diff = rc,
                        diff_name = theme.DIFF_NAMES[rc] or "FTR",
                        score = tonumber(r.score) or 0,
                        score_text = utils.format_score(r.score),
                    }
                end
            end
        end
        return { installed = true, auto_record = auto_rec, replays = rlist }
    elseif kind == "ext_world" then
        local ext = state.runtime.extensions or {}
        return {
            world = ext.world and { installed = ext.world.installed == true, summary = ext.world.summary } or { installed = false, summary = "未安装" },
            story = ext.story and { installed = ext.story.installed == true, summary = ext.story.summary } or { installed = false, summary = "未安装" },
        }
    elseif kind == "ext_diag" then
        local st_txt = "诊断服务已就绪"
        if ark and ark.diagnostics and ark.diagnostics.status then
            local ok, st = pcall(ark.diagnostics.status)
            if ok and type(st) == "table" then
                st_txt = string.format("会话: %s · 崩溃恢复: %s", tostring(st.session_id or "-"), st.previous_crash and "是" or "否")
            end
        end
        return { installed = type(ark and ark.diagnostics) == "table", status_text = st_txt }
    end
    return { installed = false }
end

local function handle_ext_action(payload)
    local kind = payload and payload.kind
    local action = payload and payload.action
    if kind == "ext_modes" and ark and ark.modes then
        if action == "toggle_modifier" and ark.modes.set_modifier_enabled then
            local mid = tostring(payload.id or "")
            local want_on = (payload.enabled == true)
            local ok_call, ok_set, info_or_err = pcall(ark.modes.set_modifier_enabled, mid, want_on, true)
            if not ok_call then
                return nil, "切换玩法失败: " .. tostring(ok_set)
            end
            if ok_set == false then
                local raw_err = tostring(info_or_err or "无法切换该玩法")
                if raw_err:find("offline sandbox", 1, true) then
                    raw_err = "该玩法影响判定/谱面，请先开启离线沙盒模式后再启用"
                end
                return nil, raw_err
            end
            local disabled_conflicts = (type(info_or_err) == "table" and type(info_or_err.disabled_conflicts) == "table")
                and info_or_err.disabled_conflicts or {}
            return {
                ok = true,
                disabled_conflicts = disabled_conflicts,
                panel = build_ext_panel("ext_modes"),
                dock_items = build_dock_items(),
            }
        elseif action == "clear_modifiers" and ark.modes.get_active_modifiers and ark.modes.set_modifier_enabled then
            local ok, a = pcall(ark.modes.get_active_modifiers)
            if ok and type(a) == "table" then
                for _, it in ipairs(a) do
                    local id = type(it) == "table" and it.id or it
                    if id then pcall(ark.modes.set_modifier_enabled, id, false, true) end
                end
            end
            return { ok = true, message = "已清空全部游玩玩法", panel = build_ext_panel("ext_modes"), dock_items = build_dock_items() }
        elseif action == "start_course" and ark.modes.start_course then
            if web.unmount_cb then web.unmount_cb(web.host_mode == "song_select_takeover") else M.close("course") end
            local ok, res = pcall(ark.modes.start_course, tostring(payload.id or ""))
            if not ok or res == false then return nil, "启动段位失败: " .. tostring(res) end
            return { ok = true }
        elseif action == "open_config" then
            return open_mod_config_from_web("ark.modes", "模式拓展配置")
        end
    elseif kind == "ext_partners" and ark and ark.partners then
        if action == "select_partner" and ark.partners.select_custom then
            pcall(ark.partners.select_custom, tostring(payload.id or ""))
            return { ok = true, message = (payload.id == "" and "已切回原版搭档" or ("已切换搭档: " .. tostring(payload.id))), panel = build_ext_panel("ext_partners"), dock_items = build_dock_items() }
        elseif action == "open_config" then
            return open_mod_config_from_web("ark.partners", "搭档拓展配置")
        end
    elseif kind == "ext_replay" and ark and ark.replay then
        if action == "set_auto_record" and ark.replay.set_auto_record then
            pcall(ark.replay.set_auto_record, payload.enabled == true)
            return { ok = true, message = payload.enabled and "自动录制已开启" or "自动录制已关闭", panel = build_ext_panel("ext_replay"), dock_items = build_dock_items() }
        elseif action == "set_pb_ghost" then
            if payload.enabled then
                if ark.replay.set_auto_pb_ghost then pcall(ark.replay.set_auto_pb_ghost, true) end
                if ark.replay.set_ghost_hud_enabled then pcall(ark.replay.set_ghost_hud_enabled, true) end
                return { ok = true, message = "已开启 PB 幽灵与 HUD", dock_items = build_dock_items() }
            else
                if ark.replay.set_auto_pb_ghost then pcall(ark.replay.set_auto_pb_ghost, false) end
                if ark.replay.clear_ghost then pcall(ark.replay.clear_ghost) end
                return { ok = true, message = "已关闭幽灵对比", dock_items = build_dock_items() }
            end
        elseif action == "play_replay" then
            return launch_replay_from_web(payload.song_id, payload.diff, payload.id)
        elseif action == "open_config" then
            return open_mod_config_from_web("ark.replay", "回放拓展配置")
        end
    elseif kind == "ext_world" then
        if action == "open_world_config" then
            return open_mod_config_from_web("ark.world", "世界模式拓展配置")
        elseif action == "open_story_config" then
            return open_mod_config_from_web("ark.story", "剧情拓展配置")
        end
    elseif kind == "ext_diag" then
        if action == "export_logs" and ark and ark.diagnostics and ark.diagnostics.export_logs then
            local ok, res = pcall(ark.diagnostics.export_logs)
            if ok then return { ok = true, message = "诊断日志已导出: " .. tostring(res) } end
            return nil, "导出失败: " .. tostring(res)
        elseif action == "open_config" then
            return open_mod_config_from_web("ark.diagnostics", "诊断拓展配置")
        end
    end
    return nil, "不支持的拓展操作"
end

function M.tap_native_back(root)
    if not (ark and ark.ui and ark.ui.tap_node) then return false end
    if ark.ui.find_by_tag then
        local ok_t, tagged = pcall(ark.ui.find_by_tag, "ark:top-bar/left-actions")
        if ok_t and type(tagged) == "table" then
            for _, h in ipairs(tagged) do
                if h and h ~= 0 and (not ark.ui.is_valid or ark.ui.is_valid(h)) then
                    local ok_tap, res_tap = pcall(ark.ui.tap_node, h)
                    if ok_tap and res_tap ~= false then return true end
                end
            end
        end
    end
    if root and root ~= 0 and ark.ui.find_child_recursive and (not ark.ui.is_valid or ark.ui.is_valid(root)) then
        for _, nm in ipairs({ "leftButton", "left_button", "backButton", "btnBack", "back_button" }) do
            local ok_f, bh = pcall(ark.ui.find_child_recursive, root, nm, 12)
            if ok_f and bh and bh ~= 0 and (not ark.ui.is_valid or ark.ui.is_valid(bh)) then
                local ok_tap, res_tap = pcall(ark.ui.tap_node, bh)
                if ok_tap and res_tap ~= false then return true end
            end
        end
    end
    return false
end

local function handle_invoke_sync(method, payload, reply)
    payload = type(payload) == "table" and payload or {}

    if method == "get_snapshot" then
        local snapshot = build_snapshot()
        local is_refresh = (payload.refresh == true)
        if not is_refresh then
            if snapshot.initial_view == "songs" then
                if state.settings.auto_preview_bgm and (snapshot.auto_preview_on_open or not audio_preview.is_playing) then
                    local song = query.get_song(state.data.ui.last_song_id)
                    if song then audio_preview.play_song(song, state.data.ui.last_diff) end
                end
            else
                -- Pack Gallery starts with calm single-source menu BGM (never overlapping)
                audio_preview.play_menu_bgm()
            end
        end
        snapshot.audio = audio_preview.get_status()
        return snapshot
    elseif method == "get_song_detail" then
        local sid = tostring(payload.song_id or "")
        local song = query.get_song(sid)
        if not song then return nil, "未找到曲目" end
        local diff = query.pick_best_diff(song, payload.diff or state.data.ui.last_diff)
        state.data.ui.last_song_id = sid
        state.data.ui.last_diff = diff
        state.save(false)
        if state.settings.auto_preview_bgm and payload.auto_play ~= false
            and (not audio_preview.is_playing or audio_preview.playing_song_id ~= sid) then
            audio_preview.play_song(song, diff)
        end
        return {
            detail = build_song_detail(sid, diff),
            audio = audio_preview.get_status(),
        }
    elseif method == "update_ui_prefs" then
        local ui = state.data.ui
        for _, k in ipairs({ "scope", "section", "sort_key", "sort_asc", "side_filter", "min_rating", "max_rating", "search_query", "last_pack_id", "last_song_id", "last_diff", "phone_tab", "web_theme", "web_lang", "web_sfx", "web_sfx_volume", "dock_shortcuts", "topbar_prefs", "section_tabs" }) do
            if payload[k] ~= nil then ui[k] = payload[k] end
        end
        state.save(false)
        return { ok = true }
    elseif method == "toggle_favorite" then
        local sid = tostring(payload.song_id or "")
        local fav = store.toggle_favorite(sid)
        query.invalidate()
        web.last_mutation = store.mutation_counter
        return { ok = true, song_id = sid, favorite = fav }
    elseif method == "pick_random_song" then
        local list = query.query_songs(state.data.ui)
        local pick = query.pick_random(list, state.data.ui.last_song_id)
        if not pick then return nil, "当前筛选条件下没有可选曲目" end
        local diff = query.pick_best_diff(pick, state.data.ui.last_diff)
        state.data.ui.last_song_id = pick.id
        state.data.ui.last_diff = diff
        state.save(false)
        if state.settings.auto_preview_bgm then
            audio_preview.play_song(pick, diff)
        end
        return {
            song_id = pick.id,
            detail = build_song_detail(pick.id, diff),
            audio = audio_preview.get_status(),
        }
    elseif method == "audio_toggle_play" then
        local song = query.get_song(tostring(payload.song_id or state.data.ui.last_song_id or ""))
        if not song then return nil, "未选中曲目" end
        audio_preview.toggle_play(song, tonumber(payload.diff) or state.data.ui.last_diff or 2)
        return audio_preview.get_status()
    elseif method == "audio_toggle_mute" then
        local song = query.get_song(tostring(payload.song_id or state.data.ui.last_song_id or ""))
        audio_preview.toggle_mute(song, tonumber(payload.diff) or state.data.ui.last_diff or 2)
        return audio_preview.get_status()
    elseif method == "audio_stop" then
        audio_preview.stop()
        return audio_preview.get_status()
    elseif method == "audio_fade_stop" then
        audio_preview.fade_out_and_stop(tonumber(payload.duration) or 0.24)
        return audio_preview.get_status()
    elseif method == "audio_play_menu_bgm" then
        audio_preview.play_menu_bgm()
        return audio_preview.get_status()
    elseif method == "audio_seek" then
        audio_preview.seek_ratio(tonumber(payload.ratio) or 0)
        return audio_preview.get_status()
    elseif method == "launch_play" then
        return launch_song_from_web(tostring(payload.song_id or ""), payload.diff)
    elseif method == "launch_replay" then
        return launch_replay_from_web(tostring(payload.song_id or ""), payload.diff, payload.replay_id)
    elseif method == "prepare_exit" then
        local exit_mode = tostring((payload and payload.mode) or "return_parent")
        local hm = web.host_mode
        if hm == "main_menu_overlay" then
            if exit_mode == "switch_to_native" then
                -- Trigger vanilla SongSelect transition IMMEDIATELY while Chart Studio WebView still
                -- covers MainMenuScene so MainMenu NEVER flashes and only vanilla's shutter plays once!
                -- MainMenuScene::onExit (in main.lua) cleanly unmounts the WebView once shutter closes.
                audio_preview.stop()
                audio_preview.release_control()
                state.runtime.native_passthrough = true
                state.runtime.switching_to_native = true
                state.runtime.switching_to_native_since = utils.now_ms()
                main_menu.sync()
                local triggered = main_menu.trigger_native_play()
                if not triggered then
                    state.runtime.switching_to_native = false
                    state.runtime.switching_to_native_since = 0
                end
                return { ok = true, host_mode = hm, native_triggered = triggered == true }
            else
                state.runtime.native_passthrough = false
                audio_preview.restore_main_menu_bgm()
            end
        else
            audio_preview.stop()
            if exit_mode == "switch_to_native" then
                state.runtime.native_passthrough = true
                if web.mount_passthrough_pill_cb and web.scene_root ~= 0 then
                    web.mount_passthrough_pill_cb(web.scene_root)
                end
            end
        end
        return { ok = true, host_mode = hm }
    elseif method == "finish_exit" then
        local exit_mode = tostring((payload and payload.mode) or "return_parent")
        local hm = web.host_mode
        local root = web.scene_root
        local want_direct_native = (hm == "main_menu_overlay" and exit_mode == "switch_to_native")
        local want_back_to_main = (hm ~= "main_menu_overlay" and exit_mode == "return_main_menu")
        if want_direct_native and state.runtime.switching_to_native then
            -- MainMenuScene::onExit handles unmounting seamlessly.
            return { ok = true, awaiting_scene_exit = true }
        end
        if want_back_to_main then
            state.runtime.returning_to_main_menu = true
            state.runtime.returning_to_main_menu_until = utils.now_ms() + 1800
        end
        if hm == "custom_scene" and web.close_custom_scene_cb then
            web.close_custom_scene_cb(exit_mode == "switch_to_native")
        else
            if web.unmount_cb then web.unmount_cb(hm == "song_select_takeover") else M.close("user_exit") end
        end
        main_menu.sync()
        if want_direct_native then
            state.runtime.frame_queue:push(function()
                if not main_menu.trigger_native_play() then
                    audio_preview.restore_main_menu_bgm()
                    state.notify("已切回原版选曲模式，再次点击开始游戏即可进入原版选曲", 3.2)
                end
            end, "direct_native_song_select")
        elseif want_back_to_main and root ~= 0 then
            state.runtime.frame_queue:push(function()
                local pack_vis = (ark and ark.ui and ark.ui.is_pack_list_visible and ark.ui.is_pack_list_visible()) == true
                local tapped = M.tap_native_back(root)
                if tapped and not pack_vis then
                    -- SongSelectScene was in Song List subview: 1st back tap returns to Pack List,
                    -- 2nd back tap (~260ms later) returns from Pack List to MainMenuScene!
                    state.runtime.pending_second_back_at = utils.now_ms() + 260
                    state.runtime.pending_second_back_root = root
                end
            end, "back_to_main_menu_from_song_select")
        end
        return { ok = true }
    elseif method == "switch_to_native" then
        local root = web.scene_root
        local hm = web.host_mode
        state.runtime.native_passthrough = true
        if hm == "main_menu_overlay" then
            audio_preview.stop()
            if web.unmount_cb then web.unmount_cb(false) else M.close("switch_native") end
            main_menu.sync()
            state.runtime.frame_queue:push(function()
                if not main_menu.trigger_native_play() then
                    audio_preview.restore_main_menu_bgm()
                    state.notify("已切回原版选曲模式，再次点击开始游戏即可进入原版选曲", 3.2)
                end
            end, "direct_native_song_select")
        elseif hm == "custom_scene" and web.close_custom_scene_cb then
            audio_preview.stop()
            web.close_custom_scene_cb(true)
        else
            audio_preview.stop()
            if web.unmount_cb then web.unmount_cb(hm == "song_select_takeover") else M.close("switch_native") end
            if web.mount_passthrough_pill_cb and root ~= 0 then
                web.mount_passthrough_pill_cb(root)
            end
        end
        return { ok = true }
    elseif method == "reorder_packs" then
        local ids = payload and payload.pack_ids
        local ok, err = store.set_pack_order(ids)
        if not ok then return nil, tostring(err or "曲包排序保存失败") end
        query.invalidate()
        return { ok = true, message = "曲包顺序已同步至原版选曲", snapshot = build_snapshot() }
    elseif method == "set_pack_hidden" then
        local ok, err = store.set_pack_hidden(tostring(payload.pack_id or ""), payload.hidden == true)
        if not ok then return nil, tostring(err or "操作失败") end
        query.invalidate()
        return { ok = true, snapshot = build_snapshot() }
    elseif method == "restore_all_hidden_packs" then
        local idx = query.ensure_index()
        local count = 0
        for _, p in ipairs(idx.packs) do
            if not p.is_custom and p.is_hidden then
                store.set_pack_hidden(p.id, false)
                count = count + 1
            end
        end
        query.invalidate()
        return { ok = true, message = "已恢复 " .. count .. " 个官方曲包显示", snapshot = build_snapshot() }
    elseif method == "save_song" then
        local sid = tostring(payload.song_id or "")
        local obj = payload.song_obj
        if sid == "" or type(obj) ~= "table" then return nil, "参数无效" end
        local rec = utils.deep_copy(state.data.songs[sid] or {})
        rec.id = sid
        rec.pack_id = tostring(payload.pack_id or obj.set or rec.pack_id or "")
        rec.song_obj = obj
        if type(payload.tags) == "table" then
            local clean_tags = {}
            for _, t in ipairs(payload.tags) do
                local s = utils.trim(tostring(t))
                if s ~= "" then clean_tags[#clean_tags + 1] = s end
            end
            state.data.tags[sid] = (#clean_tags > 0) and clean_tags or nil
        end
        local ok, err = store.upsert_song(rec, true)
        if not ok then return nil, tostring(err or "保存曲目失败") end
        state.save(true)
        query.invalidate()
        return { ok = true, message = "曲目修改已生效（原生选曲同步更新）", snapshot = build_snapshot() }
    elseif method == "move_song" then
        local ok, err = store.move_song(tostring(payload.song_id or ""), tostring(payload.target_pack_id or ""))
        if not ok then return nil, tostring(err or "迁移失败") end
        query.invalidate()
        return { ok = true, message = "已迁移曲目至目标曲包", snapshot = build_snapshot() }
    elseif method == "delete_song" then
        local sid = tostring(payload.song_id or "")
        local ok, err = store.delete_song(sid, payload.retain_assets == true)
        if not ok then return nil, tostring(err or "删除失败") end
        if state.data.ui.last_song_id == sid then state.data.ui.last_song_id = "" end
        query.invalidate()
        return { ok = true, message = "已删除自制曲目: " .. sid, snapshot = build_snapshot() }
    elseif method == "patch_song_asset" then
        local sid = tostring(payload.song_id or "")
        local role = tostring(payload.role or "")
        local rc = payload.rating_class
        local mime = tostring(payload.mime or "*/*")
        if not (ark and ark.platform and ark.platform.pick_file) then
            return nil, "当前平台不支持系统文件选择器"
        end
        ark.platform.pick_file(mime, function(ok_p, path, err_p)
            if not ok_p or not path or path == "" then
                reply(false, tostring(err_p or "已取消文件选择"))
                return
            end
            local ok, res = store.patch_song_asset(sid, role, path, rc)
            if ok then
                query.invalidate()
                reply(true, { ok = true, message = "已热替换资产并刷新缓存", snapshot = build_snapshot() })
            else
                reply(false, tostring(res or "资产替换失败"))
            end
        end)
        return nil
    elseif method == "save_pack" then
        local is_new = (payload.is_new == true)
        local obj = type(payload.pack_obj) == "table" and utils.deep_copy(payload.pack_obj) or {}
        local pid = tostring(payload.pack_id or obj.id or "")
        if is_new then
            pid = utils.sanitize_id(pid, "pack")
        end
        if pid == "" then return nil, "曲包 ID 不能为空" end
        obj.id = pid
        local ok, err = store.upsert_pack({ id = pid, pack_obj = obj })
        if not ok then return nil, tostring(err or "保存曲包失败") end
        query.invalidate()
        return { ok = true, pack_id = pid, message = is_new and ("已创建曲包: " .. pid) or ("曲包修改已生效: " .. pid), snapshot = build_snapshot() }
    elseif method == "patch_pack_cover" then
        local pid = tostring(payload.pack_id or "")
        if not (ark and ark.platform and ark.platform.pick_file) then
            return nil, "当前平台不支持系统文件选择器"
        end
        ark.platform.pick_file("image/*", function(ok_p, path, err_p)
            if not ok_p or not path or path == "" then
                reply(false, tostring(err_p or "已取消选择封面"))
                return
            end
            local ok, res = store.patch_pack_cover(pid, path)
            if ok then
                query.invalidate()
                reply(true, { ok = true, message = "曲包封面已热更新", snapshot = build_snapshot() })
            else
                reply(false, tostring(res or "封面更新失败"))
            end
        end)
        return nil
    elseif method == "delete_pack" then
        local pid = tostring(payload.pack_id or "")
        local policy = tostring(payload.policy or "reject")
        local reassign = payload.reassign_pack_id
        if policy == "reassign" and (not reassign or reassign == "") then
            reassign = store.ensure_default_pack()
            if reassign == pid then
                return nil, "默认曲包不支持迁移至自身，请使用级联删除"
            end
        end
        local ok, err = store.delete_pack(pid, policy, reassign)
        if not ok then return nil, tostring(err or "删除曲包失败") end
        if state.data.ui.last_pack_id == pid then state.data.ui.last_pack_id = "__all__" end
        query.invalidate()
        return { ok = true, message = "已删除曲包: " .. pid, snapshot = build_snapshot() }
    elseif method == "undo_catalog" then
        local ok, err = store.undo_last()
        if not ok then return nil, tostring(err or "没有可撤销的历史变更") end
        query.invalidate()
        return { ok = true, message = "已撤销上一次曲库事务", snapshot = build_snapshot() }
    elseif method == "import_pick_zip" then
        pipeline.pick_and_prepare_zip(function(preview, err)
            if preview then
                post_event("studio:import_preview", preview)
            elseif err then
                post_event("studio:toast", { text = tostring(err) })
            end
        end)
        return { ok = true, message = "请在系统选择器中选择 ZIP / ARCPKG" }
    elseif method == "import_pick_dir" then
        pipeline.pick_and_prepare_directory(function(preview, err)
            if preview then
                post_event("studio:import_preview", preview)
            elseif err then
                post_event("studio:toast", { text = tostring(err) })
            end
        end)
        return { ok = true, message = "请在系统选择器中选择曲包文件夹" }
    elseif method == "import_commit_plan" then
        local ok, err = pipeline.commit_pending_plan(tostring(payload.plan_id or ""), payload, function(summary)
            query.invalidate()
            post_event("studio:import_done", { summary = summary })
            post_event("studio:refresh", { reason = "import_commit" })
        end)
        if not ok then return nil, tostring(err or "提交导入失败") end
        return { ok = true, message = "开始导入所选曲目..." }
    elseif method == "import_cancel_plan" then
        pipeline.cancel_pending_plan(tostring(payload.plan_id or ""))
        return { ok = true }
    elseif method == "import_dropzone" then
        local count, items = pipeline.count_dropzone_items()
        if count == 0 then return nil, "暂存目录 (dropzone) 中暂无待导入文件" end
        -- Single item in dropzone: show interactive Import Preview & Target Pack Selection dialog!
        if count == 1 then
            local it = items[1]
            local ext = utils.ext_lower(it.name)
            local cb = function(preview, err)
                if preview then
                    post_event("studio:import_preview", preview)
                elseif err then
                    post_event("studio:toast", { text = tostring(err) })
                end
            end
            if it.kind == "file" and (ext == "zip" or ext == "arcpkg") then
                pipeline.prepare_plan_from_zip(it.path, { source_label = it.name }, cb)
            else
                pipeline.prepare_plan_from_directory(it.path, { source_label = it.name }, cb)
            end
            return { ok = true, message = "正在解析暂存目录内容..." }
        end
        local started = pipeline.import_dropzone(function(summary)
            query.invalidate()
            post_event("studio:import_done", { summary = summary })
            post_event("studio:refresh", { reason = "import_dropzone" })
        end)
        if not started then return nil, "暂存目录 (dropzone) 中暂无待导入文件" end
        return { ok = true, message = "已开始扫描并导入暂存目录..." }
    elseif method == "pick_incomplete_file" then
        local idx_i = tonumber(payload.draft_index) or 0
        local field = tostring(payload.field or "")
        local mime = tostring(payload.mime or "*/*")
        local draft = state.data.incomplete_queue[idx_i]
        if not draft then return nil, "待补全条目不存在" end
        if not (ark and ark.platform and ark.platform.pick_file) then
            return nil, "当前平台不支持系统文件选择器"
        end
        ark.platform.pick_file(mime, function(ok_p, path, err_p)
            if not ok_p or not path or path == "" then
                reply(false, tostring(err_p or "已取消选择文件"))
                return
            end
            draft.assets = draft.assets or { aff_files = {} }
            if field == "aff" then
                draft.assets.aff_files = draft.assets.aff_files or {}
                draft.assets.aff_files[tonumber(payload.rating_class) or 2] = path
            elseif field == "audio" then
                draft.assets.audio_file = path
            elseif field == "jacket" then
                draft.assets.jacket_file = path
            end
            state.save(true)
            reply(true, { ok = true, path = path, incomplete_queue = build_incomplete_list() })
        end)
        return nil
    elseif method == "complete_incomplete" then
        local idx_i = tonumber(payload.draft_index) or 0
        local ok, res = pipeline.complete_incomplete(idx_i, payload.updates or {})
        if not ok then return nil, tostring(res or "补全失败") end
        query.invalidate()
        return { ok = true, message = "已补全并导入曲目", snapshot = build_snapshot() }
    elseif method == "discard_incomplete" then
        local idx_i = tonumber(payload.draft_index) or 0
        if not state.data.incomplete_queue[idx_i] then return nil, "条目不存在" end
        table.remove(state.data.incomplete_queue, idx_i)
        state.save(true)
        return { ok = true, message = "已移除该待补全条目", incomplete_queue = build_incomplete_list() }
    elseif method == "get_mod_settings_list" then
        return build_mod_settings_list()
    elseif method == "open_mod_config" then
        return open_mod_config_from_web(tostring(payload.mod_id or ""), payload.name)
    elseif method == "get_ext_panel" then
        return build_ext_panel(tostring(payload.kind or ""))
    elseif method == "ext_action" then
        return handle_ext_action(payload)
    elseif method == "invoke_dock" then
        local dit = web.dock_map[tostring(payload.id or "")]
        if not dit then return nil, "未找到拓展入口" end
        mod_dock.invoke(dit, {
            song_id = state.data.ui.last_song_id,
            pack_id = state.data.ui.last_pack_id,
            difficulty = state.data.ui.last_diff,
        })
        return { ok = true }
    elseif method == "rescan_conflicts" then
        if web.rescan_conflicts_cb then web.rescan_conflicts_cb() end
        return { ok = true, snapshot = build_snapshot() }
    elseif method == "check_official_collisions" then
        if ark and ark.catalog and ark.catalog.check_official_collisions then
            local rep = ark.catalog.check_official_collisions()
            local n = (rep and rep.collided) and #rep.collided or 0
            return { ok = true, collided = n, message = (n == 0 and "官方曲目 ID 碰撞检查通过（0 冲突）" or ("已自动隔离 " .. n .. " 项冲突曲目")) }
        end
        return nil, "当前运行时不支持碰撞检测接口"
    end

    return nil, "unknown method: " .. tostring(method)
end

-- Resume one bounded piece of RPC work per frame, retaining async reply closures.
local function handle_invoke(method, payload, reply)
    -- Coalesce rapid track switches: drop stale unstarted `get_song_detail` jobs behind a newer tap.
    if method == "get_song_detail" and #web.jobs > 0 then
        for i = #web.jobs, 1, -1 do
            local j = web.jobs[i]
            if j and j.method == "get_song_detail" and not j.started then
                table.remove(web.jobs, i)
                pcall(j.reply, true, { superseded = true })
            end
        end
    end
    web.jobs[#web.jobs + 1] = {
        method = method,
        started = false,
        thread = coroutine.create(function() return handle_invoke_sync(method, payload, reply) end),
        reply = reply,
    }
end

function M.mount(scene_root, host_mode, opts)
    opts = opts or {}
    if not M.should_use_webview() then return false end
    if M.is_open() then
        M.close("remount")
    end

    web.scene_root = scene_root or 0
    web.host_mode = host_mode or "main_menu_overlay"
    web.close_custom_scene_cb = opts.close_custom_scene
    web.unmount_cb = opts.unmount
    web.rescan_conflicts_cb = opts.rescan_conflicts
    web.mount_passthrough_pill_cb = opts.mount_passthrough_pill
    web.last_toast_pushed = ""
    web.last_import_sig = ""

    extensions.probe_all()
    web.last_catalog_rev = (ark and ark.catalog and ark.catalog.get_revision and ark.catalog.get_revision()) or 0
    web.last_mutation = store.mutation_counter

    -- Acquire exclusive C++ BGM takeover immediately so native MainMenu _loop.ogg or delayed
    -- SongSelect preview tracks can NEVER overlap or hijack Chart Studio's audio!
    audio_preview.acquire_control()

    local h, err = ark.webview.open({
        entry = "web/index.html",
        title = "星曜曲库 (Chart Studio)",
        mode = "fullscreen",
        transparent = true,
        backdrop_dismiss = false,
        close_on_back = false,
        close_on_gameplay = true,
        gameplay_exit_grace_ms = 650,
        allow_vfs_assets = true,
        initial_data = {
            _boot_theme = (state.data.ui and state.data.ui.web_theme) or "light",
            _boot_lang = (state.data.ui and state.data.ui.web_lang) or "zh",
        },
        on_message = function(ev, payload)
            if ev == "sfx" then
                play_semantic_sfx(payload)
            end
        end,
        on_invoke = handle_invoke,
        on_close = function(reason)
            local was_handle = web.handle
            web.handle = 0
            web.jobs = {}
            state.runtime.launching_gameplay = false
            state.runtime.launching_since_ms = 0
            if was_handle == 0 then
                if state.runtime.studio_open and not M.is_open() then
                    state.runtime.studio_open = false
                    state.runtime.studio_host_mode = nil
                    main_menu.sync()
                end
                return
            end
            if reason == "gameplay_entered" then
                audio_preview.is_playing = false
                audio_preview.is_menu_bgm = false
                audio_preview.release_control()
                state.runtime.studio_open = false
                state.runtime.studio_host_mode = nil
                main_menu.sync()
                return
            end
            audio_preview.stop()
            audio_preview.release_control()
            if reason == "render_process_crashed" or reason == "render_process_killed" then
                if ark and ark.log then
                    ark.log("warn", "[ChartStudio] WebView render process exited (" .. tostring(reason) .. ")")
                end
                if web.unmount_cb then web.unmount_cb(false) end
                return
            end
            if reason == "user_close" or reason == "back_pressed" or reason == "user_back" or reason == "switch_native" then
                if web.host_mode == "main_menu_overlay" then
                    if reason == "switch_native" then state.runtime.native_passthrough = true end
                    audio_preview.restore_main_menu_bgm()
                    if web.unmount_cb then web.unmount_cb(false) end
                    main_menu.sync()
                elseif web.host_mode == "custom_scene" and web.close_custom_scene_cb then
                    state.runtime.native_passthrough = true
                    web.close_custom_scene_cb(true)
                elseif web.unmount_cb then
                    state.runtime.native_passthrough = true
                    web.unmount_cb(web.host_mode == "song_select_takeover")
                    if web.mount_passthrough_pill_cb and web.scene_root ~= 0 then
                        web.mount_passthrough_pill_cb(web.scene_root)
                    end
                end
            end
        end,
    })

    if not h then
        audio_preview.release_control()
        if ark and ark.log then
            ark.log("warn", "[ChartStudio] WebView open failed: " .. tostring(err))
        end
        return false
    end

    web.handle = h
    state.runtime.studio_open = true
    state.runtime.studio_host_mode = web.host_mode
    return true
end

function M.close(reason)
    web.jobs = {}
    local r = reason or "closed"
    if web.handle ~= 0 and ark and ark.webview and ark.webview.close then
        local h = web.handle
        web.handle = 0
        pcall(ark.webview.close, h, r)
    else
        web.handle = 0
    end
    state.runtime.launching_gameplay = false
    state.runtime.launching_since_ms = 0
    if r ~= "remount" then
        if r == "gameplay_entered" then
            audio_preview.is_playing = false
            audio_preview.is_menu_bgm = false
            audio_preview.release_control()
        end
        state.runtime.studio_open = false
        state.runtime.studio_host_mode = nil
        main_menu.sync()
    end
end

function M.on_frame(dt)
    if not M.is_open() then return end

    local job = web.jobs[1]
    if job then
        job.started = true
        local ok, value, err = coroutine.resume(job.thread)
        if not ok or coroutine.status(job.thread) == "dead" then
            if web.jobs[1] == job then table.remove(web.jobs, 1) end
            if not ok then
                ark.log("error", "[ChartStudio] WebView request failed: " .. tostring(value))
                job.reply(false, tostring(value))
            elseif value ~= nil or err ~= nil then
                job.reply(err == nil, err or value)
            end
        end
    end

    local now = utils.now_ms()
    if state.runtime.switching_to_native and (tonumber(state.runtime.switching_to_native_since) or 0) > 0
        and (now - tonumber(state.runtime.switching_to_native_since)) > 1100 then
        state.runtime.switching_to_native = false
        state.runtime.switching_to_native_since = 0
        if web.unmount_cb then web.unmount_cb(false) else M.close("switch_native") end
        audio_preview.restore_main_menu_bgm()
        state.notify("已切回原版选曲模式，再次点击开始游戏即可进入原版选曲", 3.2)
        return
    end
    if state.runtime.launching_gameplay and (tonumber(state.runtime.launching_since_ms) or 0) > 0 then
        local elapsed = now - tonumber(state.runtime.launching_since_ms)
        if elapsed >= 480 then
            -- Vanilla Arcaea's ~0.5s shutter has now closed completely over MainMenuScene:
            -- dismiss Chart Studio cleanly right into the closed shutter -> GameScene load!
            M.close("gameplay_entered")
            return
        end
    end
    if audio_preview.is_playing then
        if now - (web.last_audio_push_ms or 0) >= 160 then
            web.last_audio_push_ms = now
            web.last_audio_playing = true
            post_event("studio:audio_tick", audio_preview.get_status())
        end
    elseif web.last_audio_playing then
        web.last_audio_playing = false
        post_event("studio:audio_tick", audio_preview.get_status())
    end
    local until_ms = tonumber(state.runtime.toast_until) or 0
    if state.runtime.toast_text ~= "" and until_ms > now then
        if web.last_toast_pushed ~= state.runtime.toast_text then
            web.last_toast_pushed = state.runtime.toast_text
            post_event("studio:toast", { text = state.runtime.toast_text })
        end
    elseif state.runtime.toast_text ~= "" and until_ms > 0 and now >= until_ms then
        state.runtime.toast_text = ""
        state.runtime.toast_until = 0
        web.last_toast_pushed = ""
    end

    local busy = (state.runtime.import_busy == true)
    local pct = tonumber(state.runtime.import_progress) or 0
    local st = tostring(state.runtime.import_status or "")
    local sig = tostring(busy) .. ":" .. tostring(pct) .. ":" .. st
    if sig ~= web.last_import_sig then
        web.last_import_sig = sig
        post_event("studio:import_progress", { busy = busy, progress = pct, status = st })
    end

    local rev = (ark and ark.catalog and ark.catalog.get_revision and ark.catalog.get_revision()) or 0
    if rev ~= web.last_catalog_rev or store.mutation_counter ~= web.last_mutation then
        web.last_catalog_rev = rev
        web.last_mutation = store.mutation_counter
        post_event("studio:refresh", { reason = "catalog_changed" })
    end
end

function M.on_back_key()
    if not M.is_open() then return false end
    post_event("ark:back", {})
    return true
end

return M
