#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "ark/core/hal.hpp"
#include "ark/core/rtti_resolver.hpp"
#include "ark/core/signature_resolver.hpp"
#include "ark_geometry_api.h"
#include "game/views/memory_view.hpp"
#include "host/node_handle.hpp"
#include "ui_service/ui_bridge_port.hpp"

namespace ark::core {
class VirtualFileSystem;
} // namespace ark::core

namespace ark::runtime {

/**
 * Abstract low-level Cocos2d-x 3.12 node operations.
 * Implemented by NativeCocosNodeOps on Android/iOS (using verified Node vtable slots +
 * SignatureResolver factories) and by MockNodeOps in host unit tests.
 */
class INodeOps {
public:
    virtual ~INodeOps() = default;
    [[nodiscard]] virtual bool is_native_cocos_node_ops() const noexcept { return false; }

    virtual void* create_sprite(std::string_view texture_path) = 0;
    virtual void* load_csb(std::string_view csb_path) = 0;
    virtual void* create_label(std::string_view text) { (void)text; return nullptr; }
    virtual bool set_text(void* node, std::string_view text) { (void)node; (void)text; return false; }
    virtual bool set_font(void* node, std::string_view font_path) { (void)node; (void)font_path; return false; }
    virtual std::optional<std::string> get_text(void* node) { (void)node; return std::nullopt; }
    virtual bool set_sprite_texture(void* sprite, std::string_view texture_path) {
        (void)sprite;
        (void)texture_path;
        return false;
    }
    virtual bool preload_sprite_frames(std::string_view plist_path) {
        (void)plist_path;
        return false;
    }
    virtual bool apply_sprite_atlas_frame(void* sprite, const SpriteAtlasFrame& frame) {
        (void)sprite;
        (void)frame;
        return false;
    }
    virtual void* create_ui_button(std::string_view normal_tex, std::string_view pressed_tex) {
        (void)normal_tex;
        (void)pressed_tex;
        return nullptr;
    }
    virtual bool set_ui_button_click_callback(void* btn, uint64_t callback_id,
                                              void (*dispatch_fn)(uint64_t)) {
        (void)btn;
        (void)callback_id;
        (void)dispatch_fn;
        return false;
    }

    virtual bool is_main_menu_scene(const void* node) const { (void)node; return true; }
    virtual void* get_child_by_name(void* parent, std::string_view name) = 0;
    virtual void* get_parent(void* node) { (void)node; return nullptr; }
    virtual std::vector<void*> get_children(void* parent) { (void)parent; return {}; }
    virtual void* get_dialog_v2_content_node(void* dialog_root) { (void)dialog_root; return nullptr; }
    virtual std::string get_name(void* node) { (void)node; return {}; }
    virtual Vec2f get_visible_size() { return {1280.0f, 720.0f}; }
    virtual Vec2f get_win_size() { return get_visible_size(); }
    virtual VisibleRect get_visible_rect() {
        const Vec2f sz = get_visible_size();
        return VisibleRect{0.0f, 0.0f, sz.x, sz.y};
    }
    virtual bool play_sfx(int sfx_id) { (void)sfx_id; return false; }
    virtual void add_child(void* parent, void* child, int z_order) = 0;
    virtual void remove_from_parent(void* node) = 0;

    virtual void set_position(void* node, float x, float y) = 0;
    virtual Vec2f get_position(void* node) = 0;
    virtual void set_scale(void* node, float sx, float sy) = 0;
    virtual Vec2f get_scale(void* node) = 0;
    virtual void set_rotation(void* node, float degrees) = 0;
    virtual bool set_transform_3d(void*, ArkNodeTransform3D, const ArkVec3&) { return false; }
    virtual void set_anchor(void* node, float ax, float ay) = 0;
    virtual Vec2f get_anchor(void* node) { (void)node; return {0.5f, 0.5f}; }
    virtual bool is_ignore_anchor_point(void* node) { (void)node; return false; }
    virtual bool retain_ref(void* node) { (void)node; return false; }
    virtual void release_ref(void* node) { (void)node; }
    virtual void set_content_size(void* node, float w, float h) = 0;
    virtual Vec2f get_content_size(void* node) { (void)node; return {}; }
    virtual void set_visible(void* node, bool visible) = 0;
    virtual bool is_visible(void* node) = 0;
    virtual void set_opacity(void* node, uint8_t opacity) = 0;
    virtual void set_cascade_opacity(void* node, bool enabled) { (void)node; (void)enabled; }
    virtual void set_color(void* node, Color3u8 color) = 0;
    virtual void set_local_z_order(void* node, int z_order) = 0;
    virtual int get_local_z_order(void* node) { (void)node; return 0; }
    virtual bool set_camera_mask(void* node, uint16_t mask, bool apply_children) {
        (void)node;
        (void)mask;
        (void)apply_children;
        return false;
    }
    virtual uint16_t get_camera_mask(void* node) { (void)node; return 1; }
    virtual bool set_shader_float(void* node, std::string_view uniform_name, float value) = 0;

    /* Native cocos2d::DrawNode 2D vector graphics primitive hooks */
    [[nodiscard]] virtual bool supports_draw_node() const noexcept { return true; }
    virtual void* create_draw_node(int default_line_width = 2) {
        (void)default_line_width;
        return nullptr;
    }
    virtual bool draw_node_append_triangles(void* draw_node, const DrawVertex* verts, size_t count) {
        (void)draw_node;
        (void)verts;
        (void)count;
        return false;
    }
    virtual bool draw_node_replace_triangles(void*, std::span<const DrawVertex>) { return false; }
    virtual bool place_draw_node_in_world(void*, void*, void*, const std::array<float, 16>&) { return false; }
    virtual bool draw_node_clear(void* draw_node) {
        (void)draw_node;
        return false;
    }
    virtual size_t draw_node_vertex_count(void* draw_node) const {
        (void)draw_node;
        return 0;
    }
};

/**
 * Creates the live Cocos2d-x 3.12 INodeOps backed by verified Node virtual slots and
 * 16-byte signature-verified engine factories (safe graceful degradation if a factory drifts).
 */
std::unique_ptr<INodeOps> create_native_cocos_node_ops(const core::IBinaryImage& image,
                                                       core::ILogger* logger = nullptr,
                                                       const core::RttiResolver* rtti = nullptr,
                                                       const core::VirtualFileSystem* vfs = nullptr);

struct CustomBarInfo {
    ArkNodeHandle root = kInvalidNodeHandle;
    ArkNodeHandle fill = kInvalidNodeHandle;
    float base_fill_scale_x = 1.0f;
    float base_fill_scale_y = 1.0f;
    bool horizontal = true;
    float progress = 0.0f;
};

/**
 * Managed Cocos2d-x UI & Scene-Owned Handle Registry (`CocosBridge`).
 *
 * Guarantees memory safety across scene transitions:
 *  - Mods interact ONLY with generation-checked opaque `ArkNodeHandle`s (never raw pointers).
 *  - Every node created or borrowed within a Scene is bound to `scene_ptr`.
 *  - `cleanup_scene(scene_ptr)` (called from Scene::onExit) automatically detaches Mod-created
 *    overlays and invalidates every handle belonging to that Scene, preventing UAF crashes.
 */
class CocosBridge : public IUiBridgePort {
public:
    explicit CocosBridge(std::unique_ptr<INodeOps> ops, core::ILogger* logger = nullptr);
    ~CocosBridge() override;

    [[nodiscard]] bool has_native_cocos_nodes() const noexcept {
        return ops_ && ops_->is_native_cocos_node_ops();
    }

    ArkNodeHandle register_scene_root(void* scene_ptr, std::string_view scene_name) override;

    ArkNodeHandle wrap_borrowed_node(void* native_ptr, void* owner_scene) override;

    ArkNodeHandle wrap_mod_node(std::string_view mod_id,
                                void* native_ptr,
                                void* owner_scene,
                                ArkNodeHandle parent_handle = kInvalidNodeHandle) override;

    bool attach_widget_click(std::string_view mod_id,
                             ArkNodeHandle widget_handle,
                             std::function<void()> on_click);

    ArkNodeHandle find_child(ArkNodeHandle parent, std::string_view name) override;

    ArkNodeHandle find_child_recursive(ArkNodeHandle parent, std::string_view name, int max_depth = 12) override;

    ArkNodeHandle find_child_by_vtable(ArkNodeHandle parent, uintptr_t vtable_vaddr, int max_depth = 6) override;

    ArkNodeHandle get_parent(ArkNodeHandle h) override;

    std::vector<ArkNodeHandle> get_children(ArkNodeHandle parent) override;

    ArkNodeHandle get_main_menu_customize_button(ArkNodeHandle main_menu_root) override;

    ArkNodeHandle get_dialog_v2_content_container(ArkNodeHandle dialog_root) override;

    [[nodiscard]] Vec2f get_visible_size() const override;
    [[nodiscard]] Vec2f get_win_size() const override;
    [[nodiscard]] VisibleRect get_visible_rect() const override;

    bool play_ui_sfx(int sfx_id = 13) const override;

    [[nodiscard]] std::optional<NodeBounds> get_design_bounds(ArkNodeHandle h) const override;

    bool size_sprite(ArkNodeHandle h, float target_w, float target_h) override;

    ArkNodeHandle create_sprite(std::string_view mod_id,
                                ArkNodeHandle parent,
                                std::string_view texture_path,
                                int z_order = 0) override;

    size_t register_mod_spritesheets(std::string_view mod_id, std::string_view asset_root) override;
    void unregister_mod_spritesheets(std::string_view mod_id) override;
    [[nodiscard]] std::optional<SpriteAtlasFrame> find_sprite_frame(
        std::string_view frame_name, std::string_view mod_id = {}) const override;

    ArkNodeHandle create_native_button(std::string_view mod_id,
                                       ArkNodeHandle parent,
                                       std::string_view normal_tex,
                                       std::string_view pressed_tex,
                                       int z_order,
                                       std::function<void()> on_click) override;

    ArkNodeHandle load_csb(std::string_view mod_id,
                           ArkNodeHandle parent,
                           std::string_view csb_path,
                           int z_order = 0) override;

    ArkNodeHandle create_label(std::string_view mod_id,
                               ArkNodeHandle parent,
                               std::string_view text,
                               float font_scale = 1.0f,
                               int z_order = 10) override;

    bool set_text(ArkNodeHandle h, std::string_view text) override;
    bool set_font(ArkNodeHandle h, std::string_view font_path) override;
    [[nodiscard]] std::optional<std::string> get_text(ArkNodeHandle h) const override;

    bool set_sprite_texture(ArkNodeHandle h, std::string_view texture_path) override;

    ArkNodeHandle create_dialog_panel(std::string_view mod_id,
                                      ArkNodeHandle parent,
                                      std::string_view title,
                                      int z_order = 50) override;

    ArkNodeHandle create_custom_bar(std::string_view mod_id,
                                    ArkNodeHandle parent,
                                    std::string_view bg_texture,
                                    std::string_view fill_texture,
                                    float width,
                                    float height,
                                    bool horizontal = true,
                                    int z_order = 10) override;

    bool set_bar_progress(ArkNodeHandle bar_root, float progress_0_to_1) override;
    [[nodiscard]] std::optional<float> get_bar_progress(ArkNodeHandle bar_root) const override;

    ArkNodeHandle create_draw_node(std::string_view mod_id,
                                   ArkNodeHandle parent,
                                   int z_order = 0) override;
    [[nodiscard]] bool supports_draw_node() const noexcept override;
    bool draw_replace_triangles(ArkNodeHandle draw_node, std::span<const DrawVertex> vertices) override;
    bool place_draw_node_in_world(ArkNodeHandle draw_node, void* camera,
                                  const std::array<float, 16>& world) override;
    bool draw_clear(ArkNodeHandle draw_node) override;
    bool draw_solid_rect(ArkNodeHandle draw_node,
                         float x,
                         float y,
                         float w,
                         float h,
                         Color4u8 color) override;
    bool draw_rect(ArkNodeHandle draw_node,
                   float x,
                   float y,
                   float w,
                   float h,
                   float thickness,
                   Color4u8 color) override;
    bool draw_line(ArkNodeHandle draw_node,
                   float x1,
                   float y1,
                   float x2,
                   float y2,
                   float thickness,
                   Color4u8 color) override;
    bool draw_solid_circle(ArkNodeHandle draw_node,
                           float cx,
                           float cy,
                           float radius,
                           Color4u8 color,
                           int segments = 24) override;
    bool draw_solid_poly(ArkNodeHandle draw_node,
                         const std::vector<Vec2f>& points,
                         Color4u8 color) override;
    bool draw_poly_outline(ArkNodeHandle draw_node,
                           const std::vector<Vec2f>& points,
                           float thickness,
                           Color4u8 color,
                           bool closed = true) override;
    [[nodiscard]] size_t draw_vertex_count(ArkNodeHandle draw_node) const;

    bool is_valid(ArkNodeHandle h) const override;
    bool remove_node(ArkNodeHandle h) override;
    bool invalidate_node_tree(ArkNodeHandle h) override;
    void invalidate_children_of(ArkNodeHandle parent);
    void invalidate_raw_node(void* raw_node);
    void on_native_node_destroyed(void* raw_node);
    bool update_parent_handle(ArkNodeHandle node, ArkNodeHandle new_parent);
    bool set_position(ArkNodeHandle h, float x, float y) override;
    std::optional<Vec2f> get_position(ArkNodeHandle h) const override;
    bool set_scale(ArkNodeHandle h, float sx, float sy) override;
    std::optional<Vec2f> get_scale(ArkNodeHandle h) const override;
    bool set_rotation(ArkNodeHandle h, float degrees) override;
    bool set_transform_3d(ArkNodeHandle h, ArkNodeTransform3D transform, const ArkVec3& value) override;
    bool set_anchor(ArkNodeHandle h, float ax, float ay) override;
    std::optional<Vec2f> get_anchor(ArkNodeHandle h) const override;
    bool set_content_size(ArkNodeHandle h, float w, float h_size) override;
    std::optional<Vec2f> get_content_size(ArkNodeHandle h) const override;
    bool set_visible(ArkNodeHandle h, bool visible) override;
    std::optional<bool> is_visible(ArkNodeHandle h) const override;
    [[nodiscard]] bool is_visible_in_hierarchy(ArkNodeHandle h) const override;
    bool set_opacity(ArkNodeHandle h, uint8_t opacity) override;
    bool set_cascade_opacity(ArkNodeHandle h, bool enabled) override;
    bool set_color(ArkNodeHandle h, Color3u8 color) override;
    bool set_local_z_order(ArkNodeHandle h, int z_order) override;
    [[nodiscard]] std::optional<int> get_local_z_order(ArkNodeHandle h) const override;
    bool set_camera_mask(ArkNodeHandle h, uint16_t mask, bool apply_children = false) override;
    [[nodiscard]] std::optional<uint16_t> get_camera_mask(ArkNodeHandle h) const override;
    bool set_shader_float(ArkNodeHandle h, std::string_view uniform_name, float value) override;

    [[nodiscard]] void* owner_scene_of(ArkNodeHandle h) const override;
    [[nodiscard]] void* raw_node_of(ArkNodeHandle h) const override;
    [[nodiscard]] bool is_owned_by_mod(ArkNodeHandle h) const;
    [[nodiscard]] bool is_owned_by_mod(ArkNodeHandle h, std::string_view mod_id) const;

    size_t cleanup_scene(void* scene_ptr, bool detach_from_parent = true) override;

    /* Removes & invalidates ALL Mod-created nodes owned by `mod_id` (hot unload & rollback). */
    size_t remove_nodes_for_mod(std::string_view mod_id) override;

    ArkNodeHandle create_persistent_overlay(std::string_view mod_id,
                                            std::string_view overlay_id,
                                            int z_order = 9000,
                                            bool all_scenes = true,
                                            std::vector<std::string> scene_filters = {},
                                            bool visible = true) override;
    bool set_persistent_overlay_scenes(std::string_view mod_id,
                                       std::string_view overlay_id,
                                       bool all_scenes,
                                       std::vector<std::string> scene_filters) override;
    bool destroy_persistent_overlay(std::string_view mod_id, std::string_view overlay_id) override;
    ArkNodeHandle create_toast_banner(std::string_view mod_id,
                                      std::string_view message,
                                      bool bottom = false,
                                      ArkNodeHandle parent = kInvalidNodeHandle) override;
    ArkNodeHandle create_labeled_button_visual(std::string_view mod_id,
                                               ArkNodeHandle parent,
                                               std::string_view bg_tex,
                                               std::string_view label,
                                               float x, float y, float w, float h, int z) override;
    [[nodiscard]] bool is_persistent_node(ArkNodeHandle h) const override;
    [[nodiscard]] ArkNodeHandle active_scene_root_handle() const override;
    void on_scene_will_exit(void* scene_ptr) override;
    void on_scene_entered(void* scene_ptr, ArkNodeHandle root_handle, std::string_view scene_name) override;

    ArkNodeHandle create_slider(std::string_view mod_id,
                                ArkNodeHandle parent,
                                const SliderSpec& spec) override;
    bool set_slider_value(ArkNodeHandle slider, float value) override;
    [[nodiscard]] std::optional<float> get_slider_value(ArkNodeHandle slider) const override;
    std::optional<float> update_slider_from_design_x(ArkNodeHandle slider, float design_x) override;

    [[nodiscard]] size_t live_handle_count() const;

    /* Tracks the native Scene* currently executing Scene::init() on this thread (or nullptr). */
    [[nodiscard]] static void* current_init_scene() noexcept;
    static void set_current_init_scene(void* scene) noexcept;
    void set_bindings(std::shared_ptr<const bindings::ResolvedBindings> bindings) {
        bindings_.set(std::move(bindings));
    }

    /* Lifecycle observers for LayoutEngine & semantic node-ID cache */
    using ChildrenChangedCallback = std::function<void(ArkNodeHandle parent)>;
    using NodeInvalidatedCallback = std::function<void(ArkNodeHandle handle, void* raw_node)>;
    void set_children_changed_callback(ChildrenChangedCallback cb);
    void set_node_invalidated_callback(NodeInvalidatedCallback cb);
    void set_node_wrapped_callback(std::function<void(void*)> cb);
    [[nodiscard]] std::vector<void*> live_nodes() const;
    void notify_children_changed(ArkNodeHandle parent);
    [[nodiscard]] std::string get_node_name(ArkNodeHandle h) const;
    [[nodiscard]] std::string active_scene_name() const;

    [[nodiscard]] TextureMemorySummary get_texture_memory_stats(std::string_view mod_id = {}) const override;
    bool set_texture_memory_budget_bytes(uint64_t budget_bytes) override;
    uint32_t purge_unused_textures() override;
    void set_texture_purge_callback(std::function<bool()> cb) override;

private:
    struct Slot {
        uint32_t generation = 1;
        bool alive = false;
        bool owned_by_mod = false;
        bool retained = false;
        bool persistent = false;
        void* native_ptr = nullptr;
        void* owner_scene = nullptr;
        ArkNodeHandle parent_handle = kInvalidNodeHandle;
        std::string owner_mod_id;
        std::string click_owner_mod_id;
        std::string texture_key;
        uint64_t native_click_id = 0;
        bool is_draw_node = false;
    };

    struct TrackedTextureEntry {
        std::string mod_id;
        std::string path;
        uint64_t estimated_bytes = 0;
        uint32_t active_refs = 0;
        uint64_t last_use_seq = 0;
        bool is_atlas = false;
    };

    struct PersistentOverlayEntry {
        std::string mod_id;
        std::string overlay_id;
        ArkNodeHandle handle = kInvalidNodeHandle;
        int z_order = 9000;
        bool all_scenes = true;
        std::vector<std::string> scene_filters;
        bool user_visible = true;
        void* attached_scene = nullptr;
    };

    struct SliderInfo {
        SliderSpec spec{};
        float value = 0.0f;
    };

    static bool overlay_matches_scene(const PersistentOverlayEntry& entry, std::string_view scene_name) noexcept;
    static float clamp_and_snap_slider(const SliderSpec& spec, float value) noexcept;
    bool redraw_slider(ArkNodeHandle slider, const SliderInfo& info);

    ArkNodeHandle alloc_handle_locked(void* native_ptr,
                                      void* owner_scene,
                                      bool owned_by_mod,
                                      std::string_view mod_id,
                                      ArkNodeHandle parent_handle = kInvalidNodeHandle,
                                      bool persistent = false);
    Slot* resolve_slot_locked(ArkNodeHandle h);
    bool retire_node_tree(ArkNodeHandle h, bool detach_native);
    const Slot* resolve_slot_locked(ArkNodeHandle h) const;

    std::unique_ptr<INodeOps> ops_;
    core::ILogger* logger_ = nullptr;
    mutable std::mutex mutex_;
    std::vector<Slot> slots_;
    std::unordered_map<ArkNodeHandle, CustomBarInfo> bars_;
    std::unordered_map<ArkNodeHandle, SliderInfo> sliders_;
    std::vector<PersistentOverlayEntry> persistent_overlays_;
    void* active_scene_ptr_ = nullptr;
    ArkNodeHandle active_scene_root_ = kInvalidNodeHandle;
    std::string active_scene_name_;
    bindings::BindingsHolder bindings_{};
    std::unordered_map<std::string, SpriteAtlasFrame> sprite_frames_;
    std::unordered_map<std::string, TrackedTextureEntry> tracked_textures_;
    uint64_t texture_budget_bytes_ = TextureMemorySummary::kDefaultSoftBudgetBytes;
    uint64_t texture_use_seq_ = 0;
    uint32_t texture_evictions_ = 0;
    uint32_t texture_gc_runs_ = 0;
    std::function<bool()> texture_purge_cb_;
    ChildrenChangedCallback on_children_changed_;
    NodeInvalidatedCallback on_node_invalidated_;
    std::function<void(void*)> on_node_wrapped_;

    static std::string make_texture_key(std::string_view mod_id, std::string_view path);
    static uint64_t estimate_texture_bytes(float width, float height, std::string_view path) noexcept;
    std::string acquire_texture_ref_locked(std::string_view mod_id, std::string_view path,
                                           uint64_t estimated_bytes, bool is_atlas, bool add_ref,
                                           bool& out_need_purge);
    void release_texture_ref_locked(const std::string& texture_key);
    uint32_t enforce_texture_budget_locked();
    uint32_t reclaim_unused_textures_locked(bool include_atlases);
};

} // namespace ark::runtime
