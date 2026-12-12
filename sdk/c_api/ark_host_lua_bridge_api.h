#ifndef ARK_HOST_LUA_BRIDGE_API_H
#define ARK_HOST_LUA_BRIDGE_API_H

/* AUTO-GENERATED from sdk/idl/host_lua_bridge.yaml via tools/sdk_idl.py (M8.6). */
/* Do not edit manually; update the IDL and run `python tools/sdk_idl.py`. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "ark_api.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Layered Host Native-to-Lua Bridge ModBus service (`"ark"`, `"lua_bridge"`, ADR-004).
 * Discovered via `host->import_mod_api("ark", "lua_bridge", ARK_HOST_LUA_BRIDGE_API_VERSION, &exp)`.
 */

#define ARK_HOST_LUA_BRIDGE_API_MOD_ID "ark"
#define ARK_HOST_LUA_BRIDGE_API_NAME "lua_bridge"
#define ARK_HOST_LUA_BRIDGE_API_VERSION 0x00010000u

/**
 * Since 2.3.0, register_lua_scene_role and unregister_lua_scene_role
 * always return false. Both slots remain for binary compatibility.
 */
typedef struct ArkHostLuaBridgeAPI {
    uint32_t api_version;
    uint32_t struct_size;

    bool (*register_lua_namespace)(const ArkModContext* ctx, const ArkNativeLuaNamespaceSpec* spec);
    bool (*unregister_lua_namespace)(const ArkModContext* ctx, const char* namespace_path);
    ArkLuaTableHandle (*lua_create_table)(ArkLuaCallContext* call, size_t array_hint, size_t hash_hint);
    bool (*lua_table_get_field)(ArkLuaCallContext* call, ArkLuaTableHandle table, const char* key, ArkValue* out_val);
    bool (*lua_table_set_field)(ArkLuaCallContext* call, ArkLuaTableHandle table, const char* key, const ArkValue* val);
    bool (*lua_table_get_index)(ArkLuaCallContext* call, ArkLuaTableHandle table, int64_t index, ArkValue* out_val);
    bool (*lua_table_set_index)(ArkLuaCallContext* call, ArkLuaTableHandle table, int64_t index, const ArkValue* val);
    size_t (*lua_table_length)(ArkLuaCallContext* call, ArkLuaTableHandle table);
    bool (*lua_table_foreach)(ArkLuaCallContext* call, ArkLuaTableHandle table, ArkLuaTableEntryFn visitor, void* user_data);
    bool (*lua_push_result)(ArkLuaCallContext* call, const ArkValue* val);
    void (*lua_set_error)(ArkLuaCallContext* call, const char* message);
    ArkLuaCallbackRef (*lua_retain_callback)(const ArkModContext* ctx, ArkLuaCallContext* call, ArkLuaCallbackRef transient_ref);
    bool (*lua_invoke_callback)(const ArkModContext* ctx, ArkLuaCallbackRef cb_ref, ArkLuaInvokeSetupFn setup_args, void* setup_user_data);
    bool (*lua_invoke_callback_ex)(const ArkModContext* ctx, ArkLuaCallbackRef cb_ref, ArkLuaInvokeSetupFn setup_args, void* setup_user_data, ArkLuaInvokeResultFn handle_results, void* result_user_data);
    void (*lua_release_callback)(const ArkModContext* ctx, ArkLuaCallbackRef cb_ref);
    bool (*register_lua_scene_role)(const ArkModContext* ctx, const ArkNativeLuaSceneRoleSpec* spec);
    bool (*unregister_lua_scene_role)(const ArkModContext* ctx, const char* role_name);
    bool (*register_lua_hook_payload)(const ArkModContext* ctx, const ArkNativeLuaHookPayloadSpec* spec);
    bool (*unregister_lua_hook_payload)(const ArkModContext* ctx, const char* type_tag);
} ArkHostLuaBridgeAPI;

#ifdef __cplusplus
}
#endif

#endif /* ARK_HOST_LUA_BRIDGE_API_H */
