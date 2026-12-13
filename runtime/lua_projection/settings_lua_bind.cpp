#include "script_host/bindings/lua_bind_common.hpp"
#include "script_host/bindings/lua_bindings.hpp"

#include "platform_bridge/platform_bridge_service.hpp"
#include "storage_service/settings_port.hpp"
#include "ui_service/native_menu_service.hpp"
#include "ui_service/settings_ui_injector.hpp"

#include <string>
#include <string_view>

namespace ark::runtime {

namespace {

std::string_view resolve_settings_owner(lua_State* L, std::string_view default_owner, int arg_idx) {
    if (lua_type(L, arg_idx) == LUA_TSTRING) {
        size_t len = 0;
        if (const char* s = lua_tolstring(L, arg_idx, &len); s && len > 0) return {s, len};
    }
    return default_owner;
}

SettingItemSpec make_base_setting_spec(const std::string& owner, const char* id, const char* cat,
                                       const char* title, const char* desc, SettingControlType type) {
    SettingItemSpec s;
    s.id = id; s.owner_mod_id = owner; s.target = SettingTarget::ModConfig;
    s.category = cat; s.title = title; s.description = desc; s.type = type;
    return s;
}

bool register_action_setting_lua(ISettingsPort& svc, const std::string& owner,
                                 const char* id, const char* cat, const char* title, const char* desc,
                                 std::function<void()> on_action, const char* btn_label, const char* sub) {
    auto spec = make_base_setting_spec(owner, id, cat, title, desc, SettingControlType::ActionButton);
    spec.on_action = std::move(on_action);
    if (btn_label && btn_label[0]) spec.options.emplace_back(btn_label);
    spec.submenu_id = sub;
    return svc.register_mod_item(std::move(spec));
}

bool register_text_input_setting_lua(ISettingsPort& svc, const std::string& owner,
                                     const char* id, const char* cat, const char* title, const char* desc,
                                     const char* def_text, std::function<void(const std::string&)> on_changed,
                                     const char* hint, const char* sub) {
    auto spec = make_base_setting_spec(owner, id, cat, title, desc, SettingControlType::TextInput);
    spec.default_text = def_text; spec.on_text_changed = std::move(on_changed);
    spec.hint = hint; spec.submenu_id = sub;
    return svc.register_mod_item(std::move(spec));
}

bool register_submenu_setting_lua(ISettingsPort& svc, const std::string& owner,
                                  const char* id, const char* cat, const char* title, const char* desc,
                                  const char* target_sub, std::function<void()> on_action,
                                  const char* btn_label, const char* sub) {
    auto spec = make_base_setting_spec(owner, id, cat, title, desc, SettingControlType::Submenu);
    spec.target_submenu_id = target_sub; spec.on_action = std::move(on_action);
    if (btn_label && btn_label[0]) spec.options.emplace_back(btn_label);
    spec.submenu_id = sub;
    return svc.register_mod_item(std::move(spec));
}

struct ConfigOpenState { bool open = false; std::string mod_id; };

ConfigOpenState get_config_open_state_lua(SettingsUiInjector& inj) {
    return inj.is_mod_config_open() ? ConfigOpenState{true, inj.active_mod_config_id()} : ConfigOpenState{};
}

bool enable_native_page_injection_lua(NativeMenuService& menu, LuaScriptHost* host, bool enable) {
    const bool ok = menu.enable_native_settings_pages(enable);
    if (ok && host && host->service<SettingsUiInjector>() && menu.status().native_settings_hooked) {
        host->service<SettingsUiInjector>()->set_native_settings_button_enabled(!enable);
    }
    return ok;
}

} // namespace

int lua_settings_update_item(lua_State* L) {
    auto* host = lua_bind::get_host(L);
    auto* svc = host ? host->service<ISettingsPort>() : nullptr;
    if (!svc || !lua_istable(L, 1)) { lua_pushboolean(L, 0); return 1; }
    SettingItemSpec spec;
    spec.target = SettingTarget::ModConfig;
    const std::string mod_id = lua_bind::caller_mod_id(L);
    spec.owner_mod_id = std::string(resolve_settings_owner(L, mod_id, 2));
    spec.id = lua_bind::string_field(L, 1, "id");
    spec.category = lua_bind::string_field(L, 1, "category");
    spec.title = lua_bind::string_field(L, 1, "title");
    spec.description = lua_bind::string_field(L, 1, "description");
    spec.default_text = lua_bind::string_field(L, 1, "text");
    spec.hint = lua_bind::string_field(L, 1, "hint");
    spec.submenu_id = lua_bind::string_field(L, 1, "submenu_id");
    spec.target_submenu_id = lua_bind::string_field(L, 1, "target_submenu_id");
    lua_getfield(L, 1, "options");
    if (lua_istable(L, -1)) {
        for (lua_Integer i = 1, n = luaL_len(L, -1); i <= n; ++i) {
            lua_geti(L, -1, i);
            if (const char* s = lua_tostring(L, -1)) spec.options.emplace_back(s);
            lua_pop(L, 1);
        }
    }
    lua_pop(L, 1);
    if (auto btn = lua_bind::string_field(L, 1, "button_label"); !btn.empty() && spec.options.empty()) {
        spec.options.push_back(std::move(btn));
    }
    lua_getfield(L, 1, "on_action");
    if (lua_isfunction(L, -1)) {
        auto ref = lua_bind::retain_lua_ref(L, host, lua_gettop(L));
        spec.on_action = [host, ref, mod_id]() {
            lua_bind::invoke_lua_callback(host, ref, mod_id, "settings update_item error", 0, [](lua_State*) {}, false);
        };
    }
    lua_pop(L, 1);
    lua_pushboolean(L, svc->update_mod_item(std::move(spec)) ? 1 : 0);
    return 1;
}

#include "generated/idl_settings_lua_bind.generated.hpp"

namespace lua_bind {

void register_settings(ILuaBindingRegistrar& reg) {
    idl_register_settings(reg);
    if (auto* host = dynamic_cast<LuaScriptHost*>(&reg)) {
        auto* inj = host->service<SettingsUiInjector>();
        auto* pb = host->service<PlatformBridgeService>();
        if (inj && pb) {
            if (!inj->has_text_input_handler()) {
                inj->set_text_input_handler([pb](const std::string& t, const std::string& h, const std::string& cur, auto done) {
                    (void)pb->show_text_input("__ark.settings_ui", t, h, cur, "OK", "Cancel",
                        [cb = std::move(done)](uint64_t, bool ok, const std::string& v) { if (cb) cb(ok, v); });
                });
            }
            if (!inj->has_file_pick_handler()) {
                inj->set_file_pick_handler([pb](const std::string& m, auto done) {
                    (void)pb->pick_file("__ark.settings_ui", m.empty() ? "*/*" : m,
                        [cb = std::move(done)](uint64_t, bool ok, const std::string& p, const std::string&) { if (cb) cb(ok, p); });
                });
            }
        }
    }
}

} // namespace lua_bind

} // namespace ark::runtime
