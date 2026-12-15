#include "script_host/bindings/lua_bind_common.hpp"
#include "script_host/bindings/lua_bindings.hpp"
#include "script_host/lua_json_codec.hpp"

#include "ark/core/json.hpp"
#include "platform_bridge/platform_bridge_service.hpp"
#include "storage_service/mod_storage_port.hpp"
#include "storage_service/settings_port.hpp"
#include "ui_service/scene_lifecycle_port.hpp"
#include "ui_service/settings_ui_injector.hpp"
#include "ui_service/web_settings_renderer.hpp"
#include "webview_service/webview_port.hpp"
#include "webview_service/webview_service.hpp"

#include <atomic>
#include <memory>
#include <string>
#include <string_view>

namespace ark::runtime {

using lua_bind::caller_mod_id;
using lua_bind::encode_json;
using lua_bind::float_field;
using lua_bind::get_host;
using lua_bind::invoke_lua_callback;
using lua_bind::invoke_lua_callback_ret;
using lua_bind::push_json;
using lua_bind::retain_lua_ref;
using lua_bind::string_field;

namespace {

bool bool_field_opt(lua_State* L, int idx, const char* key, bool fallback) {
    lua_getfield(L, idx, key);
    const bool result = lua_isnil(L, -1) ? fallback : (lua_toboolean(L, -1) != 0);
    lua_pop(L, 1);
    return result;
}

bool check_platform_ui_cap(lua_State* L, LuaScriptHost* host, const std::string& mod_id, int ret_style_bool) {
    if (!host) return false;
    if (host->has_capability(mod_id, ARK_CAP_PLATFORM_UI)) return true;
    if (ret_style_bool) {
        lua_pushboolean(L, 0);
    } else {
        lua_pushnil(L);
    }
    lua_pushliteral(L, "missing required capability 'platform_ui'");
    return false;
}

bool can_control_handle(const IWebViewPort& svc, const std::string& caller, uint64_t handle) {
    const std::string owner = svc.owner_of(handle);
    if (owner.empty()) return false;
    return owner == caller || WebViewService::is_privileged_owner(caller);
}

WebViewMode parse_mode(std::string_view mode_str, WebViewMode fallback) {
    if (mode_str == "modal") return WebViewMode::Modal;
    if (mode_str == "fullscreen") return WebViewMode::Fullscreen;
    if (mode_str == "panel") return WebViewMode::Panel;
    if (mode_str == "scene") return WebViewMode::Scene;
    if (mode_str == "hybrid_scene" || mode_str == "hybrid") return WebViewMode::HybridScene;
    return fallback;
}

struct LuaReplyClosureState {
    LuaScriptHost* host = nullptr;
    uint64_t handle = 0;
    uint64_t req_id = 0;
    std::shared_ptr<std::atomic<bool>> replied;
};

int lua_webview_reply_closure_gc(lua_State* L) {
    auto* st = static_cast<LuaReplyClosureState*>(lua_touserdata(L, 1));
    if (st) st->~LuaReplyClosureState();
    return 0;
}

int lua_webview_reply_closure_call(lua_State* L) {
    auto* st = static_cast<LuaReplyClosureState*>(lua_touserdata(L, lua_upvalueindex(1)));
    if (!st || !st->host || !st->replied) {
        lua_pushboolean(L, 0);
        return 1;
    }
    if (st->replied->exchange(true, std::memory_order_acq_rel)) {
        lua_pushboolean(L, 0);
        return 1;
    }
    auto* svc = st->host->service<IWebViewPort>();
    if (!svc) {
        lua_pushboolean(L, 0);
        return 1;
    }
    bool effective_ok = lua_toboolean(L, 1) != 0;
    bool encode_failed = false;
    std::string payload = "null";
    if (!lua_isnoneornil(L, 2)) {
        payload.clear();
        if (effective_ok) {
            if (!encode_json(L, 2, payload)) {
                encode_failed = true;
                effective_ok = false;
                payload = "\"Reply payload could not be serialized to JSON\"";
            }
        } else if (lua_type(L, 2) == LUA_TSTRING) {
            size_t len = 0;
            const char* s = lua_tolstring(L, 2, &len);
            core::json::serialize_string(std::string_view(s ? s : "", len), payload);
        } else if (!encode_json(L, 2, payload)) {
            payload = "\"error\"";
        }
    }
    std::string err;
    const bool sent = svc->reply(st->handle, st->req_id, effective_ok, payload, &err);
    if (!sent && effective_ok) {
        std::string err_json;
        core::json::serialize_string(
            err.empty() ? std::string_view("WebView reply failed") : std::string_view(err), err_json);
        (void)svc->reply(st->handle, st->req_id, false, err_json);
    }
    lua_pushboolean(L, (sent && !encode_failed) ? 1 : 0);
    return 1;
}

void push_reply_closure(lua_State* L,
                        LuaScriptHost* host,
                        uint64_t handle,
                        uint64_t req_id,
                        const std::shared_ptr<std::atomic<bool>>& replied) {
    void* mem = lua_newuserdatauv(L, sizeof(LuaReplyClosureState), 0);
    new (mem) LuaReplyClosureState{host, handle, req_id, replied};
    if (luaL_newmetatable(L, "ark.webview.reply_state")) {
        lua_pushcfunction(L, &lua_webview_reply_closure_gc);
        lua_setfield(L, -2, "__gc");
    }
    lua_setmetatable(L, -2);
    lua_pushcclosure(L, &lua_webview_reply_closure_call, 1);
}

int open_webview_common(lua_State* L, bool force_scene_mode) {
    auto* host = get_host(L);
    const std::string mod_id = caller_mod_id(L);
    if (!check_platform_ui_cap(L, host, mod_id, 0)) return 2;

    auto* svc = host->service<IWebViewPort>();
    if (!svc) {
        lua_pushnil(L);
        lua_pushliteral(L, "webview service unavailable");
        return 2;
    }

    luaL_checktype(L, 1, LUA_TTABLE);

    WebViewOpenSpec spec;
    spec.owner_mod_id = mod_id.empty() ? "unknown" : mod_id;
    spec.mod_root_dir = host->mod_script_root(spec.owner_mod_id);
    if (auto* storage = host->service<IModStoragePort>()) {
        spec.mod_files_root = storage->mod_files_root(spec.owner_mod_id);
    }
    if (spec.owner_mod_id == "ark.mod_manager") {
        if (auto reader = host->embedded_manager_reader()) {
            spec.virtual_file_reader = [reader](std::string_view rel_path, std::string& out_bytes) {
                std::string prefixed = "ark.mod_manager/";
                prefixed.append(rel_path);
                if (reader(prefixed, out_bytes)) return true;
                return reader(rel_path, out_bytes);
            };
        }
    }

    spec.entry_path = string_field(L, 1, "entry");
    if (spec.entry_path.empty()) spec.entry_path = string_field(L, 1, "entry_path");
    spec.inline_html = string_field(L, 1, "html");
    if (spec.inline_html.empty()) spec.inline_html = string_field(L, 1, "inline_html");
    spec.title = string_field(L, 1, "title");
    spec.scene_id = string_field(L, 1, "scene_id");

    const std::string mode_str = string_field(L, 1, "mode");
    const WebViewMode default_mode = force_scene_mode ? WebViewMode::Scene : WebViewMode::Modal;
    spec.mode = parse_mode(mode_str, default_mode);
    if (force_scene_mode && spec.mode != WebViewMode::Scene && spec.mode != WebViewMode::HybridScene) {
        spec.mode = bool_field_opt(L, 1, "hybrid", false) ? WebViewMode::HybridScene : WebViewMode::Scene;
    }

    spec.width_ratio = float_field(L, 1, "width_ratio", 0.86f);
    spec.height_ratio = float_field(L, 1, "height_ratio", 0.84f);
    spec.transparent = bool_field_opt(L, 1, "transparent", spec.mode == WebViewMode::HybridScene);
    spec.backdrop_dismiss = bool_field_opt(L, 1, "backdrop_dismiss", spec.mode == WebViewMode::Modal);
    spec.close_on_back = bool_field_opt(L, 1, "close_on_back", true);
    spec.close_on_gameplay = bool_field_opt(L, 1, "close_on_gameplay", false);
    {
        const int grace = lua_bind::int_field(L, 1, "gameplay_exit_grace_ms", 0);
        spec.gameplay_exit_grace_ms = static_cast<uint32_t>(std::clamp(grace, 0, 800));
    }
    spec.allow_vfs_assets = bool_field_opt(L, 1, "allow_vfs_assets", false);
    spec.caller_has_vfs_cap = host->has_capability(spec.owner_mod_id, ARK_CAP_VFS_OVERLAY);
    spec.push_scene = bool_field_opt(L, 1, "push", true);

    lua_getfield(L, 1, "initial_data");
    if (!lua_isnil(L, -1)) {
        if (!encode_json(L, -1, spec.initial_data_json)) {
            lua_pop(L, 1);
            lua_pushnil(L);
            lua_pushliteral(L, "initial_data could not be encoded as JSON");
            return 2;
        }
    }
    lua_pop(L, 1);

    /* Optional host Cocos Scene allocation for Scene / HybridScene modes */
    if (spec.mode == WebViewMode::Scene || spec.mode == WebViewMode::HybridScene) {
        if (auto* scenes = host->service<ISceneLifecyclePort>()) {
            const std::string sid = spec.scene_id.empty()
                                        ? (spec.owner_mod_id + ":webview_scene")
                                        : spec.scene_id;
            const ArkNodeHandle root = scenes->create_and_present_custom_scene(sid, spec.push_scene, nullptr);
            if (root != kInvalidNodeHandle) {
                spec.host_scene_root = root;
                spec.dismiss_host_scene = [scenes](ArkNodeHandle r, bool was_pushed) {
                    if (scenes && r != kInvalidNodeHandle) {
                        (void)scenes->dismiss_custom_scene(r, was_pushed);
                    }
                };
            }
        }
    }

    WebViewCallbacks cbs;
    const std::string owner = spec.owner_mod_id;

    lua_getfield(L, 1, "on_message");
    if (lua_isfunction(L, -1)) {
        auto guard = retain_lua_ref(L, host, lua_gettop(L));
        cbs.on_message = [host, guard, owner](uint64_t h, const std::string& ev, const std::string& payload_json) {
            invoke_lua_callback(host, guard, owner, "webview on_message", 3, [&](lua_State* st) {
                lua_pushlstring(st, ev.data(), ev.size());
                if (auto parsed = core::json::parse(payload_json)) {
                    push_json(st, *parsed, true);
                } else {
                    lua_pushlstring(st, payload_json.data(), payload_json.size());
                }
                lua_pushinteger(st, static_cast<lua_Integer>(h));
            });
        };
    }
    lua_pop(L, 1);

    lua_getfield(L, 1, "on_invoke");
    if (lua_isfunction(L, -1)) {
        auto guard = retain_lua_ref(L, host, lua_gettop(L));
        cbs.on_invoke = [host, guard, owner](uint64_t h, uint64_t req_id, const std::string& method,
                                             const std::string& payload_json) {
            auto replied = std::make_shared<std::atomic<bool>>(false);
            bool callback_finished = false;
            bool has_sync_result = false;
            bool sync_ok = true;
            std::string sync_json = "null";

            invoke_lua_callback_ret(
                host, guard, owner, "webview on_invoke", 5, 2,
                [&](lua_State* st) {
                    lua_pushlstring(st, method.data(), method.size());
                    if (auto parsed = core::json::parse(payload_json)) {
                        push_json(st, *parsed, true);
                    } else {
                        lua_pushnil(st);
                    }
                    push_reply_closure(st, host, h, req_id, replied);
                    lua_pushinteger(st, static_cast<lua_Integer>(h));
                    lua_pushinteger(st, static_cast<lua_Integer>(req_id));
                },
                [&](lua_State* st) {
                    callback_finished = true;
                    if (replied->load(std::memory_order_acquire)) return;
                    const int top = lua_gettop(st);
                    if (top < 2) return;
                    const int r1 = top - 1;
                    const int r2 = top;
                    if (lua_isnil(st, r1) && !lua_isnil(st, r2)) {
                        has_sync_result = true;
                        sync_ok = false;
                        size_t len = 0;
                        const char* err_s = luaL_tolstring(st, r2, &len);
                        sync_json.clear();
                        core::json::serialize_string(std::string_view(err_s ? err_s : "error", len), sync_json);
                        lua_pop(st, 1);
                    } else if (!lua_isnil(st, r1)) {
                        has_sync_result = true;
                        sync_ok = true;
                        sync_json.clear();
                        if (!encode_json(st, r1, sync_json)) {
                            sync_ok = false;
                            sync_json = "\"Return value could not be serialized to JSON\"";
                        }
                    }
                });

            if (has_sync_result && !replied->exchange(true, std::memory_order_acq_rel)) {
                if (auto* wv = host->service<IWebViewPort>()) {
                    std::string err;
                    if (!wv->reply(h, req_id, sync_ok, sync_json, &err) && sync_ok) {
                        std::string err_json;
                        core::json::serialize_string(
                            err.empty() ? std::string_view("WebView reply failed") : std::string_view(err), err_json);
                        (void)wv->reply(h, req_id, false, err_json);
                    }
                }
            } else if (!callback_finished && !replied->exchange(true, std::memory_order_acq_rel)) {
                if (auto* wv = host->service<IWebViewPort>()) {
                    (void)wv->reply(h, req_id, false, "\"Lua on_invoke handler failed\"");
                }
            }
        };
    }
    lua_pop(L, 1);

    lua_getfield(L, 1, "on_close");
    if (lua_isfunction(L, -1)) {
        auto guard = retain_lua_ref(L, host, lua_gettop(L));
        cbs.on_close = [host, guard, owner](uint64_t h, const std::string& reason) {
            invoke_lua_callback(host, guard, owner, "webview on_close", 2, [&](lua_State* st) {
                lua_pushlstring(st, reason.data(), reason.size());
                lua_pushinteger(st, static_cast<lua_Integer>(h));
            });
        };
    }
    lua_pop(L, 1);

    lua_getfield(L, 1, "on_ready");
    if (lua_isfunction(L, -1)) {
        auto guard = retain_lua_ref(L, host, lua_gettop(L));
        cbs.on_ready = [host, guard, owner](uint64_t h) {
            invoke_lua_callback(host, guard, owner, "webview on_ready", 1, [&](lua_State* st) {
                lua_pushinteger(st, static_cast<lua_Integer>(h));
            });
        };
    }
    lua_pop(L, 1);

    const ArkNodeHandle reserved_scene_root = spec.host_scene_root;
    auto dismiss_on_fail = spec.dismiss_host_scene;
    const bool was_pushed = spec.push_scene;

    const auto res = svc->open(std::move(spec), std::move(cbs));
    if (res.handle == 0) {
        if (reserved_scene_root != kInvalidNodeHandle && dismiss_on_fail) {
            dismiss_on_fail(reserved_scene_root, was_pushed);
        }
        lua_pushnil(L);
        lua_pushlstring(L, res.error.data(), res.error.size());
        return 2;
    }

    lua_pushinteger(L, static_cast<lua_Integer>(res.handle));
    if (force_scene_mode) {
        lua_pushinteger(L, static_cast<lua_Integer>(res.scene_root));
        return 2;
    }
    return 1;
}

} // namespace

int lua_webview_is_available(lua_State* L) {
    auto* host = get_host(L);
    auto* svc = host ? host->service<IWebViewPort>() : nullptr;
    lua_pushboolean(L, (svc && svc->is_backend_available()) ? 1 : 0);
    return 1;
}

int lua_webview_status(lua_State* L) {
    auto* host = get_host(L);
    auto* svc = host ? host->service<IWebViewPort>() : nullptr;
    const WebViewStatus st = svc ? svc->status() : WebViewStatus{};
    lua_createtable(L, 0, 5);
    lua_pushboolean(L, st.backend_available ? 1 : 0);
    lua_setfield(L, -2, "backend_available");
    lua_pushboolean(L, st.in_gameplay ? 1 : 0);
    lua_setfield(L, -2, "in_gameplay");
    lua_pushboolean(L, st.safe_mode ? 1 : 0);
    lua_setfield(L, -2, "safe_mode");
    lua_pushinteger(L, static_cast<lua_Integer>(st.active_count));
    lua_setfield(L, -2, "active_count");
    lua_pushinteger(L, static_cast<lua_Integer>(st.max_concurrent));
    lua_setfield(L, -2, "max_concurrent");
    return 1;
}

int lua_webview_open(lua_State* L) {
    return open_webview_common(L, false);
}

int lua_webview_open_scene(lua_State* L) {
    return open_webview_common(L, true);
}

int lua_webview_open_settings(lua_State* L) {
    auto* host = get_host(L);
    const std::string mod_id = caller_mod_id(L);
    if (!check_platform_ui_cap(L, host, mod_id, 0)) return 2;

    auto* webview = host->service<IWebViewPort>();
    auto* settings = host->service<ISettingsPort>();
    if (!webview || !settings) {
        lua_pushnil(L);
        lua_pushliteral(L, "webview or settings service unavailable");
        return 2;
    }

    WebSettingsOpenOptions opts;
    std::string target_mod;
    if (lua_type(L, 1) == LUA_TSTRING) {
        size_t len = 0;
        const char* s = lua_tolstring(L, 1, &len);
        if (s && len > 0) target_mod.assign(s, len);
    }
    if (!target_mod.empty()) {
        // The WebSettings view is owned by the runtime (`__ark.settings_web`), not the caller,
        // so allowing platform_ui mods (like Chart Studio) to open another mod's registered config
        // UI matches `ark.settings.open_config` without exposing any settings data to the caller.
        if (target_mod != mod_id && !WebViewService::is_privileged_owner(mod_id) &&
            !settings->has_mod_config(target_mod)) {
            lua_pushnil(L);
            lua_pushliteral(L, "Mod has no registered settings");
            return 2;
        }
        opts.target = SettingTarget::ModConfig;
        opts.mod_id = target_mod;
    } else {
        opts.target = SettingTarget::NativeSettings;
    }

    if (lua_type(L, 2) == LUA_TSTRING) {
        size_t len = 0;
        const char* s = lua_tolstring(L, 2, &len);
        if (s && len > 0) opts.title.assign(s, len);
    }
    if (lua_istable(L, 3)) {
        opts.initial_category = string_field(L, 3, "category");
        opts.theme = string_field(L, 3, "theme");
        lua_getfield(L, 3, "on_close");
        if (lua_isfunction(L, -1)) {
            auto guard = retain_lua_ref(L, host, lua_gettop(L));
            opts.on_close = [host, guard, mod_id]() {
                invoke_lua_callback(host, guard, mod_id, "webview open_settings on_close", 0, [](lua_State*) {});
            };
        }
        lua_pop(L, 1);
    }
    if (auto* pb = host->service<PlatformBridgeService>()) {
        opts.file_picker = [pb](const std::string& mime, std::function<void(bool, const std::string&)> done) {
            (void)pb->pick_file("__ark.settings_web", mime.empty() ? "*/*" : mime,
                                [cb = std::move(done)](uint64_t, bool ok, const std::string& path, const std::string&) {
                                    if (cb) cb(ok, path);
                                });
        };
    }
    if (auto* inj = host->service<SettingsUiInjector>()) {
        opts.localize_text = [inj](std::string_view s) { return inj->localize_text(s); };
    }

    const auto res = open_web_settings_view(*webview, *settings, std::move(opts));
    if (res.handle == 0) {
        lua_pushnil(L);
        lua_pushlstring(L, res.error.data(), res.error.size());
        return 2;
    }
    lua_pushinteger(L, static_cast<lua_Integer>(res.handle));
    return 1;
}

int lua_webview_close(lua_State* L) {
    auto* host = get_host(L);
    const std::string mod_id = caller_mod_id(L);
    if (!check_platform_ui_cap(L, host, mod_id, 1)) return 2;
    auto* svc = host->service<IWebViewPort>();
    const uint64_t handle = static_cast<uint64_t>(luaL_checkinteger(L, 1));
    const char* reason = luaL_optstring(L, 2, "closed");
    if (!svc || !can_control_handle(*svc, mod_id, handle)) {
        lua_pushboolean(L, 0);
        return 1;
    }
    lua_pushboolean(L, svc->close(handle, reason ? reason : "closed") ? 1 : 0);
    return 1;
}

int lua_webview_post_message(lua_State* L) {
    auto* host = get_host(L);
    const std::string mod_id = caller_mod_id(L);
    if (!check_platform_ui_cap(L, host, mod_id, 1)) return 2;
    auto* svc = host->service<IWebViewPort>();
    const uint64_t handle = static_cast<uint64_t>(luaL_checkinteger(L, 1));
    const std::string_view event_name = lua_bind::arg_sv(L, 2);
    if (!svc || !can_control_handle(*svc, mod_id, handle)) {
        lua_pushboolean(L, 0);
        lua_pushliteral(L, "WebView handle not found or not owned by mod");
        return 2;
    }
    std::string payload = "null";
    if (!lua_isnoneornil(L, 3)) {
        payload.clear();
        if (!encode_json(L, 3, payload)) {
            lua_pushboolean(L, 0);
            lua_pushliteral(L, "payload could not be encoded as JSON");
            return 2;
        }
    }
    std::string err;
    const bool ok = svc->post_message(handle, event_name, payload, &err);
    return lua_bind::push_mutation_status(L, ok, err);
}

int lua_webview_reply(lua_State* L) {
    auto* host = get_host(L);
    const std::string mod_id = caller_mod_id(L);
    if (!check_platform_ui_cap(L, host, mod_id, 1)) return 2;
    auto* svc = host->service<IWebViewPort>();
    const uint64_t handle = static_cast<uint64_t>(luaL_checkinteger(L, 1));
    const uint64_t req_id = static_cast<uint64_t>(luaL_checkinteger(L, 2));
    const bool ok_flag = lua_toboolean(L, 3) != 0;
    if (!svc || !can_control_handle(*svc, mod_id, handle)) {
        lua_pushboolean(L, 0);
        lua_pushliteral(L, "WebView handle not found or not owned by mod");
        return 2;
    }
    std::string payload = "null";
    if (!lua_isnoneornil(L, 4)) {
        payload.clear();
        if (ok_flag) {
            if (!encode_json(L, 4, payload)) {
                lua_pushboolean(L, 0);
                lua_pushliteral(L, "reply payload could not be encoded as JSON");
                return 2;
            }
        } else if (lua_type(L, 4) == LUA_TSTRING) {
            size_t len = 0;
            const char* s = lua_tolstring(L, 4, &len);
            core::json::serialize_string(std::string_view(s ? s : "", len), payload);
        } else if (!encode_json(L, 4, payload)) {
            payload = "\"error\"";
        }
    }
    std::string err;
    const bool ok = svc->reply(handle, req_id, ok_flag, payload, &err);
    return lua_bind::push_mutation_status(L, ok, err);
}

int lua_webview_set_visible(lua_State* L) {
    auto* host = get_host(L);
    const std::string mod_id = caller_mod_id(L);
    if (!check_platform_ui_cap(L, host, mod_id, 1)) return 2;
    auto* svc = host->service<IWebViewPort>();
    const uint64_t handle = static_cast<uint64_t>(luaL_checkinteger(L, 1));
    const bool visible = lua_toboolean(L, 2) != 0;
    if (!svc || !can_control_handle(*svc, mod_id, handle)) {
        lua_pushboolean(L, 0);
        return 1;
    }
    lua_pushboolean(L, svc->set_visible(handle, visible) ? 1 : 0);
    return 1;
}

int lua_webview_reload(lua_State* L) {
    auto* host = get_host(L);
    const std::string mod_id = caller_mod_id(L);
    if (!check_platform_ui_cap(L, host, mod_id, 1)) return 2;
    auto* svc = host->service<IWebViewPort>();
    const uint64_t handle = static_cast<uint64_t>(luaL_checkinteger(L, 1));
    if (!svc || !can_control_handle(*svc, mod_id, handle)) {
        lua_pushboolean(L, 0);
        return 1;
    }
    lua_pushboolean(L, svc->reload(handle) ? 1 : 0);
    return 1;
}

int lua_webview_is_open(lua_State* L) {
    auto* host = get_host(L);
    auto* svc = host ? host->service<IWebViewPort>() : nullptr;
    const uint64_t handle = static_cast<uint64_t>(luaL_checkinteger(L, 1));
    lua_pushboolean(L, (svc && svc->is_open(handle)) ? 1 : 0);
    return 1;
}

int lua_webview_close_all(lua_State* L) {
    auto* host = get_host(L);
    const std::string mod_id = caller_mod_id(L);
    if (!check_platform_ui_cap(L, host, mod_id, 0)) return 2;
    auto* svc = host->service<IWebViewPort>();
    const char* reason = luaL_optstring(L, 1, "mod_closed");
    const size_t closed = svc ? svc->close_all_for_mod(mod_id, reason ? reason : "mod_closed") : 0u;
    lua_pushinteger(L, static_cast<lua_Integer>(closed));
    return 1;
}

#include "generated/idl_webview_lua_bind.generated.hpp"

namespace lua_bind {

void register_webview(ILuaBindingRegistrar& reg) {
    idl_register_webview(reg);
}

} // namespace lua_bind

} // namespace ark::runtime
