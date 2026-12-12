#ifndef ARK_HOST_LIFECYCLE_API_H
#define ARK_HOST_LIFECYCLE_API_H

/* AUTO-GENERATED from sdk/idl/host_lifecycle.yaml via tools/sdk_idl.py (M8.6). */
/* Do not edit manually; update the IDL and run `python tools/sdk_idl.py`. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "ark_api.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Layered Host Scene & Frame Lifecycle ModBus service (`"ark"`, `"lifecycle"`, ADR-005).
 * Discovered via `host->import_mod_api("ark", "lifecycle", ARK_HOST_LIFECYCLE_API_VERSION, &exp)`.
 */

#define ARK_HOST_LIFECYCLE_API_MOD_ID "ark"
#define ARK_HOST_LIFECYCLE_API_NAME "lifecycle"
#define ARK_HOST_LIFECYCLE_API_VERSION 0x00010001u

typedef struct ArkHostLifecycleAPI {
    uint32_t api_version;
    uint32_t struct_size;

    uint64_t (*subscribe_scene_enter)(const ArkModContext* ctx, ArkSceneCallback cb, void* user_data);
    void (*unsubscribe_scene_enter)(const ArkModContext* ctx, uint64_t handle);
    uint64_t (*subscribe_scene_exit)(const ArkModContext* ctx, ArkSceneCallback cb, void* user_data);
    void (*unsubscribe_scene_exit)(const ArkModContext* ctx, uint64_t handle);
    bool (*is_scene_handle_valid)(ArkSceneHandle handle);
    uint64_t (*subscribe_frame_tick)(const ArkModContext* ctx, ArkFrameTickCallback cb, void* user_data);
    void (*unsubscribe_frame_tick)(const ArkModContext* ctx, uint64_t handle);
    uint64_t (*subscribe_scene_init)(const ArkModContext* ctx, ArkSceneCallback cb, void* user_data);
    void (*unsubscribe_scene_init)(const ArkModContext* ctx, uint64_t handle);
} ArkHostLifecycleAPI;

#ifdef __cplusplus
}
#endif

#endif /* ARK_HOST_LIFECYCLE_API_H */
