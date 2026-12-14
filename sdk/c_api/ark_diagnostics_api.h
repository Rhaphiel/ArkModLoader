#ifndef ARK_DIAGNOSTICS_API_H
#define ARK_DIAGNOSTICS_API_H

/* AUTO-GENERATED from sdk/idl/diagnostics.yaml via tools/sdk_idl.py (M8.6). */
/* Do not edit manually; update the IDL and run `python tools/sdk_idl.py`. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ARK_DIAGNOSTICS_API_MOD_ID "ark"
#define ARK_DIAGNOSTICS_API_NAME "diagnostics"
#define ARK_DIAGNOSTICS_API_VERSION 0x00010001u

typedef struct ArkDiagnosticsStatus {
    uint32_t struct_size;
    uint32_t pending_count;
    uint8_t auto_upload;
    uint8_t previous_crash_detected;
    uint8_t safe_mode;
    uint8_t upload_in_flight;
    char session_id[40];
    char previous_session_id[40];
    char server_url[256];
    char upload_state[256];
    char last_export_path[512];
} ArkDiagnosticsStatus;

typedef struct ArkDiagnosticsAPI {
    uint32_t api_version;
    uint32_t struct_size;

    bool (*get_status)(ArkDiagnosticsStatus* out_status);
    bool (*record_section)(const char* section, const char* text, char* out_err, size_t out_err_cap);
    bool (*export_logs)(char* out_path, size_t out_path_cap, char* out_notice, size_t out_notice_cap);
    bool (*configure_uploader)(const char* server_url, const char* upload_token, bool auto_upload, char* out_err, size_t out_err_cap);
    bool (*trigger_upload_now)(char* out_err, size_t out_err_cap);
    bool (*queue_crash_report)(const char* reason, char* out_report_id, size_t out_id_cap, char* out_err, size_t out_err_cap);
    bool (*export_logs_to_dir)(const char* dest_dir, char* out_path, size_t out_path_cap, char* out_notice, size_t out_notice_cap);
    bool (*set_export_dir)(const char* dest_dir, char* out_err, size_t out_err_cap);
    bool (*get_export_dir)(char* out_dir, size_t out_dir_cap);
} ArkDiagnosticsAPI;

#ifdef __cplusplus
}
#endif

#endif /* ARK_DIAGNOSTICS_API_H */
