#include <algorithm>
#include <cstring>
#include <memory>
#include <string>
#include <string_view>

#include "generated/storage_deps.generated.hpp"
#include "history_service/history_service.hpp"
#include "storage_service/mod_storage_service.hpp"
#include "storage_service/settings_registry.hpp"

namespace ark::runtime {
namespace {

void copy_cstr_out(char* dst, size_t cap, std::string_view src) noexcept {
    if (!dst || cap == 0) return;
    const size_t n = std::min(src.size(), cap - 1);
    if (n > 0) std::memcpy(dst, src.data(), n);
    dst[n] = '\0';
}

class StorageModule final : public StorageModuleBase {
public:
    bool on_init(RuntimeContext& ctx) override {
        mod_storage_ = std::make_unique<ModStorageService>(ctx.base_files_dir + "/mod_data", ctx.logger);
        history_service_ = std::make_unique<HistoryService>(
            ctx.base_files_dir + "/mod_data/offline_history.dat", ctx.logger);
        settings_registry_ = std::make_unique<SettingsRegistry>();
        ctx.publish->provide_service(mod_storage_.get());
        ctx.publish->provide_port<IModStoragePort>(mod_storage_.get());
        ctx.publish->provide_service(history_service_.get());
        ctx.publish->provide_port<IHistoryPort>(history_service_.get());
        ctx.publish->provide_service(settings_registry_.get());
        ctx.publish->provide_port<ISettingsPort>(settings_registry_.get());
        if (ctx.events) {
            subs_.subscribe<ModUnloadEvent>(*ctx.events, [this](const ModUnloadEvent& ev) {
                if (settings_registry_) settings_registry_->unregister_mod(ev.mod_id);
            }, ctx.mod_unload_priority());
        }
        return true;
    }

    bool install_hooks(RuntimeContext& ctx) override {
        if (ctx.has_rtti() && !ctx.safe_mode && ctx.inline_hooks_available && deps().hook_facet) {
            const bool ok = settings_registry_->install_inline_hooks(
                *ctx.image, deps().hook_facet->hook_registry(), ctx.logger);
            if (ctx.summary) ctx.summary->set_health("settings_inline", ok);
        }
        return true;
    }

    void on_runtime_ready(RuntimeContext& ctx) override {
        // Pre-load persisted user settings BEFORE mod entry scripts run.
        const std::string settings_cfg_path = ctx.base_files_dir + "/settings.cfg";
        settings_registry_->set_persistence_path(settings_cfg_path);
        settings_registry_->load_from_file(settings_cfg_path);

        if (auto* rs = deps().runtime_services_registry) {
            register_c_abi_ops(*rs);
        }
    }

    void shutdown() override {
        subs_.clear();
        if (settings_registry_) settings_registry_->uninstall_inline_hooks();
    }

private:
    void register_c_abi_ops(IRuntimeServicesRegistryPort& rs) const noexcept {
        RuntimeServicesStorageOps storage_ops{};
        storage_ops.ctx = mod_storage_.get();
        storage_ops.get_string = [](void* ud, const char* bucket_id, const char* key,
                                    char* out_buf, size_t out_cap, size_t* out_len) -> bool {
            auto* storage = static_cast<ModStorageService*>(ud);
            if (!storage || !bucket_id || !key) return false;
            const auto val = storage->get_string(bucket_id, key);
            if (!val) return false;
            if (out_len) *out_len = val->size();
            copy_cstr_out(out_buf, out_cap, *val);
            return true;
        };
        storage_ops.set_string = [](void* ud, const char* bucket_id, const char* key, const char* value) -> bool {
            auto* storage = static_cast<ModStorageService*>(ud);
            if (!storage || !bucket_id || !key) return false;
            return storage->set_string(bucket_id, key, value ? value : "");
        };
        storage_ops.remove_key = [](void* ud, const char* bucket_id, const char* key) -> bool {
            auto* storage = static_cast<ModStorageService*>(ud);
            if (!storage || !bucket_id || !key) return false;
            return storage->remove_key(bucket_id, key);
        };
        storage_ops.save = [](void* ud, const char* bucket_id) -> bool {
            auto* storage = static_cast<ModStorageService*>(ud);
            if (!storage || !bucket_id) return false;
            return storage->save_mod(bucket_id);
        };
        storage_ops.list_entries = [](void* ud, const char* bucket_id, ArkKvEntryVisitor visitor, void* vud) -> size_t {
            auto* storage = static_cast<ModStorageService*>(ud);
            if (!storage || !bucket_id) return 0;
            const auto entries = storage->list_entries(bucket_id);
            size_t visited = 0;
            for (const auto& [k, v] : entries) {
                ++visited;
                if (visitor && !visitor(k.c_str(), v.c_str(), vud)) break;
            }
            return visited;
        };
        storage_ops.get_bool = [](void* ud, const char* bucket_id, const char* key, bool* out_val) -> bool {
            auto* storage = static_cast<ModStorageService*>(ud);
            if (!storage || !bucket_id || !key || !out_val) return false;
            const auto val = storage->get_bool(bucket_id, key);
            if (!val) return false;
            *out_val = *val;
            return true;
        };
        storage_ops.set_bool = [](void* ud, const char* bucket_id, const char* key, bool val) -> bool {
            auto* storage = static_cast<ModStorageService*>(ud);
            if (!storage || !bucket_id || !key) return false;
            return storage->set_bool(bucket_id, key, val);
        };
        rs.register_storage_ops(storage_ops);

        RuntimeServicesSettingsOps settings_ops{};
        settings_ops.ctx = settings_registry_.get();
        settings_ops.register_category = [](void* ud, const char* id, const char* title, int32_t order) -> bool {
            auto* settings = static_cast<SettingsRegistry*>(ud);
            if (!settings || !id || !title) return false;
            return settings->register_category(
                SettingCategorySpec{id, title, order, SettingTarget::NativeSettings, {}});
        };
        settings_ops.register_toggle = [](void* ud, const char* callback_owner_id, const char* item_owner_mod_id,
                                          const char* item_id, const char* category,
                                          const char* title, const char* description,
                                          int32_t default_option,
                                          ArkSettingOptionChangedFn on_changed, void* cud) -> bool {
            auto* settings = static_cast<SettingsRegistry*>(ud);
            if (!settings || !item_id || !category || !title) return false;
            SettingItemSpec spec;
            spec.id = item_id;
            spec.owner_mod_id = item_owner_mod_id ? item_owner_mod_id : "";
            spec.category = category;
            spec.title = title;
            spec.description = description ? description : "";
            spec.type = SettingControlType::Toggle;
            spec.options = {"Off", "On"};
            spec.default_option = default_option;
            spec.target = SettingTarget::NativeSettings;
            spec.callback_owner_id = callback_owner_id ? callback_owner_id : "";
            if (on_changed) {
                spec.on_option_changed = [on_changed, cud](int32_t opt) { on_changed(opt, cud); };
            }
            return settings->register_item(std::move(spec));
        };
        settings_ops.unregister_item = [](void* ud, const char* item_id) -> bool {
            auto* settings = static_cast<SettingsRegistry*>(ud);
            return settings && item_id && settings->unregister_item(item_id);
        };
        settings_ops.unregister_callback_owner = [](void* ud, const char* callback_owner_id) {
            auto* settings = static_cast<SettingsRegistry*>(ud);
            if (settings && callback_owner_id) {
                settings->unregister_callback_owner(callback_owner_id);
            }
        };
        settings_ops.register_slider = [](void* ud, const char* callback_owner_id, const char* item_owner_mod_id,
                                          const char* item_id, const char* category, const char* title,
                                          const char* description, float min_val, float max_val, float default_val,
                                          const char* submenu_id, ArkSettingFloatChangedFn on_changed, void* cud) -> bool {
            auto* settings = static_cast<SettingsRegistry*>(ud);
            if (!settings || !item_id || !category || !title) return false;
            SettingItemSpec spec;
            spec.id = item_id;
            spec.owner_mod_id = item_owner_mod_id ? item_owner_mod_id : "";
            spec.category = category;
            spec.title = title;
            spec.description = description ? description : "";
            spec.type = SettingControlType::Slider;
            spec.min_value = min_val;
            spec.max_value = max_val;
            spec.default_float = default_val;
            spec.target = SettingTarget::NativeSettings;
            spec.callback_owner_id = callback_owner_id ? callback_owner_id : "";
            spec.submenu_id = submenu_id ? submenu_id : "";
            if (on_changed) spec.on_float_changed = [on_changed, cud](float v) { on_changed(v, cud); };
            return settings->register_item(std::move(spec));
        };
        settings_ops.register_action = [](void* ud, const char* callback_owner_id, const char* item_owner_mod_id,
                                          const char* item_id, const char* category, const char* title,
                                          const char* description, const char* button_label, const char* submenu_id,
                                          ArkVoidCallback on_action, void* cud) -> bool {
            auto* settings = static_cast<SettingsRegistry*>(ud);
            if (!settings || !item_id || !category || !title) return false;
            SettingItemSpec spec;
            spec.id = item_id;
            spec.owner_mod_id = item_owner_mod_id ? item_owner_mod_id : "";
            spec.category = category;
            spec.title = title;
            spec.description = description ? description : "";
            spec.type = SettingControlType::ActionButton;
            if (button_label && button_label[0]) spec.options.emplace_back(button_label);
            spec.target = SettingTarget::NativeSettings;
            spec.callback_owner_id = callback_owner_id ? callback_owner_id : "";
            spec.submenu_id = submenu_id ? submenu_id : "";
            if (on_action) spec.on_action = [on_action, cud]() { on_action(cud); };
            return settings->register_item(std::move(spec));
        };
        settings_ops.register_text = [](void* ud, const char* callback_owner_id, const char* item_owner_mod_id,
                                        const char* item_id, const char* category, const char* title,
                                        const char* description, const char* default_text, const char* hint,
                                        bool editable, const char* submenu_id,
                                        ArkSettingTextChangedFn on_changed, void* cud) -> bool {
            auto* settings = static_cast<SettingsRegistry*>(ud);
            if (!settings || !item_id || !category || !title) return false;
            SettingItemSpec spec;
            spec.id = item_id;
            spec.owner_mod_id = item_owner_mod_id ? item_owner_mod_id : "";
            spec.category = category;
            spec.title = title;
            spec.description = description ? description : "";
            spec.type = editable ? SettingControlType::TextInput : SettingControlType::TextDisplay;
            spec.default_text = default_text ? default_text : "";
            spec.hint = hint ? hint : "";
            spec.target = SettingTarget::NativeSettings;
            spec.callback_owner_id = callback_owner_id ? callback_owner_id : "";
            spec.submenu_id = submenu_id ? submenu_id : "";
            if (on_changed) spec.on_text_changed = [on_changed, cud](const std::string& v) { on_changed(v.c_str(), cud); };
            return settings->register_item(std::move(spec));
        };
        settings_ops.register_submenu = [](void* ud, const char* callback_owner_id, const char* item_owner_mod_id,
                                           const char* item_id, const char* category, const char* title,
                                           const char* description, const char* target_submenu_id,
                                           const char* button_label, const char* parent_submenu_id,
                                           ArkVoidCallback on_open, void* cud) -> bool {
            auto* settings = static_cast<SettingsRegistry*>(ud);
            if (!settings || !item_id || !category || !title || !target_submenu_id) return false;
            SettingItemSpec spec;
            spec.id = item_id;
            spec.owner_mod_id = item_owner_mod_id ? item_owner_mod_id : "";
            spec.category = category;
            spec.title = title;
            spec.description = description ? description : "";
            spec.type = SettingControlType::Submenu;
            spec.target_submenu_id = target_submenu_id;
            if (button_label && button_label[0]) spec.options.emplace_back(button_label);
            spec.target = SettingTarget::NativeSettings;
            spec.callback_owner_id = callback_owner_id ? callback_owner_id : "";
            spec.submenu_id = parent_submenu_id ? parent_submenu_id : "";
            if (on_open) spec.on_action = [on_open, cud]() { on_open(cud); };
            return settings->register_item(std::move(spec));
        };
        settings_ops.mod_register_category = [](void* ud, const char* mod_id, const char* id,
                                                const char* title, int32_t order) -> bool {
            auto* settings = static_cast<SettingsRegistry*>(ud);
            if (!settings || !mod_id || !id || !title) return false;
            return settings->register_mod_category(
                mod_id, SettingCategorySpec{id, title, order, SettingTarget::ModConfig, mod_id});
        };
        settings_ops.mod_register_toggle = [](void* ud, const char* mod_id, const char* item_id,
                                              const char* category, const char* title, const char* description,
                                              const char* const* options, size_t option_count, int32_t default_option,
                                              const char* submenu_id, ArkSettingOptionChangedFn on_changed, void* cud) -> bool {
            auto* settings = static_cast<SettingsRegistry*>(ud);
            if (!settings || !mod_id || !item_id || !title) return false;
            SettingItemSpec spec;
            spec.id = item_id;
            spec.owner_mod_id = mod_id;
            spec.category = (category && category[0]) ? category : "general";
            spec.title = title;
            spec.description = description ? description : "";
            spec.type = SettingControlType::Toggle;
            if (options && option_count > 0) {
                for (size_t i = 0; i < option_count; ++i) {
                    if (options[i]) spec.options.emplace_back(options[i]);
                }
            }
            if (spec.options.empty()) spec.options = {"Off", "On"};
            spec.default_option = default_option;
            spec.target = SettingTarget::ModConfig;
            spec.submenu_id = submenu_id ? submenu_id : "";
            if (on_changed) spec.on_option_changed = [on_changed, cud](int32_t opt) { on_changed(opt, cud); };
            return settings->register_mod_item(std::move(spec));
        };
        settings_ops.mod_register_slider = [](void* ud, const char* mod_id, const char* item_id,
                                              const char* category, const char* title, const char* description,
                                              float min_val, float max_val, float default_val, const char* submenu_id,
                                              ArkSettingFloatChangedFn on_changed, void* cud) -> bool {
            auto* settings = static_cast<SettingsRegistry*>(ud);
            if (!settings || !mod_id || !item_id || !title) return false;
            SettingItemSpec spec;
            spec.id = item_id;
            spec.owner_mod_id = mod_id;
            spec.category = (category && category[0]) ? category : "general";
            spec.title = title;
            spec.description = description ? description : "";
            spec.type = SettingControlType::Slider;
            spec.min_value = min_val;
            spec.max_value = max_val;
            spec.default_float = default_val;
            spec.target = SettingTarget::ModConfig;
            spec.submenu_id = submenu_id ? submenu_id : "";
            if (on_changed) spec.on_float_changed = [on_changed, cud](float v) { on_changed(v, cud); };
            return settings->register_mod_item(std::move(spec));
        };
        settings_ops.mod_register_action = [](void* ud, const char* mod_id, const char* item_id,
                                              const char* category, const char* title, const char* description,
                                              const char* button_label, const char* submenu_id,
                                              ArkVoidCallback on_action, void* cud) -> bool {
            auto* settings = static_cast<SettingsRegistry*>(ud);
            if (!settings || !mod_id || !item_id || !title) return false;
            SettingItemSpec spec;
            spec.id = item_id;
            spec.owner_mod_id = mod_id;
            spec.category = (category && category[0]) ? category : "general";
            spec.title = title;
            spec.description = description ? description : "";
            spec.type = SettingControlType::ActionButton;
            if (button_label && button_label[0]) spec.options.emplace_back(button_label);
            spec.target = SettingTarget::ModConfig;
            spec.submenu_id = submenu_id ? submenu_id : "";
            if (on_action) spec.on_action = [on_action, cud]() { on_action(cud); };
            return settings->register_mod_item(std::move(spec));
        };
        settings_ops.mod_register_text = [](void* ud, const char* mod_id, const char* item_id,
                                            const char* category, const char* title, const char* description,
                                            const char* default_text, const char* hint, bool editable,
                                            const char* submenu_id, ArkSettingTextChangedFn on_changed, void* cud) -> bool {
            auto* settings = static_cast<SettingsRegistry*>(ud);
            if (!settings || !mod_id || !item_id || !title) return false;
            SettingItemSpec spec;
            spec.id = item_id;
            spec.owner_mod_id = mod_id;
            spec.category = (category && category[0]) ? category : "general";
            spec.title = title;
            spec.description = description ? description : "";
            spec.type = editable ? SettingControlType::TextInput : SettingControlType::TextDisplay;
            spec.default_text = default_text ? default_text : "";
            spec.hint = hint ? hint : "";
            spec.target = SettingTarget::ModConfig;
            spec.submenu_id = submenu_id ? submenu_id : "";
            if (on_changed) spec.on_text_changed = [on_changed, cud](const std::string& v) { on_changed(v.c_str(), cud); };
            return settings->register_mod_item(std::move(spec));
        };
        settings_ops.mod_register_submenu = [](void* ud, const char* mod_id, const char* item_id,
                                               const char* category, const char* title, const char* description,
                                               const char* target_submenu_id, const char* button_label,
                                               const char* parent_submenu_id, ArkVoidCallback on_open, void* cud) -> bool {
            auto* settings = static_cast<SettingsRegistry*>(ud);
            if (!settings || !mod_id || !item_id || !title || !target_submenu_id) return false;
            SettingItemSpec spec;
            spec.id = item_id;
            spec.owner_mod_id = mod_id;
            spec.category = (category && category[0]) ? category : "general";
            spec.title = title;
            spec.description = description ? description : "";
            spec.type = SettingControlType::Submenu;
            spec.target_submenu_id = target_submenu_id;
            if (button_label && button_label[0]) spec.options.emplace_back(button_label);
            spec.target = SettingTarget::ModConfig;
            spec.submenu_id = parent_submenu_id ? parent_submenu_id : "";
            if (on_open) spec.on_action = [on_open, cud]() { on_open(cud); };
            return settings->register_mod_item(std::move(spec));
        };
        settings_ops.mod_remove_item = [](void* ud, const char* mod_id, const char* item_id) -> bool {
            auto* settings = static_cast<SettingsRegistry*>(ud);
            return settings && mod_id && item_id && settings->remove_mod_item(mod_id, item_id);
        };
        settings_ops.mod_clear_items = [](void* ud, const char* mod_id, const char* category, const char* submenu_id) -> size_t {
            auto* settings = static_cast<SettingsRegistry*>(ud);
            return (settings && mod_id)
                       ? settings->clear_mod_items(mod_id, category ? category : "", submenu_id ? submenu_id : "")
                       : 0u;
        };
        settings_ops.mod_get_option = [](void* ud, const char* mod_id, const char* item_id, int32_t* out) {
            if (!ud || !mod_id || !item_id || !out) return false;
            const auto value = static_cast<SettingsRegistry*>(ud)->get_mod_option(mod_id, item_id);
            if (!value) return false;
            *out = *value;
            return true;
        };
        settings_ops.mod_get_float = [](void* ud, const char* mod_id, const char* item_id, float* out) {
            if (!ud || !mod_id || !item_id || !out) return false;
            const auto value = static_cast<SettingsRegistry*>(ud)->get_mod_float(mod_id, item_id);
            if (!value) return false;
            *out = *value;
            return true;
        };
        settings_ops.mod_set_option = [](void* ud, const char* mod_id, const char* item_id, int32_t option_index) {
            if (!ud || !mod_id || !item_id) return false;
            return static_cast<SettingsRegistry*>(ud)->set_mod_option(mod_id, item_id, option_index);
        };
        rs.register_settings_ops(settings_ops);
    }

    EventSubscriptionScope subs_;
    std::unique_ptr<ModStorageService> mod_storage_;
    std::unique_ptr<HistoryService> history_service_;
    std::unique_ptr<SettingsRegistry> settings_registry_;
};

} // namespace

std::unique_ptr<IRuntimeModule> create_storage_module() {
    return std::make_unique<StorageModule>();
}

} // namespace ark::runtime
