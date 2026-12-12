#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include "ark/core/native_event_bridge.hpp"
#include "ark/core/scene_handle_table.hpp"
#include "host/runtime_events.hpp"
#include "host/scene_events.hpp"
#include "host/typed_event_bus.hpp"

namespace ark::runtime {

/**
 * Runtime-layer C-ABI scene & frame event projection adapter bound directly to `TypedEventBus`.
 *
 * Implements `core::INativeEventBridge` so `ArkLoader` / `HostApiExporter` stay completely free
 * of event-dispatch inversion while native mods receive generation-checked `ArkSceneHandle`
 * notifications and zero-copy Copy-on-Write frame ticks projected from the single runtime bus.
 */
class CAbiEventProjection final : public core::INativeEventBridge {
public:
    CAbiEventProjection() = default;
    ~CAbiEventProjection() override { unbind(); }

    CAbiEventProjection(const CAbiEventProjection&) = delete;
    CAbiEventProjection& operator=(const CAbiEventProjection&) = delete;

    void bind(TypedEventBus& bus, core::SceneHandleTable* scene_handles);
    void unbind();

    uint64_t subscribe_scene_enter(uint64_t owner_id,
                                   std::string_view mod_id,
                                   ArkSceneCallback cb,
                                   void* user_data) override;
    void unsubscribe_scene_enter(uint64_t owner_id, uint64_t handle) override;

    uint64_t subscribe_scene_init(uint64_t owner_id,
                                   std::string_view mod_id,
                                   ArkSceneCallback cb,
                                   void* user_data) override;
    void unsubscribe_scene_init(uint64_t owner_id, uint64_t handle) override;

    uint64_t subscribe_scene_exit(uint64_t owner_id,
                                  std::string_view mod_id,
                                  ArkSceneCallback cb,
                                  void* user_data) override;
    void unsubscribe_scene_exit(uint64_t owner_id, uint64_t handle) override;

    uint64_t subscribe_frame_tick(uint64_t owner_id,
                                  std::string_view mod_id,
                                  ArkFrameTickCallback cb,
                                  void* user_data) override;
    void unsubscribe_frame_tick(uint64_t owner_id, uint64_t handle) override;

    void remove_subscriptions_for_owner(uint64_t owner_id) override;

    [[nodiscard]] size_t frame_subscriber_count() const noexcept {
        return frame_sub_count_.load(std::memory_order_acquire);
    }
    [[nodiscard]] size_t scene_enter_subscriber_count() const noexcept {
        return scene_enter_sub_count_.load(std::memory_order_acquire);
    }
    [[nodiscard]] size_t scene_exit_subscriber_count() const noexcept {
        return scene_exit_sub_count_.load(std::memory_order_acquire);
    }
    [[nodiscard]] ArkSceneHandle last_entered_scene_handle() const noexcept {
        return last_entered_scene_handle_.load(std::memory_order_acquire);
    }

    void clear_subscriptions();

private:
    struct SceneSubscription {
        uint64_t handle = 0;
        ArkSceneCallback cb = nullptr;
        void* user_data = nullptr;
        uint64_t native_owner = 0;
        std::string mod_id;
    };
    struct FrameSubscription {
        uint64_t handle = 0;
        ArkFrameTickCallback cb = nullptr;
        void* user_data = nullptr;
        uint64_t native_owner = 0;
        std::string mod_id;
    };

    static void on_scene_enter_raw(void* ctx, const SceneEnterEvent& ev);
    static void on_scene_init_raw(void* ctx, const SceneInitEvent& ev);
    static void on_scene_exit_raw(void* ctx, const SceneExitEvent& ev);
    static void on_frame_tick_raw(void* ctx, const FrameTickEvent& ev);

    void handle_scene_enter(const RuntimeSceneEvent& ev);
    void handle_scene_init(const RuntimeSceneEvent& ev);
    void handle_scene_exit(const RuntimeSceneEvent& ev);
    void handle_frame_tick(float dt);

    EventSubscriptionScope bus_subs_;
    std::atomic<core::SceneHandleTable*> scene_handles_{nullptr};
    std::atomic<ArkSceneHandle> last_entered_scene_handle_{ARK_INVALID_SCENE_HANDLE};

    mutable std::mutex mutex_;
    std::vector<SceneSubscription> scene_enter_subs_;
    std::shared_ptr<const std::vector<SceneSubscription>> scene_enter_snapshot_;
    std::atomic<size_t> scene_enter_sub_count_{0};

    std::vector<SceneSubscription> scene_init_subs_;
    std::shared_ptr<const std::vector<SceneSubscription>> scene_init_snapshot_;
    std::atomic<size_t> scene_init_sub_count_{0};

    std::vector<SceneSubscription> scene_exit_subs_;
    std::shared_ptr<const std::vector<SceneSubscription>> scene_exit_snapshot_;
    std::atomic<size_t> scene_exit_sub_count_{0};

    std::vector<FrameSubscription> frame_subs_;
    std::shared_ptr<const std::vector<FrameSubscription>> frame_subs_snapshot_;
    std::atomic<size_t> frame_sub_count_{0};

    uint64_t next_sub_handle_ = 1;
};

} // namespace ark::runtime
