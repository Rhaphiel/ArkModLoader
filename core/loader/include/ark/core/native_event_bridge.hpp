#pragma once

#include <cstdint>
#include <string_view>

#include "ark_api.h"

namespace ark::core {

/**
 * Pure-virtual host bridge allowing `ArkLoader` / `HostApiExporter` (in `core/`) to forward
 * C-ABI scene and frame lifecycle subscriptions to the runtime-side projection adapter bound
 * directly to `TypedEventBus`, eliminating event-dispatch inversion inside `core/`.
 */
class INativeEventBridge {
public:
    virtual ~INativeEventBridge() = default;

    virtual uint64_t subscribe_scene_enter(uint64_t owner_id,
                                           std::string_view mod_id,
                                           ArkSceneCallback cb,
                                           void* user_data) = 0;
    virtual void unsubscribe_scene_enter(uint64_t owner_id, uint64_t handle) = 0;

    virtual uint64_t subscribe_scene_init(uint64_t owner_id,
                                           std::string_view mod_id,
                                           ArkSceneCallback cb,
                                           void* user_data) = 0;
    virtual void unsubscribe_scene_init(uint64_t owner_id, uint64_t handle) = 0;

    virtual uint64_t subscribe_scene_exit(uint64_t owner_id,
                                          std::string_view mod_id,
                                          ArkSceneCallback cb,
                                          void* user_data) = 0;
    virtual void unsubscribe_scene_exit(uint64_t owner_id, uint64_t handle) = 0;

    virtual uint64_t subscribe_frame_tick(uint64_t owner_id,
                                          std::string_view mod_id,
                                          ArkFrameTickCallback cb,
                                          void* user_data) = 0;
    virtual void unsubscribe_frame_tick(uint64_t owner_id, uint64_t handle) = 0;

    virtual void remove_subscriptions_for_owner(uint64_t owner_id) = 0;
};

} // namespace ark::core
