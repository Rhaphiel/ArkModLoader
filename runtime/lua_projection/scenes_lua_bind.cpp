#include "script_host/bindings/lua_bind_common.hpp"
#include "script_host/bindings/lua_bindings.hpp"
#include "script_host/lua_json_codec.hpp"

#include "gameplay_service/gameplay_port.hpp"
#include "host/vfs_cache_port.hpp"
#include "registry_service/registry_port.hpp"
#include "song_select_service/song_select_service.hpp"
#include "ui_service/scene_lifecycle_port.hpp"
#include "ui_service/tween_port.hpp"
#include "ui_service/ui_bridge_port.hpp"

#include <algorithm>
#include <string>
#include <string_view>

namespace ark::runtime {

using lua_bind::caller_mod_id;
using lua_bind::check_handle;
using lua_bind::get_host;
using lua_bind::scene_api_name;

namespace {

int push_sv(lua_State* L, std::string_view s) { lua_pushlstring(L, s.data(), s.size()); return 1; }
int push_i(lua_State* L, lua_Integer v)       { lua_pushinteger(L, v); return 1; }
int push_b(lua_State* L, bool v)              { lua_pushboolean(L, v ? 1 : 0); return 1; }
int fail_nil(lua_State* L, std::string_view m) { lua_pushnil(L); lua_pushlstring(L, m.data(), m.size()); return 2; }

std::string qualify_scene_type_id(const std::string& mod_id, const char* raw_id) {
    std::string id(raw_id);
    if (id.find(':') == std::string::npos && !mod_id.empty()) id = mod_id + ":" + id;
    return id;
}

ArkNodeHandle fallback_active_root(const LuaScriptHost* host, std::string_view role) {
    if (!host) return kInvalidNodeHandle;
    if (role == "GameScene") {
        auto* game = host->service<IGameplayPort>();
        return (game && game->is_active()) ? game->scene_handle() : kInvalidNodeHandle;
    }
    if (role == "SongSelect" || role == "PackSelect") {
        auto* ss = host->service<SongSelectService>();
        return (ss && ss->is_scene_active()) ? ss->get_layer_handle("root") : kInvalidNodeHandle;
    }
    if (role == "Results") {
        auto* ss = host->service<SongSelectService>();
        return (ss && ss->is_results_active()) ? ss->results_root_handle() : kInvalidNodeHandle;
    }
    return kInvalidNodeHandle;
}

bool is_scene_handle_alive_impl(const LuaScriptHost* host,
                                std::string_view role,
                                ArkNodeHandle bound_root) {
    if (!host || role.empty()) return false;
    auto* game = host->service<IGameplayPort>();
    auto* ss = host->service<SongSelectService>();
    auto* ui = host->service<IUiBridgePort>();

    if (bound_root == kInvalidNodeHandle) {
        if (host->scenes().has_primary_role(role)) return true;
        if (role == "GameScene" && game && game->is_active()) return true;
        if ((role == "SongSelect" || role == "PackSelect") && ss && ss->is_scene_active()) return true;
        if (role == "Results" && ss && ss->is_results_active()) return true;
        return false;
    }
    if (const auto* active_custom = host->scenes().find_active_custom(bound_root)) {
        return active_custom->alive && active_custom->type_id == role && (!ui || ui->is_valid(bound_root));
    }
    if (ui && !ui->is_valid(bound_root)) return false;
    if (role == "GameScene" && game && (!game->is_active() || game->scene_handle() != bound_root)) return false;
    if ((role == "SongSelect" || role == "PackSelect") && ss && ss->is_scene_active()) {
        const auto active_root = ss->get_layer_handle("root");
        if (active_root != kInvalidNodeHandle && active_root != bound_root) return false;
    }
    if (role == "Results" && ss && ss->is_results_active()) {
        const auto active_root = ss->results_root_handle();
        if (active_root != kInvalidNodeHandle && active_root != bound_root) return false;
    }
    if (host->scenes().has_primary_entry(role, bound_root)) return true;
    if (host->scenes().has_primary_role(role)) return false;
    return fallback_active_root(host, role) == bound_root;
}

bool is_bound_scene_alive(LuaScriptHost* host, std::string_view role, ArkNodeHandle bound_root) {
    return host && host->is_scene_handle_alive(role, bound_root);
}

void push_primary_scene_info(lua_State* L, std::string_view role, ArkNodeHandle root, bool valid) {
    lua_createtable(L, 0, 4);
    lua_bind::set_string_field(L, "name", role);
    lua_pushinteger(L, static_cast<lua_Integer>(root));
    lua_setfield(L, -2, "root");
    lua_pushboolean(L, valid ? 1 : 0);
    lua_setfield(L, -2, "valid");
    lua_pushboolean(L, 0);
    lua_setfield(L, -2, "custom");
}

int lua_custom_scene_readonly_write(lua_State* L) {
    return luaL_error(L, "assign to a custom scene object's property");
}

int lua_custom_scene_root_read(lua_State* L) {
    auto* host = get_host(L);
    const std::string_view name = lua_tostring(L, lua_upvalueindex(1));
    const auto bound_root = static_cast<ArkNodeHandle>(lua_tointeger(L, lua_upvalueindex(3)));
    const std::string_view key = luaL_checkstring(L, 2);

    if (key == "valid") return push_b(L, is_bound_scene_alive(host, name, bound_root));
    if (key == "custom") return push_b(L, true);
    if (key == "root" || key == "Root") {
        if (bound_root != kInvalidNodeHandle && is_bound_scene_alive(host, name, bound_root)) {
            return push_i(L, static_cast<lua_Integer>(bound_root));
        }
        lua_pushnil(L);
        return 1;
    }
    lua_pushvalue(L, 2);
    lua_rawget(L, lua_upvalueindex(2));
    return 1;
}

bool same_registry(lua_State* L, lua_State* main) {
    lua_rawgeti(L, LUA_REGISTRYINDEX, LUA_RIDX_MAINTHREAD);
    const bool same = lua_tothread(L, -1) == main;
    lua_pop(L, 1);
    return same;
}

int lua_custom_scene_object_read(lua_State* L) {
    auto* host = get_host(L);
    const auto bound_root = static_cast<ArkNodeHandle>(lua_tointeger(L, lua_upvalueindex(1)));
    const char* obj_name = lua_tostring(L, lua_upvalueindex(2));
    const std::string_view key = luaL_checkstring(L, 2);

    const auto* inst = (host && bound_root != kInvalidNodeHandle) ? host->scenes().find_active_custom(bound_root) : nullptr;
    const bool alive = inst && inst->alive && (!host->service<IUiBridgePort>() || host->service<IUiBridgePort>()->is_valid(bound_root));
    if (key == "valid") return push_b(L, alive);
    if (!alive || !obj_name || inst->objects_state_ref == LUA_NOREF) { lua_pushnil(L); return 1; }
    bool local = false;
    json::JsonVal copied;
    {
        LuaScriptHost::ScopedVm selected(*host, inst->owner_mod_id);
        local = same_registry(L, selected.state());
        if (!local) {
            auto read = [&](lua_State* owner) {
                lua_rawgeti(owner, LUA_REGISTRYINDEX, inst->objects_state_ref);
                lua_getfield(owner, -1, obj_name);
                if (!lua_istable(owner, -1)) return;
                lua_pushlstring(owner, key.data(), key.size());
                lua_rawget(owner, -2);
                std::string serialized;
                if (lua_bind::encode_json(owner, -1, serialized)) {
                    (void)json::MiniJsonParser(serialized).parse(copied);
                }
            };
            (void)lua_bind::protected_invoke(selected.state(), read);
        }
    }
    if (!local) {
        if (!lua_checkstack(L, lua_bind::kJsonDecodeStackSlots)) { lua_pushnil(L); return 1; }
        lua_bind::push_json(L, copied, true);
        return 1;
    }
    lua_rawgeti(L, LUA_REGISTRYINDEX, inst->objects_state_ref);
    lua_getfield(L, -1, obj_name);
    if (!lua_istable(L, -1)) { lua_pop(L, 2); lua_pushnil(L); return 1; }
    lua_pushvalue(L, 2);
    lua_rawget(L, -2);
    lua_replace(L, -3);
    lua_pop(L, 1);
    return 1;
}

int lua_custom_scene_object_write(lua_State* L) {
    auto* host = get_host(L);
    const auto bound_root = static_cast<ArkNodeHandle>(lua_tointeger(L, lua_upvalueindex(1)));
    const char* obj_name = lua_tostring(L, lua_upvalueindex(2));
    const char* key = luaL_checkstring(L, 2);
    if (std::string_view(key) == "valid") return luaL_error(L, "scene object property 'valid' is read-only");
    const auto* inst = (host && bound_root != kInvalidNodeHandle) ? host->scenes().find_active_custom(bound_root) : nullptr;
    const bool alive = inst && inst->alive && (!host->service<IUiBridgePort>() || host->service<IUiBridgePort>()->is_valid(bound_root));
    if (!alive || !obj_name) {
        return luaL_error(L, "stale scene handle: cannot write '%s' on retired custom scene (root=%I)",
                          key, static_cast<lua_Integer>(bound_root));
    }
    if (inst->objects_state_ref == LUA_NOREF) return luaL_error(L, "custom scene object '%s' state is unavailable", obj_name);
    bool local = false;
    bool written = false;
    {
        LuaScriptHost::ScopedVm selected(*host, inst->owner_mod_id);
        local = same_registry(L, selected.state());
        if (!local) {
            std::string serialized;
            json::JsonVal copied;
            if (lua_bind::encode_json(L, 3, serialized) && json::MiniJsonParser(serialized).parse(copied)) {
                auto write = [&](lua_State* owner) {
                    luaL_checkstack(owner, lua_bind::kJsonDecodeStackSlots, "scene property nesting");
                    lua_rawgeti(owner, LUA_REGISTRYINDEX, inst->objects_state_ref);
                    lua_getfield(owner, -1, obj_name);
                    if (!lua_istable(owner, -1)) return;
                    lua_pushstring(owner, key);
                    lua_bind::push_json(owner, copied, true);
                    lua_rawset(owner, -3);
                    written = true;
                };
                (void)lua_bind::protected_invoke(selected.state(), write);
            }
        }
    }
    if (!local) {
        if (written) return 0;
        return luaL_error(L, "scene property '%s' could not be transferred to its owner", key);
    }
    lua_rawgeti(L, LUA_REGISTRYINDEX, inst->objects_state_ref);
    lua_getfield(L, -1, obj_name);
    if (!lua_istable(L, -1)) { lua_pop(L, 2); return luaL_error(L, "custom scene object '%s' is undefined", obj_name); }
    lua_pushvalue(L, 2);
    lua_pushvalue(L, 3);
    lua_rawset(L, -3);
    lua_pop(L, 2);
    return 0;
}

void push_custom_scene_proxy_table_impl(LuaScriptHost* host, lua_State* L,
                                        std::string_view type_id, ArkNodeHandle root) {
    lua_newtable(L);
    const int properties = lua_gettop(L);
    lua_bind::set_string_field(L, "name", type_id);
    if (host) {
        if (const auto* spec = host->scenes().find_custom_type(type_id)) {
            for (const auto& obj_name : spec->object_names) {
                lua_newtable(L);
                lua_newtable(L);
                for (const auto& [mf, fn] : std::initializer_list<std::pair<const char*, lua_CFunction>>{
                         {"__index", lua_custom_scene_object_read}, {"__newindex", lua_custom_scene_object_write}}) {
                    lua_pushinteger(L, static_cast<lua_Integer>(root));
                    lua_pushlstring(L, obj_name.data(), obj_name.size());
                    lua_pushcclosure(L, fn, 2);
                    lua_setfield(L, -2, mf);
                }
                lua_pushstring(L, lua_bind::kReadOnlyProxyMetaTag);
                lua_setfield(L, -2, "__metatable");
                lua_setmetatable(L, -2);
                lua_setfield(L, -2, obj_name.c_str());
            }
        }
    }
    lua_newtable(L);
    lua_newtable(L);
    lua_pushlstring(L, type_id.data(), type_id.size());
    lua_pushvalue(L, properties);
    lua_pushinteger(L, static_cast<lua_Integer>(root));
    lua_pushcclosure(L, lua_custom_scene_root_read, 3);
    lua_setfield(L, -2, "__index");
    lua_pushcfunction(L, lua_custom_scene_readonly_write);
    lua_setfield(L, -2, "__newindex");
    lua_pushstring(L, lua_bind::kReadOnlyProxyMetaTag);
    lua_setfield(L, -2, "__metatable");
    lua_setmetatable(L, -2);
    lua_remove(L, properties);
}

bool close_custom_scene_internal_impl(LuaScriptHost* host, ArkNodeHandle root) {
    if (!host) return false;
    const auto* existing = host->scenes().find_active_custom(root);
    if (!existing) return false;
    const std::string owner = existing->owner_mod_id;
    LuaScriptHost::ScopedVm selected(*host, owner);
    const std::string type_id = existing->type_id;
    const bool was_pushed = existing->was_pushed;
    const int state_ref = existing->objects_state_ref;
    const bool was_alive = existing->alive;
    const auto* spec = host->scenes().find_custom_type(type_id);
    const int on_exit_ref = spec ? spec->on_exit_ref : LUA_NOREF;

    lua_State* L_ = selected.state();
    LuaScriptHost::ScopedModExecution exec(host, owner, "lua.custom_scene.on_exit");
    if (L_ && was_alive && on_exit_ref != LUA_NOREF) {
        lua_rawgeti(L_, LUA_REGISTRYINDEX, on_exit_ref);
        push_custom_scene_proxy_table_impl(host, L_, type_id, root);
        host->reset_watchdog();
        if (lua_pcall(L_, 1, 0, 0) != LUA_OK) {
            const char* err = lua_tostring(L_, -1);
            host->log(ARK_LOG_ERROR, "custom scene on_exit error (" + type_id + "): " + (err ? err : "error"));
            lua_pop(L_, 1);
        }
    }
    (void)host->scenes().take_active_custom(root);
    host->scenes().erase_primary_by_root(root);
    host->dispatch_scene_exit(type_id, root);
    if (L_ && state_ref != LUA_NOREF && state_ref != LUA_REFNIL) luaL_unref(L_, LUA_REGISTRYINDEX, state_ref);
    if (auto* scenes = host->service<ISceneLifecyclePort>()) {
        (void)scenes->dismiss_custom_scene(root, was_pushed);
    } else if (auto* ui = host->service<IUiBridgePort>()) {
        if (void* scene_ptr = ui->owner_scene_of(root)) {
            if (auto* fx = host->service<ITweenPort>()) fx->cancel_for_scene(scene_ptr);
            ui->cleanup_scene(scene_ptr, true);
        }
    }
    return true;
}

} // namespace

int lua_scenes_of(lua_State* L) {
    auto* host = get_host(L);
    const ArkNodeHandle root = check_handle(L, 1);
    if (!host || root == kInvalidNodeHandle) { lua_pushnil(L); return 1; }
    if (const auto* active_custom = host->scenes().find_active_custom(root)) {
        if (!is_bound_scene_alive(host, active_custom->type_id, root)) { lua_pushnil(L); return 1; }
        host->push_custom_scene_proxy(L, active_custom->type_id, root);
        return 1;
    }
    std::string role = host->scenes().latest_role_for_root(root).value_or(std::string{});
    for (const char* cand : {"GameScene", "SongSelect", "Results"}) {
        if (role.empty() && fallback_active_root(host, cand) == root) role = cand;
    }
    if (role.empty() || !is_bound_scene_alive(host, role, root)) { lua_pushnil(L); return 1; }
    push_primary_scene_info(L, role, root, true);
    return 1;
}

int lua_scenes_current(lua_State* L) {
    auto* host = get_host(L);
    if (!host) { lua_pushnil(L); return 1; }
    if (const auto top = host->scenes().top_primary_scene(); top && is_bound_scene_alive(host, top->first, top->second)) {
        if (host->scenes().is_active_custom(top->second)) host->push_custom_scene_proxy(L, top->first, top->second);
        else push_primary_scene_info(L, top->first, top->second, true);
        return 1;
    }
    if (const auto root = fallback_active_root(host, "GameScene");
        root != kInvalidNodeHandle && is_bound_scene_alive(host, "GameScene", root)) {
        push_primary_scene_info(L, "GameScene", root, true);
        return 1;
    }
    lua_pushnil(L);
    return 1;
}

int lua_scenes_list(lua_State* L) {
    auto* host = get_host(L);
    lua_newtable(L);
    if (!host) return 1;
    int idx = 1;
    for (const auto& [role, root] : host->scenes().snapshot_primary_scenes()) {
        lua_createtable(L, 0, 4);
        lua_bind::set_string_field(L, "name", role);
        lua_pushinteger(L, static_cast<lua_Integer>(root));                  lua_setfield(L, -2, "root");
        lua_pushboolean(L, is_bound_scene_alive(host, role, root) ? 1 : 0); lua_setfield(L, -2, "valid");
        lua_pushboolean(L, host->scenes().is_active_custom(root) ? 1 : 0);  lua_setfield(L, -2, "custom");
        lua_rawseti(L, -2, idx++);
    }
    return 1;
}

int lua_scenes_register_type(lua_State* L) {
    auto* host = get_host(L);
    const std::string& mod_id = caller_mod_id(L);
    const char* local_name = luaL_checkstring(L, 1);
    luaL_checktype(L, 2, LUA_TTABLE);
    if (!host || mod_id.empty()) return fail_nil(L, "active mod context required");
    std::string qual_err;
    const auto qualified = qualify_registry_id(mod_id, local_name, false, &qual_err);
    if (!qualified) return fail_nil(L, qual_err);
    if (host->scenes().has_custom_type(*qualified)) return fail_nil(L, "custom scene type already registered");

    LuaScriptHost::CustomSceneTypeSpec spec;
    spec.id = *qualified;
    spec.owner_mod_id = mod_id;
    spec.description = lua_bind::string_field(L, 2, "description");

    lua_getfield(L, 2, "objects");
    if (lua_istable(L, -1)) {
        lua_pushnil(L);
        while (lua_next(L, -2) != 0) {
            if (lua_type(L, -2) == LUA_TSTRING && lua_istable(L, -1)) {
                const std::string_view obj_name = lua_tostring(L, -2);
                if (!obj_name.empty() && obj_name != "name" && obj_name != "Name" &&
                    obj_name != "root" && obj_name != "Root" && obj_name != "valid" && obj_name != "custom") {
                    spec.object_names.emplace_back(obj_name);
                }
            }
            lua_pop(L, 1);
        }
        std::sort(spec.object_names.begin(), spec.object_names.end());
        spec.objects_defaults_ref = luaL_ref(L, LUA_REGISTRYINDEX);
    } else {
        lua_pop(L, 1);
    }

    auto capture_fn = [&](const char* field, int& out_ref) {
        lua_getfield(L, 2, field);
        if (lua_isfunction(L, -1)) out_ref = luaL_ref(L, LUA_REGISTRYINDEX);
        else lua_pop(L, 1);
    };
    capture_fn("on_create", spec.on_create_ref);
    capture_fn("on_enter", spec.on_enter_ref);
    capture_fn("on_exit", spec.on_exit_ref);
    capture_fn("on_update", spec.on_update_ref);

    if (auto* reg = host->service<IRegistryPort>()) {
        TypeDescriptor td;
        td.description = spec.description.empty() ? ("Mod-owned scene " + spec.id) : spec.description;
        td.access_tier = AccessTier::Standard;
        std::string obj_csv;
        for (size_t i = 0; i < spec.object_names.size(); ++i) {
            if (i > 0) obj_csv.push_back(',');
            obj_csv.append(spec.object_names[i]);
        }
        td.attributes["objects"] = std::move(obj_csv);
        std::string reg_err;
        if (!reg->register_descriptor(spec.owner_mod_id, "scene", spec.id, std::move(td), &reg_err)) {
            host->release_custom_scene_type_refs(spec);
            return fail_nil(L, reg_err);
        }
    }
    (void)host->scenes().register_custom_type(std::move(spec));
    return push_sv(L, *qualified);
}

int lua_scenes_unregister_type(lua_State* L) {
    auto* host = get_host(L);
    const std::string& mod_id = caller_mod_id(L);
    const char* raw_id = luaL_checkstring(L, 1);
    if (!host || mod_id.empty()) return push_b(L, false);
    const std::string id = qualify_scene_type_id(mod_id, raw_id);
    const auto* spec = host->scenes().find_custom_type(id);
    if (!spec || spec->owner_mod_id != mod_id) return push_b(L, false);
    for (const auto root : host->scenes().active_custom_roots_for_type(id)) host->close_custom_scene(root);
    (void)host->scenes().unregister_custom_type(host->vm_state(), id, mod_id);
    if (auto* reg = host->service<IRegistryPort>()) reg->unregister_descriptor("scene", id, mod_id);
    return push_b(L, true);
}

int lua_scenes_list_types(lua_State* L) {
    auto* host = get_host(L);
    lua_newtable(L);
    if (!host) return 1;
    int idx = 1;
    for (const auto& id : host->scenes().list_custom_type_ids_sorted()) {
        const auto* spec = host->scenes().find_custom_type(id);
        if (!spec) continue;
        lua_createtable(L, 0, 4);
        lua_bind::set_string_field(L, "id", spec->id);
        lua_bind::set_string_field(L, "owner_mod_id", spec->owner_mod_id);
        lua_bind::set_string_field(L, "description", spec->description);
        lua_createtable(L, static_cast<int>(spec->object_names.size()), 0);
        for (size_t i = 0; i < spec->object_names.size(); ++i) {
            lua_pushlstring(L, spec->object_names[i].data(), spec->object_names[i].size());
            lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
        }
        lua_setfield(L, -2, "objects");
        lua_rawseti(L, -2, idx++);
    }
    return 1;
}

int lua_scenes_open(lua_State* L) {
    auto* host = get_host(L);
    const char* raw_id = luaL_checkstring(L, 1);
    const bool has_params = !lua_isnoneornil(L, 2);
    const bool push_mode = std::string_view(luaL_optstring(L, 3, "push")) != "replace";
    if (!host) return fail_nil(L, "LuaScriptHost unavailable");
    const std::string id = qualify_scene_type_id(caller_mod_id(L), raw_id);
    const auto* spec = host->scenes().find_custom_type(id);
    if (!spec) return fail_nil(L, "unknown custom scene type");

    const std::string type_id = spec->id;
    const std::string owner_mod_id = spec->owner_mod_id;
    const auto object_names = spec->object_names;
    const int defaults_ref = spec->objects_defaults_ref;
    const int on_create_ref = spec->on_create_ref;
    const int on_enter_ref = spec->on_enter_ref;

    json::JsonVal params;
    if (owner_mod_id != caller_mod_id(L) && has_params) {
        std::string serialized;
        if (!lua_bind::encode_json(L, 2, serialized) || !json::MiniJsonParser(serialized).parse(params)) {
            return fail_nil(L, "cross-mod custom scene parameters must be serializable");
        }
    }

    if (!push_mode) {
        if (const auto top = host->scenes().top_primary_scene(); top && host->scenes().is_active_custom(top->second)) {
            host->close_custom_scene(top->second);
        }
    }

    ArkNodeHandle root = kInvalidNodeHandle;
    if (auto* scenes = host->service<ISceneLifecyclePort>()) {
        root = scenes->create_and_present_custom_scene(type_id, push_mode);
    } else if (auto* ui = host->service<IUiBridgePort>()) {
        const uint64_t seq = host->scenes().allocate_custom_scene_seq();
        root = ui->register_scene_root(reinterpret_cast<void*>(static_cast<uintptr_t>(0x4B540000ull + (seq << 8))), type_id);
    } else {
        root = 0x50000000ull + host->scenes().allocate_custom_scene_seq();
    }
    if (root == kInvalidNodeHandle) return fail_nil(L, "failed to create custom scene instance");

    auto initialize = [&](lua_State* L, const json::JsonVal* serialized_params) {
        lua_newtable(L);
        const int state_tbl = lua_gettop(L);
        if (defaults_ref != LUA_NOREF) {
            lua_rawgeti(L, LUA_REGISTRYINDEX, defaults_ref);
            const int def_tbl = lua_gettop(L);
            for (const auto& obj_name : object_names) {
                lua_newtable(L);
                const int dst_obj = lua_gettop(L);
                lua_getfield(L, def_tbl, obj_name.c_str());
                if (lua_istable(L, -1)) {
                    lua_pushnil(L);
                    while (lua_next(L, -2) != 0) {
                        lua_pushvalue(L, -2);
                        lua_insert(L, -2);
                        lua_rawset(L, dst_obj);
                    }
                }
                lua_pop(L, 1);
                lua_setfield(L, state_tbl, obj_name.c_str());
            }
            lua_pop(L, 1);
        } else {
            for (const auto& obj_name : object_names) { lua_newtable(L); lua_setfield(L, state_tbl, obj_name.c_str()); }
        }
        const int objects_state_ref = luaL_ref(L, LUA_REGISTRYINDEX);

        host->scenes().register_active_custom(LuaScriptHost::ActiveCustomScene{
            root, type_id, owner_mod_id, push_mode, true, objects_state_ref});
        host->scenes().push_primary_scene(type_id, root);

        auto invoke_lifecycle = [&](int fn_ref, const char* stage) {
            if (fn_ref == LUA_NOREF || !host->scenes().is_active_custom(root)) return;
            lua_rawgeti(L, LUA_REGISTRYINDEX, fn_ref);
            host->push_custom_scene_proxy(L, type_id, root);
            if (has_params) {
                if (serialized_params) lua_bind::push_json(L, *serialized_params, true);
                else lua_pushvalue(L, 2);
            } else lua_pushnil(L);
            host->reset_watchdog();
            if (lua_pcall(L, 2, 0, 0) != LUA_OK) {
                const char* err = lua_tostring(L, -1);
                host->log(ARK_LOG_ERROR, std::string("custom scene ") + stage + " error (" + type_id + "): " + (err ? err : "error"));
                lua_pop(L, 1);
            }
        };
        invoke_lifecycle(on_create_ref, "on_create");
        host->dispatch_scene_init(type_id, root);
        invoke_lifecycle(on_enter_ref, "on_enter");
        host->dispatch_scene_enter(type_id, root);

    };
    if (owner_mod_id == caller_mod_id(L)) {
        initialize(L, nullptr);
    } else {
        bool initialized = false;
        {
            LuaScriptHost::ScopedVm selected(*host, owner_mod_id);
            LuaScriptHost::ScopedModExecution exec(host, owner_mod_id, "lua.custom_scene.open");
            auto open = [&](lua_State* owner) {
                luaL_checkstack(owner, lua_bind::kJsonDecodeStackSlots, "scene parameters nesting");
                initialize(owner, &params);
            };
            initialized = lua_bind::protected_invoke(selected.state(), open);
            if (!initialized) exec.mark_error();
        }
        if (!initialized) {
            if (host->scenes().is_active_custom(root)) (void)host->close_custom_scene(root);
            else if (auto* scenes = host->service<ISceneLifecyclePort>()) (void)scenes->dismiss_custom_scene(root, push_mode);
            return fail_nil(L, "could not initialize scene in its owner's Lua VM");
        }
    }
    host->push_custom_scene_proxy(L, type_id, root);
    return 1;
}

int lua_scenes_close(lua_State* L) {
    auto* host = get_host(L);
    if (!host) return push_b(L, false);
    ArkNodeHandle target_root = kInvalidNodeHandle;
    if (!lua_isnoneornil(L, 1)) {
        if (lua_istable(L, 1)) {
            lua_getfield(L, 1, "root");
            if (lua_isinteger(L, -1)) target_root = static_cast<ArkNodeHandle>(lua_tointeger(L, -1));
            lua_pop(L, 1);
        } else {
            target_root = check_handle(L, 1);
        }
    } else {
        target_root = host->scenes().latest_active_custom_root().value_or(kInvalidNodeHandle);
    }
    return push_b(L, target_root != kInvalidNodeHandle && host->close_custom_scene(target_root));
}

int lua_scenes_purge_caches(lua_State* L) {
    auto* host = get_host(L);
    if (!host) return push_b(L, false);
    bool any = false;
    if (auto* vfs_cache = host->service<IVfsCachePort>()) {
        vfs_cache->purge_cache();
        any = true;
    }
    if (auto* scenes = host->service<ISceneLifecyclePort>()) {
        if (scenes->purge_texture_cache()) any = true;
    }
    return push_b(L, any);
}

int lua_scenes_return_to_start(lua_State* L) {
    auto* host = get_host(L);
    if (!host) return push_b(L, false);
    auto* scenes = host->service<ISceneLifecyclePort>();
    if (!scenes || !scenes->can_return_to_start_scene()) {
        return push_b(L, false);
    }
    while (const auto active_root = host->scenes().latest_active_custom_root()) {
        if (!host->close_custom_scene(*active_root)) break;
    }
    const bool purge = lua_isnoneornil(L, 1) ? true : (lua_toboolean(L, 1) != 0);
    if (purge) {
        if (auto* vfs_cache = host->service<IVfsCachePort>()) {
            vfs_cache->purge_cache();
        }
        (void)scenes->purge_texture_cache();
    }
    return push_b(L, scenes->return_to_start_scene());
}

#include "generated/idl_scenes_lua_bind.generated.hpp"

namespace lua_bind {

void register_scenes(ILuaBindingRegistrar& reg) {
    idl_register_scenes(reg);
    if (auto* host = dynamic_cast<LuaScriptHost*>(&reg)) {
        host->set_scene_hooks(&scene_api_name, &push_custom_scene_proxy_table_impl,
                              &close_custom_scene_internal_impl, &is_scene_handle_alive_impl);
    }
}

} // namespace lua_bind

} // namespace ark::runtime
