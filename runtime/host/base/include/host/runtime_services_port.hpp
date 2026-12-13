#pragma once

#include <string_view>

#include "ark_runtime_services_api.h"

namespace ark::runtime {

struct RuntimeServicesStorageOps {
    void* ctx = nullptr;
    bool (*get_string)(void* ctx, const char* bucket_id, const char* key,
                       char* out_buf, size_t out_cap, size_t* out_len) = nullptr;
    bool (*set_string)(void* ctx, const char* bucket_id, const char* key, const char* value) = nullptr;
    bool (*remove_key)(void* ctx, const char* bucket_id, const char* key) = nullptr;
    bool (*save)(void* ctx, const char* bucket_id) = nullptr;
    size_t (*list_entries)(void* ctx, const char* bucket_id, ArkKvEntryVisitor visitor, void* ud) = nullptr;
    bool (*get_bool)(void* ctx, const char* bucket_id, const char* key, bool* out_val) = nullptr;
    bool (*set_bool)(void* ctx, const char* bucket_id, const char* key, bool val) = nullptr;
};

struct RuntimeServicesSettingsOps {
    void* ctx = nullptr;
    bool (*register_category)(void* ctx, const char* id, const char* title, int32_t order) = nullptr;
    bool (*register_toggle)(void* ctx, const char* callback_owner_id, const char* item_owner_mod_id,
                            const char* item_id, const char* category,
                            const char* title, const char* description,
                            int32_t default_option,
                            ArkSettingOptionChangedFn on_changed, void* ud) = nullptr;
    bool (*unregister_item)(void* ctx, const char* item_id) = nullptr;
    void (*unregister_callback_owner)(void* ctx, const char* callback_owner_id) = nullptr;
    bool (*register_slider)(void* ctx, const char* callback_owner_id, const char* item_owner_mod_id,
                            const char* item_id, const char* category, const char* title,
                            const char* description, float min_val, float max_val, float default_val,
                            const char* submenu_id, ArkSettingFloatChangedFn on_changed, void* ud) = nullptr;
    bool (*register_action)(void* ctx, const char* callback_owner_id, const char* item_owner_mod_id,
                            const char* item_id, const char* category, const char* title,
                            const char* description, const char* button_label, const char* submenu_id,
                            ArkVoidCallback on_action, void* ud) = nullptr;
    bool (*register_text)(void* ctx, const char* callback_owner_id, const char* item_owner_mod_id,
                          const char* item_id, const char* category, const char* title,
                          const char* description, const char* default_text, const char* hint,
                          bool editable, const char* submenu_id,
                          ArkSettingTextChangedFn on_changed, void* ud) = nullptr;
    bool (*register_submenu)(void* ctx, const char* callback_owner_id, const char* item_owner_mod_id,
                             const char* item_id, const char* category, const char* title,
                             const char* description, const char* target_submenu_id,
                             const char* button_label, const char* parent_submenu_id,
                             ArkVoidCallback on_open, void* ud) = nullptr;
    bool (*mod_register_category)(void* ctx, const char* mod_id, const char* id,
                                  const char* title, int32_t order) = nullptr;
    bool (*mod_register_toggle)(void* ctx, const char* mod_id, const char* item_id,
                                const char* category, const char* title, const char* description,
                                const char* const* options, size_t option_count, int32_t default_option,
                                const char* submenu_id, ArkSettingOptionChangedFn on_changed, void* ud) = nullptr;
    bool (*mod_register_slider)(void* ctx, const char* mod_id, const char* item_id,
                                const char* category, const char* title, const char* description,
                                float min_val, float max_val, float default_val, const char* submenu_id,
                                ArkSettingFloatChangedFn on_changed, void* ud) = nullptr;
    bool (*mod_register_action)(void* ctx, const char* mod_id, const char* item_id,
                                const char* category, const char* title, const char* description,
                                const char* button_label, const char* submenu_id,
                                ArkVoidCallback on_action, void* ud) = nullptr;
    bool (*mod_register_text)(void* ctx, const char* mod_id, const char* item_id,
                              const char* category, const char* title, const char* description,
                              const char* default_text, const char* hint, bool editable,
                              const char* submenu_id, ArkSettingTextChangedFn on_changed, void* ud) = nullptr;
    bool (*mod_register_submenu)(void* ctx, const char* mod_id, const char* item_id,
                                 const char* category, const char* title, const char* description,
                                 const char* target_submenu_id, const char* button_label,
                                 const char* parent_submenu_id, ArkVoidCallback on_open, void* ud) = nullptr;
    bool (*mod_remove_item)(void* ctx, const char* mod_id, const char* item_id) = nullptr;
    size_t (*mod_clear_items)(void* ctx, const char* mod_id, const char* category, const char* submenu_id) = nullptr;
    bool (*mod_get_option)(void* ctx, const char* mod_id, const char* item_id, int32_t* out_option) = nullptr;
    bool (*mod_get_float)(void* ctx, const char* mod_id, const char* item_id, float* out_value) = nullptr;
    bool (*mod_set_option)(void* ctx, const char* mod_id, const char* item_id, int32_t option_index) = nullptr;
};

struct RuntimeServicesRegistryOps {
    void* ctx = nullptr;
    bool (*register_descriptor)(void* ctx, const char* owner_mod_id, const char* kind, const char* id,
                                const ArkRegistryDescriptorSpec* spec, bool allow_internal,
                                char* out_err, size_t out_err_cap) = nullptr;
    bool (*unregister_descriptor)(void* ctx, const char* kind, const char* id, const char* owner_mod_id) = nullptr;
    bool (*add_host_capabilities)(void* ctx, const char* const* caps, size_t count) = nullptr;
    bool (*has_capability)(void* ctx, const char* capability) = nullptr;
    bool (*is_module_active)(void* ctx, const char* module_id) = nullptr;
    double (*get_binding_coverage)(void* ctx, size_t* out_satisfied, size_t* out_total) = nullptr;
    size_t (*list_capabilities)(void* ctx, bool degraded_only, ArkCapabilityVisitor visitor, void* user_data) = nullptr;
};

struct RuntimeServicesHooksOps {
    void* ctx = nullptr;
    bool (*set_default_fallback)(void* ctx, const char* point_id, ArkVoidCallback fallback_fn, void* ud) = nullptr;
    size_t (*dispatch_observers)(void* ctx, const char* point_id, const char* type_tag, const void* payload_data) = nullptr;
    size_t (*run_modifiers)(void* ctx, const char* point_id, const char* type_tag, void* payload_data) = nullptr;
    bool (*invoke_replacement)(void* ctx, const char* point_id, const char* type_tag, void* payload_data) = nullptr;
};

struct RuntimeServicesCatalogOps {
    void* ctx = nullptr;
    bool (*get_local_custom_song)(void* ctx, const char* song_id, ArkLocalCustomSongInfo* out_info) = nullptr;
    bool (*reload)(void* ctx) = nullptr;
};

struct RuntimeServicesAudioOps {
    void* ctx = nullptr;
    bool (*play_sfx_file)(void* ctx, const char* path, bool loop, float volume) = nullptr;
    bool (*stop_sfx_file)(void* ctx, const char* path) = nullptr;
    bool (*set_bgm_source_override)(void* ctx, const char* owner_mod_id, const char* song_id,
                                    int32_t difficulty, float rate, const char* path) = nullptr;
};

struct RuntimeServicesVfsOps {
    void* ctx = nullptr;
    void (*purge_game_path_cache)(void* ctx) = nullptr;
};

struct RuntimeServicesLifecycleOps {
    void* ctx = nullptr;
    bool (*return_to_start_scene)(void* ctx) = nullptr;
    bool (*purge_texture_cache)(void* ctx) = nullptr;
};

struct RuntimeServicesManagerOps {
    void* ctx = nullptr;
    bool (*get_crash_status)(void* ctx, ArkCrashStatusSnapshot* out_status) = nullptr;
    bool (*install_profile_package)(void* ctx, const char* amod_path,
                                    char* out_err, size_t out_err_cap) = nullptr;
    bool (*import_mod_archive)(void* ctx, const char* archive_path, const char* display_name,
                               uint32_t* out_imported_count, char* out_err, size_t out_err_cap) = nullptr;
    bool (*reload_all)(void* ctx) = nullptr;
};

struct RuntimeServicesSettingsUiOps {
    void* ctx = nullptr;
    bool (*refresh)(void* ctx) = nullptr;
    bool (*go_back)(void* ctx) = nullptr;
    bool (*close)(void* ctx) = nullptr;
    uint64_t (*add_timeline_button)(void* ctx, const char* mod, const char* item, const char* title,
                                   ArkPauseTimelineQueryFn query, ArkPauseTimelineSeekFn seek, void* user_data) = nullptr;
    bool (*remove_timeline_button)(void* ctx, const char* mod, uint64_t handle) = nullptr;
};

/**
 * Domain-free Pure-Virtual Port for Assembling the Frozen `ark:runtime_services` C-ABI Table.
 *
 * Published by the zero-dependency `c_abi_bridge` compatibility facade module during `on_init()`;
 * each owning kernel module (`storage`, `registry`, `catalog`, `audio`, `vfs`) registers only its
 * own function slice during `on_runtime_ready()` without adding any cross-module DAG edge.
 */
class IRuntimeServicesRegistryPort {
public:
    static constexpr std::string_view kPortName = "IRuntimeServicesRegistryPort";

    virtual ~IRuntimeServicesRegistryPort() = default;

    virtual void register_storage_ops(const RuntimeServicesStorageOps& ops) noexcept = 0;
    virtual void register_settings_ops(const RuntimeServicesSettingsOps& ops) noexcept = 0;
    virtual void register_registry_ops(const RuntimeServicesRegistryOps& ops) noexcept = 0;
    virtual void register_hooks_ops(const RuntimeServicesHooksOps& ops) noexcept = 0;
    virtual void register_catalog_ops(const RuntimeServicesCatalogOps& ops) noexcept = 0;
    virtual void register_audio_ops(const RuntimeServicesAudioOps& ops) noexcept = 0;
    virtual void register_vfs_ops(const RuntimeServicesVfsOps& ops) noexcept = 0;
    virtual void register_lifecycle_ops(const RuntimeServicesLifecycleOps& ops) noexcept = 0;
    virtual void register_manager_ops(const RuntimeServicesManagerOps& ops) noexcept = 0;
    virtual void register_settings_ui_ops(const RuntimeServicesSettingsUiOps& ops) noexcept = 0;
};

} // namespace ark::runtime
