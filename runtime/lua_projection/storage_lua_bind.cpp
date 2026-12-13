#include "script_host/bindings/lua_bind_common.hpp"
#include "script_host/bindings/lua_bindings.hpp"

#include "storage_service/mod_storage_service.hpp"

#include <filesystem>
#include <optional>
#include <string>

namespace ark::runtime {

static std::optional<std::string> storage_data_dir_lua(ModStorageService& svc, const std::string& mod_id) {
    if (mod_id.empty()) return std::nullopt;
    const std::string dir = svc.mod_files_root(mod_id);
    if (dir.empty()) return std::nullopt;
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    return dir;
}

#include "generated/idl_storage_lua_bind.generated.hpp"

namespace lua_bind {

void register_storage(ILuaBindingRegistrar& reg) {
    idl_register_storage(reg);
}

} // namespace lua_bind

} // namespace ark::runtime
