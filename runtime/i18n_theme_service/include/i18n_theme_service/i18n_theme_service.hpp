#pragma once

#include <atomic>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "ark/core/hal.hpp"
#include "ark/core/mod_bus.hpp"
#include "ark/core/native_hook_registry.hpp"
#include "ark/core/rtti_resolver.hpp"
#include "ark/core/trampoline_slot_pool.hpp"
#include "ark/core/vfs.hpp"
#include "ark_i18n_theme_api.h"
#include "cocos312/game_string.hpp"
#include "ui_service/ui_tree_port.hpp"

namespace ark::runtime {

class IAudioPort;
class IVfsPort;

struct ThemeCsbRule {
    std::string pattern;
    std::vector<CsbPatchOp> ops;
};

struct ThemeAssetRestoreState {
    std::string virtual_path;
    bool overridden = false;
    std::string owner_mod_id;
    std::string source;
};

struct ThemeRestoreOptions {
    bool clear_base = true;
    bool clear_scoped = true;
    bool purge_textures = true;
    std::vector<std::string> vfs_scopes;
    std::vector<std::string> verify_paths;
};

struct ThemeRestoreReport {
    bool restored = false;
    bool had_base_theme = false;
    bool had_scoped_theme = false;
    bool path_cache_purged = false;
    bool texture_cache_purged = false;
    size_t cleared_vfs_entries = 0;
    uint64_t vfs_mount_generation = 0;
    std::vector<ThemeAssetRestoreState> synced_assets;
};

struct ThemeSpec {
    std::string id;
    std::string owner_mod_id;
    std::string name;
    std::string author;
    int32_t priority = 200;
    std::unordered_map<std::string, std::string> assets; /* virtual_path -> host_path */
    std::unordered_map<std::string, std::string> sfx;    /* virtual_audio_path -> host_path */
    std::unordered_map<std::string, std::string> i18n;   /* key -> translated string */
    std::string menu_bgm;
    std::string song_select_bgm;
    std::vector<ThemeCsbRule> csb_rules;
    std::vector<core::VfsRewriteRuleSpec> rewrite_rules;
};

struct I18nThemeStatus {
    bool mo_hooked = false;
    bool bin_loc_hooked = false;
    std::string active_locale;
    size_t translation_entries = 0;
    size_t registered_themes = 0;
    std::string active_theme_id;
    std::string active_scoped_theme_id;
    size_t font_overrides = 0;
    uint64_t lookup_hits = 0;
};

/**
 * Global Localization (.mo / CSB BinLocalizationManager), Custom Fonts &
 * Declarative Theme / Skin / Soundpack Engine.
 *
 * Uses 100% VTable hooks (`moFileReaderSingleton::Lookup` slot[2] +
 * `BinLocalizationManager::getLocalizationString` slot[3]) via NativeHookRegistry,
 * requiring ZERO inline code patching (works identically on ARM64, Houdini, and iOS!).
 */
class I18nThemeService {
public:
    I18nThemeService(core::VirtualFileSystem* vfs = nullptr,
                     IVfsPort* vfs_hooks = nullptr,
                     IUiTreePort* ui_tree = nullptr,
                     IAudioPort* audio = nullptr,
                     core::ILogger* logger = nullptr);
    ~I18nThemeService();

    I18nThemeService(const I18nThemeService&) = delete;
    I18nThemeService& operator=(const I18nThemeService&) = delete;

    using AssetReader = std::function<std::optional<std::string>(std::string_view vfs_path)>;
    using TextureCacheInvalidator = std::function<bool()>;
    void set_asset_reader(AssetReader reader);
    void set_texture_cache_invalidator(TextureCacheInvalidator invalidator);

    bool install(const core::RttiResolver& rtti,
                 core::NativeHookRegistry& hooks,
                 core::ModBus* mod_bus = nullptr);
    void uninstall();

    [[nodiscard]] bool is_ready() const noexcept { return mo_hooked_ || bin_loc_hooked_; }
    [[nodiscard]] bool is_mo_hooked() const noexcept { return mo_hooked_; }
    [[nodiscard]] bool is_bin_loc_hooked() const noexcept { return bin_loc_hooked_; }
    [[nodiscard]] I18nThemeStatus status() const;

    /* Localization (.mo / key-value overlays) */
    void set_locale(std::string_view locale);
    void observe_game_locale(std::string_view locale);
    [[nodiscard]] std::string locale() const;

    bool set_translation(std::string_view mod_id,
                         std::string_view locale, /* "*" = all locales */
                         std::string_view key,
                         std::string_view value,
                         int32_t priority = 0);
    bool remove_translation(std::string_view mod_id,
                            std::string_view locale,
                            std::string_view key);
    size_t clear_mod_translations(std::string_view mod_id);

    /* Parses GNU gettext .mo binary buffer (LE 0x950412DE / BE 0xDE120495) and loads entries */
    size_t load_mo_bytes(std::string_view mod_id,
                         std::string_view locale,
                         const uint8_t* data,
                         size_t size,
                         int32_t priority = 0);
    size_t load_mo_vfs(std::string_view mod_id,
                       std::string_view locale,
                       std::string_view vfs_path,
                       int32_t priority = 0);

    [[nodiscard]] std::optional<std::string> lookup(std::string_view key) const;
    [[nodiscard]] std::vector<std::string> recent_keys() const;

    /* Custom font overrides (mounts via VFS + purges path cache) */
    bool register_font_override(std::string_view mod_id,
                                std::string_view target_vfs_font_path,
                                std::string_view host_file_path,
                                int32_t priority = 250);

    /* Declarative Theme / Skin / Soundpack management */
    bool register_theme(ThemeSpec spec);
    bool unregister_theme(std::string_view mod_id, std::string_view theme_id);
    bool activate_theme(std::string_view theme_id);
    bool deactivate_theme();
    ThemeRestoreReport restore_theme(std::string_view caller_mod_id, const ThemeRestoreOptions& opts = {});
    [[nodiscard]] std::string active_theme_id() const;
    [[nodiscard]] std::vector<ThemeSpec> list_themes() const;

    /* Dynamic per-song / per-pack scoped theme bindings */
    bool bind_scoped_theme(std::string_view mod_id, std::string_view song_or_pack_id, std::string_view theme_id);
    bool unbind_scoped_theme(std::string_view mod_id, std::string_view song_or_pack_id);
    void on_scene_enter(std::string_view scene_name, std::string_view song_or_pack_id = {});
    void on_gameplay_exit();

    size_t unregister_mod(std::string_view mod_id);

    /* VTable hook detours */
    static bindings::GameStdString hook_mo_lookup(void* self, const char* id);
    static bindings::GameStdString hook_bin_loc_get(void* self, const bindings::GameStdString* key);

private:
    struct TranslationEntry {
        std::string owner_mod_id;
        std::string locale; /* "*" or specific locale code */
        std::string value;
        int32_t priority = 0;
        uint64_t seq = 0;
    };

    struct ScopedBinding {
        std::string owner_mod_id;
        std::string target_id;
        std::string theme_id;
    };

    void init_exported_api_table();
    void record_recent_key(std::string_view key) const;
    void apply_theme_mounts(const ThemeSpec& theme, bool scoped);
    bool clear_theme_mounts(bool scoped, bool* out_texture_purged = nullptr, bool allow_texture_purge = true);
    bool purge_texture_cache_now() const;
    void log(ArkLogLevel level, std::string_view msg) const;

    core::VirtualFileSystem* vfs_ = nullptr;
    IVfsPort* vfs_hooks_ = nullptr;
    IUiTreePort* ui_tree_ = nullptr;
    IAudioPort* audio_ = nullptr;
    core::ILogger* logger_ = nullptr;
    core::ModBus* mod_bus_ = nullptr;
    core::NativeHookRegistry* hooks_ = nullptr;

    bool mo_hooked_ = false;
    bool bin_loc_hooked_ = false;
    ArkHookResult mo_hook_reg_{};
    ArkHookResult bin_loc_hook_reg_{};
    std::atomic<void* const*> next_mo_lookup_{nullptr};
    std::atomic<void* const*> next_bin_loc_get_{nullptr};

    ArkI18nThemeAPI exported_api_{};

    mutable std::mutex mutex_;
    std::atomic<bool> has_translations_{false};
    AssetReader asset_reader_;
    TextureCacheInvalidator texture_cache_invalidator_;
    std::string active_locale_ = "*";
    bool explicit_locale_pinned_ = false;
    std::unordered_map<std::string, std::vector<TranslationEntry>> translations_;
    uint64_t next_seq_ = 1;
    mutable std::deque<std::string> recent_keys_;
    mutable uint64_t lookup_hits_ = 0;

    std::unordered_map<std::string, ThemeSpec> themes_;
    std::string active_base_theme_;
    std::string active_scoped_theme_;
    std::vector<uint64_t> active_base_csb_handles_;
    std::vector<uint64_t> active_scoped_csb_handles_;
    std::vector<ScopedBinding> scoped_bindings_;
    std::unordered_map<std::string, size_t> font_override_counts_;
    core::ServiceInstanceSlot<I18nThemeService>::Guard active_guard_;
};

} // namespace ark::runtime
