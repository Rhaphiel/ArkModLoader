-- =============================================================================
-- catalog/store.lua — Custom Pack/Song LiveCatalog persistence, chunked startup
-- restoration, official pack hiding sync, editing, asset patching & undo.
-- =============================================================================

local utils = require("core.utils")
local state = require("core.state")
local theme = require("core.theme")

local M = {}

M.CUSTOM_CATEGORY_ID = "chart_studio"
M.DEFAULT_PACK_ID = "chart_studio_custom"
M.mutation_counter = 0

local function bump_mutation()
    M.mutation_counter = M.mutation_counter + 1
end

-- Check if a pack_id belongs to the vanilla/official game catalog
function M.is_official_pack(pack_id)
    if type(pack_id) ~= "string" or pack_id == "" then return false end
    if pack_id == "base" or pack_id == "single" or pack_id == "favorite" then return true end
    if state.data.packs[pack_id] then return false end
    if ark and ark.catalog and ark.catalog.get_pack then
        local ok, p = pcall(ark.catalog.get_pack, pack_id)
        if ok and p then
            return not p.is_custom
        end
    end
    return false
end

function M.is_official_song(song_id)
    if type(song_id) ~= "string" or song_id == "" then return false end
    if state.data.songs[song_id] then return false end
    if ark and ark.catalog and ark.catalog.get_song then
        local ok, s = pcall(ark.catalog.get_song, song_id)
        if ok and s then
            return not s.is_custom
        end
    end
    return false
end

function M.ensure_custom_category()
    if not ark or not ark.catalog or not ark.catalog.define_custom_category then return end
    pcall(ark.catalog.define_custom_category, M.CUSTOM_CATEGORY_ID, {
        title = "星曜工坊",
        title_localized = {
            en = "Chart Studio",
            ["zh-Hans"] = "星曜工坊",
            ["zh-Hant"] = "星曜工坊",
            ja = "Chart Studio",
        },
        order = 10,
        accent_color = "#6CE4FF",
    })
end

function M.apply_score_policy()
    if not ark or not ark.catalog or not ark.catalog.set_custom_score_policy then return end
    pcall(ark.catalog.set_custom_score_policy, state.settings.score_policy or "local_only")
end

-- Build a valid normalized Arcaea 7.x packlist JSON string
function M.build_pack_json(tbl, fallback_id)
    local obj = type(tbl) == "table" and utils.deep_copy(tbl) or {}
    obj.id = tostring(obj.id or fallback_id or M.DEFAULT_PACK_ID)
    if type(obj.name_localized) ~= "table" then
        obj.name_localized = { en = tostring(obj.name or obj.id) }
    end
    if not obj.name_localized.en or obj.name_localized.en == "" then
        obj.name_localized.en = utils.pick_localized(obj.name_localized, obj.id)
    end
    if type(obj.description_localized) ~= "table" then
        obj.description_localized = { en = "Imported via Chart Studio" }
    end
    if not obj.description_localized.en or obj.description_localized.en == "" then
        obj.description_localized.en = utils.pick_localized(obj.description_localized, "Imported via Chart Studio")
    end
    local sec = tostring(obj.section or "")
    if not theme.VALID_SECTIONS[sec] then
        obj.section = state.settings.default_pack_section or "arcaea"
    end
    if obj.plus_character == nil then obj.plus_character = -1 end
    if obj.custom_banner == nil then obj.custom_banner = true end
    return utils.json_encode(obj), obj
end

-- Ensure default studio custom pack exists when importing loose songs without a pack
function M.ensure_default_pack()
    if state.data.packs[M.DEFAULT_PACK_ID] then
        return M.DEFAULT_PACK_ID
    end
    local ok, err = M.upsert_pack({
        id = M.DEFAULT_PACK_ID,
        name_localized = { en = "Chart Studio", ["zh-Hans"] = "星曜自制谱集" },
        description_localized = { en = "Default custom charts pack", ["zh-Hans"] = "星曜曲库工坊默认自制谱曲包" },
        section = state.settings.default_pack_section or "arcaea",
        after_pack_id = "base",
        custom_category = M.CUSTOM_CATEGORY_ID,
    })
    if not ok and ark and ark.log then
        ark.log("[ChartStudio] Failed creating default pack: " .. tostring(err))
    end
    return M.DEFAULT_PACK_ID
end

-- Register or update a custom pack both live and in persistent storage
function M.upsert_pack(spec)
    if not ark or not ark.catalog then return false, "catalog unavailable" end
    local pack_id = tostring(spec.id or spec.pack_id or "")
    if pack_id == "" then return false, "pack_id 不能为空" end
    if M.is_official_pack(pack_id) then
        return false, "不能覆盖官方曲包 ID: " .. pack_id
    end

    local raw_obj = spec.pack_obj
    if not raw_obj and type(spec.pack_json) == "string" and spec.pack_json ~= "" then
        raw_obj = utils.json_decode(spec.pack_json)
    end
    if not raw_obj then
        raw_obj = {
            id = pack_id,
            name_localized = spec.name_localized or { en = spec.name or pack_id },
            description_localized = spec.description_localized or { en = spec.description or "Custom Pack" },
            section = spec.section or state.settings.default_pack_section or "arcaea",
            pack_parent = spec.pack_parent,
            plus_character = spec.plus_character or -1,
            custom_banner = spec.custom_banner ~= false,
        }
    end
    local requested_section = tostring((raw_obj and raw_obj.section) or spec.section or "")
    local json_str, norm_obj = M.build_pack_json(raw_obj, pack_id)
    if not json_str then return false, "无法序列化 pack_json" end

    local existing = state.data.packs[pack_id]
    local cover_path = spec.cover_path
    if cover_path == nil and existing then cover_path = existing.cover_path end
    local custom_cat = spec.custom_category
    if custom_cat == nil then
        custom_cat = (existing and existing.custom_category) or M.CUSTOM_CATEGORY_ID
    end
    local after_id = spec.after_pack_id ~= nil and spec.after_pack_id or (existing and existing.after_pack_id) or "base"
    local before_id = spec.before_pack_id ~= nil and spec.before_pack_id or (existing and existing.before_pack_id) or ""

    local ok, err
    local live_exists = false
    if ark.catalog.live_status then
        local st = ark.catalog.live_status()
        if st and type(st.custom_packs) == "table" then
            for _, pid in ipairs(st.custom_packs) do
                if pid == pack_id then live_exists = true break end
            end
        end
    end

    if live_exists and ark.catalog.hot_update_pack then
        ok, err = ark.catalog.hot_update_pack(pack_id, {
            pack_json = json_str,
            cover_path = cover_path or "",
            custom_category = custom_cat,
            after_pack_id = after_id,
            before_pack_id = before_id,
        })
        if not ok then
            ok, err = ark.catalog.hot_register_pack({
                pack_id = pack_id,
                pack_json = json_str,
                cover_path = cover_path or "",
                custom_category = custom_cat,
                after_pack_id = after_id,
                before_pack_id = before_id,
            })
        end
    else
        ok, err = ark.catalog.hot_register_pack({
            pack_id = pack_id,
            pack_json = json_str,
            cover_path = cover_path or "",
            custom_category = custom_cat,
            after_pack_id = after_id,
            before_pack_id = before_id,
        })
    end

    if not ok then return false, err or "注册曲包失败" end

    local studio_section = (requested_section ~= "" and requested_section ~= "all" and requested_section ~= "hidden")
        and requested_section
        or (existing and existing.studio_section)
        or norm_obj.section
    local now = utils.now_ms()
    state.data.packs[pack_id] = {
        id = pack_id,
        pack_json = json_str,
        studio_section = studio_section,
        cover_path = cover_path or "",
        store_item_id = spec.store_item_id or (existing and existing.store_item_id) or "",
        custom_category = custom_cat,
        after_pack_id = after_id,
        before_pack_id = before_id,
        created_at = (existing and existing.created_at) or now,
        updated_at = now,
    }
    state.save(true)
    bump_mutation()
    return true, norm_obj
end

-- Normalize rating-class keyed asset map ({ [0..4] = "file" } or { ["0".."4"] = "file" })
-- to strictly string-keyed maps so ark.json.encode always serializes cleanly (Lua sparse integer
-- tables such as { [2] = "2.aff" } fail strict JSON object encoding otherwise!).
local function normalize_rc_file_map(tbl)
    if type(tbl) ~= "table" then return nil end
    local out = {}
    local has_any = false
    for k, v in pairs(tbl) do
        local rc = tonumber(k)
        if rc and rc >= 0 and rc <= 4 and type(v) == "string" and v ~= "" then
            out[tostring(math.floor(rc))] = v
            has_any = true
        end
    end
    return has_any and out or nil
end

-- Build live registration spec table from persisted song record
local function make_live_song_spec(rec)
    return {
        song_id = rec.id,
        pack_id = rec.pack_id,
        song_json = rec.song_json,
        directory = rec.directory or "",
        aff_filename = rec.aff_filename or "",
        jacket_filename = rec.jacket_filename or "",
        small_jacket_filename = rec.small_jacket_filename or "",
        audio_filename = rec.audio_filename or "",
        preview_audio_filename = rec.preview_audio_filename or "",
        background_filename = rec.background_filename or "",
        aff_files = rec.aff_files,
        jacket_files = rec.jacket_files,
        small_jacket_files = rec.small_jacket_files,
        audio_files = rec.audio_files,
        background_files = rec.background_files,
        revision = rec.revision or "",
        rating_class = rec.rating_class or 2,
        declared_class_mask = rec.declared_class_mask or 0,
        keep_local_scores = (rec.keep_local_scores ~= false),
    }
end

-- Ensure a persisted custom pack is materialized into native live PackList before referencing it
function M.ensure_pack_live(pack_id)
    if type(pack_id) ~= "string" or pack_id == "" then return false end
    local p = state.data.packs[pack_id]
    if not p or not (ark and ark.catalog and ark.catalog.hot_register_pack) then return false end
    local ok, res = pcall(ark.catalog.hot_register_pack, {
        pack_id = p.id or pack_id,
        pack_json = p.pack_json,
        cover_path = p.cover_path or "",
        custom_category = p.custom_category or M.CUSTOM_CATEGORY_ID,
        after_pack_id = p.after_pack_id or "base",
        before_pack_id = p.before_pack_id or "",
    })
    return ok and res ~= false
end

-- Register or update a custom song both live and in persistent storage
function M.upsert_song(rec, is_update)
    if not ark or not ark.catalog then return false, "catalog unavailable" end
    local song_id = tostring(rec.id or rec.song_id or "")
    if song_id == "" then return false, "song_id 不能为空" end
    if M.is_official_song(song_id) then
        return false, "不能覆盖官方曲目 ID: " .. song_id
    end

    local pack_id = tostring(rec.pack_id or "")
    if pack_id == "" then
        pack_id = M.ensure_default_pack()
    elseif M.is_official_pack(pack_id) then
        if not rec.allow_existing_official_pack then
            pack_id = M.ensure_default_pack()
        end
    elseif not state.data.packs[pack_id] then
        M.upsert_pack({ id = pack_id, name = pack_id })
    else
        M.ensure_pack_live(pack_id)
    end

    local song_obj = type(rec.song_obj) == "table" and utils.deep_copy(rec.song_obj)
        or utils.json_decode(rec.song_json or "")
        or {}
    song_obj.id = song_id
    song_obj.set = pack_id
    local json_str = utils.json_encode(song_obj)
    if not json_str then return false, "无法序列化 song_json" end

    local existing = state.data.songs[song_id]
    local stored = utils.deep_copy(existing or {})
    stored.id = song_id
    stored.pack_id = pack_id
    stored.song_json = json_str
    stored.store_item_id = rec.store_item_id or stored.store_item_id or ""
    stored.directory = rec.directory or stored.directory or ""
    stored.revision = rec.revision or stored.revision or ""
    stored.aff_filename = rec.aff_filename ~= nil and rec.aff_filename or stored.aff_filename
    stored.jacket_filename = rec.jacket_filename ~= nil and rec.jacket_filename or stored.jacket_filename
    stored.small_jacket_filename = rec.small_jacket_filename ~= nil and rec.small_jacket_filename or stored.small_jacket_filename
    stored.audio_filename = rec.audio_filename ~= nil and rec.audio_filename or stored.audio_filename
    stored.preview_audio_filename = rec.preview_audio_filename ~= nil and rec.preview_audio_filename or stored.preview_audio_filename
    stored.background_filename = rec.background_filename ~= nil and rec.background_filename or stored.background_filename
    stored.aff_files = normalize_rc_file_map(rec.aff_files ~= nil and rec.aff_files or stored.aff_files)
    stored.jacket_files = normalize_rc_file_map(rec.jacket_files ~= nil and rec.jacket_files or stored.jacket_files)
    stored.small_jacket_files = normalize_rc_file_map(rec.small_jacket_files ~= nil and rec.small_jacket_files or stored.small_jacket_files)
    stored.audio_files = normalize_rc_file_map(rec.audio_files ~= nil and rec.audio_files or stored.audio_files)
    stored.background_files = normalize_rc_file_map(rec.background_files ~= nil and rec.background_files or stored.background_files)
    stored.rating_class = rec.rating_class or stored.rating_class or 2
    stored.declared_class_mask = rec.declared_class_mask or stored.declared_class_mask or 0
    stored.keep_local_scores = (rec.keep_local_scores ~= nil) and rec.keep_local_scores or (stored.keep_local_scores ~= false)
    local now = utils.now_ms()
    stored.created_at = stored.created_at or now
    stored.updated_at = now

    local live_spec = make_live_song_spec(stored)
    local ok, err
    if is_update and ark.catalog.hot_update_song then
        ok, err = ark.catalog.hot_update_song(song_id, live_spec)
        if not ok then
            ok, err = ark.catalog.hot_register_song(live_spec)
        end
    else
        ok, err = ark.catalog.hot_register_song(live_spec)
    end
    if not ok then return false, err or "注册曲目失败" end

    state.data.songs[song_id] = stored
    local saved = state.save(true)
    if not saved and ark and ark.log then
        ark.log("[ChartStudio] WARNING: failed to persist registry after upsert_song(" .. tostring(song_id) .. ")")
    end
    bump_mutation()
    return true, stored
end

-- Move custom song between custom packs (immediately reflected in native SongSelect!)
function M.move_song(song_id, target_pack_id)
    local rec = state.data.songs[song_id]
    if not rec then return false, "仅支持移动自制曲目" end
    if not target_pack_id or target_pack_id == "" or M.is_official_pack(target_pack_id) then
        return false, "目标曲包必须是自定义曲包"
    end
    if not state.data.packs[target_pack_id] then
        return false, "目标曲包不存在: " .. tostring(target_pack_id)
    end
    if rec.pack_id == target_pack_id then return true end

    M.ensure_pack_live(target_pack_id)
    local ok, err = ark.catalog.move_custom_song(song_id, target_pack_id)
    if not ok then return false, err or "移动失败" end

    rec.pack_id = target_pack_id
    local obj = utils.json_decode(rec.song_json)
    if type(obj) == "table" then
        obj.set = target_pack_id
        rec.song_json = utils.json_encode(obj) or rec.song_json
    end
    rec.updated_at = utils.now_ms()
    state.save(true)
    bump_mutation()
    return true
end

-- Patch a single asset file inside a custom song's revisioned asset store & hot-update live catalog
-- role: "jacket" | "small_jacket" | "audio" | "preview" | "bg" | "aff"
function M.patch_song_asset(song_id, role, src_path, rating_class)
    local rec = state.data.songs[song_id]
    if not rec then return false, "未找到自制曲记录" end
    if not ark.platform or not ark.platform.store_patch_file then
        return false, "当前运行时不支持 store_patch_file"
    end
    local item_id = rec.store_item_id
    if not item_id or item_id == "" then
        return false, "该曲目未绑定资产库记录，无法热替换文件"
    end

    local rc = tonumber(rating_class)
    local rel_target
    if role == "jacket" then
        rel_target = (rc and rc >= 0 and rc <= 4) and (tostring(rc) .. ".jpg") or "base.jpg"
    elseif role == "small_jacket" then
        rel_target = (rc and rc >= 0 and rc <= 4) and (tostring(rc) .. "_256.jpg") or "base_256.jpg"
    elseif role == "audio" then
        rel_target = (rc and rc >= 0 and rc <= 4) and (tostring(rc) .. ".ogg") or "base.ogg"
    elseif role == "preview" then
        rel_target = "preview.ogg"
    elseif role == "bg" then
        rel_target = (rc and rc >= 0 and rc <= 4) and ("bg_" .. tostring(rc) .. ".jpg") or "bg.jpg"
    elseif role == "aff" then
        local diff = (rc and rc >= 0 and rc <= 4) and rc or (rec.rating_class or 2)
        rel_target = tostring(diff) .. ".aff"
    else
        return false, "未知资产类型: " .. tostring(role)
    end

    local patched, err = ark.platform.store_patch_file(state.MOD_ID, item_id, rel_target, src_path)
    if not patched then return false, err or "资产补丁提交失败" end

    rec.directory = patched.root_dir
    rec.revision = patched.revision
    if role == "jacket" then
        if rc and rc >= 0 and rc <= 4 then
            rec.jacket_files = normalize_rc_file_map(rec.jacket_files) or {}
            rec.jacket_files[tostring(math.floor(rc))] = rel_target
        else
            rec.jacket_filename = rel_target
        end
    elseif role == "small_jacket" then
        if rc and rc >= 0 and rc <= 4 then
            rec.small_jacket_files = normalize_rc_file_map(rec.small_jacket_files) or {}
            rec.small_jacket_files[tostring(math.floor(rc))] = rel_target
        else
            rec.small_jacket_filename = rel_target
        end
    elseif role == "audio" then
        if rc and rc >= 0 and rc <= 4 then
            rec.audio_files = normalize_rc_file_map(rec.audio_files) or {}
            rec.audio_files[tostring(math.floor(rc))] = rel_target
        else
            rec.audio_filename = rel_target
        end
    elseif role == "preview" then
        rec.preview_audio_filename = rel_target
    elseif role == "bg" then
        if rc and rc >= 0 and rc <= 4 then
            rec.background_files = normalize_rc_file_map(rec.background_files) or {}
            rec.background_files[tostring(math.floor(rc))] = rel_target
        else
            rec.background_filename = rel_target
        end
    elseif role == "aff" then
        local diff = (rc and rc >= 0 and rc <= 4) and math.floor(rc) or math.floor(rec.rating_class or 2)
        rec.aff_files = normalize_rc_file_map(rec.aff_files) or {}
        rec.aff_files[tostring(diff)] = rel_target
    end

    local ok, uerr = M.upsert_song(rec, true)
    if not ok then return false, uerr end

    if ark.catalog.invalidate then
        pcall(ark.catalog.invalidate, {
            assets = true,
            covers = (role == "jacket" or role == "small_jacket" or role == "bg"),
            song_select = true,
            song_ids = { song_id },
        })
    end
    if ark.platform.store_gc then
        pcall(ark.platform.store_gc, state.MOD_ID, item_id)
    end
    state.save(true)
    return true, patched
end

-- Replace a custom pack's cover image and flush cover textures immediately
function M.patch_pack_cover(pack_id, src_image_path)
    local rec = state.data.packs[pack_id]
    if not rec then return false, "仅支持修改自定义曲包封面" end
    if not src_image_path or src_image_path == "" then return false, "图片路径无效" end

    local final_cover = src_image_path
    local data_dir = ark.storage and ark.storage.data_dir and ark.storage.data_dir() or ""
    if data_dir ~= "" and ark.platform and ark.platform.copy_import_file then
        local stage_dir = utils.join_path(data_dir, "pack_covers/" .. pack_id)
        local ext = utils.ext_lower(src_image_path)
        if ext ~= "png" and ext ~= "jpg" and ext ~= "jpeg" then ext = "png" end
        local dst_file = utils.join_path(stage_dir, "cover." .. ext)
        local copied, cerr = ark.platform.copy_import_file(src_image_path, dst_file)
        if copied then
            local store_id = "pack_" .. pack_id
            local committed = ark.platform.store_commit and ark.platform.store_commit(state.MOD_ID, store_id, stage_dir)
            if committed and committed.root_dir then
                final_cover = utils.join_path(committed.root_dir, "cover." .. ext)
                rec.store_item_id = store_id
                if ark.platform.store_gc then pcall(ark.platform.store_gc, state.MOD_ID, store_id) end
            else
                final_cover = dst_file
            end
        elseif ark and ark.log then
            ark.log("[ChartStudio] copy_import_file fallback for pack cover: " .. tostring(cerr))
        end
    end

    local ok, err = ark.catalog.set_pack_cover(pack_id, final_cover)
    if not ok then return false, err or "设置曲包封面失败" end

    rec.cover_path = final_cover
    rec.updated_at = utils.now_ms()
    if ark.catalog.invalidate then
        pcall(ark.catalog.invalidate, { covers = true, assets = true, pack_ids = { pack_id } })
    end
    state.save(true)
    bump_mutation()
    return true, final_cover
end

-- Delete a custom song from live catalog, persistent registry, and asset store
function M.delete_song(song_id, retain_assets)
    local rec = state.data.songs[song_id]
    if not rec then return false, "仅支持删除自制曲目" end

    local ok, err = ark.catalog.hot_unregister_song(song_id)
    if not ok and err and not tostring(err):find("not hot", 1, true) then
        return false, err
    end

    if not retain_assets and rec.store_item_id and rec.store_item_id ~= "" and ark.platform and ark.platform.store_delete then
        pcall(ark.platform.store_delete, state.MOD_ID, rec.store_item_id)
    end

    state.data.songs[song_id] = nil
    state.data.favorites[song_id] = nil
    state.data.tags[song_id] = nil
    state.save(true)
    bump_mutation()
    return true
end

-- Delete a custom pack with policy: "reject" | "cascade" | "reassign"
function M.delete_pack(pack_id, policy, reassign_pack_id)
    local rec = state.data.packs[pack_id]
    if not rec then return false, "仅支持删除自定义曲包" end
    policy = policy or "reject"

    local member_songs = {}
    for sid, srec in pairs(state.data.songs) do
        if srec.pack_id == pack_id then
            member_songs[#member_songs + 1] = sid
        end
    end

    if #member_songs > 0 then
        if policy == "reject" then
            return false, "曲包内仍有 " .. #member_songs .. " 首曲目，请选择级联删除或迁移曲目"
        elseif policy == "reassign" then
            if not reassign_pack_id or reassign_pack_id == "" or reassign_pack_id == pack_id or not state.data.packs[reassign_pack_id] then
                return false, "请指定有效的目标自定义曲包"
            end
            for _, sid in ipairs(member_songs) do
                local mok, merr = M.move_song(sid, reassign_pack_id)
                if not mok then return false, merr end
            end
        end
    end

    local cascade = (policy == "cascade")
    local ok, err = ark.catalog.hot_unregister_pack(pack_id, { cascade_songs = cascade })
    if not ok then return false, err or "删除曲包失败" end

    if cascade then
        for _, sid in ipairs(member_songs) do
            local srec = state.data.songs[sid]
            if srec and srec.store_item_id and srec.store_item_id ~= "" and ark.platform and ark.platform.store_delete then
                pcall(ark.platform.store_delete, state.MOD_ID, srec.store_item_id)
            end
            state.data.songs[sid] = nil
            state.data.favorites[sid] = nil
            state.data.tags[sid] = nil
        end
    end

    if rec.store_item_id and rec.store_item_id ~= "" and ark.platform and ark.platform.store_delete then
        pcall(ark.platform.store_delete, state.MOD_ID, rec.store_item_id)
    end

    state.data.packs[pack_id] = nil
    state.save(true)
    bump_mutation()
    return true
end

-- Hide or unhide an official (or any) pack in native PackSelect & Studio
function M.set_pack_hidden(pack_id, hidden)
    if not pack_id or pack_id == "" then return false, "pack_id 无效" end
    hidden = (hidden == true)
    if ark and ark.catalog and ark.catalog.set_pack_hidden then
        local ok, err = ark.catalog.set_pack_hidden(pack_id, hidden)
        if not ok then return false, err or "隐藏操作被拒绝" end
    end
    if hidden then
        state.data.hidden_official_packs[pack_id] = true
    else
        state.data.hidden_official_packs[pack_id] = nil
    end
    state.save(true)
    bump_mutation()
    return true
end

function M.is_pack_hidden(pack_id)
    if not pack_id or pack_id == "" then return false end
    if state.data.hidden_official_packs[pack_id] then return true end
    if ark and ark.catalog and ark.catalog.is_pack_hidden then
        local ok, v = pcall(ark.catalog.is_pack_hidden, pack_id)
        if ok and v then return true end
    end
    return false
end

function M.toggle_favorite(song_id)
    if not song_id or song_id == "" then return false end
    if state.data.favorites[song_id] then
        state.data.favorites[song_id] = nil
    else
        state.data.favorites[song_id] = true
    end
    state.save(false)
    bump_mutation()
    return state.data.favorites[song_id] == true
end

function M.set_pack_order(ordered_ids)
    if type(ordered_ids) ~= "table" then return false, "pack_ids 列表无效" end
    local clean = {}
    local seen = {}
    for _, pid in ipairs(ordered_ids) do
        local s = tostring(pid or "")
        if s ~= "" and not seen[s] and s:sub(1, 2) ~= "__" then
            seen[s] = true
            clean[#clean + 1] = s
        end
    end
    state.data.pack_order = clean
    if ark and ark.catalog and ark.catalog.set_pack_order then
        local ok, res, err = pcall(ark.catalog.set_pack_order, clean)
        if not ok then
            return false, tostring(res)
        end
        if res == false then
            return false, tostring(err or "同步原版曲包顺序失败")
        end
    end
    state.save(true)
    bump_mutation()
    return true
end

function M.undo_last()
    if not ark or not ark.catalog or not ark.catalog.undo_changes then
        return false, "当前运行时不支持撤销事务"
    end
    local res = ark.catalog.undo_changes()
    if not res or not res.ok then
        return false, (res and res.error) or "没有可撤销的历史变更"
    end
    bump_mutation()
    return true, res
end

-- Startup chunked restoration: pushes persisted packs, songs, and hidden pack state
-- onto state.runtime.frame_queue so launch never causes frame hitch or watchdog timeout.
function M.enqueue_startup_restore(on_complete)
    M.ensure_custom_category()
    M.apply_score_policy()

    local q = state.runtime.frame_queue
    local pack_list = {}
    for pid, prec in pairs(state.data.packs) do
        pack_list[#pack_list + 1] = { id = pid, rec = prec }
    end
    table.sort(pack_list, function(a, b) return a.id < b.id end)

    -- 1. Register persisted custom packs (2 per frame)
    for i = 1, #pack_list, 2 do
        local chunk_end = math.min(#pack_list, i + 1)
        q:push(function()
            for j = i, chunk_end do
                local p = pack_list[j].rec
                pcall(ark.catalog.hot_register_pack, {
                    pack_id = p.id,
                    pack_json = p.pack_json,
                    cover_path = p.cover_path or "",
                    custom_category = p.custom_category or M.CUSTOM_CATEGORY_ID,
                    after_pack_id = p.after_pack_id or "base",
                    before_pack_id = p.before_pack_id or "",
                })
            end
        end, "restore_packs_" .. i)
    end

    -- 2. Register persisted custom songs in batches of 8 per frame via hot_register_songs
    local song_list = {}
    for sid, srec in pairs(state.data.songs) do
        song_list[#song_list + 1] = { id = sid, rec = srec }
    end
    table.sort(song_list, function(a, b) return a.id < b.id end)

    local BATCH = 8
    for i = 1, #song_list, BATCH do
        local chunk_end = math.min(#song_list, i + BATCH - 1)
        q:push(function()
            local batch = {}
            for j = i, chunk_end do
                local srec = song_list[j].rec
                -- Verify asset store directory still exists when store_item_id is set
                if srec.store_item_id and srec.store_item_id ~= "" and ark.platform and ark.platform.store_get then
                    local ok, arec = pcall(ark.platform.store_get, state.MOD_ID, srec.store_item_id)
                    if ok and arec and arec.root_dir and arec.root_dir ~= "" then
                        srec.directory = arec.root_dir
                        srec.revision = arec.revision or srec.revision
                    end
                end
                batch[#batch + 1] = make_live_song_spec(srec)
            end
            if #batch > 0 and ark.catalog.hot_register_songs then
                local rok, rres = pcall(ark.catalog.hot_register_songs, batch)
                if not rok and ark and ark.log then
                    ark.log("[ChartStudio] startup restore batch error: " .. tostring(rres))
                elseif type(rres) == "table" and ark and ark.log then
                    local fcnt = type(rres.failed) == "table" and #rres.failed or 0
                    local scnt = type(rres.succeeded) == "table" and #rres.succeeded or 0
                    if fcnt > 0 then
                        ark.log("[ChartStudio] startup restore batch: succeeded=" .. tostring(scnt) .. " failed=" .. tostring(fcnt))
                    end
                end
            elseif #batch > 0 and ark.catalog.hot_register_song then
                for _, sp in ipairs(batch) do pcall(ark.catalog.hot_register_song, sp) end
            end
        end, "restore_songs_" .. i)
    end

    -- 3. Sync persisted hidden official packs & custom pack order to native PackList
    q:push(function()
        if ark and ark.catalog and ark.catalog.set_pack_hidden then
            for pid, is_hidden in pairs(state.data.hidden_official_packs) do
                if is_hidden then
                    pcall(ark.catalog.set_pack_hidden, pid, true)
                end
            end
        end
        if type(state.data.pack_order) == "table" and #state.data.pack_order > 0
            and ark and ark.catalog and ark.catalog.set_pack_order then
            pcall(ark.catalog.set_pack_order, state.data.pack_order)
        end
        bump_mutation()
        if on_complete then on_complete(#pack_list, #song_list) end
    end, "restore_hidden_packs")
end

return M
