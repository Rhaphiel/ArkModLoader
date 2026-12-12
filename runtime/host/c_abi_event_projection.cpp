#include "host/c_abi_event_projection.hpp"

#include <algorithm>
#include <string>

#include "ark/core/crash_breadcrumb.hpp"
#include "ark/core/trace_marker.hpp"

namespace ark::runtime {

void CAbiEventProjection::bind(TypedEventBus& bus, core::SceneHandleTable* scene_handles) {
    bus_subs_.clear();
    scene_handles_.store(scene_handles, std::memory_order_release);
    last_entered_scene_handle_.store(ARK_INVALID_SCENE_HANDLE, std::memory_order_release);

    bus_subs_.subscribe_raw<SceneEnterEvent>(
        bus, &CAbiEventProjection::on_scene_enter_raw, this, event_priority::kSceneEnterCAbiProjection);
    bus_subs_.subscribe_raw<SceneInitEvent>(
        bus, &CAbiEventProjection::on_scene_init_raw, this, event_priority::kSceneInitCAbiProjection);
    bus_subs_.subscribe_raw<SceneExitEvent>(
        bus, &CAbiEventProjection::on_scene_exit_raw, this, event_priority::kSceneExitCAbiProjection);
    bus_subs_.subscribe_raw<FrameTickEvent>(
        bus, &CAbiEventProjection::on_frame_tick_raw, this, event_priority::kFrameCAbiProjection);
}

void CAbiEventProjection::unbind() {
    bus_subs_.clear();
    scene_handles_.store(nullptr, std::memory_order_release);
    clear_subscriptions();
}

uint64_t CAbiEventProjection::subscribe_scene_enter(uint64_t owner_id,
                                                    std::string_view mod_id,
                                                    ArkSceneCallback cb,
                                                    void* user_data) {
    if (!cb) return 0;
    std::lock_guard lock(mutex_);
    const uint64_t handle = next_sub_handle_++;
    scene_enter_subs_.push_back(SceneSubscription{handle, cb, user_data, owner_id, std::string(mod_id)});
    scene_enter_snapshot_ = std::make_shared<const std::vector<SceneSubscription>>(scene_enter_subs_);
    scene_enter_sub_count_.store(scene_enter_subs_.size(), std::memory_order_release);
    return handle;
}

void CAbiEventProjection::unsubscribe_scene_enter(uint64_t owner_id, uint64_t handle) {
    if (handle == 0) return;
    std::lock_guard lock(mutex_);
    const size_t before = scene_enter_subs_.size();
    std::erase_if(scene_enter_subs_, [&](const SceneSubscription& s) {
        return s.handle == handle && s.native_owner == owner_id;
    });
    if (scene_enter_subs_.size() != before) {
        scene_enter_snapshot_ = scene_enter_subs_.empty()
            ? nullptr
            : std::make_shared<const std::vector<SceneSubscription>>(scene_enter_subs_);
        scene_enter_sub_count_.store(scene_enter_subs_.size(), std::memory_order_release);
    }
}

uint64_t CAbiEventProjection::subscribe_scene_init(uint64_t owner_id,
                                                    std::string_view mod_id,
                                                    ArkSceneCallback cb,
                                                    void* user_data) {
    if (!cb) return 0;
    std::lock_guard lock(mutex_);
    const uint64_t handle = next_sub_handle_++;
    scene_init_subs_.push_back(SceneSubscription{handle, cb, user_data, owner_id, std::string(mod_id)});
    scene_init_snapshot_ = std::make_shared<const std::vector<SceneSubscription>>(scene_init_subs_);
    scene_init_sub_count_.store(scene_init_subs_.size(), std::memory_order_release);
    return handle;
}

void CAbiEventProjection::unsubscribe_scene_init(uint64_t owner_id, uint64_t handle) {
    if (handle == 0) return;
    std::lock_guard lock(mutex_);
    const size_t before = scene_init_subs_.size();
    std::erase_if(scene_init_subs_, [&](const SceneSubscription& s) {
        return s.handle == handle && s.native_owner == owner_id;
    });
    if (scene_init_subs_.size() != before) {
        scene_init_snapshot_ = scene_init_subs_.empty()
            ? nullptr
            : std::make_shared<const std::vector<SceneSubscription>>(scene_init_subs_);
        scene_init_sub_count_.store(scene_init_subs_.size(), std::memory_order_release);
    }
}

uint64_t CAbiEventProjection::subscribe_scene_exit(uint64_t owner_id,
                                                   std::string_view mod_id,
                                                   ArkSceneCallback cb,
                                                   void* user_data) {
    if (!cb) return 0;
    std::lock_guard lock(mutex_);
    const uint64_t handle = next_sub_handle_++;
    scene_exit_subs_.push_back(SceneSubscription{handle, cb, user_data, owner_id, std::string(mod_id)});
    scene_exit_snapshot_ = std::make_shared<const std::vector<SceneSubscription>>(scene_exit_subs_);
    scene_exit_sub_count_.store(scene_exit_subs_.size(), std::memory_order_release);
    return handle;
}

void CAbiEventProjection::unsubscribe_scene_exit(uint64_t owner_id, uint64_t handle) {
    if (handle == 0) return;
    std::lock_guard lock(mutex_);
    const size_t before = scene_exit_subs_.size();
    std::erase_if(scene_exit_subs_, [&](const SceneSubscription& s) {
        return s.handle == handle && s.native_owner == owner_id;
    });
    if (scene_exit_subs_.size() != before) {
        scene_exit_snapshot_ = scene_exit_subs_.empty()
            ? nullptr
            : std::make_shared<const std::vector<SceneSubscription>>(scene_exit_subs_);
        scene_exit_sub_count_.store(scene_exit_subs_.size(), std::memory_order_release);
    }
}

uint64_t CAbiEventProjection::subscribe_frame_tick(uint64_t owner_id,
                                                   std::string_view mod_id,
                                                   ArkFrameTickCallback cb,
                                                   void* user_data) {
    if (!cb) return 0;
    std::lock_guard lock(mutex_);
    const uint64_t handle = next_sub_handle_++;
    frame_subs_.push_back(FrameSubscription{handle, cb, user_data, owner_id, std::string(mod_id)});
    frame_subs_snapshot_ = std::make_shared<const std::vector<FrameSubscription>>(frame_subs_);
    frame_sub_count_.store(frame_subs_.size(), std::memory_order_release);
    return handle;
}

void CAbiEventProjection::unsubscribe_frame_tick(uint64_t owner_id, uint64_t handle) {
    if (handle == 0) return;
    std::lock_guard lock(mutex_);
    const size_t before = frame_subs_.size();
    std::erase_if(frame_subs_, [&](const FrameSubscription& s) {
        return s.handle == handle && s.native_owner == owner_id;
    });
    if (frame_subs_.size() != before) {
        frame_subs_snapshot_ = frame_subs_.empty()
            ? nullptr
            : std::make_shared<const std::vector<FrameSubscription>>(frame_subs_);
        frame_sub_count_.store(frame_subs_.size(), std::memory_order_release);
    }
}

void CAbiEventProjection::remove_subscriptions_for_owner(uint64_t owner_id) {
    std::lock_guard lock(mutex_);
    const auto owned = [owner_id](const auto& sub) { return sub.native_owner == owner_id; };

    const size_t enter_before = scene_enter_subs_.size();
    std::erase_if(scene_enter_subs_, owned);
    if (scene_enter_subs_.size() != enter_before) {
        scene_enter_snapshot_ = scene_enter_subs_.empty()
            ? nullptr
            : std::make_shared<const std::vector<SceneSubscription>>(scene_enter_subs_);
        scene_enter_sub_count_.store(scene_enter_subs_.size(), std::memory_order_release);
    }

    const size_t init_before = scene_init_subs_.size();
    std::erase_if(scene_init_subs_, owned);
    if (scene_init_subs_.size() != init_before) {
        scene_init_snapshot_ = scene_init_subs_.empty()
            ? nullptr
            : std::make_shared<const std::vector<SceneSubscription>>(scene_init_subs_);
        scene_init_sub_count_.store(scene_init_subs_.size(), std::memory_order_release);
    }

    const size_t exit_before = scene_exit_subs_.size();
    std::erase_if(scene_exit_subs_, owned);
    if (scene_exit_subs_.size() != exit_before) {
        scene_exit_snapshot_ = scene_exit_subs_.empty()
            ? nullptr
            : std::make_shared<const std::vector<SceneSubscription>>(scene_exit_subs_);
        scene_exit_sub_count_.store(scene_exit_subs_.size(), std::memory_order_release);
    }

    const size_t frame_before = frame_subs_.size();
    std::erase_if(frame_subs_, owned);
    if (frame_subs_.size() != frame_before) {
        frame_subs_snapshot_ = frame_subs_.empty()
            ? nullptr
            : std::make_shared<const std::vector<FrameSubscription>>(frame_subs_);
        frame_sub_count_.store(frame_subs_.size(), std::memory_order_release);
    }
}

void CAbiEventProjection::clear_subscriptions() {
    std::lock_guard lock(mutex_);
    scene_enter_subs_.clear();
    scene_enter_snapshot_.reset();
    scene_enter_sub_count_.store(0u, std::memory_order_release);

    scene_init_subs_.clear();
    scene_init_snapshot_.reset();
    scene_init_sub_count_.store(0u, std::memory_order_release);

    scene_exit_subs_.clear();
    scene_exit_snapshot_.reset();
    scene_exit_sub_count_.store(0u, std::memory_order_release);

    frame_subs_.clear();
    frame_subs_snapshot_.reset();
    frame_sub_count_.store(0u, std::memory_order_release);
    last_entered_scene_handle_.store(ARK_INVALID_SCENE_HANDLE, std::memory_order_release);
}

void CAbiEventProjection::on_scene_enter_raw(void* ctx, const SceneEnterEvent& ev) {
    if (auto* self = static_cast<CAbiEventProjection*>(ctx)) {
        self->handle_scene_enter(ev.scene);
    }
}

void CAbiEventProjection::on_scene_init_raw(void* ctx, const SceneInitEvent& ev) {
    if (auto* self = static_cast<CAbiEventProjection*>(ctx)) {
        self->handle_scene_init(ev.scene);
    }
}

void CAbiEventProjection::on_scene_exit_raw(void* ctx, const SceneExitEvent& ev) {
    if (auto* self = static_cast<CAbiEventProjection*>(ctx)) {
        self->handle_scene_exit(ev.scene);
    }
}

void CAbiEventProjection::on_frame_tick_raw(void* ctx, const FrameTickEvent& ev) {
    if (auto* self = static_cast<CAbiEventProjection*>(ctx)) {
        self->handle_frame_tick(ev.dt);
    }
}

void CAbiEventProjection::handle_scene_enter(const RuntimeSceneEvent& ev) {
    ArkSceneHandle handle = ARK_INVALID_SCENE_HANDLE;
    if (auto* table = scene_handles_.load(std::memory_order_acquire)) {
        handle = table->allocate_handle(ev.name, ev.scene, ev.root);
    }
    last_entered_scene_handle_.store(handle, std::memory_order_release);

    if (scene_enter_sub_count_.load(std::memory_order_acquire) == 0u) return;
    std::shared_ptr<const std::vector<SceneSubscription>> snap;
    {
        std::lock_guard lock(mutex_);
        snap = scene_enter_snapshot_;
    }
    if (!snap || snap->empty()) return;

    std::string owned(ev.name);
    ArkSceneEventInfo info{};
    info.scene_handle = handle;
    info.root_node_handle = ev.root;
    info.scene_name = owned.c_str();
    for (const auto& s : *snap) {
        if (s.cb) {
            core::CrashBreadcrumb::Scope bc(s.mod_id, "native.on_scene_enter");
            s.cb(&info, s.user_data);
        }
    }
}

void CAbiEventProjection::handle_scene_init(const RuntimeSceneEvent& ev) {
    const auto* table = scene_handles_.load(std::memory_order_acquire);
    const auto handle = table ? table->lookup_handle(ev.name, ev.scene, ev.root).handle : ARK_INVALID_SCENE_HANDLE;
    if (scene_init_sub_count_.load(std::memory_order_acquire) == 0u) return;
    std::shared_ptr<const std::vector<SceneSubscription>> snap;
    {
        std::lock_guard lock(mutex_);
        snap = scene_init_snapshot_;
    }
    if (!snap || snap->empty()) return;

    std::string owned(ev.name);
    ArkSceneEventInfo info{};
    info.scene_handle = handle;
    info.root_node_handle = ev.root;
    info.scene_name = owned.c_str();
    for (const auto& s : *snap) {
        if (s.cb) {
            core::CrashBreadcrumb::Scope bc(s.mod_id, "native.on_scene_init");
            s.cb(&info, s.user_data);
        }
    }
}

void CAbiEventProjection::handle_scene_exit(const RuntimeSceneEvent& ev) {
    core::SceneHandleTable::LookupResult lookup{};
    lookup.root_node_handle = ev.root;
    auto* table = scene_handles_.load(std::memory_order_acquire);
    if (table) {
        lookup = table->lookup_handle(ev.name, ev.scene, ev.root);
    }

    if (scene_exit_sub_count_.load(std::memory_order_acquire) != 0u) {
        std::shared_ptr<const std::vector<SceneSubscription>> snap;
        {
            std::lock_guard lock(mutex_);
            snap = scene_exit_snapshot_;
        }
        if (snap && !snap->empty()) {
            std::string owned(ev.name);
            ArkSceneEventInfo info{};
            info.scene_handle = lookup.handle;
            info.root_node_handle = lookup.root_node_handle;
            info.scene_name = owned.c_str();
            for (const auto& s : *snap) {
                if (s.cb) {
                    core::CrashBreadcrumb::Scope bc(s.mod_id, "native.on_scene_exit");
                    s.cb(&info, s.user_data);
                }
            }
        }
    }

    if (table && lookup.slot_index != core::SceneHandleTable::kInvalidSlot) {
        table->retire_slot(lookup.slot_index);
    }
}

void CAbiEventProjection::handle_frame_tick(float dt) {
    if (frame_sub_count_.load(std::memory_order_acquire) == 0u) return;
    core::ScopedTraceSection trace_cabi("ark.cabi.frame");
    std::shared_ptr<const std::vector<FrameSubscription>> snap;
    {
        std::lock_guard lock(mutex_);
        snap = frame_subs_snapshot_;
    }
    if (!snap || snap->empty()) return;
    for (const auto& s : *snap) {
        if (s.cb) {
            core::CrashBreadcrumb::Scope bc(s.mod_id, "native.on_frame");
            core::ScopedTraceSection trace_sub("native.on_frame", s.mod_id);
            s.cb(dt, s.user_data);
        }
    }
}

} // namespace ark::runtime
