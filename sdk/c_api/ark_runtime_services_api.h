#ifndef ARK_RUNTIME_SERVICES_API_H
#define ARK_RUNTIME_SERVICES_API_H

/* AUTO-GENERATED from sdk/idl/runtime_services.yaml via tools/sdk_idl.py (M8.6). */
/* Do not edit manually; update the IDL and run `python tools/sdk_idl.py`. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ARK_RUNTIME_SERVICES_API_MOD_ID "ark"
#define ARK_RUNTIME_SERVICES_API_NAME "runtime_services"
#define ARK_RUNTIME_SERVICES_API_VERSION 0x00010008u

typedef bool (*ArkPauseTimelineQueryFn)(int32_t* current_ms, int32_t* duration_ms, void* user_data);
typedef bool (*ArkPauseTimelineSeekFn)(int32_t target_ms, void* user_data);
typedef bool (*ArkKvEntryVisitor)(const char* key, const char* value, void* user_data);
typedef bool (*ArkCapabilityVisitor)(const char* capability, void* user_data);
typedef void (*ArkVoidCallback)(void* user_data);
typedef void (*ArkSettingOptionChangedFn)(int32_t new_option, void* user_data);
typedef void (*ArkSettingFloatChangedFn)(float new_value, void* user_data);
typedef void (*ArkSettingTextChangedFn)(const char* new_text, void* user_data);

typedef struct ArkRegistryAttrPair {
    const char* key;
    const char* value;
} ArkRegistryAttrPair;

typedef struct ArkRegistryDescriptorSpec {
    const char* base_id;
    const char* description;
    const char* required_capability;
    uint32_t access_tier;
    uint8_t builtin;
    uint8_t reserved[3];
    const ArkRegistryAttrPair* attributes;
    size_t attribute_count;
} ArkRegistryDescriptorSpec;

typedef struct ArkLocalCustomSongInfo {
    char pack_id[128];
    uint32_t difficulty_mask;
    uint8_t found;
    uint8_t reserved[3];
} ArkLocalCustomSongInfo;

typedef struct ArkCrashStatusSnapshot {
    uint32_t struct_size;
    int32_t consecutive_crashes;
    int32_t last_crash_signal;
    uint32_t quarantined_count;
    uint8_t safe_mode;
    uint8_t safe_mode_exit_scheduled;
    uint8_t targeted_quarantine_applied;
    uint8_t reserved[5];
    char last_culprit_mod[128];
    char last_crash_phase[64];
    char safe_mode_reason[256];
} ArkCrashStatusSnapshot;

typedef struct ArkRuntimeServicesAPI {
    uint32_t api_version;
    uint32_t struct_size;

    bool (*storage_get_string)(const char* bucket_id, const char* key, char* out_buf, size_t out_cap, size_t* out_len);
    bool (*storage_set_string)(const char* bucket_id, const char* key, const char* value);
    bool (*storage_remove_key)(const char* bucket_id, const char* key);
    bool (*storage_save)(const char* bucket_id);
    size_t (*storage_list_entries)(const char* bucket_id, ArkKvEntryVisitor visitor, void* user_data);
    bool (*storage_get_bool)(const char* bucket_id, const char* key, bool* out_val);
    bool (*storage_set_bool)(const char* bucket_id, const char* key, bool val);
    bool (*registry_register_descriptor)(const char* owner_mod_id, const char* kind, const char* id, const ArkRegistryDescriptorSpec* spec, bool allow_internal, char* out_err, size_t out_err_cap);
    bool (*registry_unregister_descriptor)(const char* kind, const char* id, const char* owner_mod_id);
    bool (*registry_add_host_capabilities)(const char* const* caps, size_t count);
    bool (*hooks_set_default_fallback)(const char* point_id, ArkVoidCallback fallback_fn, void* user_data);
    size_t (*hooks_dispatch_observers)(const char* point_id, const char* type_tag, const void* payload_data);
    size_t (*hooks_run_modifiers)(const char* point_id, const char* type_tag, void* payload_data);
    bool (*hooks_invoke_replacement)(const char* point_id, const char* type_tag, void* payload_data);
    bool (*settings_register_category)(const char* id, const char* title, int32_t order);
    bool (*settings_register_toggle)(const char* callback_owner_id, const char* item_owner_mod_id, const char* item_id, const char* category, const char* title, const char* description, int32_t default_option, ArkSettingOptionChangedFn on_changed, void* user_data);
    bool (*settings_unregister_item)(const char* item_id);
    void (*settings_unregister_callback_owner)(const char* callback_owner_id);
    bool (*catalog_get_local_custom_song)(const char* song_id, ArkLocalCustomSongInfo* out_info);
    bool (*audio_play_sfx_file)(const char* path, bool loop, float volume);
    bool (*audio_stop_sfx_file)(const char* path);
    void (*vfs_purge_game_path_cache)(void);
    bool (*read_game_std_string)(const void* game_str, char* out_buf, size_t out_cap, size_t* out_len);
    bool (*init_game_std_string)(void* raw_24b_storage, const char* data, size_t len);
    void (*destroy_game_std_string)(void* raw_24b_storage);
    bool (*registry_has_capability)(const char* capability);
    bool (*registry_is_module_active)(const char* module_id);
    double (*registry_get_binding_coverage)(size_t* out_satisfied, size_t* out_total);
    size_t (*registry_list_capabilities)(bool degraded_only, ArkCapabilityVisitor visitor, void* user_data);
    bool (*binding_has_code_patch)(const void* mod_ctx, const char* patch_key);
    bool (*binding_apply_code_patch)(const void* mod_ctx, const char* patch_key);
    bool (*binding_restore_code_patch)(const void* mod_ctx, const char* patch_key);
    bool (*settings_register_slider)(const char* callback_owner_id, const char* item_owner_mod_id, const char* item_id, const char* category, const char* title, const char* description, float min_val, float max_val, float default_val, const char* submenu_id, ArkSettingFloatChangedFn on_changed, void* user_data);
    bool (*settings_register_action)(const char* callback_owner_id, const char* item_owner_mod_id, const char* item_id, const char* category, const char* title, const char* description, const char* button_label, const char* submenu_id, ArkVoidCallback on_action, void* user_data);
    bool (*settings_register_text)(const char* callback_owner_id, const char* item_owner_mod_id, const char* item_id, const char* category, const char* title, const char* description, const char* default_text, const char* hint, bool editable, const char* submenu_id, ArkSettingTextChangedFn on_changed, void* user_data);
    bool (*settings_register_submenu)(const char* callback_owner_id, const char* item_owner_mod_id, const char* item_id, const char* category, const char* title, const char* description, const char* target_submenu_id, const char* button_label, const char* parent_submenu_id, ArkVoidCallback on_open, void* user_data);
    bool (*settings_mod_register_category)(const char* mod_id, const char* id, const char* title, int32_t order);
    bool (*settings_mod_register_toggle)(const char* mod_id, const char* item_id, const char* category, const char* title, const char* description, const char* const* options, size_t option_count, int32_t default_option, const char* submenu_id, ArkSettingOptionChangedFn on_changed, void* user_data);
    bool (*settings_mod_register_slider)(const char* mod_id, const char* item_id, const char* category, const char* title, const char* description, float min_val, float max_val, float default_val, const char* submenu_id, ArkSettingFloatChangedFn on_changed, void* user_data);
    bool (*settings_mod_register_action)(const char* mod_id, const char* item_id, const char* category, const char* title, const char* description, const char* button_label, const char* submenu_id, ArkVoidCallback on_action, void* user_data);
    bool (*settings_mod_register_text)(const char* mod_id, const char* item_id, const char* category, const char* title, const char* description, const char* default_text, const char* hint, bool editable, const char* submenu_id, ArkSettingTextChangedFn on_changed, void* user_data);
    bool (*settings_mod_register_submenu)(const char* mod_id, const char* item_id, const char* category, const char* title, const char* description, const char* target_submenu_id, const char* button_label, const char* parent_submenu_id, ArkVoidCallback on_open, void* user_data);
    bool (*settings_mod_remove_item)(const char* mod_id, const char* item_id);
    size_t (*settings_mod_clear_items)(const char* mod_id, const char* category, const char* submenu_id);
    bool (*lifecycle_return_to_start_scene)(void);
    bool (*lifecycle_purge_caches)(void);
    bool (*catalog_reload)(void);
    bool (*audio_set_bgm_source_override)(const char* owner_mod_id, const char* song_id, int32_t difficulty, float rate, const char* host_audio_path);
    bool (*manager_get_crash_status)(ArkCrashStatusSnapshot* out_status);
    bool (*manager_install_profile_package)(const char* amod_path, char* out_err, size_t out_err_cap);
    bool (*manager_import_mod_archive)(const char* archive_path, const char* display_name, uint32_t* out_imported_count, char* out_err, size_t out_err_cap);
    bool (*manager_reload_all)(void);
    bool (*settings_ui_refresh)(void);
    bool (*settings_ui_go_back)(void);
    bool (*settings_ui_close)(void);
    uint64_t (*pause_add_timeline_button)(const char* mod_id, const char* item_id, const char* title, ArkPauseTimelineQueryFn query, ArkPauseTimelineSeekFn seek, void* user_data);
    bool (*pause_remove_timeline_button)(const char* mod_id, uint64_t handle);
    bool (*settings_mod_get_option)(const char* mod_id, const char* item_id, int32_t* out_option);
    bool (*settings_mod_get_float)(const char* mod_id, const char* item_id, float* out_value);
    bool (*settings_mod_set_option)(const char* mod_id, const char* item_id, int32_t option_index);
} ArkRuntimeServicesAPI;

#ifdef __cplusplus
}
#endif

#endif /* ARK_RUNTIME_SERVICES_API_H */
