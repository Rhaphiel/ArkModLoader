#include "script_host/bindings/lua_bind_common.hpp"
#include "script_host/bindings/lua_bindings.hpp"
#include "script_host/lua_json_codec.hpp"

#include "ark/core/json.hpp"
#include "ipc_service/ipc_bridge_service.hpp"

#include <algorithm>
#include <optional>
#include <string>
#include <vector>

namespace ark::runtime {

using lua_bind::caller_mod_id;
using lua_bind::get_host;
using lua_bind::retain_lua_ref;

namespace {

bool is_ipc_pairing_privileged_caller(LuaScriptHost* host,
                                      const IpcBridgeService* ipc,
                                      std::string_view caller) {
    if (!host || !ipc || caller.empty()) return false;
    if (caller == "ark.mod_manager") return true;
    const std::string owner = ipc->owner_mod_id();
    return !owner.empty() && caller == owner && host->has_capability(caller, ARK_CAP_LOCAL_IPC);
}

struct IpcStartResult {
    bool ok = false;
    uint16_t port = 0;
    std::string error;
};

IpcStartResult start_ipc_server_lua(IpcBridgeService& ipc, const std::string& caller, lua_Integer raw_port) {
    if (raw_port < 0 || raw_port > 65535) return {false, 0, "Invalid TCP port (must be 0..65535)"};
    IpcStartResult res;
    res.ok = ipc.start_server(static_cast<uint16_t>(raw_port), caller, &res.error);
    if (res.ok) res.port = ipc.bound_port();
    return res;
}

struct IpcPairingInfoSnapshot {
    bool running = false;
    uint16_t port = 0;
    std::string token;
    std::string token_short;
    std::string token_file;
    bool developer_mode = false;
    std::string owner_mod_id;
    size_t paired_clients = 0;
    std::vector<std::string> allowed_mod_scopes;
};

IpcPairingInfoSnapshot build_ipc_pairing_info(IpcBridgeService& ipc) {
    IpcPairingInfoSnapshot s;
    s.running = ipc.is_running();
    s.port = ipc.bound_port();
    s.token = ipc.pairing_token();
    s.token_short = s.token.size() >= 12u ? (s.token.substr(0, 8) + "..." + s.token.substr(s.token.size() - 4)) : s.token;
    s.token_file = ipc.token_file_path();
    s.developer_mode = ipc.is_developer_mode();
    s.owner_mod_id = ipc.owner_mod_id();
    s.paired_clients = ipc.authenticated_client_count();
    s.allowed_mod_scopes = ipc.allowed_dev_mod_scopes();
    return s;
}

std::optional<std::string> rotate_ipc_token_lua(IpcBridgeService& ipc, std::string* err) {
    if (!ipc.is_running()) {
        if (err) *err = "IPC server is not running";
        return std::nullopt;
    }
    return ipc.rotate_pairing_token();
}

bool set_ipc_dev_mod_scope_lua(IpcBridgeService& ipc,
                               const std::string& caller,
                               std::vector<std::string>&& requested,
                               std::string* err) {
    requested.erase(std::remove_if(requested.begin(), requested.end(),
                                   [](const std::string& s) { return s.empty(); }),
                    requested.end());
    const bool is_manager = (caller == "ark.mod_manager");
    for (const auto& mid : requested) {
        if (mid == "ark.mod_manager") {
            if (err) *err = "Protected system mod 'ark.mod_manager' cannot be added to IPC developer scope";
            return false;
        }
        if (!is_manager && mid != caller && mid != "ark.repl") {
            if (err) {
                *err = "Permission denied: non-manager mod '" + caller +
                       "' cannot grant IPC developer scope to '" + mid + "'";
            }
            return false;
        }
    }
    ipc.set_allowed_dev_mod_scopes(std::move(requested));
    return true;
}

bool unregister_ipc_rpc(IpcBridgeService& ipc, const char* method, const std::string& mod_id) {
    return ipc.rpc_router().unregister_custom_method(method, mod_id);
}

} // namespace

int lua_ipc_register_rpc(lua_State* L) {
    auto* host = get_host(L);
    const char* method = luaL_checkstring(L, 1);
    luaL_checktype(L, 2, LUA_TFUNCTION);
    auto* ipc = host ? host->service<IpcBridgeService>() : nullptr;
    if (!host || !ipc || !host->has_capability(caller_mod_id(L), ARK_CAP_LOCAL_IPC)) {
        lua_pushboolean(L, 0);
        lua_pushliteral(L, "Permission denied or IpcBridgeService unavailable (requires 'local_ipc')");
        return 2;
    }
    auto fn_ref = retain_lua_ref(L, host, 2);
    const std::string mod_id = caller_mod_id(L);
    std::string err;
    const bool ok = ipc->rpc_router().register_custom_method(
        mod_id, method,
        [host, fn_ref, mod_id](uint64_t client_id, const core::json::JsonVal& params)
            -> IpcJsonRpcRouter::RpcCallResult {
            IpcJsonRpcRouter::RpcCallResult out;
            out.error_code = IpcJsonRpcRouter::kErrInternalError;
            if (fn_ref->vm_token.expired()) { out.error_message = "Lua VM reloaded"; return out; }
            std::lock_guard lock(host->vm_mutex());
            LuaScriptHost::ScopedVm selected(*host, fn_ref->vm_token.lock());
            lua_State* vm = selected.state();
            if (!vm) { out.error_message = "Lua VM unavailable"; return out; }
            LuaScriptHost::ScopedModExecution exec(host, mod_id, "lua.ipc.rpc", false);
            host->reset_watchdog();
            const bool called = lua_bind::protected_invoke(vm, [&](lua_State* state) {
                lua_rawgeti(state, LUA_REGISTRYINDEX, fn_ref->ref);
                lua_bind::push_json(state, params, true);
                lua_pushinteger(state, static_cast<lua_Integer>(client_id));
                lua_call(state, 2, 2);
                if (lua_isnil(state, 1) && lua_type(state, 2) == LUA_TSTRING) out.error_message = lua_tostring(state, 2);
                else { out.result = lua_bind::lua_to_json(state, 1); out.ok = true; }
            }, &out.error_message);
            if (!called) exec.mark_error();
            return out;
        },
        &err);
    return lua_bind::push_mutation_status(L, ok, err);
}

#include "generated/idl_ipc_lua_bind.generated.hpp"

namespace lua_bind {

void register_ipc(ILuaBindingRegistrar& reg) {
    idl_register_ipc(reg);
}

} // namespace lua_bind

} // namespace ark::runtime
