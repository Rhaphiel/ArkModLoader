#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include "ark_geometry_api.h"
#include "host/node_handle.hpp"
#include "platform_bridge/platform_input_port.hpp"
#include "ui_service/ui_bridge_port.hpp"

namespace ark::runtime {

struct DesignRect {
    float cx = 0.0f;      /* Center X in design space (e.g. 1280x720) */
    float cy = 0.0f;      /* Center Y in design space (bottom-up) */
    float width = 0.0f;
    float height = 0.0f;

    [[nodiscard]] bool contains(float x, float y) const noexcept {
        const float hw = width * 0.5f;
        const float hh = height * 0.5f;
        return x >= (cx - hw) && x <= (cx + hw) && y >= (cy - hh) && y <= (cy + hh);
    }
};

using ButtonClickCallback = std::function<void()>;
using ButtonPressCallback = std::function<void(bool pressed)>;
using ScrollDeltaCallback = std::function<void(float delta_y)>;
using Drag2DCallback = std::function<void(int phase /*0=begin,1=move,2=end*/, float x, float y, float dx, float dy)>;
using Drag2DFilterCallback = std::function<bool(int phase /*0=begin,1=move,2=end*/, float x, float y, float dx, float dy)>;
struct ForwardedTouchObserver {
    void (*callback)(ArkTrackTouchPhase phase, int64_t id, float x, float y, void* user_data) = nullptr;
    void* user_data = nullptr;
    explicit operator bool() const noexcept { return callback != nullptr; }
};

struct GameplayTouchFilter {
    void (*intercept)(ArkTrackTouchPhase phase, int count, const int64_t* ids,
                      const float* design_xs, const float* design_ys,
                      uint64_t* out_consumed_mask, void* user_data) = nullptr;
    void (*pre_forward)(ArkTrackTouchPhase phase, void* user_data) = nullptr;
    void (*post_forward)(ArkTrackTouchPhase phase, void* user_data) = nullptr;
    void* user_data = nullptr;
};

struct ModalOptions {
    void* owner_scene = nullptr;
    std::string owner_mod_id;
    bool block_back_key = true;
    std::vector<ArkNodeHandle> allow_nodes;
    std::function<void()> on_back_key;
};

struct GameInputBlockOptions {
    bool block_touch = true;
    bool block_back_key = true;
    bool block_keyboard = true;
    bool allow_ui_overlays = true;
};

using KeyEventCallback = std::function<bool(const PlatformKeyEvent& ev)>;
using SliderChangeCallback = std::function<void(float value, int phase)>;

/**
 * Narrow Pure-Virtual Service Port for Touch & Modal Overlay Routing (`touch`).
 */
class ITouchRouterPort {
public:
    static constexpr std::string_view kPortName = "ITouchRouterPort";

    virtual ~ITouchRouterPort() = default;

    virtual bool set_forwarded_touch_observer(ForwardedTouchObserver observer) = 0;
    virtual bool set_gameplay_touch_filter(GameplayTouchFilter filter) = 0;
    [[nodiscard]] virtual GameplayTouchFilter gameplay_touch_filter() const = 0;

    virtual uint64_t register_button(std::string mod_id,
                                     void* owner_scene,
                                     ArkNodeHandle visual_handle,
                                     DesignRect fallback_rect,
                                     bool modal_only,
                                     ButtonClickCallback on_click,
                                     ButtonPressCallback on_press = nullptr) = 0;

    virtual uint64_t register_scroll_area(std::string mod_id,
                                          void* owner_scene,
                                          ArkNodeHandle bounds_handle,
                                          DesignRect fallback_rect,
                                          bool modal_only,
                                          ScrollDeltaCallback on_scroll) = 0;

    virtual uint64_t register_drag_area(std::string mod_id,
                                        void* owner_scene,
                                        ArkNodeHandle bounds_handle,
                                        DesignRect fallback_rect,
                                        bool modal_only,
                                        Drag2DCallback on_drag) = 0;

    virtual uint64_t register_drag_area_filter(std::string mod_id,
                                               void* owner_scene,
                                               ArkNodeHandle bounds_handle,
                                               DesignRect fallback_rect,
                                               bool modal_only,
                                               Drag2DFilterCallback on_drag) = 0;

    virtual bool unregister_button(uint64_t button_id) = 0;
    virtual bool unregister_scroll_area(uint64_t scroll_id) = 0;
    virtual size_t unregister_mod(std::string_view mod_id) = 0;
    virtual size_t cleanup_scene(void* scene_ptr) = 0;

    virtual void push_modal(std::string modal_id, void* owner_scene = nullptr, std::string owner_mod_id = {}) = 0;
    virtual void push_modal_ex(std::string modal_id, ModalOptions opts) {
        push_modal(std::move(modal_id), opts.owner_scene, std::move(opts.owner_mod_id));
    }
    virtual void pop_modal(std::string_view modal_id) = 0;
    [[nodiscard]] virtual bool has_active_modal() const = 0;

    virtual bool set_game_input_blocked(std::string_view mod_id,
                                        bool blocked,
                                        GameInputBlockOptions opts = {}) {
        (void)mod_id; (void)blocked; (void)opts;
        return false;
    }
    [[nodiscard]] virtual bool is_game_input_blocked() const { return false; }

    virtual uint64_t register_key_listener(std::string mod_id,
                                           KeyEventCallback cb,
                                           int32_t priority = 0,
                                           std::vector<std::string> scene_filters = {}) {
        (void)mod_id; (void)cb; (void)priority; (void)scene_filters;
        return 0;
    }
    virtual bool unregister_key_listener(uint64_t listener_id) {
        (void)listener_id;
        return false;
    }
    virtual bool dispatch_key_event(const PlatformKeyEvent& ev) {
        (void)ev;
        return false;
    }
    virtual uint64_t bind_slider(std::string mod_id,
                                 ArkNodeHandle slider_h,
                                 DesignRect fallback_rect,
                                 bool modal_only,
                                 SliderChangeCallback on_change) {
        (void)mod_id; (void)slider_h; (void)fallback_rect; (void)modal_only; (void)on_change;
        return 0;
    }
    virtual void set_active_scene(std::string_view scene_name) { (void)scene_name; }
    virtual bool simulate_native_tap_node(ArkNodeHandle node_handle) {
        (void)node_handle;
        return false;
    }
};

} // namespace ark::runtime
