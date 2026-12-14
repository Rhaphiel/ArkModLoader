-- ArkModLoader Embedded Standard Library (`ark_stdlib.parser_kit`)
-- High-level Lua helper over `ark.parser` and `ark.object` for Unified IR construction,
-- declarative extension bundles with automatic rollback/dispose, and parse-to-publish flows.

local M = {
    IR_VERSION = 1,
}

local function shallow_copy_array(src)
    local out = {}
    if type(src) == "table" then
        for i = 1, #src do
            out[i] = src[i]
        end
    end
    return out
end

--- Build a canonical Unified IR table compatible with `ark.parser` and `ark.object`.
function M.make_ir(kind, id, fields, opts)
    if type(kind) ~= "string" or kind == "" then
        return nil, "make_ir requires non-empty kind"
    end
    if type(fields) ~= "table" then
        return nil, "make_ir requires fields table"
    end
    opts = type(opts) == "table" and opts or {}
    local src = type(opts.source) == "table" and opts.source or {}
    local ir = {
        ir_version = M.IR_VERSION,
        kind = kind,
        id = type(id) == "string" and id or (type(fields.id) == "string" and fields.id or ""),
        source = {
            origin = src.origin or opts.origin or "lua_parser_kit",
            format = src.format or opts.format or "custom",
            mode_used = src.mode_used or opts.mode_used or "replace",
        },
        fields = fields,
        children = shallow_copy_array(opts.children),
        refs = shallow_copy_array(opts.refs),
        unknown = shallow_copy_array(opts.unknown),
        diagnostics = shallow_copy_array(opts.diagnostics),
    }
    return ir
end

--- Query honest support status for one of the 7 parser layers on a target.
function M.supports_layer(target, layer_name)
    if not ark or not ark.parser or not ark.parser.describe then
        return "unsupported", "ark.parser unavailable"
    end
    local desc, err = ark.parser.describe(target)
    if not desc then
        return "unsupported", err or "target unavailable"
    end
    if type(desc.layers) == "table" then
        for i = 1, #desc.layers do
            local entry = desc.layers[i]
            if entry.layer == layer_name then
                return entry.status, entry.detail
            end
        end
    end
    return "unsupported", "layer not reported"
end

--- Register a composable extension bundle (fields, types, grammars, decoders, handlers,
--- validators, object_created, field_appliers, error listeners) with a single `dispose()`.
--- Rolls back already-registered handles if any required registration fails.
function M.define_extension(spec)
    if not ark or not ark.parser then
        return nil, "ark.parser unavailable"
    end
    if type(spec) ~= "table" then
        return nil, "define_extension requires a spec table"
    end

    local default_target = spec.target or "*"
    local handles = {}
    local disposed = false

    local function rollback_all()
        for i = #handles, 1, -1 do
            pcall(ark.parser.unregister, handles[i])
        end
        handles = {}
    end

    local function track(h, err, label)
        if not h or h == 0 then
            rollback_all()
            return nil, (label or "registration") .. " failed: " .. tostring(err or "unknown error")
        end
        handles[#handles + 1] = h
        return h
    end

    if type(spec.fields) == "table" then
        for i = 1, #spec.fields do
            local f = spec.fields[i]
            local copy = {}
            for k, v in pairs(f) do copy[k] = v end
            if not copy.target then copy.target = default_target end
            local ok, err = ark.parser.register_field(copy)
            if not ok then
                rollback_all()
                return nil, "register_field failed: " .. tostring(err)
            end
        end
    end

    if type(spec.types) == "table" then
        for i = 1, #spec.types do
            local t = spec.types[i]
            local copy = {}
            for k, v in pairs(t) do copy[k] = v end
            if not copy.target then copy.target = default_target end
            local ok, err = ark.parser.register_type(copy)
            if not ok then
                rollback_all()
                return nil, "register_type failed: " .. tostring(err)
            end
        end
    end

    if type(spec.grammars) == "table" then
        for i = 1, #spec.grammars do
            local g = spec.grammars[i]
            local copy = {}
            for k, v in pairs(g) do copy[k] = v end
            if not copy.target then copy.target = default_target end
            local ok, err = track(ark.parser.register_grammar(copy), nil, "register_grammar")
            if not ok then return nil, err end
        end
    end

    if type(spec.decoders) == "table" then
        for i = 1, #spec.decoders do
            local d = spec.decoders[i]
            local h, err = ark.parser.register_decoder({
                format = d.format,
                target = d.target or default_target,
                priority = d.priority or 0,
                callback = d.callback,
            })
            local ok, terr = track(h, err, "register_decoder")
            if not ok then return nil, terr end
        end
    end

    if type(spec.handlers) == "table" then
        for i = 1, #spec.handlers do
            local hd = spec.handlers[i]
            local h, err = ark.parser.register({
                target = hd.target or default_target,
                mode = hd.mode or "observe",
                name = hd.name,
                priority = hd.priority or 0,
                formats = hd.formats,
                callback = hd.callback,
            })
            local ok, terr = track(h, err, "register")
            if not ok then return nil, terr end
        end
    end

    if type(spec.before_parse) == "table" then
        for i = 1, #spec.before_parse do
            local b = spec.before_parse[i]
            local h = ark.parser.on_before_parse(b.target or default_target, b.callback, b.priority or 0)
            local ok, terr = track(h, "invalid before_parse", "on_before_parse")
            if not ok then return nil, terr end
        end
    end

    if type(spec.after_parse) == "table" then
        for i = 1, #spec.after_parse do
            local a = spec.after_parse[i]
            local h = ark.parser.on_after_parse(a.target or default_target, a.callback, a.priority or 0)
            local ok, terr = track(h, "invalid after_parse", "on_after_parse")
            if not ok then return nil, terr end
        end
    end

    if type(spec.validators) == "table" then
        for i = 1, #spec.validators do
            local v = spec.validators[i]
            local h = ark.parser.register_validator(v.target or default_target, v.callback, v.priority or 0)
            local ok, terr = track(h, "invalid validator", "register_validator")
            if not ok then return nil, terr end
        end
    end

    if type(spec.on_object_created) == "table" then
        for i = 1, #spec.on_object_created do
            local oc = spec.on_object_created[i]
            local h = ark.parser.on_object_created(oc.target or default_target, oc.callback, oc.priority or 0)
            local ok, terr = track(h, "invalid on_object_created", "on_object_created")
            if not ok then return nil, terr end
        end
    end

    if type(spec.field_appliers) == "table" then
        for i = 1, #spec.field_appliers do
            local fa = spec.field_appliers[i]
            local h = ark.parser.on_field_apply(
                fa.target or default_target, fa.key, fa.stage, fa.callback, fa.priority or 0
            )
            local ok, terr = track(h, "invalid on_field_apply", "on_field_apply")
            if not ok then return nil, terr end
        end
    end

    if type(spec.on_error) == "table" then
        for i = 1, #spec.on_error do
            local er = spec.on_error[i]
            local h = ark.parser.on_error(er.target or default_target, er.callback, er.priority or 0)
            local ok, terr = track(h, "invalid on_error", "on_error")
            if not ok then return nil, terr end
        end
    end

    return {
        handles = shallow_copy_array(handles),
        is_disposed = function() return disposed end,
        dispose = function()
            if disposed then return 0 end
            disposed = true
            local n = #handles
            rollback_all()
            return n
        end,
    }
end

--- End-to-end helper: parse source -> create managed object -> construct -> validate -> publish.
--- Releases the draft handle automatically on any failure so no stale drafts leak.
function M.parse_and_publish(target, raw_input, opts)
    if not ark or not ark.parser or not ark.object then
        return { ok = false, error = "ark.parser / ark.object unavailable" }
    end
    opts = type(opts) == "table" and opts or {}
    local parsed = ark.parser.parse(target, raw_input, {
        format = opts.format,
        origin = opts.origin or "parser_kit",
        record_id = opts.record_id,
    })
    if not parsed or not parsed.ok or type(parsed.ir) ~= "table" then
        return {
            ok = false,
            stage = "parse",
            error = (parsed and parsed.error) or "Parse failed",
            diagnostics = parsed and parsed.diagnostics or {},
        }
    end

    local obj_kind = (target == "unlocks") and "unlock_rule" or target
    local handle, cerr = ark.object.create(obj_kind, {
        id = opts.record_id or parsed.ir.id,
        ir = parsed.ir,
        assets = opts.assets,
    })
    if not handle then
        return { ok = false, stage = "create", error = cerr or "Object create failed" }
    end

    local ok_c, c_err = ark.object.construct(handle)
    if not ok_c then
        ark.object.release(handle)
        return { ok = false, stage = "construct", error = c_err or "Object construct failed" }
    end

    local val = ark.object.validate(handle)
    if not val or not val.ok then
        ark.object.release(handle)
        return {
            ok = false,
            stage = "validate",
            error = "Object validation failed",
            issues = val and val.issues or {},
        }
    end

    local pub = ark.object.publish(handle, {
        strict_refs = opts.strict_refs,
        verify_media = opts.verify_media,
    })
    if not pub or not pub.ok then
        ark.object.release(handle)
    end
    return pub
end

return M
