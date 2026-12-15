/**
 * Standalone Live-Art Extension — Sprite3D & Background/MainMenu Partner Attachment Runtime.
 */

#include "live_art_engine.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace ark_live_art_ext {
namespace {

using Sprite3DCreateFileFn = void* (*)(const void*);

} // namespace

void* StandaloneLiveArtExtension::create_sprite_3d_raw(std::string_view model_vfs_path) const {
    if (model_vfs_path.empty() || !sprite3d_create_file_addr_ ||
        !services_ || !services_->init_game_std_string || !services_->destroy_game_std_string) {
        return nullptr;
    }
    alignas(8) uint8_t raw_str[24]{};
    if (!services_->init_game_std_string(raw_str, model_vfs_path.data(), model_vfs_path.size())) {
        return nullptr;
    }
    void* res = reinterpret_cast<Sprite3DCreateFileFn>(sprite3d_create_file_addr_)(raw_str);
    (void)services_->destroy_game_std_string(raw_str);
    return res;
}

uint64_t StandaloneLiveArtExtension::bind_background_character(std::string_view mod_id, int32_t partner_id,
                                                               bool hide_static_art, const LiveArtSpec& spec) {
    if (mod_id.empty()) return 0;
    std::lock_guard lock(mutex_);
    const uint64_t id = next_handle_++;
    partner_bindings_.push_back({id, std::string(mod_id), partner_id, hide_static_art, spec});
    for (auto& sc : active_bg_scenes_) {
        sc.attached = false;
    }
    pending_bg_rebind_ = true;
    return id;
}

bool StandaloneLiveArtExtension::unbind_background_character(std::string_view mod_id, uint64_t binding_id) {
    if (binding_id == 0) return false;
    std::vector<LiveArtInstance> removed;
    bool erased = false;
    {
        std::lock_guard lock(mutex_);
        const size_t before = partner_bindings_.size();
        std::erase_if(partner_bindings_, [&](const PartnerArtBinding& b) {
            return b.binding_id == binding_id && (mod_id.empty() || b.owner_mod_id == mod_id);
        });
        erased = partner_bindings_.size() != before;
        if (erased) {
            for (auto it = instances_.begin(); it != instances_.end();) {
                if (it->partner_binding_id == binding_id) {
                    removed.push_back(std::move(*it));
                    it = instances_.erase(it);
                } else {
                    ++it;
                }
            }
            for (auto& sc : active_bg_scenes_) {
                sc.attached = false;
            }
            pending_bg_rebind_ = !partner_bindings_.empty();
        }
    }
    for (auto& inst : removed) destroy_instance_internal(inst);
    return erased;
}

void StandaloneLiveArtExtension::on_bg_char_initialized(void* bg_char, int32_t partner_id) {
    if (!bg_char) return;
    log(ARK_LOG_INFO, "BackgroundCharacter::initWithCharacter observed partner_id=" + std::to_string(partner_id));
    std::lock_guard lock(mutex_);
    if (bg_char_partner_ids_.size() > 128) bg_char_partner_ids_.clear();
    bg_char_partner_ids_[bg_char] = partner_id;
    if (pending_bg_chars_.size() > 32) pending_bg_chars_.clear();
    pending_bg_chars_[bg_char] = 0;
    for (auto& sc : active_bg_scenes_) {
        sc.attached = false;
    }
    pending_bg_rebind_ = true;
}

bool StandaloneLiveArtExtension::try_attach_bg_char_direct(std::string_view scene_name,
                                                           void* bg_char,
                                                           void* owner_scene,
                                                           int32_t fallback_partner_id,
                                                           bool allow_empty_children) {
    if (!ui_tree_ || !bg_char || !owner_scene || !ui_tree_->wrap_borrowed_node) {
        return false;
    }

    const uint64_t bg_h = ui_tree_->wrap_borrowed_node(bg_char, owner_scene);
    if (bg_h == kInvalidNodeHandle) return false;

    std::vector<uint64_t> existing_children;
    if (ui_tree_->get_handle_children) {
        const size_t n = ui_tree_->get_handle_children(bg_h, nullptr, 0);
        if (n > 0) {
            existing_children.resize(n);
            const size_t got = ui_tree_->get_handle_children(bg_h, existing_children.data(), existing_children.size());
            existing_children.resize(std::min(got, existing_children.size()));
        }
    }

    int32_t partner_id = fallback_partner_id;
    bool have_exact_partner = false;
    std::optional<PartnerArtBinding> matched;
    std::vector<LiveArtInstance> stale_for_bg;
    {
        std::lock_guard lock(mutex_);
        if (auto pit = bg_char_partner_ids_.find(bg_char); pit != bg_char_partner_ids_.end()) {
            partner_id = pit->second;
            have_exact_partner = true;
        }
        if (!allow_empty_children && bg_char_hook_installed_ && !have_exact_partner && existing_children.empty()) {
            return false;
        }
        for (const auto& b : partner_bindings_) {
            if (b.partner_id == partner_id) {
                matched = b;
                break;
            }
        }
        if (!matched) {
            for (const auto& b : partner_bindings_) {
                if (b.partner_id < 0) {
                    matched = b;
                    break;
                }
            }
        }
        for (auto it = instances_.begin(); it != instances_.end();) {
            if (it->bound_bg_char == bg_char && it->partner_binding_id != 0) {
                if (matched && it->partner_binding_id == matched->binding_id &&
                    ui_tree_->is_handle_valid && ui_tree_->is_handle_valid(it->root)) {
                    return true;
                }
                stale_for_bg.push_back(std::move(*it));
                it = instances_.erase(it);
            } else {
                ++it;
            }
        }
    }

    for (auto& old_inst : stale_for_bg) {
        destroy_instance_internal(old_inst);
    }
    if (!matched) return true;

    // Re-query existing children after destroying any previous live-art instance on this bg_char
    existing_children.clear();
    if (ui_tree_->get_handle_children) {
        const size_t n = ui_tree_->get_handle_children(bg_h, nullptr, 0);
        if (n > 0) {
            existing_children.resize(n);
            const size_t got = ui_tree_->get_handle_children(bg_h, existing_children.data(), existing_children.size());
            existing_children.resize(std::min(got, existing_children.size()));
        }
    }

    std::vector<uint64_t> hidden_children;
    if (matched->hide_static_art && ui_tree_->set_handle_visible) {
        for (uint64_t ch : existing_children) {
            if (ch == kInvalidNodeHandle) continue;
            (void)ui_tree_->set_handle_visible(ch, false);
            hidden_children.push_back(ch);
        }
    }

    const uint64_t art_h = spawn(matched->owner_mod_id, bg_h, matched->spec);
    if (art_h == 0) {
        log(ARK_LOG_WARN, "LiveArt spawn failed on BackgroundCharacter in " + std::string(scene_name));
        if (ui_tree_->set_handle_visible) {
            for (uint64_t ch : hidden_children) (void)ui_tree_->set_handle_visible(ch, true);
        }
        return false;
    }

    {
        std::lock_guard lock(mutex_);
        for (auto& inst : instances_) {
            if (inst.handle == art_h) {
                inst.partner_binding_id = matched->binding_id;
                inst.bound_bg_char = bg_char;
                inst.hidden_static_children = std::move(hidden_children);
                break;
            }
        }
    }
    log(ARK_LOG_INFO,
        "Attached LiveArt binding #" + std::to_string(matched->binding_id) +
            " to BackgroundCharacter in " + std::string(scene_name) +
            " (partner_id=" + std::to_string(partner_id) +
            ", exact=" + std::string(have_exact_partner ? "1" : "0") +
            ", hidden_static=" + std::to_string(existing_children.size()) +
            ", art_handle=" + std::to_string(art_h) + ")");
    return true;
}

namespace {

constexpr int32_t kMainMenuPartnerSpriteZ = 2147483647;       // 0x7fffffff (MainMenuScene::m_partnerSprite)
constexpr int32_t kMainMenuPartnerShadowZ = 2147483646;       // 0x7ffffffe (MainMenuScene::m_partnerShadow)
constexpr int32_t kMainMenuLiveArtZ       = 2147483645;       // 0x7ffffffd (same container layer!)

#if defined(__ANDROID__)
bool parse_partner_id_from_char_path(std::string_view path, int32_t& out_id) noexcept {
    if (path.size() < 6 || path.find("char/") == std::string_view::npos) return false;
    const size_t slash = path.rfind('/');
    if (slash == std::string_view::npos || slash + 1 >= path.size()) return false;
    const std::string_view tail = path.substr(slash + 1);
    if (tail.empty() || tail[0] < '0' || tail[0] > '9') return false;
    int32_t val = 0;
    size_t i = 0;
    while (i < tail.size() && tail[i] >= '0' && tail[i] <= '9') {
        val = val * 10 + static_cast<int32_t>(tail[i] - '0');
        if (val > 10000) return false;
        ++i;
    }
    out_id = val;
    return true;
}

bool read_libc_string_view_safe(const uint8_t* str_bytes, std::string& out) noexcept {
    // Android NDK arm64 libc++ std::string (24 bytes):
    // Short: byte[0] bit0 == 0 -> len = byte[0] >> 1 (<=22), data at bytes[1..1+len]
    // Long:  byte[0] bit0 == 1 -> uint64_t cap_flag, uint64_t size, const char* ptr
    const uint8_t tag = str_bytes[0];
    if ((tag & 1u) == 0u) {
        const size_t len = static_cast<size_t>(tag >> 1);
        if (len < 6 || len > 22) return false;
        const char* p = reinterpret_cast<const char*>(str_bytes + 1);
        for (size_t i = 0; i < len; ++i) {
            const unsigned char c = static_cast<unsigned char>(p[i]);
            if (c < 0x20 || c > 0x7E) return false;
        }
        out.assign(p, len);
        return true;
    }
    uint64_t cap = 0;
    uint64_t len = 0;
    const char* ptr = nullptr;
    std::memcpy(&cap, str_bytes + 0, sizeof(cap));
    std::memcpy(&len, str_bytes + 8, sizeof(len));
    std::memcpy(&ptr, str_bytes + 16, sizeof(ptr));
    const auto addr = reinterpret_cast<uintptr_t>(ptr);
    if (len < 6 || len > 128 || cap < len || addr < 0x10000u) return false;
    for (size_t i = 0; i < static_cast<size_t>(len); ++i) {
        const unsigned char c = static_cast<unsigned char>(ptr[i]);
        if (c < 0x20 || c > 0x7E) return false;
    }
    out.assign(ptr, static_cast<size_t>(len));
    return true;
}
#endif

bool detect_main_menu_partner_id(void* raw_scene,
                                 void* raw_main_sp,
                                 void* raw_shadow_sp,
                                 int32_t& out_id) noexcept {
#if defined(__ANDROID__)
    if (!raw_scene || !raw_main_sp || !raw_shadow_sp) return false;
    const auto* base = static_cast<const uint8_t*>(raw_scene);
    // In Arcaea 6.x and 7.x MainMenuScene, {m_partnerSprite, m_partnerShadow, std::string m_texPath}
    // are adjacent fields (at +0x340, +0x348, +0x350). Scan safely by matching the exact pointer pair.
    for (size_t off = 0x2c0; off <= 0x3e0; off += sizeof(void*)) {
        void* p0 = nullptr;
        void* p1 = nullptr;
        std::memcpy(&p0, base + off, sizeof(p0));
        std::memcpy(&p1, base + off + sizeof(void*), sizeof(p1));
        if (p0 == raw_main_sp && p1 == raw_shadow_sp) {
            std::string path;
            if (read_libc_string_view_safe(base + off + 2 * sizeof(void*), path) &&
                parse_partner_id_from_char_path(path, out_id)) {
                return true;
            }
        }
    }
#else
    (void)raw_scene;
    (void)raw_main_sp;
    (void)raw_shadow_sp;
    (void)out_id;
#endif
    return false;
}

} // namespace

bool StandaloneLiveArtExtension::find_main_menu_partner_target(void* raw_scene,
                                                               uint64_t scene_root,
                                                               void*& out_container,
                                                               uint64_t& out_container_h,
                                                               uint64_t& out_main_sprite_h,
                                                               uint64_t& out_shadow_sprite_h,
                                                               int32_t& out_partner_id,
                                                               bool& out_exact_partner) const {
    out_container = nullptr;
    out_container_h = kInvalidNodeHandle;
    out_main_sprite_h = kInvalidNodeHandle;
    out_shadow_sprite_h = kInvalidNodeHandle;
    out_exact_partner = false;

    if (!ui_tree_ || !raw_scene || scene_root == kInvalidNodeHandle ||
        !ui_tree_->get_handle_children || !ui_tree_->raw_node_of || !ui_tree_->inspect_node) {
        return false;
    }

    const size_t n_top = ui_tree_->get_handle_children(scene_root, nullptr, 0);
    if (n_top == 0 || n_top > 64) return false;
    std::vector<uint64_t> top_children(n_top);
    const size_t got_top = ui_tree_->get_handle_children(scene_root, top_children.data(), top_children.size());
    top_children.resize(std::min(got_top, top_children.size()));

    for (uint64_t ch : top_children) {
        if (ch == kInvalidNodeHandle) continue;
        const size_t n_sub = ui_tree_->get_handle_children(ch, nullptr, 0);
        if (n_sub == 0 || n_sub > 16) continue;
        std::vector<uint64_t> sub_children(n_sub);
        const size_t got_sub = ui_tree_->get_handle_children(ch, sub_children.data(), sub_children.size());
        sub_children.resize(std::min(got_sub, sub_children.size()));

        uint64_t main_h = kInvalidNodeHandle;
        uint64_t shadow_h = kInvalidNodeHandle;
        void* raw_main = nullptr;
        void* raw_shadow = nullptr;
        for (uint64_t sub : sub_children) {
            void* raw_sub = ui_tree_->raw_node_of(sub);
            if (!raw_sub) continue;
            ArkUiNodeInfo info{};
            if (!ui_tree_->inspect_node(raw_sub, &info)) continue;
            if (info.local_z == kMainMenuPartnerSpriteZ &&
                std::strstr(info.rtti_class, "Sprite") != nullptr) {
                main_h = sub;
                raw_main = raw_sub;
            } else if (info.local_z == kMainMenuPartnerShadowZ &&
                       std::strstr(info.rtti_class, "Sprite") != nullptr) {
                shadow_h = sub;
                raw_shadow = raw_sub;
            }
        }
        if (main_h != kInvalidNodeHandle && raw_main != nullptr) {
            out_container_h = ch;
            out_container = ui_tree_->raw_node_of(ch);
            out_main_sprite_h = main_h;
            out_shadow_sprite_h = shadow_h;
            int32_t detected_id = -1;
            if (detect_main_menu_partner_id(raw_scene, raw_main, raw_shadow, detected_id)) {
                out_partner_id = detected_id;
                out_exact_partner = true;
            }
            return out_container != nullptr;
        }
    }
    return false;
}

bool StandaloneLiveArtExtension::try_attach_main_menu_partner(std::string_view scene_name,
                                                              uint64_t scene_root,
                                                              void* raw_scene,
                                                              int32_t fallback_partner_id) {
    void* container = nullptr;
    uint64_t container_h = kInvalidNodeHandle;
    uint64_t main_sp_h = kInvalidNodeHandle;
    uint64_t shadow_sp_h = kInvalidNodeHandle;
    int32_t partner_id = fallback_partner_id;
    bool exact_partner = false;

    if (!find_main_menu_partner_target(raw_scene, scene_root, container, container_h,
                                       main_sp_h, shadow_sp_h, partner_id, exact_partner)) {
        return false;
    }

    void* raw_main_sp = ui_tree_->raw_node_of(main_sp_h);
    if (!raw_main_sp) return false;

    ArkUiNodeInfo sp_info{};
    if (!ui_tree_->inspect_node(raw_main_sp, &sp_info)) return false;

    std::optional<PartnerArtBinding> matched;
    std::vector<LiveArtInstance> stale;
    {
        std::lock_guard lock(mutex_);
        for (auto& sc : active_bg_scenes_) {
            if (sc.raw_scene == raw_scene) {
                sc.last_main_menu_sprite_raw = raw_main_sp;
                sc.watch_ticks = 0;
            }
        }
        for (const auto& b : partner_bindings_) {
            if (b.partner_id == partner_id) {
                matched = b;
                break;
            }
        }
        if (!matched) {
            for (const auto& b : partner_bindings_) {
                if (b.partner_id < 0) {
                    matched = b;
                    break;
                }
            }
        }
        for (auto it = instances_.begin(); it != instances_.end();) {
            if (it->bound_bg_char == container && it->partner_binding_id != 0) {
                if (matched && it->partner_binding_id == matched->binding_id &&
                    it->mirror_target_raw == raw_main_sp &&
                    ui_tree_->is_handle_valid && ui_tree_->is_handle_valid(it->root)) {
                    return true;
                }
                stale.push_back(std::move(*it));
                it = instances_.erase(it);
            } else {
                ++it;
            }
        }
    }

    for (auto& old_inst : stale) {
        destroy_instance_internal(old_inst);
    }
    if (!matched) {
        log(ARK_LOG_INFO,
            "MainMenuScene partner_id=" + std::to_string(partner_id) +
                " (exact=" + std::string(exact_partner ? "1" : "0") +
                ") has no matching LiveArt binding; keeping static art");
        return true;
    }

    std::vector<uint64_t> hidden_children;
    if (matched->hide_static_art && ui_tree_->set_handle_visible) {
        (void)ui_tree_->set_handle_visible(main_sp_h, false);
        hidden_children.push_back(main_sp_h);
        if (shadow_sp_h != kInvalidNodeHandle) {
            (void)ui_tree_->set_handle_visible(shadow_sp_h, false);
            hidden_children.push_back(shadow_sp_h);
        }
    }

    LiveArtSpec spawn_spec = matched->spec;
    spawn_spec.z_order = kMainMenuLiveArtZ;
    const uint64_t art_h = spawn(matched->owner_mod_id, container_h, spawn_spec);
    if (art_h == 0) {
        log(ARK_LOG_WARN, "LiveArt spawn failed on MainMenuScene partner container");
        if (ui_tree_->set_handle_visible) {
            for (uint64_t ch : hidden_children) (void)ui_tree_->set_handle_visible(ch, true);
        }
        return false;
    }

    // Match the exact rendered size of MainMenuScene's static partner sprite regardless of
    // Cocos2d-x 1080/ contentScaleFactor differences between char/1080/ and mod textures!
    float fit_sx = 1.0f;
    float fit_sy = 1.0f;
    float body_w = 0.0f;
    float body_h = 0.0f;
    uint64_t art_root_h = kInvalidNodeHandle;
    uint64_t measure_part_h = kInvalidNodeHandle;
    {
        std::lock_guard lock(mutex_);
        for (const auto& inst : instances_) {
            if (inst.handle != art_h) continue;
            art_root_h = inst.root;
            for (const auto& ps : inst.parts) {
                if (ps.spec.id == "body" && ps.handle != kInvalidNodeHandle) {
                    measure_part_h = ps.handle;
                    break;
                }
                if (measure_part_h == kInvalidNodeHandle && !ps.spec.texture.empty() && ps.handle != kInvalidNodeHandle) {
                    measure_part_h = ps.handle;
                }
            }
            break;
        }
    }
    if (measure_part_h != kInvalidNodeHandle) {
        if (void* raw_part = ui_tree_->raw_node_of(measure_part_h)) {
            ArkUiNodeInfo pinfo{};
            if (ui_tree_->inspect_node(raw_part, &pinfo) && pinfo.width > 1.0f && pinfo.height > 1.0f) {
                body_w = pinfo.width;
                body_h = pinfo.height;
                if (sp_info.width > 1.0f && sp_info.height > 1.0f) {
                    const float target_w = sp_info.width * (std::fabs(sp_info.scale_x) > 0.01f ? sp_info.scale_x : 1.0f);
                    const float target_h = sp_info.height * (std::fabs(sp_info.scale_y) > 0.01f ? sp_info.scale_y : 1.0f);
                    fit_sx = std::clamp(target_w / body_w, 0.25f, 4.0f);
                    fit_sy = std::clamp(target_h / body_h, 0.25f, 4.0f);
                }
            }
        }
    }

    const float sp_sx = std::fabs(sp_info.scale_x) > 0.01f ? sp_info.scale_x : 1.0f;
    const float sp_sy = std::fabs(sp_info.scale_y) > 0.01f ? sp_info.scale_y : 1.0f;
    const float cx = sp_info.x + (0.5f - sp_info.anchor_x) * sp_info.width * sp_sx;
    const float cy = sp_info.y + (0.5f - sp_info.anchor_y) * sp_info.height * sp_sy;

    if (art_root_h != kInvalidNodeHandle) {
        if (ui_tree_->set_handle_position) {
            (void)ui_tree_->set_handle_position(art_root_h,
                                                cx + matched->spec.x * fit_sx,
                                                cy + matched->spec.y * fit_sy);
        }
        if (ui_tree_->set_handle_scale) {
            (void)ui_tree_->set_handle_scale(art_root_h,
                                             matched->spec.scale_x * fit_sx,
                                             matched->spec.scale_y * fit_sy);
        }
        if (ui_tree_->set_handle_opacity) {
            (void)ui_tree_->set_handle_opacity(art_root_h, sp_info.opacity);
        }
    }

    {
        std::lock_guard lock(mutex_);
        for (auto& inst : instances_) {
            if (inst.handle == art_h) {
                inst.partner_binding_id = matched->binding_id;
                inst.bound_bg_char = container;
                inst.mirror_container_handle = container_h;
                inst.hidden_static_children = std::move(hidden_children);
                inst.mirror_target_handle = main_sp_h;
                inst.mirror_target_raw = raw_main_sp;
                inst.mirror_fit_sx = fit_sx;
                inst.mirror_fit_sy = fit_sy;
                inst.mirror_active = true;
                break;
            }
        }
    }

    log(ARK_LOG_INFO,
        "Attached LiveArt binding #" + std::to_string(matched->binding_id) +
            " to " + std::string(scene_name) + " partner container" +
            " (partner_id=" + std::to_string(partner_id) +
            ", exact=" + std::string(exact_partner ? "1" : "0") +
            ", fit=" + std::to_string(fit_sx) + "x" + std::to_string(fit_sy) +
            ", center=" + std::to_string(static_cast<int>(cx)) + "," + std::to_string(static_cast<int>(cy)) +
            ", sp=" + std::to_string(static_cast<int>(sp_info.width)) + "x" + std::to_string(static_cast<int>(sp_info.height)) +
            ", body=" + std::to_string(static_cast<int>(body_w)) + "x" + std::to_string(static_cast<int>(body_h)) +
            ", art_handle=" + std::to_string(art_h) + ")");
    return true;
}

bool StandaloneLiveArtExtension::try_attach_background_character(std::string_view scene_name,
                                                                 uint64_t scene_root,
                                                                 void* raw_scene,
                                                                 int32_t fallback_partner_id,
                                                                 bool allow_empty_children) {
    if (!ui_tree_ || !raw_scene || !ui_tree_->find_by_rtti || !ui_tree_->wrap_borrowed_node) {
        return false;
    }
    if (scene_root != kInvalidNodeHandle && ui_tree_->is_handle_valid && !ui_tree_->is_handle_valid(scene_root)) {
        return false;
    }

    void* bg_char = ui_tree_->find_by_rtti(raw_scene, "BackgroundCharacter", 14);
    if (!bg_char && ui_tree_->get_running_scene) {
        if (void* running = ui_tree_->get_running_scene(); running && running != raw_scene) {
            bg_char = ui_tree_->find_by_rtti(running, "BackgroundCharacter", 14);
        }
    }
    if (bg_char) {
        return try_attach_bg_char_direct(scene_name, bg_char, raw_scene, fallback_partner_id, allow_empty_children);
    }

    if (scene_name == "MainMenuScene") {
        return try_attach_main_menu_partner(scene_name, scene_root, raw_scene, fallback_partner_id);
    }
    return false;
}

void StandaloneLiveArtExtension::process_pending_background_attachments() {
    if (!ui_tree_) return;
    std::vector<ActiveBgScene> todo;
    std::vector<ActiveBgScene> watch_main_menus;
    std::vector<void*> direct_chars;
    bool check_running = false;
    bool has_bindings = false;
    {
        std::lock_guard lock(mutex_);
        has_bindings = !partner_bindings_.empty();
        if (!has_bindings) {
            pending_bg_rebind_ = false;
            return;
        }
        for (auto& sc : active_bg_scenes_) {
            if (!sc.attached) {
                if (pending_bg_rebind_ || ++sc.watch_ticks >= 6) {
                    sc.watch_ticks = 0;
                    todo.push_back(sc);
                }
            } else if (sc.scene_name == "MainMenuScene") {
                if (++sc.watch_ticks >= 15) {
                    sc.watch_ticks = 0;
                    watch_main_menus.push_back(sc);
                }
            }
        }
        for (auto it = pending_bg_chars_.begin(); it != pending_bg_chars_.end();) {
            if (it->second >= 90) {
                it = pending_bg_chars_.erase(it);
                continue;
            }
            ++it->second;
            direct_chars.push_back(it->first);
            ++it;
        }
        if (pending_bg_rebind_) {
            pending_bg_rebind_ = false;
            if (todo.empty()) check_running = true;
        }
    }

    const int32_t fallback_partner_id = (gameplay_ && gameplay_->get_selected_partner)
        ? gameplay_->get_selected_partner()
        : 0;

    // 1. Direct BackgroundCharacter pointers observed from hook_bg_char_init (works regardless of scene hierarchy!)
    void* running_scene = ui_tree_->get_running_scene ? ui_tree_->get_running_scene() : nullptr;
    for (void* bg_char : direct_chars) {
        void* owner = nullptr;
        if (ui_tree_->inspect_node) {
            // Walk parent chain up to top-most scene/root ancestor
            void* cur = bg_char;
            ArkUiNodeInfo info{};
            for (int depth = 0; depth < 16 && cur; ++depth) {
                if (!ui_tree_->inspect_node(cur, &info) || !info.parent_ptr) break;
                cur = info.parent_ptr;
            }
            if (cur != bg_char) owner = cur;
        }
        if (!owner) owner = running_scene;
        if (!owner) continue;
        if (try_attach_bg_char_direct("BgCharHook", bg_char, owner, fallback_partner_id, true)) {
            std::lock_guard lock(mutex_);
            pending_bg_chars_.erase(bg_char);
        }
    }

    // 2. Active scene search fallback
    for (const auto& sc : todo) {
        const bool ok = try_attach_background_character(
            sc.scene_name, sc.scene_root, sc.raw_scene, fallback_partner_id, true);
        if (ok) {
            std::lock_guard lock(mutex_);
            for (auto& live : active_bg_scenes_) {
                if (live.raw_scene == sc.raw_scene) live.attached = true;
            }
        }
    }

    // 3. Watch attached MainMenuScene for partner swaps (e.g. Tairitsu -> Hikari in PartnerSelectDialog)
    for (const auto& sc : watch_main_menus) {
        if (!ui_tree_->is_handle_valid || !ui_tree_->is_handle_valid(sc.scene_root)) continue;
        void* container = nullptr;
        uint64_t container_h = kInvalidNodeHandle;
        uint64_t main_sp_h = kInvalidNodeHandle;
        uint64_t shadow_sp_h = kInvalidNodeHandle;
        int32_t partner_id = fallback_partner_id;
        bool exact_partner = false;
        if (find_main_menu_partner_target(sc.raw_scene, sc.scene_root, container, container_h,
                                          main_sp_h, shadow_sp_h, partner_id, exact_partner)) {
            void* raw_sp = ui_tree_->raw_node_of ? ui_tree_->raw_node_of(main_sp_h) : nullptr;
            if (raw_sp && raw_sp != sc.last_main_menu_sprite_raw) {
                (void)try_attach_main_menu_partner(sc.scene_name, sc.scene_root, sc.raw_scene, fallback_partner_id);
            }
        }
    }

    if (check_running && running_scene && ui_tree_->wrap_borrowed_node) {
        const uint64_t rh = ui_tree_->wrap_borrowed_node(running_scene, running_scene);
        if (rh != kInvalidNodeHandle) {
            (void)try_attach_background_character("RunningScene", rh, running_scene, fallback_partner_id, true);
        }
    }
}

void StandaloneLiveArtExtension::on_scene_enter(std::string_view scene_name, uint64_t scene_root,
                                                int32_t current_partner_id) {
    if (!ui_tree_ || scene_root == kInvalidNodeHandle) return;
    if (scene_name != "MainMenuScene" && scene_name != "SongSelectScene" &&
        scene_name != "PartnerSelectDialog") {
        return;
    }

    void* raw_scene = ui_tree_->raw_node_of ? ui_tree_->raw_node_of(scene_root) : nullptr;
    if (!raw_scene) return;

    {
        std::lock_guard lock(mutex_);
        bool found = false;
        for (auto& sc : active_bg_scenes_) {
            if (sc.raw_scene == raw_scene) {
                sc.scene_name = std::string(scene_name);
                sc.scene_root = scene_root;
                sc.attached = false;
                found = true;
                break;
            }
        }
        if (!found) {
            active_bg_scenes_.push_back({std::string(scene_name), scene_root, raw_scene, false});
        }
    }

    bool has_bindings = false;
    {
        std::lock_guard lock(mutex_);
        has_bindings = !partner_bindings_.empty();
    }
    if (!has_bindings) return;

    if (try_attach_background_character(scene_name, scene_root, raw_scene, current_partner_id, true)) {
        std::lock_guard lock(mutex_);
        for (auto& sc : active_bg_scenes_) {
            if (sc.raw_scene == raw_scene) sc.attached = true;
        }
    } else {
        // Scene partner sprites may be built after onEnter (e.g. returning to MainMenuScene);
        // keep pending_bg_rebind_ active so process_pending_background_attachments() attaches cleanly.
        std::lock_guard lock(mutex_);
        pending_bg_rebind_ = true;
    }
}

void StandaloneLiveArtExtension::on_scene_exit(void* scene_ptr) {
    if (!scene_ptr) return;
    std::vector<LiveArtInstance> dead;
    {
        std::lock_guard lock(mutex_);
        std::erase_if(active_bg_scenes_, [scene_ptr](const ActiveBgScene& sc) {
            return sc.raw_scene == scene_ptr;
        });
        for (auto it = instances_.begin(); it != instances_.end();) {
            if (it->owner_scene == scene_ptr) {
                if (it->bound_bg_char) bg_char_partner_ids_.erase(it->bound_bg_char);
                dead.push_back(std::move(*it));
                it = instances_.erase(it);
            } else {
                ++it;
            }
        }
    }
    for (auto& d : dead) destroy_instance_internal(d);
}

} // namespace ark_live_art_ext
