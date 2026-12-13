/**
 * Standalone Live-Art Extension — Flipbook, Alpha-Video & Layered Animation Runtime.
 */

#include "live_art_engine.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace ark_live_art_ext {
namespace {

constexpr float kTwoPi = 6.28318530717958647692f;
constexpr uint32_t kTransformRotation3D = 1u;

constexpr const char* kAlphaVideoSbsFsh = R"GLSL(
#ifdef GL_ES
precision mediump float;
#endif
varying vec4 v_fragmentColor;
varying vec2 v_texCoord;
void main() {
    vec2 rgbUv = vec2(v_texCoord.x * 0.5, v_texCoord.y);
    vec2 aUv   = vec2(0.5 + v_texCoord.x * 0.5, v_texCoord.y);
    vec3 rgb   = texture2D(CC_Texture0, rgbUv).rgb;
    float a    = texture2D(CC_Texture0, aUv).r;
    gl_FragColor = vec4(rgb * v_fragmentColor.rgb, a * v_fragmentColor.a);
}
)GLSL";

constexpr const char* kAlphaVideoTbFsh = R"GLSL(
#ifdef GL_ES
precision mediump float;
#endif
varying vec4 v_fragmentColor;
varying vec2 v_texCoord;
void main() {
    vec2 rgbUv = vec2(v_texCoord.x, v_texCoord.y * 0.5);
    vec2 aUv   = vec2(v_texCoord.x, 0.5 + v_texCoord.y * 0.5);
    vec3 rgb   = texture2D(CC_Texture0, rgbUv).rgb;
    float a    = texture2D(CC_Texture0, aUv).r;
    gl_FragColor = vec4(rgb * v_fragmentColor.rgb, a * v_fragmentColor.a);
}
)GLSL";

} // namespace

void StandaloneLiveArtExtension::ensure_alpha_video_shaders() {
    if (alpha_shaders_compiled_ || !gfx_ || !gfx_->compile_shader_source) return;
    (void)gfx_->compile_shader_source("ark:alpha_video_sbs", kAlphaVideoSbsFsh);
    (void)gfx_->compile_shader_source("ark:alpha_video_tb", kAlphaVideoTbFsh);
    alpha_shaders_compiled_ = true;
}

void StandaloneLiveArtExtension::destroy_instance_internal(LiveArtInstance& inst) {
    if (inst.external_instance && inst.external_driver.destroy) {
        inst.external_driver.destroy(inst.external_instance, inst.external_driver.user_data);
        inst.external_instance = nullptr;
    }
    if (ui_tree_ && ui_tree_->is_handle_valid && ui_tree_->set_handle_visible) {
        // For mirrored MainMenu partner containers, MainMenuScene::refreshCharacter() may have
        // already destroyed the old static sprite/shadow children while the scene is still alive.
        // Only restore visibility for handles that are STILL live children of mirror_container_handle!
        std::vector<uint64_t> live_container_children;
        bool filter_by_container = false;
        if (inst.mirror_active && ui_tree_->get_handle_children) {
            filter_by_container = true;
            if (inst.mirror_container_handle != kInvalidNodeHandle &&
                ui_tree_->is_handle_valid(inst.mirror_container_handle)) {
                uint64_t buf[32]{};
                const size_t n = ui_tree_->get_handle_children(inst.mirror_container_handle, buf, 32);
                live_container_children.assign(buf, buf + std::min<size_t>(n, 32));
            }
        }
        for (uint64_t ch : inst.hidden_static_children) {
            if (ch == kInvalidNodeHandle || !ui_tree_->is_handle_valid(ch)) continue;
            if (filter_by_container &&
                std::find(live_container_children.begin(), live_container_children.end(), ch) ==
                    live_container_children.end()) {
                continue;
            }
            (void)ui_tree_->set_handle_visible(ch, true);
        }
    }
    inst.hidden_static_children.clear();
    if (ui_tree_ && inst.root != kInvalidNodeHandle &&
        ui_tree_->is_handle_valid && ui_tree_->is_handle_valid(inst.root)) {
        if (ui_tree_->remove_handle_node) (void)ui_tree_->remove_handle_node(inst.root);
    }
    inst.root = kInvalidNodeHandle;
}

uint64_t StandaloneLiveArtExtension::spawn_simple_layered(std::string_view mod_id, uint64_t parent,
                                                          const ArkLiveArtSimpleSpawnSpec& simple) {
    LiveArtSpec spec{};
    spec.backend = LiveArtBackendKind::LayeredRig;
    spec.x = simple.x;
    spec.y = simple.y;
    spec.scale_x = simple.scale_x;
    spec.scale_y = simple.scale_y;
    spec.z_order = simple.z_order;
    if (simple.parts && simple.part_count > 0) {
        spec.parts.reserve(simple.part_count);
        for (size_t i = 0; i < simple.part_count; ++i) {
            LiveArtPartSpec p{};
            if (simple.parts[i].id) p.id = simple.parts[i].id;
            if (simple.parts[i].texture) p.texture = simple.parts[i].texture;
            p.breath_amp_y = simple.parts[i].breath_amp_y;
            spec.parts.push_back(std::move(p));
        }
    }
    if (simple.expressions && simple.expression_count > 0) {
        for (size_t i = 0; i < simple.expression_count; ++i) {
            if (!simple.expressions[i].name || !simple.expressions[i].name[0]) continue;
            LiveArtExpressionOverride ov{};
            if (simple.expressions[i].part_id) ov.part_id = simple.expressions[i].part_id;
            if (simple.expressions[i].texture) ov.texture = simple.expressions[i].texture;
            spec.expressions[simple.expressions[i].name].push_back(std::move(ov));
        }
    }
    return spawn(mod_id, parent, spec);
}

uint64_t StandaloneLiveArtExtension::spawn(std::string_view mod_id, uint64_t parent, const LiveArtSpec& spec) {
    if (!ui_tree_ || parent == kInvalidNodeHandle ||
        !ui_tree_->is_handle_valid || !ui_tree_->is_handle_valid(parent)) {
        return 0;
    }

    const std::string mod_str(mod_id);
    uint64_t root = kInvalidNodeHandle;
    if (ui_tree_->is_ready && ui_tree_->is_ready() && ui_tree_->create_container_handle) {
        root = ui_tree_->create_container_handle(mod_str.c_str(), parent, spec.z_order);
    }
    if (root == kInvalidNodeHandle) {
        if (!spec.parts.empty() && !spec.parts[0].texture.empty() && ui_tree_->create_sprite_handle) {
            root = ui_tree_->create_sprite_handle(mod_str.c_str(), parent, spec.parts[0].texture.c_str(), spec.z_order);
        } else if (!spec.frames.empty() && ui_tree_->create_sprite_handle) {
            root = ui_tree_->create_sprite_handle(mod_str.c_str(), parent, spec.frames[0].c_str(), spec.z_order);
        } else if (ui_tree_->create_draw_node) {
            root = ui_tree_->create_draw_node(mod_str.c_str(), parent, spec.z_order);
        }
    }
    if (root == kInvalidNodeHandle) return 0;

    if (ui_tree_->set_handle_position) (void)ui_tree_->set_handle_position(root, spec.x, spec.y);
    if (ui_tree_->set_handle_scale) (void)ui_tree_->set_handle_scale(root, spec.scale_x, spec.scale_y);
    if (ui_tree_->set_handle_rotation) (void)ui_tree_->set_handle_rotation(root, spec.rotation);

    LiveArtInstance inst{};
    inst.owner_mod_id = mod_str;
    inst.owner_scene = ui_tree_->owner_scene_of ? ui_tree_->owner_scene_of(parent) : nullptr;
    inst.root = root;
    inst.spec = spec;

    if (spec.backend == LiveArtBackendKind::LayeredRig) {
        std::unordered_map<std::string, uint64_t> id_to_handle;
        for (const auto& p : spec.parts) {
            uint64_t part_parent = root;
            if (!p.parent_part.empty()) {
                if (auto it = id_to_handle.find(p.parent_part); it != id_to_handle.end()) {
                    part_parent = it->second;
                }
            }
            uint64_t ph = kInvalidNodeHandle;
            if (p.texture.empty()) {
                if (ui_tree_->create_container_handle) {
                    ph = ui_tree_->create_container_handle(mod_str.c_str(), part_parent, p.z_order);
                }
            } else if (ui_tree_->create_sprite_handle) {
                ph = ui_tree_->create_sprite_handle(mod_str.c_str(), part_parent, p.texture.c_str(), p.z_order);
            }
            if (ph == kInvalidNodeHandle) continue;
            if (ui_tree_->set_handle_position) (void)ui_tree_->set_handle_position(ph, p.x, p.y);
            if (ui_tree_->set_handle_anchor) (void)ui_tree_->set_handle_anchor(ph, p.anchor_x, p.anchor_y);
            if (ui_tree_->set_handle_scale) (void)ui_tree_->set_handle_scale(ph, p.scale_x, p.scale_y);
            if (ui_tree_->set_handle_rotation) (void)ui_tree_->set_handle_rotation(ph, p.rotation);
            if (ui_tree_->set_handle_opacity) (void)ui_tree_->set_handle_opacity(ph, p.opacity);

            LivePartState ps{};
            ps.spec = p;
            ps.handle = ph;
            ps.current_texture = p.texture;
            ps.blink_timer = p.blink_interval_s > 0.1f ? (p.blink_interval_s * 0.5f) : 0.0f;
            if (!p.id.empty()) id_to_handle[p.id] = ph;
            inst.parts.push_back(std::move(ps));
        }
    } else if (spec.backend == LiveArtBackendKind::FrameSequence) {
        if (!spec.frames.empty() && ui_tree_->create_sprite_handle) {
            inst.flipbook_sprite = ui_tree_->create_sprite_handle(mod_str.c_str(), root, spec.frames[0].c_str(), 0);
        }
    } else if (spec.backend == LiveArtBackendKind::Sprite3D) {
        void* raw_root = ui_tree_->raw_node_of ? ui_tree_->raw_node_of(root) : nullptr;
        void* s3d = create_sprite_3d_raw(spec.model_path);
        if (s3d && raw_root && inst.owner_scene && ui_tree_->add_child_raw && ui_tree_->wrap_mod_node) {
            (void)ui_tree_->add_child_raw(raw_root, s3d, 0);
            inst.sprite3d_handle = ui_tree_->wrap_mod_node(mod_str.c_str(), s3d, inst.owner_scene, root);
        }
    } else if (spec.backend == LiveArtBackendKind::AlphaVideo) {
        ensure_alpha_video_shaders();
        if (gfx_ && !spec.model_path.empty() && gfx_->play_video_on_node && gfx_->apply_shader_to_handle) {
            const uint64_t vid = gfx_->play_video_on_node(mod_str.c_str(), root, spec.model_path.c_str(), 0, 0);
            const char* shader_key = spec.alpha_video_top_bottom ? "ark:alpha_video_tb" : "ark:alpha_video_sbs";
            if (vid != kInvalidNodeHandle) {
                (void)gfx_->apply_shader_to_handle(vid, shader_key);
            } else {
                (void)gfx_->apply_shader_to_handle(root, shader_key);
            }
        }
    } else if (spec.backend == LiveArtBackendKind::ExternalPlugin) {
        ExternalBackendEntry drv_entry{};
        bool found = false;
        {
            std::lock_guard lock(mutex_);
            if (auto it = external_backends_.find(spec.external_backend_name); it != external_backends_.end()) {
                drv_entry = it->second;
                found = true;
            }
        }
        if (found && drv_entry.driver.create) {
            void* raw_root = ui_tree_->raw_node_of ? ui_tree_->raw_node_of(root) : nullptr;
            inst.external_instance = drv_entry.driver.create(
                raw_root, spec.model_path.c_str(), spec.config_json.c_str(), drv_entry.driver.user_data);
            inst.external_driver = drv_entry.driver;
        }
    }

    std::lock_guard lock(mutex_);
    const uint64_t h = next_handle_++;
    inst.handle = h;
    instances_.push_back(std::move(inst));
    return h;
}

bool StandaloneLiveArtExtension::destroy(std::string_view mod_id, uint64_t art_handle) {
    if (art_handle == 0) return false;
    std::optional<LiveArtInstance> removed;
    {
        std::lock_guard lock(mutex_);
        for (auto it = instances_.begin(); it != instances_.end(); ++it) {
            if (it->handle == art_handle && (mod_id.empty() || it->owner_mod_id == mod_id)) {
                removed = std::move(*it);
                instances_.erase(it);
                break;
            }
        }
    }
    if (!removed) return false;
    destroy_instance_internal(*removed);
    return true;
}

uint64_t StandaloneLiveArtExtension::root_node_of(uint64_t art_handle) const {
    std::lock_guard lock(mutex_);
    for (const auto& inst : instances_) {
        if (inst.handle == art_handle) return inst.root;
    }
    return kInvalidNodeHandle;
}

bool StandaloneLiveArtExtension::set_expression(uint64_t art_handle, std::string_view expression_name) {
    struct PartUpdate {
        uint64_t handle = kInvalidNodeHandle;
        std::string texture;
        bool has_visible = false;
        bool visible = true;
        bool has_opacity = false;
        uint8_t opacity = 255;
    };
    bool found = false;
    bool is_external = false;
    void* ext_inst = nullptr;
    ArkLiveArtBackendDriver ext_drv{};
    std::string expr_owned(expression_name);
    std::vector<PartUpdate> updates;

    {
        std::lock_guard lock(mutex_);
        for (auto& inst : instances_) {
            if (inst.handle != art_handle) continue;
            found = true;
            inst.active_expression = expr_owned;

            if (inst.spec.backend == LiveArtBackendKind::ExternalPlugin &&
                inst.external_instance && inst.external_driver.set_expression) {
                is_external = true;
                ext_inst = inst.external_instance;
                ext_drv = inst.external_driver;
                break;
            }

            for (auto& ps : inst.parts) {
                PartUpdate u;
                u.handle = ps.handle;
                if (!ps.spec.texture.empty() && ps.current_texture != ps.spec.texture) {
                    u.texture = ps.spec.texture;
                    ps.current_texture = ps.spec.texture;
                }
                u.has_visible = true;
                u.visible = true;
                u.has_opacity = true;
                u.opacity = ps.spec.opacity;
                updates.push_back(std::move(u));
            }
            auto eit = inst.spec.expressions.find(inst.active_expression);
            if (eit != inst.spec.expressions.end()) {
                for (const auto& ov : eit->second) {
                    for (size_t i = 0; i < inst.parts.size(); ++i) {
                        auto& ps = inst.parts[i];
                        if (ps.spec.id != ov.part_id) continue;
                        if (!ov.texture.empty()) {
                            updates[i].texture = ov.texture;
                            ps.current_texture = ov.texture;
                        }
                        if (ov.visible.has_value()) {
                            updates[i].has_visible = true;
                            updates[i].visible = *ov.visible;
                        }
                        if (ov.opacity.has_value()) {
                            updates[i].has_opacity = true;
                            updates[i].opacity = *ov.opacity;
                        }
                    }
                }
            }
            break;
        }
    }

    if (!found) return false;
    if (is_external) {
        return ext_drv.set_expression(ext_inst, expr_owned.c_str(), ext_drv.user_data);
    }
    if (ui_tree_ && ui_tree_->is_handle_valid) {
        for (const auto& u : updates) {
            if (!ui_tree_->is_handle_valid(u.handle)) continue;
            if (!u.texture.empty() && ui_tree_->set_handle_sprite_texture) {
                (void)ui_tree_->set_handle_sprite_texture(u.handle, u.texture.c_str());
            }
            if (u.has_visible && ui_tree_->set_handle_visible) {
                (void)ui_tree_->set_handle_visible(u.handle, u.visible);
            }
            if (u.has_opacity && ui_tree_->set_handle_opacity) {
                (void)ui_tree_->set_handle_opacity(u.handle, u.opacity);
            }
        }
    }
    return true;
}

bool StandaloneLiveArtExtension::trigger_motion(uint64_t art_handle, std::string_view motion_name, float intensity) {
    bool found = false;
    bool is_external = false;
    void* ext_inst = nullptr;
    ArkLiveArtBackendDriver ext_drv{};
    std::string motion_owned(motion_name);
    float clamped_intensity = 1.0f;

    {
        std::lock_guard lock(mutex_);
        for (auto& inst : instances_) {
            if (inst.handle != art_handle) continue;
            found = true;
            inst.active_motion = motion_owned;
            inst.motion_timer = 0.65f;
            clamped_intensity = std::clamp(std::isfinite(intensity) ? intensity : 1.0f, 0.1f, 3.0f);
            inst.motion_intensity = clamped_intensity;
            if (inst.spec.backend == LiveArtBackendKind::ExternalPlugin &&
                inst.external_instance && inst.external_driver.trigger_motion) {
                is_external = true;
                ext_inst = inst.external_instance;
                ext_drv = inst.external_driver;
            }
            break;
        }
    }
    if (!found) return false;
    if (is_external) {
        return ext_drv.trigger_motion(ext_inst, motion_owned.c_str(), clamped_intensity, ext_drv.user_data);
    }
    return true;
}

bool StandaloneLiveArtExtension::set_paused(uint64_t art_handle, bool paused) {
    std::lock_guard lock(mutex_);
    for (auto& inst : instances_) {
        if (inst.handle == art_handle) {
            inst.spec.paused = paused;
            return true;
        }
    }
    return false;
}

bool StandaloneLiveArtExtension::set_speed(uint64_t art_handle, float speed) {
    if (!std::isfinite(speed) || speed < 0.0f) return false;
    std::lock_guard lock(mutex_);
    for (auto& inst : instances_) {
        if (inst.handle == art_handle) {
            inst.spec.speed = std::clamp(speed, 0.0f, 10.0f);
            return true;
        }
    }
    return false;
}

bool StandaloneLiveArtExtension::set_transform(uint64_t art_handle, float x, float y,
                                               float scale_x, float scale_y, float rotation) {
    std::lock_guard lock(mutex_);
    for (auto& inst : instances_) {
        if (inst.handle != art_handle) continue;
        if (std::isfinite(x)) inst.spec.x = x;
        if (std::isfinite(y)) inst.spec.y = y;
        if (std::isfinite(scale_x)) inst.spec.scale_x = scale_x;
        if (std::isfinite(scale_y)) inst.spec.scale_y = scale_y;
        if (std::isfinite(rotation)) inst.spec.rotation = rotation;
        if (ui_tree_ && ui_tree_->is_handle_valid && ui_tree_->is_handle_valid(inst.root)) {
            if (ui_tree_->set_handle_position) (void)ui_tree_->set_handle_position(inst.root, inst.spec.x, inst.spec.y);
            if (ui_tree_->set_handle_scale) (void)ui_tree_->set_handle_scale(inst.root, inst.spec.scale_x, inst.spec.scale_y);
            if (ui_tree_->set_handle_rotation) (void)ui_tree_->set_handle_rotation(inst.root, inst.spec.rotation);
        }
        return true;
    }
    return false;
}

void StandaloneLiveArtExtension::tick(float dt) {
    process_pending_background_attachments();
    if (!std::isfinite(dt) || dt <= 0.0f) return;
    const float clamped_dt = std::min(dt, 0.1f);

    struct PendingTextureSwap {
        uint64_t handle = kInvalidNodeHandle;
        std::string texture;
    };
    struct PendingExternalUpdate {
        void* instance = nullptr;
        ArkLiveArtBackendDriver driver{};
        float step = 0.0f;
    };
    std::vector<LiveArtInstance> dead_instances;
    std::vector<PendingTextureSwap> tex_swaps;
    std::vector<PendingExternalUpdate> ext_updates;
    ArkLiveArtTilt tilt{};

    {
        std::lock_guard lock(mutex_);
        const float alpha = 1.0f - std::exp(-clamped_dt * 8.0f);
        smooth_tilt_.x += (raw_tilt_.x - smooth_tilt_.x) * alpha;
        smooth_tilt_.y += (raw_tilt_.y - smooth_tilt_.y) * alpha;
        smooth_tilt_.z += (raw_tilt_.z - smooth_tilt_.z) * alpha;
        tilt = use_synthetic_tilt_
            ? synth_tilt_
            : (gyro_parallax_enabled_.load(std::memory_order_acquire) ? smooth_tilt_ : ArkLiveArtTilt{0.0f, 0.0f, 0.0f});

        for (auto it = instances_.begin(); it != instances_.end();) {
            auto& inst = *it;
            if (!ui_tree_ || !ui_tree_->is_handle_valid || !ui_tree_->is_handle_valid(inst.root)) {
                dead_instances.push_back(std::move(inst));
                it = instances_.erase(it);
                continue;
            }
            if (inst.mirror_active) {
                bool target_still_attached = false;
                if (inst.mirror_target_handle != kInvalidNodeHandle &&
                    inst.mirror_container_handle != kInvalidNodeHandle &&
                    ui_tree_->is_handle_valid(inst.mirror_container_handle) &&
                    ui_tree_->get_handle_children) {
                    uint64_t ch_buf[32]{};
                    const size_t nch = ui_tree_->get_handle_children(inst.mirror_container_handle, ch_buf, 32);
                    for (size_t ci = 0; ci < std::min<size_t>(nch, 32); ++ci) {
                        if (ch_buf[ci] == inst.mirror_target_handle) {
                            target_still_attached = true;
                            break;
                        }
                    }
                }
                if (!target_still_attached) {
                    // MainMenuScene::refreshCharacter() removed the old partner sprite — tear down & re-attach!
                    for (auto& sc : active_bg_scenes_) {
                        if (sc.raw_scene == inst.owner_scene) {
                            sc.attached = false;
                            sc.last_main_menu_sprite_raw = nullptr;
                        }
                    }
                    dead_instances.push_back(std::move(inst));
                    it = instances_.erase(it);
                    continue;
                }
            }
            ++it;

            if (inst.spec.paused) continue;
            const float step = clamped_dt * inst.spec.speed;
            inst.elapsed += step;

            float spring_scale = 0.0f;
            float spring_rot = 0.0f;
            if (inst.motion_timer > 0.0f) {
                inst.motion_timer = std::max(0.0f, inst.motion_timer - clamped_dt);
                const float p = 1.0f - (inst.motion_timer / 0.65f);
                const float env = std::exp(-p * 5.0f) * std::sin(p * kTwoPi * 2.2f);
                spring_scale = env * 0.045f * inst.motion_intensity;
                spring_rot = env * 4.5f * inst.motion_intensity;
            }

            float base_px = inst.spec.x;
            float base_py = inst.spec.y;
            float base_sx = inst.spec.scale_x;
            float base_sy = inst.spec.scale_y;
            if (inst.mirror_active && ui_tree_->raw_node_of && ui_tree_->inspect_node) {
                if (void* raw_target = ui_tree_->raw_node_of(inst.mirror_target_handle)) {
                    ArkUiNodeInfo tinfo{};
                    if (ui_tree_->inspect_node(raw_target, &tinfo)) {
                        const float tsx = std::fabs(tinfo.scale_x) > 0.01f ? tinfo.scale_x : 1.0f;
                        const float tsy = std::fabs(tinfo.scale_y) > 0.01f ? tinfo.scale_y : 1.0f;
                        const float cx = tinfo.x + (0.5f - tinfo.anchor_x) * tinfo.width * tsx;
                        const float cy = tinfo.y + (0.5f - tinfo.anchor_y) * tinfo.height * tsy;
                        base_px = cx + inst.spec.x * inst.mirror_fit_sx;
                        base_py = cy + inst.spec.y * inst.mirror_fit_sy;
                        base_sx = inst.spec.scale_x * inst.mirror_fit_sx;
                        base_sy = inst.spec.scale_y * inst.mirror_fit_sy;
                        if (ui_tree_->set_handle_opacity) {
                            (void)ui_tree_->set_handle_opacity(inst.root, tinfo.opacity);
                        }
                    }
                }
            }

            const float root_px = base_px + tilt.x * inst.spec.parallax_x;
            const float root_py = base_py + tilt.y * inst.spec.parallax_y;
            if (ui_tree_->set_handle_position) (void)ui_tree_->set_handle_position(inst.root, root_px, root_py);
            if (ui_tree_->set_handle_scale) {
                (void)ui_tree_->set_handle_scale(inst.root,
                                                 base_sx * (1.0f + spring_scale),
                                                 base_sy * (1.0f - spring_scale * 0.7f));
            }
            if (ui_tree_->set_handle_rotation) {
                (void)ui_tree_->set_handle_rotation(inst.root, inst.spec.rotation + spring_rot);
            }

            if (inst.spec.backend == LiveArtBackendKind::LayeredRig) {
                for (auto& ps : inst.parts) {
                    if (!ui_tree_->is_handle_valid(ps.handle)) continue;
                    const auto& sp = ps.spec;
                    const float breath = std::sin(inst.elapsed * kTwoPi * sp.breath_freq_hz + sp.phase);
                    const float flt_x = std::cos(inst.elapsed * kTwoPi * sp.float_freq_hz + sp.phase);
                    const float flt_y = std::sin(inst.elapsed * kTwoPi * sp.float_freq_hz + sp.phase);
                    const float sway = std::sin(inst.elapsed * kTwoPi * sp.sway_freq_hz + sp.phase);

                    const float px = sp.x + flt_x * sp.float_amp_x + tilt.x * sp.parallax_x;
                    const float py = sp.y + breath * sp.breath_amp_y + flt_y * sp.float_amp_y + tilt.y * sp.parallax_y;
                    const float sy = sp.scale_y * (1.0f + breath * sp.breath_scale_y);
                    const float rot = sp.rotation + sway * sp.sway_rot_deg;

                    if (ui_tree_->set_handle_position) (void)ui_tree_->set_handle_position(ps.handle, px, py);
                    if (ui_tree_->set_handle_scale) (void)ui_tree_->set_handle_scale(ps.handle, sp.scale_x, sy);
                    if (ui_tree_->set_handle_rotation) (void)ui_tree_->set_handle_rotation(ps.handle, rot);
                    if (ui_tree_->set_handle_skew && std::fabs(sp.sway_skew_x) > 0.001f) {
                        (void)ui_tree_->set_handle_skew(ps.handle, sway * sp.sway_skew_x, 0.0f);
                    }

                    if (sp.blink_interval_s > 0.1f && !sp.blink_texture.empty()) {
                        ps.blink_timer += step;
                        if (!ps.blinking && ps.blink_timer >= sp.blink_interval_s) {
                            ps.blinking = true;
                            ps.blink_timer = 0.0f;
                            tex_swaps.push_back({ps.handle, sp.blink_texture});
                        } else if (ps.blinking && ps.blink_timer >= sp.blink_duration_s) {
                            ps.blinking = false;
                            ps.blink_timer = 0.0f;
                            tex_swaps.push_back({ps.handle, ps.current_texture});
                        }
                    }
                }
            } else if (inst.spec.backend == LiveArtBackendKind::FrameSequence) {
                if (inst.spec.frames.size() > 1 && inst.spec.fps > 0.01f &&
                    ui_tree_->is_handle_valid(inst.flipbook_sprite)) {
                    inst.flipbook_accum += step * inst.spec.fps;
                    if (inst.flipbook_accum >= 1.0f) {
                        const size_t adv = static_cast<size_t>(inst.flipbook_accum);
                        inst.flipbook_accum -= static_cast<float>(adv);
                        const size_t n = inst.spec.frames.size();
                        if (inst.spec.ping_pong && n > 2) {
                            const size_t cycle = (n - 1) * 2;
                            const size_t pos = (inst.flipbook_frame + adv) % cycle;
                            inst.flipbook_frame = pos;
                            const size_t idx = (pos < n) ? pos : (cycle - pos);
                            tex_swaps.push_back({inst.flipbook_sprite, inst.spec.frames[idx]});
                        } else {
                            size_t next = inst.flipbook_frame + adv;
                            if (inst.spec.loop) next %= n;
                            else next = std::min(next, n - 1);
                            if (next != inst.flipbook_frame) {
                                inst.flipbook_frame = next;
                                tex_swaps.push_back({inst.flipbook_sprite, inst.spec.frames[next]});
                            }
                        }
                    }
                }
            } else if (inst.spec.backend == LiveArtBackendKind::Sprite3D) {
                if (inst.sprite3d_handle != kInvalidNodeHandle &&
                    ui_tree_->is_handle_valid(inst.sprite3d_handle) &&
                    ui_tree_->set_handle_transform_3d) {
                    (void)ui_tree_->set_handle_transform_3d(
                        inst.sprite3d_handle, kTransformRotation3D,
                        tilt.y * inst.spec.gyro_rot_x_deg,
                        inst.elapsed * inst.spec.spin_y_deg_per_sec + tilt.x * inst.spec.gyro_rot_y_deg,
                        spring_rot);
                }
            } else if (inst.spec.backend == LiveArtBackendKind::ExternalPlugin) {
                if (inst.external_instance && inst.external_driver.update) {
                    ext_updates.push_back({inst.external_instance, inst.external_driver, step});
                }
            }
        }
    }

    for (auto& dead : dead_instances) {
        destroy_instance_internal(dead);
    }
    if (ui_tree_ && ui_tree_->is_handle_valid && ui_tree_->set_handle_sprite_texture) {
        for (const auto& sw : tex_swaps) {
            if (!sw.texture.empty() && ui_tree_->is_handle_valid(sw.handle)) {
                (void)ui_tree_->set_handle_sprite_texture(sw.handle, sw.texture.c_str());
            }
        }
    }
    for (const auto& eu : ext_updates) {
        eu.driver.update(eu.instance, eu.step, &tilt, eu.driver.user_data);
    }
}

} // namespace ark_live_art_ext
