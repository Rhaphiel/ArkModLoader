#include "ui_service/touch_router_service.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>

#include "ark/core/signature_resolver.hpp"
#include "game/targets.hpp"
#include "game/views.hpp"

namespace ark::runtime {

namespace {

constexpr std::string_view kHookOwner = "ark:touch_router";
using TouchesFn = void (*)(void* glview, int num, void* ids, float* xs, float* ys,
                           void* zs, float* forces, void* extra);

struct TouchHookState {
    std::atomic<TouchRouterService*> router{nullptr};
    std::atomic<void* const*> next_begin{nullptr};
    std::atomic<void* const*> next_move{nullptr};
    std::atomic<void* const*> next_end{nullptr};
    std::atomic<void* const*> next_cancel{nullptr};
};

TouchHookState& touch_state() {
    static TouchHookState s;
    return s;
}

bool handle_native_touch(ArkTrackTouchPhase phase, void* glview, int num, const void* ids,
                         float* xs, float* ys, uint64_t* out_consumed_mask) {
    if (out_consumed_mask) *out_consumed_mask = 0;
    auto* router = touch_state().router.load(std::memory_order_acquire);
    if (!router) return false;
    if (num > 0 && xs && ys) {
        float dx = xs[0];
        float dy = ys[0];
        Vec2f design_sz{};
        if (TouchRouterService::surface_to_design(glview, xs[0], ys[0], dx, dy, &design_sz, &router->bindings())) {
            if (design_sz.x > 1.0f && design_sz.y > 1.0f) {
                router->set_last_design_size(design_sz);
            }
        } else {
            dx = xs[0] * 0.5f;
            dy = 720.0f - ys[0] * 0.5f;
        }
        if (router->dispatch_design_touch(phase, dx, dy)) {
            return true;
        }
    }
    if (router->has_active_modal() || router->is_touch_input_blocked()) return true;
    const auto* id_arr = static_cast<const int64_t*>(ids);
    router->observe_forwarded_touches(phase, glview, num, id_arr, xs, ys);

    if (num > 0 && id_arr && xs && ys) {
        const auto filter = router->gameplay_touch_filter();
        if (filter.intercept) {
            constexpr int kStackMax = 16;
            const int capped = std::min(num, kStackMax);
            float dxs[kStackMax]{};
            float dys[kStackMax]{};
            int64_t dids[kStackMax]{};
            int valid_n = 0;
            int idx_map[kStackMax]{};
            for (int i = 0; i < capped; ++i) {
                float dx = 0.0f, dy = 0.0f;
                if (TouchRouterService::surface_to_design(glview, xs[i], ys[i], dx, dy, nullptr, &router->bindings())) {
                    dids[valid_n] = id_arr[i];
                    dxs[valid_n] = dx;
                    dys[valid_n] = dy;
                    idx_map[valid_n] = i;
                    ++valid_n;
                }
            }
            if (valid_n > 0) {
                uint64_t local_mask = 0;
                filter.intercept(phase, valid_n, dids, dxs, dys, &local_mask, filter.user_data);
                if (out_consumed_mask && phase == ARK_TRACK_TOUCH_BEGIN && local_mask != 0) {
                    uint64_t mapped = 0;
                    for (int k = 0; k < valid_n; ++k) {
                        if ((local_mask & (1ull << k)) != 0) {
                            mapped |= (1ull << idx_map[k]);
                        }
                    }
                    *out_consumed_mask = mapped;
                }
            }
        }
    }
    return false;
}

void forward_touches_filtered(ArkTrackTouchPhase phase, TouchesFn orig,
                              void* self, int num, void* ids, float* xs, float* ys,
                              void* zs, float* forces, void* extra, uint64_t consumed_mask) {
    if (!orig) return;
    auto* router = touch_state().router.load(std::memory_order_acquire);
    const auto filter = router ? router->gameplay_touch_filter() : GameplayTouchFilter{};

    if (phase == ARK_TRACK_TOUCH_BEGIN && consumed_mask != 0 && num > 0 && ids && xs && ys && num <= 16) {
        int64_t f_ids[16]{};
        float f_xs[16]{};
        float f_ys[16]{};
        float f_forces[16]{};
        const auto* src_ids = static_cast<const int64_t*>(ids);
        int rem = 0;
        for (int i = 0; i < num; ++i) {
            if ((consumed_mask & (1ull << i)) != 0) continue;
            f_ids[rem] = src_ids[i];
            f_xs[rem] = xs[i];
            f_ys[rem] = ys[i];
            if (forces) f_forces[rem] = forces[i];
            ++rem;
        }
        if (rem == 0) return;
        if (filter.pre_forward) filter.pre_forward(phase, filter.user_data);
        if (router) router->track_native_touches(phase, self, rem, f_ids, f_xs, f_ys);
        orig(self, rem, f_ids, f_xs, f_ys, zs, forces ? f_forces : nullptr, extra);
        if (filter.post_forward) filter.post_forward(phase, filter.user_data);
        return;
    }

    if (filter.pre_forward) filter.pre_forward(phase, filter.user_data);
    if (router) router->track_native_touches(phase, self, num, static_cast<const int64_t*>(ids), xs, ys);
    orig(self, num, ids, xs, ys, zs, forces, extra);
    if (filter.post_forward) filter.post_forward(phase, filter.user_data);
}

void hooked_touches_begin(void* self, int num, void* ids, float* xs, float* ys,
                          void* zs, float* forces, void* extra) {
    uint64_t consumed = 0;
    if (handle_native_touch(ARK_TRACK_TOUCH_BEGIN, self, num, ids, xs, ys, &consumed)) return;
    forward_touches_filtered(ARK_TRACK_TOUCH_BEGIN,
                             core::load_chained_next<TouchesFn>(touch_state().next_begin),
                             self, num, ids, xs, ys, zs, forces, extra, consumed);
}

void hooked_touches_move(void* self, int num, void* ids, float* xs, float* ys,
                         void* zs, float* forces, void* extra) {
    if (handle_native_touch(ARK_TRACK_TOUCH_MOVE, self, num, ids, xs, ys, nullptr)) return;
    forward_touches_filtered(ARK_TRACK_TOUCH_MOVE,
                             core::load_chained_next<TouchesFn>(touch_state().next_move),
                             self, num, ids, xs, ys, zs, forces, extra, 0);
}

void hooked_touches_end(void* self, int num, void* ids, float* xs, float* ys,
                        void* zs, float* forces, void* extra) {
    if (handle_native_touch(ARK_TRACK_TOUCH_END, self, num, ids, xs, ys, nullptr)) return;
    forward_touches_filtered(ARK_TRACK_TOUCH_END,
                             core::load_chained_next<TouchesFn>(touch_state().next_end),
                             self, num, ids, xs, ys, zs, forces, extra, 0);
}

void hooked_touches_cancel(void* self, int num, void* ids, float* xs, float* ys,
                           void* zs, float* forces, void* extra) {
    if (auto* router = touch_state().router.load(std::memory_order_acquire)) {
        router->dispatch_design_touch(3, 0.0f, 0.0f);
        const auto* touch_ids = static_cast<const int64_t*>(ids);
        router->track_native_touches(ARK_TRACK_TOUCH_END, self, num, touch_ids, xs, ys);
        router->observe_forwarded_touches(ARK_TRACK_TOUCH_END, self, num, touch_ids, xs, ys);
    }
    if (auto next = core::load_chained_next<TouchesFn>(touch_state().next_cancel)) {
        next(self, num, ids, xs, ys, zs, forces, extra);
    }
}

} // namespace

TouchRouterService::TouchRouterService(const core::RttiResolver& resolver,
                                       core::NativeHookRegistry& hook_registry,
                                       IUiBridgePort* bridge,
                                       core::ILogger* logger)
    : resolver_(resolver), hook_registry_(hook_registry), bridge_(bridge), logger_(logger) {
    bindings_.set_from_image(resolver_.image());
}

TouchRouterService::~TouchRouterService() {
    uninstall();
}

bool TouchRouterService::install() {
    if (installed_) return true;
    core::SignatureResolver sig(resolver_.image());
    if (auto dir_inst = sig.verify_entry(bindings::GameplayRewindSignatures::kDirectorGetInstance)) {
        native_director_get_instance_ = reinterpret_cast<void* (*)()>(*dir_inst);
    }
    const auto* cls = resolver_.find_class(bindings::CoreTargetNames::kCocosGLViewImpl);
    if (!cls) {
        if (logger_) logger_->log(ARK_LOG_WARN, "TouchRouter", "GLViewImpl RTTI not found");
        return false;
    }
    return install_on_vtable(reinterpret_cast<void**>(cls->vtable_vaddr), cls->vfunc_count());
}

bool TouchRouterService::install_on_vtable(void** glview_vtable, size_t slot_count) {
    if (installed_) return true;
    bindings_.set_from_image(resolver_.image());
    const auto& glv = bindings_.get().gl_view;
    if (!glview_vtable || slot_count < glv.expected_slot_count ||
        glv.handle_touches_begin_slot >= slot_count ||
        glv.handle_touches_move_slot >= slot_count ||
        glv.handle_touches_end_slot >= slot_count) {
        return false;
    }
    if (!hook_registry_.is_vtable_hooking_available()) {
        return false;
    }

    auto& st = touch_state();
    st.router.store(this, std::memory_order_release);

    ArkHookResult begin_res{};
    if (!hook_registry_.hook_vtable_slot(
            kHookOwner,
            &glview_vtable[glv.handle_touches_begin_slot],
            reinterpret_cast<void*>(&hooked_touches_begin),
            0,
            &begin_res)) {
        uninstall();
        return false;
    }
    begin_handle_ = begin_res.handle;
    st.next_begin.store(begin_res.next_fn_slot, std::memory_order_release);

    ArkHookResult move_res{};
    if (hook_registry_.hook_vtable_slot(
            kHookOwner,
            &glview_vtable[glv.handle_touches_move_slot],
            reinterpret_cast<void*>(&hooked_touches_move),
            0,
            &move_res)) {
        move_handle_ = move_res.handle;
        st.next_move.store(move_res.next_fn_slot, std::memory_order_release);
    }

    ArkHookResult end_res{};
    if (hook_registry_.hook_vtable_slot(
            kHookOwner,
            &glview_vtable[glv.handle_touches_end_slot],
            reinterpret_cast<void*>(&hooked_touches_end),
            0,
            &end_res)) {
        end_handle_ = end_res.handle;
        st.next_end.store(end_res.next_fn_slot, std::memory_order_release);
    }

    const auto cancel_slot = glv.handle_touches_cancel_slot;
    ArkHookResult cancel_res{};
    if (cancel_slot > glv.handle_touches_end_slot && cancel_slot < slot_count &&
        hook_registry_.hook_vtable_slot(kHookOwner, &glview_vtable[cancel_slot],
                                       reinterpret_cast<void*>(&hooked_touches_cancel), 0, &cancel_res)) {
        cancel_handle_ = cancel_res.handle;
        st.next_cancel.store(cancel_res.next_fn_slot, std::memory_order_release);
    }

    installed_ = true;
    if (logger_) {
        logger_->log(ARK_LOG_INFO, "TouchRouter",
                     cancel_handle_ ? "Hooked GLViewImpl touch routing with native cancellation"
                                    : "Hooked GLViewImpl touch routing");
    }
    return true;
}

void TouchRouterService::uninstall() {
    if (begin_handle_ != 0) { hook_registry_.unhook(begin_handle_, kHookOwner); begin_handle_ = 0; }
    if (move_handle_ != 0)  { hook_registry_.unhook(move_handle_, kHookOwner);  move_handle_ = 0; }
    if (end_handle_ != 0)   { hook_registry_.unhook(end_handle_, kHookOwner);   end_handle_ = 0; }
    if (cancel_handle_ != 0) { hook_registry_.unhook(cancel_handle_, kHookOwner); cancel_handle_ = 0; }

    auto& st = touch_state();
    st.next_begin.store(nullptr, std::memory_order_release);
    st.next_move.store(nullptr, std::memory_order_release);
    st.next_end.store(nullptr, std::memory_order_release);
    st.next_cancel.store(nullptr, std::memory_order_release);
    st.router.store(nullptr, std::memory_order_release);
    installed_ = false;
    std::lock_guard lock(mutex_);
    forwarded_touch_observer_ = {};
    gameplay_filter_ = {};
    native_touch_view_ = nullptr;
    native_touch_count_ = 0;
}

bool TouchRouterService::set_forwarded_touch_observer(ForwardedTouchObserver observer) {
    if (!installed_ || move_handle_ == 0 || end_handle_ == 0) return false;
    std::lock_guard lock(mutex_);
    forwarded_touch_observer_ = observer;
    return true;
}

bool TouchRouterService::set_gameplay_touch_filter(GameplayTouchFilter filter) {
    if (!installed_ || move_handle_ == 0 || end_handle_ == 0) return false;
    std::lock_guard lock(mutex_);
    gameplay_filter_ = filter;
    return true;
}

GameplayTouchFilter TouchRouterService::gameplay_touch_filter() const {
    std::lock_guard lock(mutex_);
    return gameplay_filter_;
}

void TouchRouterService::observe_forwarded_touches(ArkTrackTouchPhase phase, const void* glview,
                                                   int count, const int64_t* ids, const float* xs,
                                                   const float* ys) {
    if (count <= 0 || !ids || !xs || !ys) return;
    ForwardedTouchObserver observer{};
    {
        std::lock_guard lock(mutex_);
        observer = forwarded_touch_observer_;
    }
    if (!observer.callback) return;
    for (int i = 0; i < count; ++i) {
        float x = 0.0f, y = 0.0f;
        if (surface_to_design(glview, xs[i], ys[i], x, y, nullptr, &bindings_.get())) {
            observer.callback(phase, ids[i], x, y, observer.user_data);
        }
    }
}

void TouchRouterService::track_native_touches(ArkTrackTouchPhase phase, void* glview, int count,
                                              const int64_t* ids, const float* xs, const float* ys) {
    if (!cancel_handle_ || count <= 0 || !ids || !xs || !ys) return;
    std::lock_guard lock(mutex_);
    if (native_touch_view_ != glview) {
        native_touch_view_ = glview;
        native_touch_count_ = 0;
    }
    for (int i = 0; i < count; ++i) {
        auto* end = native_touches_.data() + native_touch_count_;
        auto* touch = std::find_if(native_touches_.data(), end, [&](const auto& item) { return item.id == ids[i]; });
        if (phase == ARK_TRACK_TOUCH_END) {
            if (touch != end) *touch = native_touches_[--native_touch_count_];
        } else if (touch != end) {
            touch->x = xs[i];
            touch->y = ys[i];
        } else if (phase == ARK_TRACK_TOUCH_BEGIN && native_touch_count_ < native_touches_.size()) {
            native_touches_[native_touch_count_++] = {ids[i], xs[i], ys[i]};
        }
    }
}

void TouchRouterService::cancel_native_touches() {
    auto cancel = core::load_chained_next<TouchesFn>(touch_state().next_cancel);
    if (!cancel) return;
    std::array<int64_t, 16> ids{};
    std::array<float, 16> xs{}, ys{};
    void* view;
    int count;
    {
        std::lock_guard lock(mutex_);
        view = native_touch_view_;
        count = static_cast<int>(native_touch_count_);
        for (int i = 0; i < count; ++i) {
            ids[i] = native_touches_[i].id;
            xs[i] = native_touches_[i].x;
            ys[i] = native_touches_[i].y;
        }
        native_touch_count_ = 0;
    }
    if (count == 0 || !view) return;
    observe_forwarded_touches(ARK_TRACK_TOUCH_END, view, count, ids.data(), xs.data(), ys.data());
    const auto filter = gameplay_touch_filter();
    if (filter.intercept) {
        for (int i = 0; i < count; ++i) {
            float dx = 0.0f, dy = 0.0f;
            if (surface_to_design(view, xs[i], ys[i], dx, dy, nullptr, &bindings_.get())) {
                uint64_t consumed = 0;
                filter.intercept(ARK_TRACK_TOUCH_END, 1, &ids[i], &dx, &dy, &consumed, filter.user_data);
            }
        }
    }
    cancel(view, count, ids.data(), xs.data(), ys.data(), nullptr, nullptr, nullptr);
}

uint64_t TouchRouterService::register_button(std::string mod_id,
                                             void* owner_scene,
                                             ArkNodeHandle visual_handle,
                                             DesignRect fallback_rect,
                                             bool modal_only,
                                             ButtonClickCallback on_click,
                                             ButtonPressCallback on_press) {
    if (!on_click) return 0;
    std::lock_guard lock(mutex_);
    const uint64_t id = next_id_++;
    buttons_.push_back(ButtonEntry{
        id, std::move(mod_id), owner_scene, visual_handle, fallback_rect,
        modal_only, std::move(on_click), std::move(on_press)});
    return id;
}

uint64_t TouchRouterService::register_scroll_area(std::string mod_id,
                                                  void* owner_scene,
                                                  ArkNodeHandle bounds_handle,
                                                  DesignRect fallback_rect,
                                                  bool modal_only,
                                                  ScrollDeltaCallback on_scroll) {
    if (!on_scroll) return 0;
    std::lock_guard lock(mutex_);
    const uint64_t id = next_id_++;
    scroll_areas_.push_back(ScrollAreaEntry{
        id, std::move(mod_id), owner_scene, bounds_handle, fallback_rect,
        modal_only, std::move(on_scroll), nullptr});
    return id;
}

uint64_t TouchRouterService::register_drag_area(std::string mod_id,
                                                void* owner_scene,
                                                ArkNodeHandle bounds_handle,
                                                DesignRect fallback_rect,
                                                bool modal_only,
                                                Drag2DCallback on_drag) {
    if (!on_drag) return 0;
    return register_drag_area_filter(
        std::move(mod_id), owner_scene, bounds_handle, fallback_rect, modal_only,
        [cb = std::move(on_drag)](int phase, float x, float y, float dx, float dy) {
            cb(phase, x, y, dx, dy);
            return true;
        });
}

uint64_t TouchRouterService::register_drag_area_filter(std::string mod_id,
                                                       void* owner_scene,
                                                       ArkNodeHandle bounds_handle,
                                                       DesignRect fallback_rect,
                                                       bool modal_only,
                                                       Drag2DFilterCallback on_drag) {
    if (!on_drag) return 0;
    std::lock_guard lock(mutex_);
    const uint64_t id = next_id_++;
    scroll_areas_.push_back(ScrollAreaEntry{
        id, std::move(mod_id), owner_scene, bounds_handle, fallback_rect, modal_only, nullptr, std::move(on_drag)});
    return id;
}

bool TouchRouterService::unregister_button(uint64_t button_id) {
    std::lock_guard lock(mutex_);
    if (pressed_btn_id_ == button_id) {
        pressed_btn_id_ = 0;
        pressed_btn_inside_ = false;
    }
    const size_t before = buttons_.size();
    buttons_.erase(std::remove_if(buttons_.begin(), buttons_.end(),
                                  [&](const ButtonEntry& b) { return b.id == button_id; }),
                   buttons_.end());
    return buttons_.size() != before;
}

bool TouchRouterService::unregister_scroll_area(uint64_t scroll_id) {
    std::lock_guard lock(mutex_);
    if (active_scroll_id_ == scroll_id) {
        active_scroll_id_ = 0;
        scroll_dragging_ = false;
    }
    const size_t before = scroll_areas_.size();
    scroll_areas_.erase(std::remove_if(scroll_areas_.begin(), scroll_areas_.end(),
                                       [&](const ScrollAreaEntry& s) { return s.id == scroll_id; }),
                        scroll_areas_.end());
    return scroll_areas_.size() != before;
}

size_t TouchRouterService::unregister_mod(std::string_view mod_id) {
    IPlatformInputPort* pi = nullptr;
    bool win_touch = false, win_back = false, win_kbd = false;
    size_t removed_buttons = 0;
    {
        std::lock_guard lock(mutex_);
        const size_t before = buttons_.size();
        buttons_.erase(std::remove_if(buttons_.begin(), buttons_.end(),
                                      [&](const ButtonEntry& b) { return b.mod_id == mod_id; }),
                       buttons_.end());
        scroll_areas_.erase(std::remove_if(scroll_areas_.begin(), scroll_areas_.end(),
                                           [&](const ScrollAreaEntry& s) { return s.mod_id == mod_id; }),
                            scroll_areas_.end());
        if (!mod_id.empty()) {
            modals_.erase(std::remove_if(modals_.begin(), modals_.end(),
                                         [&](const ModalEntry& m) { return m.mod_id == mod_id; }),
                          modals_.end());
            input_blocks_.erase(std::remove_if(input_blocks_.begin(), input_blocks_.end(),
                                               [&](const InputBlockEntry& b) { return b.mod_id == mod_id; }),
                                input_blocks_.end());
            key_listeners_.erase(std::remove_if(key_listeners_.begin(), key_listeners_.end(),
                                                [&](const KeyListenerEntry& k) { return k.mod_id == mod_id; }),
                                 key_listeners_.end());
        }
        pressed_btn_id_ = 0;
        pressed_btn_inside_ = false;
        active_scroll_id_ = 0;
        scroll_dragging_ = false;
        active_drag_began_ = false;
        removed_buttons = before - buttons_.size();
        pi = platform_input_;
        compute_window_block_state_locked(win_touch, win_back, win_kbd);
    }
    push_window_block_state(pi, win_touch, win_back, win_kbd);
    return removed_buttons;
}

size_t TouchRouterService::cleanup_scene(void* scene_ptr) {
    if (!scene_ptr) return 0;
    IPlatformInputPort* pi = nullptr;
    bool win_touch = false, win_back = false, win_kbd = false;
    size_t removed_buttons = 0;
    {
        std::lock_guard lock(mutex_);
        const size_t before = buttons_.size();
        buttons_.erase(std::remove_if(buttons_.begin(), buttons_.end(),
                                      [&](const ButtonEntry& b) { return b.owner_scene == scene_ptr; }),
                       buttons_.end());
        scroll_areas_.erase(std::remove_if(scroll_areas_.begin(), scroll_areas_.end(),
                                           [&](const ScrollAreaEntry& s) { return s.owner_scene == scene_ptr; }),
                            scroll_areas_.end());
        modals_.erase(std::remove_if(modals_.begin(), modals_.end(),
                                     [&](const ModalEntry& m) { return m.owner_scene == scene_ptr; }),
                      modals_.end());
        pressed_btn_id_ = 0;
        pressed_btn_inside_ = false;
        active_scroll_id_ = 0;
        scroll_dragging_ = false;
        active_drag_began_ = false;
        removed_buttons = before - buttons_.size();
        pi = platform_input_;
        compute_window_block_state_locked(win_touch, win_back, win_kbd);
    }
    push_window_block_state(pi, win_touch, win_back, win_kbd);
    return removed_buttons;
}

void TouchRouterService::push_modal(std::string modal_id, void* owner_scene, std::string owner_mod_id) {
    ModalOptions opts;
    opts.owner_scene = owner_scene;
    opts.owner_mod_id = std::move(owner_mod_id);
    opts.block_back_key = true;
    push_modal_ex(std::move(modal_id), std::move(opts));
}

void TouchRouterService::push_modal_ex(std::string modal_id, ModalOptions opts) {
    if (modal_id.empty()) return;
    IPlatformInputPort* pi = nullptr;
    bool win_touch = false, win_back = false, win_kbd = false;
    {
        std::lock_guard lock(mutex_);
        for (auto& m : modals_) {
            if (m.id == modal_id) {
                m.owner_scene = opts.owner_scene;
                if (!opts.owner_mod_id.empty()) m.mod_id = std::move(opts.owner_mod_id);
                m.block_back_key = opts.block_back_key;
                m.allow_nodes = std::move(opts.allow_nodes);
                m.on_back_key = std::move(opts.on_back_key);
                pi = platform_input_;
                compute_window_block_state_locked(win_touch, win_back, win_kbd);
                goto sync_modal;
            }
        }
        modals_.push_back(ModalEntry{
            std::move(modal_id),
            opts.owner_scene,
            std::move(opts.owner_mod_id),
            opts.block_back_key,
            std::move(opts.allow_nodes),
            std::move(opts.on_back_key),
        });
        pi = platform_input_;
        compute_window_block_state_locked(win_touch, win_back, win_kbd);
    }
sync_modal:
    cancel_native_touches();
    push_window_block_state(pi, win_touch, win_back, win_kbd);
}

void TouchRouterService::pop_modal(std::string_view modal_id) {
    IPlatformInputPort* pi = nullptr;
    bool win_touch = false, win_back = false, win_kbd = false;
    {
        std::lock_guard lock(mutex_);
        modals_.erase(std::remove_if(modals_.begin(), modals_.end(),
                                     [&](const ModalEntry& m) { return m.id == modal_id; }),
                      modals_.end());
        pi = platform_input_;
        compute_window_block_state_locked(win_touch, win_back, win_kbd);
    }
    push_window_block_state(pi, win_touch, win_back, win_kbd);
}

bool TouchRouterService::has_active_modal() const {
    std::lock_guard lock(mutex_);
    return !modals_.empty();
}

void TouchRouterService::compute_window_block_state_locked(bool& block_touch,
                                                          bool& block_back,
                                                          bool& block_kbd) const noexcept {
    block_touch = false;
    block_back = false;
    block_kbd = false;
    for (const auto& m : modals_) {
        if (m.block_back_key) block_back = true;
    }
    for (const auto& b : input_blocks_) {
        if (b.opts.block_touch && !b.opts.allow_ui_overlays) block_touch = true;
        if (b.opts.block_back_key) block_back = true;
        if (b.opts.block_keyboard) block_kbd = true;
    }
}

void TouchRouterService::push_window_block_state(IPlatformInputPort* target,
                                                 bool block_touch,
                                                 bool block_back,
                                                 bool block_kbd) const {
    if (target) {
        (void)target->set_window_input_block(block_touch, block_back, block_kbd);
    }
}

void TouchRouterService::bind_platform_input(IPlatformInputPort* platform_input) {
    IPlatformInputPort* prev = nullptr;
    bool win_touch = false, win_back = false, win_kbd = false;
    {
        std::lock_guard lock(mutex_);
        prev = platform_input_;
        platform_input_ = platform_input;
        compute_window_block_state_locked(win_touch, win_back, win_kbd);
    }
    if (prev && prev != platform_input) {
        prev->set_key_event_handler(nullptr);
        (void)prev->set_window_input_block(false, false, false);
    }
    if (platform_input) {
        platform_input->set_key_event_handler([this](const PlatformKeyEvent& ev) {
            return dispatch_key_event(ev);
        });
        push_window_block_state(platform_input, win_touch, win_back, win_kbd);
    }
}

bool TouchRouterService::set_game_input_blocked(std::string_view mod_id,
                                                bool blocked,
                                                GameInputBlockOptions opts) {
    if (mod_id.empty()) return false;
    IPlatformInputPort* pi = nullptr;
    bool win_touch = false, win_back = false, win_kbd = false;
    {
        std::lock_guard lock(mutex_);
        input_blocks_.erase(std::remove_if(input_blocks_.begin(), input_blocks_.end(),
                                           [&](const InputBlockEntry& e) { return e.mod_id == mod_id; }),
                            input_blocks_.end());
        if (blocked) {
            input_blocks_.push_back(InputBlockEntry{std::string(mod_id), opts});
        }
        pi = platform_input_;
        compute_window_block_state_locked(win_touch, win_back, win_kbd);
    }
    if (blocked && opts.block_touch) {
        cancel_native_touches();
        if (!opts.allow_ui_overlays) dispatch_design_touch(3, 0.0f, 0.0f);
    }
    push_window_block_state(pi, win_touch, win_back, win_kbd);
    return true;
}

bool TouchRouterService::is_game_input_blocked() const {
    std::lock_guard lock(mutex_);
    return !input_blocks_.empty();
}

bool TouchRouterService::is_touch_input_blocked() const {
    std::lock_guard lock(mutex_);
    for (const auto& b : input_blocks_) {
        if (b.opts.block_touch) return true;
    }
    return false;
}

uint64_t TouchRouterService::register_key_listener(std::string mod_id,
                                                   KeyEventCallback cb,
                                                   int32_t priority,
                                                   std::vector<std::string> scene_filters) {
    if (!cb) return 0;
    std::lock_guard lock(mutex_);
    const uint64_t id = next_id_++;
    key_listeners_.push_back(KeyListenerEntry{
        id, std::move(mod_id), priority, std::move(scene_filters), std::move(cb)});
    std::stable_sort(key_listeners_.begin(), key_listeners_.end(),
                     [](const KeyListenerEntry& a, const KeyListenerEntry& b) {
                         return a.priority > b.priority;
                     });
    return id;
}

bool TouchRouterService::unregister_key_listener(uint64_t listener_id) {
    if (listener_id == 0) return false;
    std::lock_guard lock(mutex_);
    const size_t before = key_listeners_.size();
    key_listeners_.erase(std::remove_if(key_listeners_.begin(), key_listeners_.end(),
                                        [listener_id](const KeyListenerEntry& k) { return k.id == listener_id; }),
                         key_listeners_.end());
    return key_listeners_.size() != before;
}

void TouchRouterService::set_active_scene(std::string_view scene_name) {
    std::lock_guard lock(mutex_);
    active_scene_name_ = std::string(scene_name);
}

bool TouchRouterService::simulate_native_tap_node(ArkNodeHandle node_handle) {
    if (!bridge_ || node_handle == kInvalidNodeHandle || !bridge_->is_valid(node_handle)) {
        return false;
    }
    const auto bounds = bridge_->get_design_bounds(node_handle);
    if (!bounds || !(bounds->width > 1.0f) || !(bounds->height > 1.0f)) {
        return false;
    }
    auto orig_begin = core::load_chained_next<TouchesFn>(touch_state().next_begin);
    auto orig_end = core::load_chained_next<TouchesFn>(touch_state().next_end);
    if (!orig_begin || !orig_end || !native_director_get_instance_) {
        return false;
    }
    void* director = native_director_get_instance_();
    if (!director) return false;
    void* glview = bindings::DirectorView(director, bindings_.get()).open_gl_view().raw();
    if (!glview) return false;

    const bindings::GLViewView gv(glview, bindings_.get());
    const float design_w = gv.design_width();
    const float design_h = gv.design_height();
    const float vp_x = gv.viewport_x();
    const float vp_y = gv.viewport_y();
    const float vp_w = gv.viewport_width();
    const float vp_h = gv.viewport_height();
    float scale_x = gv.scale_x();
    float scale_y = gv.scale_y();
    if (!(design_h > 1.0f)) return false;

    if (!(scale_x > 0.01f && scale_x < 64.0f)) {
        if (vp_w > 1.0f && design_w > 1.0f) {
            scale_x = vp_w / design_w;
        } else {
            const float surface_w = gv.surface_width();
            scale_x = (surface_w > 1.0f && design_w > 1.0f) ? (surface_w / design_w) : 0.0f;
        }
    }
    if (!(scale_y > 0.01f && scale_y < 64.0f)) {
        if (vp_h > 1.0f) {
            scale_y = vp_h / design_h;
        } else {
            const float surface_h = gv.surface_height();
            scale_y = (surface_h > 1.0f) ? (surface_h / design_h) : 0.0f;
        }
    }
    if (!(scale_y > 0.01f)) return false;
    if (!(scale_x > 0.01f)) scale_x = scale_y;

    const float safe_vx = (std::fabs(vp_x) < 16384.0f) ? vp_x : 0.0f;
    const float safe_vy = (std::fabs(vp_y) < 16384.0f) ? vp_y : 0.0f;
    float sx = safe_vx + bounds->cx * scale_x;
    float sy = safe_vy + (design_h - bounds->cy) * scale_y;
    int64_t tid = 0x5A70;
    orig_begin(glview, 1, &tid, &sx, &sy, nullptr, nullptr, nullptr);
    orig_end(glview, 1, &tid, &sx, &sy, nullptr, nullptr, nullptr);
    return true;
}

bool TouchRouterService::dispatch_key_event(const PlatformKeyEvent& ev) {
    // Hard safety guard: hardware volume / power / camera / headset keys ALWAYS pass through untouched.
    if (IPlatformInputPort::is_protected_system_key(ev.key_code)) {
        return false;
    }

    std::vector<KeyEventCallback> listeners;
    std::function<void()> modal_back_cb;
    bool modal_blocks_back = false;
    bool block_back = false;
    bool block_keyboard = false;
    {
        std::lock_guard lock(mutex_);
        for (const auto& k : key_listeners_) {
            if (!k.scene_filters.empty()) {
                bool match = false;
                for (const auto& s : k.scene_filters) {
                    if (s == "*" || s == active_scene_name_) {
                        match = true;
                        break;
                    }
                }
                if (!match) continue;
            }
            if (k.cb) listeners.push_back(k.cb);
        }
        if (!modals_.empty()) {
            const auto& top = modals_.back();
            modal_blocks_back = top.block_back_key;
            modal_back_cb = top.on_back_key;
        }
        for (const auto& b : input_blocks_) {
            if (b.opts.block_back_key) block_back = true;
            if (b.opts.block_keyboard) block_keyboard = true;
        }
    }

    for (const auto& cb : listeners) {
        if (cb(ev)) return true;
    }

    const bool is_back = (ev.key_code == 4) || (ev.key_name == "back") ||
                         (ev.key_name == "BACK") || (ev.key_name == "escape");
    if (is_back) {
        if (ev.action == 0 && modal_back_cb) {
            modal_back_cb();
            return true;
        }
        if (modal_blocks_back || block_back) return true;
        return false;
    }

    return block_keyboard;
}

bool TouchRouterService::is_node_allowed_by_top_modal_locked(ArkNodeHandle h) const {
    if (modals_.empty() || h == kInvalidNodeHandle) return false;
    const auto& allowed = modals_.back().allow_nodes;
    if (allowed.empty()) return false;
    ArkNodeHandle cur = h;
    for (int depth = 0; depth < 16 && cur != kInvalidNodeHandle; ++depth) {
        if (std::find(allowed.begin(), allowed.end(), cur) != allowed.end()) {
            return true;
        }
        if (!bridge_) break;
        cur = bridge_->get_parent(cur);
    }
    return false;
}

void TouchRouterService::set_last_design_size(Vec2f size) {
    std::lock_guard lock(mutex_);
    last_design_size_ = size;
}

Vec2f TouchRouterService::last_design_size() const {
    std::lock_guard lock(mutex_);
    return last_design_size_;
}

bool TouchRouterService::surface_to_design(const void* glview, float sx, float sy,
                                           float& out_dx, float& out_dy,
                                           Vec2f* out_design_size,
                                           const bindings::ResolvedBindings* resolved) noexcept {
    if (!glview) return false;
    const bindings::GLViewView gv(glview, resolved ? *resolved : bindings::ResolvedBindings::baseline());
    const float design_w  = gv.design_width();
    const float design_h  = gv.design_height();
    const float vp_x      = gv.viewport_x();
    const float vp_y      = gv.viewport_y();
    const float vp_w      = gv.viewport_width();
    const float vp_h      = gv.viewport_height();
    float scale_x         = gv.scale_x();
    float scale_y         = gv.scale_y();

    if (!(design_h > 1.0f)) return false;

    // Exact Cocos2d-x 3.12 transform verified at GLView::handleTouchesBegin (0xAE5CA4..0xAE5CB8)
    // + Director::convertToGL():
    //   ui_x     = (surface_x - _viewPortRect.origin.x) / _scaleX
    //   ui_y     = (surface_y - _viewPortRect.origin.y) / _scaleY
    //   design_x = ui_x
    //   design_y = _designResolutionSize.height - ui_y
    // Note: _viewPortRect.origin.x/y MAY be NEGATIVE under ResolutionPolicy::NO_BORDER!
    if (!(scale_x > 0.01f && scale_x < 64.0f)) {
        if (vp_w > 1.0f && design_w > 1.0f) {
            scale_x = vp_w / design_w;
        } else {
            const float surface_w = gv.surface_width();
            scale_x = (surface_w > 1.0f && design_w > 1.0f) ? (surface_w / design_w) : 0.0f;
        }
    }
    if (!(scale_y > 0.01f && scale_y < 64.0f)) {
        if (vp_h > 1.0f) {
            scale_y = vp_h / design_h;
        } else {
            const float surface_h = gv.surface_height();
            scale_y = (surface_h > 1.0f) ? (surface_h / design_h) : 0.0f;
        }
    }
    if (!(scale_y > 0.01f)) return false;
    if (!(scale_x > 0.01f)) scale_x = scale_y;

    const float safe_vx = (std::fabs(vp_x) < 16384.0f) ? vp_x : 0.0f;
    const float safe_vy = (std::fabs(vp_y) < 16384.0f) ? vp_y : 0.0f;

    out_dx = (sx - safe_vx) / scale_x;
    out_dy = design_h - ((sy - safe_vy) / scale_y);
    if (out_design_size && design_w > 1.0f) {
        out_design_size->x = design_w;
        out_design_size->y = design_h;
    }
    return true;
}

DesignRect TouchRouterService::resolve_rect(ArkNodeHandle h, const DesignRect& fallback) const {
    if (h != kInvalidNodeHandle && bridge_) {
        if (auto b = bridge_->get_design_bounds(h)) {
            if (b->width > 1.0f && b->height > 1.0f) {
                return DesignRect{b->cx, b->cy, b->width, b->height};
            }
        }
    }
    return fallback;
}

bool TouchRouterService::is_handle_interactive(ArkNodeHandle h) const {
    if (h == kInvalidNodeHandle || !bridge_) return true;
    return bridge_->is_visible_in_hierarchy(h);
}

void* TouchRouterService::running_scene_raw() const noexcept {
    if (!native_director_get_instance_) return nullptr;
    void* director = native_director_get_instance_();
    if (!director) return nullptr;
    return bindings::DirectorView(director, bindings_.get()).running_scene();
}

bool TouchRouterService::dispatch_design_touch(int phase, float design_x, float design_y) {
    ButtonPressCallback press_cb;
    bool press_arg = false;
    ButtonClickCallback click_cb;
    ScrollDeltaCallback scroll_cb;
    Drag2DFilterCallback drag_cb;
    uint64_t drag_begin_id = 0;
    bool modal_was_active = false;
    bool emit_synthetic_drag_begin = false;
    float synthetic_begin_x = 0.0f;
    float synthetic_begin_y = 0.0f;
    float scroll_dy = 0.0f;
    float drag_dx = 0.0f;
    float drag_dy = 0.0f;
    bool consumed = false;

    {
        std::lock_guard lock(mutex_);
        const bool modal_active = !modals_.empty();
        bool touch_blocked = false;
        bool block_overlays = false;
        for (const auto& ib : input_blocks_) {
            if (ib.opts.block_touch) {
                touch_blocked = true;
                if (!ib.opts.allow_ui_overlays) block_overlays = true;
            }
        }
        if (block_overlays && phase != 3) {
            return true;
        }
        modal_was_active = modal_active || touch_blocked;
        consumed = modal_was_active;

        void* const running_scene = running_scene_raw();
        auto is_owner_scene_active = [running_scene](void* owner_scene) noexcept -> bool {
            return !running_scene || !owner_scene || owner_scene == running_scene;
        };

        if (phase == 0) {
            // Touch begin: capture top-most matching button AND optional scroll/drag region
            pressed_btn_id_ = 0;
            pressed_btn_inside_ = false;
            active_scroll_id_ = 0;
            scroll_dragging_ = false;
            active_drag_began_ = false;
            touch_start_x_ = design_x;
            touch_start_y_ = design_y;
            touch_last_x_ = design_x;
            touch_last_y_ = design_y;

            for (auto it = scroll_areas_.rbegin(); it != scroll_areas_.rend(); ++it) {
                if (!is_owner_scene_active(it->owner_scene)) continue;
                if (modal_active && !it->modal_only && !is_node_allowed_by_top_modal_locked(it->bounds_handle)) continue;
                if (!modal_active && it->modal_only) continue;
                if (!is_handle_interactive(it->bounds_handle)) continue;
                const DesignRect r = resolve_rect(it->bounds_handle, it->fallback_rect);
                if (r.contains(design_x, design_y)) {
                    active_scroll_id_ = it->id;
                    if (it->on_drag) {
                        drag_cb = it->on_drag;
                        drag_begin_id = it->id;
                        active_drag_began_ = true;
                        consumed = true;
                    }
                    break;
                }
            }

            for (auto it = buttons_.rbegin(); it != buttons_.rend(); ++it) {
                if (!is_owner_scene_active(it->owner_scene)) continue;
                if (modal_active && !it->modal_only && !is_node_allowed_by_top_modal_locked(it->handle)) continue;
                if (!modal_active && it->modal_only) continue;
                if (!is_handle_interactive(it->handle)) continue;
                const DesignRect r = resolve_rect(it->handle, it->fallback_rect);
                if (r.contains(design_x, design_y)) {
                    pressed_btn_id_ = it->id;
                    pressed_btn_inside_ = true;
                    press_cb = it->on_press;
                    press_arg = true;
                    if (drag_begin_id != 0) {
                        active_scroll_id_ = 0;
                    }
                    drag_cb = nullptr;
                    drag_begin_id = 0;
                    active_drag_began_ = false;
                    consumed = true;
                    break;
                }
            }
        } else if (phase == 1) {
            // Touch move: check drag/scroll threshold first; cancel button press if dragging or moved outside!
            const float dx = design_x - touch_last_x_;
            const float dy = design_y - touch_last_y_;
            touch_last_x_ = design_x;
            touch_last_y_ = design_y;

            bool is_drag_2d = false;
            for (const auto& s : scroll_areas_) {
                if (s.id == active_scroll_id_) {
                    is_drag_2d = static_cast<bool>(s.on_drag);
                    break;
                }
            }
            const bool moved_enough =
                is_drag_2d ? (std::fabs(design_x - touch_start_x_) >= 3.0f || std::fabs(design_y - touch_start_y_) >= 3.0f)
                           : (std::fabs(design_y - touch_start_y_) >= 8.0f);

            if (active_scroll_id_ != 0 && (scroll_dragging_ || moved_enough)) {
                scroll_dragging_ = true;
                consumed = true;

                // Cancel any pressed button inside the scrolling/dragging viewport
                if (pressed_btn_id_ != 0) {
                    if (pressed_btn_inside_) {
                        for (const auto& b : buttons_) {
                            if (b.id == pressed_btn_id_) {
                                press_cb = b.on_press;
                                press_arg = false;
                                break;
                            }
                        }
                    }
                    pressed_btn_id_ = 0;
                    pressed_btn_inside_ = false;
                }

                for (const auto& s : scroll_areas_) {
                    if (s.id == active_scroll_id_) {
                        if (s.on_drag) {
                            if (!active_drag_began_) {
                                active_drag_began_ = true;
                                emit_synthetic_drag_begin = true;
                                synthetic_begin_x = touch_start_x_;
                                synthetic_begin_y = touch_start_y_;
                            }
                            drag_cb = s.on_drag;
                            drag_dx = dx;
                            drag_dy = dy;
                        } else {
                            scroll_cb = s.on_scroll;
                            scroll_dy = dy;
                        }
                        break;
                    }
                }
            } else if (pressed_btn_id_ != 0) {
                consumed = true;
                for (const auto& b : buttons_) {
                    if (b.id == pressed_btn_id_) {
                        const bool inside = is_handle_interactive(b.handle) &&
                                            resolve_rect(b.handle, b.fallback_rect).contains(design_x, design_y);
                        if (inside != pressed_btn_inside_) {
                            pressed_btn_inside_ = inside;
                            press_cb = b.on_press;
                            press_arg = inside;
                        }
                        break;
                    }
                }
            }
        } else if (phase == 2 || phase == 3) {
            // Touch end: release button or end 2D drag
            if (phase == 3) {
                design_x = touch_last_x_;
                design_y = touch_last_y_;
            }
            if (pressed_btn_id_ != 0) {
                consumed = true;
                const uint64_t bid = pressed_btn_id_;
                const bool was_inside = pressed_btn_inside_;
                const bool was_dragging = scroll_dragging_;
                pressed_btn_id_ = 0;
                pressed_btn_inside_ = false;

                for (const auto& b : buttons_) {
                    if (b.id == bid) {
                        const bool inside = phase == 2 && !was_dragging &&
                                            is_owner_scene_active(b.owner_scene) &&
                                            is_handle_interactive(b.handle) &&
                                            resolve_rect(b.handle, b.fallback_rect).contains(design_x, design_y);
                        if (was_inside) {
                            press_cb = b.on_press;
                            press_arg = false;
                        }
                        if (inside) {
                            click_cb = b.on_click;
                        }
                        break;
                    }
                }
            }
            if (active_scroll_id_ != 0 && active_drag_began_) {
                for (const auto& s : scroll_areas_) {
                    if (s.id == active_scroll_id_ && s.on_drag) {
                        drag_cb = s.on_drag;
                        consumed = true;
                        break;
                    }
                }
            }
            active_scroll_id_ = 0;
            scroll_dragging_ = false;
            active_drag_began_ = false;
        }
    }

    if (press_cb) press_cb(press_arg);
    if (drag_cb && emit_synthetic_drag_begin) (void)drag_cb(0, synthetic_begin_x, synthetic_begin_y, 0.0f, 0.0f);
    if (drag_cb) {
        const bool accepted = drag_cb(phase, design_x, design_y, drag_dx, drag_dy);
        if (phase == 0 && !accepted) {
            {
                std::lock_guard lock(mutex_);
                if (active_scroll_id_ == drag_begin_id) {
                    active_scroll_id_ = 0;
                    scroll_dragging_ = false;
                    active_drag_began_ = false;
                }
            }
            consumed = modal_was_active;
        }
    }
    if (scroll_cb && std::fabs(scroll_dy) > 0.01f) scroll_cb(scroll_dy);
    if (click_cb) click_cb();
    return consumed;
}

uint64_t TouchRouterService::bind_slider(std::string mod_id,
                                         ArkNodeHandle slider_h,
                                         DesignRect fallback_rect,
                                         bool modal_only,
                                         SliderChangeCallback on_change) {
    if (!bridge_ || slider_h == kInvalidNodeHandle) return 0;
    DesignRect hit_rect = fallback_rect;
    hit_rect.height = std::max(hit_rect.height, 36.0f);
    if (auto b = bridge_->get_design_bounds(slider_h); b && b->width > 1.0f) {
        hit_rect = DesignRect{b->cx, b->cy, b->width, std::max(b->height, 36.0f)};
    }
    void* owner_scene = bridge_->is_persistent_node(slider_h) ? nullptr : bridge_->owner_scene_of(slider_h);
    IUiBridgePort* bridge = bridge_;
    return register_drag_area_filter(
        std::move(mod_id), owner_scene, slider_h, hit_rect, modal_only,
        [bridge, slider_h, on_change = std::move(on_change)](
            int phase, float x, float /*y*/, float /*dx*/, float /*dy*/) -> bool {
            if (!bridge || !bridge->is_valid(slider_h)) return false;
            const auto updated = phase == 3 ? bridge->get_slider_value(slider_h)
                                            : bridge->update_slider_from_design_x(slider_h, x);
            if (!updated) return false;
            if (on_change) on_change(*updated, phase);
            return true;
        });
}

} // namespace ark::runtime
