#include "ui_service/ui_tree_service.hpp"
#include "ui_service/ui_tree_internal.hpp"
#include "ui_service/layout_engine.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "cocos312/node_abi.hpp"

namespace ark::runtime {

using ui_tree_detail::icontains;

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
        (void)tag_if_found(tb, {"leftButton", "left_button", "backButton", "back_button", "left_actions", "leftActions", "left", "back"}, "ark:top-bar/left-actions");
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


} // namespace ark::runtime
