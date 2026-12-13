#include "script_host/bindings/lua_bind_common.hpp"
#include "script_host/bindings/lua_bindings.hpp"

#include "ui_service/cocos_bridge.hpp"
#include "ui_service/ui_tree_service.hpp"

#include <algorithm>
#include <string>
#include <utility>

namespace ark::runtime {

#include "generated/idl_ui_tree_lua_bind.generated.hpp"

namespace lua_bind {

void register_ui_extensions(ILuaBindingRegistrar& reg) {
    idl_register_ui_tree(reg);
    idl_register_ui_csb(reg);
}

} // namespace lua_bind

} // namespace ark::runtime
