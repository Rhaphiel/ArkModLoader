#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include "ark/core/hal.hpp"
#include "storage_service/settings_port.hpp"
#include "ui_service/touch_port.hpp"
#include "ui_service/ui_bridge_port.hpp"
#include "webview_service/webview_port.hpp"

namespace ark::runtime {

/**
 * Cross-platform native UI Injector for `SettingsLayerV2`.
 *
 * Driven purely by VTable `SceneLifecycleService` callbacks (`SettingsLayerV2` onEnter/onExit),
 * so it works identically on ARM64 real devices, x86_64 Houdini emulators, and non-jailbreak iOS.
 *
 * Behavior:
 *  - When `SettingsLayerV2` enters and `SettingsRegistry` has >= 1 registered mod setting,
 *    injects a responsive native entry button ("Mod 设定") anchored via `get_visible_rect()`.
 *  - Clicking the button opens a native Arcaea-styled modal panel (`dialogbase.png` + `dialogtop.png`
 *    unified container, matching `ark.mod_manager`) listing every registered Toggle, Slider, and
 *    ActionButton across all mods, with category tabs, zero-allocation vertical drag scrolling,
 *    scrollbar indicator, click SFX, live callback invocation, and automatic `settings.cfg` persistence.
 *  - Exiting `SettingsLayerV2` automatically detaches all nodes, touch targets, scroll areas,
 *    and modal capture cleanly.
 */
class SettingsUiInjector {
public:
    SettingsUiInjector(ISettingsPort& registry,
                       IUiBridgePort& bridge,
                       ITouchRouterPort* touch = nullptr,
                       core::ILogger* logger = nullptr);
    ~SettingsUiInjector();

    SettingsUiInjector(const SettingsUiInjector&) = delete;
    SettingsUiInjector& operator=(const SettingsUiInjector&) = delete;

    void on_scene_enter(std::string_view scene_name, ArkNodeHandle root_handle);
    void on_scene_exit(std::string_view scene_name, ArkNodeHandle root_handle);
    void unregister_mod(std::string_view mod_id);

    /* Controls whether SettingsLayerV2 shows the legacy bottom-right fallback button. */
    void set_native_settings_button_enabled(bool enabled) noexcept { native_settings_button_enabled_ = enabled; }
    [[nodiscard]] bool native_settings_button_enabled() const noexcept { return native_settings_button_enabled_; }

    /* Opens / closes the global SettingsLayerV2 fallback modal (native settings target). */
    bool open_modal();
    /* Opens a per-mod private 2-level Config UI modal (from ModManager "配置" button). */
    bool open_mod_config(std::string_view mod_id,
                         ArkNodeHandle parent_root,
                         std::string_view display_name = {},
                         std::function<void()> on_close = nullptr);
    void close_modal(bool invoke_on_close = false);
    [[nodiscard]] bool is_modal_open() const noexcept;
    [[nodiscard]] bool is_mod_config_open() const noexcept {
        return is_modal_open() && modal_target_ == SettingTarget::ModConfig;
    }
    void set_webview_port(IWebViewPort* webview) noexcept { webview_ = webview; }
    void set_prefer_webview(bool prefer) noexcept { prefer_webview_ = prefer; }
    [[nodiscard]] bool prefer_webview() const noexcept { return prefer_webview_; }
    [[nodiscard]] const std::string& active_mod_config_id() const noexcept { return modal_mod_id_; }
    [[nodiscard]] ArkNodeHandle entry_button_handle() const noexcept { return entry_btn_; }
    [[nodiscard]] size_t rendered_row_count() const noexcept { return rendered_rows_; }
    [[nodiscard]] const std::string& active_category() const noexcept { return active_category_; }
    void set_active_category(std::string_view category_id);
    void refresh();
    bool open_submenu(std::string_view submenu_id, std::string_view title = {});
    bool go_back();
    [[nodiscard]] std::string current_submenu() const;

    using TextInputHandler = std::function<void(const std::string& title,
                                                const std::string& hint,
                                                const std::string& current,
                                                std::function<void(bool accepted, const std::string& text)> done)>;
    void set_text_input_handler(TextInputHandler handler) { text_input_handler_ = std::move(handler); }
    [[nodiscard]] bool has_text_input_handler() const noexcept { return static_cast<bool>(text_input_handler_); }

    using FilePickHandler = std::function<void(const std::string& mime_type,
                                               std::function<void(bool ok, const std::string& staged_path)> done)>;
    void set_file_pick_handler(FilePickHandler handler) { file_pick_handler_ = std::move(handler); }
    [[nodiscard]] bool has_file_pick_handler() const noexcept { return static_cast<bool>(file_pick_handler_); }

    using LocaleProvider = std::function<std::string()>;
    void set_locale_provider(LocaleProvider provider) { locale_provider_ = std::move(provider); }
    [[nodiscard]] std::string localize_text(std::string_view text) const;

private:
    static constexpr const char* kOwnerId = "__ark.settings_ui";
    static constexpr const char* kModalId = "__ark.settings_modal";

    struct SubmenuFrame {
        std::string id;
        std::string title;
        float saved_scroll = 0.0f;
    };

    struct ControlVisual {
        ArkNodeHandle bg = kInvalidNodeHandle;
        ArkNodeHandle lbl = kInvalidNodeHandle;
        float x = 0.0f;
    };

    struct RowVisual {
        ArkNodeHandle card = kInvalidNodeHandle;
        float card_x = 0.0f;
        ArkNodeHandle accent = kInvalidNodeHandle;
        float accent_x = 0.0f;
        ArkNodeHandle title_lbl = kInvalidNodeHandle;
        float title_x = 0.0f;
        ArkNodeHandle desc_lbl = kInvalidNodeHandle;
        float desc_x = 0.0f;
        bool has_desc = false;
        std::vector<ControlVisual> controls;
    };

    [[nodiscard]] DesignRect base_rect_to_design(float lx, float ly, float lw, float lh) const noexcept;
    bool open_modal_internal(ArkNodeHandle host_root,
                             SettingTarget target,
                             std::string_view mod_id,
                             std::string_view header_title,
                             std::function<void()> on_close);
    void rebuild_tabs();
    void rebuild_rows();
    void layout_rows();
    void update_subtitle(size_t item_count);
    void clear_tab_nodes();
    void clear_row_nodes();
    void clear_modal_nodes();

    ISettingsPort& registry_;
    IUiBridgePort& bridge_;
    ITouchRouterPort* touch_ = nullptr;
    core::ILogger* logger_ = nullptr;
    IWebViewPort* webview_ = nullptr;
    bool prefer_webview_ = false;
    uint64_t web_modal_handle_ = 0;

    bool native_settings_button_enabled_ = true;
    ArkNodeHandle settings_root_ = kInvalidNodeHandle;
    void* settings_scene_ptr_ = nullptr;
    ArkNodeHandle entry_btn_ = kInvalidNodeHandle;
    ArkNodeHandle entry_lbl_ = kInvalidNodeHandle;
    uint64_t entry_btn_touch_id_ = 0;

    bool modal_open_ = false;
    SettingTarget modal_target_ = SettingTarget::NativeSettings;
    std::string modal_mod_id_;
    ArkNodeHandle modal_host_root_ = kInvalidNodeHandle;
    void* modal_scene_ptr_ = nullptr;
    std::function<void()> modal_on_close_;
    ArkNodeHandle panel_base_ = kInvalidNodeHandle;
    ArkNodeHandle scroll_vp_ = kInvalidNodeHandle;
    ArkNodeHandle scrollbar_track_ = kInvalidNodeHandle;
    ArkNodeHandle scrollbar_thumb_ = kInvalidNodeHandle;
    ArkNodeHandle subtitle_lbl_ = kInvalidNodeHandle;

    float base_w_ = 801.0f;
    float base_h_ = 691.0f;
    float base_cx_ = 640.0f;
    float base_cy_ = 360.0f;
    float panel_scale_ = 1.0f;
    float list_top_ = 593.0f;
    float list_bot_ = 104.0f;

    float scroll_offset_ = 0.0f;
    float max_scroll_ = 0.0f;
    size_t rendered_rows_ = 0;
    std::string active_category_; /* empty = All */
    std::vector<SubmenuFrame> submenu_stack_;
    TextInputHandler text_input_handler_;
    FilePickHandler file_pick_handler_;
    LocaleProvider locale_provider_;

    std::vector<ArkNodeHandle> modal_nodes_;
    std::vector<ArkNodeHandle> tab_nodes_;
    std::vector<ArkNodeHandle> row_nodes_;
    std::vector<RowVisual> row_visuals_;
    std::vector<uint64_t> modal_touch_ids_;
    std::vector<uint64_t> tab_touch_ids_;
    std::vector<uint64_t> row_touch_ids_;
    uint64_t scroll_area_id_ = 0;
};

} // namespace ark::runtime
