#include "script_host/bindings/lua_bind_common.hpp"
#include "script_host/bindings/lua_bindings.hpp"

#include "mod_discovery/hot_reload_manager.hpp"
#include "safety_service/crash_guard.hpp"

#include <string>

namespace ark::runtime {

using lua_bind::get_host;

inline void push_mod_metrics_table(lua_State* L, const ModResourceMetrics& value);

int lua_manager_mod_metrics(lua_State* L) {
    auto* host = get_host(L);
    if (!host) { lua_pushnil(L); return 1; }
    if (!lua_isnoneornil(L, 1)) {
        if (const auto m = host->mod_metrics(luaL_checkstring(L, 1))) push_mod_metrics_table(L, *m); else lua_pushnil(L);
        return 1;
    }
    const auto list = host->list_mod_metrics();
    lua_createtable(L, static_cast<int>(list.size()), 0);
    for (size_t i = 0; i < list.size(); ++i) { push_mod_metrics_table(L, list[i]); lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1)); }
    return 1;
}

int lua_manager_disable_recent_mod(lua_State* L) {
    auto* host = get_host(L);
    if (!host || lua_bind::caller_mod_id(L) != HotReloadManager::kBuiltinModManagerId) {
        lua_pushboolean(L, 0); lua_pushliteral(L, ""); lua_pushliteral(L, "disable_recent_mod is restricted to ark.mod_manager");
        return 3;
    }
    auto* hrm = host->service<HotReloadManager>();
    std::string disabled_id, err = "Manager unavailable";
    const bool ok = hrm && hrm->disable_most_recent_mod(&disabled_id, &err);
    lua_pushboolean(L, ok ? 1 : 0);
    lua_pushlstring(L, disabled_id.data(), disabled_id.size());
    if (ok) lua_pushnil(L); else lua_pushlstring(L, err.data(), err.size());
    return 3;
}

#include "generated/idl_manager_lua_bind.generated.hpp"

namespace lua_bind {

void register_manager(ILuaBindingRegistrar& reg) {
    idl_register_manager(reg);
}

} // namespace lua_bind

} // namespace ark::runtime
