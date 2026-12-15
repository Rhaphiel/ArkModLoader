#ifndef ARK_WEBVIEW_API_H
#define ARK_WEBVIEW_API_H

/* AUTO-GENERATED from sdk/idl/webview.yaml via tools/sdk_idl.py (M8.6). */
/* Do not edit manually; update the IDL and run `python tools/sdk_idl.py`. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Sandboxed Offline OS WebView ModBus service (`"ark"`, `"webview"`).
 * Provides Android `android.webkit.WebView` and iOS `WKWebView` overlays strictly confined to
 * local Mod assets with offline CSP enforcement, async JSON-RPC bridging, Safe Mode & gameplay
 * isolation, and automatic per-mod teardown.
 */

#define ARK_WEBVIEW_API_MOD_ID "ark"
#define ARK_WEBVIEW_API_NAME "webview"
#define ARK_WEBVIEW_API_VERSION 0x00010000u

typedef enum ArkWebViewMode {
    ARK_WEBVIEW_MODE_MODAL = 0,
    ARK_WEBVIEW_MODE_FULLSCREEN = 1,
    ARK_WEBVIEW_MODE_PANEL = 2,
    ARK_WEBVIEW_MODE_SCENE = 3,
    ARK_WEBVIEW_MODE_HYBRID_SCENE = 4
} ArkWebViewMode;

typedef struct ArkWebViewStatus {
    uint32_t struct_size;
    uint32_t active_count;
    uint32_t max_concurrent;
    uint8_t backend_available;
    uint8_t in_gameplay;
    uint8_t safe_mode;
    uint8_t reserved0;
} ArkWebViewStatus;

typedef struct ArkWebViewOpenSpec {
    uint32_t struct_size;
    uint32_t mode;
    float width_ratio;
    float height_ratio;
    uint8_t transparent;
    uint8_t backdrop_dismiss;
    uint8_t close_on_back;
    uint8_t close_on_gameplay;
    uint8_t allow_vfs_assets;
    uint8_t push_scene;
    uint8_t reserved0[2];
    const char* owner_mod_id;
    const char* mod_root_dir;
    const char* entry_path;
    const char* inline_html;
    const char* title;
    const char* initial_data_json;
} ArkWebViewOpenSpec;

typedef void (*ArkWebViewMessageFn)(uint64_t handle, const char* event_name, const char* payload_json, void* user_data);
typedef void (*ArkWebViewInvokeFn)(uint64_t handle, uint64_t req_id, const char* method, const char* payload_json, void* user_data);
typedef void (*ArkWebViewCloseFn)(uint64_t handle, const char* reason, void* user_data);
typedef void (*ArkWebViewReadyFn)(uint64_t handle, void* user_data);

typedef struct ArkWebViewCallbacks {
    uint32_t struct_size;
    uint32_t reserved0;
    ArkWebViewMessageFn on_message;
    ArkWebViewInvokeFn on_invoke;
    ArkWebViewCloseFn on_close;
    ArkWebViewReadyFn on_ready;
    void* user_data;
} ArkWebViewCallbacks;

typedef struct ArkWebViewAPI {
    uint32_t api_version;
    uint32_t struct_size;

    bool (*get_status)(ArkWebViewStatus* out_status);
    uint64_t (*open)(const ArkWebViewOpenSpec* spec, const ArkWebViewCallbacks* callbacks, char* out_err, size_t out_err_cap);
    bool (*close)(uint64_t handle, const char* reason);
    bool (*post_message)(uint64_t handle, const char* event_name, const char* payload_json, char* out_err, size_t out_err_cap);
    bool (*reply)(uint64_t handle, uint64_t req_id, bool ok, const char* payload_or_error_json, char* out_err, size_t out_err_cap);
    bool (*set_visible)(uint64_t handle, bool visible);
    bool (*reload)(uint64_t handle);
    bool (*is_open)(uint64_t handle);
    uint32_t (*close_all_for_mod)(const char* owner_mod_id, const char* reason);
    bool (*mount_virtual_file)(uint64_t handle, const char* rel_path, const char* content_utf8, size_t content_len, const char* mime_type);
    void (*unregister_mod)(const char* owner_mod_id);
} ArkWebViewAPI;

#ifdef __cplusplus
}
#endif

#endif /* ARK_WEBVIEW_API_H */
