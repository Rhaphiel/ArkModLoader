#pragma once

#include "ui_service/node_fields_store.hpp"

#include <atomic>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "ark/core/hal.hpp"
#include "ark/core/mod_bus.hpp"
#include "ark/core/native_hook_registry.hpp"
#include "ark/core/rtti_resolver.hpp"
#include "ark/core/trampoline_slot_pool.hpp"
#include "ark_ui_tree_api.h"
#include "game/views/cocos_views.hpp"
#include "ui_service/cocos_bridge.hpp"
#include "ui_service/ui_tree_port.hpp"

namespace ark::runtime {

class LayoutEngine;
class TweenEngine;

struct UiNodeSnapshot {
    ArkNodeHandle handle = kInvalidNodeHandle;
    void* raw_ptr = nullptr;
    void* parent_ptr = nullptr;
    std::string rtti_class;
    std::string name;
    std::string node_id;
    int32_t tag = -1;
    int32_t local_z = 0;
    uint32_t child_count = 0;
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    float scale_x = 1.0f;
    float scale_y = 1.0f;
    float scale_z = 1.0f;
    float rotation = 0.0f;
    float skew_x = 0.0f;
    float skew_y = 0.0f;
    float anchor_x = 0.0f;
    float anchor_y = 0.0f;
    float width = 0.0f;
    float height = 0.0f;
    uint8_t opacity = 255;
    Color3u8 color{255, 255, 255};
    bool visible = true;
    bool is_widget = false;
    bool is_layout = false;
    bool is_text = false;
    bool touch_enabled = false;
    std::string text;
};

struct UiNodeIdEntry {
    ArkNodeHandle handle = kInvalidNodeHandle;
    std::string node_id;
    std::string name;
    std::string rtti_class;
};

struct UiTreeQuery {
    std::string name;
    std::string name_contains;
    std::string rtti;
    std::string rtti_contains;
    std::optional<int32_t> tag;
    int max_depth = 16;
    size_t limit = 256;
};

struct UiTreeStatus {
    bool bound = false;
    bool csb_hook_installed = false;
    bool factories_ready = false;
    size_t indexed_rtti_vtables = 0;
    size_t active_csb_patches = 0;
    size_t total_csb_loads = 0;
};

/**
 * Universal Cocos2d-x Scene Graph Inspector, .csb Load Patcher & Declarative UI Surgery Service.
 *
 * Capabilities:
 *  - Scene Graph Inspection & Surgery (100% VTable + Direct-Call: works on ARM64 AND Houdini):
 *    * Inspects any live Cocos2d-x Node/Widget/Layout/Scene across MainMenu, SongSelect, Results,
 *      TopBar, Dialogs, PauseLayer, StorySceneV2, VNScene, PartnerSelectDialog, GameScene.
 *    * Exact C++ RTTI class identification (`vtable -> mangled_name`) and transitive inheritance
 *      checks (`is_widget`, `is_layout`, `is_text`).
 *    * Path queries (`"panel/buttons/@ui::Button[0]"`, `"#1001"`, `"*"`), recursive tree dumps,
 *      safe re-parenting, native `Widget::clone()`, native `Widget::addClickEventListener` injection,
 *      and managed creation of `Node`, `ui::Layout`, `ClippingNode`, and `ui::Scale9Sprite`.
 *  - `.csb` Load Patcher (Chained via NativeHookRegistry on `CSLoader::createNode 0x0D7A080`):
 *    * Declarative rule patches (zero Lua overhead) + imperative Lua/C++ callbacks invoked immediately
 *      as every `.csb` layout is constructed across the entire game.
 */
class UiTreeService : public IUiTreePort {
public:
    /* RAII guard to bypass CSB load callbacks/recording during internal engine calls (e.g. donor Dialog.csb). */
    struct ScopedCsbBypass {
        ScopedCsbBypass() noexcept;
        ~ScopedCsbBypass() noexcept;
        ScopedCsbBypass(const ScopedCsbBypass&) = delete;
        ScopedCsbBypass& operator=(const ScopedCsbBypass&) = delete;
    };

    UiTreeService(CocosBridge* ui = nullptr, core::ILogger* logger = nullptr);
    ~UiTreeService() override;

    UiTreeService(const UiTreeService&) = delete;
    UiTreeService& operator=(const UiTreeService&) = delete;

    /* Binds RTTI vtable reverse-index, direct factories, and ModBus ("ark:ui_tree"). */
    void set_bindings(std::shared_ptr<const bindings::ResolvedBindings> bindings) {
        bindings_.set(std::move(bindings));
    }
    void set_tween_engine(TweenEngine* tween) noexcept { tween_ = tween; }
    void set_layout_engine(LayoutEngine* layout) noexcept { layout_ = layout; }
    bool bind_host(const core::IBinaryImage& image,
                   const core::RttiResolver& rtti,
                   core::ModBus* mod_bus = nullptr);

    /* Optionally installs chained inline hook on CSLoader::createNode (0x0D7A080) on ARM64. */
    bool install_csb_hook(const core::IBinaryImage& image, core::NativeHookRegistry& hooks);

    void unbind();

    [[nodiscard]] bool is_ready() const noexcept { return bound_; }
    [[nodiscard]] bool is_csb_hook_installed() const noexcept { return csb_hook_installed_; }
    [[nodiscard]] UiTreeStatus status() const;

    /* Running scene & RTTI identification */
    [[nodiscard]] void* get_running_scene_raw() const;
    [[nodiscard]] ArkNodeHandle get_running_scene_handle() const override;
    [[nodiscard]] std::string identify_rtti_class(const void* cocos_node) const override;
    [[nodiscard]] bool is_widget_node(const void* cocos_node) const;
    [[nodiscard]] bool is_layout_node(const void* cocos_node) const;
    [[nodiscard]] bool is_text_node(const void* cocos_node) const;

    /* Inspection, traversal & querying */
    [[nodiscard]] bool inspect_raw(void* cocos_node, ArkUiNodeInfo& out_info) const;
    [[nodiscard]] std::optional<UiNodeSnapshot> inspect(ArkNodeHandle handle) const;
    [[nodiscard]] std::vector<UiTreeDumpEntry> dump_tree(ArkNodeHandle root, int max_depth = 8) const override;
    [[nodiscard]] void* find_by_path_raw(void* root, std::string_view path_expr) const;
    [[nodiscard]] ArkNodeHandle find_by_path(ArkNodeHandle root, std::string_view path_expr) const;
    [[nodiscard]] void* find_by_tag_raw(void* root, int32_t tag, int max_depth = 16) const;
    [[nodiscard]] void* find_by_rtti_raw(void* root, std::string_view rtti_substr, int max_depth = 16) const;
    [[nodiscard]] std::vector<ArkNodeHandle> find_all(ArkNodeHandle root, const UiTreeQuery& query) const;

    /* Semantic Node-ID layer (`ark.node-ids`) & Visual Node Tree Inspector backend */
    bool set_node_id_raw(void* cocos_node, void* owner_scene, std::string_view node_id) override;
    bool set_node_id(ArkNodeHandle handle, std::string_view node_id) override;
    ArkNodeHandle draw_inspector_highlight(ArkNodeHandle root, const NodeBounds& bounds) override;
    [[nodiscard]] std::string get_node_id_raw(void* cocos_node) const;
    [[nodiscard]] std::string get_node_id(ArkNodeHandle handle) const override;
    [[nodiscard]] ArkNodeHandle get_by_id(std::string_view node_id,
                                          ArkNodeHandle root = kInvalidNodeHandle) const override;
    [[nodiscard]] std::vector<UiNodeIdEntry> list_node_ids(ArkNodeHandle root = kInvalidNodeHandle) const;
    [[nodiscard]] std::optional<UiHitTestResult> hit_test_node(float design_x,
                                                               float design_y,
                                                               ArkNodeHandle root = kInvalidNodeHandle) const override;
    void inject_scene_node_ids(std::string_view scene_name, ArkNodeHandle root_handle);
    void inject_csb_node_ids(std::string_view csb_path, void* root_node, void* owner_scene);
    void on_scene_will_exit(void* scene_ptr);
    void on_raw_node_invalidated(void* raw_node);
    void on_node_invalidated(ArkNodeHandle handle, void* raw_node);
    void* get_or_create_field(ArkNodeHandle handle, std::string_view owner, std::string_view key,
                              size_t size, size_t alignment, NodeFieldsStore::Construct construct,
                              NodeFieldsStore::Destroy destroy, void* context, bool lua = false) override;
    void clear_fields() { fields_.clear(); }
    void set_shadow_vtables(core::ShadowVTableManager* shadow) { shadow_ = shadow; }
    bool track_node_lifetime(void* node) override;
    void track_class_node(void* node);
    void track_existing_class_nodes() override;

    /* Safe scene-graph surgery & widget control */
    bool reparent_raw(void* cocos_node, void* new_parent, int32_t z_order) const;
    bool reparent(ArkNodeHandle node, ArkNodeHandle new_parent, int32_t z_order) const;
    [[nodiscard]] void* clone_widget_raw(void* cocos_widget) const;
    [[nodiscard]] ArkNodeHandle clone_widget(std::string_view mod_id,
                                             ArkNodeHandle widget,
                                             ArkNodeHandle target_parent,
                                             int32_t z_order = 0) const;

    bool set_name_raw(void* cocos_node, std::string_view name) const;
    bool set_name(ArkNodeHandle h, std::string_view name) const;
    bool set_tag_raw(void* cocos_node, int32_t tag) const;
    bool set_tag(ArkNodeHandle h, int32_t tag) const;
    bool set_skew_raw(void* cocos_node, float skew_x, float skew_y) const;
    bool set_skew(ArkNodeHandle h, float skew_x, float skew_y) const;
    bool set_cascade_color(ArkNodeHandle h, bool enabled) const;
    bool remove_all_children(ArkNodeHandle h, bool cleanup = true) const;

    bool set_widget_enabled_raw(void* cocos_widget, bool enabled) const;
    bool set_widget_enabled(ArkNodeHandle h, bool enabled) const;
    bool set_widget_touch_enabled_raw(void* cocos_widget, bool enabled) const;
    bool set_widget_touch_enabled(ArkNodeHandle h, bool enabled) const;
    bool set_widget_swallow_touches(ArkNodeHandle h, bool swallow) const;

    bool set_layout_clipping_raw(void* cocos_layout, bool enabled) const;
    bool set_layout_clipping(ArkNodeHandle h, bool enabled) const;
    bool set_layout_type(ArkNodeHandle h, int32_t layout_type) const;
    bool force_do_layout(ArkNodeHandle h) const;

    /* Managed native container / layout / clipping / 9-slice creation */
    [[nodiscard]] void* create_node_raw() const;
    [[nodiscard]] void* create_layout_raw(float width, float height, bool clipping) const;
    [[nodiscard]] void* create_clipping_node_raw(void* stencil_node) const;
    [[nodiscard]] void* create_scale9_sprite_raw() const;

    [[nodiscard]] ArkNodeHandle create_container(std::string_view mod_id,
                                                 ArkNodeHandle parent,
                                                 int32_t z_order = 0) const;
    [[nodiscard]] ArkNodeHandle create_layout(std::string_view mod_id,
                                              ArkNodeHandle parent,
                                              float width,
                                              float height,
                                              bool clipping = false,
                                              int32_t z_order = 0) const;
    [[nodiscard]] ArkNodeHandle create_clipping_node(std::string_view mod_id,
                                                     ArkNodeHandle parent,
                                                     ArkNodeHandle stencil_handle = kInvalidNodeHandle,
                                                     int32_t z_order = 0) const;
    [[nodiscard]] ArkNodeHandle create_scale9_sprite(std::string_view mod_id,
                                                     ArkNodeHandle parent,
                                                     int32_t z_order = 0) const;

    /* Declarative & imperative .csb load patching */
    using ManagedCsbCallback = std::function<void(std::string_view csb_path, ArkNodeHandle root_handle)>;

    uint64_t register_native_csb_callback(std::string_view mod_id,
                                          std::string_view path_pattern,
                                          int32_t priority,
                                          ArkCsbLoadCallback cb,
                                          void* user_data);
    uint64_t register_managed_csb_callback(std::string_view mod_id,
                                           std::string_view path_pattern,
                                           int32_t priority,
                                           ManagedCsbCallback cb);
    uint64_t register_declarative_csb_patch(std::string_view mod_id,
                                            std::string_view path_pattern,
                                            int32_t priority,
                                            std::vector<CsbPatchOp> ops) override;
    bool unregister_csb_patch(std::string_view mod_id, uint64_t handle) override;
    size_t unregister_mod(std::string_view mod_id) override;

    /* Public entry point also usable by tests & scene-enter fallback */
    void on_csb_loaded(std::string_view csb_path, void* root_node, void* owner_scene = nullptr);
    [[nodiscard]] std::vector<std::string> recent_csb_loads() const;

    /* Exposed for hook trampoline */
    static void* hook_csloader_create_node(const void* filename_game_str);

private:
    struct CsbPatchEntry {
        uint64_t handle = 0;
        std::string owner_mod_id;
        std::string pattern;
        int32_t priority = 0;
        ArkCsbLoadCallback native_cb = nullptr;
        void* native_ud = nullptr;
        ManagedCsbCallback managed_cb;
        std::vector<CsbPatchOp> declarative_ops;
    };

    void init_exported_api_table();
    static bool pattern_matches(std::string_view pattern, std::string_view csb_path);
    void apply_declarative_ops(void* root_node, void* owner_scene, const std::vector<CsbPatchOp>& ops) const;
    std::vector<void*> get_raw_children(void* cocos_node) const;
    std::string get_raw_name(void* cocos_node) const;
    [[nodiscard]] bool can_read_native_node_layout() const noexcept;
    [[nodiscard]] bool is_raw_node_live_in_tree(void* raw, void* owner_scene) const;
    [[nodiscard]] void* resolve_live_raw(ArkNodeHandle h) const;
    void log(ArkLogLevel level, std::string_view msg) const;

    CocosBridge* ui_ = nullptr;
    TweenEngine* tween_ = nullptr;
    LayoutEngine* layout_ = nullptr;
    core::ILogger* logger_ = nullptr;
    core::ModBus* mod_bus_ = nullptr;
    core::NativeHookRegistry* hooks_ = nullptr;
    bindings::BindingsHolder bindings_{};

    bool bound_ = false;
    bool csb_hook_installed_ = false;
    ArkHookResult csb_hook_reg_{};
    std::atomic<void* const*> next_csloader_create_node_{nullptr};

    uintptr_t director_inst_addr_ = 0;
    uintptr_t ref_retain_addr_ = 0;
    uintptr_t ref_release_addr_ = 0;
    uintptr_t node_create_addr_ = 0;
    uintptr_t layout_create_addr_ = 0;
    uintptr_t clipping_create_addr_ = 0;
    uintptr_t clipping_create_stencil_addr_ = 0;
    uintptr_t scale9_create_addr_ = 0;
    uintptr_t widget_clone_addr_ = 0;
    uintptr_t text_get_string_addr_ = 0;

    std::unordered_map<uintptr_t, std::string> vtable_to_class_;
    std::unordered_set<uintptr_t> widget_vtables_;
    std::unordered_set<uintptr_t> layout_vtables_;
    std::unordered_set<uintptr_t> text_vtables_;

    [[nodiscard]] uintptr_t canonical_vptr(const void* node) const;

    NodeFieldsStore fields_;
    core::ShadowVTableManager* shadow_ = nullptr;
    const core::RttiResolver* native_rtti_ = nullptr;
    ArkUiTreeAPI exported_api_{};

    mutable std::mutex mutex_;
    std::vector<CsbPatchEntry> csb_patches_;
    std::deque<std::string> recent_csb_loads_;
    uint64_t next_patch_handle_ = 1;
    size_t total_csb_loads_ = 0;
    std::unordered_map<void*, std::string> raw_to_node_id_;
    std::unordered_map<void*, std::unordered_map<std::string, void*>> scene_node_ids_;
    core::ServiceInstanceSlot<UiTreeService>::Guard active_guard_;
};

} // namespace ark::runtime
