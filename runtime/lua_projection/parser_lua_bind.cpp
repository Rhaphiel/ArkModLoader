#include "lua_projection/parser_lua_helpers.hpp"
#include "script_host/bindings/lua_bindings.hpp"

#include <algorithm>
#include <string>
#include <string_view>
#include <vector>

namespace ark::runtime {

using namespace parser_lua_detail;

namespace {

ParserExtensionService* get_parser_service(lua_State* L) {
    auto* host = get_host(L);
    return host ? host->service<ParserExtensionService>() : nullptr;
}

std::string effective_owner(lua_State* L) {
    const auto& id = caller_mod_id(L);
    return id.empty() ? std::string("unknown") : id;
}

uint64_t read_pass_id_arg(lua_State* L, int idx) {
    if (lua_isinteger(L, idx)) return static_cast<uint64_t>(std::max<lua_Integer>(0, lua_tointeger(L, idx)));
    if (lua_istable(L, idx)) {
        return static_cast<uint64_t>(std::max<int32_t>(0, lua_bind::int_field(L, idx, "pass_id", 0)));
    }
    return 0;
}

ParserSourceContext read_source_context_opt(lua_State* L, int idx, std::string_view target, const std::string& owner) {
    ParserSourceContext ctx;
    ctx.target = std::string(target);
    ctx.origin = "direct_parse";
    ctx.owner_mod_id = owner;
    if (lua_istable(L, idx)) {
        if (auto v = lua_bind::string_field(L, idx, "origin"); !v.empty()) ctx.origin = std::move(v);
        if (auto v = lua_bind::string_field(L, idx, "format"); !v.empty()) ctx.format = std::move(v);
        if (auto v = lua_bind::string_field(L, idx, "record_id"); !v.empty()) ctx.record_id = std::move(v);
        ctx.difficulty = lua_bind::int_field(L, idx, "difficulty", -1);
        ctx.scene_generation = static_cast<uint64_t>(std::max<int32_t>(0, lua_bind::int_field(L, idx, "scene_generation", 0)));
        ctx.revision = static_cast<uint64_t>(std::max<int32_t>(0, lua_bind::int_field(L, idx, "revision", 0)));
    }
    return ctx;
}

ParserExtensionService::ParserHandlerFn wrap_handler_cb(LuaScriptHost* host,
                                                        std::shared_ptr<lua_bind::LuaRefGuard> fn_ref,
                                                        std::string owner,
                                                        ParserMode mode) {
    return [host, fn_ref = std::move(fn_ref), owner = std::move(owner), mode](
               std::string_view input, const ParserSourceContext& ctx) -> ParserExtensionService::HandlerCallbackResult {
        ParserExtensionService::HandlerCallbackResult out;
        std::string err;
        const bool ok = invoke_parser_lua_cb(
            host, fn_ref, owner, "ark.parser.handler", 2, 2,
            [&](lua_State* vm) {
                if (mode == ParserMode::Observe) {
                    push_json_string(vm, input, false);
                } else {
                    lua_pushlstring(vm, input.data(), input.size());
                }
                push_parser_context(vm, ctx);
            },
            [&](lua_State* vm) {
                const int top = lua_gettop(vm);
                const int r1 = top - 1;
                const int r2 = top;
                if (mode == ParserMode::Observe) {
                    out.ok = true;
                    out.handled = false;
                    return;
                }
                if (lua_isnil(vm, r1) || (lua_isboolean(vm, r1) && !lua_toboolean(vm, r1))) {
                    if (lua_type(vm, r2) == LUA_TSTRING) {
                        size_t elen = 0;
                        const char* es = lua_tolstring(vm, r2, &elen);
                        out.ok = false;
                        out.error.assign(es ? es : "", elen);
                    } else {
                        out.ok = true;
                        out.handled = false;
                    }
                    return;
                }
                if (lua_type(vm, r1) == LUA_TSTRING) {
                    size_t slen = 0;
                    const char* s = lua_tolstring(vm, r1, &slen);
                    out.ok = true;
                    out.handled = true;
                    out.is_ir = false;
                    out.output.assign(s ? s : "", slen);
                    return;
                }
                if (lua_istable(vm, r1)) {
                    std::string enc;
                    if (!lua_bind::encode_json(vm, r1, enc)) {
                        out.ok = false;
                        out.error = "Parser callback returned non-JSON-encodable table";
                        return;
                    }
                    out.ok = true;
                    out.handled = true;
                    out.is_ir = true;
                    out.output = std::move(enc);
                }
            },
            &err);
        if (!ok) {
            out.ok = false;
            out.error = err;
        }
        return out;
    };
}

} // namespace

int lua_parser_list(lua_State* L) {
    auto* svc = get_parser_service(L);
    const char* target_filter = luaL_optstring(L, 1, "");
    const std::string_view tf = target_filter ? target_filter : "";

    lua_createtable(L, 0, 6);
    if (!svc) return 1;

    const auto caps = collect_runtime_capabilities(get_host(L));
    lua_createtable(L, 4, 0);
    int tidx = 1;
    for (const char* t : {"song", "pack", "aff", "unlocks"}) {
        if (!tf.empty() && tf != t) continue;
        push_target_description(L, svc->describe_target(t, caps));
        lua_rawseti(L, -2, tidx++);
    }
    lua_setfield(L, -2, "targets");

    const auto handlers = svc->list_handlers(tf);
    lua_createtable(L, static_cast<int>(handlers.size()), 0);
    for (size_t i = 0; i < handlers.size(); ++i) {
        lua_createtable(L, 0, 7);
        lua_pushinteger(L, static_cast<lua_Integer>(handlers[i].handle)); lua_setfield(L, -2, "handle");
        set_string_field(L, "owner_mod_id", handlers[i].owner_mod_id);
        set_string_field(L, "name", handlers[i].name);
        set_string_field(L, "target", handlers[i].target);
        set_string_field(L, "mode", parser_mode_name(handlers[i].mode));
        lua_pushinteger(L, handlers[i].priority); lua_setfield(L, -2, "priority");
        push_string_array(L, handlers[i].formats); lua_setfield(L, -2, "formats");
        lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
    }
    lua_setfield(L, -2, "handlers");

    const auto decoders = svc->list_decoders(tf);
    lua_createtable(L, static_cast<int>(decoders.size()), 0);
    for (size_t i = 0; i < decoders.size(); ++i) {
        lua_createtable(L, 0, 5);
        lua_pushinteger(L, static_cast<lua_Integer>(decoders[i].handle)); lua_setfield(L, -2, "handle");
        set_string_field(L, "owner_mod_id", decoders[i].owner_mod_id);
        set_string_field(L, "target", decoders[i].target);
        set_string_field(L, "format", decoders[i].format);
        lua_pushinteger(L, decoders[i].priority); lua_setfield(L, -2, "priority");
        lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
    }
    lua_setfield(L, -2, "decoders");

    const auto grammars = svc->list_grammars(tf);
    lua_createtable(L, static_cast<int>(grammars.size()), 0);
    for (size_t i = 0; i < grammars.size(); ++i) {
        lua_createtable(L, 0, 7);
        lua_pushinteger(L, static_cast<lua_Integer>(grammars[i].handle)); lua_setfield(L, -2, "handle");
        set_string_field(L, "owner_mod_id", grammars[i].owner_mod_id);
        set_string_field(L, "target", grammars[i].target);
        set_string_field(L, "name", grammars[i].name);
        push_string_array(L, grammars[i].keywords); lua_setfield(L, -2, "keywords");
        set_string_field(L, "conflict_policy", grammars[i].conflict_policy);
        lua_pushinteger(L, grammars[i].priority); lua_setfield(L, -2, "priority");
        lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
    }
    lua_setfield(L, -2, "grammars");

    const auto fields = svc->list_fields(tf);
    lua_createtable(L, static_cast<int>(fields.size()), 0);
    for (size_t i = 0; i < fields.size(); ++i) {
        lua_createtable(L, 0, 10);
        set_string_field(L, "owner_mod_id", fields[i].owner_mod_id);
        set_string_field(L, "target", fields[i].target);
        set_string_field(L, "key", fields[i].key);
        set_string_field(L, "type", fields[i].type);
        if (!fields[i].default_json.empty()) {
            push_json_string(L, fields[i].default_json, false);
            lua_setfield(L, -2, "default");
        }
        lua_pushinteger(L, fields[i].version); lua_setfield(L, -2, "version");
        set_string_field(L, "scope", fields[i].scope);
        lua_pushboolean(L, fields[i].writable ? 1 : 0); lua_setfield(L, -2, "writable");
        lua_pushboolean(L, fields[i].required ? 1 : 0); lua_setfield(L, -2, "required");
        if (!fields[i].rename_from.empty()) set_string_field(L, "rename_from", fields[i].rename_from);
        lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
    }
    lua_setfield(L, -2, "fields");

    const auto types = svc->list_types(tf);
    lua_createtable(L, static_cast<int>(types.size()), 0);
    for (size_t i = 0; i < types.size(); ++i) {
        lua_createtable(L, 0, 6);
        set_string_field(L, "owner_mod_id", types[i].owner_mod_id);
        set_string_field(L, "target", types[i].target);
        set_string_field(L, "name", types[i].name);
        push_string_array(L, types[i].required_capabilities); lua_setfield(L, -2, "required_capabilities");
        set_string_field(L, "consumer_stage", types[i].consumer_stage);
        set_string_field(L, "doc", types[i].doc);
        lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
    }
    lua_setfield(L, -2, "types");
    return 1;
}

int lua_parser_describe(lua_State* L) {
    auto* svc = get_parser_service(L);
    const char* target = luaL_checkstring(L, 1);
    if (!svc) {
        lua_pushnil(L);
        lua_pushliteral(L, "ParserExtensionService unavailable");
        return 2;
    }
    push_target_description(L, svc->describe_target(target, collect_runtime_capabilities(get_host(L))));
    return 1;
}

int lua_parser_register(lua_State* L) {
    auto* host = get_host(L);
    auto* svc = get_parser_service(L);
    if (!host || !svc) {
        lua_pushnil(L);
        lua_pushliteral(L, "ParserExtensionService unavailable");
        return 2;
    }

    ParserHandlerSpec spec;
    spec.owner_mod_id = effective_owner(L);
    std::string mode_str;
    int fn_idx = 0;

    if (lua_istable(L, 1)) {
        spec.target = lua_bind::string_field(L, 1, "target");
        mode_str = lua_bind::string_field(L, 1, "mode");
        spec.name = lua_bind::string_field(L, 1, "name");
        spec.priority = lua_bind::int_field(L, 1, "priority", 0);
        spec.formats = read_string_array_field(L, 1, "formats");
        if (lua_isfunction(L, 2)) {
            fn_idx = 2;
        } else {
            lua_getfield(L, 1, "callback");
            if (lua_isfunction(L, -1)) fn_idx = lua_gettop(L);
            else lua_pop(L, 1);
        }
    } else {
        spec.target = luaL_checkstring(L, 1);
        mode_str = luaL_checkstring(L, 2);
        luaL_checktype(L, 3, LUA_TFUNCTION);
        fn_idx = 3;
        if (lua_istable(L, 4)) {
            spec.name = lua_bind::string_field(L, 4, "name");
            spec.priority = lua_bind::int_field(L, 4, "priority", 0);
            spec.formats = read_string_array_field(L, 4, "formats");
        } else if (lua_isinteger(L, 4)) {
            spec.priority = static_cast<int32_t>(lua_tointeger(L, 4));
        }
    }

    if (fn_idx == 0) {
        lua_pushnil(L);
        lua_pushliteral(L, "ark.parser.register requires a callback function");
        return 2;
    }
    const auto parsed_mode = parse_parser_mode(mode_str.empty() ? "observe" : mode_str);
    if (!parsed_mode) {
        lua_pushnil(L);
        lua_pushliteral(L, "Invalid parser mode (expected observe, transform, extend, or replace)");
        return 2;
    }
    spec.mode = *parsed_mode;
    auto fn_ref = retain_lua_ref(L, host, fn_idx);
    std::string err;
    const uint64_t h = svc->register_handler(
        spec, wrap_handler_cb(host, std::move(fn_ref), spec.owner_mod_id, spec.mode), &err);
    if (h == 0) {
        lua_pushnil(L);
        lua_pushlstring(L, err.data(), err.size());
        return 2;
    }
    lua_pushinteger(L, static_cast<lua_Integer>(h));
    return 1;
}

int lua_parser_replace(lua_State* L) {
    auto* host = get_host(L);
    auto* svc = get_parser_service(L);
    if (!host || !svc) {
        lua_pushnil(L);
        lua_pushliteral(L, "ParserExtensionService unavailable");
        return 2;
    }

    std::string target;
    int32_t priority = 0;
    std::vector<std::string> formats;
    int fn_idx = 0;
    if (lua_istable(L, 1)) {
        target = lua_bind::string_field(L, 1, "target");
        priority = lua_bind::int_field(L, 1, "priority", 0);
        formats = read_string_array_field(L, 1, "formats");
        if (lua_isfunction(L, 2)) fn_idx = 2;
        else {
            lua_getfield(L, 1, "callback");
            if (lua_isfunction(L, -1)) fn_idx = lua_gettop(L);
            else lua_pop(L, 1);
        }
    } else {
        target = luaL_checkstring(L, 1);
        luaL_checktype(L, 2, LUA_TFUNCTION);
        fn_idx = 2;
        if (lua_istable(L, 3)) {
            priority = lua_bind::int_field(L, 3, "priority", 0);
            formats = read_string_array_field(L, 3, "formats");
        } else if (lua_isinteger(L, 3)) {
            priority = static_cast<int32_t>(lua_tointeger(L, 3));
        }
    }
    if (fn_idx == 0) {
        lua_pushnil(L);
        lua_pushliteral(L, "ark.parser.replace requires a callback function");
        return 2;
    }

    const std::string owner = effective_owner(L);
    auto fn_ref = retain_lua_ref(L, host, fn_idx);
    std::string err;
    const uint64_t h = svc->replace_parser(
        owner, target, priority, std::move(formats),
        wrap_handler_cb(host, std::move(fn_ref), owner, ParserMode::Replace), &err);
    if (h == 0) {
        lua_pushnil(L);
        lua_pushlstring(L, err.data(), err.size());
        return 2;
    }
    lua_pushinteger(L, static_cast<lua_Integer>(h));
    return 1;
}

int lua_parser_call_original(lua_State* L) {
    auto* svc = get_parser_service(L);
    if (!svc) {
        ParserRecordProcessResult res;
        res.ok = false;
        res.error = "ParserExtensionService unavailable";
        push_process_result(L, res);
        return 1;
    }
    const uint64_t pass_id = read_pass_id_arg(L, 1);
    std::optional<std::string_view> override_in;
    if (lua_type(L, 2) == LUA_TSTRING) {
        size_t len = 0;
        const char* s = lua_tolstring(L, 2, &len);
        override_in = std::string_view(s ? s : "", len);
    }
    push_process_result(L, svc->call_original(pass_id, override_in));
    return 1;
}

int lua_parser_call_next(lua_State* L) {
    auto* svc = get_parser_service(L);
    if (!svc) {
        ParserRecordProcessResult res;
        res.ok = false;
        res.error = "ParserExtensionService unavailable";
        push_process_result(L, res);
        return 1;
    }
    const uint64_t pass_id = read_pass_id_arg(L, 1);
    std::optional<std::string_view> override_in;
    if (lua_type(L, 2) == LUA_TSTRING) {
        size_t len = 0;
        const char* s = lua_tolstring(L, 2, &len);
        override_in = std::string_view(s ? s : "", len);
    }
    push_process_result(L, svc->call_next(pass_id, override_in));
    return 1;
}

int lua_parser_restore(lua_State* L) {
    auto* svc = get_parser_service(L);
    if (!svc) { lua_pushboolean(L, 0); return 1; }
    const std::string owner = effective_owner(L);
    if (lua_isinteger(L, 1)) {
        const uint64_t h = static_cast<uint64_t>(std::max<lua_Integer>(0, lua_tointeger(L, 1)));
        lua_pushboolean(L, svc->restore_handler(owner, h) ? 1 : 0);
        return 1;
    }
    const char* target = luaL_optstring(L, 1, "");
    const size_t n = svc->restore_target(owner, target ? target : "");
    lua_pushboolean(L, n > 0 ? 1 : 0);
    lua_pushinteger(L, static_cast<lua_Integer>(n));
    return 2;
}

int lua_parser_unregister(lua_State* L) {
    auto* svc = get_parser_service(L);
    const uint64_t h = static_cast<uint64_t>(std::max<lua_Integer>(0, luaL_checkinteger(L, 1)));
    lua_pushboolean(L, (svc && svc->unregister(effective_owner(L), h)) ? 1 : 0);
    return 1;
}

int lua_parser_parse(lua_State* L) {
    auto* svc = get_parser_service(L);
    const char* target = luaL_checkstring(L, 1);
    size_t in_len = 0;
    const char* in_str = luaL_checklstring(L, 2, &in_len);
    if (!svc) {
        ParserRecordProcessResult res;
        res.ok = false;
        res.error = "ParserExtensionService unavailable";
        push_process_result(L, res);
        return 1;
    }
    const auto ctx = read_source_context_opt(L, 3, target, effective_owner(L));
    push_process_result(L, svc->process_source(target, std::string_view(in_str ? in_str : "", in_len), ctx));
    return 1;
}

int lua_parser_validate(lua_State* L) {
    auto* svc = get_parser_service(L);
    const char* target = luaL_checkstring(L, 1);
    std::string ir_json;
    if (lua_type(L, 2) == LUA_TSTRING) {
        size_t len = 0;
        const char* s = lua_tolstring(L, 2, &len);
        ir_json.assign(s ? s : "", len);
    } else if (lua_istable(L, 2)) {
        if (!lua_bind::encode_json(L, 2, ir_json)) {
            lua_createtable(L, 0, 2);
            lua_pushboolean(L, 0); lua_setfield(L, -2, "ok");
            lua_createtable(L, 0, 0); lua_setfield(L, -2, "diagnostics");
            return 1;
        }
    } else {
        return luaL_argerror(L, 2, "expected Unified IR table or JSON string");
    }

    std::vector<ParserDiagnosticItem> diags;
    if (svc) {
        diags = svc->validate_ir(target, ir_json, read_source_context_opt(L, 3, target, effective_owner(L)));
    }
    const bool ok = std::none_of(diags.begin(), diags.end(),
                                 [](const ParserDiagnosticItem& d) { return d.severity == "error"; });
    lua_createtable(L, 0, 2);
    lua_pushboolean(L, ok ? 1 : 0); lua_setfield(L, -2, "ok");
    push_diagnostics_array(L, diags); lua_setfield(L, -2, "diagnostics");
    return 1;
}

int lua_parser_register_decoder(lua_State* L) {
    auto* host = get_host(L);
    auto* svc = get_parser_service(L);
    if (!host || !svc) { lua_pushnil(L); lua_pushliteral(L, "ParserExtensionService unavailable"); return 2; }

    ParserDecoderSpec spec;
    spec.owner_mod_id = effective_owner(L);
    spec.target = "*";
    int fn_idx = 0;
    if (lua_istable(L, 1)) {
        spec.format = lua_bind::string_field(L, 1, "format");
        if (auto t = lua_bind::string_field(L, 1, "target"); !t.empty()) spec.target = std::move(t);
        spec.priority = lua_bind::int_field(L, 1, "priority", 0);
        if (lua_isfunction(L, 2)) fn_idx = 2;
        else {
            lua_getfield(L, 1, "callback");
            if (lua_isfunction(L, -1)) fn_idx = lua_gettop(L);
            else lua_pop(L, 1);
        }
    } else {
        spec.format = luaL_checkstring(L, 1);
        luaL_checktype(L, 2, LUA_TFUNCTION);
        fn_idx = 2;
        if (lua_istable(L, 3)) {
            if (auto t = lua_bind::string_field(L, 3, "target"); !t.empty()) spec.target = std::move(t);
            spec.priority = lua_bind::int_field(L, 3, "priority", 0);
        } else if (lua_type(L, 3) == LUA_TSTRING) {
            spec.target = lua_tostring(L, 3);
            spec.priority = static_cast<int32_t>(luaL_optinteger(L, 4, 0));
        }
    }
    if (fn_idx == 0) { lua_pushnil(L); lua_pushliteral(L, "register_decoder requires a callback"); return 2; }

    auto fn_ref = retain_lua_ref(L, host, fn_idx);
    std::string err;
    const uint64_t h = svc->register_decoder(
        spec,
        [host, fn_ref, owner = spec.owner_mod_id](std::string_view raw, const ParserSourceContext& ctx) {
            ParserExtensionService::DecoderCallbackResult out;
            std::string cerr;
            const bool ok = invoke_parser_lua_cb(
                host, fn_ref, owner, "ark.parser.decoder", 2, 2,
                [&](lua_State* vm) {
                    lua_pushlstring(vm, raw.data(), raw.size());
                    push_parser_context(vm, ctx);
                },
                [&](lua_State* vm) {
                    const int r1 = lua_gettop(vm) - 1;
                    const int r2 = lua_gettop(vm);
                    if (lua_isnil(vm, r1)) { out.ok = true; out.matched = false; return; }
                    if (lua_isboolean(vm, r1) && !lua_toboolean(vm, r1)) {
                        out.ok = false;
                        if (lua_type(vm, r2) == LUA_TSTRING) out.error = lua_tostring(vm, r2);
                        return;
                    }
                    if (lua_type(vm, r1) == LUA_TSTRING) {
                        size_t len = 0;
                        const char* s = lua_tolstring(vm, r1, &len);
                        out.ok = true; out.matched = true; out.is_ir = false;
                        out.output.assign(s ? s : "", len);
                    } else if (lua_istable(vm, r1)) {
                        std::string enc;
                        if (!lua_bind::encode_json(vm, r1, enc)) {
                            out.ok = false; out.error = "Decoder returned non-JSON-encodable table";
                            return;
                        }
                        out.ok = true; out.matched = true; out.is_ir = true; out.output = std::move(enc);
                    }
                },
                &cerr);
            if (!ok) { out.ok = false; out.error = cerr; }
            return out;
        },
        &err);
    if (h == 0) { lua_pushnil(L); lua_pushlstring(L, err.data(), err.size()); return 2; }
    lua_pushinteger(L, static_cast<lua_Integer>(h));
    return 1;
}

int lua_parser_on_tokenize(lua_State* L) {
    auto* host = get_host(L);
    auto* svc = get_parser_service(L);
    const char* target = luaL_checkstring(L, 1);
    luaL_checktype(L, 2, LUA_TFUNCTION);
    const int32_t prio = static_cast<int32_t>(luaL_optinteger(L, 3, 0));
    if (!host || !svc) { lua_pushinteger(L, 0); return 1; }
    const std::string owner = effective_owner(L);
    auto fn_ref = retain_lua_ref(L, host, 2);
    const uint64_t h = svc->register_tokenize(
        owner, target, prio,
        [host, fn_ref, owner](std::string_view text, const ParserSourceContext& ctx, std::string* out_err) -> std::optional<std::string> {
            std::optional<std::string> res;
            invoke_parser_lua_cb(
                host, fn_ref, owner, "ark.parser.on_tokenize", 2, 1,
                [&](lua_State* vm) { lua_pushlstring(vm, text.data(), text.size()); push_parser_context(vm, ctx); },
                [&](lua_State* vm) {
                    if (lua_istable(vm, -1)) {
                        std::string enc;
                        if (lua_bind::encode_json(vm, -1, enc)) res = std::move(enc);
                    }
                },
                out_err);
            return res;
        });
    lua_pushinteger(L, static_cast<lua_Integer>(h));
    return 1;
}

int lua_parser_on_statement(lua_State* L) {
    auto* host = get_host(L);
    auto* svc = get_parser_service(L);
    const char* target = luaL_checkstring(L, 1);
    luaL_checktype(L, 2, LUA_TFUNCTION);
    const int32_t prio = static_cast<int32_t>(luaL_optinteger(L, 3, 0));
    if (!host || !svc) { lua_pushinteger(L, 0); return 1; }
    const std::string owner = effective_owner(L);
    auto fn_ref = retain_lua_ref(L, host, 2);
    const uint64_t h = svc->register_statement(
        owner, target, prio,
        [host, fn_ref, owner](std::string_view stmt_json, const ParserSourceContext& ctx, std::string* out_err) -> std::optional<std::string> {
            std::optional<std::string> res;
            invoke_parser_lua_cb(
                host, fn_ref, owner, "ark.parser.on_statement", 2, 1,
                [&](lua_State* vm) { push_json_string(vm, stmt_json, false); push_parser_context(vm, ctx); },
                [&](lua_State* vm) {
                    if (lua_istable(vm, -1)) {
                        std::string enc;
                        if (lua_bind::encode_json(vm, -1, enc)) res = std::move(enc);
                    }
                },
                out_err);
            return res;
        });
    lua_pushinteger(L, static_cast<lua_Integer>(h));
    return 1;
}

int lua_parser_on_unknown(lua_State* L) {
    auto* host = get_host(L);
    auto* svc = get_parser_service(L);
    const char* target = luaL_checkstring(L, 1);
    luaL_checktype(L, 2, LUA_TFUNCTION);
    const int32_t prio = static_cast<int32_t>(luaL_optinteger(L, 3, 0));
    if (!host || !svc) { lua_pushinteger(L, 0); return 1; }
    const std::string owner = effective_owner(L);
    auto fn_ref = retain_lua_ref(L, host, 2);
    const uint64_t h = svc->register_unknown(
        owner, target, prio,
        [host, fn_ref, owner](std::string_view seg_json, const ParserSourceContext& ctx, std::string* out_err) -> UnknownSegmentResult {
            UnknownSegmentResult res;
            invoke_parser_lua_cb(
                host, fn_ref, owner, "ark.parser.on_unknown", 2, 1,
                [&](lua_State* vm) { push_json_string(vm, seg_json, false); push_parser_context(vm, ctx); },
                [&](lua_State* vm) {
                    if (lua_type(vm, -1) == LUA_TSTRING) {
                        res.action = lua_tostring(vm, -1);
                    } else if (lua_istable(vm, -1)) {
                        const int t = lua_gettop(vm);
                        if (auto a = lua_bind::string_field(vm, t, "action"); !a.empty()) res.action = std::move(a);
                        res.reason = lua_bind::string_field(vm, t, "reason");
                        lua_getfield(vm, t, "value");
                        if (!lua_isnil(vm, -1)) {
                            std::string enc;
                            if (lua_bind::encode_json(vm, -1, enc)) res.replacement_json = std::move(enc);
                        }
                        lua_pop(vm, 1);
                    }
                },
                out_err);
            return res;
        });
    lua_pushinteger(L, static_cast<lua_Integer>(h));
    return 1;
}

int lua_parser_on_error(lua_State* L) {
    auto* host = get_host(L);
    auto* svc = get_parser_service(L);
    const char* target = luaL_checkstring(L, 1);
    luaL_checktype(L, 2, LUA_TFUNCTION);
    const int32_t prio = static_cast<int32_t>(luaL_optinteger(L, 3, 0));
    if (!host || !svc) { lua_pushinteger(L, 0); return 1; }
    const std::string owner = effective_owner(L);
    auto fn_ref = retain_lua_ref(L, host, 2);
    const uint64_t h = svc->register_error(
        owner, target, prio,
        [host, fn_ref, owner](const ParserDiagnosticItem& diag) {
            invoke_parser_lua_cb(
                host, fn_ref, owner, "ark.parser.on_error", 1, 0,
                [&](lua_State* vm) { push_diagnostic_item(vm, diag); },
                [](lua_State*) {});
        });
    lua_pushinteger(L, static_cast<lua_Integer>(h));
    return 1;
}

int lua_parser_register_grammar(lua_State* L) {
    auto* svc = get_parser_service(L);
    luaL_checktype(L, 1, LUA_TTABLE);
    if (!svc) { lua_pushnil(L); lua_pushliteral(L, "ParserExtensionService unavailable"); return 2; }
    ParserGrammarSpec spec;
    spec.owner_mod_id = effective_owner(L);
    spec.target = lua_bind::string_field(L, 1, "target");
    spec.name = lua_bind::string_field(L, 1, "name");
    spec.keywords = read_string_array_field(L, 1, "keywords");
    if (auto cp = lua_bind::string_field(L, 1, "conflict_policy"); !cp.empty()) spec.conflict_policy = std::move(cp);
    spec.priority = lua_bind::int_field(L, 1, "priority", 0);
    std::string err;
    const uint64_t h = svc->register_grammar(std::move(spec), &err);
    if (h == 0) { lua_pushnil(L); lua_pushlstring(L, err.data(), err.size()); return 2; }
    lua_pushinteger(L, static_cast<lua_Integer>(h));
    return 1;
}

int lua_parser_on_before_parse(lua_State* L) {
    auto* host = get_host(L);
    auto* svc = get_parser_service(L);
    const char* target = luaL_checkstring(L, 1);
    luaL_checktype(L, 2, LUA_TFUNCTION);
    const int32_t prio = static_cast<int32_t>(luaL_optinteger(L, 3, 0));
    if (!host || !svc) { lua_pushinteger(L, 0); return 1; }
    const std::string owner = effective_owner(L);
    auto fn_ref = retain_lua_ref(L, host, 2);
    const uint64_t h = svc->register_before_parse(
        owner, target, prio,
        [host, fn_ref, owner](std::string_view text, const ParserSourceContext& ctx, std::string* out_err) -> std::optional<std::string> {
            std::optional<std::string> res;
            invoke_parser_lua_cb(
                host, fn_ref, owner, "ark.parser.on_before_parse", 2, 1,
                [&](lua_State* vm) { lua_pushlstring(vm, text.data(), text.size()); push_parser_context(vm, ctx); },
                [&](lua_State* vm) {
                    if (lua_type(vm, -1) == LUA_TSTRING) {
                        size_t len = 0;
                        const char* s = lua_tolstring(vm, -1, &len);
                        res.emplace(s ? s : "", len);
                    }
                },
                out_err);
            return res;
        });
    lua_pushinteger(L, static_cast<lua_Integer>(h));
    return 1;
}

int lua_parser_on_after_parse(lua_State* L) {
    auto* host = get_host(L);
    auto* svc = get_parser_service(L);
    const char* target = luaL_checkstring(L, 1);
    luaL_checktype(L, 2, LUA_TFUNCTION);
    const int32_t prio = static_cast<int32_t>(luaL_optinteger(L, 3, 0));
    if (!host || !svc) { lua_pushinteger(L, 0); return 1; }
    const std::string owner = effective_owner(L);
    auto fn_ref = retain_lua_ref(L, host, 2);
    const uint64_t h = svc->register_after_parse(
        owner, target, prio,
        [host, fn_ref, owner](std::string_view ir_json, const ParserSourceContext& ctx, std::string* out_err) -> std::optional<std::string> {
            std::optional<std::string> res;
            invoke_parser_lua_cb(
                host, fn_ref, owner, "ark.parser.on_after_parse", 2, 1,
                [&](lua_State* vm) { push_json_string(vm, ir_json, false); push_parser_context(vm, ctx); },
                [&](lua_State* vm) {
                    if (lua_istable(vm, -1)) {
                        std::string enc;
                        if (lua_bind::encode_json(vm, -1, enc)) res = std::move(enc);
                    } else if (lua_type(vm, -1) == LUA_TSTRING) {
                        size_t len = 0;
                        const char* s = lua_tolstring(vm, -1, &len);
                        res.emplace(s ? s : "", len);
                    }
                },
                out_err);
            return res;
        });
    lua_pushinteger(L, static_cast<lua_Integer>(h));
    return 1;
}

int lua_parser_register_field(lua_State* L) {
    auto* host = get_host(L);
    auto* svc = get_parser_service(L);
    if (!host || !svc) { lua_pushboolean(L, 0); lua_pushliteral(L, "ParserExtensionService unavailable"); return 2; }

    ParserFieldSpec spec;
    spec.owner_mod_id = effective_owner(L);
    int spec_idx = 1;
    if (lua_type(L, 1) == LUA_TSTRING) {
        spec.target = luaL_checkstring(L, 1);
        spec.key = luaL_checkstring(L, 2);
        spec_idx = lua_istable(L, 3) ? 3 : 0;
    } else {
        luaL_checktype(L, 1, LUA_TTABLE);
        spec.target = lua_bind::string_field(L, 1, "target");
        spec.key = lua_bind::string_field(L, 1, "key");
    }

    ParserExtensionService::FieldMigrateFn migrate_fn;
    if (spec_idx > 0) {
        if (auto t = lua_bind::string_field(L, spec_idx, "type"); !t.empty()) spec.type = std::move(t);
        spec.version = lua_bind::int_field(L, spec_idx, "version", 1);
        if (auto sc = lua_bind::string_field(L, spec_idx, "scope"); !sc.empty()) spec.scope = std::move(sc);
        spec.rename_from = lua_bind::string_field(L, spec_idx, "rename_from");
        spec.enum_values = read_string_array_field(L, spec_idx, "enum");

        auto read_bool_opt = [&](const char* k, bool& dst) {
            lua_getfield(L, spec_idx, k);
            if (lua_isboolean(L, -1)) dst = lua_toboolean(L, -1) != 0;
            lua_pop(L, 1);
        };
        read_bool_opt("writable", spec.writable);
        read_bool_opt("required", spec.required);
        read_bool_opt("apply_default", spec.apply_default);

        lua_getfield(L, spec_idx, "min");
        if (lua_isnumber(L, -1)) spec.min_val = lua_tonumber(L, -1);
        lua_pop(L, 1);

        lua_getfield(L, spec_idx, "max");
        if (lua_isnumber(L, -1)) spec.max_val = lua_tonumber(L, -1);
        lua_pop(L, 1);

        lua_getfield(L, spec_idx, "default");
        if (!lua_isnil(L, -1)) {
            std::string enc;
            if (!lua_bind::encode_json(L, -1, enc)) {
                lua_pop(L, 1);
                lua_pushboolean(L, 0);
                lua_pushliteral(L, "Field default is not JSON-encodable");
                return 2;
            }
            spec.default_json = std::move(enc);
        }
        lua_pop(L, 1);

        lua_getfield(L, spec_idx, "migrate");
        if (lua_isfunction(L, -1)) {
            auto fn_ref = retain_lua_ref(L, host, lua_gettop(L));
            migrate_fn = [host, fn_ref, owner = spec.owner_mod_id](
                             std::string_view old_val_json, std::string_view rec_json,
                             const ParserSourceContext& ctx, std::string* out_err) -> std::optional<std::string> {
                std::optional<std::string> res;
                invoke_parser_lua_cb(
                    host, fn_ref, owner, "ark.parser.field_migrate", 3, 1,
                    [&](lua_State* vm) {
                        push_json_string(vm, old_val_json, false);
                        push_json_string(vm, rec_json, false);
                        push_parser_context(vm, ctx);
                    },
                    [&](lua_State* vm) {
                        if (!lua_isnil(vm, -1)) {
                            std::string enc;
                            if (lua_bind::encode_json(vm, -1, enc)) res = std::move(enc);
                        }
                    },
                    out_err);
                return res;
            };
        }
        lua_pop(L, 1);
    }

    std::string err;
    const bool ok = svc->register_field(std::move(spec), std::move(migrate_fn), &err);
    return lua_bind::push_mutation_status(L, ok, err);
}

int lua_parser_register_type(lua_State* L) {
    auto* svc = get_parser_service(L);
    if (!svc) { lua_pushboolean(L, 0); lua_pushliteral(L, "ParserExtensionService unavailable"); return 2; }

    ParserTypeSpec spec;
    spec.owner_mod_id = effective_owner(L);
    int spec_idx = 1;
    if (lua_type(L, 1) == LUA_TSTRING) {
        spec.target = luaL_checkstring(L, 1);
        spec.name = luaL_checkstring(L, 2);
        spec_idx = lua_istable(L, 3) ? 3 : 0;
    } else {
        luaL_checktype(L, 1, LUA_TTABLE);
        spec.target = lua_bind::string_field(L, 1, "target");
        spec.name = lua_bind::string_field(L, 1, "name");
    }
    if (spec_idx > 0) {
        spec.required_capabilities = read_string_array_field(L, spec_idx, "required_capabilities");
        spec.consumer_stage = lua_bind::string_field(L, spec_idx, "consumer_stage");
        spec.doc = lua_bind::string_field(L, spec_idx, "doc");
    }
    std::string err;
    return lua_bind::push_mutation_status(L, svc->register_type(std::move(spec), &err), err);
}

int lua_parser_register_validator(lua_State* L) {
    auto* host = get_host(L);
    auto* svc = get_parser_service(L);
    const char* target = luaL_checkstring(L, 1);
    luaL_checktype(L, 2, LUA_TFUNCTION);
    const int32_t prio = static_cast<int32_t>(luaL_optinteger(L, 3, 0));
    if (!host || !svc) { lua_pushinteger(L, 0); return 1; }
    const std::string owner = effective_owner(L);
    auto fn_ref = retain_lua_ref(L, host, 2);
    const uint64_t h = svc->register_validator(
        owner, target, prio,
        [host, fn_ref, owner](std::string_view ir_json, const ParserSourceContext& ctx, std::string* out_err) {
            std::vector<ParserDiagnosticItem> items;
            invoke_parser_lua_cb(
                host, fn_ref, owner, "ark.parser.validator", 2, 2,
                [&](lua_State* vm) { push_json_string(vm, ir_json, false); push_parser_context(vm, ctx); },
                [&](lua_State* vm) {
                    const int r1 = lua_gettop(vm) - 1;
                    const int r2 = lua_gettop(vm);
                    if (lua_isboolean(vm, r1) && !lua_toboolean(vm, r1)) {
                        ParserDiagnosticItem d;
                        d.code = "validation_failed";
                        d.severity = "error";
                        d.message = (lua_type(vm, r2) == LUA_TSTRING) ? lua_tostring(vm, r2) : "Validation failed";
                        items.push_back(std::move(d));
                        return;
                    }
                    if (!lua_istable(vm, r1)) return;
                    const auto read_one = [&](int idx) {
                        ParserDiagnosticItem d;
                        d.code = lua_bind::string_field(vm, idx, "code");
                        if (d.code.empty()) d.code = "validation_issue";
                        d.severity = lua_bind::string_field(vm, idx, "severity");
                        if (d.severity.empty()) d.severity = "error";
                        d.path = lua_bind::string_field(vm, idx, "path");
                        d.message = lua_bind::string_field(vm, idx, "message");
                        d.line = lua_bind::int_field(vm, idx, "line", 0);
                        items.push_back(std::move(d));
                    };
                    const lua_Integer n = static_cast<lua_Integer>(lua_rawlen(vm, r1));
                    if (n > 0) {
                        for (lua_Integer i = 1; i <= n; ++i) {
                            lua_rawgeti(vm, r1, i);
                            if (lua_istable(vm, -1)) read_one(lua_gettop(vm));
                            lua_pop(vm, 1);
                        }
                    } else if (!lua_bind::string_field(vm, r1, "message").empty()) {
                        read_one(r1);
                    }
                },
                out_err);
            return items;
        });
    lua_pushinteger(L, static_cast<lua_Integer>(h));
    return 1;
}

int lua_parser_on_object_created(lua_State* L) {
    auto* host = get_host(L);
    auto* svc = get_parser_service(L);
    const char* target = luaL_checkstring(L, 1);
    luaL_checktype(L, 2, LUA_TFUNCTION);
    const int32_t prio = static_cast<int32_t>(luaL_optinteger(L, 3, 0));
    if (!host || !svc) { lua_pushinteger(L, 0); return 1; }
    const std::string owner = effective_owner(L);
    auto fn_ref = retain_lua_ref(L, host, 2);
    const uint64_t h = svc->register_object_created(
        owner, target, prio,
        [host, fn_ref, owner](const ManagedObjectInfo& info) {
            invoke_parser_lua_cb(
                host, fn_ref, owner, "ark.parser.on_object_created", 1, 0,
                [&](lua_State* vm) { push_managed_object_info(vm, info); },
                [](lua_State*) {});
        });
    lua_pushinteger(L, static_cast<lua_Integer>(h));
    return 1;
}

int lua_parser_on_field_apply(lua_State* L) {
    auto* host = get_host(L);
    auto* svc = get_parser_service(L);
    if (!host || !svc) { lua_pushinteger(L, 0); return 1; }

    std::string target, field_key, stage;
    int32_t prio = 0;
    int fn_idx = 0;
    if (lua_istable(L, 1)) {
        target = lua_bind::string_field(L, 1, "target");
        field_key = lua_bind::string_field(L, 1, "key");
        stage = lua_bind::string_field(L, 1, "stage");
        prio = lua_bind::int_field(L, 1, "priority", 0);
        if (lua_isfunction(L, 2)) fn_idx = 2;
        else {
            lua_getfield(L, 1, "callback");
            if (lua_isfunction(L, -1)) fn_idx = lua_gettop(L);
            else lua_pop(L, 1);
        }
    } else {
        target = luaL_checkstring(L, 1);
        field_key = luaL_checkstring(L, 2);
        stage = luaL_checkstring(L, 3);
        luaL_checktype(L, 4, LUA_TFUNCTION);
        fn_idx = 4;
        prio = static_cast<int32_t>(luaL_optinteger(L, 5, 0));
    }
    if (fn_idx == 0) { lua_pushinteger(L, 0); return 1; }

    const std::string owner = effective_owner(L);
    auto fn_ref = retain_lua_ref(L, host, fn_idx);
    const uint64_t h = svc->register_field_apply(
        owner, target, field_key, stage, prio,
        [host, fn_ref, owner](std::string_view val_json, std::string_view ctx_json) {
            ParserExtensionService::FieldApplyOutcome out;
            std::string err;
            const bool ok = invoke_parser_lua_cb(
                host, fn_ref, owner, "ark.parser.on_field_apply", 2, 1,
                [&](lua_State* vm) { push_json_string(vm, val_json, false); push_json_string(vm, ctx_json, false); },
                [&](lua_State* vm) {
                    if (lua_istable(vm, -1)) {
                        std::string enc;
                        if (lua_bind::encode_json(vm, -1, enc)) out.result_json = std::move(enc);
                    }
                },
                &err);
            if (!ok) { out.ok = false; out.error = std::move(err); }
            return out;
        });
    lua_pushinteger(L, static_cast<lua_Integer>(h));
    return 1;
}

int lua_parser_get_diagnostics(lua_State* L) {
    auto* svc = get_parser_service(L);
    lua_createtable(L, 0, 12);
    if (!svc) return 1;

    const auto snap = svc->get_diagnostics(collect_runtime_capabilities(get_host(L)));

    lua_createtable(L, 0, static_cast<int>(snap.native_parse_calls.size()));
    for (const auto& [k, v] : snap.native_parse_calls) {
        lua_pushinteger(L, static_cast<lua_Integer>(v));
        lua_setfield(L, -2, k.c_str());
    }
    lua_setfield(L, -2, "native_parse_calls");

    lua_createtable(L, 0, static_cast<int>(snap.replace_bypass_calls.size()));
    for (const auto& [k, v] : snap.replace_bypass_calls) {
        lua_pushinteger(L, static_cast<lua_Integer>(v));
        lua_setfield(L, -2, k.c_str());
    }
    lua_setfield(L, -2, "replace_bypass_calls");

    lua_createtable(L, static_cast<int>(snap.targets.size()), 0);
    for (size_t i = 0; i < snap.targets.size(); ++i) {
        push_target_description(L, snap.targets[i]);
        lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
    }
    lua_setfield(L, -2, "targets");

    lua_createtable(L, static_cast<int>(snap.conflicts.size()), 0);
    for (size_t i = 0; i < snap.conflicts.size(); ++i) {
        lua_createtable(L, 0, 6);
        set_string_field(L, "kind", snap.conflicts[i].kind);
        set_string_field(L, "target", snap.conflicts[i].target);
        set_string_field(L, "key", snap.conflicts[i].key);
        set_string_field(L, "existing_owner", snap.conflicts[i].existing_owner);
        set_string_field(L, "attempted_owner", snap.conflicts[i].attempted_owner);
        set_string_field(L, "message", snap.conflicts[i].message);
        lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
    }
    lua_setfield(L, -2, "conflicts");

    lua_createtable(L, static_cast<int>(snap.unconsumed_fields.size()), 0);
    for (size_t i = 0; i < snap.unconsumed_fields.size(); ++i) {
        lua_createtable(L, 0, 4);
        set_string_field(L, "owner_mod_id", snap.unconsumed_fields[i].owner_mod_id);
        set_string_field(L, "target", snap.unconsumed_fields[i].target);
        set_string_field(L, "key", snap.unconsumed_fields[i].key);
        set_string_field(L, "type", snap.unconsumed_fields[i].type);
        lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
    }
    lua_setfield(L, -2, "unconsumed_fields");

    lua_createtable(L, static_cast<int>(snap.unmet_types.size()), 0);
    for (size_t i = 0; i < snap.unmet_types.size(); ++i) {
        lua_createtable(L, 0, 5);
        set_string_field(L, "owner_mod_id", snap.unmet_types[i].owner_mod_id);
        set_string_field(L, "target", snap.unmet_types[i].target);
        set_string_field(L, "name", snap.unmet_types[i].name);
        push_string_array(L, snap.unmet_types[i].required_capabilities);
        lua_setfield(L, -2, "required_capabilities");
        set_string_field(L, "consumer_stage", snap.unmet_types[i].consumer_stage);
        lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
    }
    lua_setfield(L, -2, "unmet_types");

    push_diagnostics_array(L, snap.failures);
    lua_setfield(L, -2, "failures");

    lua_createtable(L, 0, 11);
    auto set_sz = [&](const char* k, size_t n) {
        lua_pushinteger(L, static_cast<lua_Integer>(n));
        lua_setfield(L, -2, k);
    };
    set_sz("handlers", snap.handler_count);
    set_sz("decoders", snap.decoder_count);
    set_sz("grammars", snap.grammar_count);
    set_sz("before_parse", snap.before_parse_count);
    set_sz("after_parse", snap.after_parse_count);
    set_sz("fields", snap.field_count);
    set_sz("types", snap.type_count);
    set_sz("validators", snap.validator_count);
    set_sz("object_created", snap.object_created_count);
    set_sz("field_appliers", snap.field_applier_count);
    set_sz("active_handles", snap.active_handle_count);
    lua_setfield(L, -2, "counts");
    return 1;
}

#include "generated/idl_parser_lua_bind.generated.hpp"

namespace lua_bind {

void register_parser(ILuaBindingRegistrar& reg) {
    idl_register_parser(reg);
}

} // namespace lua_bind

} // namespace ark::runtime
