/**
 * Standalone First-Party Diagnostics & Crash Reporter Extension (`ark.diagnostics`).
 *
 * Compiles strictly against `sdk/c_api/` ONLY (zero `core/`, `runtime/`, `bindings/`, or `lua.h`).
 */

#include "diagnostics_engine.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <random>
#include <sstream>
#include <utility>
#include <vector>

namespace ark_diagnostics_ext {
namespace {

namespace fs = std::filesystem;

constexpr const char* kModId = "ark.diagnostics";
constexpr const char* kStorageBucket = "ark.diagnostics";
constexpr uint64_t kChunkBytes = 128u * 1024u;
constexpr size_t kClipboardLimitBytes = 160u * 1024u;

StandaloneDiagnosticsExtension* g_ext = nullptr;

void copy_cstr(char* dst, size_t cap, std::string_view src) noexcept {
    if (!dst || cap == 0) return;
    const size_t n = std::min(src.size(), cap - 1);
    if (n > 0) std::memcpy(dst, src.data(), n);
    dst[n] = '\0';
}

int64_t now_unix_ms() noexcept {
    using namespace std::chrono;
    return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
}

bool write_atomic_file(const fs::path& file, std::string_view text, std::string* err = nullptr) {
    std::error_code ec;
    if (file.has_parent_path()) fs::create_directories(file.parent_path(), ec);
    const fs::path tmp = fs::path(file.string() + ".tmp");
    std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
    if (!out.is_open()) {
        if (err) *err = "Unable to open temp file: " + tmp.string();
        return false;
    }
    if (!text.empty()) out.write(text.data(), static_cast<std::streamsize>(text.size()));
    out.flush();
    out.close();
    if (!out) {
        fs::remove(tmp, ec);
        if (err) *err = "Failed writing file: " + file.string();
        return false;
    }
    fs::remove(file, ec);
    ec.clear();
    fs::rename(tmp, file, ec);
    if (ec) {
        fs::remove(tmp, ec);
        if (err) *err = "Atomic rename failed: " + ec.message();
        return false;
    }
    return true;
}

bool append_line_file(const fs::path& file, std::string_view line, std::string* err = nullptr) {
    std::error_code ec;
    if (file.has_parent_path()) fs::create_directories(file.parent_path(), ec);
    std::ofstream out(file, std::ios::binary | std::ios::app);
    if (!out.is_open()) {
        if (err) *err = "Unable to append log file: " + file.string();
        return false;
    }
    out.write(line.data(), static_cast<std::streamsize>(line.size()));
    out.put('\n');
    return static_cast<bool>(out);
}

bool is_valid_https_origin(std::string_view url) {
    if (url.empty()) return true; // Clearing URL is allowed
    const bool is_https = url.starts_with("https://");
    const bool is_http = url.starts_with("http://");
    if (!is_https && !is_http) return false;
    const size_t scheme_end = url.find("://");
    const std::string_view rest = url.substr(scheme_end + 3u);
    if (rest.empty()) return false;
    if (rest.find_first_of("?#@\\ \r\n\t") != std::string_view::npos) return false;

    const size_t slash = rest.find('/');
    const std::string_view authority = (slash == std::string_view::npos) ? rest : rest.substr(0, slash);
    if (authority.empty()) return false;

    std::string_view host;
    std::string_view port_str;
    if (authority.front() == '[') {
        const size_t close = authority.find(']');
        if (close == std::string_view::npos || close <= 1u) return false;
        host = authority.substr(1u, close - 1u);
        if (close + 1u < authority.size()) {
            if (authority[close + 1u] != ':') return false;
            port_str = authority.substr(close + 2u);
        }
    } else {
        const size_t colon = authority.rfind(':');
        if (colon != std::string_view::npos) {
            if (authority.find(':') != colon) return false; // Unbracketed IPv6 or extra colon
            host = authority.substr(0, colon);
            port_str = authority.substr(colon + 1u);
        } else {
            host = authority;
        }
    }
    if (host.empty()) return false;
    if (!port_str.empty()) {
        if (port_str.size() > 5u) return false;
        uint32_t port_num = 0;
        for (char c : port_str) {
            if (c < '0' || c > '9') return false;
            port_num = port_num * 10u + static_cast<uint32_t>(c - '0');
        }
        if (port_num == 0u || port_num > 65535u) return false;
    }

    if (is_http) {
        std::string lower_host(host);
        std::transform(lower_host.begin(), lower_host.end(), lower_host.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (lower_host != "127.0.0.1" && lower_host != "localhost" && lower_host != "::1") {
            return false;
        }
    }
    return true;
}

std::string strip_trailing_slashes(std::string_view s) {
    while (!s.empty() && s.back() == '/') s.remove_suffix(1);
    return std::string(s);
}

/* Minimal strict parser for receiver JSON receipt: {"id":"...","next":123,"complete":true} */
bool parse_upload_receipt(std::string_view body,
                          std::string& out_id,
                          uint64_t& out_next,
                          bool& out_complete) {
    auto find_key = [&](std::string_view key) -> size_t {
        const std::string needle = "\"" + std::string(key) + "\"";
        const size_t pos = body.find(needle);
        if (pos == std::string_view::npos) return std::string_view::npos;
        size_t colon = body.find(':', pos + needle.size());
        if (colon == std::string_view::npos) return std::string_view::npos;
        ++colon;
        while (colon < body.size() && (body[colon] == ' ' || body[colon] == '\t' || body[colon] == '\n' || body[colon] == '\r')) {
            ++colon;
        }
        return colon;
    };

    const size_t id_pos = find_key("id");
    if (id_pos == std::string_view::npos || id_pos >= body.size() || body[id_pos] != '"') return false;
    const size_t id_end = body.find('"', id_pos + 1);
    if (id_end == std::string_view::npos) return false;
    out_id = std::string(body.substr(id_pos + 1, id_end - id_pos - 1));

    const size_t next_pos = find_key("next");
    if (next_pos == std::string_view::npos || next_pos >= body.size()) return false;
    if (body[next_pos] < '0' || body[next_pos] > '9') return false;
    uint64_t val = 0;
    size_t p = next_pos;
    while (p < body.size() && body[p] >= '0' && body[p] <= '9') {
        val = val * 10u + static_cast<uint64_t>(body[p] - '0');
        ++p;
    }
    out_next = val;

    const size_t comp_pos = find_key("complete");
    if (comp_pos == std::string_view::npos) return false;
    if (body.substr(comp_pos).starts_with("true")) {
        out_complete = true;
    } else if (body.substr(comp_pos).starts_with("false")) {
        out_complete = false;
    } else {
        return false;
    }
    return true;
}

/* C-ABI trampolines */
bool capi_get_status(ArkDiagnosticsStatus* out_status) {
    if (!g_ext || !out_status) return false;
    *out_status = g_ext->status_snapshot();
    return true;
}

bool capi_record_section(const char* section, const char* text, char* out_err, size_t out_err_cap) {
    if (!g_ext || !section || !text) {
        copy_cstr(out_err, out_err_cap, "Diagnostics extension unavailable");
        return false;
    }
    std::string err;
    const bool ok = g_ext->record_section(section, text, &err);
    if (!ok) copy_cstr(out_err, out_err_cap, err);
    return ok;
}

bool capi_export_logs(char* out_path, size_t out_path_cap, char* out_notice, size_t out_notice_cap) {
    if (!g_ext) {
        copy_cstr(out_notice, out_notice_cap, "Diagnostics extension unavailable");
        return false;
    }
    std::string path, notice;
    const bool ok = g_ext->export_logs(path, notice);
    copy_cstr(out_path, out_path_cap, path);
    copy_cstr(out_notice, out_notice_cap, notice);
    return ok;
}

bool capi_export_logs_to_dir(const char* dest_dir, char* out_path, size_t out_path_cap,
                             char* out_notice, size_t out_notice_cap) {
    if (!g_ext) {
        copy_cstr(out_notice, out_notice_cap, "Diagnostics extension unavailable");
        return false;
    }
    std::string path, notice;
    const bool ok = g_ext->export_logs_to_dir(dest_dir ? dest_dir : "", path, notice);
    copy_cstr(out_path, out_path_cap, path);
    copy_cstr(out_notice, out_notice_cap, notice);
    return ok;
}

bool capi_set_export_dir(const char* dest_dir, char* out_err, size_t out_err_cap) {
    if (!g_ext) {
        copy_cstr(out_err, out_err_cap, "Diagnostics extension unavailable");
        return false;
    }
    std::string err;
    const bool ok = g_ext->set_export_dir(dest_dir ? dest_dir : "", &err);
    if (!ok) copy_cstr(out_err, out_err_cap, err);
    return ok;
}

bool capi_get_export_dir(char* out_dir, size_t out_dir_cap) {
    if (!g_ext || !out_dir || out_dir_cap == 0) return false;
    copy_cstr(out_dir, out_dir_cap, g_ext->get_export_dir());
    return true;
}

bool capi_configure_uploader(const char* server_url, const char* upload_token, bool auto_upload,
                             char* out_err, size_t out_err_cap) {
    if (!g_ext) {
        copy_cstr(out_err, out_err_cap, "Diagnostics extension unavailable");
        return false;
    }
    std::string err;
    const bool ok = g_ext->configure_uploader(
        server_url ? server_url : "", upload_token ? upload_token : "", auto_upload, &err);
    if (!ok) copy_cstr(out_err, out_err_cap, err);
    return ok;
}

bool capi_trigger_upload_now(char* out_err, size_t out_err_cap) {
    if (!g_ext) {
        copy_cstr(out_err, out_err_cap, "Diagnostics extension unavailable");
        return false;
    }
    std::string err;
    const bool ok = g_ext->trigger_upload_now(&err);
    if (!ok) copy_cstr(out_err, out_err_cap, err);
    return ok;
}

bool capi_queue_crash_report(const char* reason, char* out_id, size_t out_id_cap,
                             char* out_err, size_t out_err_cap) {
    if (!g_ext) {
        copy_cstr(out_err, out_err_cap, "Diagnostics extension unavailable");
        return false;
    }
    std::string id, err;
    const bool ok = g_ext->queue_crash_report(reason ? reason : "manual", id, &err);
    copy_cstr(out_id, out_id_cap, id);
    if (!ok) copy_cstr(out_err, out_err_cap, err);
    return ok;
}

} // namespace

StandaloneDiagnosticsExtension* active_extension() noexcept {
    return g_ext;
}

StandaloneDiagnosticsExtension::~StandaloneDiagnosticsExtension() {
    shutdown();
}

bool StandaloneDiagnosticsExtension::is_valid_report_id(std::string_view id) noexcept {
    if (id.size() != 32u) return false;
    for (char c : id) {
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
    }
    return true;
}

bool StandaloneDiagnosticsExtension::is_valid_section(std::string_view s) noexcept {
    if (s.empty() || s.size() > 48u) return false;
    for (char c : s) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                        (c >= '0' && c <= '9') || c == '_' || c == '-';
        if (!ok) return false;
    }
    return true;
}

std::string StandaloneDiagnosticsExtension::generate_hex_id() {
    std::random_device rd;
    std::mt19937_64 gen(static_cast<uint64_t>(rd()) ^ static_cast<uint64_t>(now_unix_ms()));
    std::uniform_int_distribution<uint32_t> dist(0, 255);
    static constexpr char kHex[] = "0123456789abcdef";
    std::string id;
    id.reserve(32);
    for (int i = 0; i < 16; ++i) {
        const uint32_t b = dist(gen);
        id.push_back(kHex[(b >> 4) & 0xFu]);
        id.push_back(kHex[b & 0xFu]);
    }
    return id;
}

bool StandaloneDiagnosticsExtension::initialize(const ArkModContext* ctx, const ArkHostAPI* host) {
    if (!ctx || !host || !ARK_API_HAS_FIELD(host, ArkHostAPI, import_mod_api)) return false;
    const char* data_path = host->get_mod_data_dir ? host->get_mod_data_dir(ctx) : nullptr;
    if (!data_path || !data_path[0]) return false;
    ctx_ = ctx;
    host_ = host;

    ArkModApiExport exp{};
    if (host->import_mod_api("ark", "lua_bridge", ARK_HOST_LUA_BRIDGE_API_VERSION, &exp) &&
        exp.api_table && exp.struct_size >= sizeof(ArkHostLuaBridgeAPI)) {
        lua_bridge_ = static_cast<const ArkHostLuaBridgeAPI*>(exp.api_table);
    }
    exp = {};
    if (host->import_mod_api("ark", "lifecycle", ARK_HOST_LIFECYCLE_API_VERSION, &exp) &&
        exp.api_table && exp.struct_size >= sizeof(ArkHostLifecycleAPI)) {
        lifecycle_ = static_cast<const ArkHostLifecycleAPI*>(exp.api_table);
    }
    exp = {};
    if (host->import_mod_api("ark", "platform_bridge", 0x00010004u, &exp) &&
        exp.api_table) {
        platform_ = static_cast<const ArkPlatformBridgeAPI*>(exp.api_table);
    }
    exp = {};
    if (host->import_mod_api("ark", "net", ARK_NET_API_VERSION, &exp) &&
        exp.api_table && exp.struct_size >= sizeof(ArkNetAPI)) {
        net_ = static_cast<const ArkNetAPI*>(exp.api_table);
    }
    exp = {};
    if (host->import_mod_api("ark", "runtime_services", ARK_RUNTIME_SERVICES_API_VERSION, &exp) &&
        exp.api_table) {
        services_ = static_cast<const ArkRuntimeServicesAPI*>(exp.api_table);
    }

    data_dir_ = fs::path(data_path);
    alive_->store(true, std::memory_order_release);

    g_ext = this;
    load_persisted_config();
    init_sessions();
    check_previous_crash();
    register_mod_settings();

    api_.api_version = ARK_DIAGNOSTICS_API_VERSION;
    api_.struct_size = sizeof(ArkDiagnosticsAPI);
    api_.get_status = &capi_get_status;
    api_.record_section = &capi_record_section;
    api_.export_logs = &capi_export_logs;
    api_.configure_uploader = &capi_configure_uploader;
    api_.trigger_upload_now = &capi_trigger_upload_now;
    api_.queue_crash_report = &capi_queue_crash_report;
    api_.export_logs_to_dir = &capi_export_logs_to_dir;
    api_.set_export_dir = &capi_set_export_dir;
    api_.get_export_dir = &capi_get_export_dir;

    if (host->export_mod_api) {
        api_exported_ = host->export_mod_api(ctx, ARK_DIAGNOSTICS_API_NAME,
                                             ARK_DIAGNOSTICS_API_VERSION, &api_, sizeof(api_));
    }
    if (lua_bridge_) {
        lua_registered_ = register_diagnostics_lua_namespace(ctx, lua_bridge_);
    }
    if (lifecycle_ && lifecycle_->subscribe_frame_tick) {
        frame_sub_ = lifecycle_->subscribe_frame_tick(
            ctx,
            [](float dt, void* ud) {
                if (auto* self = static_cast<StandaloneDiagnosticsExtension*>(ud)) self->on_frame(dt);
            },
            this);
    }
    if (host->log) {
        host->log(ARK_LOG_INFO, kModId, "First-party Diagnostics & Crash Reporter active");
    }
    return true;
}

void StandaloneDiagnosticsExtension::shutdown() {
    if (!ctx_) return;
    if (alive_) alive_->store(false, std::memory_order_release);
    if (platform_ && platform_->unregister_mod) {
        platform_->unregister_mod(kModId);
    }
    {
        std::lock_guard lock(mutex_);
        pending_exports_.clear();
    }
    if (lifecycle_ && frame_sub_ != 0 && lifecycle_->unsubscribe_frame_tick) {
        lifecycle_->unsubscribe_frame_tick(ctx_, frame_sub_);
        frame_sub_ = 0;
    }
    if (net_ && net_->unregister_mod) {
        net_->unregister_mod(kModId);
    }
    if (services_ && services_->settings_mod_clear_items) {
        services_->settings_mod_clear_items(kModId, "diag", nullptr);
    }
    if (lua_registered_ && lua_bridge_) {
        unregister_diagnostics_lua_namespace(ctx_, lua_bridge_);
        lua_registered_ = false;
    }
    if (api_exported_ && host_ && host_->unexport_mod_api) {
        host_->unexport_mod_api(ctx_, ARK_DIAGNOSTICS_API_NAME);
        api_exported_ = false;
    }
    if (g_ext == this) g_ext = nullptr;
    ctx_ = nullptr;
    host_ = nullptr;
    lifecycle_ = nullptr;
    lua_bridge_ = nullptr;
    platform_ = nullptr;
    net_ = nullptr;
    services_ = nullptr;
}

void StandaloneDiagnosticsExtension::load_persisted_config() {
    if (!services_ || !services_->storage_get_string) return;
    char buf[512]{};
    size_t len = 0;
    if (services_->storage_get_string(kStorageBucket, "server_url", buf, sizeof(buf), &len) && len > 0) {
        server_url_ = strip_trailing_slashes(std::string_view(buf, len));
    }
    if (services_->storage_get_string(kStorageBucket, "upload_token", buf, sizeof(buf), &len) && len > 0) {
        upload_token_.assign(buf, len);
    }
    bool auto_val = true;
    if (services_->storage_get_bool && services_->storage_get_bool(kStorageBucket, "auto_upload", &auto_val)) {
        auto_upload_ = auto_val;
    }
    if (services_->storage_get_string(kStorageBucket, "export_dir", buf, sizeof(buf), &len) && len > 0) {
        export_dir_.assign(buf, len);
    }
}

void StandaloneDiagnosticsExtension::save_persisted_config() {
    if (!services_ || !services_->storage_set_string) return;
    services_->storage_set_string(kStorageBucket, "server_url", server_url_.c_str());
    services_->storage_set_string(kStorageBucket, "upload_token", upload_token_.c_str());
    services_->storage_set_string(kStorageBucket, "export_dir", export_dir_.c_str());
    if (services_->storage_set_bool) {
        services_->storage_set_bool(kStorageBucket, "auto_upload", auto_upload_);
    }
    if (services_->storage_save) {
        services_->storage_save(kStorageBucket);
    }
}

void StandaloneDiagnosticsExtension::init_sessions() {
    std::error_code ec;
    fs::create_directories(data_dir_ / "sessions", ec);
    fs::create_directories(data_dir_ / "pending", ec);
    fs::create_directories(data_dir_ / "exports", ec);

    std::string last, before;
    {
        std::ifstream in(data_dir_ / "launches");
        in >> last >> before;
    }

    current_.id = generate_hex_id();
    current_.dir = data_dir_ / "sessions" / current_.id;
    current_.start_ms = now_unix_ms();
    ArkHostAppInfo app_info{};
    if (platform_ && ARK_API_HAS_FIELD(platform_, ArkPlatformBridgeAPI, get_host_app_info) &&
        platform_->get_host_app_info(&app_info)) {
        current_.pid = app_info.pid;
    }
    fs::create_directories(current_.dir, ec);
    (void)write_atomic_file(current_.dir / "identity",
                            std::to_string(current_.pid) + " " + std::to_string(current_.start_ms));

    const std::string prev_id = (last == current_.id) ? before : last;
    previous_ = {};
    if (is_valid_report_id(prev_id) && fs::is_directory(data_dir_ / "sessions" / prev_id, ec)) {
        previous_.id = prev_id;
        previous_.dir = data_dir_ / "sessions" / prev_id;
        std::ifstream pin(previous_.dir / "identity");
        pin >> previous_.pid >> previous_.start_ms;
    }

    (void)write_atomic_file(data_dir_ / "launches", current_.id + "\n" + previous_.id + "\n");

    // Prune older session folders (keep only current + previous)
    for (const auto& entry : fs::directory_iterator(data_dir_ / "sessions", ec)) {
        if (ec) break;
        const std::string name = entry.path().filename().string();
        if (is_valid_report_id(name) && name != current_.id && name != previous_.id) {
            fs::remove_all(entry.path(), ec);
        }
    }

    // Record host app & loader metadata
#ifdef ARK_LOADER_VERSION
    const char* loader_ver = ARK_LOADER_VERSION;
#else
    const char* loader_ver = "1.3.1-alpha";
#endif
    std::ostringstream oss;
    oss << "loader_version=" << loader_ver << '\n'
        << "platform=" << app_info.platform << " arch=" << app_info.arch << '\n'
        << "package_id=" << app_info.package_id << " original_bundle_id=" << app_info.original_bundle_id << '\n'
        << "app_version=" << app_info.app_version << " (" << app_info.app_build << ")\n"
        << "signing_cert_sha256=" << app_info.signing_cert_sha256 << '\n'
        << "has_static_bridge=" << static_cast<int>(app_info.has_static_bridge) << '\n'
        << "can_request_package_installs=" << static_cast<int>(app_info.can_request_package_installs) << '\n'
        << "available_storage_bytes=" << app_info.available_storage_bytes << '\n';
    (void)write_atomic_file(current_.dir / "host_app.log", oss.str());
}

void StandaloneDiagnosticsExtension::check_previous_crash() {
    bool crashguard_signal = false;
    if (services_ && ARK_API_HAS_FIELD(services_, ArkRuntimeServicesAPI, manager_get_crash_status)) {
        ArkCrashStatusSnapshot cg{};
        if (services_->manager_get_crash_status(&cg)) {
            safe_mode_ = (cg.safe_mode != 0);
            crashguard_signal = (cg.last_crash_signal > 0) ||
                                (std::string_view(cg.last_crash_phase) == "native_signal") ||
                                (cg.consecutive_crashes > 0);
            std::ostringstream oss;
            oss << "safe_mode=" << static_cast<int>(cg.safe_mode)
                << " consecutive_crashes=" << cg.consecutive_crashes
                << " last_crash_signal=" << cg.last_crash_signal
                << " last_crash_phase=" << cg.last_crash_phase
                << " last_culprit_mod=" << cg.last_culprit_mod
                << " quarantined_count=" << cg.quarantined_count
                << " safe_mode_reason=" << cg.safe_mode_reason << '\n';
            (void)write_atomic_file(current_.dir / "crashguard.log", oss.str());
        }
    }

    int32_t os_prev_crash = 0;
    if (platform_ && ARK_API_HAS_FIELD(platform_, ArkPlatformBridgeAPI, collect_platform_diagnostics)) {
        char err[256]{};
        const fs::path target_dir = previous_.dir.empty() ? current_.dir : previous_.dir;
        (void)platform_->collect_platform_diagnostics(
            target_dir.string().c_str(), previous_.pid, previous_.start_ms, current_.start_ms,
            &os_prev_crash, err, sizeof(err));
        if (!previous_.dir.empty()) {
            int32_t ignored = 0;
            (void)platform_->collect_platform_diagnostics(
                current_.dir.string().c_str(), 0, current_.start_ms, now_unix_ms(),
                &ignored, err, sizeof(err));
        }
    }

    previous_crash_detected_ = crashguard_signal || (os_prev_crash != 0);
    if (previous_crash_detected_) {
        std::string report_id;
        std::string err;
        (void)queue_crash_report("auto_crash_detected", report_id, &err);
    }
}

void StandaloneDiagnosticsExtension::register_mod_settings() {
    if (!services_ || !ARK_API_HAS_FIELD(services_, ArkRuntimeServicesAPI, settings_mod_register_category)) {
        return;
    }
    services_->settings_mod_register_category(kModId, "diag", "诊断与日志", 10);
    services_->settings_mod_register_action(
        kModId, "export_logs", "diag", "获取日志",
        "导出当前和上一次启动的完整可用日志；未设固定目录时弹出系统目录选择器，避开受限 data 目录。",
        "获取日志", nullptr,
        [](void* ud) {
            auto* self = static_cast<StandaloneDiagnosticsExtension*>(ud);
            if (!self) return;
            std::string notice;
            (void)self->export_logs_interactive(false, &notice);
        },
        this);
    services_->settings_mod_register_action(
        kModId, "export_logs_pick_dir", "diag", "自选目录导出",
        "始终弹出系统目录选择器，将完整日志保存到你指定的外部目录。",
        "选择目录", nullptr,
        [](void* ud) {
            auto* self = static_cast<StandaloneDiagnosticsExtension*>(ud);
            if (!self) return;
            std::string notice;
            (void)self->export_logs_interactive(true, &notice);
        },
        this);
    services_->settings_mod_register_text(
        kModId, "export_dir", "diag", "自定义导出目录",
        "可选：指定固定日志导出目录路径；留空则在获取日志时弹出系统目录选择器。",
        export_dir_.c_str(), "/storage/emulated/0/Download/ArkLogs", true, nullptr,
        [](const char* txt, void* ud) {
            auto* self = static_cast<StandaloneDiagnosticsExtension*>(ud);
            if (!self) return;
            std::string err;
            const std::string raw = txt ? txt : "";
            const bool ok = self->set_export_dir(raw, &err);
            if (self->platform_ && self->platform_->show_toast) {
                const char* ok_msg = raw.empty() ? "已恢复为每次自选导出目录" : "已保存自定义导出目录";
                self->platform_->show_toast(ok ? ok_msg : err.c_str(), ok ? 0 : 1);
            }
        },
        this);
    services_->settings_mod_register_action(
        kModId, "view_status", "diag", "查看状态",
        "查看崩溃检测、待发队列和上传状态。",
        "查看", nullptr,
        [](void* ud) {
            auto* self = static_cast<StandaloneDiagnosticsExtension*>(ud);
            if (!self || !self->platform_ || !self->platform_->show_alert) return;
            const auto st = self->status_snapshot();
            const std::string cur_export_dir = self->get_export_dir();
            std::ostringstream oss;
            oss << "当前会话: " << st.session_id << "\n"
                << "安全模式: " << (st.safe_mode ? "是" : "否") << "\n"
                << "上次闪退: " << (st.previous_crash_detected ? "检测到" : "无") << "\n"
                << "待上传报告: " << st.pending_count << "\n"
                << "上传状态: " << st.upload_state << "\n"
                << "导出目录: " << (cur_export_dir.empty() ? "每次自选目录" : cur_export_dir);
            if (st.last_export_path[0] != '\0') {
                oss << "\n上次导出: " << st.last_export_path;
            }
            self->platform_->show_alert(kModId, "诊断状态", oss.str().c_str(), "确定", nullptr, nullptr);
        },
        this);
    services_->settings_mod_register_action(
        kModId, "upload_now", "diag", "立即上传",
        "立刻尝试上传待发队列中的崩溃报告。",
        "上传", nullptr,
        [](void* ud) {
            auto* self = static_cast<StandaloneDiagnosticsExtension*>(ud);
            if (!self) return;
            std::string err;
            const bool ok = self->trigger_upload_now(&err);
            if (self->platform_ && self->platform_->show_toast) {
                self->platform_->show_toast(ok ? "已触发上传队列" : err.c_str(), 0);
            }
        },
        this);
    static const char* kToggleOpts[2] = {"关闭", "开启"};
    services_->settings_mod_register_toggle(
        kModId, "auto_upload", "diag", "闪退自动上传",
        "检测到崩溃后自动分块上传至配置的 HTTPS 接收端。",
        kToggleOpts, 2, auto_upload_ ? 1 : 0, nullptr,
        [](int32_t opt, void* ud) {
            auto* self = static_cast<StandaloneDiagnosticsExtension*>(ud);
            if (!self) return;
            std::lock_guard lock(self->mutex_);
            self->auto_upload_ = (opt != 0);
            self->upload_wait_sec_ = 0.0f;
            self->save_persisted_config();
        },
        this);
    services_->settings_mod_register_text(
        kModId, "server_url", "diag", "接收地址",
        "填写独立 HTTPS 源站（不带路径），如 https://logs.example.org",
        server_url_.c_str(), "https://logs.example.org", true, nullptr,
        [](const char* txt, void* ud) {
            auto* self = static_cast<StandaloneDiagnosticsExtension*>(ud);
            if (!self) return;
            std::string err;
            std::string tok;
            bool au = true;
            {
                std::lock_guard lock(self->mutex_);
                tok = self->upload_token_;
                au = self->auto_upload_;
            }
            const bool ok = self->configure_uploader(txt ? txt : "", tok, au, &err);
            if (self->platform_ && self->platform_->show_toast) {
                self->platform_->show_toast(ok ? "已保存日志接收地址" : err.c_str(), ok ? 0 : 1);
            }
        },
        this);
    services_->settings_mod_register_text(
        kModId, "upload_token", "diag", "上传令牌",
        "仅填写接收端 UPLOAD_TOKEN。",
        upload_token_.c_str(), "UPLOAD_TOKEN", true, nullptr,
        [](const char* txt, void* ud) {
            auto* self = static_cast<StandaloneDiagnosticsExtension*>(ud);
            if (!self) return;
            std::string err;
            std::string url;
            bool au = true;
            {
                std::lock_guard lock(self->mutex_);
                url = self->server_url_;
                au = self->auto_upload_;
            }
            const bool ok = self->configure_uploader(url, txt ? txt : "", au, &err);
            if (self->platform_ && self->platform_->show_toast) {
                self->platform_->show_toast(ok ? "已保存上传令牌" : err.c_str(), ok ? 0 : 1);
            }
        },
        this);
}

uint32_t StandaloneDiagnosticsExtension::count_pending_locked() const {
    std::error_code ec;
    uint32_t n = 0;
    for (const auto& e : fs::directory_iterator(data_dir_ / "pending", ec)) {
        if (ec) break;
        if (e.is_regular_file(ec) && e.path().extension() == ".log" &&
            is_valid_report_id(e.path().stem().string())) {
            ++n;
        }
    }
    return n;
}

ArkDiagnosticsStatus StandaloneDiagnosticsExtension::status_snapshot() const {
    std::lock_guard lock(mutex_);
    ArkDiagnosticsStatus st{};
    st.struct_size = sizeof(st);
    st.pending_count = count_pending_locked();
    st.auto_upload = auto_upload_ ? 1u : 0u;
    st.previous_crash_detected = previous_crash_detected_ ? 1u : 0u;
    st.safe_mode = safe_mode_ ? 1u : 0u;
    st.upload_in_flight = upload_in_flight_ ? 1u : 0u;
    copy_cstr(st.session_id, sizeof(st.session_id), current_.id);
    copy_cstr(st.previous_session_id, sizeof(st.previous_session_id), previous_.id);
    copy_cstr(st.server_url, sizeof(st.server_url), server_url_);
    copy_cstr(st.upload_state, sizeof(st.upload_state), upload_state_);
    copy_cstr(st.last_export_path, sizeof(st.last_export_path), last_export_path_);
    return st;
}

bool StandaloneDiagnosticsExtension::record_section(std::string_view section, std::string_view text,
                                                    std::string* out_err) {
    if (!is_valid_section(section)) {
        if (out_err) *out_err = "Invalid diagnostic section name";
        return false;
    }
    std::lock_guard lock(mutex_);
    const fs::path dst = current_.dir / (std::string(section) + ".log");
    if (section == "sdk" || section == "events") {
        return append_line_file(dst, text, out_err);
    }
    return write_atomic_file(dst, text, out_err);
}

bool StandaloneDiagnosticsExtension::write_snapshot(const fs::path& dest, std::string* out_err) {
    std::error_code ec;
    if (dest.has_parent_path()) fs::create_directories(dest.parent_path(), ec);
    const fs::path tmp = fs::path(dest.string() + ".tmp");
    std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
    if (!out.is_open()) {
        if (out_err) *out_err = "Cannot create snapshot file";
        return false;
    }

    auto dump_session = [&](const SessionInfo& s, const char* title) {
        out << "\n========== " << title << " ==========\n";
        if (s.dir.empty() || !fs::is_directory(s.dir, ec)) {
            out << "[no recorded launch]\n";
            return;
        }
        out << "session=" << s.id << " pid=" << s.pid << " start_unix_ms=" << s.start_ms << "\n";
        std::vector<fs::path> files;
        for (const auto& entry : fs::directory_iterator(s.dir, ec)) {
            if (!ec && entry.is_regular_file(ec) && entry.path().extension() == ".log") {
                files.push_back(entry.path());
            }
        }
        std::sort(files.begin(), files.end());
        std::array<char, 32768> buf{};
        for (const auto& f : files) {
            out << "\n--- " << f.filename().string() << " ---\n";
            std::ifstream in(f, std::ios::binary);
            while (in) {
                in.read(buf.data(), static_cast<std::streamsize>(buf.size()));
                const std::streamsize got = in.gcount();
                if (got > 0) out.write(buf.data(), got);
            }
        }
    };

    out << "ArkModLoader First-Party Diagnostics Snapshot v1\n";
    dump_session(previous_, "PREVIOUS LAUNCH");
    dump_session(current_, "CURRENT LAUNCH");
    out.flush();
    out.close();
    if (!out) {
        fs::remove(tmp, ec);
        if (out_err) *out_err = "Failed writing snapshot";
        return false;
    }
    fs::remove(dest, ec);
    ec.clear();
    fs::rename(tmp, dest, ec);
    if (ec) {
        fs::remove(tmp, ec);
        if (out_err) *out_err = "Failed finalizing snapshot: " + ec.message();
        return false;
    }
    return true;
}

bool StandaloneDiagnosticsExtension::set_export_dir(std::string_view dest_dir, std::string* out_err) {
    while (!dest_dir.empty() && (dest_dir.front() == ' ' || dest_dir.front() == '\t')) dest_dir.remove_prefix(1);
    while (!dest_dir.empty() && (dest_dir.back() == ' ' || dest_dir.back() == '\t')) dest_dir.remove_suffix(1);
    for (char c : dest_dir) {
        if (c == '\0' || c == '\r' || c == '\n') {
            if (out_err) *out_err = "Export directory contains invalid control characters";
            return false;
        }
    }
    if (!dest_dir.empty()) {
        std::error_code ec;
        const fs::path target(dest_dir);
        if (!fs::is_directory(target, ec)) {
            ec.clear();
            fs::create_directories(target, ec);
            if (ec || !fs::is_directory(target, ec)) {
                if (out_err) *out_err = "Cannot create or access export directory: " + std::string(dest_dir);
                return false;
            }
        }
    }
    std::lock_guard lock(mutex_);
    export_dir_ = std::string(dest_dir);
    save_persisted_config();
    return true;
}

std::string StandaloneDiagnosticsExtension::get_export_dir() const {
    std::lock_guard lock(mutex_);
    return export_dir_;
}

bool StandaloneDiagnosticsExtension::export_logs(std::string& out_path, std::string& out_notice) {
    return export_logs_to_dir("", out_path, out_notice);
}

bool StandaloneDiagnosticsExtension::export_logs_to_dir(std::string_view dest_dir,
                                                        std::string& out_path,
                                                        std::string& out_notice) {
    while (!dest_dir.empty() && (dest_dir.front() == ' ' || dest_dir.front() == '\t')) dest_dir.remove_prefix(1);
    while (!dest_dir.empty() && (dest_dir.back() == ' ' || dest_dir.back() == '\t')) dest_dir.remove_suffix(1);
    for (char c : dest_dir) {
        if (c == '\0' || c == '\r' || c == '\n') {
            out_notice = "Invalid export directory path";
            return false;
        }
    }

    fs::path export_file;
    bool used_custom_dir = false;
    bool fallback_from_saved_dir = false;
    std::string saved_dir_err;
    {
        std::lock_guard lock(mutex_);
        if (platform_ && ARK_API_HAS_FIELD(platform_, ArkPlatformBridgeAPI, collect_platform_diagnostics)) {
            int32_t ignored = 0;
            char err[128]{};
            (void)platform_->collect_platform_diagnostics(
                current_.dir.string().c_str(), 0, current_.start_ms, now_unix_ms(),
                &ignored, err, sizeof(err));
        }
        const std::string fname = "ark-" + generate_hex_id() + ".log";
        if (!dest_dir.empty()) {
            export_file = fs::path(dest_dir) / fname;
            std::string err;
            if (!write_snapshot(export_file, &err)) {
                out_notice = "无法写入指定导出目录: " + err;
                return false;
            }
            used_custom_dir = true;
        } else if (!export_dir_.empty()) {
            export_file = fs::path(export_dir_) / fname;
            if (write_snapshot(export_file, &saved_dir_err)) {
                used_custom_dir = true;
            } else {
                fallback_from_saved_dir = true;
                export_file = data_dir_ / "exports" / fname;
                std::string err;
                if (!write_snapshot(export_file, &err)) {
                    out_notice = err;
                    return false;
                }
            }
        } else {
            export_file = data_dir_ / "exports" / fname;
            std::string err;
            if (!write_snapshot(export_file, &err)) {
                out_notice = err;
                return false;
            }
        }
        last_export_path_ = export_file.string();
        out_path = last_export_path_;
    }

    std::error_code ec;
    const uint64_t fsz = fs::file_size(export_file, ec);
    if (!ec && fsz <= kClipboardLimitBytes &&
        platform_ && ARK_API_HAS_FIELD(platform_, ArkPlatformBridgeAPI, copy_text_to_clipboard)) {
        std::ifstream in(export_file, std::ios::binary);
        std::string content((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        char cerr[256]{};
        if (platform_->copy_text_to_clipboard(content.data(), content.size(), cerr, sizeof(cerr))) {
            out_notice = used_custom_dir
                             ? "已导出至指定目录并复制完整日志到剪贴板"
                             : (fallback_from_saved_dir
                                    ? "自定义目录不可写，已回退至默认目录并复制到剪贴板"
                                    : "已导出并复制完整日志到剪贴板");
            return true;
        }
    }
    if (!used_custom_dir && platform_ && ARK_API_HAS_FIELD(platform_, ArkPlatformBridgeAPI, share_file)) {
        char serr[256]{};
        if (platform_->share_file(out_path.c_str(), "text/plain", "ArkModLoader Diagnostics Log", serr, sizeof(serr))) {
            out_notice = "日志已导出并唤起系统分享面板";
            return true;
        }
    }
    if (used_custom_dir) {
        out_notice = "日志已保存至自定义导出目录";
    } else if (fallback_from_saved_dir) {
        out_notice = "自定义目录不可写（" + saved_dir_err + "），已回退保存至本地导出目录";
    } else {
        out_notice = "日志已保存至本地导出目录";
    }
    return true;
}

bool StandaloneDiagnosticsExtension::export_logs_interactive(bool force_picker, std::string* out_notice) {
    std::string configured_dir;
    {
        std::lock_guard lock(mutex_);
        configured_dir = export_dir_;
    }

    bool can_pick_dir = false;
    if (platform_ && ARK_API_HAS_FIELD(platform_, ArkPlatformBridgeAPI, export_file_to_directory) &&
        platform_->export_file_to_directory) {
        ArkPlatformBridgeStatus pst{};
        if (platform_->get_status) {
            platform_->get_status(&pst);
            can_pick_dir = (pst.jni_bridge_available != 0);
        }
    }

    const bool use_picker = can_pick_dir && (force_picker || configured_dir.empty());
    if (!use_picker) {
        std::string path, notice;
        const bool ok = export_logs_to_dir("", path, notice);
        if (out_notice) *out_notice = notice;
        if (platform_ && platform_->show_alert) {
            const std::string body = notice + (path.empty() ? "" : ("\n" + path));
            platform_->show_alert(kModId, "诊断日志", body.c_str(), "确定", nullptr, nullptr);
        }
        return ok;
    }

    // Snapshot into app-private staging file first, then hand to OS directory picker (Android SAF / iOS Files).
    fs::path local_file;
    bool copied_clip = false;
    {
        std::lock_guard lock(mutex_);
        if (platform_ && ARK_API_HAS_FIELD(platform_, ArkPlatformBridgeAPI, collect_platform_diagnostics)) {
            int32_t ignored = 0;
            char err[128]{};
            (void)platform_->collect_platform_diagnostics(
                current_.dir.string().c_str(), 0, current_.start_ms, now_unix_ms(),
                &ignored, err, sizeof(err));
        }
        local_file = data_dir_ / "exports" / ("ark-" + generate_hex_id() + ".log");
        std::string err;
        if (!write_snapshot(local_file, &err)) {
            if (out_notice) *out_notice = err;
            if (platform_ && platform_->show_alert) {
                platform_->show_alert(kModId, "诊断日志", err.c_str(), "确定", nullptr, nullptr);
            }
            return false;
        }
        last_export_path_ = local_file.string();
    }

    std::error_code ec;
    const uint64_t fsz = fs::file_size(local_file, ec);
    if (!ec && fsz <= kClipboardLimitBytes &&
        platform_ && ARK_API_HAS_FIELD(platform_, ArkPlatformBridgeAPI, copy_text_to_clipboard)) {
        std::ifstream in(local_file, std::ios::binary);
        std::string content((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        char cerr[256]{};
        copied_clip = (platform_->copy_text_to_clipboard(content.data(), content.size(), cerr, sizeof(cerr)) != 0);
    }

    const std::string fname = local_file.filename().string();
    const uint64_t req_id = platform_->export_file_to_directory(
        kModId, local_file.string().c_str(), fname.c_str(), "text/plain",
        [](uint64_t rid, int32_t ok, const char* exported_path, const char* error_utf8, void* ud) {
            auto* self = static_cast<StandaloneDiagnosticsExtension*>(ud);
            if (!self || self != active_extension()) return;
            PendingInteractiveExport pe{};
            {
                std::lock_guard lock(self->mutex_);
                auto it = self->pending_exports_.find(rid);
                if (it != self->pending_exports_.end()) {
                    pe = std::move(it->second);
                    self->pending_exports_.erase(it);
                } else {
                    pe.local_path = self->last_export_path_;
                }
            }
            const std::string exp = exported_path ? exported_path : "";
            const std::string err = error_utf8 ? error_utf8 : "";
            std::string body;
            if (ok != 0 && !exp.empty()) {
                {
                    std::lock_guard lock(self->mutex_);
                    self->last_export_path_ = exp;
                }
                body = "日志已导出至自选目录:\n" + exp;
                if (pe.copied_clip) body += "\n（同时已复制完整日志到剪贴板）";
            } else {
                const bool cancelled = (err == "Cancelled");
                body = cancelled
                           ? ("已取消选择导出目录，日志已保留在默认路径:\n" + pe.local_path)
                           : ("自选目录导出失败: " + (err.empty() ? "未知错误" : err) +
                              "\n已保留在默认路径:\n" + pe.local_path);
                if (pe.copied_clip) body += "\n（已复制完整日志到剪贴板）";
            }
            if (self->platform_ && self->platform_->show_alert) {
                self->platform_->show_alert(kModId, "诊断日志", body.c_str(), "确定", nullptr, nullptr);
            }
        },
        this);
    if (req_id == 0) {
        const std::string notice = copied_clip
                                       ? "未能打开目录选择器，已导出并复制到剪贴板"
                                       : "未能打开目录选择器，日志已保存至本地导出目录";
        if (out_notice) *out_notice = notice;
        if (platform_ && platform_->show_alert) {
            const std::string body = notice + "\n" + local_file.string();
            platform_->show_alert(kModId, "诊断日志", body.c_str(), "确定", nullptr, nullptr);
        }
        return true;
    }
    {
        std::lock_guard lock(mutex_);
        pending_exports_[req_id] = PendingInteractiveExport{local_file.string(), copied_clip};
    }
    if (out_notice) *out_notice = "已打开系统目录选择器，请选择日志保存位置";
    return true;
}

bool StandaloneDiagnosticsExtension::configure_uploader(std::string_view server_url,
                                                        std::string_view upload_token,
                                                        bool auto_upload,
                                                        std::string* out_err) {
    const std::string clean = strip_trailing_slashes(server_url);
    if (!is_valid_https_origin(clean)) {
        if (out_err) *out_err = "Receiver URL must be an HTTPS origin (or loopback http://127.0.0.1 for local tests)";
        return false;
    }
    if (net_ && net_->is_official_url && !clean.empty() && net_->is_official_url(clean.c_str())) {
        if (out_err) *out_err = "Receiver URL must not target official *.lowiro.com domains";
        return false;
    }
    std::lock_guard lock(mutex_);
    server_url_ = clean;
    upload_token_ = std::string(upload_token);
    auto_upload_ = auto_upload;
    upload_wait_sec_ = 0.0f;
    consecutive_failures_ = 0;
    upload_state_ = server_url_.empty() ? "Waiting for HTTPS receiver configuration" : "Configured";
    save_persisted_config();
    return true;
}

bool StandaloneDiagnosticsExtension::queue_crash_report(std::string_view reason,
                                                        std::string& out_report_id,
                                                        std::string* out_err) {
    std::lock_guard lock(mutex_);
    if (!reason.empty()) {
        (void)append_line_file(current_.dir / "capture-status.log",
                               "queued_report reason=" + std::string(reason));
    }
    const std::string id = is_valid_report_id(previous_.id) && !fs::exists(data_dir_ / "pending" / (previous_.id + ".log"))
                               ? previous_.id
                               : generate_hex_id();
    const fs::path dest = data_dir_ / "pending" / (id + ".log");
    if (!write_snapshot(dest, out_err)) return false;
    out_report_id = id;
    upload_wait_sec_ = 0.0f;
    return true;
}

bool StandaloneDiagnosticsExtension::trigger_upload_now(std::string* out_err) {
    std::lock_guard lock(mutex_);
    if (!net_ || !net_->request) {
        if (out_err) *out_err = "NetService unavailable";
        return false;
    }
    if (server_url_.empty() || upload_token_.empty()) {
        if (out_err) *out_err = "Configure receiver server_url and upload_token first";
        return false;
    }
    if (count_pending_locked() == 0) {
        upload_state_ = "No pending reports";
        return true;
    }
    upload_wait_sec_ = 0.0f;
    if (!upload_in_flight_) {
        send_next_chunk_locked();
    }
    return true;
}

void StandaloneDiagnosticsExtension::on_frame(float dt) {
    const float clamped = std::clamp(std::isfinite(dt) ? dt : 0.0f, 0.0f, 1.0f);
    frame_accum_ += clamped;
    if (frame_accum_ < 0.25f) return;
    const float step = frame_accum_;
    frame_accum_ = 0.0f;
    step_uploader(step);
}

void StandaloneDiagnosticsExtension::record_retry_locked(const std::string& why) {
    consecutive_failures_ = std::min<int32_t>(consecutive_failures_ + 1, 6);
    upload_wait_sec_ = std::min<float>(120.0f, static_cast<float>(1 << consecutive_failures_));
    upload_in_flight_ = false;
    active_req_id_ = 0;
    upload_state_ = "Retry pending: " + why;
}

void StandaloneDiagnosticsExtension::step_uploader(float dt) {
    std::lock_guard lock(mutex_);
    if (upload_in_flight_) return;
    upload_wait_sec_ -= dt;
    if (upload_wait_sec_ > 0.0f) return;
    if (!auto_upload_) {
        upload_state_ = "Auto-upload disabled";
        upload_wait_sec_ = 3.0f;
        return;
    }
    if (!net_ || !net_->request) {
        upload_wait_sec_ = 5.0f;
        return;
    }
    if (server_url_.empty() || upload_token_.empty()) {
        upload_state_ = "Waiting for receiver URL & token";
        upload_wait_sec_ = 5.0f;
        return;
    }
    if (net_->get_mode && net_->get_mode() == ARK_NET_MODE_OFFLINE) {
        upload_state_ = "Offline; reports preserved locally";
        upload_wait_sec_ = 5.0f;
        return;
    }
    send_next_chunk_locked();
}

void StandaloneDiagnosticsExtension::send_next_chunk_locked() {
    std::error_code ec;
    if (active_report_id_.empty()) {
        for (const auto& entry : fs::directory_iterator(data_dir_ / "pending", ec)) {
            if (ec) break;
            if (!entry.is_regular_file(ec) || entry.path().extension() != ".log") continue;
            const std::string stem = entry.path().stem().string();
            if (is_valid_report_id(stem) && (active_report_id_.empty() || stem < active_report_id_)) {
                active_report_id_ = stem;
            }
        }
        active_offset_ = 0;
        active_total_size_ = 0;
    }
    if (active_report_id_.empty()) {
        upload_wait_sec_ = 4.0f;
        return;
    }

    const fs::path file = data_dir_ / "pending" / (active_report_id_ + ".log");
    const uint64_t fsz = fs::file_size(file, ec);
    if (ec || fsz == 0) {
        fs::remove(file, ec);
        active_report_id_.clear();
        active_offset_ = 0;
        upload_wait_sec_ = 1.0f;
        return;
    }
    if (active_offset_ >= fsz) active_offset_ = 0;
    active_total_size_ = fsz;

    const size_t chunk_len = static_cast<size_t>(std::min<uint64_t>(kChunkBytes, fsz - active_offset_));
    std::string body(chunk_len, '\0');
    std::ifstream in(file, std::ios::binary);
    in.seekg(static_cast<std::streamoff>(active_offset_));
    if (!in.read(body.data(), static_cast<std::streamsize>(chunk_len))) {
        record_retry_locked("Failed reading pending report");
        return;
    }

    const std::string url = server_url_ + "/v1/reports/" + active_report_id_ +
                            "?offset=" + std::to_string(active_offset_) +
                            "&size=" + std::to_string(fsz);
    const std::string auth = "Bearer " + upload_token_;
    const ArkNetHeader headers[2] = {
        {"Authorization", auth.c_str()},
        {"Content-Type", "application/octet-stream"},
    };
    ArkNetRequestSpec spec{};
    spec.url = url.c_str();
    spec.method = "PUT";
    spec.body = body.data();
    spec.body_len = body.size();
    spec.headers = headers;
    spec.header_count = 2;
    spec.follow_redirects = 0;
    spec.total_timeout_ms = 20000;
    spec.max_body_bytes = 4096;

    char err_buf[256]{};
    const uint64_t req_id = net_->request(
        kModId, &spec,
        [](const ArkNetResponseView* resp, void* ud) {
            if (auto* self = static_cast<StandaloneDiagnosticsExtension*>(ud); self && resp) {
                self->handle_upload_response(*resp);
            }
        },
        nullptr, this, err_buf, sizeof(err_buf));
    if (req_id == 0) {
        record_retry_locked(err_buf[0] ? err_buf : "HTTP submit rejected");
        return;
    }
    upload_in_flight_ = true;
    active_req_id_ = req_id;
    upload_state_ = "Uploading " + active_report_id_ + " (" +
                    std::to_string(active_offset_) + "/" + std::to_string(fsz) + ")";
}

void StandaloneDiagnosticsExtension::handle_upload_response(const ArkNetResponseView& resp) {
    std::lock_guard lock(mutex_);
    if (!upload_in_flight_ || resp.request_id != active_req_id_) return;
    upload_in_flight_ = false;
    active_req_id_ = 0;

    if ((resp.error && resp.error[0]) || (resp.status != 200 && resp.status != 201)) {
        record_retry_locked("HTTP " + std::to_string(resp.status) + " " +
                            (resp.error ? std::string(resp.error) : ""));
        return;
    }

    std::string rid;
    uint64_t next_off = 0;
    bool complete = false;
    const std::string_view body(resp.body ? resp.body : "", resp.body_len);
    if (!parse_upload_receipt(body, rid, next_off, complete) ||
        rid != active_report_id_ || next_off > active_total_size_) {
        record_retry_locked("Invalid receiver receipt");
        return;
    }

    consecutive_failures_ = 0;
    if (complete && next_off == active_total_size_) {
        std::error_code ec;
        fs::remove(data_dir_ / "pending" / (active_report_id_ + ".log"), ec);
        upload_state_ = "Uploaded " + active_report_id_;
        active_report_id_.clear();
        active_offset_ = 0;
        active_total_size_ = 0;
        upload_wait_sec_ = 0.25f;
    } else if (!complete && next_off < active_total_size_) {
        active_offset_ = next_off;
        upload_wait_sec_ = 0.05f;
    } else {
        record_retry_locked("Receipt offset mismatch");
    }
}

} // namespace ark_diagnostics_ext

#if defined(_WIN32)
#define ARK_EXT_EXPORT extern "C" __declspec(dllexport)
#else
#define ARK_EXT_EXPORT extern "C" __attribute__((visibility("default")))
#endif

ARK_EXT_EXPORT uint32_t ark_mod_min_api_version(void) {
    return ARK_API_MAKE_VERSION(2u, 0u);
}

ARK_EXT_EXPORT bool ark_mod_init(const ArkModContext* ctx, const ArkHostAPI* host, const ArkModMetadata** out_meta) {
    static const ArkModMetadata kMeta{
        "ark.diagnostics",
        "Ark Diagnostics & Crash Reporter",
        "1.0.0",
        ARK_CAP_PLATFORM_UI | ARK_CAP_NET_ROUTE,
        -100,
    };
    static ark_diagnostics_ext::StandaloneDiagnosticsExtension s_instance;
    if (!s_instance.initialize(ctx, host)) return false;
    if (out_meta) *out_meta = &kMeta;
    return true;
}

ARK_EXT_EXPORT void ark_mod_shutdown(void) {
    if (auto* ext = ark_diagnostics_ext::active_extension()) {
        ext->shutdown();
    }
}
