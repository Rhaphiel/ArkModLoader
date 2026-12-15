#include "ipc_service/ipc_jsonrpc.hpp"

#include <algorithm>
#include <cctype>
#include <utility>
#include <vector>

#include "host/script_debug_port.hpp"
#include "ipc_service/ipc_bridge_service.hpp"

namespace ark::runtime {

namespace {

using namespace ark::core::json;

constexpr std::string_view kProtectedSystemModId = "ark.mod_manager";

bool is_developer_tool(std::string_view method) noexcept {
    return method == "dev.sync" || method == "ui.dump_tree" || method == "ui.hit_test" ||
           method == "ui.highlight_node" || method == "events.trace_snapshot";
}

bool is_reserved_builtin_namespace(std::string_view method) noexcept {
    return method.starts_with("ark.") || method.starts_with("dap.") || method.starts_with("rpc.") ||
           is_developer_tool(method);
}

bool constant_time_equals(std::string_view a, std::string_view b) noexcept {
    if (a.empty() || a.size() != b.size()) return false;
    unsigned char diff = 0;
    for (size_t i = 0; i < a.size(); ++i) {
        diff |= static_cast<unsigned char>(a[i]) ^ static_cast<unsigned char>(b[i]);
    }
    return diff == 0;
}

std::string normalize_scope_source(std::string_view raw) {
    std::string out(raw);
    if (!out.empty() && out.front() == '@') out.erase(out.begin());
    for (char& c : out) {
        if (c == '\\') c = '/';
    }
    return out;
}

bool has_parent_traversal(std::string_view norm) noexcept {
    size_t pos = 0;
    while (pos <= norm.size()) {
        const size_t slash = norm.find('/', pos);
        const std::string_view seg = (slash == std::string_view::npos)
                                         ? norm.substr(pos)
                                         : norm.substr(pos, slash - pos);
        if (seg == "..") return true;
        if (slash == std::string_view::npos) break;
        pos = slash + 1;
    }
    return false;
}

std::string canonical_scoped_source(std::string_view source,
                                    const std::unordered_set<std::string>& scopes) {
    const std::string norm = normalize_scope_source(source);
    if (norm.empty() || has_parent_traversal(norm)) return {};
    for (const auto& mod_id : scopes) {
        if (mod_id.empty() || mod_id == kProtectedSystemModId) continue;
        if (norm == mod_id || norm.starts_with(mod_id + "/")) return norm;
    }
    std::string canonical;
    for (const auto& mod_id : scopes) {
        if (mod_id.empty() || mod_id == kProtectedSystemModId) continue;
        const std::string needle = "/" + mod_id + "/";
        const auto position = norm.find(needle);
        if (position == std::string::npos && !norm.ends_with("/" + mod_id)) continue;
        if (!canonical.empty()) return {};
        canonical = position == std::string::npos ? mod_id : norm.substr(position + 1);
    }
    return canonical;
}

bool stop_event_in_scope(const ScriptDebugStopEvent& ev,
                         const std::unordered_set<std::string>& scopes) {
    if (!ev.mod_id.empty()) {
        return ev.mod_id != kProtectedSystemModId && scopes.count(ev.mod_id) > 0;
    }
    return !canonical_scoped_source(ev.source, scopes).empty();
}

bool is_valid_method_name(std::string_view method) noexcept {
    if (method.empty() || method.size() > 128) return false;
    for (unsigned char c : method) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                        (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-' || c == '/' || c == ':';
        if (!ok) return false;
    }
    return true;
}

std::string serialize_result_response(const JsonVal& id, JsonVal result) {
    JsonObject obj;
    obj.emplace_back("jsonrpc", JsonVal{std::string("2.0")});
    obj.emplace_back("id", id);
    obj.emplace_back("result", std::move(result));
    return serialize(JsonVal{std::move(obj)});
}

std::string serialize_error_response(const JsonVal& id, int code, std::string message) {
    JsonObject err;
    err.emplace_back("code", JsonVal{static_cast<double>(code)});
    err.emplace_back("message", JsonVal{std::move(message)});

    JsonObject obj;
    obj.emplace_back("jsonrpc", JsonVal{std::string("2.0")});
    obj.emplace_back("id", id);
    obj.emplace_back("error", JsonVal{std::move(err)});
    return serialize(JsonVal{std::move(obj)});
}

bool looks_like_jsonrpc_frame(std::string_view payload) noexcept {
    size_t i = 0;
    while (i < payload.size() && std::isspace(static_cast<unsigned char>(payload[i]))) ++i;
    if (i >= payload.size() || payload[i] != '{') return false;
    return payload.find("\"jsonrpc\"") != std::string_view::npos;
}

} // namespace

IpcJsonRpcRouter::~IpcJsonRpcRouter() {
    bind_script_host(nullptr, nullptr);
}

void IpcJsonRpcRouter::bind_script_host(IScriptDebugPort* host, IpcBridgeService* bridge) {
    IScriptDebugPort* prev_host = nullptr;
    {
        std::lock_guard lock(mutex_);
        prev_host = script_host_;
        script_host_ = host;
        bridge_ = bridge;
    }
    if (prev_host && prev_host != host) {
        prev_host->set_debug_stop_callback({});
    }
    if (host && bridge) {
        host->set_debug_stop_callback([this, bridge](const ScriptDebugStopEvent& ev) {
            const auto targets = clients_authorized_for_dap_mod(ev.mod_id);
            if (targets.empty()) return;
            JsonObject params;
            params.emplace_back("reason", JsonVal{ev.reason});
            params.emplace_back("threadId", JsonVal{1.0});
            params.emplace_back("stop_seq", JsonVal{static_cast<double>(ev.stop_seq)});
            params.emplace_back("mod_id", JsonVal{ev.mod_id});
            params.emplace_back("source", JsonVal{ev.source});
            params.emplace_back("line", JsonVal{static_cast<double>(ev.line)});
            params.emplace_back("frameCount", JsonVal{static_cast<double>(ev.frames.size())});
            params.emplace_back("localCount", JsonVal{static_cast<double>(ev.locals.size())});
            const std::string wire = build_notification("dap.stopped", JsonVal{std::move(params)});
            for (const uint64_t cid : targets) {
                (void)bridge->send_to_client(cid, wire);
            }
        });
    }
}

void IpcJsonRpcRouter::set_session_token(std::string token) {
    std::lock_guard lock(mutex_);
    session_token_ = std::move(token);
    authenticated_clients_.clear();
}

std::string IpcJsonRpcRouter::session_token() const {
    std::lock_guard lock(mutex_);
    return session_token_;
}

void IpcJsonRpcRouter::set_developer_mode(bool enabled) {
    IScriptDebugPort* host_to_clear = nullptr;
    {
        std::lock_guard lock(mutex_);
        developer_mode_enabled_ = enabled;
        if (!enabled) {
            host_to_clear = script_host_;
        }
    }
    if (host_to_clear) {
        host_to_clear->clear_debug_breakpoints();
        host_to_clear->clear_debug_stop();
    }
}

bool IpcJsonRpcRouter::is_developer_mode() const {
    std::lock_guard lock(mutex_);
    return developer_mode_enabled_;
}

void IpcJsonRpcRouter::set_allowed_dev_mod_scopes(std::vector<std::string> mod_ids) {
    std::lock_guard lock(mutex_);
    allowed_dev_mod_scopes_.clear();
    for (auto& id : mod_ids) {
        if (!id.empty() && id != kProtectedSystemModId) {
            allowed_dev_mod_scopes_.insert(std::move(id));
        }
    }
    for (auto& [cid, sess] : authenticated_clients_) {
        for (auto it = sess.mod_scopes.begin(); it != sess.mod_scopes.end();) {
            if (allowed_dev_mod_scopes_.count(*it) == 0) it = sess.mod_scopes.erase(it);
            else ++it;
        }
    }
}

void IpcJsonRpcRouter::authorize_dev_mod_scope(std::string mod_id) {
    if (mod_id.empty() || mod_id == kProtectedSystemModId) return;
    std::lock_guard lock(mutex_);
    allowed_dev_mod_scopes_.insert(std::move(mod_id));
}

std::vector<std::string> IpcJsonRpcRouter::allowed_dev_mod_scopes() const {
    std::lock_guard lock(mutex_);
    std::vector<std::string> out(allowed_dev_mod_scopes_.begin(), allowed_dev_mod_scopes_.end());
    std::sort(out.begin(), out.end());
    return out;
}

void IpcJsonRpcRouter::revoke_client_session(uint64_t client_id) {
    std::lock_guard lock(mutex_);
    authenticated_clients_.erase(client_id);
}

void IpcJsonRpcRouter::clear_client_sessions() {
    std::lock_guard lock(mutex_);
    authenticated_clients_.clear();
}

bool IpcJsonRpcRouter::is_client_authenticated(uint64_t client_id) const {
    std::lock_guard lock(mutex_);
    return authenticated_clients_.find(client_id) != authenticated_clients_.end();
}

size_t IpcJsonRpcRouter::authenticated_client_count() const {
    std::lock_guard lock(mutex_);
    return authenticated_clients_.size();
}

std::vector<uint64_t> IpcJsonRpcRouter::authenticated_client_ids() const {
    std::lock_guard lock(mutex_);
    std::vector<uint64_t> out;
    out.reserve(authenticated_clients_.size());
    for (const auto& [cid, _] : authenticated_clients_) {
        out.push_back(cid);
    }
    return out;
}

std::vector<uint64_t> IpcJsonRpcRouter::clients_authorized_for_dap_mod(std::string_view mod_id) const {
    std::lock_guard lock(mutex_);
    std::vector<uint64_t> out;
    if (!developer_mode_enabled_ || mod_id.empty() || mod_id == kProtectedSystemModId) {
        return out;
    }
    const std::string key(mod_id);
    for (const auto& [cid, sess] : authenticated_clients_) {
        if (sess.mod_scopes.count(key) > 0) {
            out.push_back(cid);
        }
    }
    return out;
}

bool IpcJsonRpcRouter::register_custom_method(std::string mod_id,
                                              std::string method,
                                              CustomRpcHandler handler,
                                              std::string* out_error) {
    if (!is_valid_method_name(method)) {
        if (out_error) *out_error = "Invalid JSON-RPC method name";
        return false;
    }
    if (is_reserved_builtin_namespace(method)) {
        if (out_error) *out_error = "Method namespace 'ark.*', 'dap.*', and 'rpc.*' are reserved";
        return false;
    }
    if (!handler) {
        if (out_error) *out_error = "Missing RPC handler";
        return false;
    }
    std::lock_guard lock(mutex_);
    if (auto it = custom_methods_.find(method);
        it != custom_methods_.end() && it->second.owner_mod_id != mod_id) {
        if (out_error) *out_error = "RPC method already owned by another mod: " + it->second.owner_mod_id;
        return false;
    }
    custom_methods_[std::move(method)] = CustomEntry{std::move(mod_id), std::move(handler)};
    return true;
}

bool IpcJsonRpcRouter::unregister_custom_method(std::string_view method,
                                                std::string_view requester_mod_id) {
    std::lock_guard lock(mutex_);
    auto it = custom_methods_.find(std::string(method));
    if (it == custom_methods_.end()) return false;
    if (!requester_mod_id.empty() && it->second.owner_mod_id != requester_mod_id) return false;
    custom_methods_.erase(it);
    return true;
}

void IpcJsonRpcRouter::clear_custom_methods_for_mod(std::string_view mod_id) {
    if (mod_id.empty()) return;
    std::lock_guard lock(mutex_);
    for (auto it = custom_methods_.begin(); it != custom_methods_.end();) {
        if (it->second.owner_mod_id == mod_id) it = custom_methods_.erase(it);
        else ++it;
    }
}

std::string IpcJsonRpcRouter::build_notification(std::string_view method, JsonVal params) {
    JsonObject obj;
    obj.emplace_back("jsonrpc", JsonVal{std::string("2.0")});
    obj.emplace_back("method", JsonVal{std::string(method)});
    obj.emplace_back("params", std::move(params));
    return serialize(JsonVal{std::move(obj)});
}

bool IpcJsonRpcRouter::try_handle_message(const IpcInboundMessage& msg, IpcBridgeService& bridge) {
    if (!looks_like_jsonrpc_frame(msg.payload)) {
        return false;
    }
    const std::string reply = process_request_json(msg.client_id, msg.payload, &bridge);
    if (!reply.empty()) {
        (void)bridge.send_to_client(msg.client_id, reply);
    }
    return true;
}

std::string IpcJsonRpcRouter::process_request_json(uint64_t client_id,
                                                   std::string_view payload,
                                                   const IpcBridgeService* bridge) {
    std::string parse_err;
    auto parsed = parse(payload, &parse_err);
    if (!parsed.has_value()) {
        return serialize_error_response(JsonVal{nullptr}, kErrParseError,
                                        "Parse error: " + parse_err);
    }
    const JsonVal& root = *parsed;
    if (!root.is_obj()) {
        return serialize_error_response(JsonVal{nullptr}, kErrInvalidRequest,
                                        "Invalid Request: root must be a JSON object");
    }

    const JsonVal* id_field = root.find("id");
    const bool is_notification = (id_field == nullptr);
    const JsonVal id_val = id_field ? *id_field : JsonVal{nullptr};

    const JsonVal* ver_field = root.find("jsonrpc");
    if (!ver_field || !ver_field->is_str() || ver_field->as_str() != "2.0") {
        return is_notification ? std::string{}
                               : serialize_error_response(id_val, kErrInvalidRequest,
                                                          "Invalid Request: jsonrpc must be \"2.0\"");
    }

    const JsonVal* method_field = root.find("method");
    if (!method_field || !method_field->is_str() || method_field->as_str().empty()) {
        return is_notification ? std::string{}
                               : serialize_error_response(id_val, kErrInvalidRequest,
                                                          "Invalid Request: missing method string");
    }
    const std::string method = method_field->as_str();
    const JsonVal params = root.find("params") ? *root.find("params") : JsonVal{JsonObject{}};

    // 1. Check built-in protocol v1 methods (`ark.*`, `dap.*`) and custom mod RPCs.
    //    Every JSON-RPC method other than `ark.handshake` requires an authenticated session!
    RpcCallResult call_res;
    if (method != "ark.handshake" && !is_client_authenticated(client_id)) {
        call_res.ok = false;
        call_res.error_code = kErrUnauthorized;
        call_res.error_message =
            "Unauthorized: call ark.handshake with the session pairing token first";
    } else if (method.starts_with("ark.") || method.starts_with("dap.") || is_developer_tool(method)) {
        call_res = dispatch_builtin(client_id, method, params, bridge);
    } else {
        CustomRpcHandler handler;
        std::string owner_mod_id;
        bool scope_allowed = true;
        {
            std::lock_guard lock(mutex_);
            auto it = custom_methods_.find(method);
            if (it != custom_methods_.end()) {
                owner_mod_id = it->second.owner_mod_id;
                handler = it->second.handler;
                if (!owner_mod_id.empty()) {
                    const auto sit = authenticated_clients_.find(client_id);
                    if (sit == authenticated_clients_.end() ||
                        sit->second.mod_scopes.count(owner_mod_id) == 0u) {
                        scope_allowed = false;
                    }
                }
            }
        }
        if (handler) {
            if (!scope_allowed) {
                call_res.ok = false;
                call_res.error_code = kErrForbidden;
                call_res.error_message =
                    "Forbidden: client mod_scope does not authorize custom RPC owned by '" + owner_mod_id + "'";
            } else {
                call_res = handler(client_id, params);
            }
        } else {
            call_res.ok = false;
            call_res.error_code = kErrMethodNotFound;
            call_res.error_message = "Method not found: " + method;
        }
    }

    if (is_notification) {
        return {};
    }
    if (call_res.ok) {
        return serialize_result_response(id_val, std::move(call_res.result));
    }
    return serialize_error_response(id_val, call_res.error_code, std::move(call_res.error_message));
}

void IpcJsonRpcRouter::bind_developer_tools(DeveloperRpcHandler handler) {
    std::lock_guard lock(mutex_);
    developer_tools_ = std::move(handler);
}

IpcJsonRpcRouter::RpcCallResult IpcJsonRpcRouter::dispatch_builtin(uint64_t client_id,
                                                                   std::string_view method,
                                                                   const JsonVal& params,
                                                                   const IpcBridgeService* bridge) {
    RpcCallResult res;
    IScriptDebugPort* host = nullptr;
    bool dev_mode = false;
    std::unordered_set<std::string> session_scopes;
    {
        std::lock_guard lock(mutex_);
        host = script_host_;
        dev_mode = developer_mode_enabled_;
        if (auto it = authenticated_clients_.find(client_id); it != authenticated_clients_.end()) {
            session_scopes = it->second.mod_scopes;
        }
    }

    if (method == "ark.handshake") {
        std::string requested_ver = "1.0";
        if (const auto* v = params.find("protocol_version"); v && v->is_str() && !v->as_str().empty()) {
            requested_ver = v->as_str();
        }
        if (requested_ver != "1.0" && requested_ver != "1") {
            res.ok = false;
            res.error_code = kErrUnsupportedVersion;
            res.error_message = "Unsupported protocol_version '" + requested_ver +
                                "' (supported: 1.0)";
            return res;
        }

        const auto* tok_v = params.find("token");
        const std::string presented_token = (tok_v && tok_v->is_str()) ? tok_v->as_str() : std::string{};
        std::string client_name = "unknown";
        if (const auto* cn = params.find("client_name"); cn && cn->is_str() && !cn->as_str().empty()) {
            client_name = cn->as_str();
        }

        std::vector<std::string> requested_scopes;
        bool has_explicit_scope = false;
        if (const auto* sc = params.find("mod_scope")) {
            has_explicit_scope = true;
            if (sc->is_str() && !sc->as_str().empty()) {
                requested_scopes.push_back(sc->as_str());
            } else if (sc->is_arr()) {
                for (const auto& item : *sc->as_arr()) {
                    if (item.is_str() && !item.as_str().empty()) {
                        requested_scopes.push_back(item.as_str());
                    }
                }
            } else {
                res.ok = false;
                res.error_code = kErrInvalidParams;
                res.error_message = "ark.handshake param 'mod_scope' must be a string or string array";
                return res;
            }
        } else if (const auto* mid = params.find("mod_id"); mid && mid->is_str() && !mid->as_str().empty()) {
            has_explicit_scope = true;
            requested_scopes.push_back(mid->as_str());
        }

        std::vector<std::string> granted_sorted;
        {
            std::lock_guard lock(mutex_);
            if (session_token_.empty() || !constant_time_equals(presented_token, session_token_)) {
                res.ok = false;
                res.error_code = kErrUnauthorized;
                res.error_message =
                    "Unauthorized: valid session pairing token required in ark.handshake";
                return res;
            }

            std::unordered_set<std::string> granted;
            if (has_explicit_scope) {
                for (const auto& req_mod : requested_scopes) {
                    if (req_mod == kProtectedSystemModId ||
                        allowed_dev_mod_scopes_.count(req_mod) == 0) {
                        res.ok = false;
                        res.error_code = kErrForbidden;
                        res.error_message =
                            "Forbidden: requested mod_scope '" + req_mod +
                            "' is not authorized for IPC pairing";
                        return res;
                    }
                    granted.insert(req_mod);
                }
            } else {
                granted = allowed_dev_mod_scopes_;
            }

            granted_sorted.assign(granted.begin(), granted.end());
            std::sort(granted_sorted.begin(), granted_sorted.end());
            authenticated_clients_[client_id] = ClientSession{std::move(client_name), std::move(granted)};
            dev_mode = developer_mode_enabled_;
        }

        JsonArray supported;
        supported.emplace_back(JsonVal{std::string("1.0")});

        JsonArray scopes_arr;
        scopes_arr.reserve(granted_sorted.size());
        for (const auto& s : granted_sorted) {
            scopes_arr.emplace_back(JsonVal{s});
        }

        JsonObject caps;
        caps.emplace_back("repl", JsonVal{host != nullptr && dev_mode});
        caps.emplace_back("dap", JsonVal{host != nullptr && dev_mode});
        caps.emplace_back("metrics", JsonVal{host != nullptr});
        caps.emplace_back("custom_rpc", JsonVal{true});
        caps.emplace_back("pairing_auth", JsonVal{true});

        JsonObject out;
        out.emplace_back("protocol", JsonVal{std::string("ark-ipc/1.0")});
        out.emplace_back("protocol_version", JsonVal{std::string(kProtocolVersion)});
        out.emplace_back("supported_versions", JsonVal{std::move(supported)});
        out.emplace_back("authenticated", JsonVal{true});
        out.emplace_back("developer_mode", JsonVal{dev_mode});
        out.emplace_back("allowed_mod_scopes", JsonVal{std::move(scopes_arr)});
        out.emplace_back("capabilities", JsonVal{std::move(caps)});
        out.emplace_back("loader_version", JsonVal{host ? host->loader_version() : std::string{}});
        out.emplace_back("build_id", JsonVal{host ? host->build_id() : std::string{}});
        out.emplace_back("port", JsonVal{static_cast<double>(bridge ? bridge->bound_port() : 0)});
        res.result = JsonVal{std::move(out)};
        return res;
    }

    if (method == "ark.ping") {
        JsonObject out;
        out.emplace_back("pong", JsonVal{true});
        out.emplace_back("protocol_version", JsonVal{std::string(kProtocolVersion)});
        out.emplace_back("port", JsonVal{static_cast<double>(bridge ? bridge->bound_port() : 0)});
        res.result = JsonVal{std::move(out)};
        return res;
    }

    if (is_developer_tool(method)) {
        const auto* value = params.find("mod_id");
        const std::string mod_id = value ? value->as_str() : std::string{};
        if (!dev_mode || mod_id == kProtectedSystemModId || mod_id == "ark.repl" ||
            !session_scopes.contains(mod_id)) {
            return {false, JsonVal{nullptr}, kErrForbidden, "Developer tool requires a paired Mod scope"};
        }
        DeveloperRpcHandler handler;
        {
            std::lock_guard lock(mutex_);
            handler = developer_tools_;
        }
        if (!handler) return {false, JsonVal{nullptr}, kErrInternalError, "Developer tools unavailable"};
        return handler(method, mod_id, params);
    }

    if (method == "ark.metrics") {
        if (!host) {
            res.ok = false;
            res.error_code = kErrScriptHostUnavailable;
            res.error_message = "script debug port unavailable";
            return res;
        }
        const auto metrics = host->list_mod_metrics();
        JsonArray mods_arr;
        mods_arr.reserve(metrics.size());
        for (const auto& m : metrics) {
            JsonObject mo;
            mo.emplace_back("mod_id", JsonVal{m.mod_id});
            mo.emplace_back("callback_count", JsonVal{static_cast<double>(m.callback_count)});
            mo.emplace_back("frame_callback_count", JsonVal{static_cast<double>(m.frame_callback_count)});
            mo.emplace_back("error_count", JsonVal{static_cast<double>(m.error_count)});
            mo.emplace_back("total_time_us", JsonVal{static_cast<double>(m.total_time_us)});
            mo.emplace_back("max_call_time_us", JsonVal{static_cast<double>(m.max_call_time_us)});
            mo.emplace_back("total_frame_time_us", JsonVal{static_cast<double>(m.total_frame_time_us)});
            mo.emplace_back("max_frame_time_us", JsonVal{static_cast<double>(m.max_frame_time_us)});
            mo.emplace_back("last_frame_time_us", JsonVal{static_cast<double>(m.last_frame_time_us)});
            mo.emplace_back("frame_budget_overruns", JsonVal{static_cast<double>(m.frame_budget_overruns)});
            mo.emplace_back("last_frame_time_ms", JsonVal{m.last_frame_time_ms});
            mo.emplace_back("avg_frame_time_ms", JsonVal{m.avg_frame_time_ms});
            mo.emplace_back("total_alloc_bytes", JsonVal{static_cast<double>(m.total_alloc_bytes)});
            mo.emplace_back("net_alloc_bytes", JsonVal{static_cast<double>(m.net_alloc_bytes)});
            mo.emplace_back("last_phase", JsonVal{m.last_phase});
            mods_arr.emplace_back(JsonVal{std::move(mo)});
        }
        JsonObject out;
        out.emplace_back("vm_memory_bytes", JsonVal{static_cast<double>(host->vm_memory_bytes())});
        out.emplace_back("vm_peak_memory_bytes", JsonVal{static_cast<double>(host->vm_peak_memory_bytes())});
        out.emplace_back("mods", JsonVal{std::move(mods_arr)});
        res.result = JsonVal{std::move(out)};
        return res;
    }

    if (method == "ark.eval") {
        if (!dev_mode) {
            res.ok = false;
            res.error_code = kErrForbidden;
            res.error_message =
                "Forbidden: IPC developer mode is disabled (enable developer mode to use ark.eval)";
            return res;
        }
        if (!host) {
            res.ok = false;
            res.error_code = kErrScriptHostUnavailable;
            res.error_message = "script debug port unavailable";
            return res;
        }
        const auto* code_v = params.find("code");
        if (!code_v || !code_v->is_str()) {
            res.ok = false;
            res.error_code = kErrInvalidParams;
            res.error_message = "ark.eval requires string param 'code'";
            return res;
        }
        std::string mod_id = params.find("mod_id") ? params.find("mod_id")->as_str("ark.repl") : "ark.repl";
        if (mod_id.empty()) mod_id = "ark.repl";
        if (mod_id == kProtectedSystemModId || session_scopes.count(mod_id) == 0) {
            res.ok = false;
            res.error_code = kErrForbidden;
            res.error_message =
                "Forbidden: mod_id '" + mod_id + "' is outside the paired IPC mod scope";
            return res;
        }
        const bool try_expr = params.find("expression") ? params.find("expression")->as_bool(true) : true;
        const auto ev = host->eval_repl(mod_id, code_v->as_str(), try_expr);
        if (!ev.ok) {
            res.ok = false;
            res.error_code = kErrEvalFailed;
            res.error_message = ev.error;
            return res;
        }
        JsonObject out;
        out.emplace_back("ok", JsonVal{true});
        out.emplace_back("mod_id", JsonVal{mod_id});
        out.emplace_back("result", JsonVal{ev.result});
        out.emplace_back("type", JsonVal{ev.result_type});
        res.result = JsonVal{std::move(out)};
        return res;
    }

    // All dap.* methods require explicit IPC developer mode!
    if (method.starts_with("dap.") && !dev_mode) {
        res.ok = false;
        res.error_code = kErrForbidden;
        res.error_message =
            "Forbidden: IPC developer mode is disabled (enable developer mode to use dap.*)";
        return res;
    }

    if (method == "dap.initialize") {
        JsonObject out;
        out.emplace_back("protocol_version", JsonVal{std::string(kProtocolVersion)});
        out.emplace_back("supportsConfigurationDoneRequest", JsonVal{true});
        out.emplace_back("supportsEvaluateForHovers", JsonVal{true});
        out.emplace_back("supportsSetVariable", JsonVal{false});
        out.emplace_back("supportsConditionalBreakpoints", JsonVal{false});
        out.emplace_back("supportsTerminateRequest", JsonVal{false});
        res.result = JsonVal{std::move(out)};
        return res;
    }

    if (method == "dap.setBreakpoints") {
        if (!host) {
            res.ok = false;
            res.error_code = kErrScriptHostUnavailable;
            res.error_message = "script debug port unavailable";
            return res;
        }
        std::string source;
        if (const auto* s = params.find("source")) {
            if (s->is_str()) {
                source = s->as_str();
            } else if (s->is_obj()) {
                if (const auto* p = s->find("path"); p && p->is_str() && !p->as_str().empty()) {
                    source = p->as_str();
                } else if (const auto* n = s->find("name"); n && n->is_str()) {
                    source = n->as_str();
                }
            }
        }
        if (source.empty()) {
            res.ok = false;
            res.error_code = kErrInvalidParams;
            res.error_message = "dap.setBreakpoints requires 'source'";
            return res;
        }
        const auto canonical = canonical_scoped_source(source, session_scopes);
        if (canonical.empty()) {
            res.ok = false;
            res.error_code = kErrForbidden;
            res.error_message =
                "Forbidden: breakpoint source '" + source + "' is outside the paired IPC mod scope";
            return res;
        }
        std::vector<int> lines;
        if (const auto* arr = params.find("lines"); arr && arr->is_arr()) {
            for (const auto& item : *arr->as_arr()) {
                if (item.is_num()) lines.push_back(static_cast<int>(item.as_int(0)));
            }
        } else if (const auto* bps = params.find("breakpoints"); bps && bps->is_arr()) {
            for (const auto& item : *bps->as_arr()) {
                if (item.is_obj()) {
                    if (const auto* ln = item.find("line"); ln && ln->is_num()) {
                        lines.push_back(static_cast<int>(ln->as_int(0)));
                    }
                }
            }
        }
        const auto verified = host->set_debug_breakpoints(canonical, lines);
        JsonArray bp_arr;
        bp_arr.reserve(verified.size());
        for (int ln : verified) {
            JsonObject b;
            b.emplace_back("verified", JsonVal{true});
            b.emplace_back("line", JsonVal{static_cast<double>(ln)});
            b.emplace_back("source", JsonVal{canonical});
            bp_arr.emplace_back(JsonVal{std::move(b)});
        }
        JsonObject out;
        out.emplace_back("breakpoints", JsonVal{std::move(bp_arr)});
        res.result = JsonVal{std::move(out)};
        return res;
    }

    if (method == "dap.clearBreakpoints") {
        if (!host) {
            res.ok = false;
            res.error_code = kErrScriptHostUnavailable;
            res.error_message = "script debug port unavailable";
            return res;
        }
        std::string source;
        if (const auto* s = params.find("source"); s && s->is_str()) {
            source = s->as_str();
        }
        const auto canonical = canonical_scoped_source(source, session_scopes);
        if (!source.empty() && canonical.empty()) {
            res.ok = false;
            res.error_code = kErrForbidden;
            res.error_message =
                "Forbidden: breakpoint source '" + source + "' is outside the paired IPC mod scope";
            return res;
        }
        if (!canonical.empty()) {
            host->clear_debug_breakpoints(canonical);
        } else {
            for (const auto& [key, _] : host->list_debug_breakpoints()) {
                if (canonical_scoped_source(key, session_scopes) == key) host->clear_debug_breakpoints(key);
            }
        }
        JsonObject out;
        out.emplace_back("cleared", JsonVal{true});
        res.result = JsonVal{std::move(out)};
        return res;
    }

    if (method == "dap.threads") {
        JsonObject t;
        t.emplace_back("id", JsonVal{1.0});
        t.emplace_back("name", JsonVal{std::string("Lua Main/GL VM")});
        JsonArray arr;
        arr.emplace_back(JsonVal{std::move(t)});
        JsonObject out;
        out.emplace_back("threads", JsonVal{std::move(arr)});
        res.result = JsonVal{std::move(out)};
        return res;
    }

    if (method == "dap.stackTrace") {
        if (!host) {
            res.ok = false;
            res.error_code = kErrScriptHostUnavailable;
            res.error_message = "script debug port unavailable";
            return res;
        }
        JsonArray frames_arr;
        const auto stop = host->last_debug_stop();
        if (stop.has_value() && stop_event_in_scope(*stop, session_scopes)) {
            for (const auto& f : stop->frames) {
                JsonObject src_obj;
                src_obj.emplace_back("name", JsonVal{f.source});
                src_obj.emplace_back("path", JsonVal{f.source});

                JsonObject fo;
                fo.emplace_back("id", JsonVal{static_cast<double>(f.level + 1)});
                fo.emplace_back("name", JsonVal{f.name});
                fo.emplace_back("source", JsonVal{std::move(src_obj)});
                fo.emplace_back("line", JsonVal{static_cast<double>(f.line)});
                fo.emplace_back("column", JsonVal{1.0});
                frames_arr.emplace_back(JsonVal{std::move(fo)});
            }
        }
        const size_t total = frames_arr.size();
        JsonObject out;
        out.emplace_back("stackFrames", JsonVal{std::move(frames_arr)});
        out.emplace_back("totalFrames", JsonVal{static_cast<double>(total)});
        res.result = JsonVal{std::move(out)};
        return res;
    }

    if (method == "dap.scopes") {
        JsonObject sc;
        sc.emplace_back("name", JsonVal{std::string("Locals")});
        sc.emplace_back("variablesReference", JsonVal{1.0});
        sc.emplace_back("expensive", JsonVal{false});
        JsonArray scopes;
        scopes.emplace_back(JsonVal{std::move(sc)});
        JsonObject out;
        out.emplace_back("scopes", JsonVal{std::move(scopes)});
        res.result = JsonVal{std::move(out)};
        return res;
    }

    if (method == "dap.variables") {
        if (!host) {
            res.ok = false;
            res.error_code = kErrScriptHostUnavailable;
            res.error_message = "script debug port unavailable";
            return res;
        }
        JsonArray vars_arr;
        const auto stop = host->last_debug_stop();
        if (stop.has_value() && stop_event_in_scope(*stop, session_scopes)) {
            for (const auto& v : stop->locals) {
                JsonObject vo;
                vo.emplace_back("name", JsonVal{v.name});
                vo.emplace_back("value", JsonVal{v.value});
                vo.emplace_back("type", JsonVal{v.type});
                vo.emplace_back("variablesReference", JsonVal{0.0});
                vars_arr.emplace_back(JsonVal{std::move(vo)});
            }
        }
        JsonObject out;
        out.emplace_back("variables", JsonVal{std::move(vars_arr)});
        res.result = JsonVal{std::move(out)};
        return res;
    }

    if (method == "dap.evaluate") {
        if (!host) {
            res.ok = false;
            res.error_code = kErrScriptHostUnavailable;
            res.error_message = "script debug port unavailable";
            return res;
        }
        const auto* expr_v = params.find("expression");
        if (!expr_v || !expr_v->is_str()) {
            res.ok = false;
            res.error_code = kErrInvalidParams;
            res.error_message = "dap.evaluate requires string param 'expression'";
            return res;
        }
        const auto stop = host->last_debug_stop();
        const bool stop_accessible = stop.has_value() && stop_event_in_scope(*stop, session_scopes);
        std::string target_mod = params.find("mod_id") ? params.find("mod_id")->as_str() : std::string{};
        if (target_mod.empty()) {
            if (stop_accessible && !stop->mod_id.empty()) {
                target_mod = stop->mod_id;
            } else {
                target_mod = "ark.repl";
            }
        }
        if (target_mod == kProtectedSystemModId || session_scopes.count(target_mod) == 0) {
            res.ok = false;
            res.error_code = kErrForbidden;
            res.error_message =
                "Forbidden: target mod '" + target_mod + "' is outside the paired IPC mod scope";
            return res;
        }
        // Fast-path lookup against captured stop frame locals only when the stop is inside scope!
        if (stop_accessible && (stop->mod_id.empty() || stop->mod_id == target_mod)) {
            const std::string expr_str = expr_v->as_str();
            for (const auto& lv : stop->locals) {
                if (lv.name == expr_str) {
                    JsonObject out;
                    out.emplace_back("result", JsonVal{lv.value});
                    out.emplace_back("type", JsonVal{lv.type});
                    out.emplace_back("variablesReference", JsonVal{0.0});
                    res.result = JsonVal{std::move(out)};
                    return res;
                }
            }
        }
        const auto ev = host->eval_repl(target_mod, expr_v->as_str(), true);
        if (!ev.ok) {
            res.ok = false;
            res.error_code = kErrEvalFailed;
            res.error_message = ev.error;
            return res;
        }
        JsonObject out;
        out.emplace_back("result", JsonVal{ev.result});
        out.emplace_back("type", JsonVal{ev.result_type});
        out.emplace_back("variablesReference", JsonVal{0.0});
        res.result = JsonVal{std::move(out)};
        return res;
    }

    if (method == "dap.continue") {
        if (host) {
            host->clear_debug_stop();
            host->request_debug_step(false);
        }
        JsonObject out;
        out.emplace_back("allThreadsContinued", JsonVal{true});
        res.result = JsonVal{std::move(out)};
        return res;
    }

    if (method == "dap.next" || method == "dap.stepIn") {
        if (host) {
            host->request_debug_step(true);
        }
        JsonObject out;
        out.emplace_back("stepped", JsonVal{true});
        res.result = JsonVal{std::move(out)};
        return res;
    }

    if (method == "dap.disconnect") {
        if (host) {
            for (const auto& [key, _] : host->list_debug_breakpoints()) {
                if (canonical_scoped_source(key, session_scopes) == key) host->clear_debug_breakpoints(key);
            }
            if (const auto stop = host->last_debug_stop(); stop && stop_event_in_scope(*stop, session_scopes)) {
                host->clear_debug_stop();
            }
        }
        JsonObject out;
        out.emplace_back("disconnected", JsonVal{true});
        res.result = JsonVal{std::move(out)};
        return res;
    }

    res.ok = false;
    res.error_code = kErrMethodNotFound;
    res.error_message = "Method not found: " + std::string(method);
    return res;
}

} // namespace ark::runtime
