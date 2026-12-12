#ifndef ARK_MOD_LOADER_API_H
#define ARK_MOD_LOADER_API_H

/* AUTO-GENERATED from sdk/idl/core.yaml via tools/sdk_idl.py (M8.6). */
/* Do not edit manually; update the IDL and run `python tools/sdk_idl.py`. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ARK_API_VERSION_MAJOR 2u
#define ARK_API_VERSION_MINOR 2u
#define ARK_API_MAKE_VERSION(major, minor) ((((uint32_t)(major)) << 16) | ((uint32_t)(minor) & 0xFFFFu))
#define ARK_API_VERSION_MAJOR_OF(packed) (((uint32_t)(packed)) >> 16)
#define ARK_API_VERSION_MINOR_OF(packed) ((uint32_t)(packed) & 0xFFFFu)
#define ARK_API_VERSION_PACKED ARK_API_MAKE_VERSION(ARK_API_VERSION_MAJOR, ARK_API_VERSION_MINOR)
#define ARK_API_HAS_FIELD(api_ptr, struct_type, field_name) ((api_ptr) != NULL && (api_ptr)->struct_size >= (uint32_t)(offsetof(struct_type, field_name) + sizeof((api_ptr)->field_name)))

typedef struct ArkModContext ArkModContext;

typedef uint64_t ArkSceneHandle;

#define ARK_INVALID_SCENE_HANDLE ((ArkSceneHandle)0u)

typedef enum ArkEventResult {
    ARK_EVENT_PROPAGATE = 0,
    ARK_EVENT_STOP = 1 << 0,
    ARK_EVENT_CANCEL_DEFAULT = 1 << 1,
    ARK_EVENT_STOP_AND_CANCEL_DEFAULT = 3
} ArkEventResult;

typedef struct ArkVCallFrame {
    uint64_t gpr[8];
    uint64_t fpr[8];
    uint64_t indirect_result;
    uint64_t return_gpr[2];
    uint64_t return_fpr[4];
} ArkVCallFrame;

#define ARK_SHADOW_VTABLE_API_VERSION 0x00010002u

typedef ArkEventResult (*ArkVCallCallback)(ArkVCallFrame* frame, void* user_data);
typedef void (*ArkVCallProceedFn)(ArkVCallFrame* frame, void* proceed_ctx);
typedef void (*ArkVCallAroundCallback)(ArkVCallFrame* frame, ArkVCallProceedFn proceed, void* proceed_ctx, void* user_data);

typedef struct ArkShadowVTableAPI {
    uint32_t api_version;
    uint32_t struct_size;

    uint64_t (*hook_instance_vslot)(const ArkModContext* ctx, uint64_t node, const char* class_name, const char* slot_name, int32_t priority, ArkVCallCallback callback, void* user_data);
    uint64_t (*hook_class_vslot)(const ArkModContext* ctx, uint64_t node, const char* class_name, const char* slot_name, int32_t priority, ArkVCallCallback callback, void* user_data);
    bool (*unhook)(const ArkModContext* ctx, uint64_t handle);
    uintptr_t (*canonical_vtable_of)(const void* instance);
    uint64_t (*hook_instance_vslot_around)(const ArkModContext* ctx, uint64_t node, const char* class_name, const char* slot_name, int32_t priority, ArkVCallAroundCallback callback, void* user_data);
    uint64_t (*hook_class_vslot_around)(const ArkModContext* ctx, uint64_t node, const char* class_name, const char* slot_name, int32_t priority, ArkVCallAroundCallback callback, void* user_data);
} ArkShadowVTableAPI;

typedef enum ArkLogLevel {
    ARK_LOG_TRACE = 0,
    ARK_LOG_DEBUG = 1,
    ARK_LOG_INFO = 2,
    ARK_LOG_WARN = 3,
    ARK_LOG_ERROR = 4
} ArkLogLevel;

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
    ARK_CAP_ENGINE_REFLECT = 1u << 15
} ArkCapabilityFlags;

typedef enum ArkSandboxMode {
    ARK_SANDBOX_STANDARD = 0,
    ARK_SANDBOX_OFFLINE = 1
} ArkSandboxMode;

typedef enum ArkNetworkMode {
    ARK_NET_MODE_OFFICIAL = 0,
    ARK_NET_MODE_COMMUNITY = 1,
    ARK_NET_MODE_OFFLINE = 2
} ArkNetworkMode;

typedef struct ArkStringView {
    const char* data;
    size_t length;
} ArkStringView;

typedef struct ArkModMetadata {
    const char* id;
    const char* name;
    const char* version;
    uint32_t capabilities;
    int32_t load_priority;
} ArkModMetadata;

typedef struct ArkSceneEventInfo {
    ArkSceneHandle scene_handle;
    uint64_t root_node_handle;
    const char* scene_name;
} ArkSceneEventInfo;

typedef void (*ArkSceneCallback)(const ArkSceneEventInfo* event, void* user_data);
typedef void (*ArkFrameTickCallback)(float dt, void* user_data);

typedef struct ArkRttiClassInfo {
    uintptr_t typeinfo_addr;
    uintptr_t vtable_addr;
    size_t vfunc_count;
} ArkRttiClassInfo;

typedef enum ArkAotBridgeKind {
    ARK_AOT_BRIDGE_NONE = 0,
    ARK_AOT_BRIDGE_MACHO = 1,
    ARK_AOT_BRIDGE_ELF = 2
} ArkAotBridgeKind;

typedef struct ArkAotBridgeStatus {
    ArkAotBridgeKind kind;
    uint32_t bridge_abi_version;
    uint32_t inline_count;
    uint32_t gate_count;
    uint32_t immediate_count;
} ArkAotBridgeStatus;

typedef struct ArkBindingClassMetadata {
    uint32_t class_id;
    uint32_t vtable_length;
    const char* rtti_name;
    const char* const* base_rtti_names;
    size_t base_count;
} ArkBindingClassMetadata;

typedef enum ArkHookKind {
    ARK_HOOK_VTABLE_SLOT = 0,
    ARK_HOOK_INLINE = 1
} ArkHookKind;

typedef struct ArkHookResult {
    uint64_t handle;
    void* const* next_fn_slot;
    void* original_fn;
} ArkHookResult;

typedef struct ArkModApiExport {
    const char* owner_mod_id;
    const char* api_name;
    uint32_t api_version;
    uint32_t struct_size;
    const void* api_table;
} ArkModApiExport;

typedef void (*ArkModBusCallback)(const char* topic, const char* sender_mod_id, const char* payload_json, void* user_data);

typedef struct ArkModBinaryEvent {
    const char* topic;
    const char* sender_mod_id;
    uint32_t type_tag;
    uint32_t struct_size;
    const void* payload_data;
} ArkModBinaryEvent;

typedef void (*ArkModBinaryEventCallback)(const ArkModBinaryEvent* event, void* user_data);

#define ARK_EVENT_TOPIC_SANDBOX_CHANGED "ark.sandbox_changed"
#define ARK_EVENT_TAG_SANDBOX_CHANGED 0x41534258u
#define ARK_EVENT_TOPIC_MOD_UNLOADED "ark.mod_unloaded"
#define ARK_EVENT_TAG_MOD_UNLOADED 0x414D554Cu

typedef struct ArkSandboxChangedEvent {
    ArkSandboxMode mode;
} ArkSandboxChangedEvent;

typedef struct ArkModUnloadedEvent {
    char mod_id[128];
} ArkModUnloadedEvent;

typedef struct ArkLuaCallContext ArkLuaCallContext;

typedef uint64_t ArkLuaTableHandle;
typedef uint64_t ArkLuaCallbackRef;

#define ARK_INVALID_LUA_TABLE_HANDLE ((ArkLuaTableHandle)0u)
#define ARK_INVALID_LUA_CALLBACK_REF ((ArkLuaCallbackRef)0u)

typedef enum ArkValueType {
    ARK_VAL_NIL = 0,
    ARK_VAL_BOOL = 1,
    ARK_VAL_INT = 2,
    ARK_VAL_NUMBER = 3,
    ARK_VAL_STRING = 4,
    ARK_VAL_TABLE = 5,
    ARK_VAL_CALLBACK = 6
} ArkValueType;

typedef enum ArkLuaAccessTier {
    ARK_LUA_TIER_STANDARD = 0,
    ARK_LUA_TIER_OFFLINE_ONLY = 1,
    ARK_LUA_TIER_PRIVILEGED = 2
} ArkLuaAccessTier;

typedef enum ArkLuaThreadAffinity {
    ARK_LUA_THREAD_ANY = 0,
    ARK_LUA_THREAD_MAIN_GL = 1
} ArkLuaThreadAffinity;

typedef enum ArkLuaStability {
    ARK_LUA_STABILITY_STABLE = 0,
    ARK_LUA_STABILITY_EXPERIMENTAL = 1,
    ARK_LUA_STABILITY_DEPRECATED = 2
} ArkLuaStability;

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

typedef bool (*ArkNativeLuaFn)(ArkLuaCallContext* call, const char* caller_mod_id, const ArkValue* args, size_t arg_count, void* user_data);
typedef void (*ArkLuaInvokeSetupFn)(ArkLuaCallContext* call, void* user_data);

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

typedef struct ArkNativeLuaNamespaceSpec {
    const char* namespace_path;
    const ArkNativeLuaFunctionSpec* functions;
    size_t function_count;
    const char* since;
    const char* doc;
    ArkLuaStability default_stability;
    uint8_t reserved[4];
} ArkNativeLuaNamespaceSpec;

typedef bool (*ArkRttiClassVisitor)(const char* class_name, const ArkRttiClassInfo* info, void* user_data);

typedef struct ArkVerifiedSymbolInfo {
    uintptr_t rva;
    uintptr_t resolved_addr;
    uint8_t expected_prologue[16];
    uint8_t verified;
    uint8_t has_prologue;
    uint8_t reserved[6];
} ArkVerifiedSymbolInfo;

typedef bool (*ArkLuaTableEntryFn)(ArkLuaCallContext* call, const ArkValue* key, const ArkValue* value, void* user_data);
typedef void (*ArkLuaInvokeResultFn)(ArkLuaCallContext* call, const ArkValue* results, size_t result_count, void* user_data);
typedef bool (*ArkLuaSceneActiveRootFn)(uint64_t* out_root, void* user_data);
typedef bool (*ArkLuaSceneReadFn)(ArkLuaCallContext* call, const char* member, const char* key, void* user_data);
typedef bool (*ArkLuaSceneSetHiddenFn)(bool hidden, void* user_data);

typedef struct ArkNativeLuaSceneRoleSpec {
    const char* role_name;
    bool requires_active;
    uint8_t reserved[7];
    ArkLuaSceneActiveRootFn active_root;
    ArkLuaSceneReadFn read;
    ArkLuaSceneSetHiddenFn set_native_ui_hidden;
    void* user_data;
} ArkNativeLuaSceneRoleSpec;

typedef bool (*ArkLuaHookPushFn)(ArkLuaCallContext* call, const void* payload_data, void* user_data);
typedef void (*ArkLuaHookApplyModifyFn)(ArkLuaCallContext* call, const ArkValue* result, ArkLuaTableHandle input_table, void* payload_data, void* user_data);
typedef bool (*ArkLuaHookApplyReplaceFn)(ArkLuaCallContext* call, const ArkValue* result, void* payload_data, void* user_data);

typedef struct ArkNativeLuaHookPayloadSpec {
    const char* type_tag;
    ArkLuaHookPushFn push;
    ArkLuaHookApplyModifyFn apply_modify;
    ArkLuaHookApplyReplaceFn apply_replace;
    void* user_data;
} ArkNativeLuaHookPayloadSpec;

typedef struct ArkHostAPI {
    uint32_t api_version;
    uint32_t struct_size;

    void (*log)(ArkLogLevel level, const char* tag, const char* message);
    const char* (*get_mod_id)(const ArkModContext* ctx);
    const char* (*get_mod_data_dir)(const ArkModContext* ctx);
    ArkSandboxMode (*get_sandbox_mode)(void);
    ArkNetworkMode (*get_network_mode)(void);
    const char* (*get_mods_root_dir)(void);
    const char* (*get_cache_dir)(void);
    const char* (*get_game_build_id)(void);
    bool (*is_safe_mode)(void);
    bool (*export_mod_api)(const ArkModContext* ctx, const char* api_name, uint32_t api_version, const void* api_table, uint32_t struct_size);
    bool (*import_mod_api)(const char* owner_mod_id, const char* api_name, uint32_t min_api_version, ArkModApiExport* out_export);
    bool (*unexport_mod_api)(const ArkModContext* ctx, const char* api_name);
    bool (*publish_mod_event)(const ArkModContext* ctx, const char* topic, const char* payload_json);
    uint64_t (*subscribe_mod_event)(const ArkModContext* ctx, const char* topic, ArkModBusCallback cb, void* user_data);
    void (*unsubscribe_mod_event)(const ArkModContext* ctx, uint64_t sub_handle);
    bool (*publish_binary_event)(const ArkModContext* ctx, const char* topic, uint32_t type_tag, const void* payload_data, uint32_t struct_size);
    uint64_t (*subscribe_binary_event)(const ArkModContext* ctx, const char* topic, ArkModBinaryEventCallback cb, void* user_data);
    void (*unsubscribe_binary_event)(const ArkModContext* ctx, uint64_t sub_handle);
} ArkHostAPI;

typedef uint32_t (*ArkModApiVersionFn)(void);
typedef bool (*ArkModInitFn)(const ArkModContext* ctx, const ArkHostAPI* host, const ArkModMetadata** out_meta);

#define ARK_DISPATCH_API_VERSION 0x00010000u
#define ARK_EVENT_V2_API_VERSION 0x00010000u

typedef enum ArkDispatchStatus {
    ARK_DISPATCH_OK = 0,
    ARK_DISPATCH_NOT_FOUND = 1,
    ARK_DISPATCH_SIGNATURE_MISMATCH = 2,
    ARK_DISPATCH_INVALID_ARGUMENT = 3,
    ARK_DISPATCH_HANDLER_ERROR = 4,
    ARK_DISPATCH_RECURSION_LIMIT = 5
} ArkDispatchStatus;

typedef bool (*ArkDispatchReply)(const char* json, size_t size, void* context);
typedef ArkDispatchStatus (*ArkDispatchHandler)(const char* json, size_t size, ArkDispatchReply reply, void* reply_context, void* user_data);

typedef struct ArkDispatchAPI {
    uint32_t api_version;
    uint32_t struct_size;

    uint64_t (*register_handler)(const ArkModContext* ctx, const char* channel, uint32_t signature_hash, ArkDispatchHandler handler, void* user_data);
    bool (*unregister_handler)(const ArkModContext* ctx, uint64_t handle);
    ArkDispatchStatus (*call)(const ArkModContext* ctx, const char* channel, uint32_t signature_hash, const char* json, size_t size, ArkDispatchReply reply, void* reply_context);
} ArkDispatchAPI;

typedef ArkEventResult (*ArkModEventV2Callback)(const char* topic, const char* sender, const char* json, void* user_data);

typedef struct ArkEventV2API {
    uint32_t api_version;
    uint32_t struct_size;

    uint64_t (*subscribe)(const ArkModContext* ctx, const char* topic, int32_t priority, const char* topic_prefix, ArkModEventV2Callback callback, void* user_data);
    bool (*unsubscribe)(const ArkModContext* ctx, uint64_t handle);
    ArkEventResult (*publish)(const ArkModContext* ctx, const char* topic, const char* json);
} ArkEventV2API;

typedef void (*ArkModShutdownFn)(void);

#ifdef __cplusplus
}
#endif

#endif /* ARK_MOD_LOADER_API_H */
