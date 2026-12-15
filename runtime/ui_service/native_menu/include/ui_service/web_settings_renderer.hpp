#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>

#include "storage_service/settings_port.hpp"
#include "webview_service/webview_port.hpp"

namespace ark::runtime {

struct WebSettingsOpenOptions {
    SettingTarget target = SettingTarget::ModConfig;
    std::string mod_id;
    std::string title;
    std::string initial_category;
    std::string theme; /* "default" | "studio_light" | "studio_dark" */
    std::function<void()> on_close;
    std::function<void(const std::string& mime_type,
                       std::function<void(bool ok, const std::string& path)> done)>
        file_picker;
    std::function<std::string(std::string_view)> localize_text;
};

struct WebSettingsOpenResult {
    uint64_t handle = 0;
    std::string error;
};

/**
 * Opens the built-in offline WebView Settings Renderer backed live by `ISettingsPort`.
 * Supports all 8 SettingControlType controls (Toggle, Slider, ActionButton, TextDisplay,
 * TextInput, Submenu, FilePicker, Header), category tabs, submenu navigation, search filter,
 * and restart-required badges with zero external asset files.
 */
WebSettingsOpenResult open_web_settings_view(IWebViewPort& webview,
                                             ISettingsPort& settings,
                                             WebSettingsOpenOptions opts);

} // namespace ark::runtime
