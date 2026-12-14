#include "diagnostics_engine.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace ark_diagnostics_ext {

#include "generated/idl_diagnostics_lua_bridge.generated.hpp"

static bool lua_diagnostics_export_logs(ArkLuaCallContext* call, const char*,
                                        const ArkValue* args, size_t argc, void*) {
    auto* ext = active_extension();
    if (!ext || !ext->lua_bridge()) return false;
    const auto* lua = ext->lua_bridge();
    const std::string dest_dir =
        (args && argc > 0 && args[0].type == ARK_VAL_STRING && args[0].str_val.data)
            ? std::string(args[0].str_val.data, args[0].str_val.length)
            : std::string();
    std::string path, notice;
    const bool ok = ext->export_logs_to_dir(dest_dir, path, notice);
    idl_bridge::push_bool(lua, call, ok);
    idl_bridge::push_str(lua, call, path);
    idl_bridge::push_str(lua, call, notice);
    return true;
}

static bool lua_diagnostics_get_export_dir(ArkLuaCallContext* call, const char*,
                                           const ArkValue*, size_t, void*) {
    auto* ext = active_extension();
    if (!ext || !ext->lua_bridge()) return false;
    idl_bridge::push_str(ext->lua_bridge(), call, ext->get_export_dir());
    return true;
}

static bool lua_diagnostics_export_logs_to_picked_dir(ArkLuaCallContext* call, const char*,
                                                      const ArkValue*, size_t, void*) {
    auto* ext = active_extension();
    if (!ext || !ext->lua_bridge()) return false;
    const auto* lua = ext->lua_bridge();
    std::string notice;
    const bool ok = ext->export_logs_interactive(true, &notice);
    idl_bridge::push_bool(lua, call, ok);
    idl_bridge::push_str(lua, call, notice);
    return true;
}

static bool lua_diagnostics_queue_report(ArkLuaCallContext* call, const char*,
                                         const ArkValue* args, size_t argc, void*) {
    auto* ext = active_extension();
    if (!ext || !ext->lua_bridge()) return false;
    const auto* lua = ext->lua_bridge();
    const std::string reason =
        (args && argc > 0 && args[0].type == ARK_VAL_STRING && args[0].str_val.data)
            ? std::string(args[0].str_val.data, args[0].str_val.length)
            : std::string("manual");
    std::string id, err;
    if (ext->queue_crash_report(reason, id, &err)) {
        idl_bridge::push_str(lua, call, id);
        return true;
    }
    idl_bridge::push_nil(lua, call);
    idl_bridge::push_str(lua, call, err);
    return true;
}

bool register_diagnostics_lua_namespace(const ArkModContext* ctx, const ArkHostLuaBridgeAPI* lua) {
    return ctx && lua && ARK_API_HAS_FIELD(lua, ArkHostLuaBridgeAPI, register_lua_namespace) &&
           idl_register_diagnostics(ctx, lua);
}

void unregister_diagnostics_lua_namespace(const ArkModContext* ctx, const ArkHostLuaBridgeAPI* lua) {
    if (ctx && lua && ARK_API_HAS_FIELD(lua, ArkHostLuaBridgeAPI, unregister_lua_namespace)) {
        idl_unregister_diagnostics(ctx, lua);
    }
}

} // namespace ark_diagnostics_ext
