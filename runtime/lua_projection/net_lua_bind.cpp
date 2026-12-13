#include "script_host/bindings/lua_bind_common.hpp"
#include "script_host/bindings/lua_bindings.hpp"

#include "net_service/net_service.hpp"

#include <string>

namespace ark::runtime {

static uint64_t submit_lua_net_download(NetService& svc,
                                        const std::string& mod_id,
                                        NetRequest&& req,
                                        std::string& error,
                                        NetService::ResponseCallback cb,
                                        NetService::ProgressCallback prog_cb) {
    if (req.download_path.empty()) {
        error = "download_path (or dest_path) is required for ark.net.download";
        return 0;
    }
    return svc.submit(mod_id, std::move(req), error, std::move(cb), std::move(prog_cb));
}

#include "generated/idl_net_lua_bind.generated.hpp"

namespace lua_bind {

void register_net(ILuaBindingRegistrar& reg) {
    idl_register_net(reg);
}

} // namespace lua_bind

} // namespace ark::runtime
