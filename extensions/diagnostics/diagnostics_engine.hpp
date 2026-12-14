#pragma once

/**
 * Standalone First-Party Diagnostics & Crash Reporter Extension (`ark.diagnostics`).
 *
 * Compiles strictly against public C-ABI headers under `sdk/c_api/` ONLY.
 * ZERO includes from `core/`, `runtime/`, `bindings/`, or `lua.h`.
 */

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>

#include "ark_api.h"
#include "ark_diagnostics_api.h"
#include "ark_host_lifecycle_api.h"
#include "ark_host_lua_bridge_api.h"
#include "ark_net_api.h"
#include "ark_platform_bridge_api.h"
#include "ark_runtime_services_api.h"

namespace ark_diagnostics_ext {

struct SessionInfo {
    std::string id;
    std::filesystem::path dir;
    int64_t pid = 0;
    int64_t start_ms = 0;
};

class StandaloneDiagnosticsExtension {
public:
    StandaloneDiagnosticsExtension() = default;
    ~StandaloneDiagnosticsExtension();

    bool initialize(const ArkModContext* ctx, const ArkHostAPI* host);
    void shutdown();

    [[nodiscard]] const ArkModContext* mod_context() const noexcept { return ctx_; }
    [[nodiscard]] const ArkHostLuaBridgeAPI* lua_bridge() const noexcept { return lua_bridge_; }
    [[nodiscard]] const ArkDiagnosticsAPI* c_api() const noexcept { return &api_; }

    [[nodiscard]] ArkDiagnosticsStatus status_snapshot() const;
    bool record_section(std::string_view section, std::string_view text, std::string* out_err = nullptr);
    bool export_logs(std::string& out_path, std::string& out_notice);
    bool export_logs_to_dir(std::string_view dest_dir, std::string& out_path, std::string& out_notice);
    bool export_logs_interactive(bool force_picker, std::string* out_notice = nullptr);
    bool set_export_dir(std::string_view dest_dir, std::string* out_err = nullptr);
    [[nodiscard]] std::string get_export_dir() const;
    bool configure_uploader(std::string_view server_url, std::string_view upload_token,
                            bool auto_upload, std::string* out_err = nullptr);
    bool trigger_upload_now(std::string* out_err = nullptr);
    bool queue_crash_report(std::string_view reason, std::string& out_report_id, std::string* out_err = nullptr);

    void on_frame(float dt);

private:
    void init_sessions();
    void load_persisted_config();
    void save_persisted_config();
    void register_mod_settings();
    void check_previous_crash();
    bool write_snapshot(const std::filesystem::path& dest, std::string* out_err);
    void step_uploader(float dt);
    void send_next_chunk_locked();
    void handle_upload_response(const ArkNetResponseView& resp);
    void record_retry_locked(const std::string& why);
    uint32_t count_pending_locked() const;
    static bool is_valid_report_id(std::string_view id) noexcept;
    static bool is_valid_section(std::string_view section) noexcept;
    static std::string generate_hex_id();

    const ArkModContext* ctx_ = nullptr;
    const ArkHostAPI* host_ = nullptr;
    const ArkHostLifecycleAPI* lifecycle_ = nullptr;
    const ArkHostLuaBridgeAPI* lua_bridge_ = nullptr;
    const ArkPlatformBridgeAPI* platform_ = nullptr;
    const ArkNetAPI* net_ = nullptr;
    const ArkRuntimeServicesAPI* services_ = nullptr;

    uint64_t frame_sub_ = 0;
    bool api_exported_ = false;
    bool lua_registered_ = false;
    ArkDiagnosticsAPI api_{};

    mutable std::mutex mutex_;
    std::filesystem::path data_dir_;
    SessionInfo current_{};
    SessionInfo previous_{};
    bool previous_crash_detected_ = false;
    bool safe_mode_ = false;
    bool auto_upload_ = true;
    struct PendingInteractiveExport {
        std::string local_path;
        bool copied_clip = false;
    };
    std::unordered_map<uint64_t, PendingInteractiveExport> pending_exports_;
    std::string server_url_;
    std::string upload_token_;
    std::string upload_state_ = "Idle";
    std::string export_dir_;
    std::string last_export_path_;
    std::shared_ptr<std::atomic<bool>> alive_ = std::make_shared<std::atomic<bool>>(true);

    /* Chunked uploader state machine (compatible with dev.sdk_diagnostics receiver PUT /v1/reports/<id>) */
    bool upload_in_flight_ = false;
    uint64_t active_req_id_ = 0;
    std::string active_report_id_;
    uint64_t active_offset_ = 0;
    uint64_t active_total_size_ = 0;
    float upload_wait_sec_ = 2.0f;
    int32_t consecutive_failures_ = 0;
    float frame_accum_ = 0.0f;
};

StandaloneDiagnosticsExtension* active_extension() noexcept;
bool register_diagnostics_lua_namespace(const ArkModContext* ctx, const ArkHostLuaBridgeAPI* lua);
void unregister_diagnostics_lua_namespace(const ArkModContext* ctx, const ArkHostLuaBridgeAPI* lua);

} // namespace ark_diagnostics_ext
