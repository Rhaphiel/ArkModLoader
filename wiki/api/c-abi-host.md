# C-ABI v2.2：宿主内核接口表 (12 表)

> 本文档由 `wiki/scripts/sync_api_docs.py` 从 `sdk/idl/*.yaml` 同步生成（当前版本为内部测试版，部分接口仍在完善中）。本页包含 **12 张接口表 / 115 个 C 方法**。

ArkModLoader 核心层导出的 12 张接口表：包含 18 个引导方法的 `ArkHostAPI`，以及通过 ModBus 按需获取的 Shadow VTable（v1.2，含 `canonical_vtable_of` 与类型化 Around 回调）、同步 Dispatch、Event v2、VFS、生命周期（v1.1 含场景初始化事件）、原生挂钩、绑定档案、只读绑定与桥接元数据、原生-Lua 桥接、宿主统一 JSON 解析器（`ark:json`）与字符串能力表。

## 接口表索引

| 接口表 | 头文件 (`sdk/c_api/`) | ModBus ID | 版本 | 方法数 |
| :--- | :--- | :--- | :---: | :---: |
| [`ArkShadowVTableAPI`](#arkshadowvtableapi) | `ark_api.h` | `ark:shadow_vtable` | `1.2` | 6 |
| [`ArkHostAPI`](#arkhostapi) | `ark_api.h` | core (`ark_get_host_api`) | `2.2` | 18 |
| [`ArkDispatchAPI`](#arkdispatchapi) | `ark_api.h` | `ark:dispatch` | `1.0` | 3 |
| [`ArkEventV2API`](#arkeventv2api) | `ark_api.h` | `ark:event_v2` | `1.0` | 3 |
| [`ArkHostVfsAPI`](#arkhostvfsapi) | `ark_host_vfs_api.h` | `ark:vfs` | `1.2` | 11 |
| [`ArkHostLifecycleAPI`](#arkhostlifecycleapi) | `ark_host_lifecycle_api.h` | `ark:lifecycle` | `1.1` | 9 |
| [`ArkHostHookAPI`](#arkhosthookapi) | `ark_host_hook_api.h` | `ark:hook` | `1.1` | 16 |
| [`ArkHostBindingAPI`](#arkhostbindingapi) | `ark_host_binding_api.h` | `ark:binding` | `1.1` | 8 |
| [`ArkHostBindingMetaAPI`](#arkhostbindingmetaapi) | `ark_host_binding_meta_api.h` | `ark:binding_meta` | `1.0` | 2 |
| [`ArkHostLuaBridgeAPI`](#arkhostluabridgeapi) | `ark_host_lua_bridge_api.h` | `ark:lua_bridge` | `1.0` | 19 |
| [`ArkHostJsonAPI`](#arkhostjsonapi) | `ark_host_json_api.h` | `ark:json` | `1.0` | 12 |
| [`ArkCapabilitiesAPI`](#arkcapabilitiesapi) | `ark_capabilities_api.h` | `ark:capabilities` | `1.0` | 8 |

---

## `ArkShadowVTableAPI`

- **头文件**：`sdk/c_api/ark_api.h`
- **版本**：`v1.2`
- **说明**：Core Kernel Host API, Mod Lifecycle, VFS, Registry, Hooks & Event Bus
- **ModBus 发现**：`host->import_mod_api("ark", "shadow_vtable", min_ver, &exp)`

### 方法列表（6 项）

| 方法名 | 返回类型 | 参数列表 | 对应 Lua API |
| :--- | :--- | :--- | :--- |
| `hook_instance_vslot` | `uint64_t` | `const ArkModContext* ctx, uint64_t node, const char* class_name, const char* slot_name, int32_t priority, ArkVCallCallback callback, void* user_data` | - |
| `hook_class_vslot` | `uint64_t` | `const ArkModContext* ctx, uint64_t node, const char* class_name, const char* slot_name, int32_t priority, ArkVCallCallback callback, void* user_data` | - |
| `unhook` | `bool` | `const ArkModContext* ctx, uint64_t handle` | - |
| `canonical_vtable_of` | `uintptr_t` | `const void* instance` | - |
| `hook_instance_vslot_around` | `uint64_t` | `const ArkModContext* ctx, uint64_t node, const char* class_name, const char* slot_name, int32_t priority, ArkVCallAroundCallback callback, void* user_data` | - |
| `hook_class_vslot_around` | `uint64_t` | `const ArkModContext* ctx, uint64_t node, const char* class_name, const char* slot_name, int32_t priority, ArkVCallAroundCallback callback, void* user_data` | - |

---

## `ArkHostAPI`

- **头文件**：`sdk/c_api/ark_api.h`
- **版本**：`v2.2`
- **说明**：Core Kernel Host API, Mod Lifecycle, VFS, Registry, Hooks & Event Bus
- **获取方式**：`ark_mod_init(const ArkHostAPI* host, ...)` 入参，或导出符号 `ark_get_host_api()`

### 方法列表（18 项）

| 方法名 | 返回类型 | 参数列表 | 对应 Lua API |
| :--- | :--- | :--- | :--- |
| `log` | `void` | `ArkLogLevel level, const char* tag, const char* message` | `ark.log` |
| `get_mod_id` | `const char*` | `const ArkModContext* ctx` | - |
| `get_mod_data_dir` | `const char*` | `const ArkModContext* ctx` | - |
| `get_sandbox_mode` | `ArkSandboxMode` | `void` | `ark.get_sandbox_mode` |
| `get_network_mode` | `ArkNetworkMode` | `void` | `ark.net.get_mode` |
| `get_mods_root_dir` | `const char*` | `void` | - |
| `get_cache_dir` | `const char*` | `void` | - |
| `get_game_build_id` | `const char*` | `void` | - |
| `is_safe_mode` | `bool` | `void` | - |
| `export_mod_api` | `bool` | `const ArkModContext* ctx, const char* api_name, uint32_t api_version, const void* api_table, uint32_t struct_size` | - |
| `import_mod_api` | `bool` | `const char* owner_mod_id, const char* api_name, uint32_t min_api_version, ArkModApiExport* out_export` | - |
| `unexport_mod_api` | `bool` | `const ArkModContext* ctx, const char* api_name` | - |
| `publish_mod_event` | `bool` | `const ArkModContext* ctx, const char* topic, const char* payload_json` | - |
| `subscribe_mod_event` | `uint64_t` | `const ArkModContext* ctx, const char* topic, ArkModBusCallback cb, void* user_data` | - |
| `unsubscribe_mod_event` | `void` | `const ArkModContext* ctx, uint64_t sub_handle` | - |
| `publish_binary_event` | `bool` | `const ArkModContext* ctx, const char* topic, uint32_t type_tag, const void* payload_data, uint32_t struct_size` | - |
| `subscribe_binary_event` | `uint64_t` | `const ArkModContext* ctx, const char* topic, ArkModBinaryEventCallback cb, void* user_data` | - |
| `unsubscribe_binary_event` | `void` | `const ArkModContext* ctx, uint64_t sub_handle` | - |

---

## `ArkDispatchAPI`

- **头文件**：`sdk/c_api/ark_api.h`
- **版本**：`v1.0`
- **说明**：Core Kernel Host API, Mod Lifecycle, VFS, Registry, Hooks & Event Bus
- **ModBus 发现**：`host->import_mod_api("ark", "dispatch", min_ver, &exp)`

### 方法列表（3 项）

| 方法名 | 返回类型 | 参数列表 | 对应 Lua API |
| :--- | :--- | :--- | :--- |
| `register_handler` | `uint64_t` | `const ArkModContext* ctx, const char* channel, uint32_t signature_hash, ArkDispatchHandler handler, void* user_data` | - |
| `unregister_handler` | `bool` | `const ArkModContext* ctx, uint64_t handle` | - |
| `call` | `ArkDispatchStatus` | `const ArkModContext* ctx, const char* channel, uint32_t signature_hash, const char* json, size_t size, ArkDispatchReply reply, void* reply_context` | - |

---

## `ArkEventV2API`

- **头文件**：`sdk/c_api/ark_api.h`
- **版本**：`v1.0`
- **说明**：Core Kernel Host API, Mod Lifecycle, VFS, Registry, Hooks & Event Bus
- **ModBus 发现**：`host->import_mod_api("ark", "event_v2", min_ver, &exp)`

### 方法列表（3 项）

| 方法名 | 返回类型 | 参数列表 | 对应 Lua API |
| :--- | :--- | :--- | :--- |
| `subscribe` | `uint64_t` | `const ArkModContext* ctx, const char* topic, int32_t priority, const char* topic_prefix, ArkModEventV2Callback callback, void* user_data` | - |
| `unsubscribe` | `bool` | `const ArkModContext* ctx, uint64_t handle` | - |
| `publish` | `ArkEventResult` | `const ArkModContext* ctx, const char* topic, const char* json` | - |

### `ark_api.h` 枚举定义（12 项）

#### `enum ArkEventResult`

```c
typedef enum ArkEventResult {
    ARK_EVENT_PROPAGATE = 0,
    ARK_EVENT_STOP = 1 << 0,
    ARK_EVENT_CANCEL_DEFAULT = 1 << 1,
    ARK_EVENT_STOP_AND_CANCEL_DEFAULT = 3,
} ArkEventResult;
```

#### `enum ArkLogLevel`

```c
typedef enum ArkLogLevel {
    ARK_LOG_TRACE = 0,
    ARK_LOG_DEBUG = 1,
    ARK_LOG_INFO = 2,
    ARK_LOG_WARN = 3,
    ARK_LOG_ERROR = 4,
} ArkLogLevel;
```

#### `enum ArkCapabilityFlags`

```c
typedef enum ArkCapabilityFlags {
    ARK_CAP_NONE = 0,
    ARK_CAP_VFS_OVERLAY = 1u << 0,
    ARK_CAP_HUD_OVERLAY = 1u << 1,
    ARK_CAP_CUSTOM_CHART = 1u << 2,
    ARK_CAP_TIMELINE_CONTROL = 1u << 3,
    ARK_CAP_ANOMALY_VISUAL = 1u << 4,
    ARK_CAP_STORY_SCRIPT = 1u << 5,
    ARK_CAP_LOCAL_IPC = 1u << 6,
    ARK_CAP_AUDIO_CONTROL = 1u << 7,
    ARK_CAP_SONG_SELECT = 1u << 8,
    ARK_CAP_NET_OBSERVE = 1u << 9,
    ARK_CAP_NET_ROUTE = 1u << 10,
    ARK_CAP_NATIVE_HOOK = 1u << 11,
    ARK_CAP_PLATFORM_UI = 1u << 12,
    ARK_CAP_FILE_IMPORT = 1u << 13,
    ARK_CAP_COMMUNITY_SERVER = 1u << 14,
    ARK_CAP_ENGINE_REFLECT = 1u << 15,
} ArkCapabilityFlags;
```

#### `enum ArkSandboxMode`

```c
typedef enum ArkSandboxMode {
    ARK_SANDBOX_STANDARD = 0,
    ARK_SANDBOX_OFFLINE = 1,
} ArkSandboxMode;
```

#### `enum ArkNetworkMode`

```c
typedef enum ArkNetworkMode {
    ARK_NET_MODE_OFFICIAL = 0,
    ARK_NET_MODE_COMMUNITY = 1,
    ARK_NET_MODE_OFFLINE = 2,
} ArkNetworkMode;
```

#### `enum ArkAotBridgeKind`

```c
typedef enum ArkAotBridgeKind {
    ARK_AOT_BRIDGE_NONE = 0,
    ARK_AOT_BRIDGE_MACHO = 1,
    ARK_AOT_BRIDGE_ELF = 2,
} ArkAotBridgeKind;
```

#### `enum ArkHookKind`

```c
typedef enum ArkHookKind {
    ARK_HOOK_VTABLE_SLOT = 0,
    ARK_HOOK_INLINE = 1,
} ArkHookKind;
```

#### `enum ArkValueType`

```c
typedef enum ArkValueType {
    ARK_VAL_NIL = 0,
    ARK_VAL_BOOL = 1,
    ARK_VAL_INT = 2,
    ARK_VAL_NUMBER = 3,
    ARK_VAL_STRING = 4,
    ARK_VAL_TABLE = 5,
    ARK_VAL_CALLBACK = 6,
} ArkValueType;
```

#### `enum ArkLuaAccessTier`

```c
typedef enum ArkLuaAccessTier {
    ARK_LUA_TIER_STANDARD = 0,
    ARK_LUA_TIER_OFFLINE_ONLY = 1,
    ARK_LUA_TIER_PRIVILEGED = 2,
} ArkLuaAccessTier;
```

#### `enum ArkLuaThreadAffinity`

```c
typedef enum ArkLuaThreadAffinity {
    ARK_LUA_THREAD_ANY = 0,
    ARK_LUA_THREAD_MAIN_GL = 1,
} ArkLuaThreadAffinity;
```

#### `enum ArkLuaStability`

```c
typedef enum ArkLuaStability {
    ARK_LUA_STABILITY_STABLE = 0,
    ARK_LUA_STABILITY_EXPERIMENTAL = 1,
    ARK_LUA_STABILITY_DEPRECATED = 2,
} ArkLuaStability;
```

#### `enum ArkDispatchStatus`

```c
typedef enum ArkDispatchStatus {
    ARK_DISPATCH_OK = 0,
    ARK_DISPATCH_NOT_FOUND = 1,
    ARK_DISPATCH_SIGNATURE_MISMATCH = 2,
    ARK_DISPATCH_INVALID_ARGUMENT = 3,
    ARK_DISPATCH_HANDLER_ERROR = 4,
    ARK_DISPATCH_RECURSION_LIMIT = 5,
} ArkDispatchStatus;
```

### `ark_api.h` 结构体定义（18 项）

#### `struct ArkVCallFrame`

```c
typedef struct ArkVCallFrame {
    uint64_t gpr[8];
    uint64_t fpr[8];
    uint64_t indirect_result;
    uint64_t return_gpr[2];
    uint64_t return_fpr[4];
} ArkVCallFrame;
```

#### `struct ArkStringView`

```c
typedef struct ArkStringView {
    const char* data;
    size_t length;
} ArkStringView;
```

#### `struct ArkModMetadata`

```c
typedef struct ArkModMetadata {
    const char* id;
    const char* name;
    const char* version;
    uint32_t capabilities;
    int32_t load_priority;
} ArkModMetadata;
```

#### `struct ArkSceneEventInfo`

```c
typedef struct ArkSceneEventInfo {
    ArkSceneHandle scene_handle;
    uint64_t root_node_handle;
    const char* scene_name;
} ArkSceneEventInfo;
```

#### `struct ArkRttiClassInfo`

```c
typedef struct ArkRttiClassInfo {
    uintptr_t typeinfo_addr;
    uintptr_t vtable_addr;
    size_t vfunc_count;
} ArkRttiClassInfo;
```

#### `struct ArkAotBridgeStatus`

```c
typedef struct ArkAotBridgeStatus {
    ArkAotBridgeKind kind;
    uint32_t bridge_abi_version;
    uint32_t inline_count;
    uint32_t gate_count;
    uint32_t immediate_count;
} ArkAotBridgeStatus;
```

#### `struct ArkBindingClassMetadata`

```c
typedef struct ArkBindingClassMetadata {
    uint32_t class_id;
    uint32_t vtable_length;
    const char* rtti_name;
    const char* const* base_rtti_names;
    size_t base_count;
} ArkBindingClassMetadata;
```

#### `struct ArkHookResult`

```c
typedef struct ArkHookResult {
    uint64_t handle;
    void* const* next_fn_slot;
    void* original_fn;
} ArkHookResult;
```

#### `struct ArkModApiExport`

```c
typedef struct ArkModApiExport {
    const char* owner_mod_id;
    const char* api_name;
    uint32_t api_version;
    uint32_t struct_size;
    const void* api_table;
} ArkModApiExport;
```

#### `struct ArkModBinaryEvent`

```c
typedef struct ArkModBinaryEvent {
    const char* topic;
    const char* sender_mod_id;
    uint32_t type_tag;
    uint32_t struct_size;
    const void* payload_data;
} ArkModBinaryEvent;
```

#### `struct ArkSandboxChangedEvent`

```c
typedef struct ArkSandboxChangedEvent {
    ArkSandboxMode mode;
} ArkSandboxChangedEvent;
```

#### `struct ArkModUnloadedEvent`

```c
typedef struct ArkModUnloadedEvent {
    char mod_id[128];
} ArkModUnloadedEvent;
```

#### `struct ArkValue`

```c
typedef struct ArkValue {
    ArkValueType type;
    bool bool_val;
    uint8_t reserved[3];
    int64_t int_val;
    double num_val;
    ArkStringView str_val;
    ArkLuaTableHandle table_handle;
    ArkLuaCallbackRef callback_ref;
} ArkValue;
```

#### `struct ArkNativeLuaFunctionSpec`

```c
typedef struct ArkNativeLuaFunctionSpec {
    const char* name;
    ArkNativeLuaFn fn;
    void* user_data;
    uint32_t required_capability;
    ArkLuaAccessTier tier;
    ArkLuaThreadAffinity thread;
    ArkLuaStability stability;
    const char* signature;
    const char* since;
    const char* doc;
    bool auto_gate_capability;
    uint8_t reserved[7];
} ArkNativeLuaFunctionSpec;
```

#### `struct ArkNativeLuaNamespaceSpec`

```c
typedef struct ArkNativeLuaNamespaceSpec {
    const char* namespace_path;
    const ArkNativeLuaFunctionSpec* functions;
    size_t function_count;
    const char* since;
    const char* doc;
    ArkLuaStability default_stability;
    uint8_t reserved[4];
} ArkNativeLuaNamespaceSpec;
```

#### `struct ArkVerifiedSymbolInfo`

```c
typedef struct ArkVerifiedSymbolInfo {
    uintptr_t rva;
    uintptr_t resolved_addr;
    uint8_t expected_prologue[16];
    uint8_t verified;
    uint8_t has_prologue;
    uint8_t reserved[6];
} ArkVerifiedSymbolInfo;
```

#### `struct ArkNativeLuaSceneRoleSpec`

```c
typedef struct ArkNativeLuaSceneRoleSpec {
    const char* role_name;
    bool requires_active;
    uint8_t reserved[7];
    ArkLuaSceneActiveRootFn active_root;
    ArkLuaSceneReadFn read;
    ArkLuaSceneSetHiddenFn set_native_ui_hidden;
    void* user_data;
} ArkNativeLuaSceneRoleSpec;
```

#### `struct ArkNativeLuaHookPayloadSpec`

```c
typedef struct ArkNativeLuaHookPayloadSpec {
    const char* type_tag;
    ArkLuaHookPushFn push;
    ArkLuaHookApplyModifyFn apply_modify;
    ArkLuaHookApplyReplaceFn apply_replace;
    void* user_data;
} ArkNativeLuaHookPayloadSpec;
```

### `ark_api.h` 回调与类型定义

```c
```

### `ark_api.h` 关键常量宏

| 宏名 | 值 |
| :--- | :--- |
| `ARK_API_VERSION_MAJOR` | `2u` |
| `ARK_API_VERSION_MINOR` | `2u` |
| `ARK_API_VERSION_MAJOR_OF` | `(((uint32_t)(packed)) >> 16)` |
| `ARK_API_VERSION_MINOR_OF` | `((uint32_t)(packed) & 0xFFFFu)` |
| `ARK_API_VERSION_PACKED` | `ARK_API_MAKE_VERSION(ARK_API_VERSION_MAJOR, ARK_API_VERSION_MINOR)` |
| `ARK_SHADOW_VTABLE_API_VERSION` | `0x00010002u` |
| `ARK_EVENT_TOPIC_SANDBOX_CHANGED` | `"ark.sandbox_changed"` |
| `ARK_EVENT_TAG_SANDBOX_CHANGED` | `0x41534258u` |
| `ARK_EVENT_TOPIC_MOD_UNLOADED` | `"ark.mod_unloaded"` |
| `ARK_EVENT_TAG_MOD_UNLOADED` | `0x414D554Cu` |
| `ARK_DISPATCH_API_VERSION` | `0x00010000u` |
| `ARK_EVENT_V2_API_VERSION` | `0x00010000u` |

---

## `ArkHostVfsAPI`

- **头文件**：`sdk/c_api/ark_host_vfs_api.h`
- **版本**：`v1.2`
- **说明**：Layered Host Virtual File System Overlay Service (ark:vfs)
- **ModBus 发现**：`host->import_mod_api("ark", "vfs", min_ver, &exp)`

### 方法列表（11 项）

| 方法名 | 返回类型 | 参数列表 | 对应 Lua API |
| :--- | :--- | :--- | :--- |
| `mount_file` | `bool` | `const ArkModContext* ctx, int32_t priority, const char* virtual_path, const char* host_file_path` | `ark.vfs.mount_file` |
| `mount_directory` | `bool` | `const ArkModContext* ctx, int32_t priority, const char* virtual_prefix, const char* host_dir_path` | `ark.vfs.mount_dir` |
| `unmount_mod` | `void` | `const ArkModContext* ctx` | - |
| `mount_file_scoped` | `bool` | `const ArkModContext* ctx, const char* sub_owner, int32_t priority, const char* virtual_path, const char* host_file_path` | `ark.vfs.mount_file_scoped` |
| `unmount_scoped` | `void` | `const ArkModContext* ctx, const char* sub_owner` | `ark.vfs.unmount_scoped` |
| `mount_directory_scoped` | `bool` | `const ArkModContext* ctx, const char* sub_owner, int32_t priority, const char* virtual_prefix, const char* host_dir_path` | `ark.vfs.mount_dir_scoped` |
| `unmount_directory` | `bool` | `const ArkModContext* ctx, const char* virtual_prefix` | `ark.vfs.unmount_dir` |
| `add_rewrite_rule` | `uint64_t` | `const ArkModContext* ctx, const ArkVfsRewriteRuleSpec* spec, char* out_err, size_t out_err_cap` | `ark.vfs.add_rewrite_rule` |
| `remove_rewrite_rule` | `bool` | `const ArkModContext* ctx, uint64_t rule_id` | `ark.vfs.remove_rewrite_rule` |
| `clear_rewrite_scope` | `size_t` | `const ArkModContext* ctx, const char* sub_owner` | `ark.vfs.clear_rewrite_scope` |
| `list_assets` | `size_t` | `const char* virtual_prefix, bool recursive, bool include_apk, bool include_vfs, ArkVfsAssetVisitor visitor, void* user_data` | `ark.vfs.list_assets` |

### `ark_host_vfs_api.h` 结构体定义（1 项）

#### `struct ArkVfsRewriteRuleSpec`

```c
typedef struct ArkVfsRewriteRuleSpec {
    uint32_t struct_size;
    int32_t priority;
    uint32_t match_mode;
    uint32_t reserved;
    const char* scope;
    const char* pattern;
    const char* target;
    const char* const* excludes;
    size_t exclude_count;
    const char* const* scene_filters;
    size_t scene_filter_count;
} ArkVfsRewriteRuleSpec;
```

### `ark_host_vfs_api.h` 回调与类型定义

```c
```

### `ark_host_vfs_api.h` 关键常量宏

| 宏名 | 值 |
| :--- | :--- |
| `ARK_HOST_VFS_API_MOD_ID` | `"ark"` |
| `ARK_HOST_VFS_API_NAME` | `"vfs"` |
| `ARK_HOST_VFS_API_VERSION` | `0x00010002u` |

---

## `ArkHostLifecycleAPI`

- **头文件**：`sdk/c_api/ark_host_lifecycle_api.h`
- **版本**：`v1.1`
- **说明**：Layered Host Scene & Frame Lifecycle Subscription Service (ark:lifecycle)
- **ModBus 发现**：`host->import_mod_api("ark", "lifecycle", min_ver, &exp)`

### 方法列表（9 项）

| 方法名 | 返回类型 | 参数列表 | 对应 Lua API |
| :--- | :--- | :--- | :--- |
| `subscribe_scene_enter` | `uint64_t` | `const ArkModContext* ctx, ArkSceneCallback cb, void* user_data` | `ark.events.on_scene_enter` |
| `unsubscribe_scene_enter` | `void` | `const ArkModContext* ctx, uint64_t handle` | - |
| `subscribe_scene_exit` | `uint64_t` | `const ArkModContext* ctx, ArkSceneCallback cb, void* user_data` | `ark.events.on_scene_exit` |
| `unsubscribe_scene_exit` | `void` | `const ArkModContext* ctx, uint64_t handle` | - |
| `is_scene_handle_valid` | `bool` | `ArkSceneHandle handle` | - |
| `subscribe_frame_tick` | `uint64_t` | `const ArkModContext* ctx, ArkFrameTickCallback cb, void* user_data` | `ark.events.on_frame` |
| `unsubscribe_frame_tick` | `void` | `const ArkModContext* ctx, uint64_t handle` | - |
| `subscribe_scene_init` | `uint64_t` | `const ArkModContext* ctx, ArkSceneCallback cb, void* user_data` | `ark.events.on_scene_init` |
| `unsubscribe_scene_init` | `void` | `const ArkModContext* ctx, uint64_t handle` | - |

### `ark_host_lifecycle_api.h` 关键常量宏

| 宏名 | 值 |
| :--- | :--- |
| `ARK_HOST_LIFECYCLE_API_MOD_ID` | `"ark"` |
| `ARK_HOST_LIFECYCLE_API_NAME` | `"lifecycle"` |
| `ARK_HOST_LIFECYCLE_API_VERSION` | `0x00010001u` |

---

## `ArkHostHookAPI`

- **头文件**：`sdk/c_api/ark_host_hook_api.h`
- **版本**：`v1.1`
- **说明**：Layered Host Native Hooking, RTTI Discovery & Module Introspection Service (ark:hook)
- **ModBus 发现**：`host->import_mod_api("ark", "hook", min_ver, &exp)`

### 方法列表（16 项）

| 方法名 | 返回类型 | 参数列表 | 对应 Lua API |
| :--- | :--- | :--- | :--- |
| `get_host_image_base` | `uintptr_t` | `const ArkModContext* ctx` | - |
| `get_module_base` | `uintptr_t` | `const ArkModContext* ctx, const char* module_name` | - |
| `find_module_symbol` | `void*` | `const ArkModContext* ctx, const char* module_name, const char* symbol_name` | - |
| `resolve_rtti_class` | `bool` | `const ArkModContext* ctx, const char* rtti_name, ArkRttiClassInfo* out_info` | - |
| `get_rtti_class_count` | `size_t` | `const ArkModContext* ctx` | - |
| `find_rtti_classes_with_prefix` | `size_t` | `const ArkModContext* ctx, const char* prefix, ArkRttiClassVisitor visitor, void* user_data` | - |
| `is_rtti_derived_from` | `bool` | `const ArkModContext* ctx, const char* derived_name, const char* base_name` | - |
| `read_pristine_bytes` | `bool` | `const ArkModContext* ctx, uintptr_t target_addr, uint8_t* out_buf, size_t len` | - |
| `hook_vtable_slot` | `bool` | `const ArkModContext* ctx, void** vtable_slot_addr, void* detour_fn, int32_t priority, ArkHookResult* out_result` | - |
| `hook_inline_verified` | `bool` | `const ArkModContext* ctx, uintptr_t rva_or_addr, bool is_rva, const uint8_t* expected_16_bytes, void* detour_fn, int32_t priority, ArkHookResult* out_result` | - |
| `unhook_native` | `bool` | `const ArkModContext* ctx, uint64_t hook_handle` | - |
| `unhook_mod_all` | `size_t` | `const ArkModContext* ctx` | - |
| `is_vtable_hooking_available` | `bool` | `void` | - |
| `is_inline_hooking_available` | `bool` | `void` | - |
| `is_code_patching_available` | `bool` | `void` | - |
| `get_aot_bridge_status` | `bool` | `ArkAotBridgeStatus* out_status` | - |

### `ark_host_hook_api.h` 关键常量宏

| 宏名 | 值 |
| :--- | :--- |
| `ARK_HOST_HOOK_API_MOD_ID` | `"ark"` |
| `ARK_HOST_HOOK_API_NAME` | `"hook"` |
| `ARK_HOST_HOOK_API_VERSION` | `0x00010001u` |

---

## `ArkHostBindingAPI`

- **头文件**：`sdk/c_api/ark_host_binding_api.h`
- **版本**：`v1.1`
- **说明**：Layered Host Binding Profile Queries & Key-Addressed Code Patches Service (ark:binding)
- **ModBus 发现**：`host->import_mod_api("ark", "binding", min_ver, &exp)`

### 方法列表（8 项）

| 方法名 | 返回类型 | 参数列表 | 对应 Lua API |
| :--- | :--- | :--- | :--- |
| `has_verified_binding_profile` | `bool` | `void` | - |
| `query_symbol` | `bool` | `const ArkModContext* ctx, const char* key, ArkVerifiedSymbolInfo* out_info` | - |
| `query_vtable_slot` | `bool` | `const ArkModContext* ctx, const char* key, size_t* out_slot` | - |
| `query_struct_offset` | `bool` | `const ArkModContext* ctx, const char* key, size_t* out_offset` | - |
| `has_code_patch` | `bool` | `const ArkModContext* ctx, const char* patch_key` | - |
| `apply_code_patch` | `bool` | `const ArkModContext* ctx, const char* patch_key` | - |
| `restore_code_patch` | `bool` | `const ArkModContext* ctx, const char* patch_key` | - |
| `query_class_metadata` | `bool` | `const ArkModContext* ctx, const char* rtti_name, ArkBindingClassMetadata* out_metadata` | - |

### `ark_host_binding_api.h` 关键常量宏

| 宏名 | 值 |
| :--- | :--- |
| `ARK_HOST_BINDING_API_MOD_ID` | `"ark"` |
| `ARK_HOST_BINDING_API_NAME` | `"binding"` |
| `ARK_HOST_BINDING_API_VERSION` | `0x00010001u` |

---

## `ArkHostBindingMetaAPI`

- **头文件**：`sdk/c_api/ark_host_binding_meta_api.h`
- **版本**：`v1.0`
- **说明**：Read-only binding class and static bridge metadata (ark:binding_meta)
- **ModBus 发现**：`host->import_mod_api("ark", "binding_meta", min_ver, &exp)`

### 方法列表（2 项）

| 方法名 | 返回类型 | 参数列表 | 对应 Lua API |
| :--- | :--- | :--- | :--- |
| `get_aot_bridge_status` | `bool` | `ArkAotBridgeStatus* out_status` | - |
| `query_class_metadata` | `bool` | `const ArkModContext* ctx, const char* rtti_name, ArkBindingClassMetadata* out_metadata` | - |

### `ark_host_binding_meta_api.h` 关键常量宏

| 宏名 | 值 |
| :--- | :--- |
| `ARK_HOST_BINDING_META_API_MOD_ID` | `"ark"` |
| `ARK_HOST_BINDING_META_API_NAME` | `"binding_meta"` |
| `ARK_HOST_BINDING_META_API_VERSION` | `0x00010000u` |

---

## `ArkHostLuaBridgeAPI`

- **头文件**：`sdk/c_api/ark_host_lua_bridge_api.h`
- **版本**：`v1.0`
- **说明**：Layered Host Native-to-Lua Marshalling Bridge Service (ark:lua_bridge)
- **ModBus 发现**：`host->import_mod_api("ark", "lua_bridge", min_ver, &exp)`

Since 2.3.0, register_lua_scene_role and unregister_lua_scene_role
always return false. Both slots remain for binary compatibility.

### 方法列表（19 项）

| 方法名 | 返回类型 | 参数列表 | 对应 Lua API |
| :--- | :--- | :--- | :--- |
| `register_lua_namespace` | `bool` | `const ArkModContext* ctx, const ArkNativeLuaNamespaceSpec* spec` | - |
| `unregister_lua_namespace` | `bool` | `const ArkModContext* ctx, const char* namespace_path` | - |
| `lua_create_table` | `ArkLuaTableHandle` | `ArkLuaCallContext* call, size_t array_hint, size_t hash_hint` | - |
| `lua_table_get_field` | `bool` | `ArkLuaCallContext* call, ArkLuaTableHandle table, const char* key, ArkValue* out_val` | - |
| `lua_table_set_field` | `bool` | `ArkLuaCallContext* call, ArkLuaTableHandle table, const char* key, const ArkValue* val` | - |
| `lua_table_get_index` | `bool` | `ArkLuaCallContext* call, ArkLuaTableHandle table, int64_t index, ArkValue* out_val` | - |
| `lua_table_set_index` | `bool` | `ArkLuaCallContext* call, ArkLuaTableHandle table, int64_t index, const ArkValue* val` | - |
| `lua_table_length` | `size_t` | `ArkLuaCallContext* call, ArkLuaTableHandle table` | - |
| `lua_table_foreach` | `bool` | `ArkLuaCallContext* call, ArkLuaTableHandle table, ArkLuaTableEntryFn visitor, void* user_data` | - |
| `lua_push_result` | `bool` | `ArkLuaCallContext* call, const ArkValue* val` | - |
| `lua_set_error` | `void` | `ArkLuaCallContext* call, const char* message` | - |
| `lua_retain_callback` | `ArkLuaCallbackRef` | `const ArkModContext* ctx, ArkLuaCallContext* call, ArkLuaCallbackRef transient_ref` | - |
| `lua_invoke_callback` | `bool` | `const ArkModContext* ctx, ArkLuaCallbackRef cb_ref, ArkLuaInvokeSetupFn setup_args, void* setup_user_data` | - |
| `lua_invoke_callback_ex` | `bool` | `const ArkModContext* ctx, ArkLuaCallbackRef cb_ref, ArkLuaInvokeSetupFn setup_args, void* setup_user_data, ArkLuaInvokeResultFn handle_results, void* result_user_data` | - |
| `lua_release_callback` | `void` | `const ArkModContext* ctx, ArkLuaCallbackRef cb_ref` | - |
| `register_lua_scene_role` | `bool` | `const ArkModContext* ctx, const ArkNativeLuaSceneRoleSpec* spec` | - |
| `unregister_lua_scene_role` | `bool` | `const ArkModContext* ctx, const char* role_name` | - |
| `register_lua_hook_payload` | `bool` | `const ArkModContext* ctx, const ArkNativeLuaHookPayloadSpec* spec` | - |
| `unregister_lua_hook_payload` | `bool` | `const ArkModContext* ctx, const char* type_tag` | - |

### `ark_host_lua_bridge_api.h` 关键常量宏

| 宏名 | 值 |
| :--- | :--- |
| `ARK_HOST_LUA_BRIDGE_API_MOD_ID` | `"ark"` |
| `ARK_HOST_LUA_BRIDGE_API_NAME` | `"lua_bridge"` |
| `ARK_HOST_LUA_BRIDGE_API_VERSION` | `0x00010000u` |

---

## `ArkHostJsonAPI`

- **头文件**：`sdk/c_api/ark_host_json_api.h`
- **版本**：`v1.0`
- **说明**：Layered Host RFC 8259 UTF-8 JSON Parser & String Escaper Service (ark:json)
- **ModBus 发现**：`host->import_mod_api("ark", "json", min_ver, &exp)`

### 方法列表（12 项）

| 方法名 | 返回类型 | 参数列表 | 对应 Lua API |
| :--- | :--- | :--- | :--- |
| `parse` | `ArkJsonDoc*` | `const char* utf8, size_t len, char* out_err, size_t err_cap` | - |
| `destroy` | `void` | `ArkJsonDoc* doc` | - |
| `root` | `ArkJsonNodeId` | `const ArkJsonDoc* doc` | - |
| `node_kind` | `int32_t` | `const ArkJsonDoc* doc, ArkJsonNodeId node` | - |
| `size` | `size_t` | `const ArkJsonDoc* doc, ArkJsonNodeId node` | - |
| `at_index` | `ArkJsonNodeId` | `const ArkJsonDoc* doc, ArkJsonNodeId node, size_t idx` | - |
| `find_key` | `ArkJsonNodeId` | `const ArkJsonDoc* doc, ArkJsonNodeId node, const char* key` | - |
| `as_bool` | `bool` | `const ArkJsonDoc* doc, ArkJsonNodeId node, bool* out_val` | - |
| `as_i64` | `bool` | `const ArkJsonDoc* doc, ArkJsonNodeId node, int64_t* out_val` | - |
| `as_f64` | `bool` | `const ArkJsonDoc* doc, ArkJsonNodeId node, double* out_val` | - |
| `as_string_view` | `bool` | `const ArkJsonDoc* doc, ArkJsonNodeId node, ArkStringView* out_sv` | - |
| `escape_string` | `bool` | `const char* utf8, size_t len, char* out_buf, size_t cap, size_t* out_len` | - |

### `ark_host_json_api.h` 枚举定义（1 项）

#### `enum ArkJsonKind`

```c
typedef enum ArkJsonKind {
    ARK_JSON_INVALID = 0,
    ARK_JSON_NULL = 1,
    ARK_JSON_BOOL = 2,
    ARK_JSON_NUMBER = 3,
    ARK_JSON_STRING = 4,
    ARK_JSON_ARRAY = 5,
    ARK_JSON_OBJECT = 6,
} ArkJsonKind;
```

### `ark_host_json_api.h` 关键常量宏

| 宏名 | 值 |
| :--- | :--- |
| `ARK_HOST_JSON_API_MOD_ID` | `"ark"` |
| `ARK_HOST_JSON_API_NAME` | `"json"` |
| `ARK_HOST_JSON_API_VERSION` | `0x00010000u` |

---

## `ArkCapabilitiesAPI`

- **头文件**：`sdk/c_api/ark_capabilities_api.h`
- **版本**：`v1.0`
- **说明**：Extensible String Capability IDs & 32-bit Legacy Bitmask Projection Service (ark:capabilities)
- **ModBus 发现**：`host->import_mod_api("ark", "capabilities", min_ver, &exp)`

### 方法列表（8 项）

| 方法名 | 返回类型 | 参数列表 | 对应 Lua API |
| :--- | :--- | :--- | :--- |
| `has_mod_capability_id` | `bool` | `const ArkModContext* ctx, const char* capability_id` | - |
| `list_mod_capability_ids` | `size_t` | `const ArkModContext* ctx, ArkCapabilityIdVisitor visitor, void* user_data` | - |
| `get_legacy_capability_mask` | `uint32_t` | `const ArkModContext* ctx` | - |
| `normalize_capability_id` | `bool` | `const char* name_or_id, char* out_buf, size_t out_cap` | - |
| `capability_id_to_legacy_flag` | `uint32_t` | `const char* capability_id` | - |
| `legacy_flag_to_capability_id` | `const char*` | `uint32_t single_flag` | - |
| `is_high_risk_capability_id` | `bool` | `const char* capability_id` | - |
| `is_offline_sandbox_capability_id` | `bool` | `const char* capability_id` | - |

### `ark_capabilities_api.h` 回调与类型定义

```c
```

### `ark_capabilities_api.h` 关键常量宏

| 宏名 | 值 |
| :--- | :--- |
| `ARK_CAPABILITIES_API_MOD_ID` | `"ark"` |
| `ARK_CAPABILITIES_API_NAME` | `"capabilities"` |
| `ARK_CAPABILITIES_API_VERSION` | `0x00010000u` |

