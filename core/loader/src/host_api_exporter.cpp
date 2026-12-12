#include "ark/core/host_api_exporter.hpp"

#include <algorithm>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

#include "ark/core/aot_static_bridge.hpp"
#include "ark/core/binding_profile.hpp"
#include "ark/core/json.hpp"
#include "ark/core/loader.hpp"
#include "ark/core/manifest.hpp"
#include "ark/core/signature_resolver.hpp"
#include "ark_abi_assertions.h"

struct ArkJsonDoc {
    struct FlatNode {
        const ark::core::json::JsonVal* val = nullptr;
        std::vector<ArkJsonNodeId> children;
    };
    ark::core::json::JsonVal root_val;
    std::vector<FlatNode> nodes; // Index 0 is ARK_JSON_INVALID_NODE; index 1 is root.
};

namespace {

ArkJsonNodeId index_json_subtree(const ark::core::json::JsonVal& val,
                                 std::vector<ArkJsonDoc::FlatNode>& nodes) {
    const ArkJsonNodeId id = static_cast<ArkJsonNodeId>(nodes.size());
    nodes.push_back(ArkJsonDoc::FlatNode{&val, {}});
    if (const auto* arr = val.as_arr()) {
        std::vector<ArkJsonNodeId> kids;
        kids.reserve(arr->size());
        for (const auto& elem : *arr) {
            kids.push_back(index_json_subtree(elem, nodes));
        }
        nodes[id].children = std::move(kids);
    } else if (const auto* obj = val.as_obj()) {
        std::vector<ArkJsonNodeId> kids;
        kids.reserve(obj->size());
        for (const auto& kv : *obj) {
            kids.push_back(index_json_subtree(kv.second, nodes));
        }
        nodes[id].children = std::move(kids);
    }
    return id;
}

const ArkJsonDoc::FlatNode* lookup_json_node(const ArkJsonDoc* doc, ArkJsonNodeId node) noexcept {
    if (!doc || node == ARK_JSON_INVALID_NODE || node >= doc->nodes.size()) return nullptr;
    const auto& entry = doc->nodes[node];
    return entry.val ? &entry : nullptr;
}

void copy_json_error(char* out_err, size_t err_cap, std::string_view msg) noexcept {
    if (!out_err || err_cap == 0) return;
    const size_t n = std::min(msg.size(), err_cap - 1u);
    if (n > 0) std::memcpy(out_err, msg.data(), n);
    out_err[n] = '\0';
}

} // namespace

namespace ark::core {

HostApiExporter::HostApiExporter() {
    /* ADR-005: Minimal C-ABI v2.0 bootstrap nucleus (18 methods, hard-frozen) */
    host_api_ = {};
    host_api_.api_version = ARK_API_VERSION_PACKED;
    host_api_.struct_size = sizeof(ArkHostAPI);

    host_api_.log = [](ArkLogLevel level, const char* tag, const char* msg) {
        if (auto* self = ArkLoader::active_instance()) {
            self->log_message(level, tag ? tag : "Mod", msg ? msg : "");
        }
    };

    host_api_.get_mod_id = [](const ArkModContext* ctx) -> const char* {
        auto* self = ArkLoader::active_instance();
        auto rec = self ? self->contexts().resolve(ctx) : nullptr;
        return rec ? rec->mod_id.c_str() : nullptr;
    };

    host_api_.get_mod_data_dir = [](const ArkModContext* ctx) -> const char* {
        auto* self = ArkLoader::active_instance();
        auto rec = self ? self->contexts().resolve(ctx) : nullptr;
        return rec ? rec->data_dir.c_str() : nullptr;
    };

    host_api_.get_sandbox_mode = []() -> ArkSandboxMode {
        auto* self = ArkLoader::active_instance();
        return self ? self->sandbox_mode() : ARK_SANDBOX_STANDARD;
    };

    host_api_.get_network_mode = []() -> ArkNetworkMode {
        auto* self = ArkLoader::active_instance();
        return self ? self->network_mode() : ARK_NET_MODE_OFFICIAL;
    };

    host_api_.get_mods_root_dir = []() -> const char* {
        auto* self = ArkLoader::active_instance();
        return self ? self->mods_root_dir().c_str() : "";
    };

    host_api_.get_cache_dir = []() -> const char* {
        auto* self = ArkLoader::active_instance();
        return self ? self->cache_dir().c_str() : "";
    };

    host_api_.get_game_build_id = []() -> const char* {
        auto* self = ArkLoader::active_instance();
        return self ? self->game_build_id().c_str() : "";
    };

    host_api_.is_safe_mode = []() -> bool {
        auto* self = ArkLoader::active_instance();
        return self && self->is_safe_mode();
    };

    host_api_.export_mod_api = [](const ArkModContext* ctx,
                                  const char* api_name,
                                  uint32_t api_version,
                                  const void* api_table,
                                  uint32_t struct_size) -> bool {
        auto* self = ArkLoader::active_instance();
        auto rec = self ? self->contexts().resolve(ctx) : nullptr;
        if (!rec || !api_name) return false;
        return self->mod_bus().export_native_api(
            rec->api_namespace, api_name, api_version, api_table, struct_size, rec->mod_id);
    };

    host_api_.import_mod_api = [](const char* owner_mod_id,
                                  const char* api_name,
                                  uint32_t min_api_version,
                                  ArkModApiExport* out_export) -> bool {
        auto* self = ArkLoader::active_instance();
        if (!self || !owner_mod_id || !api_name || !out_export) return false;
        return self->mod_bus().import_native_api(owner_mod_id, api_name, min_api_version, out_export);
    };

    host_api_.unexport_mod_api = [](const ArkModContext* ctx, const char* api_name) -> bool {
        auto* self = ArkLoader::active_instance();
        auto rec = self ? self->contexts().resolve(ctx) : nullptr;
        if (!rec || !api_name) return false;
        return self->mod_bus().unexport_native_api(rec->api_namespace, api_name, rec->mod_id);
    };

    host_api_.publish_mod_event = [](const ArkModContext* ctx,
                                     const char* topic,
                                     const char* payload_json) -> bool {
        auto* self = ArkLoader::active_instance();
        auto rec = self ? self->contexts().resolve(ctx) : nullptr;
        if (!rec || !topic) return false;
        self->mod_bus().publish(rec->mod_id, topic, payload_json ? payload_json : "");
        return true;
    };

    host_api_.subscribe_mod_event = [](const ArkModContext* ctx,
                                       const char* topic,
                                       ArkModBusCallback cb,
                                       void* user_data) -> uint64_t {
        auto* self = ArkLoader::active_instance();
        auto rec = self ? self->contexts().resolve(ctx) : nullptr;
        if (!rec || !topic || !cb) return 0;
        return self->mod_bus().subscribe_c(rec->mod_id, topic, cb, user_data);
    };

    host_api_.unsubscribe_mod_event = [](const ArkModContext* ctx, uint64_t sub_handle) {
        auto* self = ArkLoader::active_instance();
        auto rec = self ? self->contexts().resolve(ctx) : nullptr;
        if (rec && sub_handle != 0) {
            self->mod_bus().unsubscribe(sub_handle, rec->mod_id);
        }
    };

    host_api_.publish_binary_event = [](const ArkModContext* ctx,
                                        const char* topic,
                                        uint32_t type_tag,
                                        const void* payload_data,
                                        uint32_t struct_size) -> bool {
        auto* self = ArkLoader::active_instance();
        auto rec = self ? self->contexts().resolve(ctx) : nullptr;
        if (!rec || !topic) return false;
        if (struct_size > 0 && !payload_data) return false;
        (void)self->mod_bus().publish_binary(rec->mod_id, topic, type_tag, payload_data, struct_size);
        return true;
    };

    host_api_.subscribe_binary_event = [](const ArkModContext* ctx,
                                          const char* topic,
                                          ArkModBinaryEventCallback cb,
                                          void* user_data) -> uint64_t {
        auto* self = ArkLoader::active_instance();
        auto rec = self ? self->contexts().resolve(ctx) : nullptr;
        if (!rec || !topic || !cb) return 0;
        return self->mod_bus().subscribe_binary_c(rec->mod_id, topic, cb, user_data);
    };

    host_api_.unsubscribe_binary_event = [](const ArkModContext* ctx, uint64_t sub_handle) {
        auto* self = ArkLoader::active_instance();
        auto rec = self ? self->contexts().resolve(ctx) : nullptr;
        if (rec && sub_handle != 0) {
            self->mod_bus().unsubscribe_binary(sub_handle, rec->mod_id);
        }
    };

    /* Layered Host ModBus Service 1: ark:vfs (ArkHostVfsAPI) */
    host_vfs_api_ = {};
    host_vfs_api_.api_version = ARK_HOST_VFS_API_VERSION;
    host_vfs_api_.struct_size = sizeof(ArkHostVfsAPI);

    host_vfs_api_.mount_file = [](const ArkModContext* ctx, int32_t priority,
                                  const char* virtual_path, const char* host_file_path) -> bool {
        auto* self = ArkLoader::active_instance();
        auto rec = self ? self->contexts().resolve(ctx) : nullptr;
        if (!rec || !virtual_path || !host_file_path ||
            (rec->capabilities & ARK_CAP_VFS_OVERLAY) == 0) {
            return false;
        }
        return self->vfs().mount_file(rec->mod_id, priority, virtual_path, host_file_path);
    };

    host_vfs_api_.mount_directory = [](const ArkModContext* ctx, int32_t priority,
                                       const char* virtual_prefix, const char* host_dir_path) -> bool {
        auto* self = ArkLoader::active_instance();
        auto rec = self ? self->contexts().resolve(ctx) : nullptr;
        if (!rec || !host_dir_path || (rec->capabilities & ARK_CAP_VFS_OVERLAY) == 0) {
            return false;
        }
        return self->vfs().mount_directory(rec->mod_id, priority,
                                           virtual_prefix ? virtual_prefix : "",
                                           host_dir_path);
    };

    host_vfs_api_.unmount_mod = [](const ArkModContext* ctx) {
        auto* self = ArkLoader::active_instance();
        auto rec = self ? self->contexts().resolve(ctx) : nullptr;
        if (rec) {
            self->vfs().unmount_mod(rec->mod_id);
        }
    };

    host_vfs_api_.mount_file_scoped = [](const ArkModContext* ctx,
                                         const char* sub_owner,
                                         int32_t priority,
                                         const char* virtual_path,
                                         const char* host_file_path) -> bool {
        auto* self = ArkLoader::active_instance();
        if (!self || !ctx || !sub_owner || !sub_owner[0] || !virtual_path || !host_file_path) {
            return false;
        }
        std::string scoped_owner;
        if (!self->contexts().register_scoped_vfs_owner(ctx, sub_owner, scoped_owner)) {
            return false;
        }
        return self->vfs().mount_file(scoped_owner, priority, virtual_path, host_file_path);
    };

    host_vfs_api_.unmount_scoped = [](const ArkModContext* ctx, const char* sub_owner) {
        auto* self = ArkLoader::active_instance();
        if (!self || !ctx || !sub_owner || !sub_owner[0]) return;
        std::string scoped_owner;
        if (!self->contexts().unregister_scoped_vfs_owner(ctx, sub_owner, scoped_owner)) {
            return;
        }
        self->vfs().unmount_mod(scoped_owner);
    };

    host_vfs_api_.mount_directory_scoped = [](const ArkModContext* ctx,
                                              const char* sub_owner,
                                              int32_t priority,
                                              const char* virtual_prefix,
                                              const char* host_dir_path) -> bool {
        auto* self = ArkLoader::active_instance();
        if (!self || !ctx || !sub_owner || !sub_owner[0] || !host_dir_path) {
            return false;
        }
        std::string scoped_owner;
        if (!self->contexts().register_scoped_vfs_owner(ctx, sub_owner, scoped_owner)) {
            return false;
        }
        return self->vfs().mount_directory(scoped_owner, priority,
                                           virtual_prefix ? virtual_prefix : "",
                                           host_dir_path);
    };

    host_vfs_api_.unmount_directory = [](const ArkModContext* ctx, const char* virtual_prefix) -> bool {
        auto* self = ArkLoader::active_instance();
        auto rec = self ? self->contexts().resolve(ctx) : nullptr;
        if (!rec || (rec->capabilities & ARK_CAP_VFS_OVERLAY) == 0) {
            return false;
        }
        return self->vfs().unmount_directory(rec->mod_id, virtual_prefix ? virtual_prefix : "");
    };

    host_vfs_api_.add_rewrite_rule = [](const ArkModContext* ctx,
                                        const ArkVfsRewriteRuleSpec* spec,
                                        char* out_err,
                                        size_t out_err_cap) -> uint64_t {
        auto copy_err = [&](std::string_view msg) {
            if (!out_err || out_err_cap == 0) return;
            const size_t n = std::min(msg.size(), out_err_cap - 1);
            if (n > 0) std::memcpy(out_err, msg.data(), n);
            out_err[n] = '\0';
        };
        auto* self = ArkLoader::active_instance();
        auto rec = self ? self->contexts().resolve(ctx) : nullptr;
        if (!rec || (rec->capabilities & ARK_CAP_VFS_OVERLAY) == 0) {
            copy_err("Missing vfs_overlay capability");
            return 0;
        }
        if (!spec || spec->struct_size < sizeof(ArkVfsRewriteRuleSpec) || !spec->pattern || !spec->target) {
            copy_err("Invalid ArkVfsRewriteRuleSpec");
            return 0;
        }
        std::string owner = rec->mod_id;
        if (spec->scope && spec->scope[0] != '\0') {
            if (!self->contexts().register_scoped_vfs_owner(ctx, spec->scope, owner)) {
                copy_err("Invalid VFS scope");
                return 0;
            }
        }
        VfsRewriteRuleSpec native;
        native.mod_id = std::move(owner);
        native.priority = spec->priority;
        native.match_mode = spec->match_mode <= 2
                                ? static_cast<VfsRewriteMatchMode>(spec->match_mode)
                                : VfsRewriteMatchMode::Glob;
        native.pattern = spec->pattern;
        native.target = spec->target;
        if (spec->excludes && spec->exclude_count > 0) {
            native.excludes.reserve(spec->exclude_count);
            for (size_t i = 0; i < spec->exclude_count; ++i) {
                if (spec->excludes[i] && spec->excludes[i][0] != '\0') {
                    native.excludes.emplace_back(spec->excludes[i]);
                }
            }
        }
        if (spec->scene_filters && spec->scene_filter_count > 0) {
            native.scene_filters.reserve(spec->scene_filter_count);
            for (size_t i = 0; i < spec->scene_filter_count; ++i) {
                if (spec->scene_filters[i] && spec->scene_filters[i][0] != '\0') {
                    native.scene_filters.emplace_back(spec->scene_filters[i]);
                }
            }
        }
        std::string err;
        const uint64_t id = self->vfs().add_rewrite_rule(std::move(native), &err);
        if (id == 0 && !err.empty()) copy_err(err);
        return id;
    };

    host_vfs_api_.remove_rewrite_rule = [](const ArkModContext* ctx, uint64_t rule_id) -> bool {
        auto* self = ArkLoader::active_instance();
        auto rec = self ? self->contexts().resolve(ctx) : nullptr;
        if (!rec || (rec->capabilities & ARK_CAP_VFS_OVERLAY) == 0) {
            return false;
        }
        return self->vfs().remove_rewrite_rule(rec->mod_id, rule_id);
    };

    host_vfs_api_.clear_rewrite_scope = [](const ArkModContext* ctx, const char* sub_owner) -> size_t {
        auto* self = ArkLoader::active_instance();
        auto rec = self ? self->contexts().resolve(ctx) : nullptr;
        if (!rec || (rec->capabilities & ARK_CAP_VFS_OVERLAY) == 0) {
            return 0;
        }
        if (!sub_owner || sub_owner[0] == '\0') {
            return self->vfs().clear_rewrite_scope(rec->mod_id);
        }
        return self->vfs().clear_rewrite_scope(rec->mod_id + ":" + std::string(sub_owner));
    };

    host_vfs_api_.list_assets = [](const char* virtual_prefix,
                                   bool recursive,
                                   bool include_apk,
                                   bool include_vfs,
                                   ArkVfsAssetVisitor visitor,
                                   void* user_data) -> size_t {
        auto* self = ArkLoader::active_instance();
        if (!self) return 0;
        VfsListOptions opts;
        opts.recursive = recursive;
        opts.include_apk = include_apk;
        opts.include_vfs = include_vfs;
        const auto items = self->vfs().list_assets(virtual_prefix ? virtual_prefix : "", opts);
        if (!visitor) return items.size();
        size_t visited = 0;
        for (const auto& item : items) {
            ++visited;
            if (!visitor(item.c_str(), user_data)) break;
        }
        return visited;
    };

    /* Layered Host ModBus Service 2: ark:lifecycle (ArkHostLifecycleAPI) */
    host_lifecycle_api_ = {};
    host_lifecycle_api_.api_version = ARK_HOST_LIFECYCLE_API_VERSION;
    host_lifecycle_api_.struct_size = sizeof(ArkHostLifecycleAPI);

    host_lifecycle_api_.subscribe_scene_enter = [](const ArkModContext* ctx,
                                                   ArkSceneCallback cb,
                                                   void* user_data) -> uint64_t {
        auto* self = ArkLoader::active_instance();
        auto rec = self ? self->contexts().resolve(ctx) : nullptr;
        auto* bridge = self ? self->native_event_bridge() : nullptr;
        if (!rec || !bridge || !cb) return 0;
        return bridge->subscribe_scene_enter(rec->owner_id, rec->mod_id, cb, user_data);
    };

    host_lifecycle_api_.unsubscribe_scene_enter = [](const ArkModContext* ctx, uint64_t handle) {
        auto* self = ArkLoader::active_instance();
        auto rec = self ? self->contexts().resolve(ctx) : nullptr;
        auto* bridge = self ? self->native_event_bridge() : nullptr;
        if (!rec || !bridge || handle == 0) return;
        bridge->unsubscribe_scene_enter(rec->owner_id, handle);
    };

    host_lifecycle_api_.subscribe_scene_init = [](const ArkModContext* ctx,
                                                   ArkSceneCallback cb,
                                                   void* user_data) -> uint64_t {
        auto* self = ArkLoader::active_instance();
        auto rec = self ? self->contexts().resolve(ctx) : nullptr;
        auto* bridge = self ? self->native_event_bridge() : nullptr;
        if (!rec || !bridge || !cb) return 0;
        return bridge->subscribe_scene_init(rec->owner_id, rec->mod_id, cb, user_data);
    };

    host_lifecycle_api_.unsubscribe_scene_init = [](const ArkModContext* ctx, uint64_t handle) {
        auto* self = ArkLoader::active_instance();
        auto rec = self ? self->contexts().resolve(ctx) : nullptr;
        auto* bridge = self ? self->native_event_bridge() : nullptr;
        if (!rec || !bridge || handle == 0) return;
        bridge->unsubscribe_scene_init(rec->owner_id, handle);
    };

    host_lifecycle_api_.subscribe_scene_exit = [](const ArkModContext* ctx,
                                                  ArkSceneCallback cb,
                                                  void* user_data) -> uint64_t {
        auto* self = ArkLoader::active_instance();
        auto rec = self ? self->contexts().resolve(ctx) : nullptr;
        auto* bridge = self ? self->native_event_bridge() : nullptr;
        if (!rec || !bridge || !cb) return 0;
        return bridge->subscribe_scene_exit(rec->owner_id, rec->mod_id, cb, user_data);
    };

    host_lifecycle_api_.unsubscribe_scene_exit = [](const ArkModContext* ctx, uint64_t handle) {
        auto* self = ArkLoader::active_instance();
        auto rec = self ? self->contexts().resolve(ctx) : nullptr;
        auto* bridge = self ? self->native_event_bridge() : nullptr;
        if (!rec || !bridge || handle == 0) return;
        bridge->unsubscribe_scene_exit(rec->owner_id, handle);
    };

    host_lifecycle_api_.is_scene_handle_valid = [](ArkSceneHandle handle) -> bool {
        auto* self = ArkLoader::active_instance();
        return self && self->is_scene_handle_valid(handle);
    };

    host_lifecycle_api_.subscribe_frame_tick = [](const ArkModContext* ctx,
                                                  ArkFrameTickCallback cb,
                                                  void* user_data) -> uint64_t {
        auto* self = ArkLoader::active_instance();
        auto rec = self ? self->contexts().resolve(ctx) : nullptr;
        auto* bridge = self ? self->native_event_bridge() : nullptr;
        if (!rec || !bridge || !cb) return 0;
        return bridge->subscribe_frame_tick(rec->owner_id, rec->mod_id, cb, user_data);
    };

    host_lifecycle_api_.unsubscribe_frame_tick = [](const ArkModContext* ctx, uint64_t handle) {
        auto* self = ArkLoader::active_instance();
        auto rec = self ? self->contexts().resolve(ctx) : nullptr;
        auto* bridge = self ? self->native_event_bridge() : nullptr;
        if (!rec || !bridge || handle == 0) return;
        bridge->unsubscribe_frame_tick(rec->owner_id, handle);
    };

    /* Layered Host ModBus Service 3: ark:hook (ArkHostHookAPI) */
    host_hook_api_ = {};
    host_hook_api_.api_version = ARK_HOST_HOOK_API_VERSION;
    host_hook_api_.struct_size = sizeof(ArkHostHookAPI);

    host_hook_api_.get_host_image_base = [](const ArkModContext* ctx) -> uintptr_t {
        auto* self = ArkLoader::active_instance();
        auto rec = self ? self->contexts().resolve(ctx) : nullptr;
        if (!rec || !self->image() || (rec->capabilities & ARK_CAP_NATIVE_HOOK) == 0) {
            return 0;
        }
        return self->image()->base_address();
    };

    host_hook_api_.get_module_base = [](const ArkModContext* ctx, const char* module_name) -> uintptr_t {
        auto* self = ArkLoader::active_instance();
        auto rec = self ? self->contexts().resolve(ctx) : nullptr;
        if (!rec || !self->image() || (rec->capabilities & ARK_CAP_NATIVE_HOOK) == 0) {
            return 0;
        }
        return self->image()->find_module_base(module_name ? std::string_view(module_name) : std::string_view{});
    };

    host_hook_api_.find_module_symbol = [](const ArkModContext* ctx,
                                           const char* module_name,
                                           const char* symbol_name) -> void* {
        auto* self = ArkLoader::active_instance();
        auto rec = self ? self->contexts().resolve(ctx) : nullptr;
        if (!rec || !symbol_name || !self->image() || (rec->capabilities & ARK_CAP_NATIVE_HOOK) == 0) {
            return nullptr;
        }
        return self->image()->find_module_symbol(
            module_name ? std::string_view(module_name) : std::string_view{},
            symbol_name);
    };

    host_hook_api_.resolve_rtti_class = [](const ArkModContext* ctx,
                                           const char* rtti_name,
                                           ArkRttiClassInfo* out_info) -> bool {
        auto* self = ArkLoader::active_instance();
        auto rec = self ? self->contexts().resolve(ctx) : nullptr;
        if (!rec || !rtti_name || !out_info || (rec->capabilities & ARK_CAP_NATIVE_HOOK) == 0) {
            return false;
        }
        const ResolvedClass* cls = self->resolver().find_class(rtti_name);
        if (!cls) return false;
        out_info->typeinfo_addr = cls->typeinfo_vaddr;
        out_info->vtable_addr = cls->vtable_vaddr;
        out_info->vfunc_count = cls->vfuncs.size();
        return true;
    };

    host_hook_api_.get_rtti_class_count = [](const ArkModContext* ctx) -> size_t {
        auto* self = ArkLoader::active_instance();
        auto rec = self ? self->contexts().resolve(ctx) : nullptr;
        if (!rec) return 0;
        return self->diagnostics().total_rtti_classes;
    };

    host_hook_api_.find_rtti_classes_with_prefix = [](const ArkModContext* ctx,
                                                      const char* prefix,
                                                      ArkRttiClassVisitor visitor,
                                                      void* user_data) -> size_t {
        auto* self = ArkLoader::active_instance();
        auto rec = self ? self->contexts().resolve(ctx) : nullptr;
        if (!rec || !prefix || (rec->capabilities & ARK_CAP_NATIVE_HOOK) == 0) {
            return 0;
        }
        const auto names = self->resolver().find_classes_with_prefix(prefix);
        size_t visited = 0;
        for (const auto& name : names) {
            const ResolvedClass* cls = self->resolver().find_class(name);
            if (!cls) continue;
            ArkRttiClassInfo info{};
            info.typeinfo_addr = cls->typeinfo_vaddr;
            info.vtable_addr = cls->vtable_vaddr;
            info.vfunc_count = cls->vfuncs.size();
            ++visited;
            if (visitor && !visitor(name.c_str(), &info, user_data)) break;
        }
        return visited;
    };

    host_hook_api_.is_rtti_derived_from = [](const ArkModContext* ctx,
                                             const char* derived_name,
                                             const char* base_name) -> bool {
        auto* self = ArkLoader::active_instance();
        auto rec = self ? self->contexts().resolve(ctx) : nullptr;
        if (!rec || !derived_name || !base_name || (rec->capabilities & ARK_CAP_NATIVE_HOOK) == 0) {
            return false;
        }
        return self->resolver().is_derived_from(derived_name, base_name);
    };

    host_hook_api_.read_pristine_bytes = [](const ArkModContext* ctx,
                                            uintptr_t target_addr,
                                            uint8_t* out_buf,
                                            size_t len) -> bool {
        auto* self = ArkLoader::active_instance();
        auto rec = self ? self->contexts().resolve(ctx) : nullptr;
        if (!rec || !out_buf || len == 0 || (rec->capabilities & ARK_CAP_NATIVE_HOOK) == 0) {
            return false;
        }
        return self->hook_registry().read_pristine_bytes(target_addr, out_buf, len);
    };

    host_hook_api_.hook_vtable_slot = [](const ArkModContext* ctx,
                                         void** vtable_slot_addr,
                                         void* detour_fn,
                                         int32_t priority,
                                         ArkHookResult* out_result) -> bool {
        auto* self = ArkLoader::active_instance();
        auto rec = self ? self->contexts().resolve(ctx) : nullptr;
        if (!rec || (rec->capabilities & ARK_CAP_NATIVE_HOOK) == 0) {
            return false;
        }
        return self->hook_registry().hook_vtable_slot(rec->mod_id, vtable_slot_addr, detour_fn, priority, out_result);
    };

    host_hook_api_.hook_inline_verified = [](const ArkModContext* ctx,
                                             uintptr_t rva_or_addr,
                                             bool is_rva,
                                             const uint8_t* expected_16_bytes,
                                             void* detour_fn,
                                             int32_t priority,
                                             ArkHookResult* out_result) -> bool {
        auto* self = ArkLoader::active_instance();
        auto rec = self ? self->contexts().resolve(ctx) : nullptr;
        if (!rec || (rec->capabilities & ARK_CAP_NATIVE_HOOK) == 0) {
            return false;
        }
        return self->hook_registry().hook_inline_verified(
            rec->mod_id, rva_or_addr, is_rva, expected_16_bytes, detour_fn, priority, out_result);
    };

    host_hook_api_.unhook_native = [](const ArkModContext* ctx, uint64_t hook_handle) -> bool {
        auto* self = ArkLoader::active_instance();
        auto rec = self ? self->contexts().resolve(ctx) : nullptr;
        if (!rec || hook_handle == 0) return false;
        return self->hook_registry().unhook(hook_handle, rec->mod_id);
    };

    host_hook_api_.unhook_mod_all = [](const ArkModContext* ctx) -> size_t {
        auto* self = ArkLoader::active_instance();
        auto rec = self ? self->contexts().resolve(ctx) : nullptr;
        if (!rec) return 0;
        return self->hook_registry().unregister_mod(rec->mod_id);
    };

    host_hook_api_.is_vtable_hooking_available = []() -> bool {
        auto* self = ArkLoader::active_instance();
        return self && self->hook_registry().is_vtable_hooking_available();
    };

    host_hook_api_.is_inline_hooking_available = []() -> bool {
        auto* self = ArkLoader::active_instance();
        return self && self->hook_registry().is_inline_hooking_available();
    };

    host_hook_api_.is_code_patching_available = []() -> bool {
        auto* self = ArkLoader::active_instance();
        return self && self->hook_registry().is_code_patching_available();
    };
    host_hook_api_.get_aot_bridge_status = [](ArkAotBridgeStatus* out) -> bool {
        if (!out) return false;
        *out = {};
        const auto* self = ArkLoader::active_instance();
        if (!self) return false;
        const auto* image = self->image();
        const auto* bridge = image ? image->aot_bridge() : nullptr;
        if (!bridge || !bridge->valid()) return true;
        out->kind = bridge->platform() == kStaticBridgeElf ? ARK_AOT_BRIDGE_ELF : ARK_AOT_BRIDGE_MACHO;
        out->bridge_abi_version = bridge->version();
        out->inline_count = static_cast<uint32_t>(bridge->inline_count());
        out->gate_count = static_cast<uint32_t>(bridge->gate_count());
        out->immediate_count = static_cast<uint32_t>(bridge->imm_count());
        return true;
    };

    /* Layered Host ModBus Service 4: ark:binding (ArkHostBindingAPI) */
    host_binding_api_ = {};
    host_binding_api_.api_version = ARK_HOST_BINDING_API_VERSION;
    host_binding_api_.struct_size = sizeof(ArkHostBindingAPI);

    host_binding_api_.query_class_metadata = [](const ArkModContext* ctx, const char* rtti,
                                              ArkBindingClassMetadata* out) -> bool {
        if (!out) return false;
        *out = {};
        auto* self = ArkLoader::active_instance();
        if (!self || !rtti || !rtti[0] || !self->contexts().resolve(ctx)) return false;
        const auto* source = self->profile_source();
        const auto* image = self->image();
        if (!source || !image) return false;
        const auto profile = image->binding_profile();
        if (!profile || profile->build_id.empty() || profile->build_id != image->build_id()) return false;
        return source->query_class_metadata(*profile, rtti, *out);
    };

    host_binding_meta_api_ = {
        ARK_HOST_BINDING_META_API_VERSION,
        sizeof(ArkHostBindingMetaAPI),
        host_hook_api_.get_aot_bridge_status,
        host_binding_api_.query_class_metadata,
    };

    host_binding_api_.has_verified_binding_profile = []() -> bool {
        auto* self = ArkLoader::active_instance();
        const IBinaryImage* img = self ? self->image() : nullptr;
        if (!img) return false;
        const auto prof = img->binding_profile();
        return BindingProfileLoader::has_verified_profile(prof.get(), img->build_id(), self->profile_source());
    };

    host_binding_api_.query_symbol = [](const ArkModContext* ctx,
                                        const char* key,
                                        ArkVerifiedSymbolInfo* out_info) -> bool {
        auto* self = ArkLoader::active_instance();
        auto rec = self ? self->contexts().resolve(ctx) : nullptr;
        const IBinaryImage* img = self ? self->image() : nullptr;
        if (!rec || !key || !key[0] || !out_info || !img ||
            (rec->capabilities & ARK_CAP_NATIVE_HOOK) == 0) {
            return false;
        }
        *out_info = {};
        const auto prof = img->binding_profile();
        const BindingSymbolEntry* entry = prof ? prof->find_symbol(key) : nullptr;
        if (!entry) {
            if (const BindingProfile* base = BindingProfileLoader::baseline_profile(self->profile_source())) {
                entry = base->find_symbol(key);
            }
        }
        if (!entry || entry->disabled || entry->rva == 0) return false;
        out_info->rva = entry->rva;
        std::memcpy(out_info->expected_prologue, entry->expected_bytes.data(), 16);
        out_info->has_prologue = 1;
        SignatureResolver sig(*img, prof, self->profile_source());
        const VerifiedEntry ve{key, entry->rva, entry->expected_bytes};
        if (const auto addr = sig.verify_entry(ve)) {
            out_info->resolved_addr = *addr;
            out_info->verified = 1;
        }
        return true;
    };

    host_binding_api_.query_vtable_slot = [](const ArkModContext* ctx,
                                             const char* key,
                                             size_t* out_slot) -> bool {
        auto* self = ArkLoader::active_instance();
        auto rec = self ? self->contexts().resolve(ctx) : nullptr;
        const IBinaryImage* img = self ? self->image() : nullptr;
        if (!rec || !key || !key[0] || !out_slot || !img) return false;
        const auto prof = img->binding_profile();
        if (prof) {
            const auto it = prof->vtable_slots.find(key);
            if (it != prof->vtable_slots.end()) {
                *out_slot = it->second;
                return true;
            }
        }
        if (const BindingProfile* base = BindingProfileLoader::baseline_profile(self->profile_source())) {
            const auto it = base->vtable_slots.find(key);
            if (it != base->vtable_slots.end()) {
                *out_slot = it->second;
                return true;
            }
        }
        return false;
    };

    host_binding_api_.query_struct_offset = [](const ArkModContext* ctx,
                                               const char* key,
                                               size_t* out_offset) -> bool {
        auto* self = ArkLoader::active_instance();
        auto rec = self ? self->contexts().resolve(ctx) : nullptr;
        const IBinaryImage* img = self ? self->image() : nullptr;
        if (!rec || !key || !key[0] || !out_offset || !img) return false;
        const auto prof = img->binding_profile();
        if (prof) {
            const auto it = prof->struct_offsets.find(key);
            if (it != prof->struct_offsets.end()) {
                *out_offset = it->second;
                return true;
            }
        }
        if (const BindingProfile* base = BindingProfileLoader::baseline_profile(self->profile_source())) {
            const auto it = base->struct_offsets.find(key);
            if (it != base->struct_offsets.end()) {
                *out_offset = it->second;
                return true;
            }
        }
        return false;
    };

    host_binding_api_.has_code_patch = [](const ArkModContext* ctx, const char* patch_key) -> bool {
        auto* self = ArkLoader::active_instance();
        return self && patch_key && patch_key[0] && self->has_binding_code_patch(ctx, patch_key);
    };

    host_binding_api_.apply_code_patch = [](const ArkModContext* ctx, const char* patch_key) -> bool {
        auto* self = ArkLoader::active_instance();
        return self && patch_key && patch_key[0] && self->apply_binding_code_patch(ctx, patch_key);
    };

    host_binding_api_.restore_code_patch = [](const ArkModContext* ctx, const char* patch_key) -> bool {
        auto* self = ArkLoader::active_instance();
        return self && patch_key && patch_key[0] && self->restore_binding_code_patch(ctx, patch_key);
    };

    /* Layered Host ModBus Service 5: ark:lua_bridge (ArkHostLuaBridgeAPI) */
    host_lua_bridge_api_ = {};
    host_lua_bridge_api_.api_version = ARK_HOST_LUA_BRIDGE_API_VERSION;
    host_lua_bridge_api_.struct_size = sizeof(ArkHostLuaBridgeAPI);

    host_lua_bridge_api_.register_lua_namespace = [](const ArkModContext* ctx,
                                                     const ArkNativeLuaNamespaceSpec* spec) -> bool {
        auto* self = ArkLoader::active_instance();
        auto rec = self ? self->contexts().resolve(ctx) : nullptr;
        auto* bridge = self ? self->native_lua_bridge() : nullptr;
        if (!rec || !bridge || !spec) return false;
        const bool first_party = (rec->api_namespace == "ark");
        return bridge->register_native_lua_namespace(rec->mod_id, first_party, *spec);
    };

    host_lua_bridge_api_.unregister_lua_namespace = [](const ArkModContext* ctx,
                                                       const char* namespace_path) -> bool {
        auto* self = ArkLoader::active_instance();
        auto rec = self ? self->contexts().resolve(ctx) : nullptr;
        auto* bridge = self ? self->native_lua_bridge() : nullptr;
        if (!rec || !bridge || !namespace_path) return false;
        return bridge->unregister_native_lua_namespace(rec->mod_id, namespace_path);
    };

    host_lua_bridge_api_.lua_create_table = [](ArkLuaCallContext* call,
                                               size_t array_hint,
                                               size_t hash_hint) -> ArkLuaTableHandle {
        auto* self = ArkLoader::active_instance();
        auto* bridge = self ? self->native_lua_bridge() : nullptr;
        return bridge ? bridge->lua_create_table(call, array_hint, hash_hint) : ARK_INVALID_LUA_TABLE_HANDLE;
    };

    host_lua_bridge_api_.lua_table_get_field = [](ArkLuaCallContext* call,
                                                  ArkLuaTableHandle table,
                                                  const char* key,
                                                  ArkValue* out_val) -> bool {
        auto* self = ArkLoader::active_instance();
        auto* bridge = self ? self->native_lua_bridge() : nullptr;
        return bridge && bridge->lua_table_get_field(call, table, key, out_val);
    };

    host_lua_bridge_api_.lua_table_set_field = [](ArkLuaCallContext* call,
                                                  ArkLuaTableHandle table,
                                                  const char* key,
                                                  const ArkValue* val) -> bool {
        auto* self = ArkLoader::active_instance();
        auto* bridge = self ? self->native_lua_bridge() : nullptr;
        return bridge && bridge->lua_table_set_field(call, table, key, val);
    };

    host_lua_bridge_api_.lua_table_get_index = [](ArkLuaCallContext* call,
                                                  ArkLuaTableHandle table,
                                                  int64_t index,
                                                  ArkValue* out_val) -> bool {
        auto* self = ArkLoader::active_instance();
        auto* bridge = self ? self->native_lua_bridge() : nullptr;
        return bridge && bridge->lua_table_get_index(call, table, index, out_val);
    };

    host_lua_bridge_api_.lua_table_set_index = [](ArkLuaCallContext* call,
                                                  ArkLuaTableHandle table,
                                                  int64_t index,
                                                  const ArkValue* val) -> bool {
        auto* self = ArkLoader::active_instance();
        auto* bridge = self ? self->native_lua_bridge() : nullptr;
        return bridge && bridge->lua_table_set_index(call, table, index, val);
    };

    host_lua_bridge_api_.lua_table_length = [](ArkLuaCallContext* call, ArkLuaTableHandle table) -> size_t {
        auto* self = ArkLoader::active_instance();
        auto* bridge = self ? self->native_lua_bridge() : nullptr;
        return bridge ? bridge->lua_table_length(call, table) : 0u;
    };

    host_lua_bridge_api_.lua_table_foreach = [](ArkLuaCallContext* call,
                                                ArkLuaTableHandle table,
                                                ArkLuaTableEntryFn visitor,
                                                void* user_data) -> bool {
        auto* self = ArkLoader::active_instance();
        auto* bridge = self ? self->native_lua_bridge() : nullptr;
        return bridge && bridge->lua_table_foreach(call, table, visitor, user_data);
    };

    host_lua_bridge_api_.lua_push_result = [](ArkLuaCallContext* call, const ArkValue* val) -> bool {
        auto* self = ArkLoader::active_instance();
        auto* bridge = self ? self->native_lua_bridge() : nullptr;
        return bridge && bridge->lua_push_result(call, val);
    };

    host_lua_bridge_api_.lua_set_error = [](ArkLuaCallContext* call, const char* message) {
        auto* self = ArkLoader::active_instance();
        if (auto* bridge = self ? self->native_lua_bridge() : nullptr) {
            bridge->lua_set_error(call, message);
        }
    };

    host_lua_bridge_api_.lua_retain_callback = [](const ArkModContext* ctx,
                                                  ArkLuaCallContext* call,
                                                  ArkLuaCallbackRef transient_ref) -> ArkLuaCallbackRef {
        auto* self = ArkLoader::active_instance();
        auto rec = self ? self->contexts().resolve(ctx) : nullptr;
        auto* bridge = self ? self->native_lua_bridge() : nullptr;
        if (!rec || !bridge) return ARK_INVALID_LUA_CALLBACK_REF;
        return bridge->lua_retain_callback(rec->mod_id, call, transient_ref);
    };

    host_lua_bridge_api_.lua_invoke_callback = [](const ArkModContext* ctx,
                                                  ArkLuaCallbackRef cb_ref,
                                                  ArkLuaInvokeSetupFn setup_args,
                                                  void* setup_user_data) -> bool {
        auto* self = ArkLoader::active_instance();
        auto rec = self ? self->contexts().resolve(ctx) : nullptr;
        auto* bridge = self ? self->native_lua_bridge() : nullptr;
        if (!rec || !bridge) return false;
        return bridge->lua_invoke_callback(rec->mod_id, cb_ref, setup_args, setup_user_data);
    };

    host_lua_bridge_api_.lua_invoke_callback_ex = [](const ArkModContext* ctx,
                                                     ArkLuaCallbackRef cb_ref,
                                                     ArkLuaInvokeSetupFn setup_args,
                                                     void* setup_user_data,
                                                     ArkLuaInvokeResultFn handle_results,
                                                     void* result_user_data) -> bool {
        auto* self = ArkLoader::active_instance();
        auto rec = self ? self->contexts().resolve(ctx) : nullptr;
        auto* bridge = self ? self->native_lua_bridge() : nullptr;
        if (!rec || !bridge) return false;
        return bridge->lua_invoke_callback_ex(
            rec->mod_id, cb_ref, setup_args, setup_user_data, handle_results, result_user_data);
    };

    host_lua_bridge_api_.lua_release_callback = [](const ArkModContext* ctx, ArkLuaCallbackRef cb_ref) {
        auto* self = ArkLoader::active_instance();
        auto rec = self ? self->contexts().resolve(ctx) : nullptr;
        auto* bridge = self ? self->native_lua_bridge() : nullptr;
        if (rec && bridge && cb_ref != ARK_INVALID_LUA_CALLBACK_REF) {
            bridge->lua_release_callback(rec->mod_id, cb_ref);
        }
    };

    host_lua_bridge_api_.register_lua_scene_role = [](const ArkModContext* ctx,
                                                      const ArkNativeLuaSceneRoleSpec* spec) -> bool {
        auto* self = ArkLoader::active_instance();
        auto rec = self ? self->contexts().resolve(ctx) : nullptr;
        auto* bridge = self ? self->native_lua_bridge() : nullptr;
        if (!rec || !bridge || !spec) return false;
        const bool first_party = (rec->api_namespace == "ark");
        return bridge->register_native_lua_scene_role(rec->mod_id, first_party, *spec);
    };

    host_lua_bridge_api_.unregister_lua_scene_role = [](const ArkModContext* ctx,
                                                        const char* role_name) -> bool {
        auto* self = ArkLoader::active_instance();
        auto rec = self ? self->contexts().resolve(ctx) : nullptr;
        auto* bridge = self ? self->native_lua_bridge() : nullptr;
        if (!rec || !bridge || !role_name) return false;
        return bridge->unregister_native_lua_scene_role(rec->mod_id, role_name);
    };

    host_lua_bridge_api_.register_lua_hook_payload = [](const ArkModContext* ctx,
                                                        const ArkNativeLuaHookPayloadSpec* spec) -> bool {
        auto* self = ArkLoader::active_instance();
        auto rec = self ? self->contexts().resolve(ctx) : nullptr;
        auto* bridge = self ? self->native_lua_bridge() : nullptr;
        if (!rec || !bridge || !spec) return false;
        const bool first_party = (rec->api_namespace == "ark");
        return bridge->register_native_lua_hook_payload(rec->mod_id, first_party, *spec);
    };

    host_lua_bridge_api_.unregister_lua_hook_payload = [](const ArkModContext* ctx,
                                                          const char* type_tag) -> bool {
        auto* self = ArkLoader::active_instance();
        auto rec = self ? self->contexts().resolve(ctx) : nullptr;
        auto* bridge = self ? self->native_lua_bridge() : nullptr;
        if (!rec || !bridge || !type_tag) return false;
        return bridge->unregister_native_lua_hook_payload(rec->mod_id, type_tag);
    };

    dispatch_api_ = {
        .api_version = ARK_DISPATCH_API_VERSION,
        .struct_size = sizeof(ArkDispatchAPI),
        .register_handler = [](const ArkModContext* ctx, const char* channel, uint32_t signature_hash,
                               ArkDispatchHandler handler, void* user_data) -> uint64_t {
            auto* self = ArkLoader::active_instance();
            auto rec = self ? self->contexts().resolve(ctx) : nullptr;
            if (!rec || !channel || !handler) return 0;
            return self->mod_bus().register_dispatch(rec->mod_id, channel, signature_hash,
                [handler, user_data](std::string_view request, std::string& response) {
                    response = "null";
                    const auto reply = [](const char* data, size_t size, void* output) {
                        if (!data || size > 2 * 1024 * 1024) return false;
                        static_cast<std::string*>(output)->assign(data, size);
                        return true;
                    };
                    return handler(request.data(), request.size(), reply, &response, user_data);
                });
        },
        .unregister_handler = [](const ArkModContext* ctx, uint64_t handle) {
            auto* self = ArkLoader::active_instance();
            auto rec = self ? self->contexts().resolve(ctx) : nullptr;
            return rec && self->mod_bus().unregister_dispatch(handle, rec->mod_id);
        },
        .call = [](const ArkModContext* ctx, const char* channel, uint32_t signature_hash,
                   const char* json, size_t size, ArkDispatchReply reply, void* reply_context) {
            auto* self = ArkLoader::active_instance();
            auto rec = self ? self->contexts().resolve(ctx) : nullptr;
            if (!rec || !channel || !json) return ARK_DISPATCH_INVALID_ARGUMENT;
            std::string response;
            const auto status = self->mod_bus().call_dispatch(channel, signature_hash, {json, size}, response);
            if (status == ARK_DISPATCH_OK && reply && !reply(response.data(), response.size(), reply_context)) {
                return ARK_DISPATCH_HANDLER_ERROR;
            }
            return status;
        },
    };
    event_v2_api_ = {
        .api_version = ARK_EVENT_V2_API_VERSION,
        .struct_size = sizeof(ArkEventV2API),
        .subscribe = [](const ArkModContext* ctx, const char* topic, int32_t priority,
                        const char* prefix, ArkModEventV2Callback callback, void* user_data) -> uint64_t {
            auto* self = ArkLoader::active_instance();
            auto rec = self ? self->contexts().resolve(ctx) : nullptr;
            if (!rec || !topic || !callback) return 0;
            return self->mod_bus().subscribe_v2(rec->mod_id, topic, priority, {.topic_prefix = prefix ? prefix : ""},
                [callback, user_data](std::string_view topic, std::string_view sender, std::string_view json) {
                    return callback(std::string(topic).c_str(), std::string(sender).c_str(),
                                    std::string(json).c_str(), user_data);
                });
        },
        .unsubscribe = [](const ArkModContext* ctx, uint64_t handle) {
            auto* self = ArkLoader::active_instance();
            auto rec = self ? self->contexts().resolve(ctx) : nullptr;
            return rec && self->mod_bus().unsubscribe(handle, rec->mod_id);
        },
        .publish = [](const ArkModContext* ctx, const char* topic, const char* json) {
            auto* self = ArkLoader::active_instance();
            auto rec = self ? self->contexts().resolve(ctx) : nullptr;
            return rec && topic && json
                ? self->mod_bus().publish_v2(rec->mod_id, topic, json).result : ARK_EVENT_PROPAGATE;
        },
    };

    /* Layered Host ModBus Service 6: ark:capabilities (ArkCapabilitiesAPI) */
    capabilities_api_ = {};
    capabilities_api_.api_version = ARK_CAPABILITIES_API_VERSION;
    capabilities_api_.struct_size = sizeof(ArkCapabilitiesAPI);

    capabilities_api_.has_mod_capability_id = [](const ArkModContext* ctx, const char* capability_id) -> bool {
        auto* self = ArkLoader::active_instance();
        return self && capability_id && capability_id[0] && self->has_mod_capability_id(ctx, capability_id);
    };

    capabilities_api_.list_mod_capability_ids = [](const ArkModContext* ctx,
                                                   ArkCapabilityIdVisitor visitor,
                                                   void* user_data) -> size_t {
        auto* self = ArkLoader::active_instance();
        auto rec = self ? self->contexts().resolve(ctx) : nullptr;
        if (!rec) return 0u;
        size_t visited = 0;
        for (const auto& id : rec->capability_ids) {
            ++visited;
            if (visitor && !visitor(id.c_str(), user_data)) break;
        }
        return visited;
    };

    capabilities_api_.get_legacy_capability_mask = [](const ArkModContext* ctx) -> uint32_t {
        auto* self = ArkLoader::active_instance();
        auto rec = self ? self->contexts().resolve(ctx) : nullptr;
        return rec ? rec->capabilities : static_cast<uint32_t>(ARK_CAP_NONE);
    };

    capabilities_api_.normalize_capability_id = [](const char* name_or_id, char* out_buf, size_t out_cap) -> bool {
        if (!name_or_id || !name_or_id[0]) return false;
        const std::string norm = ModManifest::normalize_capability_id(name_or_id);
        if (norm.empty()) return false;
        if (out_buf && out_cap > 0) {
            const size_t n = std::min(norm.size(), out_cap - 1u);
            if (n > 0) std::memcpy(out_buf, norm.data(), n);
            out_buf[n] = '\0';
        }
        return true;
    };

    capabilities_api_.capability_id_to_legacy_flag = [](const char* capability_id) -> uint32_t {
        return (capability_id && capability_id[0])
                   ? ModManifest::parse_capability_id_to_flag(capability_id)
                   : static_cast<uint32_t>(ARK_CAP_NONE);
    };

    capabilities_api_.legacy_flag_to_capability_id = [](uint32_t single_flag) -> const char* {
        const std::string_view sv = ModManifest::capability_id_for_flag(single_flag);
        return sv.empty() ? nullptr : sv.data();
    };

    capabilities_api_.is_high_risk_capability_id = [](const char* capability_id) -> bool {
        return capability_id && capability_id[0] && ModManifest::is_high_risk_capability_id(capability_id);
    };

    capabilities_api_.is_offline_sandbox_capability_id = [](const char* capability_id) -> bool {
        return capability_id && capability_id[0] && ModManifest::is_offline_sandbox_capability_id(capability_id);
    };

    /* Layered Host ModBus Service 7: ark:json (ArkHostJsonAPI, ADR-R4) */
    host_json_api_ = {};
    host_json_api_.api_version = ARK_HOST_JSON_API_VERSION;
    host_json_api_.struct_size = sizeof(ArkHostJsonAPI);

    host_json_api_.parse = [](const char* utf8, size_t len, char* out_err, size_t err_cap) -> ArkJsonDoc* {
        if (out_err && err_cap > 0) out_err[0] = '\0';
        if (!utf8 && len > 0) {
            copy_json_error(out_err, err_cap, "Null UTF-8 buffer with non-zero length");
            return nullptr;
        }
        std::string err;
        auto parsed = json::parse(std::string_view(utf8 ? utf8 : "", len), &err);
        if (!parsed.has_value()) {
            copy_json_error(out_err, err_cap, err.empty() ? "Invalid JSON document" : err);
            return nullptr;
        }
        auto* doc = new ArkJsonDoc{};
        doc->root_val = std::move(*parsed);
        doc->nodes.reserve(16);
        doc->nodes.emplace_back(); // Slot 0 = ARK_JSON_INVALID_NODE
        (void)index_json_subtree(doc->root_val, doc->nodes);
        return doc;
    };

    host_json_api_.destroy = [](ArkJsonDoc* doc) {
        delete doc;
    };

    host_json_api_.root = [](const ArkJsonDoc* doc) -> ArkJsonNodeId {
        return (doc && doc->nodes.size() > 1u) ? static_cast<ArkJsonNodeId>(1u) : ARK_JSON_INVALID_NODE;
    };

    host_json_api_.node_kind = [](const ArkJsonDoc* doc, ArkJsonNodeId node) -> int32_t {
        const auto* entry = lookup_json_node(doc, node);
        if (!entry) return ARK_JSON_INVALID;
        const auto& v = *entry->val;
        if (v.is_null()) return ARK_JSON_NULL;
        if (v.is_bool()) return ARK_JSON_BOOL;
        if (v.is_num()) return ARK_JSON_NUMBER;
        if (v.is_str()) return ARK_JSON_STRING;
        if (v.is_arr()) return ARK_JSON_ARRAY;
        if (v.is_obj()) return ARK_JSON_OBJECT;
        return ARK_JSON_INVALID;
    };

    host_json_api_.size = [](const ArkJsonDoc* doc, ArkJsonNodeId node) -> size_t {
        const auto* entry = lookup_json_node(doc, node);
        if (!entry) return 0u;
        const auto& v = *entry->val;
        if (v.is_arr() || v.is_obj()) return entry->children.size();
        if (const auto* s = std::get_if<std::string>(&v.v)) return s->size();
        return 0u;
    };

    host_json_api_.at_index = [](const ArkJsonDoc* doc, ArkJsonNodeId node, size_t idx) -> ArkJsonNodeId {
        const auto* entry = lookup_json_node(doc, node);
        if (!entry || idx >= entry->children.size()) return ARK_JSON_INVALID_NODE;
        return entry->children[idx];
    };

    host_json_api_.find_key = [](const ArkJsonDoc* doc, ArkJsonNodeId node, const char* key) -> ArkJsonNodeId {
        const auto* entry = lookup_json_node(doc, node);
        if (!entry || !key) return ARK_JSON_INVALID_NODE;
        const auto* obj = entry->val->as_obj();
        if (!obj || obj->size() != entry->children.size()) return ARK_JSON_INVALID_NODE;
        const std::string_view needle(key);
        for (size_t i = obj->size(); i > 0; --i) {
            if ((*obj)[i - 1].first == needle) return entry->children[i - 1];
        }
        return ARK_JSON_INVALID_NODE;
    };

    host_json_api_.as_bool = [](const ArkJsonDoc* doc, ArkJsonNodeId node, bool* out_val) -> bool {
        const auto* entry = lookup_json_node(doc, node);
        if (!entry || !out_val || !entry->val->is_bool()) return false;
        *out_val = entry->val->as_bool();
        return true;
    };

    host_json_api_.as_i64 = [](const ArkJsonDoc* doc, ArkJsonNodeId node, int64_t* out_val) -> bool {
        const auto* entry = lookup_json_node(doc, node);
        if (!entry || !out_val) return false;
        return entry->val->as_exact_i64(*out_val);
    };

    host_json_api_.as_f64 = [](const ArkJsonDoc* doc, ArkJsonNodeId node, double* out_val) -> bool {
        const auto* entry = lookup_json_node(doc, node);
        if (!entry || !out_val || !entry->val->is_num()) return false;
        *out_val = entry->val->as_num();
        return true;
    };

    host_json_api_.as_string_view = [](const ArkJsonDoc* doc, ArkJsonNodeId node, ArkStringView* out_sv) -> bool {
        const auto* entry = lookup_json_node(doc, node);
        if (!entry || !out_sv) return false;
        const auto* s = std::get_if<std::string>(&entry->val->v);
        if (!s) return false;
        out_sv->data = s->data();
        out_sv->length = s->size();
        return true;
    };

    host_json_api_.escape_string = [](const char* utf8, size_t len, char* out_buf, size_t cap,
                                      size_t* out_len) -> bool {
        if (!utf8 && len > 0) {
            if (out_len) *out_len = 0u;
            return false;
        }
        std::string quoted;
        quoted.reserve(len + 8u);
        json::serialize_string(std::string_view(utf8 ? utf8 : "", len), quoted);
        const size_t inner_len = quoted.size() >= 2u ? (quoted.size() - 2u) : 0u;
        if (out_len) *out_len = inner_len;
        if (!out_buf || cap <= inner_len) return false;
        if (inner_len > 0u) std::memcpy(out_buf, quoted.data() + 1u, inner_len);
        out_buf[inner_len] = '\0';
        return true;
    };
}

void HostApiExporter::export_layered_tables(ModBus& mod_bus) const {
    (void)mod_bus.export_native_api("ark", "dispatch", dispatch_api_.api_version, &dispatch_api_, dispatch_api_.struct_size);
    (void)mod_bus.export_native_api("ark", "event_v2", event_v2_api_.api_version, &event_v2_api_, event_v2_api_.struct_size);
    (void)mod_bus.export_native_api(
        ARK_HOST_VFS_API_MOD_ID, ARK_HOST_VFS_API_NAME,
        host_vfs_api_.api_version, &host_vfs_api_, host_vfs_api_.struct_size);
    (void)mod_bus.export_native_api(
        ARK_HOST_LIFECYCLE_API_MOD_ID, ARK_HOST_LIFECYCLE_API_NAME,
        host_lifecycle_api_.api_version, &host_lifecycle_api_, host_lifecycle_api_.struct_size);
    (void)mod_bus.export_native_api(
        ARK_HOST_HOOK_API_MOD_ID, ARK_HOST_HOOK_API_NAME,
        host_hook_api_.api_version, &host_hook_api_, host_hook_api_.struct_size);
    (void)mod_bus.export_native_api(
        ARK_HOST_BINDING_API_MOD_ID, ARK_HOST_BINDING_API_NAME,
        host_binding_api_.api_version, &host_binding_api_, host_binding_api_.struct_size);
    (void)mod_bus.export_native_api(
        ARK_HOST_BINDING_META_API_MOD_ID, ARK_HOST_BINDING_META_API_NAME,
        host_binding_meta_api_.api_version, &host_binding_meta_api_, host_binding_meta_api_.struct_size);
    (void)mod_bus.export_native_api(
        ARK_HOST_LUA_BRIDGE_API_MOD_ID, ARK_HOST_LUA_BRIDGE_API_NAME,
        host_lua_bridge_api_.api_version, &host_lua_bridge_api_, host_lua_bridge_api_.struct_size);
    (void)mod_bus.export_native_api(
        ARK_HOST_JSON_API_MOD_ID, ARK_HOST_JSON_API_NAME,
        host_json_api_.api_version, &host_json_api_, host_json_api_.struct_size);
    (void)mod_bus.export_native_api(
        ARK_CAPABILITIES_API_MOD_ID, ARK_CAPABILITIES_API_NAME,
        capabilities_api_.api_version, &capabilities_api_, capabilities_api_.struct_size);
}

} // namespace ark::core
