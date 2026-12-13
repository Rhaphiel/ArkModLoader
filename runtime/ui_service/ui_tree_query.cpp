#include "ui_service/ui_tree_service.hpp"
#include "ui_service/ui_tree_internal.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>

#include "ark/core/shadow_vtable_manager.hpp"
#include "cocos312/game_string.hpp"
#include "cocos312/node_abi.hpp"

namespace ark::runtime {

using ui_tree_detail::copy_cstr;
using ui_tree_detail::icontains;
using ui_tree_detail::read_game_str;

namespace {

struct StackGameString {
    std::string owned;
    bindings::GameStdString gs{};
    explicit StackGameString(std::string_view sv)
        : owned(sv), gs(bindings::GameStdString::make_borrowed(owned)) {}
    const bindings::GameStdString* ptr() const noexcept { return &gs; }
};

uintptr_t read_vptr(const void* obj) noexcept {
    if (!obj) return 0;
    return reinterpret_cast<uintptr_t>(core::ShadowVTableManager::canonical_vtable(obj));
}

using DirectorInstFn      = void* (*)();
using RefFn               = void (*)(void*);
using CreateNoArgFn       = void* (*)();
using CreateStencilFn     = void* (*)(void*);
using WidgetCloneFn       = void* (*)(void*);
using CsLoaderCreateFn    = void* (*)(const void*);
using TextGetStringFn     = const bindings::GameStdString* (*)(void*);

} // namespace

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
    for (void* csb_root : ui_tree_detail::active_csb_roots()) {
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


} // namespace ark::runtime
