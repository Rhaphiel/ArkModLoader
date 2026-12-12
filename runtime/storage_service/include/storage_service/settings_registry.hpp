#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "ark/core/hal.hpp"
#include "ark/core/native_hook_registry.hpp"
#include "storage_service/settings_port.hpp"

namespace ark::runtime {

/**
 * Multi-Mod Settings Registry backing `SettingsLayerV2` and cross-device VTable UI injection.
 */
class SettingsRegistry : public ISettingsPort {
public:
    using ScopedTabHookBypass = ScopedSettingsTabHookBypass;

    SettingsRegistry();
    ~SettingsRegistry() override = default;

    bool register_category(SettingCategorySpec category) override;
    bool register_item(SettingItemSpec spec) override;
    bool update_item(SettingItemSpec spec) override;
    bool unregister_item(std::string_view item_id) override;
    size_t clear_items(std::string_view owner_mod_id,
                       std::string_view category = {},
                       std::string_view submenu_id = {}) override;
    void unregister_callback_owner(std::string_view callback_owner_id) override;
    void unregister_mod(std::string_view mod_id) override;

    [[nodiscard]] std::vector<SettingCategorySpec> categories() const override;
    [[nodiscard]] std::vector<SettingItemSpec> items_in_category(std::string_view category_id) const override;
    [[nodiscard]] std::vector<SettingItemSnapshot> all_item_snapshots(std::string_view category_filter = {}) const override;
    [[nodiscard]] std::vector<SettingItemSnapshot> all_item_snapshots_in_submenu(
        std::string_view category_filter, std::string_view submenu_id) const override;

    uint64_t add_change_listener(std::string mod_id, std::string item_id, SettingChangeListener listener) override;
    void remove_change_listener(uint64_t id) override;

    bool set_option(std::string_view item_id, int32_t option_index) override;
    [[nodiscard]] std::optional<int32_t> get_option(std::string_view item_id) const override;

    bool set_float(std::string_view item_id, float value) override;
    [[nodiscard]] std::optional<float> get_float(std::string_view item_id) const override;

    bool set_text(std::string_view item_id, std::string_view value) override;
    [[nodiscard]] std::optional<std::string> get_text(std::string_view item_id) const override;

    bool trigger_action(std::string_view item_id) override;

    bool register_mod_category(std::string mod_id, SettingCategorySpec category) override;
    bool register_mod_item(SettingItemSpec spec) override;
    bool update_mod_item(SettingItemSpec spec) override;
    bool remove_mod_item(std::string_view mod_id, std::string_view item_id) override;
    size_t clear_mod_items(std::string_view mod_id,
                           std::string_view category = {},
                           std::string_view submenu_id = {}) override;
    [[nodiscard]] bool has_mod_config(std::string_view mod_id) const override;
    [[nodiscard]] std::vector<SettingCategorySpec> mod_categories(std::string_view mod_id) const override;
    [[nodiscard]] std::vector<SettingItemSnapshot> mod_item_snapshots(
        std::string_view mod_id, std::string_view category_filter = {}) const override;
    [[nodiscard]] std::vector<SettingItemSnapshot> mod_item_snapshots_in_submenu(
        std::string_view mod_id, std::string_view category_filter, std::string_view submenu_id) const override;
    uint64_t add_mod_change_listener(std::string mod_id, std::string item_id, SettingChangeListener listener) override;
    bool set_mod_option(std::string_view mod_id, std::string_view item_id, int32_t option_index) override;
    [[nodiscard]] std::optional<int32_t> get_mod_option(std::string_view mod_id, std::string_view item_id) const override;
    bool set_mod_float(std::string_view mod_id, std::string_view item_id, float value) override;
    [[nodiscard]] std::optional<float> get_mod_float(std::string_view mod_id, std::string_view item_id) const override;
    bool set_mod_text(std::string_view mod_id, std::string_view item_id, std::string_view value) override;
    [[nodiscard]] std::optional<std::string> get_mod_text(std::string_view mod_id, std::string_view item_id) const override;
    bool trigger_mod_action(std::string_view mod_id, std::string_view item_id) override;
    [[nodiscard]] size_t mod_item_count(std::string_view mod_id) const override;

    void set_persistence_path(std::string path);
    bool save_to_file(std::string_view path) const;
    bool load_from_file(std::string_view path);
    bool reload_from_disk() override;
    bool save_persisted() const override;
    void set_writes_paused(bool paused) override;
    [[nodiscard]] bool writes_paused() const override;
    size_t sync_declarative_mod_settings(const core::ModManifest& manifest) override;
    void clear_declarative_mod_settings(std::string_view mod_id) override;

    [[nodiscard]] SettingsSignatureStatus verify_host_signatures(const core::IBinaryImage& image) const;
    bool install_inline_hooks(const core::IBinaryImage& image,
                              core::NativeHookRegistry& registry,
                              core::ILogger* logger = nullptr);
    void uninstall_inline_hooks();
    [[nodiscard]] bool inline_hooks_installed() const noexcept { return inline_installed_; }
    void set_tab_created_listener(SettingsTabCreatedListener listener);
    void notify_tab_created(void* tab_content_node, int32_t tab_index);

    [[nodiscard]] size_t item_count() const override;

private:
    struct StoredItem {
        SettingItemSpec spec;
        int32_t cur_option = 0;
        float cur_float = 0.0f;
        std::string cur_text;
    };
    struct ChangeSub {
        uint64_t id = 0;
        std::string owner_mod_id;
        std::string item_id;
        SettingChangeListener cb;
    };

    /* Unified storage backing both global NativeSettings and per-mod ModConfig domains. */
    struct DomainStore {
        bool scoped_by_mod = false;
        std::vector<SettingCategorySpec> categories;
        std::vector<StoredItem> items;
        std::unordered_map<std::string, int32_t> persisted_options;
        std::unordered_map<std::string, float> persisted_floats;
        std::unordered_map<std::string, std::string> persisted_texts;
        std::vector<ChangeSub> change_subs;

        [[nodiscard]] std::string persist_key(std::string_view mod_id, std::string_view item_id) const;
        [[nodiscard]] std::vector<StoredItem>::iterator find_item(std::string_view mod_id, std::string_view item_id);
        [[nodiscard]] std::vector<StoredItem>::const_iterator find_item(std::string_view mod_id, std::string_view item_id) const;
        bool register_category(SettingCategorySpec category);
        bool register_item(SettingItemSpec spec);
        bool update_item(SettingItemSpec spec);
        void apply_persisted_option(const std::string& pkey, int32_t val);
        void apply_persisted_float(const std::string& pkey, float val);
        void apply_persisted_text(const std::string& pkey, const std::string& val);
    };

    static float normalize_slider_value(const SettingItemSpec& spec, float raw) noexcept;

    core::NativeHookRegistry* registry_ = nullptr;
    uint64_t registry_hook_handle_ = 0;
    bool inline_installed_ = false;
    mutable std::mutex mutex_;
    std::atomic<bool> writes_paused_{false};
    std::string persistence_path_;
    DomainStore global_store_{false};
    DomainStore mod_store_{true};
    uint64_t next_change_sub_id_ = 1;
    SettingsTabCreatedListener tab_listener_;
};

} // namespace ark::runtime
