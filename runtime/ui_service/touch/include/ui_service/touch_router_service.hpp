#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include "ark/core/native_hook_registry.hpp"
#include "ark/core/rtti_resolver.hpp"
#include "ark_geometry_api.h"
#include "game/views/memory_view.hpp"
#include "ui_service/touch_port.hpp"
#include "ui_service/ui_bridge_port.hpp"

namespace ark::runtime {

/**
 * Cross-Platform Touch & Modal Overlay Router (`TouchRouterService`).
 */
class TouchRouterService : public ITouchRouterPort {
public:
    TouchRouterService(const core::RttiResolver& resolver,
                       core::NativeHookRegistry& hook_registry,
                       IUiBridgePort* bridge = nullptr,
                       core::ILogger* logger = nullptr);
    ~TouchRouterService() override;

    TouchRouterService(const TouchRouterService&) = delete;
    TouchRouterService& operator=(const TouchRouterService&) = delete;

    bool install();
    bool install_on_vtable(void** glview_vtable, size_t slot_count);
    void uninstall();
    [[nodiscard]] bool installed() const noexcept { return installed_; }
    [[nodiscard]] bool native_cancellation_available() const noexcept { return cancel_handle_ != 0; }
    bool set_forwarded_touch_observer(ForwardedTouchObserver observer) override;
    bool set_gameplay_touch_filter(GameplayTouchFilter filter) override;
    [[nodiscard]] GameplayTouchFilter gameplay_touch_filter() const override;
    void observe_forwarded_touches(ArkTrackTouchPhase phase, const void* glview, int count,
                                   const int64_t* ids, const float* xs, const float* ys);
    void track_native_touches(ArkTrackTouchPhase phase, void* glview, int count,
                              const int64_t* ids, const float* xs, const float* ys);

    uint64_t register_button(std::string mod_id,
                             void* owner_scene,
                             ArkNodeHandle visual_handle,
                             DesignRect fallback_rect,
                             bool modal_only,
                             ButtonClickCallback on_click,
                             ButtonPressCallback on_press = nullptr) override;

    uint64_t register_scroll_area(std::string mod_id,
                                  void* owner_scene,
                                  ArkNodeHandle bounds_handle,
                                  DesignRect fallback_rect,
                                  bool modal_only,
                                  ScrollDeltaCallback on_scroll) override;

    uint64_t register_drag_area(std::string mod_id,
                                void* owner_scene,
                                ArkNodeHandle bounds_handle,
                                DesignRect fallback_rect,
                                bool modal_only,
                                Drag2DCallback on_drag) override;

    uint64_t register_drag_area_filter(std::string mod_id,
                                       void* owner_scene,
                                       ArkNodeHandle bounds_handle,
                                       DesignRect fallback_rect,
                                       bool modal_only,
                                       Drag2DFilterCallback on_drag) override;

    bool unregister_button(uint64_t button_id) override;
    bool unregister_scroll_area(uint64_t scroll_id) override;
    size_t unregister_mod(std::string_view mod_id) override;
    size_t cleanup_scene(void* scene_ptr) override;

    void push_modal(std::string modal_id, void* owner_scene = nullptr, std::string owner_mod_id = {}) override;
    void push_modal_ex(std::string modal_id, ModalOptions opts) override;
    void pop_modal(std::string_view modal_id) override;
    [[nodiscard]] bool has_active_modal() const override;

    void bind_platform_input(IPlatformInputPort* platform_input);
    bool set_game_input_blocked(std::string_view mod_id,
                                bool blocked,
                                GameInputBlockOptions opts = {}) override;
    [[nodiscard]] bool is_game_input_blocked() const override;
    [[nodiscard]] bool is_touch_input_blocked() const;

    uint64_t register_key_listener(std::string mod_id,
                                   KeyEventCallback cb,
                                   int32_t priority = 0,
                                   std::vector<std::string> scene_filters = {}) override;
    bool unregister_key_listener(uint64_t listener_id) override;
    bool dispatch_key_event(const PlatformKeyEvent& ev) override;
    uint64_t bind_slider(std::string mod_id,
                         ArkNodeHandle slider_h,
                         DesignRect fallback_rect,
                         bool modal_only,
                         SliderChangeCallback on_change) override;
    void set_active_scene(std::string_view scene_name) override;
    bool simulate_native_tap_node(ArkNodeHandle node_handle) override;

    bool dispatch_design_touch(int phase /*0=begin,1=move,2=end,3=cancel*/, float design_x, float design_y);

    void set_last_design_size(Vec2f size);
    [[nodiscard]] Vec2f last_design_size() const;

    static bool surface_to_design(const void* glview, float sx, float sy,
                                  float& out_dx, float& out_dy,
                                  Vec2f* out_design_size = nullptr,
                                  const bindings::ResolvedBindings* bindings = nullptr) noexcept;

    [[nodiscard]] const bindings::ResolvedBindings& bindings() const noexcept { return bindings_.get(); }

private:
    struct ButtonEntry {
        uint64_t id = 0;
        std::string mod_id;
        void* owner_scene = nullptr;
        ArkNodeHandle handle = kInvalidNodeHandle;
        DesignRect fallback_rect{};
        bool modal_only = false;
        ButtonClickCallback on_click;
        ButtonPressCallback on_press;
    };

    struct ScrollAreaEntry {
        uint64_t id = 0;
        std::string mod_id;
        void* owner_scene = nullptr;
        ArkNodeHandle bounds_handle = kInvalidNodeHandle;
        DesignRect fallback_rect{};
        bool modal_only = false;
        ScrollDeltaCallback on_scroll;
        Drag2DFilterCallback on_drag;
    };

    struct ModalEntry {
        std::string id;
        void* owner_scene = nullptr;
        std::string mod_id;
        bool block_back_key = true;
        std::vector<ArkNodeHandle> allow_nodes;
        std::function<void()> on_back_key;
    };

    struct InputBlockEntry {
        std::string mod_id;
        GameInputBlockOptions opts{};
    };

    struct KeyListenerEntry {
        uint64_t id = 0;
        std::string mod_id;
        int32_t priority = 0;
        std::vector<std::string> scene_filters;
        KeyEventCallback cb;
    };

    [[nodiscard]] DesignRect resolve_rect(ArkNodeHandle h, const DesignRect& fallback) const;
    [[nodiscard]] bool is_handle_interactive(ArkNodeHandle h) const;
    [[nodiscard]] void* running_scene_raw() const noexcept;
    [[nodiscard]] bool is_node_allowed_by_top_modal_locked(ArkNodeHandle h) const;
    void compute_window_block_state_locked(bool& block_touch, bool& block_back, bool& block_kbd) const noexcept;
    void push_window_block_state(IPlatformInputPort* target, bool block_touch, bool block_back, bool block_kbd) const;
    void cancel_native_touches();

    struct NativeTouch {
        int64_t id = 0;
        float x = 0.0f;
        float y = 0.0f;
    };

    const core::RttiResolver& resolver_;
    core::NativeHookRegistry& hook_registry_;
    IUiBridgePort* bridge_ = nullptr;
    IPlatformInputPort* platform_input_ = nullptr;
    core::ILogger* logger_ = nullptr;

    uint64_t begin_handle_ = 0;
    uint64_t move_handle_ = 0;
    uint64_t end_handle_ = 0;
    uint64_t cancel_handle_ = 0;
    bool installed_ = false;
    ForwardedTouchObserver forwarded_touch_observer_{};
    GameplayTouchFilter gameplay_filter_{};
    void* native_touch_view_ = nullptr;
    std::array<NativeTouch, 16> native_touches_{};
    size_t native_touch_count_ = 0;

    mutable std::mutex mutex_;
    std::vector<ButtonEntry> buttons_;
    std::vector<ScrollAreaEntry> scroll_areas_;
    std::vector<ModalEntry> modals_;
    std::vector<InputBlockEntry> input_blocks_;
    std::vector<KeyListenerEntry> key_listeners_;
    std::string active_scene_name_;
    uint64_t next_id_ = 1;

    uint64_t pressed_btn_id_ = 0;
    bool pressed_btn_inside_ = false;
    uint64_t active_scroll_id_ = 0;
    bool scroll_dragging_ = false;
    bool active_drag_began_ = false;
    float touch_start_x_ = 0.0f;
    float touch_start_y_ = 0.0f;
    float touch_last_x_ = 0.0f;
    float touch_last_y_ = 0.0f;
    Vec2f last_design_size_{1280.0f, 720.0f};
    void* (*native_director_get_instance_)() = nullptr;
    bindings::BindingsHolder bindings_{};
};

} // namespace ark::runtime
