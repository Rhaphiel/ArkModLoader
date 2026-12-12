#include "script_host/bindings/lua_bind_common.hpp"
#include "script_host/bindings/lua_bindings.hpp"

#include "ark/core/mod_bus.hpp"
#include "script_host/lua_json_codec.hpp"

namespace ark::runtime::lua_bind {
namespace {

int lua_json_decode(lua_State* L) {
    size_t size = 0;
    const char* data = luaL_checklstring(L, 1, &size);
    if (size > kMaxJsonBytes) {
        lua_pushnil(L);
        lua_pushliteral(L, "JSON exceeds 2 MiB");
        return 2;
    }
    std::string_view text(data, size);
    if (text.starts_with("\xef\xbb\xbf")) text.remove_prefix(3);
    json::JsonVal value;
    std::string error;
    if (!json::MiniJsonParser(text).parse(value, &error) || !lua_checkstack(L, kJsonDecodeStackSlots)) {
        lua_pushnil(L);
        if (error.empty()) error = "Invalid JSON";
        lua_pushlstring(L, error.data(), error.size());
        return 2;
    }
    push_json(L, value);
    return 1;
}

int lua_json_encode(lua_State* L) {
    luaL_checkany(L, 1);
    std::string text;
    if (encode_json(L, 1, text)) {
        lua_pushlstring(L, text.data(), text.size());
        return 1;
    }
    lua_pushnil(L);
    lua_pushliteral(L, "Expected a JSON-compatible value within 2 MiB and 32 levels");
    return 2;
}

uint32_t signature_hash(lua_State* L, int opts_index) {
    if (lua_isnoneornil(L, opts_index)) return 0;
    luaL_checktype(L, opts_index, LUA_TTABLE);
    lua_getfield(L, opts_index, "signature_hash");
    if (lua_isnil(L, -1)) { lua_pop(L, 1); return 0; }
    const auto hash = luaL_checkinteger(L, -1);
    luaL_argcheck(L, hash >= 0 && hash <= UINT32_MAX, opts_index, "invalid signature_hash");
    lua_pop(L, 1);
    return static_cast<uint32_t>(hash);
}

int dispatch_error(lua_State* L, const char* error) {
    lua_pushnil(L);
    lua_pushstring(L, error);
    return 2;
}

int lua_dispatch_register(lua_State* L) {
    size_t channel_size = 0;
    const char* channel = luaL_checklstring(L, 1, &channel_size);
    luaL_checktype(L, 2, LUA_TFUNCTION);
    const uint32_t hash = signature_hash(L, 3);
    auto* host = get_host(L);
    auto* bus = host ? host->mod_bus() : nullptr;
    if (!bus) { lua_pushboolean(L, 0); return 1; }
    const std::string owner = caller_mod_id(L);
    auto guard = retain_lua_ref(L, host, 2);
    const uint64_t handle = bus->register_dispatch(owner, {channel, channel_size}, hash,
        [host, owner, guard](std::string_view request, std::string& response) {
            std::lock_guard lock(host->vm_mutex());
            LuaScriptHost::ScopedVm selected(*host, guard->vm_token.lock());
            auto* vm = selected.state();
            if (!vm) return ARK_DISPATCH_NOT_FOUND;
            json::JsonVal payload;
            if (!json::MiniJsonParser(request).parse(payload) || !lua_checkstack(vm, 2)) {
                return ARK_DISPATCH_INVALID_ARGUMENT;
            }
            const int top = lua_gettop(vm);
            LuaScriptHost::ScopedModExecution exec(host, owner, "lua.dispatch");
            struct Call {
                int ref;
                const json::JsonVal& payload;
            } call{guard->ref, payload};
            lua_pushcfunction(vm, [](lua_State* state) {
                const auto& call = *static_cast<const Call*>(lua_touserdata(state, 1));
                luaL_checkstack(state, kJsonDecodeStackSlots, "dispatch payload nesting");
                lua_rawgeti(state, LUA_REGISTRYINDEX, call.ref);
                push_json(state, call.payload);
                lua_call(state, 1, 1);
                return 1;
            });
            lua_pushlightuserdata(vm, &call);
            host->reset_watchdog();
            const bool called = lua_pcall(vm, 1, 1, 0) == LUA_OK;
            const bool encoded = called && encode_json(vm, -1, response);
            if (!encoded) exec.mark_error();
            lua_settop(vm, top);
            return encoded ? ARK_DISPATCH_OK : ARK_DISPATCH_HANDLER_ERROR;
        });
    if (handle) host->mod_interop().track_dispatch(owner, handle);
    lua_pushboolean(L, handle != 0);
    return 1;
}

int lua_dispatch_call(lua_State* L) {
    size_t channel_size = 0;
    const char* channel = luaL_checklstring(L, 1, &channel_size);
    luaL_checkany(L, 2);
    const uint32_t hash = signature_hash(L, 3);
    auto* host = get_host(L);
    auto* bus = host ? host->mod_bus() : nullptr;
    if (!bus) return dispatch_error(L, "handler_not_found");

    std::string request;
    if (!encode_json(L, 2, request)) return dispatch_error(L, "invalid_payload");
    std::string response;
    switch (bus->call_dispatch({channel, channel_size}, hash, request, response)) {
        case ARK_DISPATCH_OK: break;
        case ARK_DISPATCH_NOT_FOUND: return dispatch_error(L, "handler_not_found");
        case ARK_DISPATCH_SIGNATURE_MISMATCH: return dispatch_error(L, "signature_mismatch");
        case ARK_DISPATCH_INVALID_ARGUMENT: return dispatch_error(L, "invalid_argument");
        case ARK_DISPATCH_RECURSION_LIMIT: return dispatch_error(L, "recursion_limit");
        default: return dispatch_error(L, "handler_error");
    }
    json::JsonVal value;
    if (!json::MiniJsonParser(response).parse(value) || !lua_checkstack(L, kJsonDecodeStackSlots)) {
        return dispatch_error(L, "invalid_response");
    }
    if (value.is_null()) lua_pushnil(L);
    else push_json(L, value);
    return 1;
}

} // namespace

#include "generated/idl_lua_bind_json.generated.hpp"

void register_json(ILuaBindingRegistrar& reg) {
    idl_register_json(reg);
    idl_register_dispatch(reg);
    reg.register_custom_namespace_hook("json", [](lua_State* L, int ark_idx) {
        initialize_json_array_tag(L);
        lua_getfield(L, ark_idx, "json");
        if (lua_istable(L, -1)) {
            push_json(L, json::JsonVal{nullptr});
            lua_setfield(L, -2, "null");
        }
        lua_pop(L, 1);
    });
}

} // namespace ark::runtime::lua_bind
