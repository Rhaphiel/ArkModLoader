#include "i18n_theme_service/i18n_theme_service.hpp"
#include "host/generated/ark_i18n_theme_api.generated.hpp"

#include <algorithm>
#include <atomic>
#include <cstring>

#include "ark/core/trampoline_slot_pool.hpp"
#include "audio_service/audio_port.hpp"
#include "game/targets.hpp"
#include "vfs_service/vfs_port.hpp"

namespace ark::runtime {

namespace {

using MoLookupFn  = bindings::GameStdString (*)(void* self, const char* id);
using BinLocGetFn = bindings::GameStdString (*)(void* self, const bindings::GameStdString* key);

constexpr size_t kMoLookupSlot  = 2; /* moFileReaderSingleton::Lookup(const char*) (0x01105440) */
constexpr size_t kBinLocGetSlot = 3; /* BinLocalizationManager::getLocalizationString(string) (0x01855030) */

constexpr std::string_view kBaseThemeMountOwner   = "ark.theme.__active_base__";
constexpr std::string_view kScopedThemeMountOwner = "ark.theme.__active_scoped__";

uint32_t read_u32_endian(const uint8_t* p, bool big_endian) noexcept {
    if (big_endian) {
        return (static_cast<uint32_t>(p[0]) << 24) |
               (static_cast<uint32_t>(p[1]) << 16) |
               (static_cast<uint32_t>(p[2]) << 8) |
               static_cast<uint32_t>(p[3]);
    }
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

std::string_view detect_locale_from_native_lookup(std::string_view key, std::string_view value) noexcept {
    if (value.empty()) return {};
    // Unambiguous Traditional Chinese UI strings from Arcaea's zh-Hant.mo
    if (value == "殘片" || value == "記憶源點" || value == "訪客" ||
        value == "個性化設定" || value == "開始遊戲" || value == "段位挑戰" ||
        value == "語言" || value == "音訊" || value == "視覺" || value == "畫面" ||
        value == "設定" || value == "網路" || value == "點擊開始") {
        return "zh-Hant";
    }
    // Unambiguous Simplified Chinese UI strings from Arcaea's zh-Hans.mo
    if (value == "残片" || value == "记忆源点" || value == "游客" ||
        value == "个性化设置" || value == "开始游戏" || value == "段位挑战" ||
        value == "语言" || value == "音频" || value == "视觉" || value == "画面" ||
        value == "设定" || value == "网络" || value == "点击开始") {
        return "zh-Hans";
    }
    if (value == "欠片" || value == "メモリー" || value == "ゲスト" || value == "カスタマイズ") {
        return "ja";
    }
    if (value == "조각" || value == "메모리" || value == "게스트" || value == "커스터마이즈") {
        return "ko";
    }
    if (value == key && (key == "Fragments" || key == "FRAGMENTS" ||
                         key == "Memories" || key == "Customize")) {
        return "en";
    }
    return {};
}

std::string font_mount_owner(std::string_view mod_id) {
    return "ark.font." + std::string(mod_id);
}

} // namespace

I18nThemeService::I18nThemeService(core::VirtualFileSystem* vfs,
                                   IVfsPort* vfs_hooks,
                                   IUiTreePort* ui_tree,
                                   IAudioPort* audio,
                                   core::ILogger* logger)
    : vfs_(vfs), vfs_hooks_(vfs_hooks), ui_tree_(ui_tree), audio_(audio), logger_(logger) {
    init_exported_api_table();
}

I18nThemeService::~I18nThemeService() {
    uninstall();
}

void I18nThemeService::log(ArkLogLevel level, std::string_view msg) const {
    if (logger_) logger_->log(level, "I18nTheme", msg);
}

void I18nThemeService::set_asset_reader(AssetReader reader) {
    std::lock_guard lock(mutex_);
    asset_reader_ = std::move(reader);
}

void I18nThemeService::set_texture_cache_invalidator(TextureCacheInvalidator invalidator) {
    std::lock_guard lock(mutex_);
    texture_cache_invalidator_ = std::move(invalidator);
}

bool I18nThemeService::purge_texture_cache_now() const {
    TextureCacheInvalidator inv;
    {
        std::lock_guard lock(mutex_);
        inv = texture_cache_invalidator_;
    }
    return inv ? inv() : false;
}

void I18nThemeService::init_exported_api_table() {
    const auto i18n_theme_is_ready = []() -> bool {
        auto* svc = core::ServiceInstanceSlot<I18nThemeService>::get();
        return svc && svc->is_ready();
    };
    const auto i18n_theme_is_mo_hooked = []() -> bool {
        auto* svc = core::ServiceInstanceSlot<I18nThemeService>::get();
        return svc && svc->is_mo_hooked();
    };
    const auto i18n_theme_is_bin_loc_hooked = []() -> bool {
        auto* svc = core::ServiceInstanceSlot<I18nThemeService>::get();
        return svc && svc->is_bin_loc_hooked();
    };
    const auto i18n_theme_set_locale = [](const char* loc) {
        if (auto* svc = core::ServiceInstanceSlot<I18nThemeService>::get(); svc && loc) {
            svc->set_locale(loc);
        }
    };
    const auto i18n_theme_set_translation = [](const char* mod, const char* loc,
                                       const char* key, const char* val, int32_t prio) -> bool {
        auto* svc = core::ServiceInstanceSlot<I18nThemeService>::get();
        return svc && mod && key && val &&
               svc->set_translation(mod, loc ? loc : "*", key, val, prio);
    };
    const auto i18n_theme_load_mo_bytes = [](const char* mod, const char* loc,
                                     const uint8_t* data, size_t sz, int32_t prio) -> bool {
        auto* svc = core::ServiceInstanceSlot<I18nThemeService>::get();
        return svc && mod && data && svc->load_mo_bytes(mod, loc ? loc : "*", data, sz, prio) > 0;
    };
    const auto i18n_theme_lookup_translation = [](const char* key, char* out_buf, size_t out_cap) -> bool {
        auto* svc = core::ServiceInstanceSlot<I18nThemeService>::get();
        if (!svc || !key || !out_buf || out_cap == 0) return false;
        auto hit = svc->lookup(key);
        if (!hit) return false;
        const size_t n = std::min(hit->size(), out_cap - 1);
        if (n > 0) std::memcpy(out_buf, hit->data(), n);
        out_buf[n] = '\0';
        return true;
    };
    const auto i18n_theme_register_font_override = [](const char* mod, const char* vpath,
                                              const char* hpath, int32_t prio) -> bool {
        auto* svc = core::ServiceInstanceSlot<I18nThemeService>::get();
        return svc && mod && vpath && hpath && svc->register_font_override(mod, vpath, hpath, prio);
    };
    const auto i18n_theme_activate_theme = [](const char* id) -> bool {
        auto* svc = core::ServiceInstanceSlot<I18nThemeService>::get();
        return svc && id && svc->activate_theme(id);
    };
    const auto i18n_theme_deactivate_theme = []() -> bool {
        auto* svc = core::ServiceInstanceSlot<I18nThemeService>::get();
        return svc && svc->deactivate_theme();
    };
    const auto i18n_theme_unregister_mod = [](const char* mod) {
        if (auto* svc = core::ServiceInstanceSlot<I18nThemeService>::get(); svc && mod) {
            svc->unregister_mod(mod);
        }
    };

    exported_api_ = idl::make_ArkI18nThemeAPI(
        i18n_theme_is_ready,
        i18n_theme_is_mo_hooked,
        i18n_theme_is_bin_loc_hooked,
        i18n_theme_set_locale,
        i18n_theme_set_translation,
        i18n_theme_load_mo_bytes,
        i18n_theme_lookup_translation,
        i18n_theme_register_font_override,
        i18n_theme_activate_theme,
        i18n_theme_deactivate_theme,
        i18n_theme_unregister_mod);
}

bool I18nThemeService::install(const core::RttiResolver& rtti,
                               core::NativeHookRegistry& hooks,
                               core::ModBus* mod_bus) {
    hooks_ = &hooks;
    active_guard_.bind(this);

    if (const auto* mo_cls = rtti.find_class(bindings::CoreTargetNames::kMoFileReader)) {
        if (auto slot_va = mo_cls->slot_vaddr(kMoLookupSlot)) {
            if (hooks.hook_vtable_slot("ark.i18n_theme",
                                       reinterpret_cast<void**>(*slot_va),
                                       reinterpret_cast<void*>(&I18nThemeService::hook_mo_lookup),
                                       100, &mo_hook_reg_)) {
                next_mo_lookup_.store(mo_hook_reg_.next_fn_slot, std::memory_order_release);
                mo_hooked_ = true;
            }
        }
    }

    if (const auto* bin_cls = rtti.find_class(bindings::CoreTargetNames::kBinLocalizationManager)) {
        if (auto slot_va = bin_cls->slot_vaddr(kBinLocGetSlot)) {
            if (hooks.hook_vtable_slot("ark.i18n_theme",
                                       reinterpret_cast<void**>(*slot_va),
                                       reinterpret_cast<void*>(&I18nThemeService::hook_bin_loc_get),
                                       100, &bin_loc_hook_reg_)) {
                next_bin_loc_get_.store(bin_loc_hook_reg_.next_fn_slot, std::memory_order_release);
                bin_loc_hooked_ = true;
            }
        }
    }

    mod_bus_ = mod_bus;
    if (mod_bus_) {
        idl::export_api(*mod_bus_, exported_api_);
    }

    log(ARK_LOG_INFO,
        "Installed I18nThemeService (100% VTable): moFileReader=" +
            std::string(mo_hooked_ ? "1" : "0") +
            " BinLocalizationManager=" + (bin_loc_hooked_ ? "1" : "0"));
    return is_ready();
}

void I18nThemeService::uninstall() {
    clear_theme_mounts(true, nullptr, /*allow_texture_purge=*/false);
    clear_theme_mounts(false, nullptr, /*allow_texture_purge=*/false);
    if (hooks_) {
        if (mo_hooked_) hooks_->unhook(mo_hook_reg_.handle, "ark.i18n_theme");
        if (bin_loc_hooked_) hooks_->unhook(bin_loc_hook_reg_.handle, "ark.i18n_theme");
        mo_hooked_ = false;
        bin_loc_hooked_ = false;
        next_mo_lookup_.store(nullptr, std::memory_order_release);
        next_bin_loc_get_.store(nullptr, std::memory_order_release);
        hooks_ = nullptr;
    }
    if (mod_bus_) {
        idl::unexport_api(*mod_bus_, exported_api_);
        mod_bus_ = nullptr;
    }
    active_guard_.reset();
}

I18nThemeStatus I18nThemeService::status() const {
    std::lock_guard lock(mutex_);
    I18nThemeStatus st{};
    st.mo_hooked = mo_hooked_;
    st.bin_loc_hooked = bin_loc_hooked_;
    st.active_locale = active_locale_;
    st.translation_entries = translations_.size();
    st.registered_themes = themes_.size();
    st.active_theme_id = active_base_theme_;
    st.active_scoped_theme_id = active_scoped_theme_;
    for (const auto& [_, c] : font_override_counts_) st.font_overrides += c;
    st.lookup_hits = lookup_hits_;
    return st;
}

void I18nThemeService::set_locale(std::string_view locale) {
    std::lock_guard lock(mutex_);
    active_locale_ = locale.empty() ? "*" : std::string(locale);
    explicit_locale_pinned_ = (active_locale_ != "*");
}

void I18nThemeService::observe_game_locale(std::string_view locale) {
    if (locale.empty() || locale == "*") return;
    std::lock_guard lock(mutex_);
    if (explicit_locale_pinned_ || active_locale_ == locale) return;
    active_locale_.assign(locale);
}

std::string I18nThemeService::locale() const {
    std::lock_guard lock(mutex_);
    return active_locale_;
}

bool I18nThemeService::set_translation(std::string_view mod_id,
                                       std::string_view locale,
                                       std::string_view key,
                                       std::string_view value,
                                       int32_t priority) {
    if (mod_id.empty() || key.empty()) return false;
    const std::string loc = locale.empty() ? "*" : std::string(locale);
    std::lock_guard lock(mutex_);
    auto& list = translations_[std::string(key)];
    for (auto& e : list) {
        if (e.owner_mod_id == mod_id && e.locale == loc) {
            e.value = std::string(value);
            e.priority = priority;
            e.seq = next_seq_++;
            return true;
        }
    }
    list.push_back({std::string(mod_id), loc, std::string(value), priority, next_seq_++});
    has_translations_.store(true, std::memory_order_release);
    return true;
}

bool I18nThemeService::remove_translation(std::string_view mod_id,
                                          std::string_view locale,
                                          std::string_view key) {
    if (key.empty()) return false;
    std::lock_guard lock(mutex_);
    auto it = translations_.find(std::string(key));
    if (it == translations_.end()) return false;
    const size_t before = it->second.size();
    std::erase_if(it->second, [&](const TranslationEntry& e) {
        const bool mod_ok = mod_id.empty() || e.owner_mod_id == mod_id;
        const bool loc_ok = locale.empty() || e.locale == locale;
        return mod_ok && loc_ok;
    });
    const bool changed = it->second.size() != before;
    if (it->second.empty()) translations_.erase(it);
    has_translations_.store(!translations_.empty(), std::memory_order_release);
    return changed;
}

size_t I18nThemeService::clear_mod_translations(std::string_view mod_id) {
    if (mod_id.empty()) return 0;
    std::lock_guard lock(mutex_);
    size_t removed = 0;
    for (auto it = translations_.begin(); it != translations_.end();) {
        removed += std::erase_if(it->second, [&](const TranslationEntry& e) {
            return e.owner_mod_id == mod_id;
        });
        if (it->second.empty()) it = translations_.erase(it);
        else ++it;
    }
    has_translations_.store(!translations_.empty(), std::memory_order_release);
    return removed;
}

size_t I18nThemeService::load_mo_bytes(std::string_view mod_id,
                                       std::string_view locale,
                                       const uint8_t* data,
                                       size_t size,
                                       int32_t priority) {
    if (mod_id.empty() || !data || size < 28) return 0;
    const uint32_t magic_le = read_u32_endian(data, false);
    bool big_endian = false;
    if (magic_le == 0x950412DEu) {
        big_endian = false;
    } else if (magic_le == 0xDE120495u) {
        big_endian = true;
    } else {
        log(ARK_LOG_WARN, "Invalid GNU gettext .mo magic header");
        return 0;
    }

    const uint32_t num_strings = read_u32_endian(data + 8, big_endian);
    const uint32_t orig_off    = read_u32_endian(data + 12, big_endian);
    const uint32_t trans_off   = read_u32_endian(data + 16, big_endian);
    if (num_strings == 0 || num_strings > 100000u) return 0;

    const uint64_t orig_end  = static_cast<uint64_t>(orig_off) + static_cast<uint64_t>(num_strings) * 8ull;
    const uint64_t trans_end = static_cast<uint64_t>(trans_off) + static_cast<uint64_t>(num_strings) * 8ull;
    if (orig_end > size || trans_end > size) return 0;

    size_t loaded = 0;
    for (uint32_t i = 0; i < num_strings; ++i) {
        const uint32_t olen = read_u32_endian(data + orig_off + i * 8, big_endian);
        const uint32_t ooff = read_u32_endian(data + orig_off + i * 8 + 4, big_endian);
        const uint32_t tlen = read_u32_endian(data + trans_off + i * 8, big_endian);
        const uint32_t toff = read_u32_endian(data + trans_off + i * 8 + 4, big_endian);
        if (static_cast<uint64_t>(ooff) + olen > size || static_cast<uint64_t>(toff) + tlen > size) {
            continue;
        }
        if (olen == 0) continue; // Skip GNU .mo metadata header entry ("")
        const std::string_view key(reinterpret_cast<const char*>(data + ooff), olen);
        const std::string_view val(reinterpret_cast<const char*>(data + toff), tlen);
        if (set_translation(mod_id, locale, key, val, priority)) {
            ++loaded;
        }
    }
    return loaded;
}

size_t I18nThemeService::load_mo_vfs(std::string_view mod_id,
                                     std::string_view locale,
                                     std::string_view vfs_path,
                                     int32_t priority) {
    AssetReader reader;
    {
        std::lock_guard lock(mutex_);
        reader = asset_reader_;
    }
    if (!reader || vfs_path.empty()) return 0;
    auto bytes = reader(vfs_path);
    if (!bytes || bytes->empty()) return 0;
    return load_mo_bytes(mod_id, locale,
                         reinterpret_cast<const uint8_t*>(bytes->data()),
                         bytes->size(), priority);
}

void I18nThemeService::record_recent_key(std::string_view key) const {
    if (key.empty() || key.size() > 256) return;
    if (recent_keys_.size() >= 64) recent_keys_.pop_front();
    recent_keys_.emplace_back(key);
}

std::optional<std::string> I18nThemeService::lookup(std::string_view key) const {
    if (key.empty()) return std::nullopt;
    std::lock_guard lock(mutex_);
    record_recent_key(key);
    auto it = translations_.find(std::string(key));
    if (it == translations_.end() || it->second.empty()) return std::nullopt;

    const TranslationEntry* best = nullptr;
    int best_specificity = -1;
    for (const auto& e : it->second) {
        int spec = -1;
        if (active_locale_ != "*" && e.locale == active_locale_) {
            spec = 2;
        } else if (e.locale == "*") {
            spec = 1;
        } else if (active_locale_ == "*") {
            // When no explicit locale has been pinned, still allow specific-locale entries as fallback
            // below wildcard "*" entries so locale-tagged .mo/tables work out of the box.
            spec = 0;
        } else {
            continue;
        }
        if (!best ||
            spec > best_specificity ||
            (spec == best_specificity && e.priority > best->priority) ||
            (spec == best_specificity && e.priority == best->priority && e.seq > best->seq)) {
            best = &e;
            best_specificity = spec;
        }
    }
    if (!best) return std::nullopt;
    ++lookup_hits_;
    return best->value;
}

std::vector<std::string> I18nThemeService::recent_keys() const {
    std::lock_guard lock(mutex_);
    return {recent_keys_.begin(), recent_keys_.end()};
}

bool I18nThemeService::register_font_override(std::string_view mod_id,
                                              std::string_view target_vfs_font_path,
                                              std::string_view host_file_path,
                                              int32_t priority) {
    if (mod_id.empty() || target_vfs_font_path.empty() || host_file_path.empty() || !vfs_) {
        return false;
    }
    const bool ok = vfs_->mount_file(font_mount_owner(mod_id), priority,
                                     target_vfs_font_path, std::string(host_file_path));
    if (!ok) return false;
    {
        std::lock_guard lock(mutex_);
        font_override_counts_[std::string(mod_id)]++;
    }
    if (vfs_hooks_) vfs_hooks_->purge_game_path_cache();
    return true;
}

bool I18nThemeService::register_theme(ThemeSpec spec) {
    if (spec.id.empty() || spec.owner_mod_id.empty()) return false;
    std::lock_guard lock(mutex_);
    const std::string id = spec.id;
    themes_.insert_or_assign(id, std::move(spec));
    return true;
}

bool I18nThemeService::unregister_theme(std::string_view mod_id, std::string_view theme_id) {
    bool was_base = false;
    bool was_scoped = false;
    {
        std::lock_guard lock(mutex_);
        auto it = themes_.find(std::string(theme_id));
        if (it == themes_.end()) return false;
        if (!mod_id.empty() && it->second.owner_mod_id != mod_id) return false;
        was_base = (active_base_theme_ == theme_id);
        was_scoped = (active_scoped_theme_ == theme_id);
        themes_.erase(it);
    }
    if (was_scoped) clear_theme_mounts(true);
    if (was_base) clear_theme_mounts(false);
    return true;
}

bool I18nThemeService::clear_theme_mounts(bool scoped,
                                          bool* out_texture_purged,
                                          bool allow_texture_purge) {
    if (out_texture_purged) *out_texture_purged = false;
    const std::string_view owner = scoped ? kScopedThemeMountOwner : kBaseThemeMountOwner;
    size_t removed_rewrites = 0;
    if (vfs_) {
        vfs_->unmount_mod(owner);
        removed_rewrites = vfs_->clear_rewrite_scope(owner);
    }
    clear_mod_translations(owner);

    bool had_active = false;
    std::vector<uint64_t> csb_handles;
    {
        std::lock_guard lock(mutex_);
        if (scoped) {
            had_active = !active_scoped_theme_.empty();
            active_scoped_theme_.clear();
            csb_handles = std::move(active_scoped_csb_handles_);
            active_scoped_csb_handles_.clear();
        } else {
            had_active = !active_base_theme_.empty();
            active_base_theme_.clear();
            csb_handles = std::move(active_base_csb_handles_);
            active_base_csb_handles_.clear();
        }
    }
    if (ui_tree_) {
        for (uint64_t h : csb_handles) ui_tree_->unregister_csb_patch(owner, h);
    }
    if (!had_active && csb_handles.empty() && removed_rewrites == 0) {
        return false;
    }
    bool path_purged = false;
    if (vfs_hooks_) path_purged = vfs_hooks_->purge_game_path_cache();
    else if (vfs_) vfs_->invalidate_caches();
    const bool tex_purged = allow_texture_purge ? purge_texture_cache_now() : false;
    if (out_texture_purged) *out_texture_purged = tex_purged;
    return path_purged;
}

void I18nThemeService::apply_theme_mounts(const ThemeSpec& theme, bool scoped) {
    (void)clear_theme_mounts(scoped, nullptr, /*allow_texture_purge=*/false);
    const std::string_view owner = scoped ? kScopedThemeMountOwner : kBaseThemeMountOwner;
    const int32_t mount_prio = theme.priority + (scoped ? 500 : 0);

    if (vfs_) {
        const std::string owner_str(owner);
        for (const auto& [vpath, hpath] : theme.assets) {
            (void)vfs_->mount_file(owner_str, mount_prio, vpath, hpath);
        }
        for (const auto& [vpath, hpath] : theme.sfx) {
            (void)vfs_->mount_file(owner_str, mount_prio, vpath, hpath);
        }
        for (auto rule : theme.rewrite_rules) {
            rule.mod_id = owner_str;
            if (rule.priority == 0) rule.priority = mount_prio;
            (void)vfs_->add_rewrite_rule(std::move(rule));
        }
    }
    for (const auto& [k, v] : theme.i18n) {
        (void)set_translation(owner, "*", k, v, mount_prio);
    }

    std::vector<uint64_t> csb_handles;
    if (ui_tree_) {
        for (const auto& rule : theme.csb_rules) {
            if (uint64_t h = ui_tree_->register_declarative_csb_patch(owner, rule.pattern, mount_prio, rule.ops)) {
                csb_handles.push_back(h);
            }
        }
    }

    {
        std::lock_guard lock(mutex_);
        if (scoped) {
            active_scoped_theme_ = theme.id;
            active_scoped_csb_handles_ = std::move(csb_handles);
        } else {
            active_base_theme_ = theme.id;
            active_base_csb_handles_ = std::move(csb_handles);
        }
    }
    if (vfs_hooks_) (void)vfs_hooks_->purge_game_path_cache();
    else if (vfs_) vfs_->invalidate_caches();
    (void)purge_texture_cache_now();
}

bool I18nThemeService::activate_theme(std::string_view theme_id) {
    ThemeSpec spec;
    {
        std::lock_guard lock(mutex_);
        auto it = themes_.find(std::string(theme_id));
        if (it == themes_.end()) return false;
        spec = it->second;
    }
    apply_theme_mounts(spec, false);
    log(ARK_LOG_INFO, "Activated base theme '" + spec.id + "'");
    return true;
}

bool I18nThemeService::deactivate_theme() {
    (void)clear_theme_mounts(true);
    (void)clear_theme_mounts(false);
    return true;
}

ThemeRestoreReport I18nThemeService::restore_theme(std::string_view caller_mod_id,
                                                   const ThemeRestoreOptions& opts) {
    ThemeRestoreReport rep{};
    {
        std::lock_guard lock(mutex_);
        rep.had_base_theme = !active_base_theme_.empty();
        rep.had_scoped_theme = !active_scoped_theme_.empty();
    }

    bool tex_purged = false;
    if (opts.clear_scoped) {
        bool tp = false;
        rep.path_cache_purged |= clear_theme_mounts(true, &tp);
        tex_purged |= tp;
    }
    if (opts.clear_base) {
        bool tp = false;
        rep.path_cache_purged |= clear_theme_mounts(false, &tp);
        tex_purged |= tp;
    }

    if (vfs_ && !caller_mod_id.empty()) {
        for (const auto& scope : opts.vfs_scopes) {
            if (scope.empty()) continue;
            rep.cleared_vfs_entries += vfs_->invalidate_scope(
                caller_mod_id, scope, /*unmount=*/true, /*clear_rewrites=*/true);
        }
    }

    if (vfs_hooks_) {
        rep.path_cache_purged |= vfs_hooks_->purge_game_path_cache();
    } else if (vfs_) {
        vfs_->invalidate_caches();
    }
    if (opts.purge_textures && !tex_purged) {
        tex_purged = purge_texture_cache_now();
    }
    rep.texture_cache_purged = tex_purged;
    rep.restored = true;

    if (vfs_) {
        rep.vfs_mount_generation = vfs_->mount_generation();
        // Canonical track, 6K extra lane, and judgement line textures synchronized on theme restore.
        std::vector<std::string> check_paths = {
            "img/track.png",
            "img/track_dark.png",
            "img/track_colorless.png",
            "img/track_extra_l.png",
            "img/track_extra_r.png",
            "img/track_extra_l_dark.png",
            "img/track_extra_r_dark.png",
            "img/track_extra_l_colorless.png",
            "img/track_extra_r_colorless.png",
            "img/judgeline.png",
            "img/track_judgeline.png",
        };
        for (const auto& extra : opts.verify_paths) {
            if (!extra.empty() &&
                std::find(check_paths.begin(), check_paths.end(), extra) == check_paths.end()) {
                check_paths.push_back(extra);
            }
        }
        auto source_name = [](core::VfsAssetSource s) -> const char* {
            switch (s) {
                case core::VfsAssetSource::ExactFile: return "exact_file";
                case core::VfsAssetSource::DirectoryMount: return "dir_mount";
                case core::VfsAssetSource::RewriteRule: return "rewrite_rule";
                case core::VfsAssetSource::ApkOrBase: return "apk_or_base";
                case core::VfsAssetSource::Missing:
                default: return "base_or_default";
            }
        };
        rep.synced_assets.reserve(check_paths.size());
        for (const auto& vp : check_paths) {
            const auto d = vfs_->describe_asset(vp, true);
            rep.synced_assets.push_back(ThemeAssetRestoreState{
                vp, d.is_override, d.owner_mod_id, source_name(d.source),
            });
        }
    }
    return rep;
}

std::string I18nThemeService::active_theme_id() const {
    std::lock_guard lock(mutex_);
    return active_scoped_theme_.empty() ? active_base_theme_ : active_scoped_theme_;
}

std::vector<ThemeSpec> I18nThemeService::list_themes() const {
    std::lock_guard lock(mutex_);
    std::vector<ThemeSpec> out;
    out.reserve(themes_.size());
    for (const auto& [_, spec] : themes_) out.push_back(spec);
    std::sort(out.begin(), out.end(), [](const ThemeSpec& a, const ThemeSpec& b) { return a.id < b.id; });
    return out;
}

bool I18nThemeService::bind_scoped_theme(std::string_view mod_id,
                                         std::string_view song_or_pack_id,
                                         std::string_view theme_id) {
    if (mod_id.empty() || song_or_pack_id.empty() || theme_id.empty()) return false;
    std::lock_guard lock(mutex_);
    for (auto& b : scoped_bindings_) {
        if (b.owner_mod_id == mod_id && b.target_id == song_or_pack_id) {
            b.theme_id = std::string(theme_id);
            return true;
        }
    }
    scoped_bindings_.push_back({std::string(mod_id), std::string(song_or_pack_id), std::string(theme_id)});
    return true;
}

bool I18nThemeService::unbind_scoped_theme(std::string_view mod_id, std::string_view song_or_pack_id) {
    std::lock_guard lock(mutex_);
    const size_t before = scoped_bindings_.size();
    std::erase_if(scoped_bindings_, [&](const ScopedBinding& b) {
        return b.target_id == song_or_pack_id && (mod_id.empty() || b.owner_mod_id == mod_id);
    });
    return scoped_bindings_.size() != before;
}

void I18nThemeService::on_scene_enter(std::string_view scene_name, std::string_view song_or_pack_id) {
    // Apply per-song / per-pack scoped theme if registered, or clear stale scoped mounts on non-themed scenes.
    std::optional<ThemeSpec> scoped_spec;
    bool had_scoped = false;
    {
        std::lock_guard lock(mutex_);
        had_scoped = !active_scoped_theme_.empty();
        if (!song_or_pack_id.empty()) {
            for (const auto& b : scoped_bindings_) {
                if (b.target_id == song_or_pack_id) {
                    if (auto it = themes_.find(b.theme_id); it != themes_.end()) {
                        scoped_spec = it->second;
                    }
                    break;
                }
            }
        }
    }
    if (scoped_spec) {
        apply_theme_mounts(*scoped_spec, true);
    } else if (had_scoped) {
        clear_theme_mounts(true);
    }

    // Apply optional menu/song_select BGM override from active theme
    if (audio_ && audio_->provider_ready()) {
        std::string bgm_path;
        {
            std::lock_guard lock(mutex_);
            const std::string& tid = !active_scoped_theme_.empty() ? active_scoped_theme_ : active_base_theme_;
            if (auto it = themes_.find(tid); it != themes_.end()) {
                if (scene_name == "MainMenuScene" && !it->second.menu_bgm.empty()) {
                    bgm_path = it->second.menu_bgm;
                } else if (scene_name == "SongSelectScene" && !it->second.song_select_bgm.empty()) {
                    bgm_path = it->second.song_select_bgm;
                }
            }
        }
        if (!bgm_path.empty()) {
            if (audio_->load_bgm(bgm_path, 0)) {
                (void)audio_->play_bgm(true, 0, 0);
            }
        }
    }
}

void I18nThemeService::on_gameplay_exit() {
    bool had_scoped = false;
    {
        std::lock_guard lock(mutex_);
        had_scoped = !active_scoped_theme_.empty();
    }
    if (had_scoped) clear_theme_mounts(true);
}

size_t I18nThemeService::unregister_mod(std::string_view mod_id) {
    if (mod_id.empty()) return 0;
    size_t count = clear_mod_translations(mod_id);
    if (vfs_) vfs_->unmount_mod(font_mount_owner(mod_id));

    bool clear_base = false;
    bool clear_scoped = false;
    {
        std::lock_guard lock(mutex_);
        if (auto fit = font_override_counts_.find(std::string(mod_id)); fit != font_override_counts_.end()) {
            count += fit->second;
            font_override_counts_.erase(fit);
        }
        count += std::erase_if(scoped_bindings_, [&](const ScopedBinding& b) {
            return b.owner_mod_id == mod_id;
        });
        for (auto it = themes_.begin(); it != themes_.end();) {
            if (it->second.owner_mod_id == mod_id) {
                if (active_base_theme_ == it->first) clear_base = true;
                if (active_scoped_theme_ == it->first) clear_scoped = true;
                it = themes_.erase(it);
                ++count;
            } else {
                ++it;
            }
        }
    }
    if (clear_scoped) clear_theme_mounts(true);
    if (clear_base) clear_theme_mounts(false);
    if (vfs_hooks_ && count > 0) vfs_hooks_->purge_game_path_cache();
    return count;
}

bindings::GameStdString I18nThemeService::hook_mo_lookup(void* self, const char* id) {
    auto* svc = core::ServiceInstanceSlot<I18nThemeService>::get();
    if (svc && svc->has_translations_.load(std::memory_order_acquire) && id && id[0] != '\0') {
        if (auto hit = svc->lookup(id)) {
            bindings::GameStdString out{};
            if (bindings::GameStdStringBridge::init_from_view(&out, *hit)) {
                return out;
            }
        }
    }
    void* const* next_slot = svc ? svc->next_mo_lookup_.load(std::memory_order_acquire) : nullptr;
    void* next_fn = next_slot ? *next_slot : nullptr;
    if (next_fn) {
        bindings::GameStdString orig = reinterpret_cast<MoLookupFn>(next_fn)(self, id);
        if (svc && id) {
            if (const auto detected = detect_locale_from_native_lookup(id, orig.view()); !detected.empty()) {
                svc->observe_game_locale(detected);
            }
        }
        return orig;
    }
    bindings::GameStdString empty{};
    std::memset(&empty, 0, sizeof(empty));
    return empty;
}

bindings::GameStdString I18nThemeService::hook_bin_loc_get(void* self, const bindings::GameStdString* key) {
    auto* svc = core::ServiceInstanceSlot<I18nThemeService>::get();
    if (svc && svc->has_translations_.load(std::memory_order_acquire) && key) {
        const std::string_view k = key->view();
        if (!k.empty()) {
            if (auto hit = svc->lookup(k)) {
                bindings::GameStdString out{};
                if (bindings::GameStdStringBridge::init_from_view(&out, *hit)) {
                    return out;
                }
            }
        }
    }
    void* const* next_slot = svc ? svc->next_bin_loc_get_.load(std::memory_order_acquire) : nullptr;
    void* next_fn = next_slot ? *next_slot : nullptr;
    if (next_fn) {
        bindings::GameStdString orig = reinterpret_cast<BinLocGetFn>(next_fn)(self, key);
        if (svc && key) {
            if (const auto detected = detect_locale_from_native_lookup(key->view(), orig.view()); !detected.empty()) {
                svc->observe_game_locale(detected);
            }
        }
        return orig;
    }
    bindings::GameStdString empty{};
    std::memset(&empty, 0, sizeof(empty));
    return empty;
}

} // namespace ark::runtime
