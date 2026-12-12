#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace ark::core {
struct ModManifest;
}

namespace ark::runtime {

struct SettingsSignatureStatus {
    bool tab_content_create_ok = false;
    bool create_row_ok = false;
    [[nodiscard]] bool all_ok() const noexcept { return tab_content_create_ok && create_row_ok; }
};

using SettingsTabCreatedListener = std::function<void(void* tab_content_node, int32_t tab_index)>;

enum class SettingControlType : uint8_t {
    Toggle = 0,       /* Multi-option selector (maps directly to SettingsLayerV2TextToggle) */
    Slider = 1,       /* Continuous or integer slider [min_value, max_value] */
    ActionButton = 2, /* One-shot action row */
    TextDisplay = 3,  /* Read-only text/status display row */
    TextInput = 4,    /* Editable text field row */
    Submenu = 5,      /* Navigates into a child submenu page (target_submenu_id) */
    FilePicker = 6,   /* File path selector (backed by OS picker / string persistence) */
    Header = 7        /* Non-interactive section title divider */
};

enum class SettingTarget : uint8_t {
    NativeSettings = 0, /* Native SettingsLayerV2 pages (ark.settings.*) */
    ModConfig      = 1  /* Per-mod private 2-level Config UI in ModManager (ark.mod_settings.*) */
};

struct SettingItemSpec {
    std::string id;
    std::string owner_mod_id;
    std::string category;
    std::string title;
    std::string description;
    SettingControlType type = SettingControlType::Toggle;

    std::vector<std::string> options;
    int32_t default_option = 0;

    float min_value = 0.0f;
    float max_value = 1.0f;
    float default_float = 0.0f;

    std::function<void(int32_t option_index)> on_option_changed;
    std::function<void(float value)> on_float_changed;
    std::function<void()> on_action;
    SettingTarget target = SettingTarget::NativeSettings;
    std::string callback_owner_id;

    std::string submenu_id;        /* Empty = root page; non-empty = displayed inside this submenu */
    std::string target_submenu_id; /* For SettingControlType::Submenu */
    std::string default_text;      /* Initial/display text for TextDisplay / TextInput / FilePicker */
    std::string hint;              /* Input placeholder for TextInput / FilePicker */
    std::function<void(const std::string& value)> on_text_changed;

    /* Declarative mod.json setting metadata */
    bool is_integer = false;       /* Rounds slider values to whole integers */
    float step = 0.0f;             /* Optional step increment (>0 snaps slider steps) */
    bool requires_restart = false; /* Displays restart-required badge in config UI */
    bool declarative = false;      /* True when registered from mod.json settings (survives mod disable) */
    std::string file_mime = "*/*"; /* MIME filter for FilePicker */
    int32_t order = 100;           /* Display order hint */
};

struct SettingCategorySpec {
    std::string id;
    std::string label;
    int32_t order = 100;
    SettingTarget target = SettingTarget::NativeSettings;
    std::string owner_mod_id;
};

struct SettingItemSnapshot {
    SettingItemSpec spec;
    int32_t cur_option = 0;
    float cur_float = 0.0f;
    std::string cur_text;
};

using SettingChangeListener = std::function<void(std::string_view item_id, int32_t option_index, float float_value)>;

/* Suppresses tab_counter increment when NativeMenuService builds extra settings tabs. */
struct ScopedSettingsTabHookBypass {
    ScopedSettingsTabHookBypass() noexcept;
    ~ScopedSettingsTabHookBypass() noexcept;
    ScopedSettingsTabHookBypass(const ScopedSettingsTabHookBypass&) = delete;
    ScopedSettingsTabHookBypass& operator=(const ScopedSettingsTabHookBypass&) = delete;
};

/**
 * Narrow Pure-Virtual Service Port for Multi-Mod Settings Registry (`storage`).
 */
class ISettingsPort {
public:
    static constexpr std::string_view kPortName = "ISettingsPort";

    virtual ~ISettingsPort() = default;

    virtual bool register_category(SettingCategorySpec category) = 0;
    virtual bool register_item(SettingItemSpec spec) = 0;
    virtual bool update_item(SettingItemSpec spec) = 0;
    virtual bool unregister_item(std::string_view item_id) = 0;
    virtual size_t clear_items(std::string_view owner_mod_id,
                               std::string_view category = {},
                               std::string_view submenu_id = {}) = 0;
    virtual void unregister_callback_owner(std::string_view callback_owner_id) = 0;
    virtual void unregister_mod(std::string_view mod_id) = 0;

    [[nodiscard]] virtual std::vector<SettingCategorySpec> categories() const = 0;
    [[nodiscard]] virtual std::vector<SettingItemSpec> items_in_category(std::string_view category_id) const = 0;
    [[nodiscard]] virtual std::vector<SettingItemSnapshot> all_item_snapshots(std::string_view category_filter = {}) const = 0;
    [[nodiscard]] virtual std::vector<SettingItemSnapshot> all_item_snapshots_in_submenu(
        std::string_view category_filter, std::string_view submenu_id) const = 0;

    virtual uint64_t add_change_listener(std::string mod_id, std::string item_id, SettingChangeListener listener) = 0;
    virtual void remove_change_listener(uint64_t id) = 0;

    virtual bool set_option(std::string_view item_id, int32_t option_index) = 0;
    [[nodiscard]] virtual std::optional<int32_t> get_option(std::string_view item_id) const = 0;

    virtual bool set_float(std::string_view item_id, float value) = 0;
    [[nodiscard]] virtual std::optional<float> get_float(std::string_view item_id) const = 0;

    virtual bool set_text(std::string_view item_id, std::string_view value) = 0;
    [[nodiscard]] virtual std::optional<std::string> get_text(std::string_view item_id) const = 0;

    virtual bool trigger_action(std::string_view item_id) = 0;

    virtual bool register_mod_category(std::string mod_id, SettingCategorySpec category) = 0;
    virtual bool register_mod_item(SettingItemSpec spec) = 0;
    virtual bool update_mod_item(SettingItemSpec spec) = 0;
    virtual bool remove_mod_item(std::string_view mod_id, std::string_view item_id) = 0;
    virtual size_t clear_mod_items(std::string_view mod_id,
                                   std::string_view category = {},
                                   std::string_view submenu_id = {}) = 0;
    [[nodiscard]] virtual bool has_mod_config(std::string_view mod_id) const = 0;
    [[nodiscard]] virtual std::vector<SettingCategorySpec> mod_categories(std::string_view mod_id) const = 0;
    [[nodiscard]] virtual std::vector<SettingItemSnapshot> mod_item_snapshots(
        std::string_view mod_id, std::string_view category_filter = {}) const = 0;
    [[nodiscard]] virtual std::vector<SettingItemSnapshot> mod_item_snapshots_in_submenu(
        std::string_view mod_id, std::string_view category_filter, std::string_view submenu_id) const = 0;
    virtual uint64_t add_mod_change_listener(std::string mod_id, std::string item_id, SettingChangeListener listener) = 0;
    virtual bool set_mod_option(std::string_view mod_id, std::string_view item_id, int32_t option_index) = 0;
    [[nodiscard]] virtual std::optional<int32_t> get_mod_option(std::string_view mod_id, std::string_view item_id) const = 0;
    virtual bool set_mod_float(std::string_view mod_id, std::string_view item_id, float value) = 0;
    [[nodiscard]] virtual std::optional<float> get_mod_float(std::string_view mod_id, std::string_view item_id) const = 0;
    virtual bool set_mod_text(std::string_view mod_id, std::string_view item_id, std::string_view value) = 0;
    [[nodiscard]] virtual std::optional<std::string> get_mod_text(std::string_view mod_id, std::string_view item_id) const = 0;
    virtual bool trigger_mod_action(std::string_view mod_id, std::string_view item_id) = 0;
    [[nodiscard]] virtual size_t mod_item_count(std::string_view mod_id) const = 0;
    [[nodiscard]] virtual size_t item_count() const = 0;

    virtual bool reload_from_disk() { return false; }
    virtual bool save_persisted() const { return true; }
    virtual void set_writes_paused(bool /*paused*/) {}
    [[nodiscard]] virtual bool writes_paused() const { return false; }
    virtual size_t sync_declarative_mod_settings(const core::ModManifest&) { return 0; }
    virtual void clear_declarative_mod_settings(std::string_view) {}
};

} // namespace ark::runtime
