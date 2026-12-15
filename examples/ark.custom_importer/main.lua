-- Custom Chart Importer v2.x: declarative mod.json settings + ark_stdlib Safe Area modal + ark.dispatch RPC.
local ok_lp, layout_presets = pcall(require, "ark_stdlib.layout_presets")
local ok_ev, std_ev = pcall(require, "ark_stdlib.event_helpers")

local namespace = "ark.custom_importer"
local pack = "custom"
local default_pack_cover_vpath = "vfs://songs/pack/1080_select_base.png"
local cover_store_id = "pack_cover"
local cover_scope = "pack_cover"
local pack_cover_vpaths = {
    "songs/pack/1080/select_" .. pack .. ".png",
    "songs/pack/1080_select_" .. pack .. ".png",
    "songs/pack/select_" .. pack .. ".png",
}
local dropzone_cover_candidates = {
    "pack_cover.png", "pack_cover.jpg", "pack_cover.jpeg",
    "select_" .. pack .. ".png", "select_" .. pack .. ".jpg",
}

local platform, catalog, storage, json = ark.platform, ark.catalog, ark.storage, ark.json
local descriptors = {"songlist", "songlist.txt", "songlist.json", "slst", "slst.txt", "slst.json"}
local pending = json.decode(storage.get("pending_delete", "{}")) or {}
local restore_queue, restore_index, notices = nil, 1, {}
local busy, loaded, ready = false, false, false

-- Optional in-game Cocos2d-x modal UI fallback when ArkPlatformBridge DEX is omitted
local fallback_modal = nil
local fallback_modal_id = namespace .. ".modal"

local function is_reserved_store_id(id)
    return id == cover_store_id
end

local function has_jni_bridge()
    local st = platform.status and platform.status() or nil
    return type(st) == "table" and st.jni_bridge_available == true
end

local function close_fallback_modal()
    if not fallback_modal then return end
    local ui = ark.ui
    if ui then
        for _, area in ipairs(fallback_modal.tap_areas) do
            pcall(ui.unregister_drag_area, area)
        end
        if fallback_modal.modal_pushed and ui.pop_modal then
            pcall(ui.pop_modal, fallback_modal_id)
        end
        if fallback_modal.root and fallback_modal.root ~= 0 and ui.remove then
            pcall(ui.remove, fallback_modal.root)
        end
    end
    fallback_modal = nil
end

local function resolve_ui_scene_root()
    local ui = ark.ui
    if not ui then return 0 end
    if ui.tree and ui.tree.running_scene then
        local r = ui.tree.running_scene()
        if type(r) == "number" and r ~= 0 then return r end
    end
    if ark.scenes and ark.scenes.current then
        local cur = ark.scenes.current()
        if cur and type(cur.root) == "number" and cur.root ~= 0 then
            return cur.root
        end
    end
    return 0
end

local function can_cocos_modal()
    local ui = ark.ui
    if not (ui and ui.create_draw_node and ui.create_label and ui.register_drag_rect and ui.unregister_drag_area
        and ui.get_visible_rect and ui.set_pos and ui.remove) then
        return false
    end
    return resolve_ui_scene_root() ~= 0
end

local function open_cocos_modal(title, body, button_specs)
    close_fallback_modal()
    local ui = ark.ui
    local scene_root = resolve_ui_scene_root()
    if scene_root == 0 then return false end
    local ox, oy, vw, vh = ui.get_visible_rect()
    local sr = (ok_lp and layout_presets.safe_rect) and layout_presets.safe_rect(12)
        or { x = ox, y = oy, width = vw, height = vh, cx = ox + vw * 0.5, cy = oy + vh * 0.5 }
    local cx, cy = sr.cx, sr.cy
    local card_w = math.min(sr.width * 0.78, 760)
    local card_h = math.min(sr.height * 0.76, 460)
    local container = ui.create_draw_node(scene_root, 960)
    if not container or container == 0 then return false end
    if ui.set_anchor then ui.set_anchor(container, 0, 0) end
    if ui.set_size then ui.set_size(container, 0, 0) end
    ui.set_pos(container, 0, 0)

    -- Full-screen dim backdrop + centered card
    ui.draw_solid_rect(container, ox, oy, vw, vh, 8, 10, 18, 190)
    local left, bottom = cx - card_w * 0.5, cy - card_h * 0.5
    ui.draw_solid_rect(container, left, bottom, card_w, card_h, 24, 28, 44, 244)
    if ui.draw_rect then
        ui.draw_rect(container, left, bottom, card_w, card_h, 2, 110, 160, 240, 230)
    end

    local title_lbl = ui.create_label(container, tostring(title or "自制曲曲库"), 0.52, 2)
    if title_lbl and title_lbl ~= 0 then
        ui.set_pos(title_lbl, cx, bottom + card_h - 36)
        if ui.set_color then ui.set_color(title_lbl, 235, 245, 255) end
    end

    local raw_body = tostring(body or "")
    local lines = {}
    for line in (raw_body .. "\n"):gmatch("([^\n]*)\n") do
        if #lines < 10 then lines[#lines + 1] = #line > 72 and (line:sub(1, 70) .. "..") or line end
    end
    for i, line in ipairs(lines) do
        local lbl = ui.create_label(container, line, 0.36, 2)
        if lbl and lbl ~= 0 then
            ui.set_pos(lbl, cx, bottom + card_h - 82 - (i - 1) * 28)
            if ui.set_color then ui.set_color(lbl, 215, 224, 240) end
        end
    end

    local modal_pushed = false
    if ui.push_modal then
        ui.push_modal(fallback_modal_id, scene_root)
        modal_pushed = true
    end
    local tap_areas = {}
    local count = #button_specs
    local btn_w = math.min(180, (card_w - 48) / math.max(1, count) - 16)
    local btn_h = 46
    local spacing = btn_w + 18
    local start_x = cx - ((count - 1) * spacing) * 0.5
    local btn_y = bottom + 44

    for idx, spec in ipairs(button_specs) do
        local bx = start_x + (idx - 1) * spacing
        local col = spec.accent and {70, 145, 240, 235} or {60, 68, 92, 230}
        ui.draw_solid_rect(container, bx - btn_w * 0.5, btn_y - btn_h * 0.5, btn_w, btn_h, col[1], col[2], col[3], col[4])
        local lbl = ui.create_label(container, tostring(spec.label or "确定"), 0.40, 3)
        if lbl and lbl ~= 0 then
            ui.set_pos(lbl, bx, btn_y)
            if ui.set_color then ui.set_color(lbl, 255, 255, 255) end
        end
        local cb = spec.on_click
        local area = ui.register_drag_rect(container, bx, btn_y, btn_w, btn_h, true, function(phase, x, y)
            if phase == 2 and math.abs(x - bx) <= btn_w * 0.5 and math.abs(y - btn_y) <= btn_h * 0.5 then
                close_fallback_modal()
                if cb then cb() end
            end
        end)
        if area and area ~= 0 then tap_areas[#tap_areas + 1] = area end
    end

    fallback_modal = {root = container, tap_areas = tap_areas, modal_pushed = modal_pushed}
    return true
end

local function alert(message)
    ark.log("info", "Custom library: " .. message)
    if has_jni_bridge() or not can_cocos_modal() then
        platform.show_alert("自制曲曲库", message, "确定")
        return
    end
    open_cocos_modal("自制曲曲库", message, {{label = "确定", accent = true}})
end

local function valid_id(id)
    return type(id) == "string" and #id <= 96 and id:match("^[a-zA-Z0-9_-]+$") ~= nil
end

local function first_file(files, names)
    for _, name in ipairs(names) do
        if files[name] == "file" then return name end
    end
end

local function purge_texture_caches()
    if ark.scenes and ark.scenes.purge_caches then
        pcall(ark.scenes.purge_caches)
    end
end

local function has_vfs_mount()
    return ark.vfs ~= nil and (ark.vfs.mount_file_scoped ~= nil or ark.vfs.mount_file ~= nil)
end

local function apply_pack_cover(target_path)
    if catalog.set_pack_cover and not target_path:match("^vfs://") then
        local ok, err = catalog.set_pack_cover(pack, target_path)
        if not ok then return false, err end
        purge_texture_caches()
        return true
    end
    if not has_vfs_mount() then return false, "VFS 覆盖不可用" end
    local use_scoped = ark.vfs.mount_file_scoped ~= nil
    if use_scoped and ark.vfs.unmount_scoped then
        pcall(ark.vfs.unmount_scoped, cover_scope)
    end
    local mounted = 0
    for _, vpath in ipairs(pack_cover_vpaths) do
        local ok, res
        if use_scoped then
            ok, res = pcall(ark.vfs.mount_file_scoped, cover_scope, vpath, target_path)
        else
            ok, res = pcall(ark.vfs.mount_file, vpath, target_path)
        end
        if ok and res ~= false then mounted = mounted + 1 end
    end
    if mounted == 0 then return false, "挂载曲包封面失败" end
    purge_texture_caches()
    return true
end

local function apply_default_pack_cover()
    if not has_vfs_mount() then return false end
    if catalog.set_pack_cover then catalog.set_pack_cover(pack, "") end
    return apply_pack_cover(default_pack_cover_vpath)
end

local function find_image_in_dir(dir, preferred)
    if not platform.import_entries then return preferred end
    local ok, entries = pcall(platform.import_entries, dir)
    if not ok or type(entries) ~= "table" then return preferred end
    if type(preferred) == "string" and preferred ~= "" and entries[preferred] == "file" then
        return preferred
    end
    local names = {}
    for name, kind in pairs(entries) do
        if kind == "file" then
            local lower = name:lower()
            if lower:sub(-4) == ".png" or lower:sub(-4) == ".jpg" or lower:sub(-5) == ".jpeg" then
                names[#names + 1] = name
            end
        end
    end
    table.sort(names)
    return names[1]
end

local function restore_pack_cover()
    if not has_vfs_mount() then return false end
    local rec = platform.store_get and platform.store_get(namespace, cover_store_id) or nil
    if rec and rec.root_dir then
        local pref = storage.get("pack_cover_file", "")
        local fname = find_image_in_dir(rec.root_dir, pref)
        if fname and fname ~= "" then
            local valid = true
            if platform.validate_import_media then
                valid = platform.validate_import_media(rec.root_dir, fname, "image") == true
            end
            if valid and apply_pack_cover(rec.root_dir .. "/" .. fname) then
                return true
            end
        end
    end
    local direct = storage.get("pack_cover_direct", "")
    if type(direct) == "string" and direct ~= "" then
        local valid = true
        local dir, fname = direct:match("^(.*)/([^/]+)$")
        if dir and fname and platform.validate_import_media then
            valid = platform.validate_import_media(dir, fname, "image") == true
        end
        if valid and apply_pack_cover(direct) then
            return true
        end
    end
    return apply_default_pack_cover()
end

local function import_pack_cover()
    if busy then return end
    if not has_vfs_mount() then
        alert("当前环境不支持 VFS 覆盖，无法导入自定义曲包封面。")
        return
    end
    if not has_jni_bridge() then
        if not platform.ensure_import_dropzone then
            alert("当前宿主不支持曲包封面文件选择。")
            return
        end
        local dropzone, derr = platform.ensure_import_dropzone()
        if not dropzone then
            alert("无法访问暂存目录：" .. tostring(derr))
            return
        end
        local ok_list, entries = pcall(platform.import_entries, dropzone)
        local fname = (ok_list and type(entries) == "table") and first_file(entries, dropzone_cover_candidates) or nil
        if not fname then
            alert("未在暂存目录找到封面图片。\n请将 pack_cover.png 或 pack_cover.jpg 放入：\n" .. dropzone)
            return
        end
        if platform.validate_import_media then
            local ok_img, err_img = platform.validate_import_media(dropzone, fname, "image")
            if not ok_img then
                alert("曲包封面校验失败：" .. tostring(err_img))
                return
            end
        end
        local full = dropzone .. "/" .. fname
        local mounted, merr = apply_pack_cover(full)
        if not mounted then
            alert("曲包封面应用失败：" .. tostring(merr))
            return
        end
        storage.set("pack_cover_file", fname)
        storage.set("pack_cover_direct", full)
        storage.save()
        alert("已应用自定义曲包封面（" .. fname .. "），重新进入曲包界面后生效。")
        return
    end

    busy = true
    local function completed(ok, path, picker_error)
        if not ok then
            busy = false
            if picker_error ~= "Cancelled" then alert(tostring(picker_error)) end
            return
        end
        local stage, fname = path:match("^(.*)/([^/]+)$")
        local function commit_cover()
            assert(stage and fname, "无效的图片路径")
            if platform.validate_import_media then
                local ok_img, err_img = platform.validate_import_media(stage, fname, "image")
                assert(ok_img, "曲包封面图片校验失败：" .. tostring(err_img))
            end
            if platform.store_get and platform.store_get(namespace, cover_store_id) then
                platform.store_delete(namespace, cover_store_id)
            end
            local record = assert(platform.store_commit(namespace, cover_store_id, stage))
            local host_path = record.root_dir .. "/" .. fname
            local mounted, merr = apply_pack_cover(host_path)
            assert(mounted, merr)
            storage.set("pack_cover_file", fname)
            storage.set("pack_cover_direct", "")
            storage.save()
            return "已导入自定义曲包封面（" .. fname .. "），重新进入曲包界面后生效。"
        end
        local success, message = pcall(commit_cover)
        if stage and platform.release_import_stage then
            local released, rerr = platform.release_import_stage(stage)
            if not released then message = tostring(message) .. "\n" .. tostring(rerr) end
        end
        busy = false
        alert(success and message or ("导入曲包封面失败。\n" .. tostring(message)))
    end

    local request = platform.pick_file("image/*", completed)
    if not request or request == 0 then
        busy = false
        alert("无法打开图片选择器。")
    end
end

local function reset_pack_cover()
    if busy then return end
    if ark.vfs and ark.vfs.unmount_scoped then
        pcall(ark.vfs.unmount_scoped, cover_scope)
    end
    if platform.store_get and platform.store_get(namespace, cover_store_id) then
        platform.store_delete(namespace, cover_store_id)
    end
    storage.set("pack_cover_file", "")
    storage.set("pack_cover_direct", "")
    storage.save()
    if not apply_default_pack_cover() then
        purge_texture_caches()
    end
    alert("已恢复默认曲包封面（base），重新进入曲包界面后生效。")
end

local function inspect(root)
    local files = assert(platform.import_entries(root))
    local descriptor
    for _, name in ipairs(descriptors) do
        if files[name] == "file" then
            assert(not descriptor, "每首曲目只能包含一个 songlist 或 slst 文件")
            descriptor = name
        end
    end
    assert(descriptor, "缺少 songlist 或 slst")
    local aff_files, jacket_files, small_jacket_files, audio_files, background_files = {}, {}, {}, {}, {}
    for rc = 0, 4 do
        local name = tostring(rc) .. ".aff"
        if files[name] == "file" then aff_files[rc] = name end
    end
    local class = aff_files[2] and 2 or nil
    for rc = 4, 0, -1 do
        if not class and aff_files[rc] then class = rc end
    end
    assert(class, "缺少 0.aff 至 4.aff")
    assert(files["base.ogg"] == "file", "缺少 base.ogg")
    if platform.validate_import_media then
        local ok_ogg, err_ogg = platform.validate_import_media(root, "base.ogg", "ogg")
        assert(ok_ogg, "base.ogg 音频校验失败：" .. tostring(err_ogg))
        if files["preview.ogg"] == "file" then
            local ok_prev, err_prev = platform.validate_import_media(root, "preview.ogg", "ogg")
            assert(ok_prev, "preview.ogg 音频校验失败：" .. tostring(err_prev))
        end
    end
    local jacket = assert(first_file(files, {"base.png", "base.jpg", "base_256.png", "base_256.jpg"}), "缺少曲绘")
    if platform.validate_import_media then
        local ok_img, err_img = platform.validate_import_media(root, jacket, "image")
        assert(ok_img, "曲绘校验失败：" .. tostring(err_img))
    end
    local small = first_file(files, {"base_128.png", "base_128.jpg", "base_256.png", "base_256.jpg"})
    if small and small ~= jacket and platform.validate_import_media then
        local ok_sm, err_sm = platform.validate_import_media(root, small, "image")
        assert(ok_sm, "缩略曲绘校验失败：" .. tostring(err_sm))
    end

    local text = assert(platform.read_import_text(root, descriptor))
    -- Strip UTF-8 BOM and trailing commas before '}' or ']' so minor formatting quirks don't fail import
    local cleaned = text:gsub("^\239\187\191", ""):gsub(",%s*([}%]])", "%1"):gsub(",%s*$", "", 1)
    local song = assert(json.decode(cleaned))
    assert(type(song) == "table", "描述必须是歌曲对象")
    if song.songs ~= nil then
        assert(type(song.songs) == "table" and #song.songs == 1, "描述必须只包含一首歌曲")
        song = song.songs[1]
    end
    assert(type(song) == "table" and valid_id(song.id) and not is_reserved_store_id(song.id), "曲目 ID 不合法")
    assert(type(song.artist) == "string" and type(song.bpm) == "string", "缺少 artist 或 bpm")
    assert(type(song.bpm_base) == "number" and song.bpm_base > 0 and song.bpm_base <= 10000, "bpm_base 不合法")
    assert(type(song.title_localized) == "table" and next(song.title_localized), "缺少曲目标题")

    local authored = {}
    assert(type(song.difficulties) == "table" and #song.difficulties >= 1 and #song.difficulties <= 5,
        "difficulties 数量必须为 1 至 5")
    for _, difficulty in ipairs(song.difficulties) do
        assert(type(difficulty) == "table", "难度必须是对象")
        local rc, rating = difficulty.ratingClass, difficulty.rating
        assert(math.type(rc) == "integer" and rc >= 0 and rc <= 4 and not authored[rc],
            "ratingClass 必须是唯一的 0 至 4 整数")
        assert(math.type(rating) == "integer" and rating >= -2147483648 and rating <= 2147483647,
            "rating 必须是 32 位整数")
        authored[rc] = difficulty
    end
    local function validate_media(name, kind)
        if name and platform.validate_import_media then
            local ok, err = platform.validate_import_media(root, name, kind)
            assert(ok, name .. " 校验失败：" .. tostring(err))
        end
    end
    for rc = 0, 4 do
        local aff = aff_files[rc]
        if aff then
            assert(authored[rc], aff .. " 未在描述中声明")
            local parsed = ark.aff.parse(assert(platform.read_import_text(root, aff)))
            assert(parsed and parsed.stats and parsed.stats.timings > 0, aff .. " 至少需要一个 timing")
            local prefix = tostring(rc)
            jacket_files[rc] = first_file(files, {prefix .. ".png", prefix .. ".jpg"})
            small_jacket_files[rc] = first_file(files, {prefix .. "_256.png", prefix .. "_256.jpg"})
            audio_files[rc] = first_file(files, {prefix .. ".ogg"})
            local bg = authored[rc].bg
            if type(bg) == "string" and bg:match("^[a-zA-Z0-9_.-]+$") then
                background_files[rc] = first_file(files, {bg .. ".png", bg .. ".jpg"})
            end
            validate_media(jacket_files[rc], "image")
            validate_media(small_jacket_files[rc], "image")
            validate_media(background_files[rc], "image")
            validate_media(audio_files[rc], "ogg")
        end
    end
    local scene_file = first_file(files, {"specialscene.json", "specialscene"})
    if scene_file then
        assert(not (files["specialscene.json"] and files.specialscene), "场景描述必须只有一个")
        local scene = assert(json.decode(assert(platform.read_import_text(root, scene_file))))
        assert(type(scene) == "table", "场景描述必须是对象")
        if scene.scenes then
            assert(type(scene.scenes) == "table" and #scene.scenes == 1, "场景描述必须只包含本曲")
            scene = scene.scenes[1]
        end
        assert(type(scene) == "table" and (scene.id == nil or scene.id == song.id),
            "场景 ID 必须匹配本曲")
    end

    local background
    if type(song.bg) == "string" and song.bg:match("^[a-zA-Z0-9_.-]+$") then
        background = first_file(files, {song.bg .. ".png", song.bg .. ".jpg"})
        if background and platform.validate_import_media then
            local ok_bg, err_bg = platform.validate_import_media(root, background, "image")
            assert(ok_bg, "背景图校验失败：" .. tostring(err_bg))
        end
    end

    -- Normalize all unconditional SongDatabase::parseSonglist fields to prevent native null dereferences
    song.idx, song.deleted = nil, nil
    song.set, song.purchase = pack, ""
    song.bg = type(song.bg) == "string" and song.bg or ""
    song.side = math.type(song.side) == "integer" and song.side or 0
    song.audioPreview = math.type(song.audioPreview) == "integer" and song.audioPreview or 0
    song.audioPreviewEnd = math.type(song.audioPreviewEnd) == "integer" and song.audioPreviewEnd or 0
    song.date = math.type(song.date) == "integer" and song.date or 0
    song.version = type(song.version) == "string" and song.version or ""
    song.remote_dl, song.world_unlock, song.byd_local_unlock = false, false, true
    song.difficulties = {}
    local mask = 0
    for rc = 0, 4 do
        if rc <= 2 or aff_files[rc] then
            local difficulty = authored[rc] or {}
            difficulty.ratingClass = rc
            if not aff_files[rc] then difficulty.rating, difficulty.ratingPlus = -1, false end
            difficulty.chartDesigner = type(difficulty.chartDesigner) == "string" and difficulty.chartDesigner or ""
            difficulty.jacketDesigner = type(difficulty.jacketDesigner) == "string" and difficulty.jacketDesigner or ""
            difficulty.ratingPlus = difficulty.ratingPlus == true
            difficulty.audioOverride = audio_files[rc] ~= nil
            difficulty.jacketOverride = jacket_files[rc] ~= nil
            difficulty.world_unlock = false
            difficulty.hidden_until = ""
            song.difficulties[#song.difficulties + 1] = difficulty
            if aff_files[rc] then mask = mask | (1 << rc) end
        end
    end
    return {
        song_id = song.id, pack_id = pack, song_json = assert(json.encode(song)),
        keep_local_scores = true,
        aff_files = aff_files, rating_class = class, declared_class_mask = mask,
        jacket_filename = jacket, small_jacket_filename = small,
        background_filename = background, audio_filename = "base.ogg",
        jacket_files = jacket_files, small_jacket_files = small_jacket_files,
        audio_files = audio_files, background_files = background_files,
        preview_audio_filename = first_file(files, {"preview.ogg"})
    }
end

local function ensure_pack()
    return catalog.hot_register_pack({
        id = pack, after_pack_id = "base",
        json = '{"id":"' .. pack .. '","section":"arcaea","plus_character":-1,'
            .. '"name_localized":{"en":"custom","ja":"custom","ko":"custom","zh-Hans":"custom","zh-Hant":"custom"},'
            .. '"description_localized":{"en":"","ja":"","zh-Hans":"自定义导入曲包"},'
            .. '"is_extend_pack":false,"custom_banner":true,"cutout_pack_image":true}'
    })
end

local function publish_batch(specs, imported, failed, rollback_store)
    if #specs == 0 then return end
    if catalog.hot_register_songs then
        local chunk_size = 64
        for start = 1, #specs, chunk_size do
            local chunk = {}
            for i = start, math.min(#specs, start + chunk_size - 1) do
                chunk[#chunk + 1] = specs[i]
            end
            local res = catalog.hot_register_songs(chunk)
            for _, sid in ipairs((res and res.registered) or {}) do
                imported[#imported + 1] = sid
            end
            for _, f in ipairs((res and res.failed) or {}) do
                local err = tostring(f.error)
                if rollback_store then
                    local _, derr = platform.store_delete(namespace, f.song_id)
                    if derr then err = err .. "；" .. tostring(derr) end
                end
                failed[#failed + 1] = tostring(f.song_id) .. ": " .. err
            end
        end
        return
    end
    for _, spec in ipairs(specs) do
        local ok, err = catalog.hot_register_song(spec)
        if ok then
            imported[#imported + 1] = spec.song_id
        else
            local msg = tostring(err)
            if rollback_store then
                local _, derr = platform.store_delete(namespace, spec.song_id)
                if derr then msg = msg .. "；" .. tostring(derr) end
            end
            failed[#failed + 1] = spec.song_id .. ": " .. msg
        end
    end
end

local function save_pending_map()
    local text = json.encode(pending)
    if text and storage.set("pending_delete", text) and storage.save() then return true end
    return false
end

local function save_pending(id, value)
    local old = pending[id]
    pending[id] = value
    if save_pending_map() then return true end
    pending[id] = old
    local previous = json.encode(pending)
    if previous then storage.set("pending_delete", previous) end
    return false
end

local function live_set()
    local set = {}
    for _, active in ipairs(catalog.live_status().custom_songs or {}) do set[active] = true end
    return set
end

local function is_live(id)
    return live_set()[id] == true
end

local function remove(id)
    if is_reserved_store_id(id) then return false, "保留资源不可按曲目清除" end
    if not pending[id] and not save_pending(id, true) then return false, "删除任务无法持久化" end
    if is_live(id) then
        local ok, error = catalog.hot_unregister_song(id)
        if not ok then return false, error end
    end
    local purged, error = catalog.purge_custom_scores(id)
    if not purged then return false, error end
    if platform.store_get(namespace, id) then
        local deleted, err = platform.store_delete(namespace, id)
        if not deleted then return false, err end
    end
    if not save_pending(id, nil) then return false, "删除任务无法确认完成" end
    return true
end

local function remove_batch(ids)
    local failed = {}
    if #ids <= 1 or not catalog.hot_unregister_songs then
        for _, id in ipairs(ids) do
            local removed, err = remove(id)
            if not removed then failed[#failed + 1] = id .. " " .. tostring(err) end
        end
        return failed
    end
    -- Persist pending_delete once, unregister all live songs in a single index swap, then purge & delete store items
    local backup = {}
    for _, id in ipairs(ids) do
        backup[id] = pending[id]
        pending[id] = true
    end
    if not save_pending_map() then
        for id, prev in pairs(backup) do pending[id] = prev end
        return {"删除任务无法持久化"}
    end
    local active = live_set()
    local live_ids = {}
    for _, id in ipairs(ids) do
        if active[id] then live_ids[#live_ids + 1] = id end
    end
    local unreg_failed = {}
    if #live_ids > 0 then
        local res = catalog.hot_unregister_songs(live_ids)
        for _, f in ipairs((res and res.failed) or {}) do
            unreg_failed[f.song_id] = tostring(f.error)
        end
    end
    for _, id in ipairs(ids) do
        if unreg_failed[id] then
            failed[#failed + 1] = id .. " " .. unreg_failed[id]
        else
            local purged, perr = catalog.purge_custom_scores(id)
            if not purged then
                failed[#failed + 1] = id .. " " .. tostring(perr)
            else
                local ok_del, derr = true, nil
                if platform.store_get(namespace, id) then
                    ok_del, derr = platform.store_delete(namespace, id)
                end
                if not ok_del then
                    failed[#failed + 1] = id .. " " .. tostring(derr)
                else
                    pending[id] = nil
                end
            end
        end
    end
    if not save_pending_map() then
        failed[#failed + 1] = "删除任务无法确认完成"
    end
    return failed
end

local function evict_collision(id)
    -- The native purge protects an ID once it belongs to the official catalog.
    local removed, error = platform.store_delete(namespace, id)
    if not removed then return false, error end
    if pending[id] and not save_pending(id, nil) then return false, "冲突记录无法确认清理" end
    return true
end

local function prepare_restore_item(item, active_map)
    local id = item.item_id
    if is_reserved_store_id(id) then return nil, nil end
    local report = catalog.check_official_collisions({id})
    if #report.collided > 0 then
        local ok, error = evict_collision(id)
        return nil, ok and "与原版曲目冲突，已移除导入资源" or error
    end
    if pending[id] then
        local ok, err = remove(id)
        return nil, ok and nil or err
    end
    local verified, verification_error = platform.verify_assets(id)
    if not verified then
        local _, error = remove(id)
        return nil, tostring(verification_error) .. (error and "；" .. error or "")
    end
    local ok, spec = pcall(inspect, item.root_dir)
    if not ok or spec.song_id ~= id then
        local _, error = remove(id)
        return nil, tostring(ok and "资产记录的曲目 ID 不一致" or spec) .. (error and "；" .. error or "")
    end
    if active_map[id] then return nil, nil end
    spec.revision, spec.directory = item.revision, item.root_dir
    return spec, nil
end

local function stage_directory(root, active_map, batch_seen)
    local spec = inspect(root)
    local id = spec.song_id
    assert(not pending[id], id .. " 正在等待成绩清理")
    assert(not batch_seen[id] and not platform.store_get(namespace, id) and not active_map[id], id .. " 已导入")
    assert(#catalog.check_official_collisions({id}).collided == 0, id .. " 属于原版曲库")
    local record = assert(platform.store_commit(namespace, id, root))
    batch_seen[id] = true
    spec.revision, spec.directory = record.revision, record.root_dir
    return spec
end

local function import_tree(root, imported, failed)
    local roots = {root}
    local cursor = 1
    local active_map = live_set()
    local batch_seen = {}
    local staged_specs = {}
    while cursor <= #roots do
        local dir = roots[cursor]
        cursor = cursor + 1
        local files = assert(platform.import_entries(dir))
        if first_file(files, descriptors) then
            local success, result = pcall(stage_directory, dir, active_map, batch_seen)
            if success then staged_specs[#staged_specs + 1] = result
            else failed[#failed + 1] = tostring(result) end
        else
            local children = {}
            for name, kind in pairs(files) do
                if kind == "directory" then children[#children + 1] = name end
            end
            table.sort(children)
            for _, name in ipairs(children) do roots[#roots + 1] = dir .. "/" .. name end
        end
    end
    publish_batch(staged_specs, imported, failed, true)
end

local function import_dropzone()
    if busy then return end
    if not ready then alert("原生曲库尚未就绪。") return end
    if not platform.ensure_import_dropzone then
        alert("当前宿主不支持暂存目录导入。")
        return
    end
    local dropzone, derr = platform.ensure_import_dropzone()
    if not dropzone then
        alert("无法访问暂存目录：" .. tostring(derr))
        return
    end
    busy = true
    local imported, failed = {}, {}
    local ok, err = pcall(function()
        local entries = assert(platform.import_entries(dropzone))
        if first_file(entries, descriptors) then
            import_tree(dropzone, imported, failed)
            return
        end
        local names = {}
        for name in pairs(entries) do names[#names + 1] = name end
        table.sort(names)
        local staging = (platform.status() or {}).staging_root or ""
        local zip_idx = 0
        for _, name in ipairs(names) do
            local kind = entries[name]
            local full = dropzone .. "/" .. name
            if kind == "directory" then
                import_tree(full, imported, failed)
            elseif kind == "file" and name:lower():sub(-4) == ".zip" and staging ~= "" then
                zip_idx = zip_idx + 1
                local stage_dir = staging .. "/tmp_drop_" .. tostring(zip_idx)
                local extracted = stage_dir .. "/extracted"
                local zok, zerr = platform.extract_zip_secure(full, extracted)
                if zok then
                    local tok, terr = pcall(import_tree, extracted, imported, failed)
                    if not tok then failed[#failed + 1] = name .. ": " .. tostring(terr) end
                else
                    failed[#failed + 1] = name .. ": " .. tostring(zerr)
                end
                if platform.release_import_stage then platform.release_import_stage(stage_dir) end
            end
        end
    end)
    catalog.refresh_song_list()
    busy = false
    if not ok then
        alert("暂存目录导入失败。\n" .. tostring(err))
        return
    end
    if #imported == 0 and #failed == 0 then
        alert("暂存目录为空。请将曲目文件夹或 ZIP 放入：\n" .. dropzone)
        return
    end
    local message = #imported > 0 and ("已导入 " .. table.concat(imported, "、")) or "未导入曲目"
    if #failed > 0 then message = message .. "\n" .. table.concat(failed, "\n") end
    alert(message)
end

local function start_picker(zip)
    if busy then return end
    if not ready then alert("原生曲库尚未就绪。") return end
    if not has_jni_bridge() then
        import_dropzone()
        return
    end
    busy = true
    local function completed(ok, path, picker_error)
        if not ok then
            busy = false
            if picker_error ~= "Cancelled" then alert(picker_error) end
            return
        end
        local stage = zip and path:match("^(.*)/[^/]+$") or path
        local function import()
            local root = stage
            if zip then
                root = stage .. "/extracted"
                assert(platform.extract_zip_secure(path, root))
            end
            local imported, failed = {}, {}
            import_tree(root, imported, failed)
            catalog.refresh_song_list()
            local message = #imported > 0 and ("已导入 " .. table.concat(imported, "、")) or "未导入曲目"
            if #failed > 0 then message = message .. "\n" .. table.concat(failed, "\n") end
            return message
        end
        local success, message = pcall(import)
        local released, release_error = platform.release_import_stage(stage)
        busy = false
        if not released then message = tostring(message) .. "\n" .. tostring(release_error) end
        alert(success and message or ("导入失败。\n" .. tostring(message)))
    end
    local request
    if zip then request = platform.pick_file("*/*", completed)
    else request = platform.pick_directory(completed) end
    if not request or request == 0 then
        busy = false
        alert("无法打开文件选择器。")
    end
end

local function confirm_remove(ids)
    if #ids == 0 then alert("曲库中没有该曲目。") return end
    local prompt = (#ids == 1)
        and ("从自制曲库中清除 " .. ids[1] .. " 及其本地成绩？")
        or ("清除所选 " .. tostring(#ids) .. " 首曲目资源和本地成绩？")
    local function do_remove(ok)
        if not ok or busy then return end
        local failed = remove_batch(ids)
        catalog.refresh_song_list()
        alert(#failed == 0 and "清理完成。" or ("部分清理待重试。\n" .. table.concat(failed, "\n")))
    end
    if not has_jni_bridge() and can_cocos_modal() then
        open_cocos_modal("清除自制曲", prompt, {
            {label = "清除", accent = true, on_click = function() do_remove(true) end},
            {label = "取消", accent = false, on_click = function() do_remove(false) end}
        })
        return
    end
    platform.show_confirm("清除自制曲", prompt, "清除", "取消", do_remove)
end

local function open_cocos_delete_picker(ids, page)
    local page_size = 4
    local total_pages = math.max(1, math.ceil(#ids / page_size))
    page = math.max(1, math.min(total_pages, page or 1))
    local start_idx = (page - 1) * page_size + 1
    local end_idx = math.min(#ids, start_idx + page_size - 1)
    local buttons = {}
    local preview_lines = {"选择要清除的自制曲（第 " .. tostring(page) .. "/" .. tostring(total_pages) .. " 页）："}
    for i = start_idx, end_idx do
        local sid = ids[i]
        preview_lines[#preview_lines + 1] = tostring(i) .. ". " .. sid
        buttons[#buttons + 1] = {
            label = #sid > 14 and (sid:sub(1, 12) .. "..") or sid,
            accent = true,
            on_click = function() confirm_remove({sid}) end
        }
    end
    if page > 1 then
        buttons[#buttons + 1] = {label = "上一页", on_click = function() open_cocos_delete_picker(ids, page - 1) end}
    end
    if page < total_pages then
        buttons[#buttons + 1] = {label = "下一页", on_click = function() open_cocos_delete_picker(ids, page + 1) end}
    end
    buttons[#buttons + 1] = {label = "取消"}
    open_cocos_modal("清除单曲", table.concat(preview_lines, "\n"), buttons)
end

local function remove_one()
    if busy or not ready then return end
    if not has_jni_bridge() and can_cocos_modal() then
        local ids = {}
        local seen = {}
        for _, rec in ipairs(platform.store_list(namespace)) do
            if not is_reserved_store_id(rec.item_id) then
                seen[rec.item_id] = true
                ids[#ids + 1] = rec.item_id
            end
        end
        for id in pairs(pending) do
            if valid_id(id) and not is_reserved_store_id(id) and not seen[id] then ids[#ids + 1] = id end
        end
        table.sort(ids)
        if #ids == 0 then alert("曲库中没有自制曲目。") return end
        open_cocos_delete_picker(ids, 1)
        return
    end
    platform.show_input("清除自制曲", "曲目 ID", "", "继续", "取消", function(ok, id)
        if not ok then return end
        if valid_id(id) and not is_reserved_store_id(id) and (platform.store_get(namespace, id) or pending[id]) then
            confirm_remove({id})
        else
            alert("曲库中没有该曲目。")
        end
    end)
end

local function remove_all()
    if busy or not ready then return end
    local ids = {}
    for _, record in ipairs(platform.store_list(namespace)) do
        if not is_reserved_store_id(record.item_id) then
            ids[#ids + 1] = record.item_id
        end
    end
    confirm_remove(ids)
end

local settings = ark.settings
local function is_favorite_delete_enabled()
    if settings and settings.get_option then
        return (settings.get_option("favorite_delete") or 0) == 1
    end
    return false
end

-- Unified Per-Mod Config UI (ark.settings -> ModManager "配置")
if settings then
    local function run_from_cfg(fn)
        return function()
            if settings.close_config then
                settings.close_config(false)
            end
            fn()
        end
    end
    settings.add_category("import", "导入曲目", 10)
    settings.add_category("pack", "曲包外观与行为", 15)
    settings.add_category("manage", "曲库管理", 20)
    settings.add_action("directory", "import", "导入曲目目录",
        "通过系统文件选择器导入单个或多个自制曲目录", run_from_cfg(function() start_picker(false) end), "选择")
    settings.add_action("zip", "import", "导入 ZIP 压缩包",
        "通过系统文件选择器导入包含自制曲的 ZIP 文件", run_from_cfg(function() start_picker(true) end), "选择")
    settings.add_action("dropzone", "import", "从暂存目录导入",
        "扫描外部暂存目录并批量导入其中的自制曲与 ZIP", run_from_cfg(import_dropzone), "扫描")
    settings.add_action("pack_cover", "pack", "导入自定义曲包图片",
        "导入 PNG/JPG 覆盖 custom 曲包封面（未设置时默认使用 base 曲包封面）", run_from_cfg(import_pack_cover), "导入")
    settings.add_action("pack_cover_reset", "pack", "恢复默认曲包图片",
        "取消自定义曲包封面，恢复默认的 base 曲包封面", run_from_cfg(reset_pack_cover), "恢复")
    if settings.add_toggle then
        settings.add_toggle("favorite_delete", "pack", "使用收藏功能删除曲目",
            "允许在自定义曲包（custom）内通过点击收藏按钮删除对应自制曲", {"关闭", "打开"}, 0)
    end
    settings.add_action("delete", "manage", "清除单曲",
        "移除指定 ID 的自制曲及其本地成绩记录", run_from_cfg(remove_one), "清除")
    settings.add_action("clear", "manage", "清空自制曲",
        "清除全部已导入的自制曲资源与本地成绩", run_from_cfg(remove_all), "清空")
end

-- Optional favorite-to-delete UX inside the custom `"custom"` pack (disabled by default):
-- when enabled in config, favoriting a custom song while viewing `"custom"` prompts deletion.
if catalog.on_custom_favorite then
    catalog.on_custom_favorite(function(song_id, active_pack_id, is_active)
        if active_pack_id ~= pack then return false end
        if not is_favorite_delete_enabled() then return false end
        if busy or not ready then return true end
        if not is_active then
            alert("这首歌曲已删除，请重新打开曲目列表。")
            return true
        end
        confirm_remove({song_id})
        return true
    end)
end

if ark.events and ark.events.on_scene_exit then
    ark.events.on_scene_exit(function() close_fallback_modal() end)
end

ark.events.on_frame(function()
    if loaded then return end
    if not restore_queue then
        local status = catalog.live_status()
        if not status.catalogue_ready or not status.hooks_installed or not status.file_utils_hooked then return end
        local scores = ark.game.get_not_saved_state()
        if not (scores.cloud_filter_active and scores.normal_submit_hooked and scores.online_eligible_hooked) then
            ark.log("warn", "Custom library awaits native score isolation")
            loaded = true
            return
        end
        local ok, error = ensure_pack()
        if not ok then
            ark.log("warn", "Custom pack unavailable: " .. tostring(error))
            loaded = true
            return
        end
        restore_pack_cover()
        restore_queue = {}
        local seen = {}
        for _, item in ipairs(platform.store_list(namespace)) do
            if not is_reserved_store_id(item.item_id) then
                seen[item.item_id] = true
                restore_queue[#restore_queue + 1] = item
            end
        end
        for id in pairs(pending) do
            if valid_id(id) and not is_reserved_store_id(id) and not seen[id] then
                restore_queue[#restore_queue + 1] = {item_id = id}
            end
        end
    end
    if restore_index <= #restore_queue then
        local active_map = live_set()
        local chunk_specs = {}
        local chunk_limit = 32
        local processed = 0
        while restore_index <= #restore_queue and processed < chunk_limit do
            local item = restore_queue[restore_index]
            restore_index = restore_index + 1
            processed = processed + 1
            if item.root_dir then
                local spec, err = prepare_restore_item(item, active_map)
                if spec then
                    chunk_specs[#chunk_specs + 1] = spec
                elseif err then
                    notices[#notices + 1] = item.item_id .. " " .. tostring(err)
                end
            else
                local ok, err = remove(item.item_id)
                if not ok then notices[#notices + 1] = item.item_id .. " " .. tostring(err) end
            end
        end
        if #chunk_specs > 0 then
            local restored_ids, failed_msgs = {}, {}
            publish_batch(chunk_specs, restored_ids, failed_msgs, false)
            for _, msg in ipairs(failed_msgs) do notices[#notices + 1] = msg end
        end
        if restore_index <= #restore_queue then return end
    end
    loaded, ready = true, true
    ark.log("info", "Custom library ready: pack=" .. pack .. " restored=" .. tostring(#restore_queue)
        .. " errors=" .. tostring(#notices))
    catalog.refresh_song_list()
    if #notices > 0 then alert(table.concat(notices, "\n")) end
end)

-- Export typed cross-mod RPC exposing imported custom song inventory to sibling mods.
if ok_ev and std_ev.register_rpc and ark.dispatch and ark.dispatch.register then
    std_ev.register_rpc("ark.custom_importer:status", function()
        return {
            pack = pack,
            ready = ready,
            busy = busy,
            favorite_delete = is_favorite_delete_enabled(),
        }
    end)
end
