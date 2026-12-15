-- Universal Chart Fix & Special ArcTap SFX Resolver Mod (v2.0.0)
-- Upgrades `ark.arctap_sfx_patch` into a unified pure-Lua chart compatibility & SFX fix suite:
--   1. Special ArcTap / Song SFX resolver (Android `file:///android_asset/`, `assets/`, iOS bundle paths,
--      VFS / imported custom songs / hot-update `cb/active/`, case & `.wav`/`.ogg` fallbacks,
--      plus missing-SFX crash guard so `FMOD_ERR_FILE_NOTFOUND` never aborts gameplay).
--   2. Green Arc & extended arc colors (`extended_arc_colors`, preserving Color 2 & Color 3).
--   3. Extended AST & TimingGroup parameters (`set_extended_ast_mode`: `designant`, `tracecol`,
--      `anglex`, `angley`, `noinput`, `fadingholds`, plus `traceol` / 8-digit `tracecolRRGGBBAA`
--      / `anglexy` compatibility via `on_timinggroup_attrs` & `on_aff_preprocess`).
--   4. `camera(...)` control events on all charts (`all_camera`).
--   5. Authored wide/narrow ArcTap spans (`set_authored_arctap_spans`, 大小天键).
--   6. All `scenecontrol(...)` events (`all_scenecontrol`, including `enwidenlanes`, `enwidencamera`,
--      `hidegroup`, `trackdisplay`, etc.), extended arc/sky rules (`extended_arc_rules`),
--      `maya` hidden ArcTap groups, and `allowmemes()` directive compatibility.

local ok_ev, std_ev = pcall(require, "ark_stdlib.event_helpers")

local MOD_ID = "ark.arctap_sfx_patch"
local SILENT_VPATH_PRIMARY = MOD_ID .. "/ark_chart_fix_silent.wav"
local SILENT_VPATH_SHORT = "ark_chart_fix_silent.wav"

local KEYS = {
    enabled               = "enabled",
    missing_sfx_fallback  = "missing_sfx_fallback",
    green_arc_fix         = "green_arc_fix",
    extended_ast_params   = "extended_ast_params",
    allow_camera          = "allow_camera",
    allow_authored_arctap = "allow_authored_arctap",
    allow_all_scenecontrol = "allow_all_scenecontrol",
    extended_arc_rules    = "extended_arc_rules",
    aff_compat_preprocess = "aff_compat_preprocess",
}

local SETTING_DEFAULTS = {
    enabled = 1,
    missing_sfx_fallback = 1,
    green_arc_fix = 1,
    extended_ast_params = 1,
    allow_camera = 1,
    allow_authored_arctap = 1,
    allow_all_scenecontrol = 1,
    extended_arc_rules = 1,
    aff_compat_preprocess = 1,
}

local stats = {
    sfx_resolved_vfs = 0,
    sfx_resolved_variant = 0,
    sfx_fallback_silent = 0,
    sfx_fallback_default = 0,
    aff_preprocessed = 0,
    tg_enhanced = 0,
    last_rules = {},
    extended_ast_active = false,
    authored_arctap_active = false,
    experimental_available = true,
}

local function opt_on(key)
    local def = SETTING_DEFAULTS[key] or 1
    if ok_ev and std_ev and std_ev.get_setting then
        return std_ev.get_setting(key, "option", def) ~= 0
    end
    if ark.settings and ark.settings.get_option then
        local v = ark.settings.get_option(key)
        if v ~= nil then return v ~= 0 end
    end
    return def ~= 0
end

-- Register settings categories & toggles (keeps declarative mod.json in sync with CocosUI / WebView)
if ark.settings then
    if ark.settings.add_category then
        ark.settings.add_category("sfx", "特殊天键音效", 10)
        ark.settings.add_category("chart", "通用谱面特性", 20)
    end
    if ark.settings.add_toggle then
        ark.settings.add_toggle(KEYS.enabled, "sfx", "特殊天键音频补丁",
            "支持热更新与自制曲特殊音效（Android/iOS 全平台路径解析）", {"关闭", "打开"}, 1)
        ark.settings.add_toggle(KEYS.missing_sfx_fallback, "sfx", "缺失音效防崩兜底",
            "自制谱缺失 empty_wav 等音效时回退静音/默认音效，防止 FMOD 闪退", {"关闭", "打开"}, 1)
        ark.settings.add_toggle(KEYS.green_arc_fix, "chart", "绿蛇与扩展音弧色修复",
            "保留谱面中的绿蛇（颜色 2）与颜色 3 音弧", {"关闭", "打开"}, 1)
        ark.settings.add_toggle(KEYS.extended_ast_params, "chart", "扩展语法与参数支持",
            "允许 designant、tracecol、anglex、angley 等扩展参数", {"关闭", "打开"}, 1)
        ark.settings.add_toggle(KEYS.allow_camera, "chart", "允许 Camera 镜头",
            "为所有谱面（含自制谱）开放 camera(...) 镜头控制", {"关闭", "打开"}, 1)
        ark.settings.add_toggle(KEYS.allow_authored_arctap, "chart", "允许大小天键",
            "开放颜色 3 宽窄天键门禁与 3D 宽度缩放", {"关闭", "打开"}, 1)
        ark.settings.add_toggle(KEYS.allow_all_scenecontrol, "chart", "允许全部 SceneControl",
            "开放 enwidenlanes、enwidencamera、hidegroup、trackdisplay 等全部场景控制", {"关闭", "打开"}, 1)
        ark.settings.add_toggle(KEYS.extended_arc_rules, "chart", "扩展音弧与天空规则",
            "开启扩展音弧规则，并兼容 maya 隐藏组与 allowmemes 指令", {"关闭", "打开"}, 1)
        ark.settings.add_toggle(KEYS.aff_compat_preprocess, "chart", "AFF 兼容预处理",
            "自动规范化 traceol 拼写、8 位 tracecolRRGGBBAA 与 anglexy 简写", {"关闭", "打开"}, 1)
    end
    if ark.settings.enable_native_page_injection then
        ark.settings.enable_native_page_injection(true)
    end
end

-- =============================================================================
-- Part 1: Special ArcTap / Song SFX Resolver + Missing-SFX Crash Prevention
-- =============================================================================

local ASSET_URI_PREFIX = "file:///android_asset/"
local ASSETS_PREFIX = "assets/"

local SILENT_STEMS = {
    empty = true,
    none = true,
    null = true,
    silent = true,
    silence = true,
    mute = true,
    blank = true,
    nosfx = true,
    no_sfx = true,
}

local function extract_virtual_path(raw_path)
    if type(raw_path) ~= "string" or raw_path == "" then return nil end
    local norm = raw_path:gsub("\\", "/")
    -- Avoid re-resolving host paths already pointing into ArkModLoader's own storage/asset store
    if norm:find("/ark_asset_store/", 1, true) or norm:find("/arkmodloader/", 1, true) then
        return nil
    end
    if norm:sub(1, #ASSET_URI_PREFIX) == ASSET_URI_PREFIX then
        return norm:sub(#ASSET_URI_PREFIX + 1)
    end
    if norm:sub(1, #ASSETS_PREFIX) == ASSETS_PREFIX then
        return norm:sub(#ASSETS_PREFIX + 1)
    end
    -- iOS / macOS app bundle or absolute paths referencing `/songs/<id>/<file>` or `/audio/<file>`
    local bundle_songs = norm:match("^/.+/(songs/.+)$")
    if bundle_songs then return bundle_songs end
    local bundle_audio = norm:match("^/.+/(audio/.+)$")
    if bundle_audio then return bundle_audio end
    if norm:sub(1, 1) ~= "/" then
        return norm
    end
    return nil
end

local function resolve_vfs_file(vpath)
    if not (ark.vfs and ark.vfs.resolve_host_path) then return nil end
    if type(vpath) ~= "string" or vpath == "" then return nil end
    local hp = ark.vfs.resolve_host_path(vpath)
    if type(hp) == "string" and hp ~= "" then
        return hp
    end
    return nil
end

local function is_silent_sfx_filename(fname)
    if type(fname) ~= "string" then return false end
    local low = fname:lower()
    local stem = low:match("^(.+)%.[^%.]+$") or low
    if SILENT_STEMS[stem] then return true end
    if stem:sub(1, 6) == "empty_" or stem:sub(1, 7) == "silent_" or stem:sub(1, 5) == "mute_" then
        return true
    end
    return false
end

local cached_base_vfs_live = nil
local function has_live_base_asset_probe()
    if cached_base_vfs_live ~= nil then return cached_base_vfs_live end
    if not (ark.vfs and ark.vfs.describe_asset) then
        cached_base_vfs_live = false
        return false
    end
    local ok, desc = pcall(ark.vfs.describe_asset, "songs/songlist")
    cached_base_vfs_live = (ok and type(desc) == "table" and desc.exists == true)
    return cached_base_vfs_live
end

local function describe_exists(vpath)
    if not (ark.vfs and ark.vfs.describe_asset) then return nil end
    local ok, desc = pcall(ark.vfs.describe_asset, vpath)
    if ok and type(desc) == "table" then
        return desc.exists == true
    end
    return nil
end

local function is_custom_or_vfs_song(song_id)
    if type(song_id) ~= "string" or song_id == "" then return false end
    local prefix = "songs/" .. song_id .. "/"
    -- LiveCatalogService mounts `songs/<song_id>/base.ogg` and `.aff` files for every imported custom song
    if resolve_vfs_file(prefix .. "base.ogg") then return true end
    for _, rc in ipairs({ "2", "3", "4", "1", "0" }) do
        if resolve_vfs_file(prefix .. rc .. ".aff") then return true end
    end
    if ark.catalog and ark.catalog.live_status then
        local ok, st = pcall(ark.catalog.live_status)
        if ok and type(st) == "table" and type(st.custom_songs) == "table" then
            for _, cid in ipairs(st.custom_songs) do
                if cid == song_id then return true end
            end
        end
    end
    return false
end

local STOCK_SFX_VPATHS = {
    ["glass.wav"]               = "songs/dl_infinitestrife/glass.wav",
    ["kick.wav"]                = "songs/dl_arcanaeden/kick.wav",
    ["voice.wav"]               = "songs/dl_infinitestrife/voice.wav",
    ["lament_rain_beep.wav"]    = "songs/dl_lamentrain/lament_rain_beep.wav",
    ["lament_rain_special.wav"] = "songs/dl_lamentrain/lament_rain_special.wav",
}

local function resolve_silent_wav_host_path()
    return resolve_vfs_file(SILENT_VPATH_PRIMARY) or resolve_vfs_file(SILENT_VPATH_SHORT)
end

local function resolve_stock_vpath_for_fmod(vpath, is_android_asset_uri)
    local hp = resolve_vfs_file(vpath)
    if hp then return hp end
    if is_android_asset_uri then
        return ASSET_URI_PREFIX .. vpath
    end
    return nil
end

local function resolve_default_sfx_fallback(raw_path, fname)
    local is_android_uri = (raw_path:sub(1, #ASSET_URI_PREFIX) == ASSET_URI_PREFIX)
    local low_fname = type(fname) == "string" and fname:lower() or ""
    -- 1. If the missing custom SFX matches a stock Arcaea SFX name (e.g. glass.wav, kick.wav), reuse stock asset
    local stock_match = STOCK_SFX_VPATHS[low_fname]
    if stock_match then
        local resolved_stock = resolve_stock_vpath_for_fmod(stock_match, is_android_uri)
        if resolved_stock then return resolved_stock end
    end
    -- 2. Fallback to stock Arcaea arc tap SFX (`audio/arc.wav`)
    local arc_fb = resolve_stock_vpath_for_fmod("audio/arc.wav", is_android_uri)
    if arc_fb then return arc_fb end
    -- 3. Final guaranteed host-file fallback: bundled silent WAV
    return resolve_silent_wav_host_path()
end

local function resolve_sfx(raw_path)
    if not opt_on(KEYS.enabled) then
        return nil
    end
    local vpath = extract_virtual_path(raw_path)
    if not vpath or vpath == "" then return nil end
    vpath = vpath:gsub("^/+", "")

    -- 1. Direct exact match in VFS / mounted custom song / hot-update cb/active
    local host_path = resolve_vfs_file(vpath)
    if host_path and host_path ~= raw_path then
        stats.sfx_resolved_vfs = stats.sfx_resolved_vfs + 1
        return host_path
    end

    -- 2. For `songs/<song_id>/<file>`: try case & `.wav`/`.ogg` / `_wav` compatibility variants
    local song_id, fname = vpath:match("^songs/([^/]+)/(.+)$")
    if not song_id or not fname then
        return nil
    end

    local low_name = fname:lower()
    local stem, ext = low_name:match("^(.+)%.([a-z0-9]+)$")
    local variants = {}
    if low_name ~= fname then
        variants[#variants + 1] = "songs/" .. song_id .. "/" .. low_name
    end
    if stem and ext then
        local alt_ext = (ext == "wav") and "ogg" or ((ext == "ogg") and "wav" or nil)
        if alt_ext then
            variants[#variants + 1] = "songs/" .. song_id .. "/" .. stem .. "." .. alt_ext
        end
        -- Some charts ship literal `glass_wav.wav` or `glass_wav.ogg`
        variants[#variants + 1] = "songs/" .. song_id .. "/" .. stem .. "_" .. ext .. "." .. ext
        if alt_ext then
            variants[#variants + 1] = "songs/" .. song_id .. "/" .. stem .. "_" .. ext .. "." .. alt_ext
        end
    end

    for _, cand in ipairs(variants) do
        local hp = resolve_vfs_file(cand)
        if hp and hp ~= raw_path then
            stats.sfx_resolved_variant = stats.sfx_resolved_variant + 1
            return hp
        end
    end

    -- 3. Missing-SFX crash guard: prevent FMOD_ERR_FILE_NOTFOUND (18) from throwing an uncaught C++ exception!
    if not opt_on(KEYS.missing_sfx_fallback) then
        return nil
    end

    -- If the asset actually exists inside the stock APK/bundle, let native FMOD load it untouched.
    local base_exists = describe_exists(vpath)
    if base_exists == true then
        return nil
    end

    -- Only apply fallback when we KNOW the song is an imported/VFS custom song OR base APK probe confirmed missing.
    -- This preserves clean pass-through for stock APK-only paths in headless/mock environments.
    local confirmed_missing = is_custom_or_vfs_song(song_id) or (has_live_base_asset_probe() and base_exists == false)
    if not confirmed_missing then
        return nil
    end

    if is_silent_sfx_filename(fname) then
        local silent_hp = resolve_silent_wav_host_path()
        if silent_hp then
            stats.sfx_fallback_silent = stats.sfx_fallback_silent + 1
            if ark.log then
                ark.log("info", "[UniversalChartFix] Missing silent SFX '" .. vpath .. "' -> bundled silent WAV")
            end
            return silent_hp
        end
    end

    local fb = resolve_default_sfx_fallback(raw_path, fname)
    if fb and fb ~= raw_path then
        stats.sfx_fallback_default = stats.sfx_fallback_default + 1
        if ark.log then
            ark.log("warn", "[UniversalChartFix] Missing custom SFX '" .. vpath .. "' -> fallback '" .. fb .. "'")
        end
        return fb
    end

    return nil
end

if ark.audio and ark.audio.add_sfx_resolver and ark.vfs and ark.vfs.resolve_host_path then
    ark.audio.add_sfx_resolver(resolve_sfx, 50)
else
    if ark.log then
        ark.log("warn", "[UniversalChartFix] SFX resolver skipped (ark.audio.add_sfx_resolver / ark.vfs unavailable)")
    end
end

-- =============================================================================
-- Part 2: Universal Chart Pipeline Feature Unlocks (Pure Lua)
-- =============================================================================

local pending_maya_groups = {}
local pipeline_hooks_registered = false

local function parse_hex_rgb(hex6)
    if type(hex6) ~= "string" or #hex6 < 6 then return nil end
    local r = tonumber(hex6:sub(1, 2), 16)
    local g = tonumber(hex6:sub(3, 4), 16)
    local b = tonumber(hex6:sub(5, 6), 16)
    if r and g and b then
        return { r, g, b }
    end
    return nil
end

local function extract_tracecol_hex6(low_tok)
    local hex = low_tok:match("^tracec?ol#?([0-9a-f]+)$")
    if hex and (#hex == 6 or #hex == 8) then
        return hex:sub(1, 6)
    end
    return nil
end

local function normalize_timinggroup_header_attrs(raw_attrs)
    if type(raw_attrs) ~= "string" or raw_attrs == "" then return raw_attrs, false end
    local trimmed = raw_attrs:match("^%s*(.-)%s*$") or raw_attrs
    local changed = (trimmed ~= raw_attrs)
    local out = {}
    for tok in (trimmed .. "_"):gmatch("([^_]*)_") do
        if tok ~= "" then
            local low = tok:lower()
            -- Normalize `traceolRRGGBB[AA]` typo, `tracecol#RRGGBB[AA]`, or 8-digit `tracecolRRGGBBAA` -> `tracecolRRGGBB`
            local hex6 = extract_tracecol_hex6(low)
            if hex6 and low ~= ("tracecol" .. hex6) then
                out[#out + 1] = "tracecol" .. hex6
                changed = true
            else
                -- Normalize `anglexy<N>` shorthand -> `anglex<N>_angley<N>`
                local axy = low:match("^anglexy(-?%d+)$")
                if axy then
                    out[#out + 1] = "anglex" .. axy
                    out[#out + 1] = "angley" .. axy
                    changed = true
                else
                    out[#out + 1] = tok
                end
            end
        end
    end
    if not changed then return raw_attrs, false end
    return table.concat(out, "_"), true
end

local function preprocess_aff_compat(aff_text)
    if not opt_on(KEYS.aff_compat_preprocess) then return nil end
    if type(aff_text) ~= "string" or aff_text == "" then return nil end
    -- Fast path: skip full scan unless timinggroup contains traceol, 8-digit/hash tracecol, or anglexy
    local low_probe = aff_text:lower()
    if not low_probe:find("timinggroup(", 1, true) then return nil end
    if not low_probe:find("traceol", 1, true)
        and not low_probe:find("tracecol", 1, true)
        and not low_probe:find("anglexy", 1, true) then
        return nil
    end

    local any_changed = false
    local rewritten = aff_text:gsub("(timinggroup%s*%()([^%)\r\n]*)(%)%s*%{)", function(pre, attrs, post)
        local fixed, did = normalize_timinggroup_header_attrs(attrs)
        if did then
            any_changed = true
            return pre .. fixed .. post
        end
        return nil
    end)

    if any_changed then
        stats.aff_preprocessed = stats.aff_preprocessed + 1
        return rewritten
    end
    return nil
end

local function handle_timinggroup_attrs(ev)
    if type(ev) ~= "table" or type(ev.raw) ~= "string" or ev.raw == "" then
        return nil
    end
    local want_params = opt_on(KEYS.extended_ast_params)
    local want_ext_rules = opt_on(KEYS.extended_arc_rules)
    if not want_params and not want_ext_rules then
        return nil
    end

    local result = nil
    local function ensure_res()
        if not result then result = {} end
        return result
    end

    for tok in (ev.raw .. "_"):gmatch("([^_]*)_") do
        if tok ~= "" then
            local low = tok:lower()
            if want_ext_rules and low == "maya" and type(ev.group_index) == "number" then
                pending_maya_groups[ev.group_index] = true
            elseif want_params then
                -- Handle `tracecolRRGGBB`, `tracecolRRGGBBAA` (8-hex), `tracecol#RRGGBB`, and `traceol...` typo
                local hex6 = extract_tracecol_hex6(low)
                if hex6 and not ev.has_trace_color then
                    local rgb = parse_hex_rgb(hex6)
                    if rgb then
                        ensure_res().trace_rgb = rgb
                    end
                end
                local axy = low:match("^anglexy(-?%d+)$")
                if axy then
                    local v = math.tointeger(tonumber(axy))
                    if v then
                        local r = ensure_res()
                        r.anglex = v
                        r.angley = v
                    end
                end
            end
        end
    end

    if result then
        stats.tg_enhanced = stats.tg_enhanced + 1
    end
    return result
end

local function sync_chart_pipeline_rules()
    local cp = ark.chart_pipeline
    if not cp then return end

    local st = {}
    if cp.status then
        local ok_st, s = pcall(cp.status)
        if ok_st and type(s) == "table" then st = s end
    end

    -- 1. Extended AST mode (`designant`, `anglex`, `angley`, `tracecol`, `noinput`, `fadingholds`)
    local want_ext_ast = opt_on(KEYS.extended_ast_params)
    if cp.set_extended_ast_mode then
        local ok_ast, res_ast, err_ast = pcall(cp.set_extended_ast_mode, want_ext_ast)
        if ok_ast and res_ast == true then
            stats.extended_ast_active = want_ext_ast
        elseif err_ast and tostring(err_ast):find("experimental", 1, true) then
            stats.experimental_available = false
        end
    end

    -- 2. Authored ArcTap Spans (大小天键: color 3 zero-length arcs)
    local want_authored = opt_on(KEYS.allow_authored_arctap)
    if cp.set_authored_arctap_spans then
        local can_authored = (st.authored_arctap_gate_available == true)
        if can_authored or not want_authored then
            local ok_at, res_at, err_at = pcall(cp.set_authored_arctap_spans, want_authored and can_authored)
            if ok_at and res_at == true then
                stats.authored_arctap_active = (want_authored and can_authored)
            elseif err_at and tostring(err_at):find("experimental", 1, true) then
                stats.experimental_available = false
            end
        end
    end

    -- 3. Extended Chart Rules (绿蛇, camera, all scenecontrol, extended arc rules)
    -- Only request gate-patched flags when the active binary profile provides those gates,
    -- so `extended_arc_colors` & `extended_arc_rules` still succeed even on profiles without a gate patch.
    if cp.set_extended_chart_rules then
        local rules = {
            all_scenecontrol    = opt_on(KEYS.allow_all_scenecontrol) and (st.scene_control_gate_available == true),
            all_camera          = opt_on(KEYS.allow_camera) and (st.camera_control_gate_available == true),
            extended_arc_colors = opt_on(KEYS.green_arc_fix),
            extended_arc_rules  = opt_on(KEYS.extended_arc_rules),
        }
        local ok_r, res_r = pcall(cp.set_extended_chart_rules, rules)
        if ok_r and res_r == true then
            stats.last_rules = rules
        end
    end

    -- 4. Register one-time pipeline callbacks (idempotent)
    if not pipeline_hooks_registered then
        pipeline_hooks_registered = true
        if cp.on_timinggroup_attrs then
            pcall(cp.on_timinggroup_attrs, handle_timinggroup_attrs)
        end
        if cp.on_aff_preprocess then
            pcall(cp.on_aff_preprocess, preprocess_aff_compat, 5)
        end
        if cp.register_directive then
            pcall(cp.register_directive, "allowmemes", function(event)
                if opt_on(KEYS.extended_arc_rules) and event and type(event.args) == "table" and #event.args == 0 then
                    return { allowmemes = true }
                end
                return nil
            end)
        end
        if cp.on_chart_build then
            pcall(cp.on_chart_build, function()
                local groups = pending_maya_groups
                pending_maya_groups = {}
                if not opt_on(KEYS.extended_arc_rules) then return nil end
                if next(groups) == nil then return nil end
                return { maya_groups = groups }
            end, 10)
        end
    end
end

sync_chart_pipeline_rules()

-- React immediately to user setting changes
if ark.settings and ark.settings.on_change then
    for _, key in pairs(KEYS) do
        pcall(ark.settings.on_change, key, function()
            sync_chart_pipeline_rules()
        end)
    end
end

-- Re-sync rules on key scene transitions (e.g. after GL/sandbox finishes bootstrapping)
if ark.events and ark.events.on then
    pcall(ark.events.on, "scene_enter", function(ev)
        local name = type(ev) == "table" and ev.scene or nil
        if name == "MainMenuScene" or name == "SongSelectScene" or name == "GameLoadingScene" then
            sync_chart_pipeline_rules()
        end
    end)
end

-- Export read-only diagnostics RPC via `ark.dispatch`
if ark.dispatch and ark.dispatch.register then
    local function build_status()
        local cp_status = nil
        local active_rules = nil
        if ark.chart_pipeline then
            if ark.chart_pipeline.status then
                local ok_s, s = pcall(ark.chart_pipeline.status)
                if ok_s then cp_status = s end
            end
            if ark.chart_pipeline.get_extended_chart_rules then
                local ok_r, r = pcall(ark.chart_pipeline.get_extended_chart_rules)
                if ok_r then active_rules = r end
            end
        end
        return {
            mod_id = MOD_ID,
            sandbox_mode = ark.get_sandbox_mode and ark.get_sandbox_mode() or "unknown",
            sfx_hook = (ark.audio and ark.audio.has_sfx_hook and ark.audio.has_sfx_hook()) == true,
            silent_fallback_ready = resolve_silent_wav_host_path() ~= nil,
            chart_pipeline = cp_status,
            active_rules = active_rules,
            stats = stats,
        }
    end
    pcall(ark.dispatch.register, "status", build_status)
end

if ark.log then
    local sfx_hook = (ark.audio and ark.audio.has_sfx_hook and ark.audio.has_sfx_hook()) == true
    ark.log("info", string.format(
        "[UniversalChartFix] Active (sfx_hook=%s, ext_ast=%s, authored_arctap=%s, green=%s, cam=%s, sc=%s, ext_rules=%s)",
        tostring(sfx_hook),
        tostring(stats.extended_ast_active),
        tostring(stats.authored_arctap_active),
        tostring(stats.last_rules.extended_arc_colors == true),
        tostring(stats.last_rules.all_camera == true),
        tostring(stats.last_rules.all_scenecontrol == true),
        tostring(stats.last_rules.extended_arc_rules == true)
    ))
end
