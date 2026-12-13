#include "script_host/bindings/lua_bind_common.hpp"
#include "script_host/bindings/lua_bindings.hpp"

#include "i18n_theme_service/i18n_theme_service.hpp"

#include <string>

namespace ark::runtime {

static size_t load_i18n_table_lua(I18nThemeService& svc,
                                  const std::string& owner,
                                  const char* loc,
                                  int32_t prio,
                                  lua_State* L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    size_t count = 0;
    lua_pushnil(L);
    while (lua_next(L, 1) != 0) {
        if (lua_type(L, -2) == LUA_TSTRING && lua_type(L, -1) == LUA_TSTRING &&
            svc.set_translation(owner, loc, lua_tostring(L, -2), lua_tostring(L, -1), prio)) {
            ++count;
        }
        lua_pop(L, 1);
    }
    return count;
}

#include "generated/idl_i18n_theme_lua_bind.generated.hpp"

namespace lua_bind {

void register_i18n(ILuaBindingRegistrar& reg) {
    idl_register_i18n(reg);
}

void register_theme(ILuaBindingRegistrar& reg) {
    idl_register_theme(reg);
}

} // namespace lua_bind

} // namespace ark::runtime
