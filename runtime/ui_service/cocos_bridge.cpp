#include "ui_service/cocos_bridge.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <unordered_set>

#include "ark/core/fs_utf8.hpp"
#include "ark/core/json.hpp"
#include "ark/core/shadow_vtable_manager.hpp"
#include "cocos312/game_string.hpp"
#include "game/views.hpp"

namespace ark::runtime {

namespace {
class NativeClickRegistry {
public:
    static NativeClickRegistry& instance() {
        static NativeClickRegistry reg;
        return reg;
    }

    uint64_t add(std::function<void()> cb) {
        std::lock_guard lock(mu_);
        const uint64_t id = next_id_++;
        cbs_.emplace(id, std::move(cb));
        return id;
    }

    void remove(uint64_t id) {
        if (id == 0) return;
        std::lock_guard lock(mu_);
        cbs_.erase(id);
    }

    static void dispatch(uint64_t id) {
        std::function<void()> fn;
        {
            auto& reg = instance();
            std::lock_guard lock(reg.mu_);
            auto it = reg.cbs_.find(id);
            if (it == reg.cbs_.end()) return;
            fn = it->second;
        }
        if (fn) fn();
    }

private:
    std::mutex mu_;
    uint64_t next_id_ = 1;
    std::unordered_map<uint64_t, std::function<void()>> cbs_;
};

constexpr ArkNodeHandle make_handle(uint32_t gen, uint32_t idx) noexcept {
    return (static_cast<uint64_t>(gen) << 32) | static_cast<uint64_t>(idx + 1u);
}

constexpr uint32_t handle_gen(ArkNodeHandle h) noexcept {
    return static_cast<uint32_t>(h >> 32);
}


} // namespace

CocosBridge::CocosBridge(std::unique_ptr<INodeOps> ops, core::ILogger* logger)
    : ops_(std::move(ops)), logger_(logger) {}

CocosBridge::~CocosBridge() {
    for (auto& slot : slots_) {
        if (slot.alive) {
            if (slot.native_click_id != 0) {
                NativeClickRegistry::instance().remove(slot.native_click_id);
                slot.native_click_id = 0;
            }
            if (slot.retained && ops_) ops_->release_ref(slot.native_ptr);
        }
    }
}

ArkNodeHandle CocosBridge::alloc_handle_locked(void* native_ptr,
                                               void* owner_scene,
                                               bool owned_by_mod,
                                               std::string_view mod_id,
                                               ArkNodeHandle parent_handle,
                                               bool persistent) {
    if (!native_ptr) return kInvalidNodeHandle;
    if (!persistent && parent_handle != kInvalidNodeHandle) {
        if (const auto* ps = resolve_slot_locked(parent_handle); ps && ps->persistent) {
            persistent = true;
        }
    }
    if (persistent) {
        owner_scene = nullptr;
    }
    // The stock parent may remove a Mod node before its scene exit or Mod teardown.
    const bool retained = owned_by_mod && ops_ && ops_->retain_ref(native_ptr);
    for (uint32_t i = 0; i < slots_.size(); ++i) {
        if (!slots_[i].alive) {
            slots_[i].alive = true;
            slots_[i].owned_by_mod = owned_by_mod;
            slots_[i].retained = retained;
            slots_[i].persistent = persistent;
            slots_[i].native_ptr = native_ptr;
            slots_[i].owner_scene = owner_scene;
            slots_[i].parent_handle = parent_handle;
            slots_[i].owner_mod_id = std::string(mod_id);
            slots_[i].click_owner_mod_id.clear();
            slots_[i].texture_key.clear();
            slots_[i].native_click_id = 0;
            slots_[i].is_draw_node = false;
            if (on_node_wrapped_) on_node_wrapped_(native_ptr);
            return make_handle(slots_[i].generation, i);
        }
    }
    Slot s;
    s.generation = 1;
    s.alive = true;
    s.owned_by_mod = owned_by_mod;
    s.retained = retained;
    s.persistent = persistent;
    s.native_ptr = native_ptr;
    s.owner_scene = owner_scene;
    s.parent_handle = parent_handle;
    s.owner_mod_id = std::string(mod_id);
    s.native_click_id = 0;
    s.is_draw_node = false;
    const uint32_t idx = static_cast<uint32_t>(slots_.size());
    slots_.push_back(std::move(s));
    if (on_node_wrapped_) on_node_wrapped_(native_ptr);
    return make_handle(1, idx);
}

CocosBridge::Slot* CocosBridge::resolve_slot_locked(ArkNodeHandle h) {
    if (h == kInvalidNodeHandle) return nullptr;
    const uint32_t raw_idx = static_cast<uint32_t>(h & 0xFFFFFFFFull);
    if (raw_idx == 0) return nullptr;
    const uint32_t idx = raw_idx - 1u;
    if (idx >= slots_.size()) return nullptr;
    Slot& s = slots_[idx];
    if (!s.alive || s.generation != handle_gen(h) || !s.native_ptr) return nullptr;
    return &s;
}

const CocosBridge::Slot* CocosBridge::resolve_slot_locked(ArkNodeHandle h) const {
    if (h == kInvalidNodeHandle) return nullptr;
    const uint32_t raw_idx = static_cast<uint32_t>(h & 0xFFFFFFFFull);
    if (raw_idx == 0) return nullptr;
    const uint32_t idx = raw_idx - 1u;
    if (idx >= slots_.size()) return nullptr;
    const Slot& s = slots_[idx];
    if (!s.alive || s.generation != handle_gen(h) || !s.native_ptr) return nullptr;
    return &s;
}

ArkNodeHandle CocosBridge::register_scene_root(void* scene_ptr, std::string_view /*scene_name*/) {
    std::lock_guard lock(mutex_);
    return alloc_handle_locked(scene_ptr, scene_ptr, false, "");
}

ArkNodeHandle CocosBridge::wrap_borrowed_node(void* native_ptr, void* owner_scene) {
    if (!native_ptr || !owner_scene) return kInvalidNodeHandle;
    std::lock_guard lock(mutex_);
    for (uint32_t i = 0; i < slots_.size(); ++i) {
        const auto& s = slots_[i];
        if (s.alive && s.native_ptr == native_ptr && s.owner_scene == owner_scene) {
            return make_handle(s.generation, i);
        }
    }
    return alloc_handle_locked(native_ptr, owner_scene, false, "");
}

ArkNodeHandle CocosBridge::wrap_mod_node(std::string_view mod_id,
                                         void* native_ptr,
                                         void* owner_scene,
                                         ArkNodeHandle parent_handle) {
    if (!native_ptr) return kInvalidNodeHandle;
    ArkNodeHandle h = kInvalidNodeHandle;
    {
        std::lock_guard lock(mutex_);
        bool parent_persistent = false;
        if (parent_handle != kInvalidNodeHandle) {
            if (const auto* ps = resolve_slot_locked(parent_handle); ps && ps->persistent) {
                parent_persistent = true;
            }
        }
        if (!owner_scene && !parent_persistent) return kInvalidNodeHandle;
        h = alloc_handle_locked(native_ptr, owner_scene, true, mod_id, parent_handle, parent_persistent);
    }
    if (parent_handle != kInvalidNodeHandle) {
        notify_children_changed(parent_handle);
    }
    return h;
}

bool CocosBridge::attach_widget_click(std::string_view mod_id,
                                      ArkNodeHandle widget_handle,
                                      std::function<void()> on_click) {
    if (!ops_ || !on_click) return false;
    void* raw = nullptr;
    uint64_t prev_cb_id = 0;
    {
        std::lock_guard lock(mutex_);
        auto* s = resolve_slot_locked(widget_handle);
        if (!s) return false;
        raw = s->native_ptr;
        prev_cb_id = s->native_click_id;
    }
    const uint64_t cb_id = NativeClickRegistry::instance().add(std::move(on_click));
    if (!ops_->set_ui_button_click_callback(raw, cb_id, &NativeClickRegistry::dispatch)) {
        NativeClickRegistry::instance().remove(cb_id);
        return false;
    }
    if (prev_cb_id != 0) {
        NativeClickRegistry::instance().remove(prev_cb_id);
    }
    std::lock_guard lock(mutex_);
    if (auto* s = resolve_slot_locked(widget_handle)) {
        s->native_click_id = cb_id;
        s->click_owner_mod_id = std::string(mod_id);
    }
    return true;
}

ArkNodeHandle CocosBridge::find_child(ArkNodeHandle parent, std::string_view name) {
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

    void* child = ops_->get_child_by_name(parent_ptr, name);
    if (!child) return kInvalidNodeHandle;

    std::lock_guard lock(mutex_);
    for (uint32_t i = 0; i < slots_.size(); ++i) {
        const auto& existing = slots_[i];
        if (existing.alive && existing.native_ptr == child && existing.owner_scene == scene_ptr) {
            return make_handle(existing.generation, i);
        }
    }
    return alloc_handle_locked(child, scene_ptr, false, "", parent);
}

std::vector<ArkNodeHandle> CocosBridge::get_children(ArkNodeHandle parent) {
    std::vector<ArkNodeHandle> out;
    if (!ops_) return out;
    void* parent_ptr = nullptr;
    void* scene_ptr = nullptr;
    {
        std::lock_guard lock(mutex_);
        auto* s = resolve_slot_locked(parent);
        if (!s) return out;
        parent_ptr = s->native_ptr;
        scene_ptr = s->owner_scene;
    }
    auto children = ops_->get_children(parent_ptr);
    out.reserve(children.size());
    for (void* c : children) {
        if (c) out.push_back(wrap_borrowed_node(c, scene_ptr));
    }
    return out;
}

ArkNodeHandle CocosBridge::create_sprite(std::string_view mod_id,
                                         ArkNodeHandle parent,
                                         std::string_view texture_path,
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

    void* sp = nullptr;
    std::string tracked_path(texture_path);
    uint64_t est_bytes = 0;
    bool is_atlas_tex = false;
    if (const auto atlas_frame = find_sprite_frame(texture_path, mod_id)) {
        sp = ops_->create_sprite(atlas_frame->virtual_texture);
        if (sp) {
            (void)ops_->apply_sprite_atlas_frame(sp, *atlas_frame);
            tracked_path = atlas_frame->virtual_texture;
            est_bytes = estimate_texture_bytes(atlas_frame->atlas_width, atlas_frame->atlas_height, tracked_path);
            is_atlas_tex = true;
        }
    }
    if (!sp) {
        sp = ops_->create_sprite(texture_path);
    }
    if (!sp) return kInvalidNodeHandle;
    if (!is_atlas_tex) {
        const Vec2f sz = ops_->get_content_size(sp);
        est_bytes = estimate_texture_bytes(sz.x, sz.y, tracked_path);
    }
    ops_->add_child(parent_ptr, sp, z_order);
    const uint16_t pmask = ops_->get_camera_mask(parent_ptr);
    if (pmask != 0 && pmask != 1) {
        ops_->set_camera_mask(sp, pmask, true);
    }

    ArkNodeHandle h = kInvalidNodeHandle;
    bool need_purge = false;
    std::function<bool()> purge_cb;
    {
        std::lock_guard lock(mutex_);
        h = alloc_handle_locked(sp, scene_ptr, true, mod_id, parent);
        if (auto* s = resolve_slot_locked(h); s && !tracked_path.empty()) {
            s->texture_key = acquire_texture_ref_locked(mod_id, tracked_path, est_bytes, is_atlas_tex,
                                                        /*add_ref=*/true, need_purge);
        }
        if (need_purge) purge_cb = texture_purge_cb_;
    }
    if (need_purge && purge_cb) (void)purge_cb();
    notify_children_changed(parent);
    return h;
}


ArkNodeHandle CocosBridge::create_native_button(std::string_view mod_id,
                                                ArkNodeHandle parent,
                                                std::string_view normal_tex,
                                                std::string_view pressed_tex,
                                                int z_order,
                                                std::function<void()> on_click) {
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

    void* btn = ops_->create_ui_button(normal_tex, pressed_tex);
    if (!btn) return kInvalidNodeHandle;

    uint64_t cb_id = 0;
    if (on_click) {
        cb_id = NativeClickRegistry::instance().add([this, cb = std::move(on_click)]() {
            play_ui_sfx(bindings::AudioConstants::kDefaultClickSfxId);
            cb();
        });
        if (!ops_->set_ui_button_click_callback(btn, cb_id, &NativeClickRegistry::dispatch)) {
            NativeClickRegistry::instance().remove(cb_id);
            cb_id = 0;
        }
    }

    ops_->add_child(parent_ptr, btn, z_order);

    ArkNodeHandle h = kInvalidNodeHandle;
    {
        std::lock_guard lock(mutex_);
        h = alloc_handle_locked(btn, scene_ptr, true, mod_id, parent);
        if (auto* s = resolve_slot_locked(h)) {
            s->native_click_id = cb_id;
        }
    }
    notify_children_changed(parent);
    return h;
}


ArkNodeHandle CocosBridge::create_custom_bar(std::string_view mod_id,
                                             ArkNodeHandle parent,
                                             std::string_view bg_texture,
                                             std::string_view fill_texture,
                                             float width,
                                             float height,
                                             bool horizontal,
                                             int z_order) {
    ArkNodeHandle root = create_sprite(mod_id, parent, bg_texture, z_order);
    if (root == kInvalidNodeHandle) return kInvalidNodeHandle;
    set_content_size(root, width, height);

    ArkNodeHandle fill = create_sprite(mod_id, root, fill_texture, 1);
    if (fill == kInvalidNodeHandle) {
        remove_node(root);
        return kInvalidNodeHandle;
    }
    set_content_size(fill, width, height);
    if (horizontal) {
        set_anchor(fill, 0.0f, 0.5f);
        set_position(fill, 0.0f, height * 0.5f);
    } else {
        set_anchor(fill, 0.5f, 0.0f);
        set_position(fill, width * 0.5f, 0.0f);
    }

    {
        std::lock_guard lock(mutex_);
        bars_.insert_or_assign(root, CustomBarInfo{root, fill, 1.0f, 1.0f, horizontal, 1.0f});
    }
    set_bar_progress(root, 0.0f);
    return root;
}

bool CocosBridge::set_bar_progress(ArkNodeHandle bar_root, float progress_0_to_1) {
    const float clamped = std::clamp(progress_0_to_1, 0.0f, 1.0f);
    ArkNodeHandle fill = kInvalidNodeHandle;
    bool horiz = true;
    float bx = 1.0f, by = 1.0f;
    {
        std::lock_guard lock(mutex_);
        if (!resolve_slot_locked(bar_root)) return false;
        auto it = bars_.find(bar_root);
        if (it == bars_.end()) return false;
        it->second.progress = clamped;
        fill = it->second.fill;
        horiz = it->second.horizontal;
        bx = it->second.base_fill_scale_x;
        by = it->second.base_fill_scale_y;
    }
    return set_scale(fill, horiz ? bx * clamped : bx, horiz ? by : by * clamped);
}

std::optional<float> CocosBridge::get_bar_progress(ArkNodeHandle bar_root) const {
    std::lock_guard lock(mutex_);
    if (!resolve_slot_locked(bar_root)) return std::nullopt;
    auto it = bars_.find(bar_root);
    if (it == bars_.end()) return std::nullopt;
    return it->second.progress;
}

bool CocosBridge::is_valid(ArkNodeHandle h) const {
    std::lock_guard lock(mutex_);
    return resolve_slot_locked(h) != nullptr;
}

bool CocosBridge::remove_node(ArkNodeHandle h) {
    return retire_node_tree(h, true);
}

bool CocosBridge::invalidate_node_tree(ArkNodeHandle h) {
    return retire_node_tree(h, false);
}

bool CocosBridge::retire_node_tree(ArkNodeHandle h, bool detach_native) {
    if (!ops_) return false;
    void* ptr = nullptr;
    ArkNodeHandle former_parent = kInvalidNodeHandle;
    {
        std::lock_guard lock(mutex_);
        auto* s = resolve_slot_locked(h);
        if (!s) return false;
        ptr = s->native_ptr;
        former_parent = s->parent_handle;
    }

    // Collect EVERY native descendant BEFORE Cocos removeFromParent() releases the subtree!
    std::unordered_set<void*> dead_ptrs;
    std::vector<void*> bfs;
    if (ptr) {
        dead_ptrs.insert(ptr);
        bfs.push_back(ptr);
    }
    for (size_t q = 0; q < bfs.size() && dead_ptrs.size() < 4096; ++q) {
        auto children = ops_->get_children(bfs[q]);
        for (void* c : children) {
            if (c && dead_ptrs.insert(c).second) {
                bfs.push_back(c);
            }
        }
    }

    std::vector<uint64_t> click_ids;
    std::vector<void*> to_release;
    std::vector<std::pair<ArkNodeHandle, void*>> invalidated_pairs;
    NodeInvalidatedCallback inv_cb;
    {
        std::lock_guard lock(mutex_);
        inv_cb = on_node_invalidated_;
        // Transitive closure of managed child handles via parent_handle (even if mock get_children is empty)
        std::unordered_set<ArkNodeHandle> dead_handles;
        dead_handles.insert(h);
        bool expanded = true;
        while (expanded) {
            expanded = false;
            for (uint32_t i = 0; i < slots_.size(); ++i) {
                const Slot& s = slots_[i];
                if (!s.alive) continue;
                const ArkNodeHandle sh = make_handle(s.generation, i);
                if (dead_handles.count(sh) > 0) continue;
                if (dead_handles.count(s.parent_handle) > 0 ||
                    (s.native_ptr && dead_ptrs.count(s.native_ptr) > 0)) {
                    dead_handles.insert(sh);
                    if (s.native_ptr) dead_ptrs.insert(s.native_ptr);
                    expanded = true;
                }
            }
        }

        // Atomically invalidate `h` AND every descendant slot before touching Cocos memory
        for (uint32_t i = 0; i < slots_.size(); ++i) {
            Slot& s = slots_[i];
            if (!s.alive) continue;
            const ArkNodeHandle sh = make_handle(s.generation, i);
            if (dead_handles.count(sh) > 0 || (s.native_ptr && dead_ptrs.count(s.native_ptr) > 0)) {
                bars_.erase(sh);
                sliders_.erase(sh);
                persistent_overlays_.erase(
                    std::remove_if(persistent_overlays_.begin(), persistent_overlays_.end(),
                                   [sh](const PersistentOverlayEntry& e) { return e.handle == sh; }),
                    persistent_overlays_.end());
                if (s.native_click_id != 0) {
                    click_ids.push_back(s.native_click_id);
                    s.native_click_id = 0;
                }
                if (s.retained) to_release.push_back(s.native_ptr);
                if (!s.texture_key.empty()) {
                    release_texture_ref_locked(s.texture_key);
                    s.texture_key.clear();
                }
                invalidated_pairs.emplace_back(sh, s.native_ptr);
                s.alive = false;
                s.persistent = false;
                s.native_ptr = nullptr;
                s.owner_scene = nullptr;
                s.parent_handle = kInvalidNodeHandle;
                s.owner_mod_id.clear();
                s.click_owner_mod_id.clear();
                s.is_draw_node = false;
                ++s.generation;
            }
        }
    }

    for (uint64_t cid : click_ids) {
        NativeClickRegistry::instance().remove(cid);
    }
    if (ptr && detach_native) {
        ops_->remove_from_parent(ptr);
    }
    for (void* retained : to_release) ops_->release_ref(retained);
    if (inv_cb) {
        for (const auto& [dead_h, dead_raw] : invalidated_pairs) {
            inv_cb(dead_h, dead_raw);
        }
    }
    if (detach_native && former_parent != kInvalidNodeHandle) {
        notify_children_changed(former_parent);
    }
    return true;
}

void CocosBridge::invalidate_children_of(ArkNodeHandle parent) {
    if (!ops_) return;
    void* parent_ptr = nullptr;
    {
        std::lock_guard lock(mutex_);
        auto* s = resolve_slot_locked(parent);
        if (!s) return;
        parent_ptr = s->native_ptr;
    }
    if (!parent_ptr) return;
    std::vector<ArkNodeHandle> child_handles;
    const auto raw_children = ops_->get_children(parent_ptr);
    std::unordered_set<void*> raw_set(raw_children.begin(), raw_children.end());
    {
        std::lock_guard lock(mutex_);
        for (uint32_t i = 0; i < slots_.size(); ++i) {
            const Slot& s = slots_[i];
            if (!s.alive) continue;
            if (s.parent_handle == parent || (s.native_ptr && raw_set.count(s.native_ptr) > 0)) {
                child_handles.push_back(make_handle(s.generation, i));
            }
        }
    }
    for (ArkNodeHandle ch : child_handles) {
        (void)retire_node_tree(ch, false);
    }
}

void CocosBridge::invalidate_raw_node(void* raw_node) {
    if (!raw_node) return;
    std::vector<ArkNodeHandle> matches;
    {
        std::lock_guard lock(mutex_);
        for (uint32_t i = 0; i < slots_.size(); ++i) {
            const Slot& s = slots_[i];
            if (s.alive && s.native_ptr == raw_node) {
                matches.push_back(make_handle(s.generation, i));
            }
        }
    }
    for (ArkNodeHandle h : matches) {
        (void)retire_node_tree(h, false);
    }
}

void CocosBridge::on_native_node_destroyed(void* raw_node) {
    std::vector<ArkNodeHandle> handles;
    std::vector<uint64_t> click_ids;
    NodeInvalidatedCallback callback;
    {
        std::lock_guard lock(mutex_);
        callback = on_node_invalidated_;
        for (uint32_t i = 0; i < slots_.size(); ++i) {
            auto& slot = slots_[i];
            if (!slot.alive || slot.native_ptr != raw_node) continue;
            const auto handle = make_handle(slot.generation, i);
            handles.push_back(handle);
            if (slot.native_click_id) click_ids.push_back(slot.native_click_id);
            bars_.erase(handle);
            sliders_.erase(handle);
            std::erase_if(persistent_overlays_, [handle](const auto& entry) { return entry.handle == handle; });
            const auto next_generation = slot.generation + 1;
            slot = {};
            slot.generation = next_generation;
        }
    }
    for (const auto id : click_ids) NativeClickRegistry::instance().remove(id);
    if (callback) {
        for (auto handle : handles) callback(handle, raw_node);
    }
}

bool CocosBridge::update_parent_handle(ArkNodeHandle node, ArkNodeHandle new_parent) {
    ArkNodeHandle old_parent = kInvalidNodeHandle;
    {
        std::lock_guard lock(mutex_);
        auto* n = resolve_slot_locked(node);
        auto* p = resolve_slot_locked(new_parent);
        if (!n || !p) return false;
        old_parent = n->parent_handle;
        n->parent_handle = new_parent;
        if (p->owner_scene) n->owner_scene = p->owner_scene;
    }
    if (old_parent != kInvalidNodeHandle && old_parent != new_parent) {
        notify_children_changed(old_parent);
    }
    notify_children_changed(new_parent);
    return true;
}

void CocosBridge::set_children_changed_callback(ChildrenChangedCallback cb) {
    std::lock_guard lock(mutex_);
    on_children_changed_ = std::move(cb);
}

std::vector<void*> CocosBridge::live_nodes() const {
    std::lock_guard lock(mutex_);
    std::vector<void*> result;
    for (const auto& slot : slots_) {
        if (slot.alive && slot.native_ptr) result.push_back(slot.native_ptr);
    }
    return result;
}

void CocosBridge::set_node_wrapped_callback(std::function<void(void*)> cb) {
    std::lock_guard lock(mutex_);
    on_node_wrapped_ = std::move(cb);
}

void CocosBridge::set_node_invalidated_callback(NodeInvalidatedCallback cb) {
    std::lock_guard lock(mutex_);
    on_node_invalidated_ = std::move(cb);
}

void CocosBridge::notify_children_changed(ArkNodeHandle parent) {
    if (parent == kInvalidNodeHandle) return;
    ChildrenChangedCallback cb;
    {
        std::lock_guard lock(mutex_);
        cb = on_children_changed_;
    }
    if (cb) cb(parent);
}


size_t CocosBridge::cleanup_scene(void* scene_ptr, bool detach_from_parent) {
    if (!scene_ptr) return 0;
    std::vector<void*> to_detach;
    std::vector<void*> to_release;
    std::vector<uint64_t> click_ids;
    std::vector<std::pair<ArkNodeHandle, void*>> invalidated;
    NodeInvalidatedCallback inv_cb;
    bool released_any_tex = false;
    std::function<bool()> purge_cb;

    {
        std::lock_guard lock(mutex_);
        inv_cb = on_node_invalidated_;
        if (active_scene_ptr_ == scene_ptr) {
            active_scene_ptr_ = nullptr;
            active_scene_root_ = kInvalidNodeHandle;
        }
        for (auto& ov : persistent_overlays_) {
            if (ov.attached_scene == scene_ptr) {
                if (const auto* ps = resolve_slot_locked(ov.handle); ps && ps->native_ptr && detach_from_parent) {
                    to_detach.push_back(ps->native_ptr);
                }
                ov.attached_scene = nullptr;
            }
        }
        std::unordered_set<ArkNodeHandle> mod_handles;
        for (uint32_t i = 0; i < slots_.size(); ++i) {
            const Slot& s = slots_[i];
            if (s.alive && !s.persistent && s.owner_scene == scene_ptr && s.owned_by_mod) {
                mod_handles.insert(make_handle(s.generation, i));
            }
        }
        // Only detach top-level Mod nodes whose managed parent is NOT also being detached
        for (size_t i = slots_.size(); i > 0; --i) {
            Slot& s = slots_[i - 1];
            if (s.alive && !s.persistent && s.owner_scene == scene_ptr) {
                const ArkNodeHandle h = make_handle(s.generation, static_cast<uint32_t>(i - 1));
                bars_.erase(h);
                sliders_.erase(h);
                if (s.native_click_id != 0) {
                    click_ids.push_back(s.native_click_id);
                    s.native_click_id = 0;
                }
                if (detach_from_parent && s.owned_by_mod && s.native_ptr &&
                    mod_handles.count(s.parent_handle) == 0) {
                    to_detach.push_back(s.native_ptr);
                }
                if (s.retained) to_release.push_back(s.native_ptr);
                if (!s.texture_key.empty()) {
                    release_texture_ref_locked(s.texture_key);
                    s.texture_key.clear();
                    released_any_tex = true;
                }
                invalidated.emplace_back(h, s.native_ptr);
                s.alive = false;
                s.persistent = false;
                s.native_ptr = nullptr;
                s.owner_scene = nullptr;
                s.parent_handle = kInvalidNodeHandle;
                s.owner_mod_id.clear();
                s.click_owner_mod_id.clear();
                s.is_draw_node = false;
                ++s.generation;
            }
        }
        if (released_any_tex) {
            (void)reclaim_unused_textures_locked(/*include_atlases=*/true);
            ++texture_gc_runs_;
            purge_cb = texture_purge_cb_;
        }
    }

    for (uint64_t cid : click_ids) {
        NativeClickRegistry::instance().remove(cid);
    }

    if (inv_cb) {
        for (const auto& [handle, raw] : invalidated) inv_cb(handle, raw);
    }
    if (detach_from_parent && ops_) {
        for (void* ptr : to_detach) {
            ops_->remove_from_parent(ptr);
        }
    }
    for (void* retained : to_release) ops_->release_ref(retained);
    if (released_any_tex && purge_cb) (void)purge_cb();
    if (logger_ && !invalidated.empty()) {
        logger_->log(ARK_LOG_DEBUG, "CocosBridge",
                     "Scene cleanup detached " + std::to_string(to_detach.size()) +
                         " mod node(s), invalidated " + std::to_string(invalidated.size()) + " handle(s)");
    }
    return invalidated.size();
}


size_t CocosBridge::remove_nodes_for_mod(std::string_view mod_id) {
    if (mod_id.empty()) return 0;
    unregister_mod_spritesheets(mod_id);
    std::vector<void*> seed_ptrs;
    std::unordered_set<ArkNodeHandle> dead_handles;
    std::vector<uint64_t> borrowed_click_ids;
    {
        std::lock_guard lock(mutex_);
        for (uint32_t i = 0; i < slots_.size(); ++i) {
            Slot& s = slots_[i];
            if (s.alive && s.owned_by_mod && s.owner_mod_id == mod_id) {
                dead_handles.insert(make_handle(s.generation, i));
                if (s.native_ptr) seed_ptrs.push_back(s.native_ptr);
            } else if (s.alive && s.native_click_id != 0 &&
                       (s.click_owner_mod_id == mod_id || (!s.owned_by_mod && s.owner_mod_id == mod_id))) {
                borrowed_click_ids.push_back(s.native_click_id);
                s.native_click_id = 0;
                s.click_owner_mod_id.clear();
                if (!s.owned_by_mod) s.owner_mod_id.clear();
            }
        }
    }
    for (uint64_t cid : borrowed_click_ids) {
        NativeClickRegistry::instance().remove(cid);
    }

    std::unordered_set<void*> dead_ptrs(seed_ptrs.begin(), seed_ptrs.end());
    if (ops_) {
        std::vector<void*> bfs = seed_ptrs;
        for (size_t q = 0; q < bfs.size() && dead_ptrs.size() < 4096; ++q) {
            auto children = ops_->get_children(bfs[q]);
            for (void* c : children) {
                if (c && dead_ptrs.insert(c).second) {
                    bfs.push_back(c);
                }
            }
        }
    }

    std::vector<void*> to_detach;
    std::vector<void*> to_release;
    std::vector<uint64_t> click_ids;
    std::vector<std::pair<ArkNodeHandle, void*>> invalidated_pairs;
    std::unordered_set<ArkNodeHandle> affected_parents;
    NodeInvalidatedCallback inv_cb;
    size_t removed = 0;
    bool released_any_tex = false;
    std::function<bool()> purge_cb;

    {
        std::lock_guard lock(mutex_);
        inv_cb = on_node_invalidated_;
        bool expanded = true;
        while (expanded) {
            expanded = false;
            for (uint32_t i = 0; i < slots_.size(); ++i) {
                const Slot& s = slots_[i];
                if (!s.alive) continue;
                const ArkNodeHandle sh = make_handle(s.generation, i);
                if (dead_handles.count(sh) > 0) continue;
                if (dead_handles.count(s.parent_handle) > 0 ||
                    (s.native_ptr && dead_ptrs.count(s.native_ptr) > 0)) {
                    dead_handles.insert(sh);
                    if (s.native_ptr) dead_ptrs.insert(s.native_ptr);
                    expanded = true;
                }
            }
        }

        for (size_t i = slots_.size(); i > 0; --i) {
            Slot& s = slots_[i - 1];
            if (!s.alive) continue;
            const ArkNodeHandle h = make_handle(s.generation, static_cast<uint32_t>(i - 1));
            if (dead_handles.count(h) > 0 || (s.native_ptr && dead_ptrs.count(s.native_ptr) > 0)) {
                bars_.erase(h);
                sliders_.erase(h);
                if (s.native_click_id != 0) {
                    click_ids.push_back(s.native_click_id);
                    s.native_click_id = 0;
                }
                if (s.owned_by_mod && s.native_ptr && dead_handles.count(s.parent_handle) == 0) {
                    to_detach.push_back(s.native_ptr);
                    if (s.parent_handle != kInvalidNodeHandle) {
                        affected_parents.insert(s.parent_handle);
                    }
                }
                if (s.retained) to_release.push_back(s.native_ptr);
                if (!s.texture_key.empty()) {
                    release_texture_ref_locked(s.texture_key);
                    s.texture_key.clear();
                    released_any_tex = true;
                }
                invalidated_pairs.emplace_back(h, s.native_ptr);
                s.alive = false;
                s.persistent = false;
                s.native_ptr = nullptr;
                s.owner_scene = nullptr;
                s.parent_handle = kInvalidNodeHandle;
                s.owner_mod_id.clear();
                s.click_owner_mod_id.clear();
                s.is_draw_node = false;
                ++s.generation;
                ++removed;
            }
        }
        persistent_overlays_.erase(
            std::remove_if(persistent_overlays_.begin(), persistent_overlays_.end(),
                           [&](const PersistentOverlayEntry& e) {
                               return e.mod_id == mod_id || dead_handles.count(e.handle) > 0;
                           }),
            persistent_overlays_.end());
        // Reclaim all unreferenced textures belonging to the unloaded mod.
        for (auto it = tracked_textures_.begin(); it != tracked_textures_.end();) {
            if (it->second.mod_id == mod_id && it->second.active_refs == 0) {
                it = tracked_textures_.erase(it);
                ++texture_evictions_;
                released_any_tex = true;
            } else {
                ++it;
            }
        }
        if (released_any_tex) {
            ++texture_gc_runs_;
            purge_cb = texture_purge_cb_;
        }
    }

    for (uint64_t cid : click_ids) {
        NativeClickRegistry::instance().remove(cid);
    }

    if (ops_) {
        for (void* ptr : to_detach) {
            ops_->remove_from_parent(ptr);
        }
    }
    for (void* retained : to_release) ops_->release_ref(retained);
    if (released_any_tex && purge_cb) (void)purge_cb();
    if (inv_cb) {
        for (const auto& [dead_h, dead_raw] : invalidated_pairs) {
            inv_cb(dead_h, dead_raw);
        }
    }
    for (ArkNodeHandle ph : affected_parents) {
        notify_children_changed(ph);
    }
    return removed;
}

size_t CocosBridge::live_handle_count() const {
    std::lock_guard lock(mutex_);
    size_t count = 0;
    for (const auto& s : slots_) {
        if (s.alive) ++count;
    }
    return count;
}

} // namespace ark::runtime
