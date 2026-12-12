#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "ui_service/ui_bridge_port.hpp"

namespace ark::runtime {

struct CsbPatchOp {
    std::string path; /* Relative path from CSB root ("" or "." = root itself) */
    std::optional<bool> visible;
    std::optional<float> x;
    std::optional<float> y;
    std::optional<float> offset_x;
    std::optional<float> offset_y;
    std::optional<float> scale_x;
    std::optional<float> scale_y;
    std::optional<float> rotation;
    std::optional<float> skew_x;
    std::optional<float> skew_y;
    std::optional<float> anchor_x;
    std::optional<float> anchor_y;
    std::optional<float> width;
    std::optional<float> height;
    std::optional<uint8_t> opacity;
    std::optional<Color3u8> color;
    std::optional<int32_t> z_order;
    std::optional<int32_t> tag;
    std::optional<std::string> rename;
    std::optional<std::string> text;
    std::optional<std::string> texture;
    std::optional<bool> widget_enabled;
    std::optional<bool> touch_enabled;
    std::optional<bool> clipping;
    bool remove = false;
};

struct UiTreeDumpEntry {
    ArkNodeHandle handle = kInvalidNodeHandle;
    int depth = 0;
    std::string path;
    std::string name;
    std::string node_id;
    std::string rtti_class;
    int32_t tag = -1;
    bool visible = true;
    float x = 0.0f;
    float y = 0.0f;
    float width = 0.0f;
    float height = 0.0f;
};

struct UiHitTestResult {
    ArkNodeHandle handle = kInvalidNodeHandle;
    std::string node_id;
    std::string name;
    std::string rtti_class;
    int32_t z_order = 0;
    int depth = 0;
    float cx = 0.0f;
    float cy = 0.0f;
    float width = 0.0f;
    float height = 0.0f;
    bool visible = true;
};

/**
 * Narrow Pure-Virtual Service Port for Declarative `.csb` Load Patching,
 * Semantic Node IDs, Tree Inspection & Object Lifetime Tracking (`ui_bridge`).
 */
class IUiTreePort {
public:
    static constexpr std::string_view kPortName = "IUiTreePort";

    using FieldConstructFn = bool (*)(void*, void*);
    using FieldDestroyFn = void (*)(void*);

    virtual ~IUiTreePort() = default;

    virtual uint64_t register_declarative_csb_patch(std::string_view mod_id,
                                                    std::string_view path_pattern,
                                                    int32_t priority,
                                                    std::vector<CsbPatchOp> ops) = 0;
    virtual bool unregister_csb_patch(std::string_view mod_id, uint64_t handle) = 0;
    virtual size_t unregister_mod(std::string_view mod_id) = 0;

    [[nodiscard]] virtual ArkNodeHandle get_running_scene_handle() const = 0;
    [[nodiscard]] virtual std::string identify_rtti_class(const void* cocos_node) const = 0;
    [[nodiscard]] virtual std::vector<UiTreeDumpEntry> dump_tree(ArkNodeHandle root, int max_depth = 8) const = 0;
    virtual bool set_node_id_raw(void* cocos_node, void* owner_scene, std::string_view node_id) = 0;
    virtual bool set_node_id(ArkNodeHandle handle, std::string_view node_id) = 0;
    virtual ArkNodeHandle draw_inspector_highlight(ArkNodeHandle root, const NodeBounds& bounds) = 0;
    [[nodiscard]] virtual std::string get_node_id(ArkNodeHandle handle) const = 0;
    [[nodiscard]] virtual ArkNodeHandle get_by_id(std::string_view node_id,
                                                  ArkNodeHandle root = kInvalidNodeHandle) const = 0;
    [[nodiscard]] virtual std::optional<UiHitTestResult> hit_test_node(
        float design_x, float design_y, ArkNodeHandle root = kInvalidNodeHandle) const = 0;
    virtual void* get_or_create_field(ArkNodeHandle handle, std::string_view owner, std::string_view key,
                                      size_t size, size_t alignment, FieldConstructFn construct,
                                      FieldDestroyFn destroy, void* context, bool lua = false) = 0;
    virtual bool track_node_lifetime(void* node) = 0;
    virtual void track_existing_class_nodes() = 0;
};

} // namespace ark::runtime
