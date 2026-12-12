#include "ui_service/ui_tree_service.hpp"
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

struct StackGameString {
    std::string owned;
    bindings::GameStdString gs{};
    explicit StackGameString(std::string_view sv)
        : owned(sv), gs(bindings::GameStdString::make_borrowed(owned)) {}
    const bindings::GameStdString* ptr() const noexcept { return &gs; }
};

std::string read_game_str(const void* gs_ptr) {
    if (!gs_ptr) return {};
    bindings::GameStdString gs{};
    std::memcpy(&gs, gs_ptr, sizeof(gs));
    const std::string_view sv = gs.view();
    if (sv.size() > 4096) return {};
    return std::string(sv);
}

uintptr_t read_vptr(const void* obj) noexcept {
    if (!obj) return 0;
    return reinterpret_cast<uintptr_t>(core::ShadowVTableManager::canonical_vtable(obj));
}

void copy_cstr(char* dst, size_t cap, std::string_view src) noexcept {
    if (!dst || cap == 0) return;
    const size_t n = std::min(src.size(), cap - 1);
    if (n > 0) std::memcpy(dst, src.data(), n);
    dst[n] = '\0';
}

bool icontains(std::string_view haystack, std::string_view needle) noexcept {
    if (needle.empty()) return true;
    if (needle.size() > haystack.size()) return false;
    for (size_t i = 0; i + needle.size() <= haystack.size(); ++i) {
        bool ok = true;
        for (size_t j = 0; j < needle.size(); ++j) {
            if (std::tolower(static_cast<unsigned char>(haystack[i + j])) !=
                std::tolower(static_cast<unsigned char>(needle[j]))) {
                ok = false;
                break;
            }
        }
        if (ok) return true;
    }
    return false;
}

using DirectorInstFn      = void* (*)();
using RefFn               = void (*)(void*);
using CreateNoArgFn       = void* (*)();
using CreateStencilFn     = void* (*)(void*);
using WidgetCloneFn       = void* (*)(void*);
using CsLoaderCreateFn    = void* (*)(const void*);
using TextGetStringFn     = const bindings::GameStdString* (*)(void*);

} // namespace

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

void* UiTreeService::get_running_scene_raw() const {
    if (!director_inst_addr_) return nullptr;
    void* director = reinterpret_cast<DirectorInstFn>(director_inst_addr_)();
    if (!director) return nullptr;
    return bindings::DirectorView(director, bindings_.get()).running_scene();
}

ArkNodeHandle UiTreeService::get_running_scene_handle() const {
    if (!ui_) return kInvalidNodeHandle;
    void* scene = get_running_scene_raw();
    return scene ? ui_->wrap_borrowed_node(scene, scene) : kInvalidNodeHandle;
}

uintptr_t UiTreeService::canonical_vptr(const void* node) const {
    return shadow_ ? reinterpret_cast<uintptr_t>(shadow_->original_vtable(const_cast<void*>(node))) : read_vptr(node);
}

bool UiTreeService::track_node_lifetime(void* node) {
    if (!node || !ui_) return false;
    if (!native_rtti_) return true; // Host node ops explicitly report invalidation.
    if (!shadow_) return false;
    const auto cls = identify_rtti_class(node);
    const auto* resolved = native_rtti_->find_class(cls);
    if (!resolved || !native_rtti_->is_derived_from(cls, "N7cocos2d4NodeE")) return false;
    return shadow_->track(node, {reinterpret_cast<void**>(resolved->vtable_vaddr), resolved->vfunc_count(), true,
                                 resolved->vtable_prefix_slots},
                          [ui = ui_](void* raw) { ui->on_native_node_destroyed(raw); });
}

void UiTreeService::track_class_node(void* node) {
    if (native_rtti_ && shadow_ && shadow_->has_class_hooks(shadow_->original_vtable(node))) {
        (void)track_node_lifetime(node);
    }
}

void UiTreeService::track_existing_class_nodes() {
    if (!ui_) return;
    for (auto* node : ui_->live_nodes()) track_class_node(node);
}

std::string UiTreeService::identify_rtti_class(const void* cocos_node) const {
    const uintptr_t vt = canonical_vptr(cocos_node);
    if (vt == 0) return {};
    auto it = vtable_to_class_.find(vt);
    return it != vtable_to_class_.end() ? it->second : std::string{};
}

bool UiTreeService::is_widget_node(const void* cocos_node) const {
    const uintptr_t vt = canonical_vptr(cocos_node);
    return vt != 0 && widget_vtables_.count(vt) > 0;
}

bool UiTreeService::is_layout_node(const void* cocos_node) const {
    const uintptr_t vt = canonical_vptr(cocos_node);
    return vt != 0 && layout_vtables_.count(vt) > 0;
}

bool UiTreeService::is_text_node(const void* cocos_node) const {
    const uintptr_t vt = canonical_vptr(cocos_node);
    return vt != 0 && text_vtables_.count(vt) > 0;
}

std::vector<void*> UiTreeService::get_raw_children(void* cocos_node) const {
    std::vector<void*> out;
    if (!cocos_node) return out;
    struct RawVec { void** begin; void** end; };
    auto* vec_ptr = static_cast<RawVec*>(bindings::CocosNodeView(cocos_node, bindings_.get()).children_vector());
    if (!vec_ptr || !vec_ptr->begin || vec_ptr->end < vec_ptr->begin) return out;
    const size_t count = static_cast<size_t>(vec_ptr->end - vec_ptr->begin);
    if (count == 0 || count > 8192) return out;
    out.reserve(count);
    for (size_t i = 0; i < count; ++i) {
        if (vec_ptr->begin[i]) out.push_back(vec_ptr->begin[i]);
    }
    return out;
}

std::string UiTreeService::get_raw_name(void* cocos_node) const {
    if (!cocos_node) return {};
    return read_game_str(bindings::CocosNodeView(cocos_node, bindings_.get()).name_c_ptr());
}

bool UiTreeService::is_raw_node_live_in_tree(void* raw, void* owner_scene) const {
    if (!raw) return false;
    auto subtree_contains = [this](void* root, void* target) -> bool {
        if (!root) return false;
        if (root == target) return true;
        std::vector<void*> q;
        q.reserve(128);
        q.push_back(root);
        for (size_t i = 0; i < q.size() && q.size() < 4096; ++i) {
            for (void* ch : get_raw_children(q[i])) {
                if (ch == target) return true;
                q.push_back(ch);
            }
        }
        return false;
    };
    if (owner_scene && subtree_contains(owner_scene, raw)) return true;
    if (void* running = get_running_scene_raw(); running && running != owner_scene) {
        if (subtree_contains(running, raw)) return true;
    }
    for (void* csb_root : active_csb_roots()) {
        if (subtree_contains(csb_root, raw)) return true;
    }
    return false;
}

bool UiTreeService::can_read_native_node_layout() const noexcept {
    return ui_ && ui_->has_native_cocos_nodes() && bindings_.get().verified_layout;
}

void* UiTreeService::resolve_live_raw(ArkNodeHandle h) const {
    if (!ui_ || h == kInvalidNodeHandle) return nullptr;
    void* raw = ui_->raw_node_of(h);
    if (!raw) return nullptr;
    if (can_read_native_node_layout() && !ui_->is_owned_by_mod(h)) {
        void* owner_scene = ui_->owner_scene_of(h);
        if (owner_scene && raw != owner_scene && !is_raw_node_live_in_tree(raw, owner_scene)) {
            ui_->invalidate_raw_node(raw);
            return nullptr;
        }
    }
    return raw;
}

bool UiTreeService::inspect_raw(void* cocos_node, ArkUiNodeInfo& out) const {
    std::memset(&out, 0, sizeof(out));
    if (!cocos_node) return false;

    const auto& b = bindings_.get();
    const bindings::CocosNodeView node(cocos_node, b);

    out.node_ptr = cocos_node;
    out.parent_ptr = node.parent();
    copy_cstr(out.rtti_class, sizeof(out.rtti_class), identify_rtti_class(cocos_node));
    copy_cstr(out.name, sizeof(out.name), get_raw_name(cocos_node));
    out.tag = node.tag();

    out.local_z = node.get_local_z_order();
    out.child_count = static_cast<uint32_t>(get_raw_children(cocos_node).size());

    const auto pos = node.position();
    out.x = pos.x;
    out.y = pos.y;
    out.z = node.position_z_field();
    out.scale_x = node.scale_x();
    out.scale_y = node.scale_y();
    out.scale_z = node.scale_z();
    out.rotation = node.rotation();
    out.skew_x = node.skew_x();
    out.skew_y = node.skew_y();
    const auto anchor = node.anchor_point_field();
    out.anchor_x = anchor.x;
    out.anchor_y = anchor.y;
    const auto sz = node.content_size_field();
    out.width = sz.x;
    out.height = sz.y;
    out.opacity = node.opacity();
    const auto col = node.color();
    out.r = col.r;
    out.g = col.g;
    out.b = col.b;
    out.visible = node.visible() ? 1 : 0;
    out.is_widget = is_widget_node(cocos_node) ? 1 : 0;
    out.is_layout = is_layout_node(cocos_node) ? 1 : 0;
    if (out.is_widget) {
        out.touch_enabled = bindings::CocosWidgetView(cocos_node, b).touch_enabled() ? 1 : 0;
    }
    return true;
}

std::optional<UiNodeSnapshot> UiTreeService::inspect(ArkNodeHandle handle) const {
    if (!ui_ || handle == kInvalidNodeHandle) return std::nullopt;
    void* raw = resolve_live_raw(handle);
    if (!raw) return std::nullopt;
    ArkUiNodeInfo info{};
    if (!inspect_raw(raw, info)) return std::nullopt;

    UiNodeSnapshot snap{};
    snap.handle = handle;
    snap.raw_ptr = info.node_ptr;
    snap.parent_ptr = info.parent_ptr;
    snap.rtti_class = info.rtti_class;
    snap.name = info.name;
    snap.node_id = get_node_id_raw(raw);
    snap.tag = info.tag;
    snap.local_z = info.local_z;
    snap.child_count = info.child_count;
    snap.x = info.x;
    snap.y = info.y;
    snap.z = info.z;
    snap.scale_x = info.scale_x;
    snap.scale_y = info.scale_y;
    snap.scale_z = info.scale_z;
    snap.rotation = info.rotation;
    snap.skew_x = info.skew_x;
    snap.skew_y = info.skew_y;
    snap.anchor_x = info.anchor_x;
    snap.anchor_y = info.anchor_y;
    snap.width = info.width;
    snap.height = info.height;
    snap.opacity = info.opacity;
    snap.color = {info.r, info.g, info.b};
    snap.visible = info.visible != 0;
    snap.is_widget = info.is_widget != 0;
    snap.is_layout = info.is_layout != 0;
    snap.is_text = is_text_node(raw);
    snap.touch_enabled = info.touch_enabled != 0;
    if (snap.is_text && text_get_string_addr_) {
        if (const auto* gs = reinterpret_cast<TextGetStringFn>(text_get_string_addr_)(raw)) {
            snap.text = read_game_str(gs);
        }
    }
    return snap;
}

std::vector<UiTreeDumpEntry> UiTreeService::dump_tree(ArkNodeHandle root, int max_depth) const {
    std::vector<UiTreeDumpEntry> out;
    if (!ui_ || root == kInvalidNodeHandle) return out;
    void* raw_root = resolve_live_raw(root);
    void* scene_ptr = ui_->owner_scene_of(root);
    if (!raw_root || !scene_ptr) return out;
    const int depth_limit = std::clamp(max_depth, 0, 24);

    struct Frame { void* node; int depth; std::string path; };
    std::vector<Frame> stack;
    stack.push_back({raw_root, 0, ""});
    while (!stack.empty() && out.size() < 1024) {
        Frame f = std::move(stack.back());
        stack.pop_back();
        if (!f.node) continue;

        const std::string nm = get_raw_name(f.node);
        const std::string rtti = identify_rtti_class(f.node);
        const bindings::CocosNodeView node(f.node, bindings_.get());
        const auto pos = node.position();
        const auto sz = node.content_size_field();

        UiTreeDumpEntry e{};
        e.handle = ui_->wrap_borrowed_node(f.node, scene_ptr);
        e.depth = f.depth;
        e.path = f.path.empty() ? "." : f.path;
        e.name = nm;
        e.node_id = get_node_id_raw(f.node);
        e.rtti_class = rtti;
        e.tag = node.tag();
        e.visible = node.visible();
        e.x = pos.x;
        e.y = pos.y;
        e.width = sz.x;
        e.height = sz.y;
        out.push_back(std::move(e));

        if (f.depth >= depth_limit) continue;
        auto children = get_raw_children(f.node);
        for (size_t i = children.size(); i > 0; --i) {
            void* ch = children[i - 1];
            const std::string cnm = get_raw_name(ch);
            const std::string seg = !cnm.empty() ? cnm : ("[" + std::to_string(i - 1) + "]");
            const std::string cpath = f.path.empty() ? seg : (f.path + "/" + seg);
            stack.push_back({ch, f.depth + 1, cpath});
        }
    }
    return out;
}

void* UiTreeService::find_by_path_raw(void* root, std::string_view path_expr) const {
    if (!root) return nullptr;
    if (path_expr.empty() || path_expr == ".") return root;

    void* cur = root;
    size_t pos = 0;
    while (pos < path_expr.size() && cur) {
        const size_t slash = path_expr.find('/', pos);
        const std::string_view seg = (slash == std::string_view::npos)
            ? path_expr.substr(pos)
            : path_expr.substr(pos, slash - pos);
        pos = (slash == std::string_view::npos) ? path_expr.size() : (slash + 1);
        if (seg.empty() || seg == ".") continue;

        auto children = get_raw_children(cur);
        void* next = nullptr;

        if (seg == "*") {
            if (!children.empty()) next = children.front();
        } else if (seg.front() == '[' && seg.back() == ']' && seg.size() >= 3) {
            const int idx = std::atoi(std::string(seg.substr(1, seg.size() - 2)).c_str());
            if (idx >= 0 && static_cast<size_t>(idx) < children.size()) next = children[static_cast<size_t>(idx)];
        } else if (seg.front() == '#' && seg.size() >= 2) {
            const int32_t tag = std::atoi(std::string(seg.substr(1)).c_str());
            for (void* ch : children) {
                if (bindings::CocosNodeView(ch, bindings_.get()).tag() == tag) {
                    next = ch;
                    break;
                }
            }
        } else if (seg.front() == '@' && seg.size() >= 2) {
            std::string_view cls = seg.substr(1);
            int want_idx = 0;
            if (const size_t lb = cls.find('['); lb != std::string_view::npos && cls.back() == ']') {
                want_idx = std::atoi(std::string(cls.substr(lb + 1, cls.size() - lb - 2)).c_str());
                cls = cls.substr(0, lb);
            }
            int seen = 0;
            for (void* ch : children) {
                if (icontains(identify_rtti_class(ch), cls)) {
                    if (seen++ == want_idx) {
                        next = ch;
                        break;
                    }
                }
            }
        } else {
            // Optional trailing [index] for duplicate sibling names: e.g. "item[2]"
            std::string_view want_name = seg;
            int want_idx = 0;
            if (const size_t lb = seg.find('['); lb != std::string_view::npos && seg.back() == ']') {
                want_idx = std::atoi(std::string(seg.substr(lb + 1, seg.size() - lb - 2)).c_str());
                want_name = seg.substr(0, lb);
            }
            int seen = 0;
            for (void* ch : children) {
                if (get_raw_name(ch) == want_name) {
                    if (seen++ == want_idx) {
                        next = ch;
                        break;
                    }
                }
            }
        }
        cur = next;
    }
    return cur;
}

ArkNodeHandle UiTreeService::find_by_path(ArkNodeHandle root, std::string_view path_expr) const {
    if (!ui_ || root == kInvalidNodeHandle) return kInvalidNodeHandle;
    void* raw_root = resolve_live_raw(root);
    void* scene_ptr = ui_->owner_scene_of(root);
    if (!raw_root || !scene_ptr) return kInvalidNodeHandle;
    void* hit = find_by_path_raw(raw_root, path_expr);
    return hit ? ui_->wrap_borrowed_node(hit, scene_ptr) : kInvalidNodeHandle;
}

void* UiTreeService::find_by_tag_raw(void* root, int32_t tag, int max_depth) const {
    if (!root) return nullptr;
    std::vector<std::pair<void*, int>> q;
    q.push_back({root, 0});
    for (size_t i = 0; i < q.size() && i < 4096; ++i) {
        auto [cur, d] = q[i];
        if (i > 0 && bindings::CocosNodeView(cur, bindings_.get()).tag() == tag) return cur;
        if (d >= max_depth) continue;
        for (void* ch : get_raw_children(cur)) q.push_back({ch, d + 1});
    }
    return nullptr;
}

void* UiTreeService::find_by_rtti_raw(void* root, std::string_view rtti_substr, int max_depth) const {
    if (!root || rtti_substr.empty()) return nullptr;
    std::vector<std::pair<void*, int>> q;
    q.push_back({root, 0});
    for (size_t i = 0; i < q.size() && i < 4096; ++i) {
        auto [cur, d] = q[i];
        if (icontains(identify_rtti_class(cur), rtti_substr)) return cur;
        if (d >= max_depth) continue;
        for (void* ch : get_raw_children(cur)) q.push_back({ch, d + 1});
    }
    return nullptr;
}

std::vector<ArkNodeHandle> UiTreeService::find_all(ArkNodeHandle root, const UiTreeQuery& query) const {
    std::vector<ArkNodeHandle> out;
    if (!ui_ || root == kInvalidNodeHandle) return out;
    void* raw_root = resolve_live_raw(root);
    void* scene_ptr = ui_->owner_scene_of(root);
    if (!raw_root || !scene_ptr) return out;

    const int depth_limit = std::clamp(query.max_depth, 0, 24);
    const size_t max_hits = std::clamp<size_t>(query.limit, 1, 1024);

    std::vector<std::pair<void*, int>> q;
    q.push_back({raw_root, 0});
    for (size_t i = 0; i < q.size() && i < 4096 && out.size() < max_hits; ++i) {
        auto [cur, d] = q[i];
        bool ok = true;
        if (!query.name.empty() && get_raw_name(cur) != query.name) ok = false;
        if (ok && !query.name_contains.empty() && !icontains(get_raw_name(cur), query.name_contains)) ok = false;
        if (ok && !query.rtti.empty() && identify_rtti_class(cur) != query.rtti) ok = false;
        if (ok && !query.rtti_contains.empty() && !icontains(identify_rtti_class(cur), query.rtti_contains)) ok = false;
        if (ok && query.tag.has_value() && bindings::CocosNodeView(cur, bindings_.get()).tag() != *query.tag) {
            ok = false;
        }
        if (ok) out.push_back(ui_->wrap_borrowed_node(cur, scene_ptr));
        if (d < depth_limit) {
            for (void* ch : get_raw_children(cur)) q.push_back({ch, d + 1});
        }
    }
    return out;
}

bool UiTreeService::reparent_raw(void* cocos_node, void* new_parent, int32_t z_order) const {
    if (!cocos_node || !new_parent || cocos_node == new_parent || !ref_retain_addr_ || !ref_release_addr_) {
        return false;
    }
    const auto& b = bindings_.get();
    // Reject cyclic reparenting (new_parent cannot be a descendant of cocos_node)
    for (void* p = new_parent; p != nullptr; p = bindings::CocosNodeView(p, b).parent()) {
        if (p == cocos_node) return false;
    }
    reinterpret_cast<RefFn>(ref_retain_addr_)(cocos_node);
    bindings::CocosNodeView(cocos_node, b).remove_from_parent_and_cleanup(false);
    bindings::CocosNodeView(new_parent, b).add_child(cocos_node, z_order);
    reinterpret_cast<RefFn>(ref_release_addr_)(cocos_node);
    return true;
}

bool UiTreeService::reparent(ArkNodeHandle node, ArkNodeHandle new_parent, int32_t z_order) const {
    if (!ui_) return false;
    if (!reparent_raw(resolve_live_raw(node), resolve_live_raw(new_parent), z_order)) return false;
    (void)ui_->update_parent_handle(node, new_parent);
    return true;
}

void* UiTreeService::clone_widget_raw(void* cocos_widget) const {
    if (!cocos_widget || !widget_clone_addr_ || !is_widget_node(cocos_widget)) return nullptr;
    return reinterpret_cast<WidgetCloneFn>(widget_clone_addr_)(cocos_widget);
}

ArkNodeHandle UiTreeService::clone_widget(std::string_view mod_id,
                                          ArkNodeHandle widget,
                                          ArkNodeHandle target_parent,
                                          int32_t z_order) const {
    if (!ui_) return kInvalidNodeHandle;
    void* raw_w = resolve_live_raw(widget);
    void* raw_p = resolve_live_raw(target_parent);
    void* scene_ptr = ui_->owner_scene_of(target_parent);
    if (!raw_w || !raw_p || !scene_ptr) return kInvalidNodeHandle;
    void* cloned = clone_widget_raw(raw_w);
    if (!cloned) return kInvalidNodeHandle;
    bindings::CocosNodeView(raw_p, bindings_.get()).add_child(cloned, z_order);
    return ui_->wrap_mod_node(mod_id, cloned, scene_ptr, target_parent);
}

bool UiTreeService::set_name_raw(void* cocos_node, std::string_view name) const {
    if (!cocos_node) return false;
    StackGameString gs(name);
    bindings::CocosNodeView(cocos_node, bindings_.get()).set_name(gs.ptr());
    return true;
}

bool UiTreeService::set_name(ArkNodeHandle h, std::string_view name) const {
    return ui_ && set_name_raw(resolve_live_raw(h), name);
}

bool UiTreeService::set_tag_raw(void* cocos_node, int32_t tag) const {
    if (!cocos_node) return false;
    bindings::CocosNodeView(cocos_node, bindings_.get()).set_tag(tag);
    return true;
}

bool UiTreeService::set_tag(ArkNodeHandle h, int32_t tag) const {
    return ui_ && set_tag_raw(resolve_live_raw(h), tag);
}

bool UiTreeService::set_skew_raw(void* cocos_node, float skew_x, float skew_y) const {
    if (!cocos_node || !std::isfinite(skew_x) || !std::isfinite(skew_y)) return false;
    const bindings::CocosNodeView node(cocos_node, bindings_.get());
    node.set_skew_x(skew_x);
    node.set_skew_y(skew_y);
    return true;
}

bool UiTreeService::set_skew(ArkNodeHandle h, float skew_x, float skew_y) const {
    return ui_ && set_skew_raw(resolve_live_raw(h), skew_x, skew_y);
}

bool UiTreeService::set_cascade_color(ArkNodeHandle h, bool enabled) const {
    void* raw = resolve_live_raw(h);
    if (!raw) return false;
    bindings::CocosNodeView(raw, bindings_.get()).set_cascade_color(enabled);
    return true;
}

bool UiTreeService::remove_all_children(ArkNodeHandle h, bool cleanup) const {
    void* raw = resolve_live_raw(h);
    if (!raw) return false;
    ui_->invalidate_children_of(h);
    bindings::CocosNodeView(raw, bindings_.get()).remove_all_children_with_cleanup(cleanup);
    return true;
}

bool UiTreeService::set_widget_enabled_raw(void* cocos_widget, bool enabled) const {
    if (!cocos_widget || !is_widget_node(cocos_widget)) return false;
    bindings::CocosWidgetView(cocos_widget, bindings_.get()).set_enabled(enabled);
    return true;
}

bool UiTreeService::set_widget_enabled(ArkNodeHandle h, bool enabled) const {
    return ui_ && set_widget_enabled_raw(resolve_live_raw(h), enabled);
}

bool UiTreeService::set_widget_touch_enabled_raw(void* cocos_widget, bool enabled) const {
    if (!cocos_widget || !is_widget_node(cocos_widget)) return false;
    bindings::CocosWidgetView(cocos_widget, bindings_.get()).set_touch_enabled(enabled);
    return true;
}

bool UiTreeService::set_widget_touch_enabled(ArkNodeHandle h, bool enabled) const {
    return ui_ && set_widget_touch_enabled_raw(resolve_live_raw(h), enabled);
}

bool UiTreeService::set_widget_swallow_touches(ArkNodeHandle h, bool swallow) const {
    void* raw = resolve_live_raw(h);
    if (!raw || !is_widget_node(raw)) return false;
    bindings::CocosWidgetView(raw, bindings_.get()).set_swallow_touches(swallow);
    return true;
}

bool UiTreeService::set_layout_clipping_raw(void* cocos_layout, bool enabled) const {
    if (!cocos_layout || !is_layout_node(cocos_layout)) return false;
    bindings::CocosLayoutView(cocos_layout, bindings_.get()).set_clipping_enabled(enabled);
    return true;
}

bool UiTreeService::set_layout_clipping(ArkNodeHandle h, bool enabled) const {
    return ui_ && set_layout_clipping_raw(resolve_live_raw(h), enabled);
}

bool UiTreeService::set_layout_type(ArkNodeHandle h, int32_t layout_type) const {
    void* raw = resolve_live_raw(h);
    if (!raw || !is_layout_node(raw) || layout_type < 0 || layout_type > 3) return false;
    bindings::CocosLayoutView(raw, bindings_.get()).set_layout_type(layout_type);
    return true;
}

bool UiTreeService::force_do_layout(ArkNodeHandle h) const {
    void* raw = resolve_live_raw(h);
    if (!raw || !is_layout_node(raw)) return false;
    bindings::CocosLayoutView(raw, bindings_.get()).force_do_layout();
    return true;
}

void* UiTreeService::create_node_raw() const {
    return node_create_addr_ ? reinterpret_cast<CreateNoArgFn>(node_create_addr_)() : nullptr;
}

void* UiTreeService::create_layout_raw(float width, float height, bool clipping) const {
    if (!layout_create_addr_) return nullptr;
    void* layout = reinterpret_cast<CreateNoArgFn>(layout_create_addr_)();
    if (!layout) return nullptr;
    if (std::isfinite(width) && std::isfinite(height) && width > 0.0f && height > 0.0f) {
        bindings::CocosNodeView(layout, bindings_.get()).set_content_size(bindings::RawVec2{width, height});
    }
    if (clipping) {
        (void)set_layout_clipping_raw(layout, true);
    }
    return layout;
}

void* UiTreeService::create_clipping_node_raw(void* stencil_node) const {
    if (stencil_node && clipping_create_stencil_addr_) {
        return reinterpret_cast<CreateStencilFn>(clipping_create_stencil_addr_)(stencil_node);
    }
    return clipping_create_addr_ ? reinterpret_cast<CreateNoArgFn>(clipping_create_addr_)() : nullptr;
}

void* UiTreeService::create_scale9_sprite_raw() const {
    return scale9_create_addr_ ? reinterpret_cast<CreateNoArgFn>(scale9_create_addr_)() : nullptr;
}

ArkNodeHandle UiTreeService::create_container(std::string_view mod_id,
                                              ArkNodeHandle parent,
                                              int32_t z_order) const {
    if (!ui_) return kInvalidNodeHandle;
    void* raw_p = ui_->raw_node_of(parent);
    void* scene_ptr = ui_->owner_scene_of(parent);
    if (!raw_p || !scene_ptr) return kInvalidNodeHandle;
    void* node = create_node_raw();
    if (!node) {
        ArkNodeHandle fb = ui_->create_draw_node(mod_id, parent, z_order);
        if (fb == kInvalidNodeHandle) {
            fb = ui_->create_sprite(mod_id, parent, "", z_order);
        }
        return fb;
    }
    const auto pview = bindings::CocosNodeView(raw_p, bindings_.get());
    const auto nview = bindings::CocosNodeView(node, bindings_.get());
    pview.add_child(node, z_order);
    if (bindings_.get().verified_layout) {
        if (pview.cascade_opacity_field()) {
            nview.set_cascade_opacity(true);
        }
        const uint16_t pmask = pview.camera_mask_field();
        if (pmask != 0 && pmask != 1) {
            nview.set_camera_mask(pmask, true);
        }
    }
    return ui_->wrap_mod_node(mod_id, node, scene_ptr, parent);
}

ArkNodeHandle UiTreeService::create_layout(std::string_view mod_id,
                                           ArkNodeHandle parent,
                                           float width,
                                           float height,
                                           bool clipping,
                                           int32_t z_order) const {
    if (!ui_) return kInvalidNodeHandle;
    void* raw_p = ui_->raw_node_of(parent);
    void* scene_ptr = ui_->owner_scene_of(parent);
    if (!raw_p || !scene_ptr) return kInvalidNodeHandle;
    void* layout = create_layout_raw(width, height, clipping);
    if (!layout) return kInvalidNodeHandle;
    bindings::CocosNodeView(raw_p, bindings_.get()).add_child(layout, z_order);
    return ui_->wrap_mod_node(mod_id, layout, scene_ptr, parent);
}

ArkNodeHandle UiTreeService::create_clipping_node(std::string_view mod_id,
                                                  ArkNodeHandle parent,
                                                  ArkNodeHandle stencil_handle,
                                                  int32_t z_order) const {
    if (!ui_) return kInvalidNodeHandle;
    void* raw_p = ui_->raw_node_of(parent);
    void* scene_ptr = ui_->owner_scene_of(parent);
    if (!raw_p || !scene_ptr) return kInvalidNodeHandle;
    void* stencil = (stencil_handle != kInvalidNodeHandle) ? ui_->raw_node_of(stencil_handle) : nullptr;
    void* clip = create_clipping_node_raw(stencil);
    if (!clip) return kInvalidNodeHandle;
    bindings::CocosNodeView(raw_p, bindings_.get()).add_child(clip, z_order);
    return ui_->wrap_mod_node(mod_id, clip, scene_ptr, parent);
}

ArkNodeHandle UiTreeService::create_scale9_sprite(std::string_view mod_id,
                                                  ArkNodeHandle parent,
                                                  int32_t z_order) const {
    if (!ui_) return kInvalidNodeHandle;
    void* raw_p = ui_->raw_node_of(parent);
    void* scene_ptr = ui_->owner_scene_of(parent);
    if (!raw_p || !scene_ptr) return kInvalidNodeHandle;
    void* s9 = create_scale9_sprite_raw();
    if (!s9) return kInvalidNodeHandle;
    bindings::CocosNodeView(raw_p, bindings_.get()).add_child(s9, z_order);
    return ui_->wrap_mod_node(mod_id, s9, scene_ptr, parent);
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

/* ==================== Semantic Node-ID Layer (`ark.node-ids`) & Inspector ==================== */

bool UiTreeService::set_node_id_raw(void* cocos_node, void* owner_scene, std::string_view node_id) {
    if (!cocos_node || node_id.empty() || node_id.size() > 128u) return false;
    void* scene = owner_scene ? owner_scene : get_running_scene_raw();
    if (!scene) scene = cocos_node;

    {
        std::lock_guard lock(mutex_);
        if (auto prev = raw_to_node_id_.find(cocos_node); prev != raw_to_node_id_.end()) {
            const std::string old_id = prev->second;
            for (auto& [sc, id_map] : scene_node_ids_) {
                auto it = id_map.find(old_id);
                if (it != id_map.end() && it->second == cocos_node) {
                    id_map.erase(it);
                }
            }
        }
        auto& sc_map = scene_node_ids_[scene];
        if (auto existing = sc_map.find(std::string(node_id)); existing != sc_map.end() && existing->second != cocos_node) {
            raw_to_node_id_.erase(existing->second);
        }
        raw_to_node_id_[cocos_node] = std::string(node_id);
        sc_map[std::string(node_id)] = cocos_node;
    }

    // Only write Cocos `_name` if the node is currently unnamed, so game getChildByName() calls never break.
    if (can_read_native_node_layout() && get_raw_name(cocos_node).empty()) {
        (void)set_name_raw(cocos_node, node_id);
    }
    return true;
}

ArkNodeHandle UiTreeService::draw_inspector_highlight(ArkNodeHandle root, const NodeBounds& bounds) {
    if (!ui_) return kInvalidNodeHandle;
    const auto draw = ui_->create_draw_node("ark.mod_manager", root, 32767);
    if (!draw) return kInvalidNodeHandle;
    if (!ui_->draw_rect(draw, bounds.cx - bounds.width / 2, bounds.cy - bounds.height / 2,
                        bounds.width, bounds.height, 2.5f, {56, 224, 255, 255})) {
        (void)ui_->remove_node(draw);
        return kInvalidNodeHandle;
    }
    (void)set_node_id(draw, "ark:inspector/remote-highlight");
    return draw;
}

bool UiTreeService::set_node_id(ArkNodeHandle handle, std::string_view node_id) {
    if (!ui_ || handle == kInvalidNodeHandle || node_id.empty()) return false;
    void* raw = resolve_live_raw(handle);
    if (!raw) return false;
    void* scene = ui_->owner_scene_of(handle);
    return set_node_id_raw(raw, scene, node_id);
}

std::string UiTreeService::get_node_id_raw(void* cocos_node) const {
    if (!cocos_node) return {};
    std::lock_guard lock(mutex_);
    auto it = raw_to_node_id_.find(cocos_node);
    return it != raw_to_node_id_.end() ? it->second : std::string{};
}

std::string UiTreeService::get_node_id(ArkNodeHandle handle) const {
    if (!ui_ || handle == kInvalidNodeHandle) return {};
    void* raw = ui_->raw_node_of(handle);
    return raw ? get_node_id_raw(raw) : std::string{};
}

ArkNodeHandle UiTreeService::get_by_id(std::string_view node_id, ArkNodeHandle root) const {
    if (!ui_ || node_id.empty()) return kInvalidNodeHandle;
    const std::string key(node_id);

    void* root_raw = nullptr;
    void* target_scene = nullptr;
    if (root != kInvalidNodeHandle) {
        root_raw = resolve_live_raw(root);
        target_scene = ui_->owner_scene_of(root);
        if (!root_raw) return kInvalidNodeHandle;
    } else {
        const ArkNodeHandle active_root = ui_->active_scene_root_handle();
        if (active_root != kInvalidNodeHandle) {
            target_scene = ui_->owner_scene_of(active_root);
            root_raw = ui_->raw_node_of(active_root);
        }
        if (!target_scene) target_scene = get_running_scene_raw();
    }

    auto verify_under_root = [&](void* candidate_raw, void* scene_ptr) -> ArkNodeHandle {
        if (!candidate_raw) return kInvalidNodeHandle;
        if (root != kInvalidNodeHandle && candidate_raw == root_raw) {
            return ui_->is_valid(root) ? root : kInvalidNodeHandle;
        }
        ArkNodeHandle h = ui_->wrap_borrowed_node(candidate_raw, scene_ptr ? scene_ptr : candidate_raw);
        if (h == kInvalidNodeHandle || !ui_->is_valid(h)) return kInvalidNodeHandle;
        if (root != kInvalidNodeHandle && candidate_raw != root_raw && root_raw != scene_ptr) {
            // Confirm candidate is inside the requested subtree root
            ArkNodeHandle cur = h;
            bool inside = false;
            for (int depth = 0; depth < 32 && cur != kInvalidNodeHandle; ++depth) {
                if (ui_->raw_node_of(cur) == root_raw) {
                    inside = true;
                    break;
                }
                cur = ui_->get_parent(cur);
            }
            if (!inside) return kInvalidNodeHandle;
        }
        return h;
    };

    void* hit_raw = nullptr;
    void* hit_scene = nullptr;
    {
        std::lock_guard lock(mutex_);
        if (target_scene) {
            if (auto sit = scene_node_ids_.find(target_scene); sit != scene_node_ids_.end()) {
                if (auto nit = sit->second.find(key); nit != sit->second.end()) {
                    hit_raw = nit->second;
                    hit_scene = target_scene;
                }
            }
        }
        if (!hit_raw && root == kInvalidNodeHandle) {
            for (const auto& [sc, id_map] : scene_node_ids_) {
                if (auto nit = id_map.find(key); nit != id_map.end()) {
                    hit_raw = nit->second;
                    hit_scene = sc;
                    break;
                }
            }
        }
    }

    if (hit_raw) {
        if (ArkNodeHandle h = verify_under_root(hit_raw, hit_scene); h != kInvalidNodeHandle) {
            return h;
        }
    }

    // Fallback: traverse scene tree matching node_id or Cocos node name
    ArkNodeHandle start = (root != kInvalidNodeHandle) ? root : ui_->active_scene_root_handle();
    if (start == kInvalidNodeHandle) start = get_running_scene_handle();
    if (start == kInvalidNodeHandle) return kInvalidNodeHandle;

    std::vector<ArkNodeHandle> queue;
    queue.reserve(64);
    queue.push_back(start);
    for (size_t i = 0; i < queue.size() && i < 2048u; ++i) {
        const ArkNodeHandle cur = queue[i];
        if (get_node_id(cur) == key || ui_->get_node_name(cur) == key) {
            return cur;
        }
        for (ArkNodeHandle ch : ui_->get_children(cur)) {
            if (ch != kInvalidNodeHandle) queue.push_back(ch);
        }
    }
    return kInvalidNodeHandle;
}

std::vector<UiNodeIdEntry> UiTreeService::list_node_ids(ArkNodeHandle root) const {
    std::vector<UiNodeIdEntry> out;
    if (!ui_) return out;

    void* target_scene = nullptr;
    void* root_raw = nullptr;
    if (root != kInvalidNodeHandle) {
        root_raw = ui_->raw_node_of(root);
        target_scene = ui_->owner_scene_of(root);
        if (!root_raw) return out;
    } else {
        const ArkNodeHandle active_root = ui_->active_scene_root_handle();
        if (active_root != kInvalidNodeHandle) {
            target_scene = ui_->owner_scene_of(active_root);
        }
        if (!target_scene) target_scene = get_running_scene_raw();
    }

    std::vector<std::tuple<std::string, void*, void*>> snapshot;
    {
        std::lock_guard lock(mutex_);
        if (target_scene) {
            if (auto sit = scene_node_ids_.find(target_scene); sit != scene_node_ids_.end()) {
                for (const auto& [nid, raw] : sit->second) {
                    snapshot.emplace_back(nid, raw, target_scene);
                }
            }
        } else {
            for (const auto& [sc, id_map] : scene_node_ids_) {
                for (const auto& [nid, raw] : id_map) {
                    snapshot.emplace_back(nid, raw, sc);
                }
            }
        }
    }

    std::sort(snapshot.begin(), snapshot.end(),
              [](const auto& a, const auto& b) { return std::get<0>(a) < std::get<0>(b); });

    for (const auto& [nid, raw, sc] : snapshot) {
        ArkNodeHandle h = ui_->wrap_borrowed_node(raw, sc ? sc : raw);
        if (h == kInvalidNodeHandle || !ui_->is_valid(h)) continue;
        if (root_raw && raw != root_raw && root_raw != sc) {
            ArkNodeHandle cur = h;
            bool inside = false;
            for (int depth = 0; depth < 32 && cur != kInvalidNodeHandle; ++depth) {
                if (ui_->raw_node_of(cur) == root_raw) {
                    inside = true;
                    break;
                }
                cur = ui_->get_parent(cur);
            }
            if (!inside) continue;
        }
        UiNodeIdEntry e{};
        e.handle = h;
        e.node_id = nid;
        e.name = ui_->get_node_name(h);
        if (e.name.empty() && can_read_native_node_layout()) {
            e.name = get_raw_name(raw);
        }
        e.rtti_class = identify_rtti_class(raw);
        out.push_back(std::move(e));
    }
    return out;
}

std::optional<UiHitTestResult> UiTreeService::hit_test_node(float design_x,
                                                            float design_y,
                                                            ArkNodeHandle root) const {
    if (!ui_) return std::nullopt;
    ArkNodeHandle start = (root != kInvalidNodeHandle) ? root : ui_->active_scene_root_handle();
    if (start == kInvalidNodeHandle) start = get_running_scene_handle();
    if (start == kInvalidNodeHandle || !ui_->is_valid(start)) return std::nullopt;

    std::optional<UiHitTestResult> best;
    size_t visited = 0;

    auto visit = [&](auto&& self, ArkNodeHandle node, int depth) -> void {
        if (visited >= 2048u || depth > 24 || !ui_->is_valid(node)) return;
        if (!ui_->is_visible(node).value_or(true)) return;
        const std::string nid = get_node_id(node);
        // Never pick the inspector's own overlay HUD
        if (nid.starts_with("ark:inspector/")) return;
        ++visited;

        const auto bounds = ui_->get_design_bounds(node);
        if (bounds && bounds->width > 0.5f && bounds->height > 0.5f) {
            const float hw = bounds->width * 0.5f;
            const float hh = bounds->height * 0.5f;
            if (design_x >= (bounds->cx - hw) && design_x <= (bounds->cx + hw) &&
                design_y >= (bounds->cy - hh) && design_y <= (bounds->cy + hh)) {
                UiHitTestResult cand{};
                cand.handle = node;
                cand.node_id = nid;
                cand.name = ui_->get_node_name(node);
                void* raw = ui_->raw_node_of(node);
                if (cand.name.empty() && raw && can_read_native_node_layout()) {
                    cand.name = get_raw_name(raw);
                }
                cand.rtti_class = raw ? identify_rtti_class(raw) : std::string{};
                cand.z_order = ui_->get_local_z_order(node).value_or(0);
                cand.depth = depth;
                cand.cx = bounds->cx;
                cand.cy = bounds->cy;
                cand.width = bounds->width;
                cand.height = bounds->height;
                cand.visible = true;
                best = std::move(cand);
            }
        }

        // Visit children in draw order (sorted by local_z_order ascending, stable) so later hits win
        auto children = ui_->get_children(node);
        if (children.size() > 1) {
            std::stable_sort(children.begin(), children.end(), [&](ArkNodeHandle a, ArkNodeHandle b) {
                return ui_->get_local_z_order(a).value_or(0) < ui_->get_local_z_order(b).value_or(0);
            });
        }
        for (ArkNodeHandle ch : children) {
            if (ch != kInvalidNodeHandle) self(self, ch, depth + 1);
        }
    };

    visit(visit, start, 0);
    return best;
}

void UiTreeService::on_scene_will_exit(void* scene_ptr) {
    if (!scene_ptr) return;
    if (ui_) fields_.invalidate_if([&](ArkNodeHandle node) {
        return !ui_->is_persistent_node(node) && ui_->owner_scene_of(node) == scene_ptr;
    });
    std::lock_guard lock(mutex_);
    if (auto sit = scene_node_ids_.find(scene_ptr); sit != scene_node_ids_.end()) {
        for (const auto& [nid, raw] : sit->second) {
            raw_to_node_id_.erase(raw);
        }
        scene_node_ids_.erase(sit);
    }
}

void* UiTreeService::get_or_create_field(ArkNodeHandle handle, std::string_view owner, std::string_view key,
                                         size_t size, size_t alignment, NodeFieldsStore::Construct construct,
                                         NodeFieldsStore::Destroy destroy, void* context, bool lua) {
    if (!ui_) return nullptr;
    const NodeFieldsStore::Node node{ui_->raw_node_of(handle), handle};
    if (!track_node_lifetime(node.raw)) return nullptr;
    void* data = fields_.get_or_create(node, owner, key, size, alignment, construct, destroy, context, lua);
    // A constructor can invalidate the handle before its field is published.
    if (data && ui_->raw_node_of(handle) != node.raw) {
        fields_.invalidate(node);
        return nullptr;
    }
    return data;
}

void UiTreeService::on_node_invalidated(ArkNodeHandle handle, void* raw_node) {
    if (shadow_) shadow_->detach(raw_node);
    fields_.invalidate({raw_node, handle});
    on_raw_node_invalidated(raw_node);
}

void UiTreeService::on_raw_node_invalidated(void* raw_node) {
    if (!raw_node) return;
    std::lock_guard lock(mutex_);
    auto it = raw_to_node_id_.find(raw_node);
    if (it == raw_to_node_id_.end()) return;
    const std::string nid = it->second;
    raw_to_node_id_.erase(it);
    for (auto& [sc, id_map] : scene_node_ids_) {
        auto mit = id_map.find(nid);
        if (mit != id_map.end() && mit->second == raw_node) {
            id_map.erase(mit);
        }
    }
}

void UiTreeService::inject_scene_node_ids(std::string_view scene_name, ArkNodeHandle root_handle) {
    if (!ui_ || root_handle == kInvalidNodeHandle || !ui_->is_valid(root_handle)) return;

    auto find_first_named = [&](ArkNodeHandle start, std::initializer_list<const char*> names) -> ArkNodeHandle {
        for (const char* nm : names) {
            if (ArkNodeHandle h = ui_->find_child_recursive(start, nm, 8); h != kInvalidNodeHandle) {
                return h;
            }
        }
        return kInvalidNodeHandle;
    };

    auto tag_if_found = [&](ArkNodeHandle start, std::initializer_list<const char*> names, std::string_view id) {
        if (ArkNodeHandle h = find_first_named(start, names); h != kInvalidNodeHandle) {
            (void)set_node_id(h, id);
            return h;
        }
        return kInvalidNodeHandle;
    };

    auto tag_topbar = [&](ArkNodeHandle root) {
        ArkNodeHandle tb = find_first_named(root, {"top_bar", "TopBar", "topbar", "header"});
        if (tb == kInvalidNodeHandle) {
            void* raw_root = ui_->raw_node_of(root);
            if (raw_root && can_read_native_node_layout()) {
                if (void* raw_tb = find_by_rtti_raw(raw_root, "TopBar", 6)) {
                    tb = ui_->wrap_borrowed_node(raw_tb, ui_->owner_scene_of(root));
                }
            }
        }
        if (tb == kInvalidNodeHandle) return;
        (void)set_node_id(tb, "ark:top-bar/root");
        ArkNodeHandle right_bar = tag_if_found(tb, {"right_actions", "rightActions", "right", "buttons_right"}, "ark:top-bar/right-actions");
        if (right_bar == kInvalidNodeHandle && get_by_id("ark:top-bar/right-actions", root) == kInvalidNodeHandle) {
            right_bar = create_container("ark.node_ids", tb, 40);
            if (right_bar != kInvalidNodeHandle) {
                const auto tb_sz = ui_->get_content_size(tb).value_or(ui_->get_visible_size());
                const float bar_w = std::min(360.0f, std::max(160.0f, tb_sz.x * 0.32f));
                const float bar_h = std::max(44.0f, std::min(64.0f, tb_sz.y > 1.0f ? tb_sz.y : 56.0f));
                ui_->set_content_size(right_bar, bar_w, bar_h);
                ui_->set_anchor(right_bar, 1.0f, 0.5f);
                const float right_inset = layout_ ? layout_->current_safe_area().right : 0.0f;
                ui_->set_position(right_bar, tb_sz.x - 16.0f - right_inset,
                                  (tb_sz.y > 1.0f ? tb_sz.y : 56.0f) * 0.5f);
                (void)set_node_id(right_bar, "ark:top-bar/right-actions");
                if (layout_) {
                    AxisLayoutSpec spec{};
                    spec.axis = LayoutAxis::Row;
                    spec.main_align = AxisAlignment::End;
                    spec.cross_align = AxisAlignment::Center;
                    spec.gap = 8.0f;
                    spec.auto_scale = true;
                    spec.default_child_w = 56.0f;
                    spec.default_child_h = 44.0f;
                    (void)layout_->set_axis_layout(right_bar, spec, false);
                }
            }
        }
        (void)tag_if_found(tb, {"left_actions", "leftActions", "left", "back"}, "ark:top-bar/left-actions");
    };

    if (icontains(scene_name, "MainMenu")) {
        (void)set_node_id(root_handle, "ark:main-menu/root");
        ArkNodeHandle cust = can_read_native_node_layout()
            ? ui_->get_main_menu_customize_button(root_handle)
            : kInvalidNodeHandle;
        if (cust == kInvalidNodeHandle) {
            cust = find_first_named(root_handle, {"customizeButton", "customize_button", "customize"});
        }
        if (cust == kInvalidNodeHandle && can_read_native_node_layout()) {
            // Structural fallback if a future game update shifts MainMenuScene::customizeButton_
            // before profiles are refreshed: locate the unnamed bottom-left ui::Button child.
            for (ArkNodeHandle ch : ui_->get_children(root_handle)) {
                if (ch == kInvalidNodeHandle || !ui_->is_valid(ch)) continue;
                if (!get_node_id(ch).empty() || !ui_->get_node_name(ch).empty()) continue;
                void* ch_raw = ui_->raw_node_of(ch);
                if (!ch_raw || identify_rtti_class(ch_raw) != "N7cocos2d2ui6ButtonE") continue;
                const auto pos = ui_->get_position(ch);
                const auto sz = ui_->get_content_size(ch);
                if (pos && sz &&
                    pos->x >= 20.0f && pos->x <= 180.0f &&
                    pos->y >= 20.0f && pos->y <= 160.0f &&
                    sz->x >= 60.0f && sz->x <= 200.0f &&
                    sz->y >= 40.0f && sz->y <= 160.0f) {
                    cust = ch;
                    break;
                }
            }
        }
        if (cust != kInvalidNodeHandle) {
            (void)set_node_id(cust, "ark:main-menu/customize-button");
        }
        (void)tag_if_found(root_handle, {"playButton", "play_button", "soloButton", "play"}, "ark:main-menu/play-button");
        (void)tag_if_found(root_handle, {"worldButton", "world_button", "world"}, "ark:main-menu/world-button");
        (void)tag_if_found(root_handle, {"storyButton", "story_button", "story"}, "ark:main-menu/story-button");
        (void)tag_if_found(root_handle, {"settingsButton", "settings_button", "settings"}, "ark:main-menu/settings-button");
        tag_topbar(root_handle);

        // Shared horizontal AxisLayout container beside customizeButton so ark.mod_manager and
        // third-party mods never overlap on the main menu while keeping exact z-order & fade parity.
        ArkNodeHandle bar_parent = root_handle;
        int bar_z = 0;
        const VisibleRect vr = ui_->get_visible_rect();
        const LayoutSafeAreaInsets safe = layout_ ? layout_->current_safe_area() : LayoutSafeAreaInsets{};
        // Default past customizeButton's native [23.7..146.3] bottom-left footprint so even a
        // pre-init or unprofiled fallback pass never places button 0 on top of customizeButton.
        float start_x = vr.origin_x + 148.0f + safe.left;
        float center_y = vr.origin_y + 80.0f + safe.bottom;
        float bar_h = 90.0f;
        float child_w_hint = 122.67f;
        float max_right = vr.origin_x + vr.width - 24.0f - safe.right;

        if (cust != kInvalidNodeHandle) {
            if (ArkNodeHandle cp = ui_->get_parent(cust); cp != kInvalidNodeHandle && ui_->is_valid(cp)) {
                bar_parent = cp;
            }
            bar_z = ui_->get_local_z_order(cust).value_or(0);
            const auto rpos = ui_->get_position(cust);
            const auto rsz  = ui_->get_content_size(cust);
            const auto rsc  = ui_->get_scale(cust);
            const auto ranc = ui_->get_anchor(cust);
            if (rpos) {
                const float ax = ranc ? ranc->x : 0.5f;
                const float sx = (rsc && std::fabs(rsc->x) > 0.01f) ? std::fabs(rsc->x) : 1.0f;
                const float sy = (rsc && std::fabs(rsc->y) > 0.01f) ? std::fabs(rsc->y) : 1.0f;
                const float rw = (rsz && rsz->x > 1.0f) ? rsz->x : 122.67f;
                const float rh = (rsz && rsz->y > 1.0f) ? rsz->y : 90.0f;
                const float vis_w = rw * sx;
                const float vis_h = rh * sy;
                start_x = rpos->x + (1.0f - ax) * vis_w + 1.0f;
                center_y = rpos->y;
                bar_h = std::max(48.0f, vis_h);
                child_w_hint = std::max(48.0f, vis_w);
            } else if (const auto cb = ui_->get_design_bounds(cust); cb && cb->width > 1.0f && cb->height > 1.0f) {
                start_x = cb->cx + cb->width * 0.5f + 1.0f;
                center_y = cb->cy;
                bar_h = std::max(48.0f, cb->height);
                child_w_hint = std::max(48.0f, cb->width);
            }
        }
        const float bar_w = std::clamp(max_right - start_x, 180.0f, 640.0f);

        ArkNodeHandle bar = get_by_id("ark:main-menu/bottom-actions", root_handle);
        if (bar == kInvalidNodeHandle) {
            bar = create_container("ark.node_ids", bar_parent, bar_z);
            if (bar != kInvalidNodeHandle) {
                ui_->set_cascade_opacity(bar, true);
                ui_->set_anchor(bar, 0.0f, 0.5f);
                ui_->set_content_size(bar, bar_w, bar_h);
                ui_->set_position(bar, start_x, center_y);
                (void)set_node_id(bar, "ark:main-menu/bottom-actions");
                if (layout_) {
                    AxisLayoutSpec spec{};
                    spec.axis = LayoutAxis::Row;
                    spec.main_align = AxisAlignment::Start;
                    spec.cross_align = AxisAlignment::Center;
                    spec.gap = 6.0f;
                    spec.auto_scale = true;
                    spec.default_child_w = child_w_hint;
                    spec.default_child_h = bar_h;
                    (void)layout_->set_axis_layout(bar, spec, false);
                }
            }
        } else if (cust != kInvalidNodeHandle) {
            bool needs_reparent = (ui_->get_parent(bar) != bar_parent) ||
                                  (ui_->get_local_z_order(bar).value_or(0) != bar_z);
            if (!needs_reparent) {
                // Ensure bottom-actions sits AFTER customizeButton in arrival order (never buried
                // behind MainMenu.csb / Network drawer when created during an early onEnter pass).
                void* bar_raw = ui_->raw_node_of(bar);
                void* cust_raw = ui_->raw_node_of(cust);
                bool seen_bar = false;
                for (ArkNodeHandle sibling : ui_->get_children(bar_parent)) {
                    void* s_raw = ui_->raw_node_of(sibling);
                    if (s_raw == bar_raw) {
                        seen_bar = true;
                    } else if (s_raw == cust_raw && seen_bar) {
                        needs_reparent = true;
                        break;
                    }
                }
            }
            if (needs_reparent) {
                (void)reparent(bar, bar_parent, bar_z);
            }
            ui_->set_anchor(bar, 0.0f, 0.5f);
            ui_->set_content_size(bar, bar_w, bar_h);
            ui_->set_position(bar, start_x, center_y);
            if (layout_) {
                if (auto spec = layout_->get_axis_layout(bar)) {
                    spec->default_child_w = child_w_hint;
                    spec->default_child_h = bar_h;
                    (void)layout_->set_axis_layout(bar, *spec, true);
                } else {
                    (void)layout_->update_layout(bar);
                }
            }
        }
        return;
    }

    if (icontains(scene_name, "SongSelect")) {
        (void)set_node_id(root_handle, "ark:song-select/root");
        tag_topbar(root_handle);
        (void)tag_if_found(root_handle, {"song_info", "songInfo", "info_panel", "jacket"}, "ark:song-select/info-panel");
        (void)tag_if_found(root_handle, {"difficulty", "difficultyBar", "difficulties"}, "ark:song-select/difficulty-bar");
        (void)tag_if_found(root_handle, {"start", "startButton", "play", "playButton"}, "ark:song-select/start-button");
        (void)tag_if_found(root_handle, {"actions", "action_bar", "bottom_bar"}, "ark:song-select/action-bar");
        (void)tag_if_found(root_handle, {"partner_name", "partnerName", "chara_name", "character_name"}, "ark:song-select/partner-name");
        (void)tag_if_found(root_handle, {"partner_skill", "partnerSkill", "skill_name", "skill_desc"}, "ark:song-select/partner-skill");
        return;
    }

    if (icontains(scene_name, "PartnerSelect")) {
        (void)set_node_id(root_handle, "ark:partner/root");
        (void)tag_if_found(root_handle, {"partner_name", "partnerName", "chara_name", "character_name", "name", "label_name", "txt_name"}, "ark:partner/name");
        (void)tag_if_found(root_handle, {"flavor_quote", "flavorQuote", "partner_quote", "quote", "title", "subtitle"}, "ark:partner/quote");
        (void)tag_if_found(root_handle, {"skill_description", "skillDesc", "skill_desc", "skill", "ability_desc", "ability"}, "ark:partner/skill");
        (void)tag_if_found(root_handle, {"frag_stat", "fragStat", "stat_frag", "frag", "txt_frag"}, "ark:partner/frag");
        (void)tag_if_found(root_handle, {"step_stat", "stepStat", "stat_step", "step", "txt_step"}, "ark:partner/step");
        (void)tag_if_found(root_handle, {"over_stat", "overStat", "stat_over", "over", "txt_over"}, "ark:partner/over");
        return;
    }

    if (icontains(scene_name, "Pause")) {
        (void)set_node_id(root_handle, "ark:pause/root");
        (void)tag_if_found(root_handle, {"resume", "resumeButton", "continue"}, "ark:pause/resume-button");
        (void)tag_if_found(root_handle, {"retry", "retryButton", "restart"}, "ark:pause/retry-button");
        (void)tag_if_found(root_handle, {"quit", "quitButton", "exit"}, "ark:pause/quit-button");
        (void)tag_if_found(root_handle, {"buttons", "button_column", "buttonRow", "menu"}, "ark:pause/button-column");
        return;
    }

    if (icontains(scene_name, "Settings")) {
        (void)set_node_id(root_handle, "ark:settings/root");
        (void)tag_if_found(root_handle, {"tabs", "tab_bar", "tabBar", "headers"}, "ark:settings/tabs");
        (void)tag_if_found(root_handle, {"content", "scroll", "scrollView", "pages"}, "ark:settings/content");
        (void)tag_if_found(root_handle, {"close", "closeButton", "back"}, "ark:settings/close-button");
        return;
    }

    if (icontains(scene_name, "Result")) {
        (void)set_node_id(root_handle, "ark:result/root");
        tag_topbar(root_handle);
        (void)tag_if_found(root_handle, {"score", "score_panel", "scorePanel", "grade"}, "ark:result/score-panel");
        (void)tag_if_found(root_handle, {"retry", "retryButton"}, "ark:result/retry-button");
        (void)tag_if_found(root_handle, {"continue", "next", "nextButton", "back"}, "ark:result/continue-button");
        (void)tag_if_found(root_handle, {"actions", "buttons", "bottom"}, "ark:result/actions");
        return;
    }

    if (icontains(scene_name, "TopBar")) {
        tag_topbar(root_handle);
        return;
    }

    // Generic scene root tag
    if (!scene_name.empty()) {
        std::string slug(scene_name);
        std::transform(slug.begin(), slug.end(), slug.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        (void)set_node_id(root_handle, "ark:scene/" + slug);
        tag_topbar(root_handle);
    }
}

void UiTreeService::inject_csb_node_ids(std::string_view csb_path, void* root_node, void* owner_scene) {
    if (!root_node || csb_path.empty() || !ui_) return;
    const bool is_top_bar = icontains(csb_path, "TopBar") || icontains(csb_path, "top_bar");
    const bool is_main_menu = !is_top_bar && icontains(csb_path, "MainMenu");
    const bool is_song_select = !is_top_bar && !is_main_menu && icontains(csb_path, "SongSelect");
    const bool is_pause = !is_top_bar && !is_main_menu && !is_song_select && icontains(csb_path, "Pause");
    const bool is_settings = !is_top_bar && !is_main_menu && !is_song_select && !is_pause && icontains(csb_path, "Settings");
    const bool is_result = !is_top_bar && !is_main_menu && !is_song_select && !is_pause && !is_settings && icontains(csb_path, "Result");
    const bool is_partner = !is_top_bar && !is_main_menu && !is_song_select && !is_pause && !is_settings && !is_result && icontains(csb_path, "Partner");
    if (!is_top_bar && !is_main_menu && !is_song_select && !is_pause && !is_settings && !is_result && !is_partner) {
        return;
    }

    void* scene = owner_scene ? owner_scene : get_running_scene_raw();
    if (!scene) scene = root_node;
    ArkNodeHandle root_h = ui_->wrap_borrowed_node(root_node, scene);
    if (root_h == kInvalidNodeHandle) return;

    if (is_top_bar) {
        (void)set_node_id(root_h, "ark:top-bar/root");
        inject_scene_node_ids("TopBar", root_h);
    } else if (is_main_menu) {
        // MainMenu.csb is loaded inside MainMenuScene::init() before customizeButton is created.
        // Tag its child buttons here without overwriting `ark:main-menu/root` or creating a
        // duplicate `ark:main-menu/bottom-actions` container inside the CSB Layer.
        auto tag_csb = [&](std::initializer_list<const char*> names, std::string_view id) {
            for (const char* nm : names) {
                if (ArkNodeHandle h = ui_->find_child_recursive(root_h, nm, 8); h != kInvalidNodeHandle) {
                    (void)set_node_id(h, id);
                    return;
                }
            }
        };
        tag_csb({"playButton", "play_button", "soloButton", "play"}, "ark:main-menu/play-button");
        tag_csb({"worldButton", "world_button", "world"}, "ark:main-menu/world-button");
        tag_csb({"storyButton", "story_button", "story"}, "ark:main-menu/story-button");
        tag_csb({"settingsButton", "settings_button", "settings"}, "ark:main-menu/settings-button");
    } else if (is_song_select) {
        inject_scene_node_ids("SongSelectScene", root_h);
    } else if (is_pause) {
        inject_scene_node_ids("PauseLayer", root_h);
    } else if (is_settings) {
        inject_scene_node_ids("SettingsLayerV2", root_h);
    } else if (is_result) {
        inject_scene_node_ids("NormalGameResultScene", root_h);
    } else if (is_partner) {
        inject_scene_node_ids("PartnerSelectDialog", root_h);
    }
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
