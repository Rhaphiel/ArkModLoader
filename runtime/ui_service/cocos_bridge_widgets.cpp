#include "ui_service/cocos_bridge.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <unordered_set>

#include "ark/core/fs_utf8.hpp"
#include "ark/core/shadow_vtable_manager.hpp"
#include "game/views.hpp"

namespace ark::runtime {

namespace {

void*& current_init_scene_slot() noexcept {
    static thread_local void* scene = nullptr;
    return scene;
}

} // namespace

namespace {

inline DrawVertex make_draw_vert(float x, float y, Color4u8 c) noexcept {
    // u=0, v=0 yields 100% solid interior coverage under Cocos2d-x PositionColorLengthTexture shader
    return DrawVertex{x, y, c.r, c.g, c.b, c.a, 0.0f, 0.0f};
}

inline void append_quad(std::vector<DrawVertex>& out,
                        Vec2f a,
                        Vec2f b,
                        Vec2f c,
                        Vec2f d,
                        Color4u8 col) {
    out.push_back(make_draw_vert(a.x, a.y, col));
    out.push_back(make_draw_vert(b.x, b.y, col));
    out.push_back(make_draw_vert(c.x, c.y, col));
    out.push_back(make_draw_vert(a.x, a.y, col));
    out.push_back(make_draw_vert(c.x, c.y, col));
    out.push_back(make_draw_vert(d.x, d.y, col));
}

inline void append_segment_quad(std::vector<DrawVertex>& out,
                                float x1,
                                float y1,
                                float x2,
                                float y2,
                                float thickness,
                                Color4u8 col) {
    const float dx = x2 - x1;
    const float dy = y2 - y1;
    const float len = std::sqrt(dx * dx + dy * dy);
    if (len < 1e-4f) return;
    const float half = std::max(0.5f, thickness) * 0.5f;
    const float nx = (-dy / len) * half;
    const float ny = (dx / len) * half;
    append_quad(out,
                {x1 + nx, y1 + ny},
                {x2 + nx, y2 + ny},
                {x2 - nx, y2 - ny},
                {x1 - nx, y1 - ny},
                col);
}

} // namespace

bool CocosBridge::supports_draw_node() const noexcept {
    return ops_ && ops_->supports_draw_node();
}

ArkNodeHandle CocosBridge::create_draw_node(std::string_view mod_id,
                                            ArkNodeHandle parent,
                                            int z_order) {
    if (!ops_) return kInvalidNodeHandle;
    void* parent_ptr = nullptr;
    void* scene_ptr = nullptr;
    {
        std::lock_guard lock(mutex_);
        auto* s = resolve_slot_locked(parent);
        if (!s) return kInvalidNodeHandle;
        parent_ptr = s->native_ptr;
        scene_ptr = s->owner_scene;
    }

    void* dn = ops_->create_draw_node(2);
    if (!dn) return kInvalidNodeHandle;
    ops_->add_child(parent_ptr, dn, z_order);
    const uint16_t pmask = ops_->get_camera_mask(parent_ptr);
    if (pmask != 0 && pmask != 1) {
        ops_->set_camera_mask(dn, pmask, true);
    }

    std::lock_guard lock(mutex_);
    const ArkNodeHandle h = alloc_handle_locked(dn, scene_ptr, true, mod_id, parent);
    if (auto* s = resolve_slot_locked(h)) {
        s->is_draw_node = true;
    }
    return h;
}

bool CocosBridge::draw_clear(ArkNodeHandle draw_node) {
    if (!ops_) return false;
    void* ptr = nullptr;
    {
        std::lock_guard lock(mutex_);
        auto* s = resolve_slot_locked(draw_node);
        if (!s || !s->is_draw_node) return false;
        ptr = s->native_ptr;
    }
    return ops_->draw_node_clear(ptr);
}

bool CocosBridge::draw_replace_triangles(ArkNodeHandle draw_node, std::span<const DrawVertex> vertices) {
    if (!ops_) return false;
    void* ptr = nullptr;
    {
        std::lock_guard lock(mutex_);
        const auto* slot = resolve_slot_locked(draw_node);
        if (!slot || !slot->is_draw_node) return false;
        ptr = slot->native_ptr;
    }
    return ops_->draw_node_replace_triangles(ptr, vertices);
}

bool CocosBridge::place_draw_node_in_world(ArkNodeHandle draw_node, void* camera,
                                           const std::array<float, 16>& world) {
    if (!ops_) return false;
    void* node_ptr = nullptr;
    void* parent_ptr = nullptr;
    {
        std::lock_guard lock(mutex_);
        const auto* node = resolve_slot_locked(draw_node);
        if (!node || !node->is_draw_node) return false;
        const auto* parent = resolve_slot_locked(node->parent_handle);
        if (!parent) return false;
        node_ptr = node->native_ptr;
        parent_ptr = parent->native_ptr;
    }
    return ops_->place_draw_node_in_world(node_ptr, parent_ptr, camera, world);
}

bool CocosBridge::draw_solid_rect(ArkNodeHandle draw_node,
                                  float x,
                                  float y,
                                  float w,
                                  float h,
                                  Color4u8 color) {
    if (!ops_ || w <= 0.0f || h <= 0.0f) return false;
    void* ptr = nullptr;
    {
        std::lock_guard lock(mutex_);
        auto* s = resolve_slot_locked(draw_node);
        if (!s || !s->is_draw_node) return false;
        ptr = s->native_ptr;
    }
    std::vector<DrawVertex> verts;
    verts.reserve(6);
    append_quad(verts, {x, y}, {x + w, y}, {x + w, y + h}, {x, y + h}, color);
    return ops_->draw_node_append_triangles(ptr, verts.data(), verts.size());
}

bool CocosBridge::draw_rect(ArkNodeHandle draw_node,
                            float x,
                            float y,
                            float w,
                            float h,
                            float thickness,
                            Color4u8 color) {
    if (!ops_ || w <= 0.0f || h <= 0.0f) return false;
    void* ptr = nullptr;
    {
        std::lock_guard lock(mutex_);
        auto* s = resolve_slot_locked(draw_node);
        if (!s || !s->is_draw_node) return false;
        ptr = s->native_ptr;
    }
    const float t = std::max(0.5f, thickness);
    std::vector<DrawVertex> verts;
    verts.reserve(24);
    // Bottom, top, left, right border quads
    append_quad(verts, {x, y}, {x + w, y}, {x + w, y + t}, {x, y + t}, color);
    append_quad(verts, {x, y + h - t}, {x + w, y + h - t}, {x + w, y + h}, {x, y + h}, color);
    append_quad(verts, {x, y + t}, {x + t, y + t}, {x + t, y + h - t}, {x, y + h - t}, color);
    append_quad(verts, {x + w - t, y + t}, {x + w, y + t}, {x + w, y + h - t}, {x + w - t, y + h - t}, color);
    return ops_->draw_node_append_triangles(ptr, verts.data(), verts.size());
}

bool CocosBridge::draw_line(ArkNodeHandle draw_node,
                            float x1,
                            float y1,
                            float x2,
                            float y2,
                            float thickness,
                            Color4u8 color) {
    if (!ops_) return false;
    void* ptr = nullptr;
    {
        std::lock_guard lock(mutex_);
        auto* s = resolve_slot_locked(draw_node);
        if (!s || !s->is_draw_node) return false;
        ptr = s->native_ptr;
    }
    std::vector<DrawVertex> verts;
    verts.reserve(6);
    append_segment_quad(verts, x1, y1, x2, y2, thickness, color);
    if (verts.empty()) return false;
    return ops_->draw_node_append_triangles(ptr, verts.data(), verts.size());
}

bool CocosBridge::draw_solid_circle(ArkNodeHandle draw_node,
                                    float cx,
                                    float cy,
                                    float radius,
                                    Color4u8 color,
                                    int segments) {
    if (!ops_ || radius <= 0.0f) return false;
    void* ptr = nullptr;
    {
        std::lock_guard lock(mutex_);
        auto* s = resolve_slot_locked(draw_node);
        if (!s || !s->is_draw_node) return false;
        ptr = s->native_ptr;
    }
    const int segs = std::clamp(segments, 6, 128);
    constexpr float kTwoPi = 6.28318530717958647692f;
    std::vector<DrawVertex> verts;
    verts.reserve(static_cast<size_t>(segs) * 3);
    const DrawVertex center = make_draw_vert(cx, cy, color);
    for (int i = 0; i < segs; ++i) {
        const float a0 = (kTwoPi * static_cast<float>(i)) / static_cast<float>(segs);
        const float a1 = (kTwoPi * static_cast<float>(i + 1)) / static_cast<float>(segs);
        verts.push_back(center);
        verts.push_back(make_draw_vert(cx + std::cos(a0) * radius, cy + std::sin(a0) * radius, color));
        verts.push_back(make_draw_vert(cx + std::cos(a1) * radius, cy + std::sin(a1) * radius, color));
    }
    return ops_->draw_node_append_triangles(ptr, verts.data(), verts.size());
}

bool CocosBridge::draw_solid_poly(ArkNodeHandle draw_node,
                                  const std::vector<Vec2f>& points,
                                  Color4u8 color) {
    if (!ops_ || points.size() < 3) return false;
    void* ptr = nullptr;
    {
        std::lock_guard lock(mutex_);
        auto* s = resolve_slot_locked(draw_node);
        if (!s || !s->is_draw_node) return false;
        ptr = s->native_ptr;
    }
    std::vector<DrawVertex> verts;
    verts.reserve((points.size() - 2) * 3);
    const DrawVertex v0 = make_draw_vert(points[0].x, points[0].y, color);
    for (size_t i = 1; i + 1 < points.size(); ++i) {
        verts.push_back(v0);
        verts.push_back(make_draw_vert(points[i].x, points[i].y, color));
        verts.push_back(make_draw_vert(points[i + 1].x, points[i + 1].y, color));
    }
    return ops_->draw_node_append_triangles(ptr, verts.data(), verts.size());
}

bool CocosBridge::draw_poly_outline(ArkNodeHandle draw_node,
                                    const std::vector<Vec2f>& points,
                                    float thickness,
                                    Color4u8 color,
                                    bool closed) {
    if (!ops_ || points.size() < 2) return false;
    void* ptr = nullptr;
    {
        std::lock_guard lock(mutex_);
        auto* s = resolve_slot_locked(draw_node);
        if (!s || !s->is_draw_node) return false;
        ptr = s->native_ptr;
    }
    const size_t edge_count = closed ? points.size() : (points.size() - 1);
    std::vector<DrawVertex> verts;
    verts.reserve(edge_count * 6);
    for (size_t i = 0; i < edge_count; ++i) {
        const Vec2f& p0 = points[i];
        const Vec2f& p1 = points[(i + 1) % points.size()];
        append_segment_quad(verts, p0.x, p0.y, p1.x, p1.y, thickness, color);
    }
    if (verts.empty()) return false;
    return ops_->draw_node_append_triangles(ptr, verts.data(), verts.size());
}

size_t CocosBridge::draw_vertex_count(ArkNodeHandle draw_node) const {
    if (!ops_) return 0;
    void* ptr = nullptr;
    {
        std::lock_guard lock(mutex_);
        const auto* s = resolve_slot_locked(draw_node);
        if (!s || !s->is_draw_node) return 0;
        ptr = s->native_ptr;
    }
    return ops_->draw_node_vertex_count(ptr);
}

bool CocosBridge::overlay_matches_scene(const PersistentOverlayEntry& entry,
                                        std::string_view scene_name) noexcept {
    if (entry.all_scenes) return true;
    if (scene_name.empty()) return false;
    for (const auto& f : entry.scene_filters) {
        if (f == "*" || f == scene_name) return true;
    }
    return false;
}

ArkNodeHandle CocosBridge::create_persistent_overlay(std::string_view mod_id,
                                                     std::string_view overlay_id,
                                                     int z_order,
                                                     bool all_scenes,
                                                     std::vector<std::string> scene_filters,
                                                     bool visible) {
    if (!ops_ || mod_id.empty() || overlay_id.empty()) return kInvalidNodeHandle;

    void* existing_ptr = nullptr;
    ArkNodeHandle existing_handle = kInvalidNodeHandle;
    bool existing_visible = visible;
    bool existing_attached = false;
    {
        std::lock_guard lock(mutex_);
        for (auto& ov : persistent_overlays_) {
            if (ov.mod_id == mod_id && ov.overlay_id == overlay_id) {
                if (auto* s = resolve_slot_locked(ov.handle)) {
                    ov.z_order = z_order;
                    ov.all_scenes = all_scenes;
                    ov.scene_filters = std::move(scene_filters);
                    ov.user_visible = visible;
                    existing_ptr = s->native_ptr;
                    existing_handle = ov.handle;
                    existing_attached = (ov.attached_scene != nullptr);
                    existing_visible = ov.user_visible && overlay_matches_scene(ov, active_scene_name_);
                }
                break;
            }
        }
    }
    if (existing_handle != kInvalidNodeHandle && existing_ptr) {
        ops_->set_local_z_order(existing_ptr, z_order);
        if (existing_attached) ops_->set_visible(existing_ptr, existing_visible);
        return existing_handle;
    }

    bool is_draw = true;
    void* raw = ops_->create_draw_node(2);
    if (!raw) {
        is_draw = false;
        raw = ops_->create_sprite("");
    }
    if (!raw) return kInvalidNodeHandle;

    ArkNodeHandle handle = kInvalidNodeHandle;
    void* attach_scene = nullptr;
    bool initial_visible = visible;
    {
        std::lock_guard lock(mutex_);
        handle = alloc_handle_locked(raw, nullptr, true, mod_id, kInvalidNodeHandle, /*persistent=*/true);
        if (auto* s = resolve_slot_locked(handle)) {
            s->is_draw_node = is_draw;
        }
        PersistentOverlayEntry entry;
        entry.mod_id = std::string(mod_id);
        entry.overlay_id = std::string(overlay_id);
        entry.handle = handle;
        entry.z_order = z_order;
        entry.all_scenes = all_scenes;
        entry.scene_filters = std::move(scene_filters);
        entry.user_visible = visible;
        if (active_scene_ptr_) {
            entry.attached_scene = active_scene_ptr_;
            attach_scene = active_scene_ptr_;
            initial_visible = entry.user_visible && overlay_matches_scene(entry, active_scene_name_);
        }
        persistent_overlays_.push_back(std::move(entry));
    }
    if (attach_scene) {
        ops_->add_child(attach_scene, raw, z_order);
        ops_->set_visible(raw, initial_visible);
    } else {
        ops_->set_visible(raw, visible);
    }
    return handle;
}

bool CocosBridge::set_persistent_overlay_scenes(std::string_view mod_id,
                                                std::string_view overlay_id,
                                                bool all_scenes,
                                                std::vector<std::string> scene_filters) {
    if (mod_id.empty() || overlay_id.empty()) return false;
    void* raw = nullptr;
    bool visible = false;
    bool attached = false;
    {
        std::lock_guard lock(mutex_);
        for (auto& ov : persistent_overlays_) {
            if (ov.mod_id == mod_id && ov.overlay_id == overlay_id) {
                auto* s = resolve_slot_locked(ov.handle);
                if (!s) return false;
                ov.all_scenes = all_scenes;
                ov.scene_filters = std::move(scene_filters);
                raw = s->native_ptr;
                attached = (ov.attached_scene != nullptr);
                visible = ov.user_visible && overlay_matches_scene(ov, active_scene_name_);
                break;
            }
        }
    }
    if (!raw) return false;
    if (attached && ops_) ops_->set_visible(raw, visible);
    return true;
}

bool CocosBridge::destroy_persistent_overlay(std::string_view mod_id, std::string_view overlay_id) {
    if (mod_id.empty() || overlay_id.empty()) return false;
    ArkNodeHandle target = kInvalidNodeHandle;
    {
        std::lock_guard lock(mutex_);
        for (const auto& ov : persistent_overlays_) {
            if (ov.mod_id == mod_id && ov.overlay_id == overlay_id) {
                target = ov.handle;
                break;
            }
        }
    }
    if (target == kInvalidNodeHandle) return false;
    return remove_node(target);
}

bool CocosBridge::is_persistent_node(ArkNodeHandle h) const {
    std::lock_guard lock(mutex_);
    const auto* s = resolve_slot_locked(h);
    return s && s->persistent;
}

ArkNodeHandle CocosBridge::active_scene_root_handle() const {
    std::lock_guard lock(mutex_);
    return resolve_slot_locked(active_scene_root_) ? active_scene_root_ : kInvalidNodeHandle;
}

void CocosBridge::on_scene_will_exit(void* scene_ptr) {
    if (!scene_ptr) return;
    std::vector<void*> to_detach;
    {
        std::lock_guard lock(mutex_);
        if (active_scene_ptr_ == scene_ptr) {
            active_scene_ptr_ = nullptr;
            active_scene_root_ = kInvalidNodeHandle;
        }
        for (auto& ov : persistent_overlays_) {
            if (ov.attached_scene == scene_ptr) {
                if (const auto* s = resolve_slot_locked(ov.handle); s && s->native_ptr) {
                    to_detach.push_back(s->native_ptr);
                }
                ov.attached_scene = nullptr;
            }
        }
    }
    if (ops_) {
        for (void* raw : to_detach) {
            ops_->remove_from_parent(raw);
        }
    }
}

void CocosBridge::on_scene_entered(void* scene_ptr, ArkNodeHandle root_handle, std::string_view scene_name) {
    if (!scene_ptr) return;
    struct AttachOp {
        void* raw = nullptr;
        bool detach_first = false;
        int z_order = 9000;
        bool visible = true;
    };
    std::vector<AttachOp> ops_to_run;
    {
        std::lock_guard lock(mutex_);
        active_scene_ptr_ = scene_ptr;
        active_scene_root_ = root_handle;
        active_scene_name_ = std::string(scene_name);
        for (auto& ov : persistent_overlays_) {
            const auto* s = resolve_slot_locked(ov.handle);
            if (!s || !s->native_ptr) continue;
            if (ov.attached_scene == scene_ptr) {
                ops_to_run.push_back({s->native_ptr, false, ov.z_order,
                                      ov.user_visible && overlay_matches_scene(ov, active_scene_name_)});
                continue;
            }
            const bool detach_first = (ov.attached_scene != nullptr);
            ov.attached_scene = scene_ptr;
            ops_to_run.push_back({s->native_ptr, detach_first, ov.z_order,
                                  ov.user_visible && overlay_matches_scene(ov, active_scene_name_)});
        }
    }
    if (ops_) {
        for (const auto& op : ops_to_run) {
            if (op.detach_first) ops_->remove_from_parent(op.raw);
            if (ops_->get_parent(op.raw) != scene_ptr) {
                ops_->add_child(scene_ptr, op.raw, op.z_order);
            }
            ops_->set_visible(op.raw, op.visible);
        }
    }
}

float CocosBridge::clamp_and_snap_slider(const SliderSpec& spec, float value) noexcept {
    const float lo = std::min(spec.min_value, spec.max_value);
    const float hi = std::max(spec.min_value, spec.max_value);
    if (!std::isfinite(value)) value = lo;
    float clamped = std::clamp(value, lo, hi);
    if (std::isfinite(spec.step) && spec.step > 1e-6f && hi > lo) {
        const float steps = std::round((clamped - lo) / spec.step);
        clamped = std::clamp(lo + steps * spec.step, lo, hi);
    }
    return clamped;
}

bool CocosBridge::redraw_slider(ArkNodeHandle slider, const SliderInfo& info) {
    if (!draw_clear(slider)) return false;
    const float w = std::max(16.0f, info.spec.width);
    const float h = std::max(8.0f, info.spec.height);
    const float lo = std::min(info.spec.min_value, info.spec.max_value);
    const float hi = std::max(info.spec.min_value, info.spec.max_value);
    const float t = (hi > lo) ? std::clamp((info.value - lo) / (hi - lo), 0.0f, 1.0f) : 0.0f;
    const float track_h = std::clamp(h * 0.28f, 4.0f, 12.0f);
    const float track_y = (h - track_h) * 0.5f;
    const float fill_w = std::max(0.0f, w * t);
    const float thumb_r = std::clamp(h * 0.42f, 5.0f, 16.0f);
    const float thumb_x = std::clamp(fill_w, thumb_r, std::max(thumb_r, w - thumb_r));
    (void)draw_solid_rect(slider, 0.0f, track_y, w, track_h, info.spec.track_color);
    if (fill_w > 0.5f) {
        (void)draw_solid_rect(slider, 0.0f, track_y, fill_w, track_h, info.spec.fill_color);
    }
    (void)draw_solid_circle(slider, thumb_x, h * 0.5f, thumb_r, info.spec.thumb_color, 18);
    return true;
}

ArkNodeHandle CocosBridge::create_slider(std::string_view mod_id,
                                         ArkNodeHandle parent,
                                         const SliderSpec& spec) {
    if (!std::isfinite(spec.width) || spec.width < 16.0f || !std::isfinite(spec.height) || spec.height < 8.0f) {
        return kInvalidNodeHandle;
    }
    const ArkNodeHandle h = create_draw_node(mod_id, parent, spec.z_order);
    if (h == kInvalidNodeHandle) return kInvalidNodeHandle;
    set_anchor(h, 0.5f, 0.5f);
    set_content_size(h, spec.width, spec.height);
    set_position(h, spec.x, spec.y);

    SliderInfo info;
    info.spec = spec;
    info.value = clamp_and_snap_slider(spec, spec.initial_value);
    {
        std::lock_guard lock(mutex_);
        sliders_.insert_or_assign(h, info);
    }
    (void)redraw_slider(h, info);
    return h;
}

bool CocosBridge::set_slider_value(ArkNodeHandle slider, float value) {
    SliderInfo updated{};
    {
        std::lock_guard lock(mutex_);
        if (!resolve_slot_locked(slider)) return false;
        auto it = sliders_.find(slider);
        if (it == sliders_.end()) return false;
        it->second.value = clamp_and_snap_slider(it->second.spec, value);
        updated = it->second;
    }
    return redraw_slider(slider, updated);
}

std::optional<float> CocosBridge::get_slider_value(ArkNodeHandle slider) const {
    std::lock_guard lock(mutex_);
    if (!resolve_slot_locked(slider)) return std::nullopt;
    const auto it = sliders_.find(slider);
    if (it == sliders_.end()) return std::nullopt;
    return it->second.value;
}

std::optional<float> CocosBridge::update_slider_from_design_x(ArkNodeHandle slider, float design_x) {
    if (!std::isfinite(design_x)) return std::nullopt;
    SliderInfo snap{};
    {
        std::lock_guard lock(mutex_);
        if (!resolve_slot_locked(slider)) return std::nullopt;
        const auto it = sliders_.find(slider);
        if (it == sliders_.end()) return std::nullopt;
        snap = it->second;
    }
    float left = snap.spec.x - snap.spec.width * 0.5f;
    float width = std::max(1.0f, snap.spec.width);
    if (auto b = get_design_bounds(slider); b && b->width > 1.0f) {
        left = b->cx - b->width * 0.5f;
        width = b->width;
    }
    const float t = std::clamp((design_x - left) / width, 0.0f, 1.0f);
    const float lo = std::min(snap.spec.min_value, snap.spec.max_value);
    const float hi = std::max(snap.spec.min_value, snap.spec.max_value);
    const float raw_val = lo + t * (hi - lo);
    const float new_val = clamp_and_snap_slider(snap.spec, raw_val);
    {
        std::lock_guard lock(mutex_);
        auto it = sliders_.find(slider);
        if (it == sliders_.end()) return std::nullopt;
        it->second.value = new_val;
        snap = it->second;
    }
    (void)redraw_slider(slider, snap);
    return new_val;
}

ArkNodeHandle CocosBridge::create_toast_banner(std::string_view mod_id,
                                               std::string_view message,
                                               bool bottom,
                                               ArkNodeHandle parent) {
    if (message.empty()) return kInvalidNodeHandle;
    if (parent == kInvalidNodeHandle) parent = active_scene_root_handle();
    if (parent == kInvalidNodeHandle || !is_valid(parent)) return kInvalidNodeHandle;

    const VisibleRect vr = get_visible_rect();
    const float w = std::clamp(static_cast<float>(message.size()) * 14.0f + 56.0f,
                               220.0f, std::min(760.0f, vr.width - 80.0f));
    const float h = 44.0f;
    const ArkNodeHandle root = create_draw_node(mod_id, parent, 9500);
    if (root == kInvalidNodeHandle) return kInvalidNodeHandle;
    set_anchor(root, 0.5f, 0.5f);
    set_content_size(root, w, h);
    set_position(root, vr.origin_x + vr.width * 0.5f,
                 bottom ? (vr.origin_y + 72.0f) : (vr.origin_y + vr.height - 64.0f));
    set_cascade_opacity(root, true);
    draw_solid_rect(root, 0.0f, 0.0f, w, h, Color4u8{22, 20, 36, 224});
    draw_rect(root, 0.0f, 0.0f, w, h, 1.5f, Color4u8{154, 124, 255, 220});
    if (const ArkNodeHandle lbl = create_label(mod_id, root, message, 0.72f, 1);
        lbl != kInvalidNodeHandle) {
        set_anchor(lbl, 0.5f, 0.5f);
        set_position(lbl, w * 0.5f, h * 0.5f);
        set_color(lbl, Color3u8{246, 244, 255});
    }
    return root;
}

ArkNodeHandle CocosBridge::create_labeled_button_visual(std::string_view mod_id,
                                                        ArkNodeHandle parent,
                                                        std::string_view bg_tex,
                                                        std::string_view label,
                                                        float x, float y, float w, float h, int z) {
    const ArkNodeHandle btn = create_sprite(mod_id, parent, bg_tex, z);
    if (btn == kInvalidNodeHandle) return kInvalidNodeHandle;
    set_position(btn, x, y);
    size_sprite(btn, w, h);
    if (!label.empty()) {
        const auto tex_sz = get_content_size(btn);
        const auto sc = get_scale(btn);
        const float lw = (tex_sz && tex_sz->x > 0.5f) ? tex_sz->x : w;
        const float lh = (tex_sz && tex_sz->y > 0.5f) ? tex_sz->y : h;
        const float inv_sx = (sc && std::fabs(sc->x) > 0.01f) ? (1.0f / sc->x) : 1.0f;
        const float inv_sy = (sc && std::fabs(sc->y) > 0.01f) ? (1.0f / sc->y) : 1.0f;
        if (const ArkNodeHandle txt = create_label(mod_id, btn, label, 1.0f, 1); txt != kInvalidNodeHandle) {
            set_position(txt, lw * 0.5f, lh * 0.5f);
            set_scale(txt, 0.85f * inv_sx, 0.85f * inv_sy);
        }
    }
    return btn;
}

void* CocosBridge::current_init_scene() noexcept {
    return current_init_scene_slot();
}

void CocosBridge::set_current_init_scene(void* scene) noexcept {
    current_init_scene_slot() = scene;
}

std::string CocosBridge::make_texture_key(std::string_view mod_id, std::string_view path) {
    std::string norm(path);
    std::replace(norm.begin(), norm.end(), '\\', '/');
    while (!norm.empty() && norm.front() == '/') norm.erase(norm.begin());
    std::string key;
    key.reserve(mod_id.size() + 1 + norm.size());
    key.append(mod_id);
    key.push_back('\n');
    key.append(norm);
    return key;
}

uint64_t CocosBridge::estimate_texture_bytes(float width, float height, std::string_view path) noexcept {
    if (std::isfinite(width) && std::isfinite(height) && width >= 1.0f && height >= 1.0f) {
        const uint64_t w = static_cast<uint64_t>(std::min<double>(std::ceil(static_cast<double>(width)), 8192.0));
        const uint64_t h = static_cast<uint64_t>(std::min<double>(std::ceil(static_cast<double>(height)), 8192.0));
        return std::max<uint64_t>(4096ull, w * h * 4ull);
    }
    // Lightweight PNG IHDR dimension probe when a real host file path is supplied.
    if (!path.empty()) {
        std::error_code ec;
        const std::filesystem::path p = core::path_from_utf8(path);
        if (std::filesystem::is_regular_file(p, ec)) {
            std::ifstream ifs(p, std::ios::binary);
            uint8_t hdr[24]{};
            if (ifs.read(reinterpret_cast<char*>(hdr), sizeof(hdr)) &&
                hdr[0] == 0x89 && hdr[1] == 'P' && hdr[2] == 'N' && hdr[3] == 'G' &&
                hdr[12] == 'I' && hdr[13] == 'H' && hdr[14] == 'D' && hdr[15] == 'R') {
                const uint32_t w = (uint32_t(hdr[16]) << 24) | (uint32_t(hdr[17]) << 16) |
                                   (uint32_t(hdr[18]) << 8) | uint32_t(hdr[19]);
                const uint32_t h = (uint32_t(hdr[20]) << 24) | (uint32_t(hdr[21]) << 16) |
                                   (uint32_t(hdr[22]) << 8) | uint32_t(hdr[23]);
                if (w > 0 && h > 0 && w <= 8192 && h <= 8192) {
                    return std::max<uint64_t>(4096ull, uint64_t(w) * uint64_t(h) * 4ull);
                }
            }
        }
    }
    return 64ull * 64ull * 4ull; // Safe 16 KiB RGBA8888 fallback when dimensions are unavailable
}

std::string CocosBridge::acquire_texture_ref_locked(std::string_view mod_id,
                                                    std::string_view path,
                                                    uint64_t estimated_bytes,
                                                    bool is_atlas,
                                                    bool add_ref,
                                                    bool& out_need_purge) {
    if (path.empty()) return {};
    const std::string key = make_texture_key(mod_id, path);
    auto& entry = tracked_textures_[key];
    if (entry.path.empty()) {
        entry.mod_id = std::string(mod_id);
        entry.path = std::string(path);
    }
    if (estimated_bytes > entry.estimated_bytes) {
        entry.estimated_bytes = estimated_bytes;
    }
    if (is_atlas) entry.is_atlas = true;
    if (add_ref) ++entry.active_refs;
    entry.last_use_seq = ++texture_use_seq_;
    if (enforce_texture_budget_locked() > 0) {
        out_need_purge = true;
    }
    return key;
}

void CocosBridge::release_texture_ref_locked(const std::string& texture_key) {
    if (texture_key.empty()) return;
    if (auto it = tracked_textures_.find(texture_key); it != tracked_textures_.end()) {
        if (it->second.active_refs > 0) --it->second.active_refs;
        it->second.last_use_seq = ++texture_use_seq_;
    }
}

uint32_t CocosBridge::enforce_texture_budget_locked() {
    if (texture_budget_bytes_ == 0) return 0;
    uint64_t total = 0;
    for (const auto& [_, e] : tracked_textures_) total += e.estimated_bytes;
    uint32_t evicted = 0;
    while (total > texture_budget_bytes_) {
        auto victim = tracked_textures_.end();
        for (auto it = tracked_textures_.begin(); it != tracked_textures_.end(); ++it) {
            if (it->second.active_refs != 0) continue;
            if (victim == tracked_textures_.end()) {
                victim = it;
            } else if (victim->second.is_atlas != it->second.is_atlas) {
                // Evict non-atlas textures before atlases when both are unreferenced.
                if (!it->second.is_atlas) victim = it;
            } else if (it->second.last_use_seq < victim->second.last_use_seq) {
                victim = it;
            }
        }
        if (victim == tracked_textures_.end()) break;
        total = (total > victim->second.estimated_bytes) ? (total - victim->second.estimated_bytes) : 0;
        tracked_textures_.erase(victim);
        ++texture_evictions_;
        ++evicted;
    }
    if (evicted > 0) ++texture_gc_runs_;
    return evicted;
}

uint32_t CocosBridge::reclaim_unused_textures_locked(bool include_atlases) {
    uint32_t evicted = 0;
    for (auto it = tracked_textures_.begin(); it != tracked_textures_.end();) {
        if (it->second.active_refs == 0 && (include_atlases || !it->second.is_atlas)) {
            it = tracked_textures_.erase(it);
            ++texture_evictions_;
            ++evicted;
        } else {
            ++it;
        }
    }
    return evicted;
}

TextureMemorySummary CocosBridge::get_texture_memory_stats(std::string_view mod_id) const {
    std::lock_guard lock(mutex_);
    TextureMemorySummary out{};
    out.budget_bytes = texture_budget_bytes_;
    out.evictions = texture_evictions_;
    out.gc_runs = texture_gc_runs_;
    std::unordered_map<std::string, ModTextureMemoryStats> by_mod;
    for (const auto& [_, e] : tracked_textures_) {
        if (!mod_id.empty() && e.mod_id != mod_id) continue;
        out.total_bytes += e.estimated_bytes;
        ++out.texture_count;
        if (e.is_atlas) ++out.atlas_count;
        if (e.active_refs > 0) ++out.active_ref_textures;
        auto& ms = by_mod[e.mod_id];
        if (ms.mod_id.empty()) ms.mod_id = e.mod_id;
        ms.estimated_bytes += e.estimated_bytes;
        ++ms.texture_count;
        if (e.is_atlas) ++ms.atlas_count;
        if (e.active_refs > 0) ++ms.active_ref_textures;
    }
    out.per_mod.reserve(by_mod.size());
    for (auto& [_, ms] : by_mod) out.per_mod.push_back(std::move(ms));
    std::sort(out.per_mod.begin(), out.per_mod.end(),
              [](const ModTextureMemoryStats& a, const ModTextureMemoryStats& b) {
                  if (a.estimated_bytes != b.estimated_bytes) return a.estimated_bytes > b.estimated_bytes;
                  return a.mod_id < b.mod_id;
              });
    return out;
}

bool CocosBridge::set_texture_memory_budget_bytes(uint64_t budget_bytes) {
    constexpr uint64_t kMinBudget = 256ull * 1024ull;           // 256 KiB floor
    constexpr uint64_t kMaxBudget = 1024ull * 1024ull * 1024ull; // 1 GiB ceiling
    if (budget_bytes < kMinBudget || budget_bytes > kMaxBudget) return false;
    bool need_purge = false;
    std::function<bool()> purge_cb;
    {
        std::lock_guard lock(mutex_);
        texture_budget_bytes_ = budget_bytes;
        if (enforce_texture_budget_locked() > 0) {
            need_purge = true;
            purge_cb = texture_purge_cb_;
        }
    }
    if (need_purge && purge_cb) (void)purge_cb();
    return true;
}

uint32_t CocosBridge::purge_unused_textures() {
    uint32_t evicted = 0;
    std::function<bool()> purge_cb;
    {
        std::lock_guard lock(mutex_);
        evicted = reclaim_unused_textures_locked(/*include_atlases=*/true);
        ++texture_gc_runs_;
        purge_cb = texture_purge_cb_;
    }
    if (purge_cb) (void)purge_cb();
    return evicted;
}

void CocosBridge::set_texture_purge_callback(std::function<bool()> cb) {
    std::lock_guard lock(mutex_);
    texture_purge_cb_ = std::move(cb);
}

void* ui_current_init_scene() noexcept {
    return CocosBridge::current_init_scene();
}

void ui_set_current_init_scene(void* scene) noexcept {
    CocosBridge::set_current_init_scene(scene);
}

} // namespace ark::runtime
