#include "net_service/net_service.hpp"
#include "net_service/net_service_internal.hpp"
#include "ark/core/http_host.hpp"
#include "host/generated/ark_net_api.generated.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>

#include "ark/core/fs_utf8.hpp"
#include "ark/core/signature_resolver.hpp"
#include "ark/core/trampoline_slot_pool.hpp"
#include "cocos312/game_string.hpp"
#include "data/atomic_document_store.hpp"
#include "game/targets.hpp"
#include "game/views.hpp"
#include "registry_service/registry_port.hpp"
#include "storage_service/mod_storage_port.hpp"

namespace ark::runtime {

using namespace net_detail;

namespace {

const char* http_method_name(int32_t req_type) noexcept {
    switch (req_type) {
        case 0: return "GET";
        case 1: return "POST";
        case 2: return "PUT";
        case 3: return "DELETE";
        default: return "UNKNOWN";
    }
}

void copy_cstr_buf(char* dst, size_t cap, std::string_view src) noexcept {
    if (!dst || cap == 0) return;
    const size_t n = std::min(src.size(), cap - 1);
    if (n > 0) std::memcpy(dst, src.data(), n);
    dst[n] = '\0';
}

} // namespace

NetService::NetService(std::string_view config_file,
                       Transport transport,
                       MainThreadDispatcher* main_thread)
    : transport_(std::move(transport)),
      main_thread_(main_thread),
      alive_(std::make_shared<std::atomic<bool>>(true)) {
    init_exported_api_table();
    std::optional<ArkNetworkMode> desired_mode;
    if (!config_file.empty()) {
        const auto doc = data::load_versioned_document(
            core::path_from_utf8(config_file), "net_endpoints", /*current_schema_version=*/1);
        if (doc.ok() && doc.payload.is_obj()) {
            if (const auto* nm = doc.payload.find("network_mode"); nm && nm->is_str()) {
                if (auto parsed = parse_network_mode(nm->as_str())) desired_mode = *parsed;
            }
            if (const auto* cs = doc.payload.find("community_server"); cs && cs->is_obj()) {
                CommunityServerProfile prof;
                if (const auto* v = cs->find("id")) prof.id = v->as_str();
                if (const auto* v = cs->find("name")) prof.name = v->as_str();
                if (prof.name.empty()) prof.name = prof.id;
                if (const auto* v = cs->find("api_origin")) prof.api_origin = v->as_str();
                if (const auto* v = cs->find("auth_origin")) prof.auth_origin = v->as_str();
                if (const auto* v = cs->find("from_api_origin"); v && v->is_str() && !v->as_str().empty()) {
                    prof.from_api_origin = v->as_str();
                }
                if (const auto* v = cs->find("from_auth_origin"); v && v->is_str() && !v->as_str().empty()) {
                    prof.from_auth_origin = v->as_str();
                }
                if (const auto* v = cs->find("allow_mod_endpoints")) prof.allow_mod_endpoints = v->as_bool(false);
                if (const auto* v = cs->find("allow_custom_song_scores")) prof.allow_custom_song_scores = v->as_bool(false);
                if (const auto* v = cs->find("allow_modified_gameplay_scores")) prof.allow_modified_gameplay_scores = v->as_bool(false);
                if (const auto* v = cs->find("allow_cloud_sync_custom_songs")) prof.allow_cloud_sync_custom_songs = v->as_bool(false);
                if (!prof.id.empty() && !prof.api_origin.empty()) {
                    std::string err;
                    (void)configure_community_server("__user_config__", std::move(prof), false, err);
                }
            }
            if (const auto* routes = doc.payload.find("backend_routes"); routes && routes->is_obj()) {
                for (const auto& [name, origin] : *routes->as_obj()) {
                    if (origin.is_str()) {
                        std::string err;
                        (void)register_backend_route("__user_config__", name, origin.as_str(), err);
                    }
                }
            }
            if (transport_) {
                if (const auto* eps = doc.payload.find("endpoints"); eps && eps->is_arr()) {
                    for (const auto& item : *eps->as_arr()) {
                        if (!item.is_obj() || endpoints_.size() >= 128) break;
                        const auto* mod_v = item.find("mod_id");
                        const auto* name_v = item.find("name");
                        const auto* url_v = item.find("base_url");
                        if (!mod_v || !name_v || !url_v || !mod_v->is_str() || !name_v->is_str() || !url_v->is_str()) continue;
                        const std::string m = mod_v->as_str();
                        const std::string n = name_v->as_str();
                        const std::string u = url_v->as_str();
                        if (!is_valid_storage_mod_id(m) || !is_valid_registry_local_name(n) ||
                            !is_valid_base_url(u)) continue;
                        endpoints_.try_emplace({m, n}, normalize_prefix(u));
                    }
                }
            }
        } else if (doc.status == data::DocumentLoadStatus::LegacyFormat) {
            std::ifstream config{std::string(config_file)};
            std::string line;
            while (std::getline(config, line)) {
                if (line.size() > 4096) continue;
                if (const size_t hash = line.find('#'); hash != std::string::npos) {
                    line.resize(hash);
                }
                std::istringstream fields(line);
                std::string first;
                if (!(fields >> first)) continue;

                if (first == "network_mode") {
                    std::string mode_tok, extra;
                    if ((fields >> mode_tok) && !(fields >> extra)) {
                        if (auto parsed = parse_network_mode(mode_tok)) {
                            desired_mode = *parsed;
                        }
                    }
                    continue;
                }
                if (first == "community_server") {
                    std::string id, api_origin, auth_origin, extra;
                    if ((fields >> id >> api_origin) &&
                        (!(fields >> auth_origin) || !(fields >> extra))) {
                        CommunityServerProfile prof;
                        prof.id = std::move(id);
                        prof.name = prof.id;
                        prof.api_origin = std::move(api_origin);
                        prof.auth_origin = std::move(auth_origin);
                        std::string err;
                        (void)configure_community_server("__user_config__", std::move(prof), false, err);
                    }
                    continue;
                }
                if (first == "community_policy") {
                    std::string key, val, extra;
                    if ((fields >> key >> val) && !(fields >> extra)) {
                        const bool flag = (val == "1" || val == "true" || val == "on");
                        std::lock_guard lock(mutex_);
                        if (community_profile_) {
                            if (key == "allow_mod_endpoints") community_profile_->allow_mod_endpoints = flag;
                            else if (key == "allow_custom_song_scores") community_profile_->allow_custom_song_scores = flag;
                            else if (key == "allow_modified_gameplay_scores") community_profile_->allow_modified_gameplay_scores = flag;
                            else if (key == "allow_cloud_sync_custom_songs") community_profile_->allow_cloud_sync_custom_songs = flag;
                        }
                    }
                    continue;
                }

                std::string second, third, extra;
                if (!(fields >> second >> third) || (fields >> extra)) continue;
                if (first == "backend_route") {
                    std::string err;
                    (void)register_backend_route("__user_config__", second, third, err);
                    continue;
                }
                if (!transport_ || endpoints_.size() >= 128) continue;
                if (!is_valid_storage_mod_id(first) || !is_valid_registry_local_name(second) ||
                    !is_valid_base_url(third)) continue;
                endpoints_.try_emplace({std::move(first), std::move(second)}, normalize_prefix(third));
            }
        }
    }
    if (desired_mode) {
        std::string err;
        (void)set_network_mode(*desired_mode, err);
    }
    if (transport_ && (!endpoints_.empty() || network_mode_.load(std::memory_order_acquire) == ARK_NET_MODE_COMMUNITY)) {
        std::lock_guard lock(mutex_);
        ensure_worker_started_locked();
    }
}

NetService::~NetService() {
    alive_->store(false, std::memory_order_release);
    unexport_from_mod_bus();
    uninstall_native_observer();
    {
        std::lock_guard lock(mutex_);
        stopping_ = true;
        for (auto& [_, pend] : pending_) {
            (void)cancel_pending_locked(pend);
        }
    }
    wake_.notify_one();
    if (worker_.joinable()) worker_.join();
}

void NetService::bind_main_thread(MainThreadDispatcher* main_thread) noexcept {
    main_thread_.store(main_thread, std::memory_order_release);
}

void NetService::set_game_version(std::string_view game_version) {
    const auto major = parse_major_game_version(game_version);
    if (!major) return;
    if (*major >= 7u) {
        set_default_official_origins(
            std::string(CommunityServerProfile::kDefaultOfficialApiOriginV4),
            std::string(CommunityServerProfile::kDefaultOfficialAuthOriginV2));
    } else {
        set_default_official_origins(
            std::string(CommunityServerProfile::kDefaultOfficialApiOrigin),
            std::string(CommunityServerProfile::kDefaultOfficialAuthOrigin));
    }
}

void NetService::configure_from_binding_profile(const core::BindingProfile& profile) {
    if (profile.network_environment && !profile.network_environment->empty()) {
        const auto& env = *profile.network_environment;
        if (!env.official_api_origin.empty() || !env.official_auth_origin.empty()) {
            set_default_official_origins(env.official_api_origin, env.official_auth_origin);
        } else if (!profile.game_version.empty()) {
            set_game_version(profile.game_version);
        }
        set_official_api_path_prefix(env.official_api_path_prefix);
        return;
    }
    set_official_api_path_prefix({});
    if (!profile.game_version.empty()) {
        set_game_version(profile.game_version);
    }
}

void NetService::set_official_api_path_prefix(std::string path_prefix) {
    std::lock_guard lock(mutex_);
    official_api_path_prefix_ = normalize_api_path_prefix(path_prefix);
}

void NetService::set_default_official_origins(std::string api_origin, std::string auth_origin) {
    std::lock_guard lock(mutex_);
    if (!api_origin.empty() && is_valid_base_url(api_origin)) {
        default_official_api_origin_ = normalize_prefix(api_origin);
    }
    if (!auth_origin.empty() && is_valid_base_url(auth_origin)) {
        default_official_auth_origin_ = normalize_prefix(auth_origin);
    }
    if (community_profile_) {
        if (community_uses_default_api_) community_profile_->from_api_origin = default_official_api_origin_;
        if (community_uses_default_auth_) community_profile_->from_auth_origin = default_official_auth_origin_;
        sync_community_routes_locked();
    }
}

void NetService::set_allowed_download_roots(std::vector<std::string> roots) {
    std::lock_guard lock(mutex_);
    allowed_download_roots_ = std::move(roots);
}

void NetService::ensure_worker_started_locked() {
    if (transport_ && !stopping_ && !worker_.joinable()) {
        worker_ = std::thread(&NetService::worker_loop, this);
    }
}


void NetService::set_network_mode_changed_callback(NetworkModeChangedCallback cb) {
    ArkNetworkMode cur_mode = ARK_NET_MODE_OFFICIAL;
    std::optional<CommunityServerProfile> cur_prof;
    NetworkModeChangedCallback notify_cb;
    {
        std::lock_guard lock(mutex_);
        network_mode_cb_ = std::move(cb);
        notify_cb = network_mode_cb_;
        cur_mode = network_mode_.load(std::memory_order_acquire);
        cur_prof = community_profile_;
    }
    if (notify_cb) {
        notify_cb(cur_mode, cur_prof);
    }
}

void NetService::set_server_environment_changed_callback(ServerEnvironmentChangedCallback cb) {
    bool is_off = true;
    ArkNetworkMode cur_mode = ARK_NET_MODE_OFFICIAL;
    std::string cur_url;
    ServerEnvironmentChangedCallback notify_cb;
    {
        std::lock_guard lock(mutex_);
        server_env_cb_ = std::move(cb);
        notify_cb = server_env_cb_;
        is_off = server_is_official_.load(std::memory_order_acquire);
        cur_mode = network_mode_.load(std::memory_order_acquire);
        cur_url = connected_server_url_;
    }
    if (notify_cb) {
        notify_cb(is_off, cur_mode, cur_url);
    }
}


ArkNetworkMode NetService::network_mode() const noexcept {
    return network_mode_.load(std::memory_order_acquire);
}

std::optional<CommunityServerProfile> NetService::community_server_profile() const {
    std::lock_guard lock(mutex_);
    return community_profile_;
}

NetServerInfo NetService::server_info() const {
    std::lock_guard lock(mutex_);
    NetServerInfo out{};
    out.mode = network_mode_.load(std::memory_order_acquire);
    out.is_official = server_is_official_.load(std::memory_order_acquire);
    out.has_community_profile = community_profile_.has_value();
    out.connected_url = connected_server_url_;
    return out;
}

bool NetService::is_official_server() const noexcept {
    return server_is_official_.load(std::memory_order_acquire);
}

std::string NetService::connected_server_url() const {
    std::lock_guard lock(mutex_);
    return connected_server_url_;
}


std::string_view NetService::network_mode_name(ArkNetworkMode mode) noexcept {
    switch (mode) {
        case ARK_NET_MODE_OFFICIAL:  return "official";
        case ARK_NET_MODE_COMMUNITY: return "community";
        case ARK_NET_MODE_OFFLINE:   return "offline";
        default:                     return "official";
    }
}

std::optional<ArkNetworkMode> NetService::parse_network_mode(std::string_view name) noexcept {
    if (name == "official")  return ARK_NET_MODE_OFFICIAL;
    if (name == "community") return ARK_NET_MODE_COMMUNITY;
    if (name == "offline")   return ARK_NET_MODE_OFFLINE;
    return std::nullopt;
}


void NetService::set_sandbox_mode(ArkSandboxMode mode) {
    std::lock_guard lock(mutex_);
    if (mode_ == mode) return;
    mode_ = mode;
    if (mode == ARK_SANDBOX_STANDARD &&
        network_mode_.load(std::memory_order_acquire) != ARK_NET_MODE_OFFLINE) {
        for (auto& [_, pend] : pending_) {
            if (!pend.routed) (void)cancel_pending_locked(pend);
        }
        std::erase_if(pending_, [](const auto& entry) { return !entry.second.routed; });
    }
}


void NetService::init_exported_api_table() {
    auto c_get_mode = []() -> ArkNetworkMode {
        auto* self = core::ServiceInstanceSlot<NetService>::get();
        return self ? self->network_mode() : ARK_NET_MODE_OFFICIAL;
    };
    auto c_set_mode = [](const char* owner_mod_id, ArkNetworkMode mode, char* err_buf, size_t err_cap) -> bool {
        auto* self = core::ServiceInstanceSlot<NetService>::get();
        if (!self) {
            copy_cstr_buf(err_buf, err_cap, "NetService unavailable");
            return false;
        }
        if (!owner_mod_id || !*owner_mod_id) {
            copy_cstr_buf(err_buf, err_cap, "owner_mod_id required");
            return false;
        }
        std::string err;
        const bool ok = self->set_network_mode(mode, err);
        if (!ok) copy_cstr_buf(err_buf, err_cap, err);
        return ok;
    };
    auto c_get_server_info = [](ArkNetServerInfo* out_info) -> bool {
        auto* self = core::ServiceInstanceSlot<NetService>::get();
        if (!self || !out_info) return false;
        const auto info = self->server_info();
        std::memset(out_info, 0, sizeof(*out_info));
        out_info->mode = info.mode;
        out_info->is_official = info.is_official ? 1u : 0u;
        out_info->has_community_profile = info.has_community_profile ? 1u : 0u;
        copy_cstr_buf(out_info->connected_url, sizeof(out_info->connected_url), info.connected_url);
        return true;
    };
    auto c_is_official_url = [](const char* url) -> bool {
        return url && NetService::is_official_url(url);
    };
    auto c_configure_community = [](const char* owner_mod_id, const ArkNetCommunityProfile* profile,
                                    bool activate, char* err_buf, size_t err_cap) -> bool {
        auto* self = core::ServiceInstanceSlot<NetService>::get();
        if (!self || !profile || !owner_mod_id) {
            copy_cstr_buf(err_buf, err_cap, "Invalid arguments or NetService unavailable");
            return false;
        }
        CommunityServerProfile p{};
        p.id = std::string(profile->id, strnlen(profile->id, sizeof(profile->id)));
        p.name = std::string(profile->name, strnlen(profile->name, sizeof(profile->name)));
        p.api_origin = std::string(profile->api_origin, strnlen(profile->api_origin, sizeof(profile->api_origin)));
        p.auth_origin = std::string(profile->auth_origin, strnlen(profile->auth_origin, sizeof(profile->auth_origin)));
        if (profile->from_api_origin[0] != '\0') {
            p.from_api_origin = std::string(profile->from_api_origin,
                                            strnlen(profile->from_api_origin, sizeof(profile->from_api_origin)));
        }
        if (profile->from_auth_origin[0] != '\0') {
            p.from_auth_origin = std::string(profile->from_auth_origin,
                                             strnlen(profile->from_auth_origin, sizeof(profile->from_auth_origin)));
        }
        p.allow_mod_endpoints = profile->allow_mod_endpoints != 0;
        p.allow_custom_song_scores = profile->allow_custom_song_scores != 0;
        p.allow_modified_gameplay_scores = profile->allow_modified_gameplay_scores != 0;
        p.allow_cloud_sync_custom_songs = profile->allow_cloud_sync_custom_songs != 0;
        std::string err;
        const bool ok = self->configure_community_server(owner_mod_id, std::move(p), activate, err);
        if (!ok) copy_cstr_buf(err_buf, err_cap, err);
        return ok;
    };
    auto c_get_community = [](ArkNetCommunityProfile* out_profile) -> bool {
        auto* self = core::ServiceInstanceSlot<NetService>::get();
        if (!self || !out_profile) return false;
        const auto prof = self->community_server_profile();
        if (!prof) return false;
        std::memset(out_profile, 0, sizeof(*out_profile));
        copy_cstr_buf(out_profile->id, sizeof(out_profile->id), prof->id);
        copy_cstr_buf(out_profile->name, sizeof(out_profile->name), prof->name);
        copy_cstr_buf(out_profile->api_origin, sizeof(out_profile->api_origin), prof->api_origin);
        copy_cstr_buf(out_profile->auth_origin, sizeof(out_profile->auth_origin), prof->auth_origin);
        copy_cstr_buf(out_profile->from_api_origin, sizeof(out_profile->from_api_origin), prof->from_api_origin);
        copy_cstr_buf(out_profile->from_auth_origin, sizeof(out_profile->from_auth_origin), prof->from_auth_origin);
        out_profile->allow_mod_endpoints = prof->allow_mod_endpoints ? 1u : 0u;
        out_profile->allow_custom_song_scores = prof->allow_custom_song_scores ? 1u : 0u;
        out_profile->allow_modified_gameplay_scores = prof->allow_modified_gameplay_scores ? 1u : 0u;
        out_profile->allow_cloud_sync_custom_songs = prof->allow_cloud_sync_custom_songs ? 1u : 0u;
        return true;
    };
    auto c_clear_community = [](const char* owner_mod_id) -> bool {
        auto* self = core::ServiceInstanceSlot<NetService>::get();
        return self && self->clear_community_server(owner_mod_id ? owner_mod_id : "");
    };
    auto c_register_route = [](const char* owner_mod_id, const char* from_prefix, const char* to_prefix,
                               char* err_buf, size_t err_cap) -> bool {
        auto* self = core::ServiceInstanceSlot<NetService>::get();
        if (!self || !owner_mod_id || !from_prefix || !to_prefix) {
            copy_cstr_buf(err_buf, err_cap, "Invalid arguments or NetService unavailable");
            return false;
        }
        std::string err;
        const bool ok = self->register_backend_route(owner_mod_id, from_prefix, to_prefix, err);
        if (!ok) copy_cstr_buf(err_buf, err_cap, err);
        return ok;
    };
    auto c_clear_routes = [](const char* owner_mod_id) -> size_t {
        auto* self = core::ServiceInstanceSlot<NetService>::get();
        return (self && owner_mod_id) ? self->clear_backend_routes(owner_mod_id) : 0u;
    };
    auto c_request = [](const char* owner_mod_id, const ArkNetRequestSpec* spec,
                        ArkNetResponseCallback on_complete, ArkNetProgressCallback on_progress,
                        void* user_data, char* err_buf, size_t err_cap) -> uint64_t {
        auto* self = core::ServiceInstanceSlot<NetService>::get();
        if (!self || !owner_mod_id || !spec) {
            copy_cstr_buf(err_buf, err_cap, "Invalid arguments or NetService unavailable");
            return 0;
        }
        NetRequest req{};
        if (spec->endpoint) req.endpoint = spec->endpoint;
        if (spec->url) req.url = spec->url;
        req.method = (spec->method && *spec->method) ? std::string(spec->method) : std::string("GET");
        if (spec->path) req.path = spec->path;
        if (spec->body && spec->body_len > 0) req.body.assign(spec->body, spec->body_len);
        if (spec->headers && spec->header_count > 0) {
            const uint32_t cnt = std::min<uint32_t>(spec->header_count, static_cast<uint32_t>(kMaxHeaders));
            req.headers.reserve(cnt);
            for (uint32_t i = 0; i < cnt; ++i) {
                if (spec->headers[i].name && spec->headers[i].value) {
                    req.headers.emplace_back(spec->headers[i].name, spec->headers[i].value);
                }
            }
        }
        if (spec->connect_timeout_ms > 0) req.connect_timeout_ms = spec->connect_timeout_ms;
        if (spec->read_timeout_ms > 0) req.read_timeout_ms = spec->read_timeout_ms;
        if (spec->total_timeout_ms > 0) req.total_timeout_ms = spec->total_timeout_ms;
        if (spec->max_body_bytes > 0) req.max_body_bytes = spec->max_body_bytes;
        req.follow_redirects = (spec->follow_redirects != 0);
        if (spec->max_redirects > 0) req.max_redirects = spec->max_redirects;
        if (spec->download_path) req.download_path = spec->download_path;
        if (spec->expected_sha256) req.expected_sha256 = spec->expected_sha256;

        ResponseCallback resp_cb;
        if (on_complete) {
            resp_cb = [on_complete, user_data](uint64_t req_id, const NetResponse& resp) {
                std::vector<ArkNetHeader> c_headers;
                c_headers.reserve(resp.headers.size());
                for (const auto& [k, v] : resp.headers) {
                    c_headers.push_back(ArkNetHeader{k.c_str(), v.c_str()});
                }
                ArkNetResponseView view{};
                view.request_id = req_id;
                view.status = resp.status;
                view.header_count = static_cast<uint32_t>(c_headers.size());
                view.body = resp.body.data();
                view.body_len = resp.body.size();
                view.error = resp.error.empty() ? nullptr : resp.error.c_str();
                view.final_url = resp.final_url.empty() ? nullptr : resp.final_url.c_str();
                view.downloaded_path = resp.downloaded_path.empty() ? nullptr : resp.downloaded_path.c_str();
                view.sha256 = resp.sha256.empty() ? nullptr : resp.sha256.c_str();
                view.bytes_received = resp.bytes_received;
                view.headers = c_headers.empty() ? nullptr : c_headers.data();
                on_complete(&view, user_data);
            };
        }
        ProgressCallback prog_cb;
        if (on_progress) {
            prog_cb = [on_progress, user_data](uint64_t req_id, uint64_t rx, int64_t total) {
                on_progress(req_id, rx, total, user_data);
            };
        }

        std::string err;
        const uint64_t id = self->submit(owner_mod_id, std::move(req), err, std::move(resp_cb), std::move(prog_cb));
        if (id == 0) copy_cstr_buf(err_buf, err_cap, err);
        return id;
    };
    auto c_cancel = [](const char* owner_mod_id, uint64_t request_id) -> bool {
        auto* self = core::ServiceInstanceSlot<NetService>::get();
        return self && self->cancel_request(owner_mod_id ? owner_mod_id : "", request_id);
    };
    auto c_unregister = [](const char* owner_mod_id) -> void {
        auto* self = core::ServiceInstanceSlot<NetService>::get();
        if (self && owner_mod_id) self->unregister_mod(owner_mod_id);
    };

    exported_api_ = idl::make_ArkNetAPI(
        c_get_mode, c_set_mode, c_get_server_info, c_is_official_url,
        c_configure_community, c_get_community, c_clear_community,
        c_register_route, c_clear_routes, c_request, c_cancel, c_unregister);
}

bool NetService::export_to_mod_bus(core::ModBus& mod_bus) {
    active_slot_guard_.bind(this);
    mod_bus_ = &mod_bus;
    return idl::export_api(mod_bus, exported_api_);
}

void NetService::unexport_from_mod_bus() {
    if (mod_bus_) {
        idl::unexport_api(*mod_bus_, exported_api_);
        mod_bus_ = nullptr;
    }
    active_slot_guard_.reset();
}

struct NetService::DetourSlots {
    struct ProcessResponseTag {
        using Service = NetService;
        static void invoke(NetService* self, ProcessResponseFn orig,
                           void* client, void* response, char* error_buf) {
            if (!orig) return;
            const auto start = std::chrono::steady_clock::now();
            orig(client, response, error_buf);
            const auto elapsed = std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - start);
            if (self) self->record_native_response(response, elapsed.count());
        }
    };

    struct SendTag {
        using Service = NetService;
        static void invoke(NetService* self, SendFn orig, void* client, void* request) {
            if (self) self->rewrite_native_request_url(request);
            if (orig) orig(client, request);
        }
    };

    using ProcessResponsePool = core::TrampolineSlotPool<ProcessResponseTag, void(void*, void*, char*), 8>;
    using SendPool            = core::TrampolineSlotPool<SendTag, void(void*, void*), 8>;

    ProcessResponsePool::Lease process_response;
    SendPool::Lease send;
};

bool NetService::install_native_observer(const core::IBinaryImage& image,
                                         core::NativeHookRegistry& registry,
                                         core::ILogger* logger) {
    if (registry_hook_handle_ != 0) return true;
    bindings_.set_from_image(image);
    if (!registry.is_inline_hooking_available()) {
        return false;
    }

    auto slots = std::make_unique<DetourSlots>();
    slots->process_response = DetourSlots::ProcessResponsePool::acquire(this);
    if (!slots->process_response) {
        return false;
    }

    ArkHookResult res{};
    if (!registry.hook_inline_verified("ark:net_service",
                                       bindings::HttpClientSignatures::kProcessResponse,
                                       slots->process_response.fn_ptr(),
                                       100, &res, slots->process_response.next_slot_sink())) {
        if (logger) {
            logger->log(ARK_LOG_WARN, "NetService",
                        "Failed to install chained read-only HttpClient::processResponse observer");
        }
        return false;
    }

    registry_ = &registry;
    registry_hook_handle_ = res.handle;
    next_process_response_.store(res.next_fn_slot, std::memory_order_release);

    slots->send = DetourSlots::SendPool::acquire(this);
    if (slots->send) {
        ArkHookResult send_res{};
        if (registry.hook_inline_verified("ark:net_service",
                                          bindings::HttpClientSignatures::kSend,
                                          slots->send.fn_ptr(),
                                          kSendRouterHookPriority, &send_res, slots->send.next_slot_sink())) {
            send_registry_hook_handle_ = send_res.handle;
            next_send_.store(send_res.next_fn_slot, std::memory_order_release);
        } else {
            slots->send.release();
        }
    }

    slots_ = std::move(slots);

    if (logger) {
        logger->log(ARK_LOG_INFO, "NetService",
                    "Installed chained HttpClient::processResponse observer" +
                        std::string(has_native_router() ? " + HttpClient::send community router" : ""));
    }
    return true;
}

void NetService::uninstall_native_observer() {
    if (send_registry_hook_handle_ != 0 && registry_) {
        registry_->unhook(send_registry_hook_handle_, "ark:net_service");
    }
    if (registry_hook_handle_ != 0 && registry_) {
        registry_->unhook(registry_hook_handle_, "ark:net_service");
    }
    send_registry_hook_handle_ = 0;
    registry_hook_handle_ = 0;
    registry_ = nullptr;
    next_send_.store(nullptr, std::memory_order_release);
    next_process_response_.store(nullptr, std::memory_order_release);
    slots_.reset();
}

bool NetService::has_native_observer() const noexcept {
    return registry_hook_handle_ != 0 &&
           next_process_response_.load(std::memory_order_acquire) != nullptr;
}

bool NetService::has_native_router() const noexcept {
    return send_registry_hook_handle_ != 0 &&
           next_send_.load(std::memory_order_acquire) != nullptr;
}

std::vector<NativeHttpDiagnostic> NetService::native_diagnostics() const {
    std::lock_guard lock(mutex_);
    return {native_diagnostics_.begin(), native_diagnostics_.end()};
}

void NetService::record_native_response(void* response, double elapsed_ms) {
    if (!response) return;
    const bindings::HttpResponseView resp(response, bindings_.get());
    const auto req = resp.request();
    const bool succeed = resp.succeed();
    const int64_t status_code = resp.response_code();

    std::string method = "UNKNOWN";
    std::string redacted_url;
    std::string raw_url;
    if (req) {
        method = http_method_name(req.request_type());
        if (auto url_sv = req.url_view(); url_sv && !url_sv->empty()) {
            raw_url = std::string(*url_sv);
            redacted_url = redact_url(*url_sv);
        }
    }

    if (!raw_url.empty()) {
        observe_connected_server_url(raw_url);
    }

    std::lock_guard lock(mutex_);
    if (native_diagnostics_.size() >= kMaxNativeDiagnostics) {
        native_diagnostics_.pop_front();
    }
    native_diagnostics_.push_back(NativeHttpDiagnostic{
        next_native_id_++,
        std::move(method),
        std::move(redacted_url),
        static_cast<int32_t>(std::clamp<int64_t>(status_code, -1, 9999)),
        succeed,
        elapsed_ms,
    });
}

void NetService::rewrite_native_request_url(void* request) {
    if (!request) return;
    const bindings::HttpRequestView req(request, bindings_.get());
    auto url_sv = req.url_view();
    if (!url_sv || url_sv->empty()) return;

    std::string final_url(*url_sv);
    if (auto* assign_fn = bindings::GameStdStringBridge::bound_assign_fn()) {
        const auto rewritten = rewrite_url_if_routed(*url_sv);
        if (rewritten && !rewritten->empty() && rewritten->size() <= 4096) {
            if (auto* url_str = req.url_ptr()) {
                assign_fn(url_str, rewritten->data(), rewritten->size());
                final_url = *rewritten;
            }
        }
    }
    observe_connected_server_url(final_url);
}

} // namespace ark::runtime
