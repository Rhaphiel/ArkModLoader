#ifndef ARK_PLATFORM_BRIDGE_API_H
#define ARK_PLATFORM_BRIDGE_API_H

/* AUTO-GENERATED from sdk/idl/platform_bridge.yaml via tools/sdk_idl.py (M8.6). */
/* Do not edit manually; update the IDL and run `python tools/sdk_idl.py`. */

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ARK_PLATFORM_BRIDGE_API_MOD_ID "ark"
#define ARK_PLATFORM_BRIDGE_API_NAME "platform_bridge"
#define ARK_PLATFORM_BRIDGE_API_VERSION 0x00010005u

typedef struct ArkFormFieldSpec {
    const char* key;
    const char* label;
    const char* hint;
    const char* initial_value;
    uint8_t is_password;
    uint8_t reserved[7];
} ArkFormFieldSpec;

typedef struct ArkPlatformBridgeStatus {
    int32_t jni_bridge_available;
    int32_t zlib_deflate_available;
    uint32_t pending_requests;
    char store_root[256];
    char staging_root[256];
} ArkPlatformBridgeStatus;

typedef struct ArkAssetStoreRecord {
    char ns[64];
    char item_id[128];
    char revision[64];
    char sha256[65];
    char root_dir[512];
    uint32_t file_count;
    uint64_t total_bytes;
} ArkAssetStoreRecord;

typedef void (*ArkDialogResultFn)(uint64_t req_id, int32_t accepted, const char* text_utf8, void* user_data);
typedef void (*ArkPickerResultFn)(uint64_t req_id, int32_t ok, const char* staged_path, const char* error_utf8, void* user_data);
typedef void (*ArkImageResultFn)(uint64_t req_id, int32_t ok, int32_t width, int32_t height, uint64_t bytes, const char* error_utf8, void* user_data);
typedef void (*ArkPackageUpdateProgressFn)(uint64_t req_id, uint32_t percent, const char* stage_utf8, void* user_data);
typedef void (*ArkPackageUpdateResultFn)(uint64_t req_id, int32_t ok, const char* output_path, const char* message_utf8, void* user_data);

typedef struct ArkHostAppInfo {
    uint32_t struct_size;
    uint32_t reserved0;
    int64_t pid;
    uint64_t available_storage_bytes;
    uint8_t can_request_package_installs;
    uint8_t has_static_bridge;
    uint8_t reserved1[6];
    char platform[32];
    char arch[32];
    char package_id[128];
    char original_bundle_id[128];
    char app_version[64];
    char app_build[64];
    char source_path[512];
    char signing_cert_sha256[65];
    uint8_t reserved2[7];
    char data_root[512];
} ArkHostAppInfo;

typedef struct ArkImageProcessSpec {
    uint32_t struct_size;
    int32_t width;
    int32_t height;
    int32_t quality;
    uint64_t max_input_pixels;
    const char* src_path;
    const char* dst_path;
    const char* fit;
    const char* format;
    const char* bg_color;
} ArkImageProcessSpec;

typedef struct ArkPlaceholderCoverSpec {
    uint32_t struct_size;
    int32_t width;
    int32_t height;
    uint32_t reserved;
    const char* dst_path;
    const char* title;
    const char* subtitle;
    const char* bg_top_color;
    const char* bg_bottom_color;
    const char* accent_color;
    const char* style;
} ArkPlaceholderCoverSpec;

typedef struct ArkSafeAreaInsets {
    float top;
    float bottom;
    float left;
    float right;
} ArkSafeAreaInsets;

typedef struct ArkPlatformBridgeAPI {
    uint32_t api_version;
    uint32_t struct_size;

    void (*get_status)(ArkPlatformBridgeStatus* out_status);
    uint64_t (*show_alert)(const char* owner_mod_id, const char* title, const char* message, const char* ok_label, ArkDialogResultFn cb, void* user_data);
    uint64_t (*show_confirm)(const char* owner_mod_id, const char* title, const char* message, const char* ok_label, const char* cancel_label, ArkDialogResultFn cb, void* user_data);
    uint64_t (*show_text_input)(const char* owner_mod_id, const char* title, const char* hint, const char* initial_text, const char* ok_label, const char* cancel_label, ArkDialogResultFn cb, void* user_data);
    uint64_t (*pick_directory)(const char* owner_mod_id, ArkPickerResultFn cb, void* user_data);
    uint64_t (*pick_file)(const char* owner_mod_id, const char* mime_type, ArkPickerResultFn cb, void* user_data);
    int32_t (*extract_zip_secure)(const char* zip_path, const char* dest_dir, uint32_t* out_file_count, uint64_t* out_total_bytes, char* out_err, size_t out_err_cap);
    int32_t (*sha256_file)(const char* file_path, char out_hex[65], char* out_err, size_t out_err_cap);
    int32_t (*store_commit)(const char* ns, const char* item_id, const char* staged_dir, ArkAssetStoreRecord* out_record, char* out_err, size_t out_err_cap);
    int32_t (*store_get)(const char* ns, const char* item_id, ArkAssetStoreRecord* out_record);
    int32_t (*store_delete)(const char* ns, const char* item_id, char* out_err, size_t out_err_cap);
    uint32_t (*store_gc)(const char* ns, const char* item_id);
    void (*unregister_mod)(const char* owner_mod_id);
    uint64_t (*show_form)(const char* owner_mod_id, const char* title, const char* message, const ArkFormFieldSpec* fields, size_t field_count, const char* ok_label, const char* cancel_label, ArkDialogResultFn cb, void* user_data);
    int32_t (*show_toast)(const char* message, int32_t long_duration);
    uint64_t (*process_image)(const char* owner_mod_id, const ArkImageProcessSpec* spec, ArkImageResultFn cb, void* user_data);
    uint64_t (*render_placeholder_cover)(const char* owner_mod_id, const ArkPlaceholderCoverSpec* spec, ArkImageResultFn cb, void* user_data);
    int32_t (*ed25519_verify_hex)(const char* signature_hex, const char* message, size_t message_len, const char* public_key_hex);
    int32_t (*get_host_app_info)(ArkHostAppInfo* out_info);
    int32_t (*copy_text_to_clipboard)(const char* text_utf8, size_t text_len, char* out_err, size_t out_err_cap);
    int32_t (*share_file)(const char* file_path, const char* mime_type, const char* title, char* out_err, size_t out_err_cap);
    int32_t (*open_url)(const char* url, char* out_err, size_t out_err_cap);
    int32_t (*collect_platform_diagnostics)(const char* session_dir, int64_t prev_pid, int64_t prev_start_ms, int64_t cur_start_ms, int32_t* out_prev_crash, char* out_err, size_t out_err_cap);
    uint64_t (*repackage_and_install_update)(const char* owner_mod_id, const char* spec_json, ArkPackageUpdateProgressFn on_progress, ArkPackageUpdateResultFn on_complete, void* user_data);
    int32_t (*get_safe_area_insets)(ArkSafeAreaInsets* out_insets);
    uint64_t (*export_file_to_directory)(const char* owner_mod_id, const char* src_path, const char* suggested_name, const char* mime_type, ArkPickerResultFn cb, void* user_data);
} ArkPlatformBridgeAPI;

#ifdef __cplusplus
}
#endif

#endif /* ARK_PLATFORM_BRIDGE_API_H */
