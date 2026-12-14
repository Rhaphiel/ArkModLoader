-- High-level transactional data access, schema inspection, query, nested patch,
-- validation, rollback/undo, and journal recovery over low-level ark.catalog APIs.
local M = {}

local DELETE = { __ark_data_op = "delete" }
local NULL_TAG = { __ark_data_op = "null" }

M.DELETE = DELETE
M.NULL = (ark and ark.json and ark.json.null) or NULL_TAG

local function null_sentinel()
    return (ark and ark.json and ark.json.null) or NULL_TAG
end

local function is_delete_sentinel(v)
    return v == DELETE or (type(v) == "table" and v.__ark_data_op == "delete")
end

local function is_null_sentinel(v, null_val)
    if v == nil then return false end
    if null_val ~= nil and v == null_val then return true end
    if ark and ark.json and ark.json.null ~= nil and v == ark.json.null then return true end
    return type(v) == "table" and v.__ark_data_op == "null"
end

local function is_array_table(t)
    if type(t) ~= "table" then return false end
    local count = 0
    for k in pairs(t) do
        if math.type(k) ~= "integer" or k < 1 then return false end
        count = count + 1
    end
    return count > 0 and count == #t
end

local function copy_path(path, extra)
    local out = {}
    for i = 1, #path do out[i] = path[i] end
    if extra ~= nil then out[#out + 1] = tostring(extra) end
    return out
end

--- Compile a declarative nested patch table into explicit json_ops.
--- Omitted keys are untouched, data.DELETE deletes keys, data.NULL (ark.json.null) writes JSON null.
function M.compile_patch(patch, base_path)
    if type(patch) ~= "table" then
        return nil, "expected patch table"
    end
    -- Already an explicit json_ops list?
    if is_array_table(patch) and type(patch[1]) == "table" and type(patch[1].op) == "string" then
        return patch
    end
    local ops = {}
    local null_val = null_sentinel()
    local function walk(node, path)
        local keys = {}
        for k in pairs(node) do keys[#keys + 1] = k end
        table.sort(keys, function(a, b) return tostring(a) < tostring(b) end)
        for _, k in ipairs(keys) do
            local v = node[k]
            local next_path = copy_path(path, k)
            if is_delete_sentinel(v) then
                ops[#ops + 1] = { op = "delete", path = next_path }
            elseif is_null_sentinel(v, null_val) then
                ops[#ops + 1] = { op = "set", path = next_path, value = null_val }
            elseif type(v) == "table" and v.__replace == true then
                ops[#ops + 1] = { op = "set", path = next_path, value = v.value }
            elseif type(v) == "table" and not is_array_table(v) and next(v) ~= nil then
                walk(v, next_path)
            else
                ops[#ops + 1] = { op = "set", path = next_path, value = v }
            end
        end
    end
    walk(patch, base_path or {})
    return ops
end

local BASE_SCHEMAS = {
    song = {
        kind = "song",
        version = 1,
        writable_scopes = { "custom" },
        readonly_scopes = { "official" },
        fields = {
            id = { type = "string", required = true, writable = false, constraints = { pattern = "^[A-Za-z0-9_-]{1,96}$" } },
            set = { type = "string", required = true, writable = true, ref = "pack" },
            title_localized = { type = "table", required = true, writable = true, default = { en = "" } },
            artist = { type = "string", required = false, writable = true, default = "" },
            bpm = { type = "string", required = false, writable = true, default = "120" },
            bpm_base = { type = "number", required = false, writable = true, default = 120, min = 0.0001 },
            side = { type = "integer", required = false, writable = true, default = 0, min = 0, max = 3 },
            bg = { type = "string", required = false, writable = true, default = "" },
            audioPreview = { type = "integer", required = false, writable = true, default = 0, min = 0 },
            audioPreviewEnd = { type = "integer", required = false, writable = true, default = 0, min = 0 },
            date = { type = "integer", required = false, writable = true, default = 0, min = 0 },
            version = { type = "string", required = false, writable = true, default = "" },
            difficulties = { type = "array", required = true, writable = true, min_items = 1, max_items = 5 },
        },
    },
    pack = {
        kind = "pack",
        version = 1,
        writable_scopes = { "custom" },
        readonly_scopes = { "official" },
        fields = {
            id = { type = "string", required = true, writable = false, constraints = { pattern = "^[A-Za-z0-9_-]{1,96}$" } },
            section = { type = "string", required = false, writable = true, default = "arcaea" },
            name_localized = { type = "table", required = true, writable = true, default = { en = "" } },
            description_localized = { type = "table", required = false, writable = true, default = { en = "" } },
            pack_parent = { type = "string", required = false, writable = true, ref = "pack", acyclic = true },
            plus_character = { type = "integer", required = false, writable = true, default = -1 },
            custom_banner = { type = "boolean", required = false, writable = true, default = true },
            is_extend_pack = { type = "boolean", required = false, writable = true, default = false },
            custom_category = { type = "string", required = false, writable = true, default = "" },
        },
    },
}

local function deep_copy(v)
    if type(v) ~= "table" then return v end
    local out = {}
    for k, val in pairs(v) do out[k] = deep_copy(val) end
    return out
end

--- Inspect schema metadata for song/pack records, including dynamically registered parser extension fields.
function M.schema(kind)
    local function build_one(k)
        local base = BASE_SCHEMAS[k]
        if not base then return nil, "unknown schema kind: " .. tostring(k) end
        local copy = deep_copy(base)
        if ark and ark.parser and type(ark.parser.list) == "function" then
            local info = ark.parser.list()
            if type(info) == "table" and type(info.fields) == "table" then
                for _, f in ipairs(info.fields) do
                    if f.target == k and type(f.key) == "string" and copy.fields[f.key] == nil then
                        copy.fields[f.key] = {
                            type = f.type or "any",
                            default = f.default,
                            required = f.required == true,
                            writable = f.writable ~= false,
                            version = f.version or 1,
                            scope = f.scope or "custom_only",
                            owner_mod_id = f.owner_mod_id,
                            extension = true,
                        }
                    end
                end
            end
        end
        return copy
    end
    if kind ~= nil then
        return build_one(kind)
    end
    return { song = build_one("song"), pack = build_one("pack") }
end

local function make_set(list)
    local s = {}
    if type(list) == "table" then
        for _, v in ipairs(list) do s[v] = true end
    end
    return s
end

local function write_journal(key, payload)
    if not key or not ark or not ark.storage or not ark.json then return false end
    if payload == nil then
        if type(ark.storage.remove) == "function" then ark.storage.remove(key) end
        if type(ark.storage.save) == "function" then ark.storage.save() end
        return true
    end
    local encoded = ark.json.encode(payload)
    if not encoded then return false end
    if type(ark.storage.set) == "function" then
        ark.storage.set(key, encoded)
        if type(ark.storage.save) == "function" then ark.storage.save() end
        return true
    end
    return false
end

local function read_journal(key)
    if not key or not ark or not ark.storage or not ark.json then return nil end
    if type(ark.storage.get) ~= "function" then return nil end
    local raw = ark.storage.get(key, "")
    if type(raw) ~= "string" or raw == "" then return nil end
    local decoded = ark.json.decode(raw)
    return type(decoded) == "table" and decoded or nil
end

--- Open a scoped data source with explicit source, owner, read/write mode, and lifecycle.
function M.open(opts)
    opts = opts or {}
    if type(opts) ~= "table" then
        return nil, "expected options table"
    end
    local source_name = opts.source or "catalog"
    if source_name ~= "catalog" then
        return nil, "unsupported data source: " .. tostring(source_name)
    end
    local mode = opts.mode or "rw"
    if mode ~= "ro" and mode ~= "rw" then
        return nil, "mode must be 'ro' or 'rw'"
    end
    if not ark or not ark.catalog then
        return nil, "ark.catalog unavailable"
    end

    local closed = false
    local owner = opts.owner or ""
    local journal_key = opts.journal_key

    local ds = {}

    local function ensure_open()
        if closed then return nil, "data source is closed" end
        return true
    end

    local function ensure_writable()
        local ok, err = ensure_open()
        if not ok then return nil, err end
        if mode ~= "rw" then return nil, "data source is read-only" end
        return true
    end

    function ds:is_open()
        return not closed
    end

    function ds:close()
        closed = true
        return true
    end

    function ds:status()
        local live = ark.catalog.live_status and ark.catalog.live_status() or {}
        return {
            open = not closed,
            source = source_name,
            owner = owner,
            mode = mode,
            revision = ark.catalog.get_revision and ark.catalog.get_revision() or (live.revision or 0),
            pending_recovery = self:has_pending_recovery(),
            live = live,
        }
    end

    function ds:revision()
        local ok, err = ensure_open()
        if not ok then return nil, err end
        return ark.catalog.get_revision and ark.catalog.get_revision() or 0
    end

    function ds:schema(kind)
        local ok, err = ensure_open()
        if not ok then return nil, err end
        return M.schema(kind)
    end

    function ds:query(q)
        local ok, err = ensure_open()
        if not ok then return nil, err end
        q = q or {}
        local kind = q.kind or "song"
        if kind ~= "song" and kind ~= "pack" then
            return nil, "query kind must be 'song' or 'pack'"
        end
        local live = ark.catalog.live_status and ark.catalog.live_status() or {}
        local live_ids = make_set(kind == "song" and live.custom_songs or live.custom_packs)
        local want_source = q.source or "all"
        local want_ids = q.ids and make_set(q.ids) or nil
        local results = {}

        local items
        if q.id ~= nil then
            local one = kind == "song" and ark.catalog.get_song(q.id) or ark.catalog.get_pack(q.id)
            items = one and { one } or {}
        elseif kind == "song" then
            items = ark.catalog.list_songs({
                pack_id = q.pack_id,
                side = q.side,
                min_rating = q.min_rating,
                max_rating = q.max_rating,
                query = q.query,
                custom_only = (want_source == "custom" or want_source == "live"),
            }) or {}
        else
            items = ark.catalog.list_packs() or {}
        end

        for _, item in ipairs(items) do
            local is_live = live_ids[item.id] == true
            local item_source = is_live and "live" or (item.is_custom and "custom" or "base")
            local keep = true
            if want_ids and not want_ids[item.id] then keep = false end
            if keep and want_source ~= "all" then
                if want_source == "live" and not is_live then keep = false
                elseif want_source == "custom" and not item.is_custom then keep = false
                elseif want_source == "base" and item.is_custom then keep = false end
            end
            if keep and kind == "song" and q.difficulty ~= nil then
                local found_diff = false
                for _, d in ipairs(item.difficulties or {}) do
                    if d.rating_class == q.difficulty then
                        local ge = (q.min_rating == nil or d.rating >= q.min_rating)
                        local le = (q.max_rating == nil or d.rating <= q.max_rating)
                        if ge and le then found_diff = true; break end
                    end
                end
                if not found_diff then keep = false end
            end
            if keep then
                local raw_obj = nil
                if q.include_json and ark.catalog.read_record_json and ark.json then
                    local raw_str = ark.catalog.read_record_json(kind, item.id)
                    if raw_str then raw_obj = ark.json.decode(raw_str) end
                end
                if type(q.where) == "function" and not q.where(item, raw_obj) then
                    keep = false
                else
                    item.source = item_source
                    if raw_obj ~= nil then item.raw = raw_obj end
                    results[#results + 1] = item
                end
            end
        end
        return results
    end

    function ds:begin_transaction(tx_opts)
        local ok, err = ensure_writable()
        if not ok then return nil, err end
        tx_opts = tx_opts or {}
        local base_rev = self:revision()
        local staged = {}
        local active = true

        local tx = {
            base_revision = base_rev,
        }

        local function ensure_tx()
            if closed then return nil, "data source is closed" end
            if not active then return nil, "transaction already finalized" end
            return true
        end

        function tx:insert(kind, spec)
            local tok, terr = ensure_tx()
            if not tok then return nil, terr end
            if type(spec) ~= "table" then return nil, "expected spec table" end
            local id = spec.id or spec.song_id or spec.pack_id
            staged[#staged + 1] = { kind = kind, op = "insert", id = id, spec = spec }
            return true
        end

        function tx:update(kind, id, spec)
            local tok, terr = ensure_tx()
            if not tok then return nil, terr end
            if type(id) ~= "string" or id == "" then return nil, "expected record id" end
            if type(spec) ~= "table" then return nil, "expected spec table" end
            staged[#staged + 1] = { kind = kind, op = "update", id = id, spec = spec }
            return true
        end

        function tx:patch(kind, id, patch_or_ops, asset_opts)
            local tok, terr = ensure_tx()
            if not tok then return nil, terr end
            if type(id) ~= "string" or id == "" then return nil, "expected record id" end
            local ops, perr = M.compile_patch(patch_or_ops)
            if not ops then return nil, perr end
            local entry = { kind = kind, op = "patch", id = id, json_ops = ops }
            if type(asset_opts) == "table" then entry.patch = asset_opts end
            staged[#staged + 1] = entry
            return true
        end

        function tx:remove(kind, id, rem_opts)
            local tok, terr = ensure_tx()
            if not tok then return nil, terr end
            if type(id) ~= "string" or id == "" then return nil, "expected record id" end
            rem_opts = rem_opts or {}
            staged[#staged + 1] = {
                kind = kind,
                op = "remove",
                id = id,
                policy = rem_opts.policy or (rem_opts.cascade_songs and "cascade" or "reject"),
                reassign_pack_id = rem_opts.reassign_pack_id,
                retain_assets = rem_opts.retain_assets ~= false,
            }
            return true
        end

        function tx:pending_count()
            return #staged
        end

        local function build_req(call_opts)
            call_opts = call_opts or {}
            local check_conflict = call_opts.check_conflict
            if check_conflict == nil then check_conflict = (tx_opts.check_conflict ~= false) end
            return {
                expected_revision = check_conflict and base_rev or nil,
                verify_media = call_opts.verify_media or tx_opts.verify_media or false,
                strict_refs = (call_opts.strict_refs ~= nil) and call_opts.strict_refs or (tx_opts.strict_refs ~= false),
                ops = staged,
            }
        end

        function tx:validate(call_opts)
            local tok, terr = ensure_tx()
            if not tok then return { ok = false, error = terr, issues = {} } end
            return ark.catalog.validate_changes(build_req(call_opts))
        end

        function tx:commit(call_opts)
            local tok, terr = ensure_tx()
            if not tok then return { ok = false, error = terr, issues = {} } end
            local req = build_req(call_opts)
            if journal_key then
                write_journal(journal_key, {
                    status = "pending",
                    base_revision = base_rev,
                    op_count = #staged,
                })
            end
            local res = ark.catalog.apply_changes(req)
            if journal_key then
                write_journal(journal_key, nil)
            end
            if res.ok then
                active = false
                staged = {}
            end
            return res
        end

        function tx:rollback()
            local tok, terr = ensure_tx()
            if not tok then return { ok = false, error = terr } end
            staged = {}
            active = false
            return { ok = true, rolled_back = true, revision = ds:revision() }
        end

        return tx
    end

    function ds:undo(revision)
        local ok, err = ensure_writable()
        if not ok then return { ok = false, error = err } end
        return ark.catalog.undo_changes(revision)
    end

    function ds:has_pending_recovery()
        local j = read_journal(journal_key)
        return j ~= nil and j.status == "pending"
    end

    function ds:recover(opts)
        local ok, err = ensure_writable()
        if not ok then return { ok = false, error = err } end
        opts = opts or {}
        local j = read_journal(journal_key)
        if not j or j.status ~= "pending" then
            return { ok = true, recovered = false, revision = self:revision() }
        end
        local cur_rev = self:revision()
        local undone = false
        if opts.undo ~= false and type(j.base_revision) == "number" and cur_rev > j.base_revision then
            local ures = ark.catalog.undo_changes(cur_rev)
            undone = ures and ures.ok == true
        end
        write_journal(journal_key, nil)
        return {
            ok = true,
            recovered = true,
            undone = undone,
            previous_base_revision = j.base_revision,
            revision = self:revision(),
        }
    end

    function ds:reload()
        local ok, err = ensure_open()
        if not ok then return { ok = false, error = err } end
        local reloaded = ark.catalog.reload()
        local inv = ark.catalog.invalidate({ metadata = false, song_select = true })
        return {
            ok = reloaded == true,
            revision = inv and inv.revision or self:revision(),
            refreshed_list = inv and inv.refreshed_list == true,
        }
    end

    function ds:invalidate(inv_opts)
        local ok, err = ensure_open()
        if not ok then return { ok = false, error = err } end
        return ark.catalog.invalidate(inv_opts)
    end

    return ds
end

return M
