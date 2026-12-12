#pragma once

#include "script_host/lua_script_host.hpp"

#include <type_traits>
#include <utility>

extern "C" {
#include "lauxlib.h"
#include "lua.h"
}

namespace ark::runtime::lua_bind {

// Keep C++ owners in the caller. Lua can raise during argument encoding and
// result conversion as well as inside the script itself.
template <typename Operation>
bool protected_invoke(lua_State* L, Operation&& operation, std::string* error = nullptr) {
    if (!L || !lua_checkstack(L, 2)) {
        if (error) *error = "Lua callback stack unavailable";
        return false;
    }
    const int base = lua_gettop(L);
    lua_pushcfunction(L, [](lua_State* state) {
        auto* fn = static_cast<std::remove_reference_t<Operation>*>(lua_touserdata(state, 1));
        lua_settop(state, 0);
        (*fn)(state);
        return 0;
    });
    lua_pushlightuserdata(L, &operation);
    if (lua_pcall(L, 1, 0, 0) == LUA_OK) return true;
    if (error) {
        *error = lua_type(L, -1) == LUA_TSTRING ? lua_tostring(L, -1) : "Lua callback failed";
    }
    lua_settop(L, base);
    return false;
}

struct ModIdentity {
    LuaScriptHost* host = nullptr;
    std::string mod_id;
    int32_t priority = 0;
};

struct ModIdentityUserdata {
    std::shared_ptr<ModIdentity> identity;
};

inline constexpr const char* kModIdentityMetaName = "ark.mod_identity";
inline constexpr const char* kReadOnlyProxyMetaTag = "ark_readonly";
inline constexpr const char* kLockedMetaTag = "ark_locked";

LuaScriptHost* get_host(lua_State* L);

inline const ModIdentity* get_mod_identity(lua_State* L, int upvalue_idx = 1) {
    auto* ud = static_cast<ModIdentityUserdata*>(
        luaL_testudata(L, lua_upvalueindex(upvalue_idx), kModIdentityMetaName));
    return (ud && ud->identity) ? ud->identity.get() : nullptr;
}

inline const std::string& caller_mod_id(lua_State* L, int upvalue_idx = 1) {
    static const std::string kEmpty;
    const auto* id = get_mod_identity(L, upvalue_idx);
    return id ? id->mod_id : kEmpty;
}

inline int32_t caller_priority(lua_State* L, int upvalue_idx = 1) {
    const auto* id = get_mod_identity(L, upvalue_idx);
    return id ? id->priority : 0;
}

inline void push_mod_cfunction(lua_State* L, lua_CFunction fn, int identity_ud_idx) {
    lua_pushvalue(L, identity_ud_idx);
    lua_pushcclosure(L, fn, 1);
}

struct LuaRefGuard {
    LuaScriptHost* host = nullptr;
    std::weak_ptr<bool> vm_token;
    int ref = LUA_NOREF;

    LuaRefGuard(LuaScriptHost* h, std::shared_ptr<bool> token, int r)
        : host(h), vm_token(std::move(token)), ref(r) {}

    ~LuaRefGuard() {
        if (ref == LUA_NOREF || !host) return;
        if (auto alive = vm_token.lock()) {
            host->release_registry_ref(alive, ref);
        }
    }
};

inline ArkNodeHandle check_handle(lua_State* L, int idx) {
    return static_cast<ArkNodeHandle>(luaL_checkinteger(L, idx));
}

inline void set_string_field(lua_State* L, const char* key, std::string_view value) {
    lua_pushlstring(L, value.data(), value.size());
    lua_setfield(L, -2, key);
}

inline std::string string_field(lua_State* L, int table, const char* key) {
    lua_getfield(L, table, key);
    size_t size = 0;
    const char* value = lua_tolstring(L, -1, &size);
    std::string result = value ? std::string(value, size) : std::string();
    lua_pop(L, 1);
    return result;
}

inline int32_t int_field(lua_State* L, int table, const char* key, int32_t fallback) {
    lua_getfield(L, table, key);
    int valid = 0;
    const auto value = lua_tointegerx(L, -1, &valid);
    lua_pop(L, 1);
    return valid && value >= INT32_MIN && value <= INT32_MAX ? static_cast<int32_t>(value) : fallback;
}

inline void subscribe_host_event(lua_State* L, LuaScriptHost& host, idl::LuaEventSlot slot) {
    const bool intercept = !lua_isnoneornil(L, 2);
    int32_t priority = 0;
    core::EventFilter filter;
    if (intercept) {
        luaL_checktype(L, 2, LUA_TTABLE);
        priority = int_field(L, 2, "priority", 0);
        lua_getfield(L, 2, "filter");
        const int filter_index = lua_gettop(L);
        if (lua_istable(L, filter_index)) {
            filter.scene_name = string_field(L, filter_index, "scene_name");
            filter.node_id = string_field(L, filter_index, "node_id");
            filter.topic_prefix = string_field(L, filter_index, "topic_prefix");
            filter.song_id = string_field(L, filter_index, "song_id");
        }
        lua_pop(L, 1);
    }
    lua_pushvalue(L, 1);
    host.subscribe_lua_event(slot, luaL_ref(L, LUA_REGISTRYINDEX), caller_mod_id(L),
                             priority, std::move(filter), intercept);
}

inline float float_field(lua_State* L, int table, const char* key, float fallback) {
    lua_getfield(L, table, key);
    int valid = 0;
    const auto value = lua_tonumberx(L, -1, &valid);
    lua_pop(L, 1);
    return valid ? static_cast<float>(value) : fallback;
}

inline int push_mutation_status(lua_State* L, bool ok, std::string_view error) {
    lua_pushboolean(L, ok);
    if (ok) return 1;
    lua_pushlstring(L, error.data(), error.size());
    return 2;
}

inline void raw_get_field(lua_State* L, int index, const char* key) {
    const int table = lua_absindex(L, index);
    lua_pushstring(L, key);
    lua_rawget(L, table);
}

inline void push_string_map(lua_State* L, const std::unordered_map<std::string, std::string>& m) {
    lua_createtable(L, 0, static_cast<int>(m.size()));
    for (const auto& [k, v] : m) {
        lua_pushlstring(L, v.data(), v.size());
        lua_setfield(L, -2, k.c_str());
    }
}

inline std::string_view arg_sv(lua_State* L, int idx) {
    size_t len = 0;
    const char* s = luaL_checklstring(L, idx, &len);
    return {s ? s : "", len};
}

inline std::shared_ptr<LuaRefGuard> retain_lua_ref(lua_State* L, LuaScriptHost* host, int idx) {
    lua_pushvalue(L, idx);
    return std::make_shared<LuaRefGuard>(host, host->vm_token(), luaL_ref(L, LUA_REGISTRYINDEX));
}

template <typename PushArgsFn>
inline void invoke_lua_callback(LuaScriptHost* host,
                                const std::shared_ptr<LuaRefGuard>& fn_guard,
                                const std::string& mod_id,
                                const char* error_prefix,
                                int nargs,
                                PushArgsFn&& push_args,
                                bool notify_error_cb = true) {
    if (!host || !fn_guard) return;
    auto tok = fn_guard->vm_token.lock();
    if (!tok) return;
    std::string err_msg;
    LuaScriptHost::ModErrorCallback err_cb;
    {
        std::lock_guard lock(host->vm_mutex());
        LuaScriptHost::ScopedVm selected(*host, tok);
        lua_State* L = selected.state();
        if (!L) return;
        lua_rawgeti(L, LUA_REGISTRYINDEX, fn_guard->ref);
        push_args(L);
        host->reset_watchdog();
        if (lua_pcall(L, nargs, 0, 0) != LUA_OK) {
            const char* err = lua_tostring(L, -1);
            err_msg = err ? err : error_prefix;
            if (notify_error_cb) {
                host->log(ARK_LOG_ERROR, std::string(error_prefix) + " (" + mod_id + "): " + err_msg);
                err_cb = host->error_callback();
            } else {
                host->log(ARK_LOG_ERROR, std::string(error_prefix) + ": " + err_msg);
            }
            lua_pop(L, 1);
        }
    }
    if (err_cb && !err_msg.empty()) err_cb(mod_id, err_msg, false);
}

template <typename PushArgsFn, typename HandleResultFn>
inline void invoke_lua_callback_ret(LuaScriptHost* host,
                                    const std::shared_ptr<LuaRefGuard>& fn_guard,
                                    const std::string& mod_id,
                                    const char* error_prefix,
                                    int nargs,
                                    int nresults,
                                    PushArgsFn&& push_args,
                                    HandleResultFn&& handle_results,
                                    bool notify_error_cb = true) {
    if (!host || !fn_guard) return;
    auto tok = fn_guard->vm_token.lock();
    if (!tok) return;
    std::string err_msg;
    LuaScriptHost::ModErrorCallback err_cb;
    {
        std::lock_guard lock(host->vm_mutex());
        LuaScriptHost::ScopedVm selected(*host, tok);
        lua_State* L = selected.state();
        if (!L) return;
        lua_rawgeti(L, LUA_REGISTRYINDEX, fn_guard->ref);
        push_args(L);
        host->reset_watchdog();
        if (lua_pcall(L, nargs, nresults, 0) != LUA_OK) {
            const char* err = lua_tostring(L, -1);
            err_msg = err ? err : error_prefix;
            if (notify_error_cb) {
                host->log(ARK_LOG_ERROR, std::string(error_prefix) + " (" + mod_id + "): " + err_msg);
                err_cb = host->error_callback();
            } else {
                host->log(ARK_LOG_ERROR, std::string(error_prefix) + ": " + err_msg);
            }
            lua_pop(L, 1);
        } else {
            handle_results(L);
            lua_pop(L, nresults);
        }
    }
    if (err_cb && !err_msg.empty()) err_cb(mod_id, err_msg, false);
}

} // namespace ark::runtime::lua_bind
