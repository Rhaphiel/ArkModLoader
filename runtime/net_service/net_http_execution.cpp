#include "net_service/net_service.hpp"
#include "net_service/net_service_internal.hpp"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>

#include "ark/core/crypto.hpp"
#include "ark/core/fs_utf8.hpp"
#include "registry_service/registry_port.hpp"
#include "storage_service/mod_storage_port.hpp"

namespace ark::runtime {

using namespace net_detail;

namespace {

constexpr size_t kMaxRequests = 64;
constexpr size_t kMaxRequestsPerMod = 16;
constexpr size_t kMaxMocksPerMod = 16;
constexpr size_t kMaxDiagnosticsPerMod = 64;
constexpr size_t kMaxHeaderBytes = 8192;

bool valid_headers(const std::vector<std::pair<std::string, std::string>>& headers) noexcept {
    if (headers.size() > kMaxHeaders) return false;
    for (const auto& [k, v] : headers) {
        if (k.empty() || k.size() > 256 || v.size() > kMaxHeaderBytes) return false;
        for (unsigned char c : k) {
            if (c <= 0x20u || c >= 0x7Fu || c == ':') return false;
        }
        for (unsigned char c : v) {
            if (c == '\r' || c == '\n' || c == '\0') return false;
        }
    }
    return true;
}

bool valid_request(const NetRequest& request) noexcept {
    if (!is_supported_method(request.method)) return false;
    if (request.body.size() > NetService::kMaxBodyBytes) return false;
    if ((request.method == "GET" || request.method == "HEAD") && !request.body.empty()) return false;
    if (!valid_headers(request.headers)) return false;
    if (!request.url.empty()) {
        return NetService::is_valid_dynamic_url(request.url) && !NetService::is_official_url(request.url);
    }
    return is_valid_registry_local_name(request.endpoint) && valid_path(request.path, true);
}


bool is_path_inside_root(const std::filesystem::path& target, const std::filesystem::path& root) {
    std::error_code ec;
    const auto canon_root = std::filesystem::weakly_canonical(root, ec);
    if (ec || canon_root.empty()) return false;
    const auto canon_target = std::filesystem::weakly_canonical(target, ec);
    if (ec || canon_target.empty()) return false;
    const std::string r = core::path_to_generic_utf8(canon_root);
    const std::string t = core::path_to_generic_utf8(canon_target);
    return t.size() > r.size() + 1 &&
           t.compare(0, r.size(), r) == 0 &&
           t[r.size()] == '/';
}


} // namespace

bool NetService::validate_download_path_locked(std::string_view path, std::string& error) const {
    if (path.empty()) return true;
    if (path.size() > 1024) {
        error = "download_path too long";
        return false;
    }
    for (unsigned char c : path) {
        if (c < 0x20u) {
            error = "download_path contains control characters";
            return false;
        }
    }
    const std::filesystem::path p = core::path_from_utf8(path);
    for (const auto& part : p) {
        if (part == "..") {
            error = "download_path must not contain '..' traversal";
            return false;
        }
    }
    if (!allowed_download_roots_.empty()) {
        bool inside_any = false;
        for (const auto& root : allowed_download_roots_) {
            if (is_path_inside_root(p, core::path_from_utf8(root))) {
                inside_any = true;
                break;
            }
        }
        if (!inside_any) {
            error = "download_path must reside inside an allowed mod data or cache directory";
            return false;
        }
    }
    return true;
}

bool NetService::register_mock(std::string_view owner, NetRequest request, NetResponse response,
                               std::string& error) {
    if (!is_valid_storage_mod_id(owner) || !valid_request(request) ||
        response.status < 200 || response.status > 599 || response.body.size() > kMaxBodyBytes) {
        error = "invalid mock endpoint, path, method, status or response body";
        return false;
    }
    const std::string mod_id(owner);
    const std::string mock_ep = request.url.empty() ? request.endpoint : std::string("__url__");
    const std::string mock_path = request.url.empty() ? request.path : request.url;
    const MockKey key{mod_id, mock_ep, request.method, mock_path};
    std::lock_guard lock(mutex_);
    if (!mocks_.contains(key) &&
        std::count_if(mocks_.begin(), mocks_.end(), [&mod_id](const auto& entry) {
            return std::get<0>(entry.first) == mod_id;
        }) >= static_cast<std::ptrdiff_t>(kMaxMocksPerMod)) {
        error = "mock limit reached";
        return false;
    }
    response.error.clear();
    mocks_.insert_or_assign(key, std::move(response));
    return true;
}

uint64_t NetService::submit(std::string_view owner,
                            NetRequest request,
                            std::string& error,
                            ResponseCallback on_complete,
                            ProgressCallback on_progress) {
    if (!is_valid_storage_mod_id(owner) || !valid_request(request)) {
        error = "invalid endpoint, url, method, headers, path or request body";
        return 0;
    }
    auto* dispatcher = main_thread_.load(std::memory_order_acquire);
    if ((on_complete || on_progress) && !dispatcher) {
        error = "MainThreadDispatcher is required for async network callbacks";
        return 0;
    }
    MainThreadDispatcher::CompletionSlot completion_slot;
    if (on_complete) {
        completion_slot = dispatcher->reserve_completion();
        if (!completion_slot) {
            error = "Network completion capacity reached";
            return 0;
        }
    }
    const std::string mod_id(owner);
    const bool is_dynamic_url = !request.url.empty();
    const std::string mock_ep = is_dynamic_url ? std::string("__url__") : request.endpoint;
    const std::string mock_path = is_dynamic_url ? request.url : request.path;
    if (!request.cancel_flag) {
        request.cancel_flag = std::make_shared<std::atomic<bool>>(false);
    }

    uint64_t id = 0;
    {
        std::lock_guard lock(mutex_);
        if (!validate_download_path_locked(request.download_path, error)) {
            return 0;
        }
        // Delivered and dispatcher-cancelled callbacks release their payload outside this service.
        std::erase_if(pending_, [](const auto& entry) {
            return entry.second.completion_task != 0 && entry.second.delivery.expired();
        });
        if (pending_.size() >= kMaxRequests ||
            std::count_if(pending_.begin(), pending_.end(), [&mod_id](const auto& entry) {
                return entry.second.owner == mod_id;
            }) >= static_cast<std::ptrdiff_t>(kMaxRequestsPerMod)) {
            error = "network request limit reached";
            return 0;
        }

        auto enqueue_live = [&](std::string target_url) -> uint64_t {
            if (!transport_) {
                error = "network transport is unavailable";
                return 0;
            }
            if (is_official_url(target_url)) {
                error = "mod HTTP requests must NEVER target official lowiro.com hosts";
                return 0;
            }
            ensure_worker_started_locked();
            const uint64_t req_id = next_id_++;
            auto cancel = request.cancel_flag;
            pending_.emplace(req_id, Pending{mod_id, true, std::nullopt, std::move(on_complete),
                                            std::move(cancel), std::move(completion_slot), {}});
            jobs_.push_back({req_id, mod_id, std::move(target_url), std::move(request), std::move(on_progress)});
            wake_.notify_one();
            return req_id;
        };

        auto dispatch_mock = [&](const char* missing_msg) -> uint64_t {
            const auto mock = mocks_.find({mod_id, mock_ep, request.method, mock_path});
            if (mock == mocks_.end()) {
                error = missing_msg;
                return 0;
            }
            const uint64_t req_id = next_id_++;
            pending_.emplace(req_id, Pending{mod_id, false, std::nullopt, std::move(on_complete),
                                            request.cancel_flag, std::move(completion_slot), {}});
            complete_locked(req_id, request, mock->second, 0.0, true);
            return req_id;
        };

        const auto net_mode = network_mode_.load(std::memory_order_acquire);
        if (net_mode == ARK_NET_MODE_OFFLINE) {
            id = dispatch_mock("network mode is offline; only registered mock responses are available");
            if (id == 0) return 0;
        } else if (net_mode == ARK_NET_MODE_COMMUNITY) {
            const bool allow_live = !community_profile_.has_value() || community_profile_->allow_mod_endpoints;
            std::string target_url;
            if (allow_live) {
                if (is_dynamic_url) {
                    target_url = request.url;
                } else if (const auto ep = endpoints_.find({mod_id, request.endpoint}); ep != endpoints_.end()) {
                    if (!is_official_url(ep->second)) target_url = ep->second + request.path;
                } else if (request.endpoint == "community" && community_profile_) {
                    target_url = community_profile_->api_origin + request.path;
                }
            }
            if (!target_url.empty() && transport_) {
                return enqueue_live(std::move(target_url));
            }
            if (mode_ == ARK_SANDBOX_OFFLINE) {
                id = dispatch_mock("community endpoint is unavailable or absent from the user configuration");
            }
            if (id == 0) {
                if (error.empty()) {
                    error = transport_
                                ? "community endpoint is unavailable or absent from the user configuration"
                                : "network transport is unavailable for community mode request";
                }
                return 0;
            }
        } else {
            if (is_dynamic_url) {
                return enqueue_live(request.url);
            }
            const auto endpoint = endpoints_.find({mod_id, request.endpoint});
            if (endpoint == endpoints_.end()) {
                error = "endpoint is unavailable or absent from the user configuration";
                return 0;
            }
            return enqueue_live(endpoint->second + request.path);
        }
    }
    return id;
}

bool NetService::cancel_request(std::string_view owner, uint64_t id) {
    if (id == 0) return false;
    std::lock_guard lock(mutex_);
    const auto it = pending_.find(id);
    if (it == pending_.end() || (!owner.empty() && it->second.owner != owner)) {
        return false;
    }
    const bool cancelled = cancel_pending_locked(it->second);
    std::erase_if(jobs_, [id](const Job& j) { return j.id == id; });
    pending_.erase(it);
    return cancelled;
}

bool NetService::cancel_pending_locked(Pending& pending) {
    if (pending.cancel_flag) pending.cancel_flag->store(true, std::memory_order_release);
    if (pending.completion_task == 0) return true;
    auto* dispatcher = main_thread_.load(std::memory_order_acquire);
    return dispatcher && dispatcher->cancel(pending.completion_task);
}

std::optional<NetResponse> NetService::take_response(std::string_view owner, uint64_t id, std::string& state) {
    std::lock_guard lock(mutex_);
    const auto found = pending_.find(id);
    if (found == pending_.end() || found->second.owner != owner || found->second.completion_task != 0) {
        state = "unknown_request";
        return std::nullopt;
    }
    if (!found->second.response) {
        state = "pending";
        return std::nullopt;
    }
    auto response = std::move(found->second.response);
    pending_.erase(found);
    return response;
}

std::vector<NetDiagnostic> NetService::diagnostics(std::string_view owner) const {
    std::lock_guard lock(mutex_);
    const auto found = diagnostics_.find(std::string(owner));
    if (found == diagnostics_.end()) return {};
    return {found->second.begin(), found->second.end()};
}

void NetService::unregister_mod(std::string_view owner) {
    NetworkModeChangedCallback cb;
    ServerEnvironmentChangedCallback env_cb;
    bool notify_mode = false;
    ArkNetworkMode next_mode = ARK_NET_MODE_OFFICIAL;
    bool next_official = true;
    std::string next_url;
    {
        std::lock_guard lock(mutex_);
        for (auto& [_, pend] : pending_) {
            if (pend.owner == owner) (void)cancel_pending_locked(pend);
        }
        std::erase_if(pending_, [owner](const auto& entry) { return entry.second.owner == owner; });
        std::erase_if(jobs_, [this](const auto& job) { return !pending_.contains(job.id); });
        std::erase_if(mocks_, [owner](const auto& entry) { return std::get<0>(entry.first) == owner; });
        std::erase_if(backend_routes_, [owner](const auto& r) { return r.owner == owner; });
        if (community_profile_.has_value() && community_profile_owner_ == owner) {
            community_profile_.reset();
            community_profile_owner_.clear();
            if (community_mode_lock_owner_ == owner) {
                community_mode_locked_ = false;
                community_mode_lock_owner_.clear();
            }
            community_uses_default_api_ = true;
            community_uses_default_auth_ = true;
            if (network_mode_.load(std::memory_order_acquire) == ARK_NET_MODE_COMMUNITY) {
                network_mode_.store(ARK_NET_MODE_OFFICIAL, std::memory_order_release);
            }
            auto_detected_community_ = false;
            server_is_official_.store(true, std::memory_order_release);
            connected_server_url_.clear();
            sync_community_routes_locked();
            next_mode = network_mode_.load(std::memory_order_acquire);
            next_official = server_is_official_.load(std::memory_order_acquire);
            next_url = connected_server_url_;
            cb = network_mode_cb_;
            env_cb = server_env_cb_;
            notify_mode = true;
        } else {
            has_backend_routes_.store(!backend_routes_.empty(), std::memory_order_release);
        }
        diagnostics_.erase(std::string(owner));
    }
    if (notify_mode) {
        if (cb) cb(next_mode, std::nullopt);
        if (env_cb) env_cb(next_official, next_mode, next_url);
    }
}


void NetService::complete_locked(
    uint64_t id, const NetRequest& request, NetResponse response, double elapsed_ms, bool mocked) {
    if (stopping_) return;
    const auto pending = pending_.find(id);
    if (pending == pending_.end()) return;
    auto& events = diagnostics_[pending->second.owner];
    if (events.size() == kMaxDiagnosticsPerMod) events.pop_front();
    const std::string diag_ep = request.url.empty() ? request.endpoint : std::string("url");
    const std::string diag_path = request.url.empty()
                                      ? request.path.substr(0, request.path.find('?'))
                                      : redact_url(request.url);
    events.push_back({id, diag_ep, request.method, diag_path, response.status, elapsed_ms, mocked});
    auto* mt = main_thread_.load(std::memory_order_acquire);
    if (!mt || !pending->second.on_complete) {
        pending->second.response = std::move(response);
        return;
    }
    auto delivery = std::make_shared<CompletedDispatch>(CompletedDispatch{
        std::move(pending->second.on_complete), std::move(response)});
    pending->second.delivery = delivery;
    pending->second.completion_task = mt->post_completion(
        std::move(pending->second.completion_slot),
        [alive = alive_, id, delivery = std::move(delivery)]() {
            if (alive->load(std::memory_order_acquire)) {
                delivery->callback(id, delivery->response);
            }
        },
        pending->second.owner);
    if (pending->second.completion_task == 0) pending_.erase(pending);
}

void NetService::dispatch_progress_to_main_thread(uint64_t id,
                                                  std::string owner,
                                                  ProgressCallback cb,
                                                  std::shared_ptr<std::atomic<bool>> cancel_flag,
                                                  uint64_t bytes_received,
                                                  int64_t total_bytes) {
    auto* mt = main_thread_.load(std::memory_order_acquire);
    if (!mt || !cb || !alive_->load(std::memory_order_acquire)) return;
    auto alive = alive_;
    (void)mt->post(
        [alive = std::move(alive), cb = std::move(cb), cancel_flag = std::move(cancel_flag),
         id, bytes_received, total_bytes]() {
            if (!alive->load(std::memory_order_acquire) ||
                (cancel_flag && cancel_flag->load(std::memory_order_acquire))) return;
            cb(id, bytes_received, total_bytes);
        },
        owner);
}

void NetService::worker_loop() {
    for (;;) {
        Job job;
        {
            std::unique_lock lock(mutex_);
            wake_.wait(lock, [this] { return stopping_ || !jobs_.empty(); });
            if (stopping_) return;
            job = std::move(jobs_.front());
            jobs_.pop_front();
        }
        const auto start = std::chrono::steady_clock::now();
        NetResponse response;
        if (job.request.cancel_flag && job.request.cancel_flag->load(std::memory_order_acquire)) {
            response.error = "HTTP request cancelled";
        } else {
            if (job.on_progress) {
                auto cb_copy = job.on_progress;
                auto owner_copy = job.owner;
                const uint64_t req_id = job.id;
                job.request.on_progress = [this, req_id, owner_copy = std::move(owner_copy),
                                           cancel_flag = job.request.cancel_flag,
                                           cb_copy = std::move(cb_copy)](uint64_t rx, int64_t total) {
                    dispatch_progress_to_main_thread(req_id, owner_copy, cb_copy, cancel_flag, rx, total);
                };
            }
            const bool stream_to_disk = !job.request.download_path.empty();
            if (stream_to_disk) {
                job.request.max_body_bytes = download_limit(job.request.max_body_bytes);
            }
            try {
                response = transport_(job.target_url, job.request);
            } catch (...) {
                response.error = "network transport failed";
            }

            // Fallback disk finalization when a host/mock transport returned body bytes in memory
            // for a download_path request (Android transport streams directly and sets downloaded_path).
            if (stream_to_disk && response.downloaded_path.empty() &&
                response.body.size() > job.request.max_body_bytes && response.error.empty() &&
                response.status >= 200 && response.status < 300) {
                response.error = "HTTP download exceeds size limit";
                response.body.clear();
            }
            if (stream_to_disk && response.downloaded_path.empty() &&
                response.error.empty() && response.status >= 200 && response.status < 300) {
                const std::filesystem::path dst_path = core::path_from_utf8(job.request.download_path);
                const std::filesystem::path tmp_path = core::path_from_utf8(job.request.download_path + ".ark_tmp");
                std::error_code ec;
                if (dst_path.has_parent_path()) {
                    std::filesystem::create_directories(dst_path.parent_path(), ec);
                }
                const std::string sha = core::crypto::sha256_hex(response.body.data(), response.body.size());
                if (!job.request.expected_sha256.empty() &&
                    !equals_ascii_ci(sha, job.request.expected_sha256)) {
                    response.error = "Downloaded file SHA-256 verification failed";
                    response.body.clear();
                } else {
                    std::ofstream ofs(tmp_path, std::ios::binary | std::ios::trunc);
                    if (!ofs.is_open()) {
                        response.error = "Failed to open temporary download file";
                    } else {
                        ofs.write(response.body.data(), static_cast<std::streamsize>(response.body.size()));
                        ofs.flush();
                        const bool ok = ofs.good();
                        ofs.close();
                        if (!ok) {
                            std::filesystem::remove(tmp_path, ec);
                            response.error = "Failed writing downloaded file";
                        } else {
                            std::filesystem::remove(dst_path, ec);
                            ec.clear();
                            std::filesystem::rename(tmp_path, dst_path, ec);
                            if (ec) {
                                std::filesystem::remove(tmp_path, ec);
                                response.error = "Failed finalizing downloaded file: " + ec.message();
                            } else {
                                response.bytes_received = response.body.size();
                                response.sha256 = sha;
                                response.downloaded_path = core::path_to_generic_utf8(dst_path);
                                response.body.clear();
                                if (job.on_progress) {
                                    dispatch_progress_to_main_thread(
                                        job.id, job.owner, job.on_progress, job.request.cancel_flag,
                                        response.bytes_received, static_cast<int64_t>(response.bytes_received));
                                }
                            }
                        }
                    }
                }
            } else if (!job.request.expected_sha256.empty() && !response.downloaded_path.empty() &&
                       response.error.empty()) {
                std::string actual_sha = response.sha256;
                if (actual_sha.empty()) {
                    if (auto computed = core::crypto::sha256_file(response.downloaded_path)) {
                        actual_sha = *computed;
                        response.sha256 = actual_sha;
                    }
                }
                if (actual_sha.empty() || !equals_ascii_ci(actual_sha, job.request.expected_sha256)) {
                    std::error_code rm_ec;
                    std::filesystem::remove(core::path_from_utf8(response.downloaded_path), rm_ec);
                    response.downloaded_path.clear();
                    response.error = "Downloaded file SHA-256 verification failed";
                }
            }
            if (response.final_url.empty()) response.final_url = job.target_url;
            if (response.bytes_received == 0 && !response.body.empty()) {
                response.bytes_received = response.body.size();
            }
        }
        const auto elapsed = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start);
        {
            std::lock_guard lock(mutex_);
            complete_locked(job.id, job.request, std::move(response), elapsed.count(), false);
        }
    }
}


} // namespace ark::runtime
