#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "ark_geometry_api.h"
#include "host/node_handle.hpp"

namespace ark::runtime {

struct Vec2f {
    float x = 0.0f;
    float y = 0.0f;
};

struct Color3u8 {
    uint8_t r = 255;
    uint8_t g = 255;
    uint8_t b = 255;
};

struct Color4u8 {
    uint8_t r = 255;
    uint8_t g = 255;
    uint8_t b = 255;
    uint8_t a = 255;
};

/* Binary-verified Cocos2d-x 3.12 V2F_C4B_T2F vertex (20 bytes, stride 0x14 in DrawNode::onDraw). */
struct DrawVertex {
    float x = 0.0f;
    float y = 0.0f;
    uint8_t r = 255;
    uint8_t g = 255;
    uint8_t b = 255;
    uint8_t a = 255;
    float u = 0.0f;
    float v = 0.0f;
};
static_assert(sizeof(DrawVertex) == 20, "Cocos2d-x V2F_C4B_T2F must be exactly 20 bytes");

struct NodeBounds {
    float cx = 0.0f;
    float cy = 0.0f;
    float width = 0.0f;
    float height = 0.0f;

    [[nodiscard]] bool contains(float x, float y) const noexcept {
        const float hw = width * 0.5f;
        const float hh = height * 0.5f;
        return x >= (cx - hw) && x <= (cx + hw) && y >= (cy - hh) && y <= (cy + hh);
    }
};

struct VisibleRect {
    float origin_x = 0.0f;
    float origin_y = 0.0f;
    float width = 1280.0f;
    float height = 720.0f;
};

struct SliderSpec {
    float x = 0.0f;
    float y = 0.0f;
    float width = 240.0f;
    float height = 28.0f;
    float min_value = 0.0f;
    float max_value = 1.0f;
    float initial_value = 0.0f;
    float step = 0.0f;
    int z_order = 20;
    Color4u8 track_color{70, 68, 92, 220};
    Color4u8 fill_color{154, 124, 255, 255};
    Color4u8 thumb_color{245, 244, 255, 255};
};

struct SpriteAtlasFrame {
    std::string mod_id;
    std::string frame_name;
    std::string virtual_plist;
    std::string virtual_texture;
    float atlas_width = 0.0f;
    float atlas_height = 0.0f;
    float x = 0.0f;
    float y = 0.0f;
    float w = 0.0f;
    float h = 0.0f;
    float source_w = 0.0f;
    float source_h = 0.0f;
};

struct ModTextureMemoryStats {
    std::string mod_id;
    uint64_t estimated_bytes = 0;
    uint32_t texture_count = 0;
    uint32_t atlas_count = 0;
    uint32_t active_ref_textures = 0;
};

struct TextureMemorySummary {
    static constexpr uint64_t kDefaultSoftBudgetBytes = 64ull * 1024ull * 1024ull; // 64 MiB mobile soft budget

    uint64_t total_bytes = 0;
    uint64_t budget_bytes = kDefaultSoftBudgetBytes;
    uint32_t texture_count = 0;
    uint32_t atlas_count = 0;
    uint32_t active_ref_textures = 0;
    uint32_t evictions = 0;
    uint32_t gc_runs = 0;
    std::vector<ModTextureMemoryStats> per_mod;
};

/**
 * Narrow Pure-Virtual Service Port for Generation-Checked Scene/Node UI Bridge (`ui_bridge`).
 */
class IUiBridgePort {
public:
    static constexpr std::string_view kPortName = "IUiBridgePort";

    virtual ~IUiBridgePort() = default;

    [[nodiscard]] virtual bool is_valid(ArkNodeHandle h) const = 0;
    [[nodiscard]] virtual void* owner_scene_of(ArkNodeHandle h) const = 0;
    [[nodiscard]] virtual void* raw_node_of(ArkNodeHandle h) const = 0;
    virtual ArkNodeHandle register_scene_root(void* scene_ptr, std::string_view scene_name) = 0;
    virtual ArkNodeHandle wrap_borrowed_node(void* native_ptr, void* owner_scene) = 0;
    virtual ArkNodeHandle wrap_mod_node(std::string_view mod_id,
                                        void* native_ptr,
                                        void* owner_scene,
                                        ArkNodeHandle parent_handle = kInvalidNodeHandle) = 0;
    virtual ArkNodeHandle find_child(ArkNodeHandle parent, std::string_view name) = 0;
    virtual ArkNodeHandle find_child_recursive(ArkNodeHandle parent,
                                               std::string_view name,
                                               int max_depth = 12) = 0;
    virtual ArkNodeHandle find_child_by_vtable(ArkNodeHandle parent,
                                               uintptr_t vtable_vaddr,
                                               int max_depth = 6) = 0;
    virtual ArkNodeHandle get_parent(ArkNodeHandle h) = 0;
    virtual std::vector<ArkNodeHandle> get_children(ArkNodeHandle parent) = 0;
    virtual ArkNodeHandle get_main_menu_customize_button(ArkNodeHandle main_menu_root) = 0;
    virtual ArkNodeHandle get_dialog_v2_content_container(ArkNodeHandle dialog_root) = 0;

    [[nodiscard]] virtual Vec2f get_visible_size() const = 0;
    [[nodiscard]] virtual Vec2f get_win_size() const = 0;
    [[nodiscard]] virtual VisibleRect get_visible_rect() const = 0;
    [[nodiscard]] virtual std::optional<NodeBounds> get_design_bounds(ArkNodeHandle h) const = 0;

    virtual ArkNodeHandle create_sprite(std::string_view mod_id,
                                        ArkNodeHandle parent,
                                        std::string_view texture_path,
                                        int z_order = 0) = 0;

    virtual size_t register_mod_spritesheets(std::string_view mod_id, std::string_view asset_root) {
        (void)mod_id;
        (void)asset_root;
        return 0;
    }
    virtual void unregister_mod_spritesheets(std::string_view mod_id) { (void)mod_id; }
    [[nodiscard]] virtual std::optional<SpriteAtlasFrame> find_sprite_frame(
        std::string_view frame_name, std::string_view mod_id = {}) const {
        (void)frame_name;
        (void)mod_id;
        return std::nullopt;
    }
    virtual ArkNodeHandle load_csb(std::string_view mod_id,
                                   ArkNodeHandle parent,
                                   std::string_view csb_path,
                                   int z_order = 0) = 0;
    virtual ArkNodeHandle create_label(std::string_view mod_id,
                                       ArkNodeHandle parent,
                                       std::string_view text,
                                       float font_scale = 1.0f,
                                       int z_order = 10) = 0;
    virtual ArkNodeHandle create_dialog_panel(std::string_view mod_id,
                                              ArkNodeHandle parent,
                                              std::string_view title,
                                              int z_order = 50) = 0;
    virtual ArkNodeHandle create_custom_bar(std::string_view mod_id,
                                            ArkNodeHandle parent,
                                            std::string_view bg_texture,
                                            std::string_view fill_texture,
                                            float width,
                                            float height,
                                            bool horizontal = true,
                                            int z_order = 10) = 0;
    virtual bool set_bar_progress(ArkNodeHandle bar_root, float progress_0_to_1) = 0;
    [[nodiscard]] virtual std::optional<float> get_bar_progress(ArkNodeHandle bar_root) const = 0;

    virtual ArkNodeHandle create_native_button(std::string_view mod_id,
                                               ArkNodeHandle parent,
                                               std::string_view normal_tex,
                                               std::string_view pressed_tex,
                                               int z_order,
                                               std::function<void()> on_click) = 0;
    virtual ArkNodeHandle create_draw_node(std::string_view mod_id,
                                           ArkNodeHandle parent,
                                           int z_order = 0) = 0;
    [[nodiscard]] virtual bool supports_draw_node() const noexcept { return true; }

    virtual bool draw_clear(ArkNodeHandle draw_node) = 0;
    virtual bool draw_solid_rect(ArkNodeHandle draw_node,
                                 float x, float y, float w, float h,
                                 Color4u8 color) = 0;
    virtual bool draw_rect(ArkNodeHandle draw_node,
                           float x, float y, float w, float h,
                           float thickness, Color4u8 color) = 0;
    virtual bool draw_line(ArkNodeHandle draw_node,
                           float x1, float y1, float x2, float y2,
                           float thickness, Color4u8 color) = 0;
    virtual bool draw_solid_circle(ArkNodeHandle draw_node,
                                   float cx, float cy, float radius,
                                   Color4u8 color, int segments = 24) = 0;
    virtual bool draw_solid_poly(ArkNodeHandle draw_node,
                                 const std::vector<Vec2f>& points,
                                 Color4u8 color) = 0;
    virtual bool draw_poly_outline(ArkNodeHandle draw_node,
                                   const std::vector<Vec2f>& points,
                                   float thickness, Color4u8 color,
                                   bool closed = true) = 0;
    virtual bool draw_replace_triangles(ArkNodeHandle draw_node,
                                        std::span<const DrawVertex> vertices) = 0;
    virtual bool place_draw_node_in_world(ArkNodeHandle draw_node,
                                          void* camera,
                                          const std::array<float, 16>& world) = 0;

    virtual bool set_position(ArkNodeHandle h, float x, float y) = 0;
    [[nodiscard]] virtual std::optional<Vec2f> get_position(ArkNodeHandle h) const = 0;
    virtual bool set_anchor(ArkNodeHandle h, float ax, float ay) = 0;
    [[nodiscard]] virtual std::optional<Vec2f> get_anchor(ArkNodeHandle h) const = 0;
    virtual bool set_content_size(ArkNodeHandle h, float w, float h_size) = 0;
    [[nodiscard]] virtual std::optional<Vec2f> get_content_size(ArkNodeHandle h) const = 0;
    virtual bool set_scale(ArkNodeHandle h, float sx, float sy) = 0;
    [[nodiscard]] virtual std::optional<Vec2f> get_scale(ArkNodeHandle h) const = 0;
    virtual bool set_rotation(ArkNodeHandle h, float degrees) = 0;
    virtual bool set_visible(ArkNodeHandle h, bool visible) = 0;
    [[nodiscard]] virtual std::optional<bool> is_visible(ArkNodeHandle h) const = 0;
    [[nodiscard]] virtual bool is_visible_in_hierarchy(ArkNodeHandle h) const = 0;
    virtual bool set_opacity(ArkNodeHandle h, uint8_t opacity) = 0;
    virtual bool set_color(ArkNodeHandle h, Color3u8 color) = 0;
    virtual bool set_cascade_opacity(ArkNodeHandle h, bool enabled) = 0;
    virtual bool set_local_z_order(ArkNodeHandle h, int z_order) = 0;
    [[nodiscard]] virtual std::optional<int> get_local_z_order(ArkNodeHandle h) const = 0;
    virtual bool set_camera_mask(ArkNodeHandle h, uint16_t mask, bool apply_children = false) = 0;
    [[nodiscard]] virtual std::optional<uint16_t> get_camera_mask(ArkNodeHandle h) const = 0;
    virtual bool set_shader_float(ArkNodeHandle h, std::string_view uniform_name, float value) = 0;
    virtual bool set_text(ArkNodeHandle h, std::string_view text) = 0;
    virtual bool set_font(ArkNodeHandle h, std::string_view font_path) {
        (void)h;
        (void)font_path;
        return false;
    }
    [[nodiscard]] virtual std::optional<std::string> get_text(ArkNodeHandle h) const = 0;
    virtual bool set_sprite_texture(ArkNodeHandle h, std::string_view texture_path) = 0;
    virtual bool size_sprite(ArkNodeHandle h, float target_w, float target_h) = 0;
    virtual bool set_transform_3d(ArkNodeHandle h, ArkNodeTransform3D transform, const ArkVec3& value) = 0;
    virtual bool play_ui_sfx(int sfx_id = 13) const = 0;

    virtual bool remove_node(ArkNodeHandle h) = 0;
    virtual size_t remove_nodes_for_mod(std::string_view mod_id) = 0;
    virtual bool invalidate_node_tree(ArkNodeHandle h) = 0;
    virtual size_t cleanup_scene(void* scene_ptr, bool detach_from_parent = true) = 0;

    /* Persistent cross-scene overlay containers (retained across SceneExitPre/SceneEnter) */
    struct PersistentOverlaySpec {
        int z_order = 9000;
        bool visible = true;
        std::vector<std::string> scenes;
    };
    virtual ArkNodeHandle create_persistent_overlay(std::string_view mod_id,
                                                    std::string_view overlay_id,
                                                    int z_order = 9000,
                                                    bool all_scenes = true,
                                                    std::vector<std::string> scene_filters = {},
                                                    bool visible = true) {
        (void)mod_id; (void)overlay_id; (void)z_order;
        (void)all_scenes; (void)scene_filters; (void)visible;
        return kInvalidNodeHandle;
    }
    virtual ArkNodeHandle create_persistent_overlay_spec(std::string_view mod_id,
                                                         std::string_view overlay_id,
                                                         PersistentOverlaySpec spec) {
        bool all_scenes = spec.scenes.empty();
        for (const auto& s : spec.scenes) {
            if (s == "all" || s == "*") { all_scenes = true; spec.scenes.clear(); break; }
        }
        return create_persistent_overlay(mod_id, overlay_id, spec.z_order, all_scenes,
                                         std::move(spec.scenes), spec.visible);
    }
    virtual bool set_persistent_overlay_scenes(std::string_view mod_id,
                                               std::string_view overlay_id,
                                               bool all_scenes,
                                               std::vector<std::string> scene_filters) {
        (void)mod_id; (void)overlay_id; (void)all_scenes; (void)scene_filters;
        return false;
    }
    virtual bool set_persistent_overlay_scene_list(std::string_view mod_id,
                                                   std::string_view overlay_id,
                                                   std::vector<std::string> scenes) {
        bool all_scenes = scenes.empty();
        for (const auto& s : scenes) {
            if (s == "all" || s == "*") { all_scenes = true; scenes.clear(); break; }
        }
        return set_persistent_overlay_scenes(mod_id, overlay_id, all_scenes, std::move(scenes));
    }
    virtual bool destroy_persistent_overlay(std::string_view mod_id, std::string_view overlay_id) {
        (void)mod_id; (void)overlay_id;
        return false;
    }
    virtual ArkNodeHandle create_toast_banner(std::string_view mod_id,
                                              std::string_view message,
                                              bool bottom = false,
                                              ArkNodeHandle parent = kInvalidNodeHandle) {
        (void)mod_id; (void)message; (void)bottom; (void)parent;
        return kInvalidNodeHandle;
    }
    virtual ArkNodeHandle create_labeled_button_visual(std::string_view mod_id,
                                                       ArkNodeHandle parent,
                                                       std::string_view bg_tex,
                                                       std::string_view label,
                                                       float x, float y, float w, float h, int z) {
        (void)mod_id; (void)parent; (void)bg_tex; (void)label;
        (void)x; (void)y; (void)w; (void)h; (void)z;
        return kInvalidNodeHandle;
    }
    [[nodiscard]] virtual bool is_persistent_node(ArkNodeHandle h) const {
        (void)h;
        return false;
    }
    [[nodiscard]] virtual ArkNodeHandle active_scene_root_handle() const { return kInvalidNodeHandle; }
    virtual void on_scene_will_exit(void* scene_ptr) { (void)scene_ptr; }
    virtual void on_scene_entered(void* scene_ptr, ArkNodeHandle root_handle, std::string_view scene_name) {
        (void)scene_ptr; (void)root_handle; (void)scene_name;
    }

    /* Interactive slider widget visuals (backed by DrawNode) */
    virtual ArkNodeHandle create_slider(std::string_view mod_id,
                                        ArkNodeHandle parent,
                                        const SliderSpec& spec) {
        (void)mod_id; (void)parent; (void)spec;
        return kInvalidNodeHandle;
    }
    virtual bool set_slider_value(ArkNodeHandle slider, float value) {
        (void)slider; (void)value;
        return false;
    }
    [[nodiscard]] virtual std::optional<float> get_slider_value(ArkNodeHandle slider) const {
        (void)slider;
        return std::nullopt;
    }
    virtual std::optional<float> update_slider_from_design_x(ArkNodeHandle slider, float design_x) {
        (void)slider; (void)design_x;
        return std::nullopt;
    }

    /* Mobile texture/atlas VRAM governance & active cache reclamation (WP-2.3.0-C) */
    [[nodiscard]] virtual TextureMemorySummary get_texture_memory_stats(std::string_view mod_id = {}) const {
        (void)mod_id;
        return {};
    }
    virtual bool set_texture_memory_budget_bytes(uint64_t budget_bytes) {
        (void)budget_bytes;
        return false;
    }
    virtual uint32_t purge_unused_textures() { return 0; }
    virtual void set_texture_purge_callback(std::function<bool()> cb) { (void)cb; }
};

[[nodiscard]] void* ui_current_init_scene() noexcept;
void ui_set_current_init_scene(void* scene) noexcept;

} // namespace ark::runtime
