#include "webview_service/webview_service.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <utility>
#include <vector>

#include "ark/core/core_facets.hpp"
#include "ark/core/fs_utf8.hpp"
#include "ark/core/json.hpp"
#include "ark/core/vfs.hpp"
#include "host/generated/ark_webview_api.generated.hpp"

namespace ark::runtime {

namespace {

namespace fs = std::filesystem;

uint64_t next_webview_handle_seq() noexcept {
    static std::atomic<uint64_t> seq{1};
    return seq.fetch_add(1, std::memory_order_relaxed);
}

int64_t steady_now_ms() noexcept {
    using namespace std::chrono;
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

void copy_cstr(std::string_view src, char* dst, size_t cap) noexcept {
    if (!dst || cap == 0) return;
    const size_t n = std::min(src.size(), cap - 1);
    if (n > 0) std::memcpy(dst, src.data(), n);
    dst[n] = '\0';
}

std::string ascii_lower(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (unsigned char c : s) {
        out.push_back(static_cast<char>(std::tolower(c)));
    }
    return out;
}

int hex_digit(char c) noexcept {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
    if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
    return -1;
}

bool url_decode_strict(std::string_view in, std::string& out) noexcept {
    out.clear();
    out.reserve(in.size());
    for (size_t i = 0; i < in.size(); ++i) {
        const char ch = in[i];
        if (ch == '%') {
            if (i + 2 >= in.size()) return false;
            const int hi = hex_digit(in[i + 1]);
            const int lo = hex_digit(in[i + 2]);
            if (hi < 0 || lo < 0) return false;
            const unsigned char decoded = static_cast<unsigned char>((hi << 4) | lo);
            if (decoded == 0) return false; /* Reject NUL injection */
            out.push_back(static_cast<char>(decoded));
            i += 2;
        } else {
            if (ch == '\0') return false;
            out.push_back(ch);
        }
    }
    return true;
}

bool is_valid_mod_id_token(std::string_view id) noexcept {
    if (id.empty() || id.size() > 128) return false;
    if (id == "." || id == "..") return false;
    for (char c : id) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                        (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-';
        if (!ok) return false;
    }
    return true;
}

bool path_is_within_canonical(const fs::path& candidate, const fs::path& root) {
    auto cit = candidate.begin();
    auto rit = root.begin();
    for (; rit != root.end(); ++rit, ++cit) {
        if (cit == candidate.end() || *cit != *rit) return false;
    }
    return true;
}

bool is_valid_json_or_empty(std::string_view s) {
    if (s.empty()) return true;
    auto parsed = core::json::parse(s);
    return parsed.has_value();
}

std::string json_quote(std::string_view s) {
    std::string out;
    out.reserve(s.size() + 2);
    core::json::serialize_string(s, out);
    return out;
}

WebViewAssetResponse make_error_response(int32_t code, std::string_view message) {
    WebViewAssetResponse resp;
    resp.status_code = code;
    resp.mime_type = "text/plain; charset=utf-8";
    resp.csp_header = WebViewService::strict_csp_header();
    resp.body = std::string(message);
    return resp;
}

std::string escape_inline_script_body(std::string_view js) {
    std::string out;
    out.reserve(js.size() + 32);
    for (size_t i = 0; i < js.size(); ++i) {
        if (js[i] == '<' && i + 1 < js.size() && js[i + 1] == '/') {
            out += "<\\/";
            ++i;
            continue;
        }
        if (js[i] == '<' && i + 3 < js.size() && js[i + 1] == '!' && js[i + 2] == '-' && js[i + 3] == '-') {
            out += "<\\!--";
            i += 3;
            continue;
        }
        if (static_cast<unsigned char>(js[i]) == 0xE2 && i + 2 < js.size() &&
            static_cast<unsigned char>(js[i + 1]) == 0x80 &&
            (static_cast<unsigned char>(js[i + 2]) == 0xA8 || static_cast<unsigned char>(js[i + 2]) == 0xA9)) {
            out += (static_cast<unsigned char>(js[i + 2]) == 0xA8) ? "\\u2028" : "\\u2029";
            i += 2;
            continue;
        }
        out.push_back(js[i]);
    }
    return out;
}

std::string inject_bootstrap_into_html(std::string html, std::string_view bootstrap_js) {
    if (bootstrap_js.empty()) return html;
    if (html.find("/*__ark_bootstrap__*/") != std::string::npos) return html;
    std::string tag = "<script>/*__ark_bootstrap__*/\n";
    tag += escape_inline_script_body(bootstrap_js);
    tag += "</script>\n";

    const std::string lower = ascii_lower(html);
    size_t insert_pos = std::string::npos;
    if (const size_t head_pos = lower.find("<head"); head_pos != std::string::npos) {
        const size_t head_gt = lower.find('>', head_pos);
        if (head_gt != std::string::npos) insert_pos = head_gt + 1;
    }
    if (insert_pos == std::string::npos) {
        if (const size_t script_pos = lower.find("<script"); script_pos != std::string::npos) {
            insert_pos = script_pos;
        }
    }
    if (insert_pos == std::string::npos) {
        if (const size_t dt_pos = lower.find("<!doctype"); dt_pos != std::string::npos) {
            const size_t dt_gt = lower.find('>', dt_pos);
            if (dt_gt != std::string::npos) insert_pos = dt_gt + 1;
        }
    }
    if (insert_pos == std::string::npos) insert_pos = 0;
    html.insert(insert_pos, tag);
    return html;
}

/* ==================== C-ABI Trampolines (`ark:webview` v1.0) ==================== */

using CAbiSlot = core::ServiceInstanceSlot<WebViewService, ArkWebViewAPI>;

bool capi_get_status(ArkWebViewStatus* out_status) {
    if (!out_status) return false;
    auto* svc = CAbiSlot::get();
    if (!svc) return false;
    const auto st = svc->status();
    out_status->struct_size = sizeof(ArkWebViewStatus);
    out_status->active_count = st.active_count;
    out_status->max_concurrent = st.max_concurrent;
    out_status->backend_available = st.backend_available ? 1u : 0u;
    out_status->in_gameplay = st.in_gameplay ? 1u : 0u;
    out_status->safe_mode = st.safe_mode ? 1u : 0u;
    out_status->reserved0 = 0u;
    return true;
}

uint64_t capi_open(const ArkWebViewOpenSpec* raw_spec,
                   const ArkWebViewCallbacks* raw_cb,
                   char* out_err,
                   size_t out_err_cap) {
    if (!raw_spec || raw_spec->struct_size < sizeof(ArkWebViewOpenSpec)) {
        copy_cstr("Invalid ArkWebViewOpenSpec", out_err, out_err_cap);
        return 0;
    }
    auto* svc = CAbiSlot::get();
    if (!svc) {
        copy_cstr("WebViewService unavailable", out_err, out_err_cap);
        return 0;
    }

    WebViewOpenSpec spec;
    spec.owner_mod_id = raw_spec->owner_mod_id ? raw_spec->owner_mod_id : "";
    spec.mod_root_dir = raw_spec->mod_root_dir ? raw_spec->mod_root_dir : "";
    spec.entry_path = raw_spec->entry_path ? raw_spec->entry_path : "";
    spec.inline_html = raw_spec->inline_html ? raw_spec->inline_html : "";
    spec.title = raw_spec->title ? raw_spec->title : "";
    spec.initial_data_json = raw_spec->initial_data_json ? raw_spec->initial_data_json : "";
    spec.mode = raw_spec->mode <= static_cast<uint32_t>(WebViewMode::HybridScene)
                    ? static_cast<WebViewMode>(raw_spec->mode)
                    : WebViewMode::Modal;
    spec.width_ratio = raw_spec->width_ratio > 0.0f ? raw_spec->width_ratio : 0.86f;
    spec.height_ratio = raw_spec->height_ratio > 0.0f ? raw_spec->height_ratio : 0.84f;
    spec.transparent = raw_spec->transparent != 0;
    spec.backdrop_dismiss = raw_spec->backdrop_dismiss != 0;
    spec.close_on_back = raw_spec->close_on_back != 0;
    spec.close_on_gameplay = raw_spec->close_on_gameplay != 0;
    spec.allow_vfs_assets = raw_spec->allow_vfs_assets != 0;
    spec.caller_has_vfs_cap = raw_spec->allow_vfs_assets != 0;
    spec.push_scene = raw_spec->push_scene != 0;

    WebViewCallbacks cbs;
    if (raw_cb && raw_cb->struct_size >= sizeof(ArkWebViewCallbacks)) {
        void* ud = raw_cb->user_data;
        if (raw_cb->on_message) {
            auto fn = raw_cb->on_message;
            cbs.on_message = [fn, ud](uint64_t h, const std::string& ev, const std::string& pl) {
                fn(h, ev.c_str(), pl.c_str(), ud);
            };
        }
        if (raw_cb->on_invoke) {
            auto fn = raw_cb->on_invoke;
            cbs.on_invoke = [fn, ud](uint64_t h, uint64_t req_id, const std::string& method, const std::string& pl) {
                fn(h, req_id, method.c_str(), pl.c_str(), ud);
            };
        }
        if (raw_cb->on_close) {
            auto fn = raw_cb->on_close;
            cbs.on_close = [fn, ud](uint64_t h, const std::string& reason) {
                fn(h, reason.c_str(), ud);
            };
        }
        if (raw_cb->on_ready) {
            auto fn = raw_cb->on_ready;
            cbs.on_ready = [fn, ud](uint64_t h) { fn(h, ud); };
        }
    }

    const auto res = svc->open(std::move(spec), std::move(cbs));
    if (res.handle == 0) {
        copy_cstr(res.error, out_err, out_err_cap);
    }
    return res.handle;
}

bool capi_close(uint64_t handle, const char* reason) {
    auto* svc = CAbiSlot::get();
    return svc && svc->close(handle, reason ? std::string_view(reason) : std::string_view("closed"));
}

bool capi_post_message(uint64_t handle,
                       const char* event_name,
                       const char* payload_json,
                       char* out_err,
                       size_t out_err_cap) {
    auto* svc = CAbiSlot::get();
    if (!svc) {
        copy_cstr("WebViewService unavailable", out_err, out_err_cap);
        return false;
    }
    std::string err;
    const bool ok = svc->post_message(handle,
                                      event_name ? std::string_view(event_name) : std::string_view{},
                                      payload_json ? std::string_view(payload_json) : std::string_view("null"),
                                      &err);
    if (!ok) copy_cstr(err, out_err, out_err_cap);
    return ok;
}

bool capi_reply(uint64_t handle,
                uint64_t req_id,
                bool ok_flag,
                const char* payload_or_error_json,
                char* out_err,
                size_t out_err_cap) {
    auto* svc = CAbiSlot::get();
    if (!svc) {
        copy_cstr("WebViewService unavailable", out_err, out_err_cap);
        return false;
    }
    std::string err;
    const bool ok = svc->reply(handle,
                               req_id,
                               ok_flag,
                               payload_or_error_json ? std::string_view(payload_or_error_json) : std::string_view("null"),
                               &err);
    if (!ok) copy_cstr(err, out_err, out_err_cap);
    return ok;
}

bool capi_set_visible(uint64_t handle, bool visible) {
    auto* svc = CAbiSlot::get();
    return svc && svc->set_visible(handle, visible);
}

bool capi_reload(uint64_t handle) {
    auto* svc = CAbiSlot::get();
    return svc && svc->reload(handle);
}

bool capi_is_open(uint64_t handle) {
    auto* svc = CAbiSlot::get();
    return svc && svc->is_open(handle);
}

uint32_t capi_close_all_for_mod(const char* owner_mod_id, const char* reason) {
    auto* svc = CAbiSlot::get();
    if (!svc || !owner_mod_id) return 0u;
    return static_cast<uint32_t>(
        svc->close_all_for_mod(owner_mod_id, reason ? std::string_view(reason) : std::string_view("mod_closed")));
}

bool capi_mount_virtual_file(uint64_t handle,
                             const char* rel_path,
                             const char* content_utf8,
                             size_t content_len,
                             const char* mime_type) {
    auto* svc = CAbiSlot::get();
    if (!svc || !rel_path) return false;
    std::string body;
    if (content_utf8 && content_len > 0) {
        body.assign(content_utf8, content_len);
    }
    return svc->mount_virtual_file(handle, rel_path, std::move(body),
                                   mime_type ? std::string_view(mime_type) : std::string_view{});
}

void capi_unregister_mod(const char* owner_mod_id) {
    auto* svc = CAbiSlot::get();
    if (svc && owner_mod_id) svc->unregister_mod(owner_mod_id);
}

} // namespace

WebViewService::WebViewService(std::string mods_root_dir,
                               bool safe_mode,
                               core::ILogger* logger,
                               MainThreadDispatcher* main_thread)
    : mods_root_dir_(std::move(mods_root_dir)),
      logger_(logger),
      main_thread_(main_thread),
      safe_mode_(safe_mode),
      callback_registration_(this),
      capi_registration_(this) {}

WebViewService::~WebViewService() {
    shutdown();
}

void WebViewService::shutdown() {
    shutting_down_.store(true, std::memory_order_release);
    callback_registration_.reset();
    capi_registration_.reset();

    std::vector<std::shared_ptr<ViewInstance>> closing;
    WebViewBackend backend_copy;
    {
        std::lock_guard lock(mutex_);
        backend_copy = backend_;
        closing.reserve(views_.size());
        for (auto& [_, inst] : views_) {
            closing.push_back(std::move(inst));
        }
        views_.clear();
        backend_ = {};
    }

    for (auto& inst : closing) {
        if (backend_copy.close) {
            backend_copy.close(inst->handle);
        }
        if (inst->host_scene_root != kInvalidNodeHandle && inst->dismiss_host_scene) {
            inst->dismiss_host_scene(inst->host_scene_root, inst->push_scene);
            inst->host_scene_root = kInvalidNodeHandle;
        }
        inst->callbacks = {};
    }
}

void WebViewService::bind_main_thread(MainThreadDispatcher* main_thread) {
    std::lock_guard lock(mutex_);
    main_thread_ = main_thread;
}

void WebViewService::bind_backend(WebViewBackend backend) {
    std::lock_guard lock(mutex_);
    backend_ = std::move(backend);
}

void WebViewService::set_vfs_facet(core::IVfsFacet* vfs) noexcept {
    std::lock_guard lock(mutex_);
    vfs_ = vfs;
}

void WebViewService::set_safe_mode(bool safe_mode) noexcept {
    safe_mode_.store(safe_mode, std::memory_order_release);
}

void WebViewService::set_max_concurrent(uint32_t max_concurrent) noexcept {
    max_concurrent_.store(std::max<uint32_t>(1u, std::min<uint32_t>(max_concurrent, 16u)),
                          std::memory_order_release);
}

bool WebViewService::export_to_mod_bus(core::ModBus& bus) {
    static const ArkWebViewAPI kApi = idl::make_ArkWebViewAPI(
        &capi_get_status,
        &capi_open,
        &capi_close,
        &capi_post_message,
        &capi_reply,
        &capi_set_visible,
        &capi_reload,
        &capi_is_open,
        &capi_close_all_for_mod,
        &capi_mount_virtual_file,
        &capi_unregister_mod);
    return idl::export_api(bus, kApi);
}

void WebViewService::drain_on_main_thread() {
    MainThreadDispatcher* mt = nullptr;
    {
        std::lock_guard lock(mutex_);
        mt = main_thread_;
    }
    if (mt) {
        (void)mt->drain();
    }
}

bool WebViewService::is_backend_available() const noexcept {
    std::lock_guard lock(mutex_);
    return static_cast<bool>(backend_.open);
}

WebViewStatus WebViewService::status() const {
    std::lock_guard lock(mutex_);
    WebViewStatus st;
    st.backend_available = static_cast<bool>(backend_.open);
    st.in_gameplay = in_gameplay_.load(std::memory_order_acquire);
    st.safe_mode = safe_mode_.load(std::memory_order_acquire);
    st.active_count = static_cast<uint32_t>(views_.size());
    st.max_concurrent = max_concurrent_.load(std::memory_order_acquire);
    return st;
}

bool WebViewService::is_privileged_owner(std::string_view owner_mod_id) noexcept {
    return owner_mod_id == "ark.mod_manager" ||
           owner_mod_id == "__ark.settings_web" ||
           owner_mod_id == "__ark.kernel" ||
           owner_mod_id.starts_with("__ark.");
}

bool WebViewService::is_blocked_asset_extension(std::string_view rel_path) noexcept {
    const std::string lower = ascii_lower(rel_path);
    static constexpr std::array<std::string_view, 16> kBlocked = {
        ".so", ".dylib", ".dll", ".dex", ".apk", ".jar", ".elf", ".oat",
        ".sh", ".exe", ".bat", ".cmd", ".ps1", ".lua", ".luac", ".wasm"
    };
    for (std::string_view ext : kBlocked) {
        if (lower.ends_with(ext)) return true;
    }
    return false;
}

bool WebViewService::is_allowed_vfs_media_extension(std::string_view rel_path) noexcept {
    const std::string lower = ascii_lower(rel_path);
    static constexpr std::array<std::string_view, 10> kAllowed = {
        ".png", ".jpg", ".jpeg", ".webp", ".gif", ".svg", ".woff2", ".woff", ".ttf", ".otf"
    };
    for (std::string_view ext : kAllowed) {
        if (lower.ends_with(ext)) return true;
    }
    return false;
}

std::string WebViewService::strict_csp_header() {
    return "default-src 'self' data: blob:; "
           "connect-src 'none'; "
           "script-src 'self' 'unsafe-inline'; "
           "style-src 'self' 'unsafe-inline'; "
           "img-src 'self' data: blob:; "
           "font-src 'self' data:; "
           "media-src 'self' blob:; "
           "object-src 'none'; "
           "frame-ancestors 'none'; "
           "base-uri 'none'; "
           "form-action 'none';";
}

std::string WebViewService::mime_type_for_path(std::string_view path) {
    const std::string lower = ascii_lower(path);
    if (lower.ends_with(".html") || lower.ends_with(".htm")) return "text/html; charset=utf-8";
    if (lower.ends_with(".css")) return "text/css; charset=utf-8";
    if (lower.ends_with(".js") || lower.ends_with(".mjs")) return "application/javascript; charset=utf-8";
    if (lower.ends_with(".json")) return "application/json; charset=utf-8";
    if (lower.ends_with(".svg")) return "image/svg+xml";
    if (lower.ends_with(".png")) return "image/png";
    if (lower.ends_with(".jpg") || lower.ends_with(".jpeg")) return "image/jpeg";
    if (lower.ends_with(".webp")) return "image/webp";
    if (lower.ends_with(".gif")) return "image/gif";
    if (lower.ends_with(".ico")) return "image/x-icon";
    if (lower.ends_with(".woff2")) return "font/woff2";
    if (lower.ends_with(".woff")) return "font/woff";
    if (lower.ends_with(".ttf")) return "font/ttf";
    if (lower.ends_with(".otf")) return "font/otf";
    if (lower.ends_with(".txt")) return "text/plain; charset=utf-8";
    return "application/octet-stream";
}

bool WebViewService::normalize_relative_asset_path(std::string_view raw, std::string& out_clean) noexcept {
    out_clean.clear();
    std::string decoded;
    if (!url_decode_strict(raw, decoded)) return false;

    std::string_view sv(decoded);
    while (!sv.empty() && sv.front() == '/') sv.remove_prefix(1);
    if (sv.empty()) {
        out_clean = "index.html";
        return true;
    }

    size_t pos = 0;
    int depth = 0;
    while (pos < sv.size()) {
        const size_t slash = sv.find('/', pos);
        const std::string_view seg = (slash == std::string_view::npos)
                                         ? sv.substr(pos)
                                         : sv.substr(pos, slash - pos);
        if (seg.empty()) {
            if (slash == std::string_view::npos) break;
            pos = slash + 1;
            continue;
        }
        if (seg == "." || seg == ".." || seg.size() > 180) return false;
        for (unsigned char c : seg) {
            if (c < 0x20 || c == '\\' || c == ':') return false;
        }
        if (++depth > 16) return false;
        if (!out_clean.empty()) out_clean.push_back('/');
        out_clean.append(seg);
        if (slash == std::string_view::npos) break;
        pos = slash + 1;
    }
    if (out_clean.empty()) out_clean = "index.html";
    return true;
}

bool WebViewService::parse_virtual_url(std::string_view raw_url,
                                       std::string& out_mod_id,
                                       std::string& out_rel_path) noexcept {
    out_mod_id.clear();
    out_rel_path.clear();
    if (raw_url.empty() || raw_url.size() > 2048) return false;

    /* Strip query string and fragment before inspecting path */
    const size_t qpos = raw_url.find_first_of("?#");
    if (qpos != std::string_view::npos) {
        raw_url = raw_url.substr(0, qpos);
    }

    const size_t scheme_sep = raw_url.find("://");
    if (scheme_sep == std::string_view::npos) return false;
    const std::string scheme = ascii_lower(raw_url.substr(0, scheme_sep));
    const std::string_view rest = raw_url.substr(scheme_sep + 3);

    if (scheme == "ark-mod") {
        const size_t slash = rest.find('/');
        const std::string_view mod_id = (slash == std::string_view::npos) ? rest : rest.substr(0, slash);
        const std::string_view rel = (slash == std::string_view::npos) ? std::string_view{} : rest.substr(slash + 1);
        if (!is_valid_mod_id_token(mod_id)) return false;
        out_mod_id = std::string(mod_id);
        return normalize_relative_asset_path(rel, out_rel_path);
    }

    if (scheme == "https") {
        const size_t slash = rest.find('/');
        if (slash == std::string_view::npos) return false;
        const std::string host = ascii_lower(rest.substr(0, slash));
        if (host != "ark-mod.invalid") return false;
        const std::string_view after_host = rest.substr(slash + 1);
        const size_t slash2 = after_host.find('/');
        const std::string_view mod_id = (slash2 == std::string_view::npos) ? after_host : after_host.substr(0, slash2);
        const std::string_view rel = (slash2 == std::string_view::npos) ? std::string_view{} : after_host.substr(slash2 + 1);
        if (!is_valid_mod_id_token(mod_id)) return false;
        out_mod_id = std::string(mod_id);
        return normalize_relative_asset_path(rel, out_rel_path);
    }

    return false;
}

bool WebViewService::read_confined_file(const std::string& base_dir,
                                        std::string_view rel_path,
                                        size_t max_bytes,
                                        std::string& out_bytes,
                                        std::string& out_err) {
    if (base_dir.empty()) {
        out_err = "Mod asset directory unavailable";
        return false;
    }
    std::error_code ec;
    const fs::path base_canon = fs::weakly_canonical(core::path_from_utf8(base_dir), ec);
    if (ec || base_canon.empty() || !fs::is_directory(base_canon, ec)) {
        out_err = "Mod asset directory missing";
        return false;
    }

    const fs::path raw_target = base_canon / core::path_from_utf8(rel_path);
    const fs::path target_canon = fs::canonical(raw_target, ec);
    if (ec || !path_is_within_canonical(target_canon, base_canon)) {
        out_err = "Asset path escapes mod sandbox";
        return false;
    }
    if (!fs::is_regular_file(target_canon, ec) || ec) {
        out_err = "Asset not found";
        return false;
    }
    const auto sz = fs::file_size(target_canon, ec);
    if (ec || sz > max_bytes) {
        out_err = "Asset exceeds size limit";
        return false;
    }

    std::ifstream ifs(target_canon, std::ios::binary);
    if (!ifs) {
        out_err = "Failed opening asset";
        return false;
    }
    out_bytes.resize(static_cast<size_t>(sz));
    if (sz > 0) {
        ifs.read(out_bytes.data(), static_cast<std::streamsize>(sz));
        if (!ifs) {
            out_bytes.clear();
            out_err = "Failed reading asset";
            return false;
        }
    }
    return true;
}

std::string WebViewService::build_bootstrap_js(uint64_t handle,
                                               std::string_view initial_data_json,
                                               const WebViewSafeAreaInsets& safe_area) {
    const std::string init_json =
        (!initial_data_json.empty() && is_valid_json_or_empty(initial_data_json))
            ? std::string(initial_data_json)
            : std::string("null");

    char sa_buf[256]{};
    std::snprintf(sa_buf, sizeof(sa_buf),
                  "{top:%.5f,bottom:%.5f,left:%.5f,right:%.5f}",
                  static_cast<double>(std::clamp(safe_area.top, 0.0f, 0.45f)),
                  static_cast<double>(std::clamp(safe_area.bottom, 0.0f, 0.45f)),
                  static_cast<double>(std::clamp(safe_area.left, 0.0f, 0.45f)),
                  static_cast<double>(std::clamp(safe_area.right, 0.0f, 0.45f)));

    std::ostringstream js;
    js << "(function(){\n"
       << "if(window.arkWeb && window.arkWeb.__initialized) return;\n"
       << "var _seq=1, _pending={}, _listeners={}, _readySent=false, _revealed=false;\n"
       << "var _safeArea=" << sa_buf << ";\n"
       << "function _sendRaw(obj){\n"
       << "  var s=JSON.stringify(obj);\n"
       << "  if(window._arkNativeBridge && typeof window._arkNativeBridge.postMessage==='function'){\n"
       << "    window._arkNativeBridge.postMessage(s); return true;\n"
       << "  }\n"
       << "  if(window.webkit && window.webkit.messageHandlers && window.webkit.messageHandlers.arkNativeBridge){\n"
       << "    window.webkit.messageHandlers.arkNativeBridge.postMessage(s); return true;\n"
       << "  }\n"
       << "  if(typeof window.__arkWebMockSend==='function'){\n"
       << "    window.__arkWebMockSend(s); return true;\n"
       << "  }\n"
       << "  return false;\n"
       << "}\n"
       << "function _applySafeArea(sa){\n"
       << "  if(!sa || !document.documentElement) return;\n"
       << "  var st=document.documentElement.style;\n"
       << "  st.setProperty('--ark-safe-top',(sa.top*100).toFixed(3)+'vh');\n"
       << "  st.setProperty('--ark-safe-bottom',(sa.bottom*100).toFixed(3)+'vh');\n"
       << "  st.setProperty('--ark-safe-left',(sa.left*100).toFixed(3)+'vw');\n"
       << "  st.setProperty('--ark-safe-right',(sa.right*100).toFixed(3)+'vw');\n"
       << "}\n"
       << "var api={\n"
       << "  __initialized:true,\n"
       << "  handle:" << handle << ",\n"
       << "  initialData:" << init_json << ",\n"
       << "  safeArea:_safeArea,\n"
       << "  invoke:function(method,payload){\n"
       << "    return new Promise(function(resolve,reject){\n"
       << "      var id=_seq++;\n"
       << "      var timer=setTimeout(function(){\n"
       << "        if(_pending[id]){ delete _pending[id]; reject(new Error('arkWeb.invoke timeout: '+method)); }\n"
       << "      },15000);\n"
       << "      _pending[id]={resolve:resolve,reject:reject,timer:timer};\n"
       << "      if(!_sendRaw({type:'invoke',id:id,method:String(method||''),payload:(payload===undefined?null:payload)})){\n"
       << "        clearTimeout(timer); delete _pending[id]; reject(new Error('Native WebView bridge unavailable'));\n"
       << "      }\n"
       << "    });\n"
       << "  },\n"
       << "  emit:function(event,payload){\n"
       << "    return _sendRaw({type:'emit',event:String(event||''),payload:(payload===undefined?null:payload)});\n"
       << "  },\n"
       << "  on:function(event,fn){\n"
       << "    if(typeof fn!=='function') return function(){};\n"
       << "    var k=String(event||'');\n"
       << "    if(!_listeners[k]) _listeners[k]=[];\n"
       << "    _listeners[k].push(fn);\n"
       << "    if(k==='ark:revealed' && _revealed){ setTimeout(function(){ try{ fn({}); }catch(e){} },0); }\n"
       << "    return function(){\n"
       << "      var arr=_listeners[k]; if(!arr) return;\n"
       << "      var idx=arr.indexOf(fn); if(idx>=0) arr.splice(idx,1);\n"
       << "    };\n"
       << "  },\n"
       << "  close:function(reason){\n"
       << "    return _sendRaw({type:'close',reason:String(reason||'user_close')});\n"
       << "  },\n"
       << "  ready:function(){\n"
       << "    if(_readySent) return true; _readySent=true;\n"
       << "    _applySafeArea(_safeArea);\n"
       << "    return _sendRaw({type:'ready'});\n"
       << "  }\n"
       << "};\n"
       << "window.__arkWebReceive=function(msg){\n"
       << "  if(!msg || typeof msg!=='object') return;\n"
       << "  if(msg.type==='reply'){\n"
       << "    var p=_pending[msg.id]; if(!p) return;\n"
       << "    clearTimeout(p.timer); delete _pending[msg.id];\n"
       << "    if(msg.ok) p.resolve(msg.payload);\n"
       << "    else p.reject(new Error(typeof msg.error==='string'?msg.error:JSON.stringify(msg.error||'error')));\n"
       << "    return;\n"
       << "  }\n"
       << "  if(msg.type==='event'){\n"
       << "    if(msg.event==='ark:revealed') _revealed=true;\n"
       << "    var arr=_listeners[msg.event];\n"
       << "    if(arr){ arr.slice().forEach(function(fn){ try{ fn(msg.payload); }catch(e){} }); }\n"
       << "    var any=_listeners['*'];\n"
       << "    if(any){ any.slice().forEach(function(fn){ try{ fn(msg.event,msg.payload); }catch(e){} }); }\n"
       << "  }\n"
       << "};\n"
       << "window.arkWeb=Object.freeze(api);\n"
       << "try{ window.dispatchEvent(new Event('arkWebReady')); }catch(e){}\n"
       << "if(document.readyState==='loading'){\n"
       << "  document.addEventListener('DOMContentLoaded',function(){ _applySafeArea(_safeArea); api.ready(); });\n"
       << "}else{\n"
       << "  _applySafeArea(_safeArea); setTimeout(function(){ api.ready(); },0);\n"
       << "}\n"
       << "})();\n";
    return js.str();
}

WebViewOpenResult WebViewService::open(WebViewOpenSpec spec, WebViewCallbacks callbacks) {
    WebViewOpenResult result;
    if (shutting_down_.load(std::memory_order_acquire)) {
        result.error = "WebViewService is shutting down";
        return result;
    }
    if (!is_valid_mod_id_token(spec.owner_mod_id)) {
        result.error = "Invalid owner_mod_id";
        return result;
    }

    const bool privileged = is_privileged_owner(spec.owner_mod_id);
    if (safe_mode_.load(std::memory_order_acquire) && !privileged) {
        result.error = "WebView is disabled for third-party mods in Safe Mode";
        return result;
    }
    if (in_gameplay_.load(std::memory_order_acquire) && !privileged) {
        result.error = "WebView is disabled during active gameplay";
        return result;
    }

    if (spec.inline_html.empty() && spec.entry_path.empty()) {
        result.error = "Either entry_path or inline_html must be provided";
        return result;
    }
    if (spec.inline_html.size() > kMaxAssetBytes) {
        result.error = "inline_html exceeds asset size limit";
        return result;
    }
    if (!spec.initial_data_json.empty()) {
        if (spec.initial_data_json.size() > kMaxMessageBytes || !is_valid_json_or_empty(spec.initial_data_json)) {
            result.error = "Invalid or oversized initial_data_json";
            return result;
        }
    }

    std::string clean_entry = "index.html";
    if (!spec.entry_path.empty()) {
        if (!normalize_relative_asset_path(spec.entry_path, clean_entry)) {
            result.error = "Unsafe entry_path";
            return result;
        }
        if (is_blocked_asset_extension(clean_entry)) {
            result.error = "Blocked entry_path extension";
            return result;
        }
    }

    WebViewBackend backend_copy;
    uint64_t handle = 0;
    WebViewSafeAreaInsets safe_area{};
    std::shared_ptr<ViewInstance> inst;
    {
        std::lock_guard lock(mutex_);
        if (!backend_.open) {
            result.error = "OS WebView backend is unavailable";
            return result;
        }
        const uint32_t limit = max_concurrent_.load(std::memory_order_acquire);
        if (views_.size() >= limit) {
            result.error = "Concurrent WebView limit reached";
            return result;
        }
        backend_copy = backend_;
        if (backend_copy.get_safe_area) {
            safe_area = backend_copy.get_safe_area();
        }

        handle = next_webview_handle_seq();
        inst = std::make_shared<ViewInstance>();
        inst->handle = handle;
        inst->owner_mod_id = spec.owner_mod_id;
        inst->mod_root_dir = !spec.mod_root_dir.empty()
                                 ? spec.mod_root_dir
                                 : (!mods_root_dir_.empty() ? (mods_root_dir_ + "/" + spec.owner_mod_id) : std::string{});
        inst->mod_files_root = spec.mod_files_root;
        inst->entry_path = clean_entry;
        inst->bootstrap_js = build_bootstrap_js(handle, spec.initial_data_json, safe_area);
        inst->mode = spec.mode;
        inst->transparent = spec.transparent || (spec.mode == WebViewMode::HybridScene);
        inst->backdrop_dismiss = spec.backdrop_dismiss;
        inst->close_on_back = spec.close_on_back;
        inst->close_on_gameplay = spec.close_on_gameplay;
        inst->gameplay_exit_grace_ms = std::min<uint32_t>(spec.gameplay_exit_grace_ms, 1200u);
        inst->allow_vfs_assets = spec.allow_vfs_assets;
        inst->caller_has_vfs_cap = spec.caller_has_vfs_cap || privileged;
        inst->push_scene = spec.push_scene;
        inst->host_scene_root = spec.host_scene_root;
        inst->dismiss_host_scene = std::move(spec.dismiss_host_scene);
        inst->virtual_file_reader = std::move(spec.virtual_file_reader);
        inst->callbacks = std::move(callbacks);
        if (!spec.inline_html.empty()) {
            inst->virtual_files.insert_or_assign(
                clean_entry, VirtualFile{std::move(spec.inline_html), "text/html; charset=utf-8"});
        }
        views_.emplace(handle, inst);
    }

    WebViewBackendOpenRequest req;
    req.handle = handle;
    req.owner_mod_id = inst->owner_mod_id;
    req.entry_url = "ark-mod://" + inst->owner_mod_id + "/" + clean_entry;
    req.title = spec.title;
    req.bootstrap_js = inst->bootstrap_js;
    req.mode = inst->mode;
    req.width_ratio = std::clamp(spec.width_ratio, 0.20f, 1.0f);
    req.height_ratio = std::clamp(spec.height_ratio, 0.20f, 1.0f);
    req.transparent = inst->transparent;
    req.backdrop_dismiss = inst->backdrop_dismiss;
    req.close_on_back = inst->close_on_back;

    std::string backend_err;
    if (!backend_copy.open(req, backend_err)) {
        std::lock_guard lock(mutex_);
        views_.erase(handle);
        result.error = backend_err.empty() ? "Failed to open OS WebView" : std::move(backend_err);
        return result;
    }

    result.handle = handle;
    result.scene_root = inst->host_scene_root;
    return result;
}

bool WebViewService::close(uint64_t handle, std::string_view reason) {
    return close_internal(handle, reason, true, true);
}

bool WebViewService::close_internal(uint64_t handle,
                                    std::string_view reason,
                                    bool notify_backend,
                                    bool dismiss_host_scene) {
    std::shared_ptr<ViewInstance> inst;
    WebViewBackend backend_copy;
    {
        std::lock_guard lock(mutex_);
        const auto it = views_.find(handle);
        if (it == views_.end()) return false;
        inst = std::move(it->second);
        views_.erase(it);
        backend_copy = backend_;
    }

    if (notify_backend && backend_copy.close) {
        backend_copy.close(handle);
    }
    if (dismiss_host_scene && inst->host_scene_root != kInvalidNodeHandle && inst->dismiss_host_scene) {
        const ArkNodeHandle root = inst->host_scene_root;
        inst->host_scene_root = kInvalidNodeHandle;
        inst->dismiss_host_scene(root, inst->push_scene);
    }
    if (inst->callbacks.on_close) {
        auto cb = std::move(inst->callbacks.on_close);
        cb(handle, std::string(reason));
    }
    return true;
}

void WebViewService::evaluate_js_locked(const WebViewBackend& backend, uint64_t handle, const std::string& js) const {
    if (backend.eval_js) {
        backend.eval_js(handle, js);
    }
}

bool WebViewService::post_message(uint64_t handle,
                                  std::string_view event_name,
                                  std::string_view payload_json,
                                  std::string* out_error) {
    if (event_name.empty() || event_name.size() > 128) {
        if (out_error) *out_error = "Invalid event_name";
        return false;
    }
    const std::string_view effective_payload = payload_json.empty() ? std::string_view("null") : payload_json;
    if (effective_payload.size() > kMaxMessageBytes || !is_valid_json_or_empty(effective_payload)) {
        if (out_error) *out_error = "Invalid or oversized JSON payload";
        return false;
    }

    WebViewBackend backend_copy;
    {
        std::lock_guard lock(mutex_);
        if (!views_.contains(handle)) {
            if (out_error) *out_error = "WebView handle is not open";
            return false;
        }
        backend_copy = backend_;
    }
    if (!backend_copy.eval_js) {
        if (out_error) *out_error = "WebView backend eval_js unavailable";
        return false;
    }

    std::string js;
    js.reserve(effective_payload.size() + event_name.size() + 96);
    js += "window.__arkWebReceive && window.__arkWebReceive({type:'event',event:";
    js += json_quote(event_name);
    js += ",payload:";
    js.append(effective_payload);
    js += "});";
    evaluate_js_locked(backend_copy, handle, js);
    return true;
}

bool WebViewService::reply(uint64_t handle,
                           uint64_t req_id,
                           bool ok,
                           std::string_view payload_or_error_json,
                           std::string* out_error) {
    if (req_id == 0) {
        if (out_error) *out_error = "Invalid req_id";
        return false;
    }
    const std::string_view raw = payload_or_error_json.empty() ? std::string_view("null") : payload_or_error_json;
    if (raw.size() > kMaxMessageBytes) {
        if (out_error) *out_error = "Reply payload exceeds size limit";
        return false;
    }

    WebViewBackend backend_copy;
    {
        std::lock_guard lock(mutex_);
        if (!views_.contains(handle)) {
            if (out_error) *out_error = "WebView handle is not open";
            return false;
        }
        backend_copy = backend_;
    }
    if (!backend_copy.eval_js) {
        if (out_error) *out_error = "WebView backend eval_js unavailable";
        return false;
    }

    std::string js;
    js.reserve(raw.size() + 128);
    js += "window.__arkWebReceive && window.__arkWebReceive({type:'reply',id:";
    js += std::to_string(req_id);
    js += ok ? ",ok:true,payload:" : ",ok:false,error:";
    if (is_valid_json_or_empty(raw)) {
        js.append(raw);
    } else {
        js += json_quote(raw);
    }
    js += "});";
    evaluate_js_locked(backend_copy, handle, js);
    return true;
}

bool WebViewService::set_visible(uint64_t handle, bool visible) {
    WebViewBackend backend_copy;
    {
        std::lock_guard lock(mutex_);
        const auto it = views_.find(handle);
        if (it == views_.end()) return false;
        it->second->visible = visible;
        backend_copy = backend_;
    }
    if (backend_copy.set_visible) {
        backend_copy.set_visible(handle, visible);
    }
    return true;
}

bool WebViewService::reload(uint64_t handle) {
    WebViewBackend backend_copy;
    {
        std::lock_guard lock(mutex_);
        if (!views_.contains(handle)) return false;
        backend_copy = backend_;
    }
    if (backend_copy.reload) {
        backend_copy.reload(handle);
    }
    return true;
}

bool WebViewService::is_open(uint64_t handle) const {
    std::lock_guard lock(mutex_);
    return views_.contains(handle);
}

std::string WebViewService::owner_of(uint64_t handle) const {
    std::lock_guard lock(mutex_);
    const auto it = views_.find(handle);
    return it == views_.end() ? std::string{} : it->second->owner_mod_id;
}

size_t WebViewService::close_all_for_mod(std::string_view owner_mod_id, std::string_view reason) {
    std::vector<uint64_t> handles;
    {
        std::lock_guard lock(mutex_);
        for (const auto& [h, inst] : views_) {
            if (inst->owner_mod_id == owner_mod_id) {
                handles.push_back(h);
            }
        }
    }
    size_t closed = 0;
    for (uint64_t h : handles) {
        if (close_internal(h, reason, true, true)) ++closed;
    }
    return closed;
}

bool WebViewService::mount_virtual_file(uint64_t handle,
                                        std::string_view rel_path,
                                        std::string content,
                                        std::string_view mime_type) {
    if (content.size() > kMaxAssetBytes) return false;
    std::string clean;
    if (!normalize_relative_asset_path(rel_path, clean)) return false;
    if (is_blocked_asset_extension(clean)) return false;

    std::lock_guard lock(mutex_);
    const auto it = views_.find(handle);
    if (it == views_.end()) return false;
    std::string mime = mime_type.empty() ? mime_type_for_path(clean) : std::string(mime_type);
    it->second->virtual_files.insert_or_assign(clean, VirtualFile{std::move(content), std::move(mime)});
    return true;
}

static bool is_in_game_overlay_scene(std::string_view scene_name) noexcept {
    return scene_name == "PauseLayer" ||
           scene_name == "SettingsLayerV2" ||
           scene_name == "PartnerSelectDialog" ||
           scene_name == "TopBar" ||
           scene_name == "HiddenSongIntroLayer" ||
           scene_name == "FinaleSongIntroLayer" ||
           scene_name == "KonzetsuSongIntroLayer";
}

void WebViewService::on_scene_enter(std::string_view scene_name,
                                    bool active_game,
                                    ArkNodeHandle /*root*/,
                                    bool scene_initialized) {
    if (!active_game) {
        // When any top-level non-gameplay scene enters (MainMenuScene, SongSelectScene, *ResultScene, etc.),
        // guarantee `in_gameplay_` is cleared even if GameScene::onExit() ran out of order during a
        // Cocos2d-x TransitionScene swap (prevents stuck "WebView is disabled during active gameplay").
        if (!is_in_game_overlay_scene(scene_name) && in_gameplay_.exchange(false, std::memory_order_acq_rel)) {
            std::vector<std::pair<uint64_t, bool>> to_resume;
            WebViewBackend backend_copy;
            {
                std::lock_guard lock(mutex_);
                backend_copy = backend_;
                for (auto& [h, inst] : views_) {
                    inst->gameplay_grace_armed = false;
                    inst->waiting_gameplay_ready = false;
                    inst->gameplay_ready_settle_frames = 0;
                    if (inst->paused_for_gameplay) {
                        inst->paused_for_gameplay = false;
                        to_resume.emplace_back(h, inst->visible);
                    }
                }
            }
            for (const auto& [h, was_visible] : to_resume) {
                if (backend_copy.set_paused) backend_copy.set_paused(h, false);
                if (was_visible && backend_copy.set_visible) backend_copy.set_visible(h, true);
            }
        }
        return;
    }
    in_gameplay_.store(true, std::memory_order_release);

    std::vector<uint64_t> to_close;
    std::vector<std::pair<uint64_t, uint32_t>> to_grace;
    std::vector<uint64_t> to_pause;
    WebViewBackend backend_copy;
    const int64_t now_ms = steady_now_ms();
    {
        std::lock_guard lock(mutex_);
        backend_copy = backend_;
        for (auto& [h, inst] : views_) {
            if (inst->close_on_gameplay) {
                if (inst->gameplay_exit_grace_ms > 0) {
                    if (!inst->gameplay_grace_armed) {
                        inst->gameplay_grace_armed = true;
                        if (!scene_initialized) {
                            // Arcaea's GameLoadingScene invokes GameScene::onEnter() BEFORE GameScene::init()
                            // finishes loading charts/audio and before vanilla Shutter swaps out.
                            // Hold the opaque mod curtain sealed until on_gameplay_ready() fires (7.5s ceiling).
                            inst->waiting_gameplay_ready = true;
                            inst->gameplay_ready_settle_frames = 0;
                            inst->gameplay_grace_deadline_ms = now_ms + 7500;
                        } else {
                            inst->waiting_gameplay_ready = false;
                            inst->gameplay_ready_settle_frames = 0;
                            inst->gameplay_grace_deadline_ms = now_ms + static_cast<int64_t>(inst->gameplay_exit_grace_ms);
                            to_grace.emplace_back(h, inst->gameplay_exit_grace_ms);
                        }
                    }
                } else {
                    to_close.push_back(h);
                }
            } else if (!inst->paused_for_gameplay) {
                inst->paused_for_gameplay = true;
                to_pause.push_back(h);
            }
        }
    }
    for (uint64_t h : to_close) {
        (void)close_internal(h, "gameplay_entered", true, true);
    }
    for (const auto& [h, grace_ms] : to_grace) {
        const std::string payload = "{\"grace_ms\":" + std::to_string(grace_ms) + "}";
        (void)post_message(h, "ark:gameplay_enter", payload);
    }
    for (uint64_t h : to_pause) {
        if (backend_copy.set_visible) backend_copy.set_visible(h, false);
        if (backend_copy.set_paused) backend_copy.set_paused(h, true);
    }
}

void WebViewService::on_gameplay_ready(uint32_t settle_frames) {
    std::vector<std::pair<uint64_t, uint32_t>> to_emit;
    const int64_t now_ms = steady_now_ms();
    {
        std::lock_guard lock(mutex_);
        for (auto& [h, inst] : views_) {
            if (!inst->waiting_gameplay_ready) continue;
            if (settle_frames > 0) {
                if (inst->gameplay_ready_settle_frames == 0) {
                    inst->gameplay_ready_settle_frames = settle_frames;
                }
            } else {
                inst->waiting_gameplay_ready = false;
                inst->gameplay_ready_settle_frames = 0;
                inst->gameplay_grace_deadline_ms = now_ms + static_cast<int64_t>(inst->gameplay_exit_grace_ms);
                to_emit.emplace_back(h, inst->gameplay_exit_grace_ms);
            }
        }
    }
    for (const auto& [h, grace_ms] : to_emit) {
        const std::string payload = "{\"grace_ms\":" + std::to_string(grace_ms) + "}";
        (void)post_message(h, "ark:gameplay_enter", payload);
    }
}

void WebViewService::on_frame() {
    std::vector<std::pair<uint64_t, uint32_t>> ready_emit;
    std::vector<uint64_t> expired;
    const int64_t now_ms = steady_now_ms();
    {
        std::lock_guard lock(mutex_);
        for (auto& [h, inst] : views_) {
            if (inst->waiting_gameplay_ready && inst->gameplay_ready_settle_frames > 0) {
                --inst->gameplay_ready_settle_frames;
                if (inst->gameplay_ready_settle_frames == 0) {
                    inst->waiting_gameplay_ready = false;
                    inst->gameplay_grace_deadline_ms = now_ms + static_cast<int64_t>(inst->gameplay_exit_grace_ms);
                    ready_emit.emplace_back(h, inst->gameplay_exit_grace_ms);
                    continue;
                }
            }
            if (inst->gameplay_grace_armed && now_ms >= inst->gameplay_grace_deadline_ms) {
                expired.push_back(h);
            }
        }
    }
    for (const auto& [h, grace_ms] : ready_emit) {
        const std::string payload = "{\"grace_ms\":" + std::to_string(grace_ms) + "}";
        (void)post_message(h, "ark:gameplay_enter", payload);
    }
    for (uint64_t h : expired) {
        (void)close_internal(h, "gameplay_entered", true, true);
    }
}

void WebViewService::on_scene_exit(std::string_view /*scene_name*/, bool active_game, ArkNodeHandle root) {
    if (active_game) {
        in_gameplay_.store(false, std::memory_order_release);
        std::vector<std::pair<uint64_t, bool>> to_resume;
        WebViewBackend backend_copy;
        {
            std::lock_guard lock(mutex_);
            backend_copy = backend_;
            for (auto& [h, inst] : views_) {
                if (inst->paused_for_gameplay) {
                    inst->paused_for_gameplay = false;
                    to_resume.emplace_back(h, inst->visible);
                }
            }
        }
        for (const auto& [h, was_visible] : to_resume) {
            if (backend_copy.set_paused) backend_copy.set_paused(h, false);
            if (was_visible && backend_copy.set_visible) backend_copy.set_visible(h, true);
        }
    }

    if (root != kInvalidNodeHandle) {
        std::vector<uint64_t> bound_views;
        {
            std::lock_guard lock(mutex_);
            for (const auto& [h, inst] : views_) {
                if (inst->host_scene_root == root) {
                    bound_views.push_back(h);
                }
            }
        }
        for (uint64_t h : bound_views) {
            (void)close_internal(h, "scene_exited", true, false);
        }
    }
}

void WebViewService::unregister_mod(std::string_view owner_mod_id) {
    (void)close_all_for_mod(owner_mod_id, "mod_unloaded");
}

WebViewAssetResponse WebViewService::resolve_asset(uint64_t handle, std::string_view raw_url) const {
    std::string req_mod_id;
    std::string rel_path;
    if (!parse_virtual_url(raw_url, req_mod_id, rel_path)) {
        return make_error_response(403, "Blocked non-local or malformed WebView URL");
    }

    std::shared_ptr<ViewInstance> inst;
    core::IVfsFacet* vfs_copy = nullptr;
    std::function<bool(std::string_view, std::string&)> bundle_reader;
    {
        std::lock_guard lock(mutex_);
        const auto it = views_.find(handle);
        if (it == views_.end()) {
            return make_error_response(404, "WebView handle not found");
        }
        inst = it->second;
        vfs_copy = vfs_;
        bundle_reader = backend_.read_host_bundle_asset;
    }

    if (req_mod_id != inst->owner_mod_id) {
        // Android virtual host uses `https://ark-mod.invalid/<mod_id>/...`, so a mod page using
        // root-relative `/_ark/vfs/...` or `/_data/...` resolves to `https://ark-mod.invalid/_ark/...`.
        // Safely scope those reserved virtual mount prefixes back to the owning WebView instance.
        const std::string lower_url = ascii_lower(raw_url);
        if (lower_url.starts_with("https://ark-mod.invalid/") &&
            (req_mod_id == "_ark" || req_mod_id == "_data")) {
            rel_path = req_mod_id + "/" + rel_path;
            req_mod_id = inst->owner_mod_id;
        } else {
            return make_error_response(403, "Cross-mod asset request denied");
        }
    }

    const auto maybe_inject_bootstrap = [&](WebViewAssetResponse& resp) {
        if (resp.status_code == 200 && rel_path == inst->entry_path &&
            !inst->bootstrap_js.empty() && resp.mime_type.starts_with("text/html")) {
            resp.body = inject_bootstrap_into_html(std::move(resp.body), inst->bootstrap_js);
        }
    };

    /* 1. In-memory mounted virtual files (inline HTML, built-in settings UI, dynamic buffers) */
    {
        std::lock_guard lock(mutex_);
        const auto vit = inst->virtual_files.find(rel_path);
        if (vit != inst->virtual_files.end()) {
            WebViewAssetResponse ok;
            ok.status_code = 200;
            ok.mime_type = vit->second.mime_type.empty() ? mime_type_for_path(rel_path) : vit->second.mime_type;
            ok.csp_header = strict_csp_header();
            ok.body = vit->second.content;
            maybe_inject_bootstrap(ok);
            return ok;
        }
    }

    /* 2. Controlled read-only VFS / game media route: /_ark/vfs/<rel> */
    constexpr std::string_view kVfsPrefix = "_ark/vfs/";
    if (rel_path.starts_with(kVfsPrefix)) {
        if (!inst->allow_vfs_assets || !inst->caller_has_vfs_cap) {
            return make_error_response(403, "VFS media route not authorized for this WebView");
        }
        const std::string_view vfs_rel = std::string_view(rel_path).substr(kVfsPrefix.size());
        std::string clean_vfs;
        if (!normalize_relative_asset_path(vfs_rel, clean_vfs) || !is_allowed_vfs_media_extension(clean_vfs)) {
            return make_error_response(403, "VFS asset extension blocked (media whitelist only)");
        }

        std::string bytes;
        if (vfs_copy) {
            if (const auto resolved = vfs_copy->vfs().resolve(clean_vfs);
                resolved && !resolved->is_virtual_alias && !resolved->host_path.empty()) {
                std::error_code ec;
                const fs::path hp = core::path_from_utf8(resolved->host_path);
                const auto sz = fs::file_size(hp, ec);
                if (!ec && fs::is_regular_file(hp, ec) && sz <= kMaxVfsMediaBytes) {
                    std::ifstream ifs(hp, std::ios::binary);
                    if (ifs) {
                        bytes.resize(static_cast<size_t>(sz));
                        if (sz == 0 || ifs.read(bytes.data(), static_cast<std::streamsize>(sz))) {
                            WebViewAssetResponse ok;
                            ok.status_code = 200;
                            ok.mime_type = mime_type_for_path(clean_vfs);
                            ok.csp_header = strict_csp_header();
                            ok.body = std::move(bytes);
                            return ok;
                        }
                    }
                }
            }
        }
        if (bundle_reader && bundle_reader(clean_vfs, bytes) && bytes.size() <= kMaxVfsMediaBytes) {
            WebViewAssetResponse ok;
            ok.status_code = 200;
            ok.mime_type = mime_type_for_path(clean_vfs);
            ok.csp_header = strict_csp_header();
            ok.body = std::move(bytes);
            return ok;
        }
        return make_error_response(404, "VFS media asset not found");
    }

    if (is_blocked_asset_extension(rel_path)) {
        return make_error_response(403, "Blocked executable or script extension");
    }

    /* 3. Mod private storage read-only route: /_data/<rel> */
    constexpr std::string_view kDataPrefix = "_data/";
    if (rel_path.starts_with(kDataPrefix)) {
        const std::string_view data_rel = std::string_view(rel_path).substr(kDataPrefix.size());
        std::string bytes;
        std::string err;
        if (read_confined_file(inst->mod_files_root, data_rel, kMaxAssetBytes, bytes, err)) {
            WebViewAssetResponse ok;
            ok.status_code = 200;
            ok.mime_type = mime_type_for_path(data_rel);
            ok.csp_header = strict_csp_header();
            ok.body = std::move(bytes);
            return ok;
        }
        return make_error_response(err.find("escapes") != std::string::npos ? 403 : 404, err);
    }

    /* 4. Embedded virtual file reader (e.g. built-in ark.mod_manager bundle) */
    if (inst->virtual_file_reader) {
        std::string bytes;
        if (inst->virtual_file_reader(rel_path, bytes) && bytes.size() <= kMaxAssetBytes) {
            WebViewAssetResponse ok;
            ok.status_code = 200;
            ok.mime_type = mime_type_for_path(rel_path);
            ok.csp_header = strict_csp_header();
            ok.body = std::move(bytes);
            maybe_inject_bootstrap(ok);
            return ok;
        }
    }

    /* 5. Owning Mod install directory (strict canonical containment) */
    std::string bytes;
    std::string err;
    if (read_confined_file(inst->mod_root_dir, rel_path, kMaxAssetBytes, bytes, err)) {
        WebViewAssetResponse ok;
        ok.status_code = 200;
        ok.mime_type = mime_type_for_path(rel_path);
        ok.csp_header = strict_csp_header();
        ok.body = std::move(bytes);
        maybe_inject_bootstrap(ok);
        return ok;
    }
    return make_error_response(err.find("escapes") != std::string::npos ? 403 : 404, err);
}

void WebViewService::run_on_main(std::string_view owner_mod_id, std::function<void()> fn) {
    if (!fn || shutting_down_.load(std::memory_order_acquire)) return;
    MainThreadDispatcher* mt = nullptr;
    {
        std::lock_guard lock(mutex_);
        mt = main_thread_;
    }
    if (mt) {
        (void)mt->post(std::move(fn), owner_mod_id);
    } else {
        fn();
    }
}

void WebViewService::post_js_message(uint64_t handle, std::string raw_json) {
    if (raw_json.empty() || raw_json.size() > kMaxMessageBytes) return;
    const std::string owner = owner_of(handle);
    if (owner.empty()) return;
    run_on_main(owner, [this, handle, msg = std::move(raw_json)]() {
        dispatch_js_message_on_main(handle, msg);
    });
}

void WebViewService::dispatch_js_message_on_main(uint64_t handle, const std::string& raw_json) {
    if (shutting_down_.load(std::memory_order_acquire)) return;
    auto parsed = core::json::parse(raw_json);
    if (!parsed || !parsed->is_obj()) return;

    const auto* type_val = parsed->find("type");
    if (!type_val || !type_val->is_str()) return;
    const std::string type = type_val->as_str();

    std::shared_ptr<ViewInstance> inst;
    {
        std::lock_guard lock(mutex_);
        const auto it = views_.find(handle);
        if (it == views_.end()) return;
        inst = it->second;
    }

    if (type == "ready") {
        bool should_fire = false;
        {
            std::lock_guard lock(mutex_);
            if (!inst->ready_fired) {
                inst->ready_fired = true;
                should_fire = true;
            }
        }
        if (should_fire && inst->callbacks.on_ready) {
            inst->callbacks.on_ready(handle);
        }
        return;
    }

    if (type == "close") {
        std::string reason = "user_close";
        if (const auto* rv = parsed->find("reason"); rv && rv->is_str() && !rv->as_str().empty()) {
            reason = rv->as_str();
        }
        (void)close_internal(handle, reason, true, true);
        return;
    }

    if (type == "emit") {
        const auto* ev_val = parsed->find("event");
        if (!ev_val || !ev_val->is_str()) return;
        const std::string ev_name = ev_val->as_str();
        std::string payload_json = "null";
        if (const auto* pv = parsed->find("payload")) {
            payload_json = core::json::serialize(*pv);
        }
        if (inst->callbacks.on_message) {
            inst->callbacks.on_message(handle, ev_name, payload_json);
        }
        return;
    }

    if (type == "invoke") {
        const auto* id_val = parsed->find("id");
        const auto* method_val = parsed->find("method");
        if (!id_val || !method_val || !method_val->is_str()) return;
        const int64_t raw_id = id_val->as_int(0);
        if (raw_id <= 0) return;
        const uint64_t req_id = static_cast<uint64_t>(raw_id);
        const std::string method = method_val->as_str();
        std::string payload_json = "null";
        if (const auto* pv = parsed->find("payload")) {
            payload_json = core::json::serialize(*pv);
        }
        if (inst->callbacks.on_invoke) {
            inst->callbacks.on_invoke(handle, req_id, method, payload_json);
        } else {
            (void)reply(handle, req_id, false, "No invoke handler registered");
        }
    }
}

void WebViewService::post_closed(uint64_t handle, std::string reason) {
    const std::string owner = owner_of(handle);
    if (owner.empty()) return;
    run_on_main(owner, [this, handle, r = std::move(reason)]() {
        (void)close_internal(handle, r.empty() ? "platform_closed" : r, false, true);
    });
}

void WebViewService::post_back_pressed(uint64_t handle) {
    const std::string owner = owner_of(handle);
    if (owner.empty()) return;
    run_on_main(owner, [this, handle]() {
        bool should_close = false;
        {
            std::lock_guard lock(mutex_);
            const auto it = views_.find(handle);
            if (it == views_.end()) return;
            should_close = it->second->close_on_back;
        }
        if (should_close) {
            (void)close_internal(handle, "back_pressed", true, true);
        } else {
            (void)post_message(handle, "ark:back", "{}");
        }
    });
}

void WebViewService::post_render_process_gone(uint64_t handle, bool crashed) {
    const std::string owner = owner_of(handle);
    if (owner.empty()) return;
    log(ARK_LOG_WARN,
        std::string("WebView render process gone for mod '") + owner + "' (crashed=" + (crashed ? "1" : "0") + ")");
    run_on_main(owner, [this, handle, crashed]() {
        (void)close_internal(handle, crashed ? "render_process_crashed" : "render_process_killed", false, true);
    });
}

void WebViewService::log(ArkLogLevel level, std::string_view msg) const {
    if (logger_) {
        logger_->log(level, "WebView", msg);
    }
}

} // namespace ark::runtime
