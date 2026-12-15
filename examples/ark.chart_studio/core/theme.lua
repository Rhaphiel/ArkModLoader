-- =============================================================================
-- core/theme.lua — Frosted Starlight Prism visual design system, authentic
-- Arcaea dual-font engine (Exo + NotoSansCJKsc), cached real jacket/pack cover
-- texture resolver, and responsive Cocos button/sprite helpers.
-- =============================================================================

local utils = require("core.utils")

local M = {}

local ASSET_ROOT = "ark.chart_studio/"

-- Dynamic layer offset & modal policy configured by ui/shell.lua:
--   * Standalone custom_scene: Z_OFFSET = 0, BASE_MODAL_ONLY = false
--   * Fallback song_select_takeover: Z_OFFSET = 150, BASE_MODAL_ONLY = true
M.Z_OFFSET = 0
M.BASE_MODAL_ONLY = false

-- Authentic Arcaea typography pairing (resolved via ark.ui.set_font)
M.FONT = {
    latin_bold = "Fonts/Exo-SemiBold.ttf",
    latin      = "Fonts/Exo-Medium.ttf",
    latin_geo  = "Fonts/GeosansLight.ttf",
    cjk_clean  = "Fonts/NotoSansCJKsc-Regular.otf",
    cjk_light  = "Fonts/NotoSansCJKsc-Light.otf",
    cjk_full   = "ark.mod_manager/Fonts/L2-Semibold.ttf",
}

M.TEX = {
    backdrop = ASSET_ROOT .. "bg/studio_backdrop.jpg",
    panel_glass = ASSET_ROOT .. "ui/frames/panel_glass.png",
    panel_dark = ASSET_ROOT .. "ui/frames/panel_glass_dark.png",
    panel_header = ASSET_ROOT .. "ui/frames/panel_header.png",
    card_normal = ASSET_ROOT .. "ui/frames/card_normal.png",
    card_selected = ASSET_ROOT .. "ui/frames/card_selected.png",
    card_custom = ASSET_ROOT .. "ui/frames/card_custom.png",
    card_hidden = ASSET_ROOT .. "ui/frames/card_hidden.png",
    btn_primary = ASSET_ROOT .. "ui/frames/btn_primary.png",
    btn_primary_prs = ASSET_ROOT .. "ui/frames/btn_primary_pressed.png",
    btn_secondary = ASSET_ROOT .. "ui/frames/btn_secondary.png",
    btn_secondary_prs = ASSET_ROOT .. "ui/frames/btn_secondary_pressed.png",
    btn_danger = ASSET_ROOT .. "ui/frames/btn_danger.png",
    btn_chip = ASSET_ROOT .. "ui/frames/btn_chip.png",
    btn_chip_active = ASSET_ROOT .. "ui/frames/btn_chip_active.png",
    dock_slot = ASSET_ROOT .. "ui/frames/dock_slot.png",
    entry_mainmenu = ASSET_ROOT .. "ui/frames/entry_mainmenu.png",
    entry_mainmenu_prs = ASSET_ROOT .. "ui/frames/entry_mainmenu_pressed.png",
    divider_glow = ASSET_ROOT .. "ui/frames/divider_glow.png",
    white_px = ASSET_ROOT .. "ui/frames/white_px.png",
    placeholder_pack = ASSET_ROOT .. "ui/placeholders/placeholder_pack.png",
    placeholder_jacket = ASSET_ROOT .. "ui/placeholders/placeholder_jacket.png",
    diff = {
        [0] = ASSET_ROOT .. "ui/badges/diff_pst.png",
        [1] = ASSET_ROOT .. "ui/badges/diff_prs.png",
        [2] = ASSET_ROOT .. "ui/badges/diff_ftr.png",
        [3] = ASSET_ROOT .. "ui/badges/diff_byd.png",
        [4] = ASSET_ROOT .. "ui/badges/diff_etr.png",
    },
    lamp = {
        pm = ASSET_ROOT .. "ui/badges/lamp_pm.png",
        fr = ASSET_ROOT .. "ui/badges/lamp_fr.png",
        clear = ASSET_ROOT .. "ui/badges/lamp_clear.png",
        fail = ASSET_ROOT .. "ui/badges/lamp_fail.png",
        none = ASSET_ROOT .. "ui/badges/lamp_none.png",
    },
    icon = {
        import = ASSET_ROOT .. "ui/icons/icon_import.png",
        edit = ASSET_ROOT .. "ui/icons/icon_edit.png",
        show = ASSET_ROOT .. "ui/icons/icon_show.png",
        hide = ASSET_ROOT .. "ui/icons/icon_hide.png",
        play = ASSET_ROOT .. "ui/icons/icon_play.png",
        music = ASSET_ROOT .. "ui/icons/icon_music.png",
        shuffle = ASSET_ROOT .. "ui/icons/icon_shuffle.png",
        settings = ASSET_ROOT .. "ui/icons/icon_settings.png",
        native = ASSET_ROOT .. "ui/icons/icon_native.png",
        dock = ASSET_ROOT .. "ui/icons/icon_dock.png",
        conflict = ASSET_ROOT .. "ui/icons/icon_conflict.png",
        pack = ASSET_ROOT .. "ui/icons/icon_pack.png",
        search = ASSET_ROOT .. "ui/icons/icon_search.png",
        trash = ASSET_ROOT .. "ui/icons/icon_trash.png",
        undo = ASSET_ROOT .. "ui/icons/icon_undo.png",
        close = ASSET_ROOT .. "ui/icons/icon_close.png",
        star = ASSET_ROOT .. "ui/icons/icon_star.png",
        star_off = ASSET_ROOT .. "ui/icons/icon_star_off.png",
        folder = ASSET_ROOT .. "ui/icons/icon_folder.png",
        plus = ASSET_ROOT .. "ui/icons/icon_plus.png",
    },
}

M.COLOR = {
    text = { 242, 247, 255 },
    subtext = { 176, 192, 226 },
    muted = { 124, 140, 178 },
    cyan = { 112, 232, 255 },
    violet = { 200, 152, 255 },
    rose = { 255, 118, 162 },
    gold = { 255, 222, 122 },
    emerald = { 112, 242, 174 },
    dark_scrim = { 8, 11, 22 },
    diff = {
        [0] = { 96, 216, 255 },
        [1] = { 128, 236, 142 },
        [2] = { 216, 134, 255 },
        [3] = { 255, 104, 134 },
        [4] = { 168, 152, 255 },
    },
    side = {
        [0] = { 120, 226, 255 }, -- Light
        [1] = { 202, 128, 255 }, -- Conflict
        [2] = { 226, 232, 245 }, -- Colorless
        [3] = { 255, 188, 138 }, -- Lephon
        [4] = { 92, 104, 224 },  -- Konzetsu (Arcaea 7.x Divine Oblivion)
    },
}

M.DIFF_NAMES = { [0] = "PST", [1] = "PRS", [2] = "FTR", [3] = "BYD", [4] = "ETR" }
function M.diff_name(rc, alias)
    local n = tonumber(rc)
    local a = tonumber(alias) or 0
    if n == 3 and a == 1 then return "INS" end
    return M.DIFF_NAMES[n] or tostring(rc or "")
end
M.SIDE_NAMES = {
    [0] = "光芒 Light",
    [1] = "纷争 Conflict",
    [2] = "消色 Colorless",
    [3] = "Lephon",
    [4] = "根绝 Konzetsu",
}
function M.side_name(side)
    local n = tonumber(side)
    if n == nil then return "Unknown" end
    if M.SIDE_NAMES[n] then return M.SIDE_NAMES[n] end
    return "Side " .. tostring(math.floor(n))
end
M.SECTION_NAMES = {
    all = "全部",
    custom = "自制",
    arcaea = "Arcaea",
    mainstory = "主线",
    mainstory2 = "主线 II",
    sidestory = "支线",
    collab = "联动",
    variety = "精选",
    hidden = "已隐藏",
}

M.VALID_SECTIONS = {
    arcaea = true,
    mainstory = true,
    mainstory2 = true,
    sidestory = true,
    collab = true,
    variety = true,
}

-- =============================================================================
-- Authentic Arcaea Dual-Font Selector
-- =============================================================================

local function is_pure_ascii(s)
    if type(s) ~= "string" then return true end
    return not s:find("[\128-\255]")
end

local function pick_font_for_text(text, role)
    if is_pure_ascii(text) then
        if role == "bold" or role == "title" or role == "badge" or role == "num" then
            return M.FONT.latin_bold
        elseif role == "geo" then
            return M.FONT.latin_geo
        end
        return M.FONT.latin
    end
    -- For arbitrary user/catalog strings (Japanese/Korean/rare Hanzi), use full-glyph CJK font
    if role == "dynamic" then
        return M.FONT.cjk_full
    end
    if role == "ui_light" then
        return M.FONT.cjk_light
    end
    -- Controlled Studio UI chrome uses sleek Arcaea NotoSansCJKsc-Regular
    return M.FONT.cjk_clean
end

function M.apply_smart_font(node, text, role)
    if not node or node == 0 or not ark or not ark.ui or not ark.ui.set_font then return end
    local font = pick_font_for_text(text, role)
    if font then
        pcall(ark.ui.set_font, node, font)
    end
end

function M.set_label_text(node, text, role)
    if not node or node == 0 or not ark.ui.is_valid(node) then return end
    local str = tostring(text or "")
    M.apply_smart_font(node, str, role)
    ark.ui.set_text(node, str)
end

-- =============================================================================
-- Click SFX & Visual Helpers
-- =============================================================================

function M.play_click_sfx()
    if ark and ark.ui and ark.ui.play_sfx then
        pcall(ark.ui.play_sfx, 13)
    end
end

function M.set_color(node, col)
    if not node or node == 0 or not col then return end
    ark.ui.set_color(node, col[1] or 255, col[2] or 255, col[3] or 255)
end

function M.fit_sprite(node, w, h)
    if not node or node == 0 then return end
    local sw, sh = ark.ui.get_content_size(node)
    if sw and sw > 0 and sh and sh > 0 then
        ark.ui.set_scale(node, w / sw, h / sh)
    end
end

function M.fit_sprite_aspect(node, target_w, target_h, mode)
    if not node or node == 0 then return end
    local sw, sh = ark.ui.get_content_size(node)
    if not sw or sw <= 0 or not sh or sh <= 0 then return end
    local sx = target_w / sw
    local sy = target_h / sh
    local s = (mode == "contain") and math.min(sx, sy) or math.max(sx, sy)
    ark.ui.set_scale(node, s, s)
end

-- =============================================================================
-- Cached Real Song Jacket & Pack Cover Texture Loader
-- =============================================================================

local tex_cache = {
    rev = -1,
    songs = {}, -- key -> winning texture path (or placeholder)
    packs = {}, -- pack_id -> winning texture path (or placeholder)
}

function M.invalidate_texture_cache(rev)
    tex_cache.rev = rev or (tex_cache.rev + 1)
    tex_cache.songs = {}
    tex_cache.packs = {}
end

local function try_apply_candidates(sprite, candidates, w, h, aspect_mode, fallback_tex)
    if not sprite or sprite == 0 or not ark.ui.is_valid(sprite) then return fallback_tex end
    if ark.ui.set_sprite_texture then
        for _, path in ipairs(candidates) do
            if type(path) == "string" and path ~= "" then
                local ok, applied = pcall(ark.ui.set_sprite_texture, sprite, path)
                if ok and applied then
                    if aspect_mode then
                        M.fit_sprite_aspect(sprite, w, h, aspect_mode)
                    else
                        M.fit_sprite(sprite, w, h)
                    end
                    return path
                end
            end
        end
    end
    if fallback_tex and ark.ui.set_sprite_texture then
        pcall(ark.ui.set_sprite_texture, sprite, fallback_tex)
    end
    M.fit_sprite(sprite, w, h)
    return fallback_tex
end

function M.apply_song_jacket(sprite, song, diff, w, h, thumb, custom_rec)
    if not sprite or sprite == 0 or not song then return end
    local rc = tonumber(diff) or 2
    local key = song.id .. ":" .. tostring(rc) .. (thumb and ":t" or ":hd")
    local cached = tex_cache.songs[key]
    if cached then
        if ark.ui.set_sprite_texture then
            pcall(ark.ui.set_sprite_texture, sprite, cached)
        end
        M.fit_sprite_aspect(sprite, w, h, "contain")
        return
    end

    local cands = {}
    local seen = {}
    local function add(p)
        if type(p) == "string" and p ~= "" and not seen[p] then
            seen[p] = true
            cands[#cands + 1] = p
        end
    end

    -- 1. Custom song user-imported jackets (highest priority)
    if custom_rec and custom_rec.directory and custom_rec.directory ~= "" then
        if type(custom_rec.jacket_files) == "table" and custom_rec.jacket_files[rc] and custom_rec.jacket_files[rc] ~= "" then
            add(utils.join_path(custom_rec.directory, custom_rec.jacket_files[rc]))
        end
        if thumb and custom_rec.small_jacket_filename and custom_rec.small_jacket_filename ~= "" then
            add(utils.join_path(custom_rec.directory, custom_rec.small_jacket_filename))
        end
        if custom_rec.jacket_filename and custom_rec.jacket_filename ~= "" then
            add(utils.join_path(custom_rec.directory, custom_rec.jacket_filename))
        end
    end

    local sid = song.id
    local d_info = song.diffs_by_rc and song.diffs_by_rc[rc]
    local has_diff_override = (d_info and d_info.jacket_override) or (rc == 3)

    -- 2. Difficulty-specific override jackets (BYD / ETR / special PST/PRS jackets)
    if has_diff_override then
        local ds = tostring(rc)
        if thumb then
            add("songs/" .. sid .. "/1080_" .. ds .. "_256.jpg")
            add("songs/dl_" .. sid .. "/1080_" .. ds .. "_256.jpg")
            add("songs/" .. sid .. "/" .. ds .. "_256.jpg")
            add("songs/dl_" .. sid .. "/" .. ds .. "_256.jpg")
        end
        add("songs/" .. sid .. "/1080_" .. ds .. ".jpg")
        add("songs/dl_" .. sid .. "/1080_" .. ds .. ".jpg")
        add("songs/" .. sid .. "/" .. ds .. ".jpg")
        add("songs/dl_" .. sid .. "/" .. ds .. ".jpg")
    end

    -- 3. Standard & dl_* APK jackets (covers BOTH 1080_* and the 34 legacy non-1080 songs!)
    if thumb then
        add("songs/" .. sid .. "/1080_base_256.jpg")
        add("songs/dl_" .. sid .. "/1080_base_256.jpg")
        add("songs/" .. sid .. "/base_256.jpg")
        add("songs/dl_" .. sid .. "/base_256.jpg")
        add("songs/" .. sid .. "/1080_base.jpg")
        add("songs/dl_" .. sid .. "/1080_base.jpg")
        add("songs/" .. sid .. "/base.jpg")
        add("songs/dl_" .. sid .. "/base.jpg")
        add("songs/" .. sid .. "/base_256.png")
        add("songs/" .. sid .. "/base.png")
    else
        add("songs/" .. sid .. "/1080_base.jpg")
        add("songs/dl_" .. sid .. "/1080_base.jpg")
        add("songs/" .. sid .. "/base.jpg")
        add("songs/dl_" .. sid .. "/base.jpg")
        add("songs/" .. sid .. "/1080_base_256.jpg")
        add("songs/dl_" .. sid .. "/1080_base_256.jpg")
        add("songs/" .. sid .. "/base_256.jpg")
        add("songs/dl_" .. sid .. "/base_256.jpg")
        add("songs/" .. sid .. "/base.png")
    end
    if ark and ark.catalog and ark.catalog.get_jacket_path then
        local ok, p = pcall(ark.catalog.get_jacket_path, sid, rc)
        if ok and type(p) == "string" and p ~= "" then
            add(p)
        end
    end

    local winner = try_apply_candidates(sprite, cands, w, h, "contain", M.TEX.placeholder_jacket)
    tex_cache.songs[key] = winner or M.TEX.placeholder_jacket
end

function M.apply_pack_cover(sprite, pack, w, h)
    if not sprite or sprite == 0 or not pack then return end
    if pack.is_virtual then
        if ark.ui.set_sprite_texture then
            pcall(ark.ui.set_sprite_texture, sprite, M.TEX.placeholder_pack)
        end
        M.fit_sprite_aspect(sprite, w, h, "contain")
        return
    end
    local pid = pack.id
    local cached = tex_cache.packs[pid]
    if cached then
        if ark.ui.set_sprite_texture then
            pcall(ark.ui.set_sprite_texture, sprite, cached)
        end
        M.fit_sprite_aspect(sprite, w, h, "contain")
        return
    end

    local cands = {}
    if type(pack.cover_path) == "string" and pack.cover_path ~= "" then
        cands[#cands + 1] = pack.cover_path
    end
    -- Real Arcaea 7.x APK pack cover naming:
    --   * Main packs:   songs/pack/1080_select_<id>.png
    --   * Append packs: songs/pack/1080/select_<id>.png
    --   * Fallback/SD:  songs/pack/select_<id>.png
    cands[#cands + 1] = "songs/pack/1080_select_" .. pid .. ".png"
    cands[#cands + 1] = "songs/pack/1080/select_" .. pid .. ".png"
    cands[#cands + 1] = "songs/pack/select_" .. pid .. ".png"
    cands[#cands + 1] = "songs/pack/1080_select_" .. pid .. "_locked.png"
    cands[#cands + 1] = "songs/pack/1080/select_" .. pid .. "_locked.png"
    cands[#cands + 1] = "songs/pack/select_" .. pid .. "_locked.png"
    cands[#cands + 1] = "songs/pack/1080_select_" .. pid .. ".jpg"

    local winner = try_apply_candidates(sprite, cands, w, h, "contain", M.TEX.placeholder_pack)
    tex_cache.packs[pid] = winner or M.TEX.placeholder_pack
end

-- =============================================================================
-- Node & Button Factories
-- =============================================================================

function M.make_sprite(parent, tex, x, y, w, h, z, ax, ay, raw_z)
    local zz = (z or 0) + (raw_z and 0 or M.Z_OFFSET)
    local node = ark.ui.create_sprite(parent, tex, zz)
    if not node or node == 0 then return 0 end
    ark.ui.set_anchor(node, ax or 0.0, ay or 0.0)
    ark.ui.set_pos(node, x or 0, y or 0)
    if w and h then
        M.fit_sprite(node, w, h)
    end
    return node
end

function M.make_solid(parent, x, y, w, h, col, opacity, z, ax, ay, raw_z)
    local node = M.make_sprite(parent, M.TEX.white_px, x, y, w, h, z or 0, ax or 0.0, ay or 0.0, raw_z)
    if node ~= 0 then
        M.set_color(node, col or M.COLOR.dark_scrim)
        ark.ui.set_opacity(node, opacity or 200)
    end
    return node
end

function M.make_label(parent, text, scale, col, x, y, z, ax, ay, max_px, font_role, raw_z)
    local shown = max_px and utils.truncate_px(text, max_px, scale) or tostring(text or "")
    local zz = (z or 2) + (raw_z and 0 or M.Z_OFFSET)
    local node = ark.ui.create_label(parent, shown, scale or 0.68, zz)
    if not node or node == 0 then return 0 end
    ark.ui.set_anchor(node, ax or 0.0, ay or 0.5)
    ark.ui.set_pos(node, x or 0, y or 0)
    if col then M.set_color(node, col) end
    M.apply_smart_font(node, shown, font_role)
    return node
end

-- Create a clean interactive glass button with automatic touch registry tracking
-- opts = { x, y, w, h, z, raw_z, style="secondary"|"primary"|"danger"|"chip"|"dock",
--          text, text_scale, text_color, font_role, icon, icon_size, active,
--          modal_only (defaults to theme.BASE_MODAL_ONLY), on_click, registry }
function M.make_button(parent, opts)
    local x, y = opts.x or 0, opts.y or 0
    local w, h = opts.w or 120, opts.h or 40
    local z = opts.z or 4
    local raw_z = opts.raw_z
    local style = opts.style or "secondary"

    local norm_tex, prs_tex = M.TEX.btn_secondary, M.TEX.btn_secondary_prs
    if style == "primary" then
        norm_tex, prs_tex = M.TEX.btn_primary, M.TEX.btn_primary_prs
    elseif style == "danger" then
        norm_tex, prs_tex = M.TEX.btn_danger, M.TEX.btn_danger
    elseif style == "chip" then
        norm_tex = opts.active and M.TEX.btn_chip_active or M.TEX.btn_chip
        prs_tex = M.TEX.btn_chip_active
    elseif style == "dock" then
        norm_tex, prs_tex = M.TEX.dock_slot, M.TEX.btn_chip_active
    elseif style == "card" then
        norm_tex = opts.active and M.TEX.card_selected or M.TEX.card_normal
        prs_tex = M.TEX.card_selected
    end

    local bg = M.make_sprite(parent, norm_tex, x, y, w, h, z, 0.0, 0.0, raw_z)
    local bg_prs = 0
    if prs_tex and prs_tex ~= norm_tex then
        bg_prs = M.make_sprite(parent, prs_tex, x, y, w, h, z + 1, 0.0, 0.0, raw_z)
        ark.ui.set_visible(bg_prs, false)
    end

    local icon_node = 0
    local lbl_node = 0
    local has_icon = type(opts.icon) == "string" and opts.icon ~= ""
    local has_text = type(opts.text) == "string" and opts.text ~= ""
    local isz = opts.icon_size or math.min(24, math.floor(h * 0.56))
    local f_role = opts.font_role or (style == "primary" and "bold" or "ui")

    if has_icon and has_text then
        local ix = x + 12 + isz * 0.5
        icon_node = M.make_sprite(parent, opts.icon, ix, y + h * 0.5, isz, isz, z + 2, 0.5, 0.5, raw_z)
        local tx = x + 16 + isz
        local tw = math.max(24, w - (22 + isz))
        lbl_node = M.make_label(
            parent, opts.text, opts.text_scale or 0.62, opts.text_color or M.COLOR.text,
            tx, y + h * 0.5, z + 2, 0.0, 0.5, tw, f_role, raw_z
        )
    elseif has_icon then
        icon_node = M.make_sprite(parent, opts.icon, x + w * 0.5, y + h * 0.5, isz, isz, z + 2, 0.5, 0.5, raw_z)
    elseif has_text then
        lbl_node = M.make_label(
            parent, opts.text, opts.text_scale or 0.64, opts.text_color or M.COLOR.text,
            x + w * 0.5, y + h * 0.5, z + 2, 0.5, 0.5, w - 16, f_role, raw_z
        )
    end

    local btn_id = 0
    if bg ~= 0 and opts.on_click then
        local modal_only = M.BASE_MODAL_ONLY
        if opts.modal_only ~= nil then
            modal_only = (opts.modal_only == true)
        end
        btn_id = ark.ui.register_button(bg, modal_only, function()
            if bg_prs ~= 0 and ark.ui.is_valid(bg_prs) then
                ark.ui.set_visible(bg_prs, false)
            end
            if bg ~= 0 and ark.ui.is_valid(bg) then
                ark.ui.set_opacity(bg, 255)
            end
            M.play_click_sfx()
            if opts.on_click then opts.on_click() end
        end, function(pressed)
            if bg_prs ~= 0 and ark.ui.is_valid(bg_prs) then
                ark.ui.set_visible(bg_prs, pressed)
            elseif bg ~= 0 and ark.ui.is_valid(bg) then
                ark.ui.set_opacity(bg, pressed and 185 or 255)
            end
        end)
        if btn_id ~= 0 and type(opts.registry) == "table" then
            opts.registry[#opts.registry + 1] = btn_id
        end
    end

    local obj = {
        bg = bg,
        bg_prs = bg_prs,
        icon = icon_node,
        label = lbl_node,
        btn_id = btn_id,
        w = w,
        h = h,
    }

    function obj:set_text(txt)
        if self.label ~= 0 and ark.ui.is_valid(self.label) then
            local max_w = has_icon and (self.w - (22 + isz)) or (self.w - 16)
            M.set_label_text(self.label, utils.truncate_px(txt, max_w, opts.text_scale or 0.62), f_role)
        end
    end

    function obj:set_visible(vis)
        for _, hnd in ipairs({ self.bg, self.bg_prs, self.icon, self.label }) do
            if hnd ~= 0 and ark.ui.is_valid(hnd) then
                ark.ui.set_visible(hnd, vis and hnd ~= self.bg_prs)
            end
        end
    end

    function obj:destroy()
        if self.btn_id ~= 0 then
            pcall(ark.ui.unregister_button, self.btn_id)
            self.btn_id = 0
        end
        for _, hnd in ipairs({ self.bg, self.bg_prs, self.icon, self.label }) do
            if hnd ~= 0 and ark.ui.is_valid(hnd) then
                pcall(ark.ui.remove, hnd)
            end
        end
    end

    return obj
end

function M.clear_handles(btn_ids, scroll_ids)
    if type(btn_ids) == "table" then
        for i = #btn_ids, 1, -1 do
            if btn_ids[i] and btn_ids[i] ~= 0 then
                pcall(ark.ui.unregister_button, btn_ids[i])
            end
            btn_ids[i] = nil
        end
    end
    if type(scroll_ids) == "table" then
        for i = #scroll_ids, 1, -1 do
            if scroll_ids[i] and scroll_ids[i] ~= 0 then
                pcall(ark.ui.unregister_scroll_area, scroll_ids[i])
            end
            scroll_ids[i] = nil
        end
    end
end

return M
