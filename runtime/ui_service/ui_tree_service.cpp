#include "ui_service/ui_tree_service.hpp"
#include "ui_service/ui_tree_internal.hpp"
#include "host/generated/ark_ui_tree_api.generated.hpp"
#include "ui_service/layout_engine.hpp"
#include "ui_service/tween_engine.hpp"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>

#include "ark/core/signature_resolver.hpp"
#include "ark/core/trampoline_slot_pool.hpp"
#include "cocos312/game_string.hpp"
#include "cocos312/node_abi.hpp"

namespace ark::runtime {

using ui_tree_detail::copy_cstr;
using ui_tree_detail::icontains;
using ui_tree_detail::read_game_str;

namespace {

int& csb_bypass_depth() noexcept {
    static thread_local int depth = 0;
    return depth;
}

std::vector<void*>& active_csb_roots() noexcept {
    static thread_local std::vector<void*> roots;
    return roots;
}

struct ScopedActiveCsbRoot {
    explicit ScopedActiveCsbRoot(void* root) {
        if (root) active_csb_roots().push_back(root);
        pushed_ = (root != nullptr);
    }
    ~ScopedActiveCsbRoot() {
        if (pushed_ && !active_csb_roots().empty()) active_csb_roots().pop_back();
    }
    ScopedActiveCsbRoot(const ScopedActiveCsbRoot&) = delete;
    ScopedActiveCsbRoot& operator=(const ScopedActiveCsbRoot&) = delete;
    bool pushed_ = false;
};


using CsLoaderCreateFn = void* (*)(const void*);

} // namespace

namespace ui_tree_detail {

const std::vector<void*>& active_csb_roots() noexcept {
    return ::ark::runtime::active_csb_roots();
}

} // namespace ui_tree_detail

UiTreeService::UiTreeService(CocosBridge* ui, core::ILogger* logger)
    : ui_(ui), logger_(logger) {
    init_exported_api_table();
}

UiTreeService::~UiTreeService() {
    fields_.clear();
    unbind();
}

void UiTreeService::log(ArkLogLevel level, std::string_view msg) const {
    if (logger_) logger_->log(level, "UiTree", msg);
}

void UiTreeService::init_exported_api_table() {
    const auto ui_tree_is_ready = []() -> bool {
        auto* svc = core::ServiceInstanceSlot<UiTreeService>::get();
        return svc && svc->is_ready();
    };
    const auto ui_tree_is_csb_hook_installed = []() -> bool {
        auto* svc = core::ServiceInstanceSlot<UiTreeService>::get();
        return svc && svc->is_csb_hook_installed();
    };
    const auto ui_tree_get_running_scene = []() -> void* {
        auto* svc = core::ServiceInstanceSlot<UiTreeService>::get();
        return svc ? svc->get_running_scene_raw() : nullptr;
    };
    const auto ui_tree_inspect_node = [](void* node, ArkUiNodeInfo* out) -> bool {
        auto* svc = core::ServiceInstanceSlot<UiTreeService>::get();
        return svc && node && out && svc->inspect_raw(node, *out);
    };
    const auto ui_tree_find_by_path = [](void* root, const char* path) -> void* {
        auto* svc = core::ServiceInstanceSlot<UiTreeService>::get();
        return (svc && root && path) ? svc->find_by_path_raw(root, path) : nullptr;
    };
    const auto ui_tree_find_by_tag = [](void* root, int32_t tag, int32_t max_depth) -> void* {
        auto* svc = core::ServiceInstanceSlot<UiTreeService>::get();
        return (svc && root) ? svc->find_by_tag_raw(root, tag, max_depth) : nullptr;
    };
    const auto ui_tree_find_by_rtti = [](void* root, const char* rtti_sub, int32_t max_depth) -> void* {
        auto* svc = core::ServiceInstanceSlot<UiTreeService>::get();
        return (svc && root && rtti_sub) ? svc->find_by_rtti_raw(root, rtti_sub, max_depth) : nullptr;
    };
    const auto ui_tree_reparent_node = [](void* node, void* new_parent, int32_t z) -> bool {
        auto* svc = core::ServiceInstanceSlot<UiTreeService>::get();
        return svc && svc->reparent_raw(node, new_parent, z);
    };
    const auto ui_tree_clone_widget = [](void* w) -> void* {
        auto* svc = core::ServiceInstanceSlot<UiTreeService>::get();
        return svc ? svc->clone_widget_raw(w) : nullptr;
    };
    const auto ui_tree_set_name = [](void* n, const char* name) -> bool {
        auto* svc = core::ServiceInstanceSlot<UiTreeService>::get();
        return svc && n && name && svc->set_name_raw(n, name);
    };
    const auto ui_tree_set_tag = [](void* n, int32_t tag) -> bool {
        auto* svc = core::ServiceInstanceSlot<UiTreeService>::get();
        return svc && n && svc->set_tag_raw(n, tag);
    };
    const auto ui_tree_set_skew = [](void* n, float sx, float sy) -> bool {
        auto* svc = core::ServiceInstanceSlot<UiTreeService>::get();
        return svc && n && svc->set_skew_raw(n, sx, sy);
    };
    const auto ui_tree_set_widget_enabled = [](void* w, bool en) -> bool {
        auto* svc = core::ServiceInstanceSlot<UiTreeService>::get();
        return svc && w && svc->set_widget_enabled_raw(w, en);
    };
    const auto ui_tree_set_widget_touch_enabled = [](void* w, bool en) -> bool {
        auto* svc = core::ServiceInstanceSlot<UiTreeService>::get();
        return svc && w && svc->set_widget_touch_enabled_raw(w, en);
    };
    const auto ui_tree_set_layout_clipping = [](void* l, bool en) -> bool {
        auto* svc = core::ServiceInstanceSlot<UiTreeService>::get();
        return svc && l && svc->set_layout_clipping_raw(l, en);
    };
    const auto ui_tree_create_node = []() -> void* {
        auto* svc = core::ServiceInstanceSlot<UiTreeService>::get();
        return svc ? svc->create_node_raw() : nullptr;
    };
    const auto ui_tree_create_layout = [](float w, float h, bool clip) -> void* {
        auto* svc = core::ServiceInstanceSlot<UiTreeService>::get();
        return svc ? svc->create_layout_raw(w, h, clip) : nullptr;
    };
    const auto ui_tree_create_clipping_node = [](void* stencil) -> void* {
        auto* svc = core::ServiceInstanceSlot<UiTreeService>::get();
        return svc ? svc->create_clipping_node_raw(stencil) : nullptr;
    };
    const auto ui_tree_create_scale9_sprite = []() -> void* {
        auto* svc = core::ServiceInstanceSlot<UiTreeService>::get();
        return svc ? svc->create_scale9_sprite_raw() : nullptr;
    };
    const auto ui_tree_register_csb_callback = [](const char* mod, const char* pat, int32_t prio,
                                             ArkCsbLoadCallback cb, void* ud) -> uint64_t {
        auto* svc = core::ServiceInstanceSlot<UiTreeService>::get();
        return (svc && mod && pat) ? svc->register_native_csb_callback(mod, pat, prio, cb, ud) : 0;
    };
    const auto ui_tree_unregister_csb_callback = [](const char* mod, uint64_t h) -> bool {
        auto* svc = core::ServiceInstanceSlot<UiTreeService>::get();
        return svc && mod && svc->unregister_csb_patch(mod, h);
    };
    const auto ui_tree_unregister_mod = [](const char* mod) {
        if (auto* svc = core::ServiceInstanceSlot<UiTreeService>::get(); svc && mod) {
            svc->unregister_mod(mod);
        }
    };

    /* v1.1 Handle-based CocosBridge overlay HUD primitives */
    const auto ui_tree_get_visible_rect = [](ArkUiVisibleRect* out_rect) -> bool {
        auto* svc = core::ServiceInstanceSlot<UiTreeService>::get();
        if (!svc || !svc->ui_ || !out_rect) return false;
        const VisibleRect vr = svc->ui_->get_visible_rect();
        out_rect->origin_x = vr.origin_x;
        out_rect->origin_y = vr.origin_y;
        out_rect->width = vr.width;
        out_rect->height = vr.height;
        return true;
    };
    const auto ui_tree_is_handle_valid = [](uint64_t node_handle) -> bool {
        auto* svc = core::ServiceInstanceSlot<UiTreeService>::get();
        return svc && svc->ui_ && node_handle != kInvalidNodeHandle && svc->ui_->is_valid(node_handle);
    };
    const auto ui_tree_create_draw_node = [](const char* mod_id, uint64_t parent_handle, int32_t z_order) -> uint64_t {
        auto* svc = core::ServiceInstanceSlot<UiTreeService>::get();
        if (!svc || !svc->ui_ || !mod_id || !mod_id[0]) return kInvalidNodeHandle;
        return svc->ui_->create_draw_node(mod_id, parent_handle, z_order);
    };
    const auto ui_tree_draw_solid_rect = [](uint64_t draw_node_handle, float x, float y, float w, float h,
                                       uint8_t r, uint8_t g, uint8_t b, uint8_t a) -> bool {
        auto* svc = core::ServiceInstanceSlot<UiTreeService>::get();
        if (!svc || !svc->ui_ || draw_node_handle == kInvalidNodeHandle) return false;
        return svc->ui_->draw_solid_rect(draw_node_handle, x, y, w, h, Color4u8{r, g, b, a});
    };
    const auto ui_tree_draw_rect = [](uint64_t draw_node_handle, float x, float y, float w, float h,
                                 float border_width, uint8_t r, uint8_t g, uint8_t b, uint8_t a) -> bool {
        auto* svc = core::ServiceInstanceSlot<UiTreeService>::get();
        if (!svc || !svc->ui_ || draw_node_handle == kInvalidNodeHandle) return false;
        return svc->ui_->draw_rect(draw_node_handle, x, y, w, h, border_width, Color4u8{r, g, b, a});
    };
    const auto ui_tree_create_label = [](const char* mod_id, uint64_t parent_handle,
                                    const char* text, float font_scale, int32_t z_order) -> uint64_t {
        auto* svc = core::ServiceInstanceSlot<UiTreeService>::get();
        if (!svc || !svc->ui_ || !mod_id || !mod_id[0]) return kInvalidNodeHandle;
        return svc->ui_->create_label(mod_id, parent_handle, text ? text : "", font_scale, z_order);
    };
    const auto ui_tree_set_handle_position = [](uint64_t node_handle, float x, float y) -> bool {
        auto* svc = core::ServiceInstanceSlot<UiTreeService>::get();
        if (!svc || !svc->ui_ || node_handle == kInvalidNodeHandle) return false;
        return svc->ui_->set_position(node_handle, x, y);
    };
    const auto ui_tree_set_handle_text = [](uint64_t label_handle, const char* text) -> bool {
        auto* svc = core::ServiceInstanceSlot<UiTreeService>::get();
        if (!svc || !svc->ui_ || label_handle == kInvalidNodeHandle) return false;
        return svc->ui_->set_text(label_handle, text ? text : "");
    };
    const auto ui_tree_remove_handle_node = [](uint64_t node_handle) -> bool {
        auto* svc = core::ServiceInstanceSlot<UiTreeService>::get();
        if (!svc || !svc->ui_ || node_handle == kInvalidNodeHandle) return false;
        return svc->ui_->remove_node(node_handle);
    };
    const auto ui_tree_create_container_handle = [](const char* mod_id, uint64_t parent_handle, int32_t z_order) -> uint64_t {
        auto* svc = core::ServiceInstanceSlot<UiTreeService>::get();
        if (!svc || !mod_id || !mod_id[0]) return kInvalidNodeHandle;
        return svc->create_container(mod_id, parent_handle, z_order);
    };
    const auto ui_tree_create_sprite_handle = [](const char* mod_id, uint64_t parent_handle,
                                            const char* texture_path, int32_t z_order) -> uint64_t {
        auto* svc = core::ServiceInstanceSlot<UiTreeService>::get();
        if (!svc || !svc->ui_ || !mod_id || !mod_id[0] || !texture_path) return kInvalidNodeHandle;
        return svc->ui_->create_sprite(mod_id, parent_handle, texture_path, z_order);
    };
    const auto ui_tree_create_native_button_handle = [](const char* mod_id, uint64_t parent_handle,
                                                   const char* normal_tex, const char* pressed_tex, int32_t z_order,
                                                   ArkUiButtonClickFn on_click, void* user_data) -> uint64_t {
        auto* svc = core::ServiceInstanceSlot<UiTreeService>::get();
        if (!svc || !svc->ui_ || !mod_id || !mod_id[0]) return kInvalidNodeHandle;
        std::function<void()> cb;
        if (on_click) {
            cb = [on_click, user_data]() { on_click(user_data); };
        }
        return svc->ui_->create_native_button(mod_id, parent_handle,
                                              normal_tex ? normal_tex : "",
                                              pressed_tex ? pressed_tex : "",
                                              z_order, std::move(cb));
    };
    const auto ui_tree_draw_line = [](uint64_t draw_node_handle, float x1, float y1, float x2, float y2,
                                 float thickness, uint8_t r, uint8_t g, uint8_t b, uint8_t a) -> bool {
        auto* svc = core::ServiceInstanceSlot<UiTreeService>::get();
        if (!svc || !svc->ui_ || draw_node_handle == kInvalidNodeHandle) return false;
        return svc->ui_->draw_line(draw_node_handle, x1, y1, x2, y2, thickness, Color4u8{r, g, b, a});
    };
    const auto ui_tree_set_handle_scale = [](uint64_t node_handle, float sx, float sy) -> bool {
        auto* svc = core::ServiceInstanceSlot<UiTreeService>::get();
        return svc && svc->ui_ && node_handle != kInvalidNodeHandle && svc->ui_->set_scale(node_handle, sx, sy);
    };
    const auto ui_tree_set_handle_rotation = [](uint64_t node_handle, float degrees) -> bool {
        auto* svc = core::ServiceInstanceSlot<UiTreeService>::get();
        return svc && svc->ui_ && node_handle != kInvalidNodeHandle && svc->ui_->set_rotation(node_handle, degrees);
    };
    const auto ui_tree_set_handle_anchor = [](uint64_t node_handle, float ax, float ay) -> bool {
        auto* svc = core::ServiceInstanceSlot<UiTreeService>::get();
        return svc && svc->ui_ && node_handle != kInvalidNodeHandle && svc->ui_->set_anchor(node_handle, ax, ay);
    };
    const auto ui_tree_set_handle_opacity = [](uint64_t node_handle, uint8_t opacity) -> bool {
        auto* svc = core::ServiceInstanceSlot<UiTreeService>::get();
        return svc && svc->ui_ && node_handle != kInvalidNodeHandle && svc->ui_->set_opacity(node_handle, opacity);
    };
    const auto ui_tree_set_handle_visible = [](uint64_t node_handle, bool visible) -> bool {
        auto* svc = core::ServiceInstanceSlot<UiTreeService>::get();
        return svc && svc->ui_ && node_handle != kInvalidNodeHandle && svc->ui_->set_visible(node_handle, visible);
    };
    const auto ui_tree_is_handle_visible = [](uint64_t node_handle, bool* out_visible) -> bool {
        auto* svc = core::ServiceInstanceSlot<UiTreeService>::get();
        if (!svc || !svc->ui_ || !out_visible || node_handle == kInvalidNodeHandle) return false;
        const auto v = svc->ui_->is_visible(node_handle);
        if (!v) return false;
        *out_visible = *v;
        return true;
    };
    const auto ui_tree_set_handle_skew = [](uint64_t node_handle, float skew_x, float skew_y) -> bool {
        auto* svc = core::ServiceInstanceSlot<UiTreeService>::get();
        return svc && node_handle != kInvalidNodeHandle && svc->set_skew(node_handle, skew_x, skew_y);
    };
    const auto ui_tree_set_handle_sprite_texture = [](uint64_t node_handle, const char* texture_path) -> bool {
        auto* svc = core::ServiceInstanceSlot<UiTreeService>::get();
        return svc && svc->ui_ && texture_path && node_handle != kInvalidNodeHandle &&
               svc->ui_->set_sprite_texture(node_handle, texture_path);
    };
    const auto ui_tree_size_handle_sprite = [](uint64_t node_handle, float width, float height) -> bool {
        auto* svc = core::ServiceInstanceSlot<UiTreeService>::get();
        return svc && svc->ui_ && node_handle != kInvalidNodeHandle && svc->ui_->size_sprite(node_handle, width, height);
    };
    const auto ui_tree_set_handle_transform_3d = [](uint64_t node_handle, uint32_t transform_kind,
                                               float x, float y, float z) -> bool {
        auto* svc = core::ServiceInstanceSlot<UiTreeService>::get();
        if (!svc || !svc->ui_ || node_handle == kInvalidNodeHandle || transform_kind > 2u) return false;
        return svc->ui_->set_transform_3d(
            node_handle, static_cast<ArkNodeTransform3D>(transform_kind), ArkVec3{x, y, z});
    };
    const auto ui_tree_get_handle_children = [](uint64_t parent_handle, uint64_t* out_handles, size_t capacity) -> size_t {
        auto* svc = core::ServiceInstanceSlot<UiTreeService>::get();
        if (!svc || !svc->ui_ || parent_handle == kInvalidNodeHandle) return 0u;
        const auto children = svc->ui_->get_children(parent_handle);
        if (out_handles && capacity > 0) {
            const size_t n = std::min(children.size(), capacity);
            for (size_t i = 0; i < n; ++i) out_handles[i] = children[i];
        }
        return children.size();
    };
    const auto ui_tree_raw_node_of = [](uint64_t node_handle) -> void* {
        auto* svc = core::ServiceInstanceSlot<UiTreeService>::get();
        return (svc && svc->ui_ && node_handle != kInvalidNodeHandle) ? svc->ui_->raw_node_of(node_handle) : nullptr;
    };
    const auto ui_tree_owner_scene_of = [](uint64_t node_handle) -> void* {
        auto* svc = core::ServiceInstanceSlot<UiTreeService>::get();
        return (svc && svc->ui_ && node_handle != kInvalidNodeHandle) ? svc->ui_->owner_scene_of(node_handle) : nullptr;
    };
    const auto ui_tree_wrap_mod_node = [](const char* mod_id, void* native_ptr,
                                     void* owner_scene, uint64_t parent_handle) -> uint64_t {
        auto* svc = core::ServiceInstanceSlot<UiTreeService>::get();
        if (!svc || !svc->ui_ || !mod_id || !mod_id[0] || !native_ptr) return kInvalidNodeHandle;
        return svc->ui_->wrap_mod_node(mod_id, native_ptr, owner_scene, parent_handle);
    };
    const auto ui_tree_wrap_borrowed_node = [](void* native_ptr, void* owner_scene) -> uint64_t {
        auto* svc = core::ServiceInstanceSlot<UiTreeService>::get();
        if (!svc || !svc->ui_ || !native_ptr) return kInvalidNodeHandle;
        return svc->ui_->wrap_borrowed_node(native_ptr, owner_scene);
    };
    const auto ui_tree_add_child_raw = [](void* parent_ptr, void* child_ptr, int32_t z_order) -> bool {
        auto* svc = core::ServiceInstanceSlot<UiTreeService>::get();
        if (!svc || !parent_ptr || !child_ptr) return false;
        const auto pview = bindings::CocosNodeView(parent_ptr, svc->bindings_.get());
        pview.add_child(child_ptr, z_order);
        if (svc->bindings_.get().verified_layout) {
            const uint16_t pmask = pview.camera_mask_field();
            if (pmask != 0 && pmask != 1) {
                bindings::CocosNodeView(child_ptr, svc->bindings_.get()).set_camera_mask(pmask, true);
            }
        }
        return true;
    };
    const auto ui_tree_start_tween = [](const ArkTweenHandleSpec* spec) -> uint64_t {
        auto* svc = core::ServiceInstanceSlot<UiTreeService>::get();
        if (!svc || !svc->tween_ || !spec || spec->node_handle == kInvalidNodeHandle) return kInvalidTweenHandle;
        TweenSpec ts{};
        ts.target = spec->node_handle;
        ts.property = static_cast<TweenProperty>(std::min<uint32_t>(spec->prop, 6u));
        ts.ease = static_cast<EaseType>(std::min<uint32_t>(spec->ease, 8u));
        if (spec->has_from) {
            ts.from_a = spec->from_x;
            ts.from_b = spec->from_y;
        }
        ts.to_a = spec->to_x;
        ts.to_b = spec->to_y;
        ts.duration_sec = spec->duration_sec;
        ts.delay_sec = spec->delay_sec;
        ts.repeat_count = spec->repeat_count;
        ts.ping_pong = (spec->ping_pong != 0);
        if (spec->on_complete) {
            auto fn = spec->on_complete;
            void* ud = spec->user_data;
            ts.on_complete = [fn, ud]() { fn(ud); };
        }
        return svc->tween_->start(std::move(ts));
    };
    const auto ui_tree_cancel_tween = [](uint64_t tween_handle) -> bool {
        auto* svc = core::ServiceInstanceSlot<UiTreeService>::get();
        return svc && svc->tween_ && tween_handle != kInvalidTweenHandle && svc->tween_->cancel(tween_handle);
    };
    const auto ui_tree_fx_fade = [](uint64_t node_handle, uint8_t from_alpha, uint8_t to_alpha,
                               float duration_sec, uint32_t ease) -> uint64_t {
        auto* svc = core::ServiceInstanceSlot<UiTreeService>::get();
        if (!svc || !svc->tween_ || node_handle == kInvalidNodeHandle) return kInvalidTweenHandle;
        return svc->tween_->fx_fade(node_handle, from_alpha, to_alpha, duration_sec,
                                    static_cast<EaseType>(std::min<uint32_t>(ease, 8u)));
    };
    const auto ui_tree_fx_move = [](uint64_t node_handle, float target_x, float target_y,
                               float duration_sec, uint32_t ease) -> uint64_t {
        auto* svc = core::ServiceInstanceSlot<UiTreeService>::get();
        if (!svc || !svc->tween_ || node_handle == kInvalidNodeHandle) return kInvalidTweenHandle;
        return svc->tween_->fx_move(node_handle, target_x, target_y, duration_sec,
                                    static_cast<EaseType>(std::min<uint32_t>(ease, 8u)));
    };
    const auto ui_tree_get_by_id = [](const char* node_id, uint64_t root_handle) -> uint64_t {
        auto* svc = core::ServiceInstanceSlot<UiTreeService>::get();
        if (!svc || !node_id || !node_id[0]) return kInvalidNodeHandle;
        return svc->get_by_id(node_id, root_handle);
    };
    const auto ui_tree_set_node_id = [](uint64_t node_handle, const char* node_id) -> bool {
        auto* svc = core::ServiceInstanceSlot<UiTreeService>::get();
        return svc && node_handle != kInvalidNodeHandle && node_id && node_id[0] &&
               svc->set_node_id(node_handle, node_id);
    };
    const auto ui_tree_get_node_id = [](uint64_t node_handle, char* out_buf, size_t out_cap) -> size_t {
        auto* svc = core::ServiceInstanceSlot<UiTreeService>::get();
        if (!svc || node_handle == kInvalidNodeHandle) return 0;
        const std::string id = svc->get_node_id(node_handle);
        if (out_buf && out_cap > 0) copy_cstr(out_buf, out_cap, id);
        return id.size();
    };
    const auto ui_tree_set_axis_layout = [](uint64_t container_handle, const ArkAxisLayoutSpec* spec) -> bool {
        auto* svc = core::ServiceInstanceSlot<UiTreeService>::get();
        if (!svc || !svc->layout_ || container_handle == kInvalidNodeHandle || !spec) return false;
        if (spec->struct_size < sizeof(ArkAxisLayoutSpec)) return false;
        AxisLayoutSpec s{};
        s.axis = (spec->axis == 1u) ? LayoutAxis::Column : LayoutAxis::Row;
        s.main_align = static_cast<AxisAlignment>(std::min<uint8_t>(spec->main_align, 4u));
        s.cross_align = static_cast<AxisAlignment>(std::min<uint8_t>(spec->cross_align, 2u));
        s.auto_scale = (spec->flags & (1u << 0)) != 0;
        s.auto_grow = (spec->flags & (1u << 1)) != 0;
        s.wrap = (spec->flags & (1u << 2)) != 0;
        s.reverse = (spec->flags & (1u << 3)) != 0;
        s.ignore_invisible = (spec->flags & (1u << 4)) != 0;
        s.respect_safe_area = (spec->flags & (1u << 5)) != 0;
        s.gap = spec->gap;
        s.padding_left = spec->padding_left;
        s.padding_right = spec->padding_right;
        s.padding_top = spec->padding_top;
        s.padding_bottom = spec->padding_bottom;
        s.max_main_extent = spec->max_main_extent;
        s.default_child_w = spec->default_child_w;
        s.default_child_h = spec->default_child_h;
        return svc->layout_->set_axis_layout(container_handle, s, true);
    };
    const auto ui_tree_set_anchor_layout = [](uint64_t container_handle, const ArkAnchorLayoutSpec* spec) -> bool {
        auto* svc = core::ServiceInstanceSlot<UiTreeService>::get();
        if (!svc || !svc->layout_ || container_handle == kInvalidNodeHandle || !spec) return false;
        if (spec->struct_size < sizeof(ArkAnchorLayoutSpec)) return false;
        AnchorLayoutSpec s{};
        s.default_anchor = static_cast<LayoutAnchor>(std::min<uint8_t>(spec->default_anchor, 8u));
        s.respect_safe_area = (spec->flags & (1u << 0)) != 0;
        s.ignore_invisible = (spec->flags & (1u << 1)) != 0;
        s.margin_top = spec->margin_top;
        s.margin_bottom = spec->margin_bottom;
        s.margin_left = spec->margin_left;
        s.margin_right = spec->margin_right;
        return svc->layout_->set_anchor_layout(container_handle, s, true);
    };
    const auto ui_tree_set_anchor_layout_child = [](uint64_t container_handle, uint64_t child_handle,
                                                    uint8_t anchor, float offset_x, float offset_y) -> bool {
        auto* svc = core::ServiceInstanceSlot<UiTreeService>::get();
        if (!svc || !svc->layout_) return false;
        AnchorChildConstraint c{};
        c.anchor = static_cast<LayoutAnchor>(std::min<uint8_t>(anchor, 8u));
        c.offset_x = offset_x;
        c.offset_y = offset_y;
        return svc->layout_->set_anchor_child_constraint(container_handle, child_handle, c, true);
    };
    const auto ui_tree_clear_layout = [](uint64_t container_handle) -> bool {
        auto* svc = core::ServiceInstanceSlot<UiTreeService>::get();
        return svc && svc->layout_ && svc->layout_->clear_layout(container_handle);
    };
    const auto ui_tree_update_layout = [](uint64_t container_handle) -> bool {
        auto* svc = core::ServiceInstanceSlot<UiTreeService>::get();
        return svc && svc->layout_ && svc->layout_->update_layout(container_handle);
    };

    const auto ui_tree_get_or_create_field_blob = [](uint64_t handle, const char* owner, const char* key,
            size_t size, size_t alignment, ArkNodeFieldConstruct construct, ArkNodeFieldDestroy destroy,
            void* context) -> void* {
        auto* svc = core::ServiceInstanceSlot<UiTreeService>::get();
        return svc && owner && key ? svc->get_or_create_field(handle, owner, key, size, alignment,
                                                               construct, destroy, context) : nullptr;
    };
    const auto ui_tree_erase_field_blob = [](uint64_t handle, const char* owner, const char* key) -> bool {
        auto* svc = core::ServiceInstanceSlot<UiTreeService>::get();
        return svc && svc->ui_ && owner && key &&
               svc->fields_.erase({svc->ui_->raw_node_of(handle), handle}, owner, key);
    };
    const auto ui_tree_get_handle_text = [](uint64_t label_handle, char* out_buf, size_t out_cap,
                                            size_t* out_len) -> bool {
        if (out_len) *out_len = 0;
        if (out_buf && out_cap > 0) out_buf[0] = '\0';
        auto* svc = core::ServiceInstanceSlot<UiTreeService>::get();
        if (!svc || !svc->ui_) return false;
        const auto text = svc->ui_->get_text(label_handle);
        if (!text) return false;
        if (out_len) *out_len = text->size();
        if (out_buf && out_cap > 0) copy_cstr(out_buf, out_cap, *text);
        return true;
    };
    const auto ui_tree_find_child_recursive_handle = [](uint64_t parent_handle, const char* name,
                                                        int32_t max_depth) -> uint64_t {
        auto* svc = core::ServiceInstanceSlot<UiTreeService>::get();
        if (!svc || !svc->ui_ || !name || !name[0]) return kInvalidNodeHandle;
        const int depth = max_depth > 0 ? std::min<int>(max_depth, 32) : 12;
        return svc->ui_->find_child_recursive(parent_handle, name, depth);
    };
    const auto ui_tree_get_texture_memory_stats = [](const char* mod_id, ArkUiTextureMemoryStats* out) -> bool {
        if (!out) return false;
        std::memset(out, 0, sizeof(*out));
        auto* svc = core::ServiceInstanceSlot<UiTreeService>::get();
        if (!svc || !svc->ui_) return false;
        const auto s = svc->ui_->get_texture_memory_stats(mod_id ? std::string_view(mod_id) : std::string_view{});
        out->total_bytes = s.total_bytes;
        out->budget_bytes = s.budget_bytes;
        out->texture_count = s.texture_count;
        out->atlas_count = s.atlas_count;
        out->active_ref_textures = s.active_ref_textures;
        out->evictions = s.evictions;
        out->gc_runs = s.gc_runs;
        return true;
    };
    const auto ui_tree_set_texture_memory_budget = [](uint64_t budget_bytes) -> bool {
        auto* svc = core::ServiceInstanceSlot<UiTreeService>::get();
        return svc && svc->ui_ && svc->ui_->set_texture_memory_budget_bytes(budget_bytes);
    };
    const auto ui_tree_purge_unused_textures = []() -> uint32_t {
        auto* svc = core::ServiceInstanceSlot<UiTreeService>::get();
        return (svc && svc->ui_) ? svc->ui_->purge_unused_textures() : 0u;
    };

    exported_api_ = idl::make_ArkUiTreeAPI(
        ui_tree_is_ready,
        ui_tree_is_csb_hook_installed,
        ui_tree_get_running_scene,
        ui_tree_inspect_node,
        ui_tree_find_by_path,
        ui_tree_find_by_tag,
        ui_tree_find_by_rtti,
        ui_tree_reparent_node,
        ui_tree_clone_widget,
        ui_tree_set_name,
        ui_tree_set_tag,
        ui_tree_set_skew,
        ui_tree_set_widget_enabled,
        ui_tree_set_widget_touch_enabled,
        ui_tree_set_layout_clipping,
        ui_tree_create_node,
        ui_tree_create_layout,
        ui_tree_create_clipping_node,
        ui_tree_create_scale9_sprite,
        ui_tree_register_csb_callback,
        ui_tree_unregister_csb_callback,
        ui_tree_unregister_mod,
        ui_tree_get_visible_rect,
        ui_tree_is_handle_valid,
        ui_tree_create_draw_node,
        ui_tree_draw_solid_rect,
        ui_tree_draw_rect,
        ui_tree_create_label,
        ui_tree_set_handle_position,
        ui_tree_set_handle_text,
        ui_tree_remove_handle_node,
        ui_tree_create_container_handle,
        ui_tree_create_sprite_handle,
        ui_tree_create_native_button_handle,
        ui_tree_draw_line,
        ui_tree_set_handle_scale,
        ui_tree_set_handle_rotation,
        ui_tree_set_handle_anchor,
        ui_tree_set_handle_opacity,
        ui_tree_set_handle_visible,
        ui_tree_is_handle_visible,
        ui_tree_set_handle_skew,
        ui_tree_set_handle_sprite_texture,
        ui_tree_size_handle_sprite,
        ui_tree_set_handle_transform_3d,
        ui_tree_get_handle_children,
        ui_tree_raw_node_of,
        ui_tree_owner_scene_of,
        ui_tree_wrap_mod_node,
        ui_tree_wrap_borrowed_node,
        ui_tree_add_child_raw,
        ui_tree_start_tween,
        ui_tree_cancel_tween,
        ui_tree_fx_fade,
        ui_tree_fx_move,
        ui_tree_get_by_id,
        ui_tree_set_node_id,
        ui_tree_get_node_id,
        ui_tree_set_axis_layout,
        ui_tree_set_anchor_layout,
        ui_tree_set_anchor_layout_child,
        ui_tree_clear_layout,
        ui_tree_update_layout,
        ui_tree_get_or_create_field_blob,
        ui_tree_erase_field_blob,
        ui_tree_get_handle_text,
        ui_tree_find_child_recursive_handle,
        ui_tree_get_texture_memory_stats,
        ui_tree_set_texture_memory_budget,
        ui_tree_purge_unused_textures);
}

bool UiTreeService::bind_host(const core::IBinaryImage& image,
                              const core::RttiResolver& rtti,
                              core::ModBus* mod_bus) {
    bindings_.set_from_image(image);
    native_rtti_ = image.supports_native_game_abi() ? &rtti : nullptr;
    using F = bindings::CocosFactorySignatures;
    core::SignatureResolver sig(image);
    auto v = [&](const core::VerifiedEntry& e) -> uintptr_t {
        auto hit = sig.verify_entry(e);
        return hit ? *hit : 0;
    };

    director_inst_addr_           = v(F::kDirectorGetInstance);
    ref_retain_addr_              = v(F::kRefRetain);
    ref_release_addr_             = v(F::kRefRelease);
    node_create_addr_             = v(F::kNodeCreate);
    layout_create_addr_           = v(F::kUiLayoutCreate);
    clipping_create_addr_         = v(F::kClippingNodeCreate);
    clipping_create_stencil_addr_ = v(F::kClippingNodeCreateStencil);
    scale9_create_addr_           = v(F::kUiScale9SpriteCreate);
    widget_clone_addr_            = v(F::kUiWidgetClone);
    text_get_string_addr_         = v(F::kTextGetString);

    vtable_to_class_.clear();
    widget_vtables_.clear();
    layout_vtables_.clear();
    text_vtables_.clear();

    for (const auto& [name, rc] : rtti.classes()) {
        if (rc.vtable_vaddr == 0) continue;
        vtable_to_class_[rc.vtable_vaddr] = name;
        if (rtti.is_derived_from(name, "N7cocos2d2ui6WidgetE")) {
            widget_vtables_.insert(rc.vtable_vaddr);
        }
        if (rtti.is_derived_from(name, "N7cocos2d2ui6LayoutE")) {
            layout_vtables_.insert(rc.vtable_vaddr);
        }
        if (rtti.is_derived_from(name, "N7cocos2d2ui4TextE")) {
            text_vtables_.insert(rc.vtable_vaddr);
        }
    }

    bound_ = (director_inst_addr_ != 0) || !vtable_to_class_.empty();
    active_guard_.bind(this);
    mod_bus_ = mod_bus;
    if (mod_bus_) {
        idl::export_api(*mod_bus_, exported_api_);
    }

    log(ARK_LOG_INFO,
        "Bound UiTreeService: rtti_vtables=" + std::to_string(vtable_to_class_.size()) +
            " widgets=" + std::to_string(widget_vtables_.size()) +
            " layouts=" + std::to_string(layout_vtables_.size()) +
            " factories=" + std::string(node_create_addr_ && layout_create_addr_ && widget_clone_addr_ ? "1" : "0"));
    return bound_;
}

bool UiTreeService::install_csb_hook(const core::IBinaryImage& /*image*/, core::NativeHookRegistry& hooks) {
    if (csb_hook_installed_) return true;
    using F = bindings::CocosFactorySignatures;
    ArkHookResult reg{};
    if (!hooks.hook_inline_verified("ark.ui_tree", F::kCSLoaderCreateNode,
                                    reinterpret_cast<void*>(&UiTreeService::hook_csloader_create_node),
                                    100, &reg)) {
        log(ARK_LOG_WARN, "CSLoader::createNode hook skipped (inline unavailable or signature mismatch)");
        return false;
    }
    hooks_ = &hooks;
    csb_hook_reg_ = reg;
    next_csloader_create_node_.store(reg.next_fn_slot, std::memory_order_release);
    csb_hook_installed_ = true;
    log(ARK_LOG_INFO, "Installed CSLoader::createNode .csb load patcher hook");
    return true;
}

void UiTreeService::unbind() {
    if (hooks_ && csb_hook_installed_) {
        hooks_->unhook(csb_hook_reg_.handle, "ark.ui_tree");
        csb_hook_installed_ = false;
        csb_hook_reg_ = {};
        next_csloader_create_node_.store(nullptr, std::memory_order_release);
        hooks_ = nullptr;
    }
    if (mod_bus_) {
        idl::unexport_api(*mod_bus_, exported_api_);
        mod_bus_ = nullptr;
    }
    active_guard_.reset();
    bound_ = false;
    std::lock_guard lock(mutex_);
    csb_patches_.clear();
    recent_csb_loads_.clear();
    raw_to_node_id_.clear();
    scene_node_ids_.clear();
}

UiTreeStatus UiTreeService::status() const {
    std::lock_guard lock(mutex_);
    UiTreeStatus st{};
    st.bound = bound_;
    st.csb_hook_installed = csb_hook_installed_;
    st.factories_ready = (node_create_addr_ != 0 && layout_create_addr_ != 0 &&
                          clipping_create_addr_ != 0 && widget_clone_addr_ != 0);
    st.indexed_rtti_vtables = vtable_to_class_.size();
    st.active_csb_patches = csb_patches_.size();
    st.total_csb_loads = total_csb_loads_;
    return st;
}


bool UiTreeService::pattern_matches(std::string_view pattern, std::string_view csb_path) {
    if (pattern.empty() || pattern == "*") return true;
    return icontains(csb_path, pattern);
}

uint64_t UiTreeService::register_native_csb_callback(std::string_view mod_id,
                                                     std::string_view path_pattern,
                                                     int32_t priority,
                                                     ArkCsbLoadCallback cb,
                                                     void* user_data) {
    if (mod_id.empty() || !cb) return 0;
    std::lock_guard lock(mutex_);
    const uint64_t h = next_patch_handle_++;
    CsbPatchEntry e{};
    e.handle = h;
    e.owner_mod_id = std::string(mod_id);
    e.pattern = std::string(path_pattern);
    e.priority = priority;
    e.native_cb = cb;
    e.native_ud = user_data;
    csb_patches_.push_back(std::move(e));
    std::stable_sort(csb_patches_.begin(), csb_patches_.end(),
                     [](const CsbPatchEntry& a, const CsbPatchEntry& b) { return a.priority > b.priority; });
    return h;
}

uint64_t UiTreeService::register_managed_csb_callback(std::string_view mod_id,
                                                      std::string_view path_pattern,
                                                      int32_t priority,
                                                      ManagedCsbCallback cb) {
    if (mod_id.empty() || !cb) return 0;
    std::lock_guard lock(mutex_);
    const uint64_t h = next_patch_handle_++;
    CsbPatchEntry e{};
    e.handle = h;
    e.owner_mod_id = std::string(mod_id);
    e.pattern = std::string(path_pattern);
    e.priority = priority;
    e.managed_cb = std::move(cb);
    csb_patches_.push_back(std::move(e));
    std::stable_sort(csb_patches_.begin(), csb_patches_.end(),
                     [](const CsbPatchEntry& a, const CsbPatchEntry& b) { return a.priority > b.priority; });
    return h;
}

uint64_t UiTreeService::register_declarative_csb_patch(std::string_view mod_id,
                                                       std::string_view path_pattern,
                                                       int32_t priority,
                                                       std::vector<CsbPatchOp> ops) {
    if (mod_id.empty() || ops.empty()) return 0;
    std::lock_guard lock(mutex_);
    const uint64_t h = next_patch_handle_++;
    CsbPatchEntry e{};
    e.handle = h;
    e.owner_mod_id = std::string(mod_id);
    e.pattern = std::string(path_pattern);
    e.priority = priority;
    e.declarative_ops = std::move(ops);
    csb_patches_.push_back(std::move(e));
    std::stable_sort(csb_patches_.begin(), csb_patches_.end(),
                     [](const CsbPatchEntry& a, const CsbPatchEntry& b) { return a.priority > b.priority; });
    return h;
}

bool UiTreeService::unregister_csb_patch(std::string_view mod_id, uint64_t handle) {
    if (handle == 0) return false;
    std::lock_guard lock(mutex_);
    const size_t before = csb_patches_.size();
    std::erase_if(csb_patches_, [&](const CsbPatchEntry& e) {
        return e.handle == handle && (mod_id.empty() || e.owner_mod_id == mod_id);
    });
    return csb_patches_.size() != before;
}

size_t UiTreeService::unregister_mod(std::string_view mod_id) {
    if (mod_id.empty()) return 0;
    if (shadow_) (void)shadow_->unregister_mod(mod_id);
    fields_.unload(mod_id);
    std::lock_guard lock(mutex_);
    const size_t before = csb_patches_.size();
    std::erase_if(csb_patches_, [&](const CsbPatchEntry& e) { return e.owner_mod_id == mod_id; });
    return before - csb_patches_.size();
}

void UiTreeService::apply_declarative_ops(void* root_node,
                                          void* owner_scene,
                                          const std::vector<CsbPatchOp>& ops) const {
    if (!root_node) return;
    void* scene = owner_scene ? owner_scene : CocosBridge::current_init_scene();
    if (!scene) scene = get_running_scene_raw();
    if (!scene) scene = root_node;

    for (const auto& op : ops) {
        void* target = find_by_path_raw(root_node, op.path);
        if (!target) continue;
        if (op.remove) {
            if (ui_) ui_->invalidate_raw_node(target);
            bindings::CocosNodeView(target, bindings_.get()).remove_from_parent_and_cleanup(true);
            continue;
        }
        const ArkNodeHandle h = ui_ ? ui_->wrap_borrowed_node(target, scene) : kInvalidNodeHandle;
        if (op.visible.has_value() && h != kInvalidNodeHandle) ui_->set_visible(h, *op.visible);
        if ((op.x.has_value() || op.y.has_value() || op.offset_x.has_value() || op.offset_y.has_value()) &&
            h != kInvalidNodeHandle) {
            const auto cur = ui_->get_position(h).value_or(Vec2f{0.0f, 0.0f});
            const float nx = op.x.value_or(cur.x) + op.offset_x.value_or(0.0f);
            const float ny = op.y.value_or(cur.y) + op.offset_y.value_or(0.0f);
            ui_->set_position(h, nx, ny);
        }
        if ((op.scale_x.has_value() || op.scale_y.has_value()) && h != kInvalidNodeHandle) {
            const auto cur = ui_->get_scale(h).value_or(Vec2f{1.0f, 1.0f});
            ui_->set_scale(h, op.scale_x.value_or(cur.x), op.scale_y.value_or(cur.y));
        }
        if (op.rotation.has_value() && h != kInvalidNodeHandle) ui_->set_rotation(h, *op.rotation);
        if (op.skew_x.has_value() || op.skew_y.has_value()) {
            const bindings::CocosNodeView target_node(target, bindings_.get());
            const float sx = op.skew_x.value_or(target_node.skew_x());
            const float sy = op.skew_y.value_or(target_node.skew_y());
            (void)set_skew_raw(target, sx, sy);
        }
        if ((op.anchor_x.has_value() || op.anchor_y.has_value()) && h != kInvalidNodeHandle) {
            const auto cur = ui_->get_anchor(h).value_or(Vec2f{0.5f, 0.5f});
            ui_->set_anchor(h, op.anchor_x.value_or(cur.x), op.anchor_y.value_or(cur.y));
        }
        if ((op.width.has_value() || op.height.has_value()) && h != kInvalidNodeHandle) {
            const auto cur = ui_->get_content_size(h).value_or(Vec2f{0.0f, 0.0f});
            ui_->set_content_size(h, op.width.value_or(cur.x), op.height.value_or(cur.y));
        }
        if (op.opacity.has_value() && h != kInvalidNodeHandle) ui_->set_opacity(h, *op.opacity);
        if (op.color.has_value() && h != kInvalidNodeHandle) ui_->set_color(h, *op.color);
        if (op.z_order.has_value() && h != kInvalidNodeHandle) ui_->set_local_z_order(h, *op.z_order);
        if (op.tag.has_value()) (void)set_tag_raw(target, *op.tag);
        if (op.rename.has_value()) (void)set_name_raw(target, *op.rename);
        if (op.text.has_value() && h != kInvalidNodeHandle) (void)ui_->set_text(h, *op.text);
        if (op.texture.has_value() && h != kInvalidNodeHandle) (void)ui_->set_sprite_texture(h, *op.texture);
        if (op.widget_enabled.has_value()) (void)set_widget_enabled_raw(target, *op.widget_enabled);
        if (op.touch_enabled.has_value()) (void)set_widget_touch_enabled_raw(target, *op.touch_enabled);
        if (op.clipping.has_value()) (void)set_layout_clipping_raw(target, *op.clipping);
    }
}

void UiTreeService::on_csb_loaded(std::string_view csb_path, void* root_node, void* owner_scene) {
    if (!root_node) return;
    std::vector<CsbPatchEntry> matched;
    {
        std::lock_guard lock(mutex_);
        ++total_csb_loads_;
        if (!csb_path.empty()) {
            recent_csb_loads_.emplace_back(csb_path);
            if (recent_csb_loads_.size() > 64) recent_csb_loads_.pop_front();
        }
        if (!csb_patches_.empty()) {
            for (const auto& e : csb_patches_) {
                if (pattern_matches(e.pattern, csb_path)) {
                    matched.push_back(e);
                }
            }
        }
    }
    const bool is_semantic_csb =
        !csb_path.empty() &&
        (icontains(csb_path, "TopBar") || icontains(csb_path, "top_bar") ||
         icontains(csb_path, "MainMenu") || icontains(csb_path, "SongSelect") ||
         icontains(csb_path, "Pause") || icontains(csb_path, "Settings") ||
         icontains(csb_path, "Result") || icontains(csb_path, "Partner"));
    if (!is_semantic_csb && matched.empty()) return;

    void* scene = owner_scene ? owner_scene : CocosBridge::current_init_scene();
    if (!scene) scene = get_running_scene_raw();
    if (!scene) scene = root_node;

    // Always inject built-in semantic node IDs for well-known .csb templates BEFORE user patches run.
    if (is_semantic_csb) {
        inject_csb_node_ids(csb_path, root_node, scene);
    }
    if (matched.empty()) return;

    ScopedActiveCsbRoot active_csb_guard(root_node);
    const ArkNodeHandle root_h = ui_ ? ui_->wrap_borrowed_node(root_node, scene) : kInvalidNodeHandle;
    const std::string path_owned(csb_path);

    for (const auto& e : matched) {
        if (!e.declarative_ops.empty()) {
            apply_declarative_ops(root_node, scene, e.declarative_ops);
        }
        if (e.native_cb) {
            e.native_cb(path_owned.c_str(), root_node, e.native_ud);
        }
        if (e.managed_cb && root_h != kInvalidNodeHandle && (!ui_ || ui_->is_valid(root_h))) {
            e.managed_cb(path_owned, root_h);
        }
    }
}

UiTreeService::ScopedCsbBypass::ScopedCsbBypass() noexcept { ++csb_bypass_depth(); }
UiTreeService::ScopedCsbBypass::~ScopedCsbBypass() noexcept { --csb_bypass_depth(); }

std::vector<std::string> UiTreeService::recent_csb_loads() const {
    std::lock_guard lock(mutex_);
    return {recent_csb_loads_.begin(), recent_csb_loads_.end()};
}


void* UiTreeService::hook_csloader_create_node(const void* filename_game_str) {
    auto* svc = core::ServiceInstanceSlot<UiTreeService>::get();
    void* const* next_slot = svc ? svc->next_csloader_create_node_.load(std::memory_order_acquire) : nullptr;
    void* next_fn = next_slot ? *next_slot : nullptr;
    if (!next_fn) return nullptr;

    void* root = reinterpret_cast<CsLoaderCreateFn>(next_fn)(filename_game_str);
    if (svc && root && csb_bypass_depth() == 0) {
        static thread_local int s_reentry = 0;
        if (s_reentry < 4) {
            ++s_reentry;
            const std::string csb_path = read_game_str(filename_game_str);
            svc->on_csb_loaded(csb_path, root, nullptr);
            --s_reentry;
        }
    }
    return root;
}

} // namespace ark::runtime
