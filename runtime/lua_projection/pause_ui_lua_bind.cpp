#include "script_host/bindings/lua_bind_common.hpp"
#include "script_host/bindings/lua_bindings.hpp"

#include "ui_service/native_menu_service.hpp"

namespace ark::runtime {

#include "generated/idl_pause_ui_lua_bind.generated.hpp"

namespace lua_bind {

void register_pause_ui(ILuaBindingRegistrar& reg) {
    idl_register_pause_ui(reg);
}

} // namespace lua_bind

} // namespace ark::runtime
