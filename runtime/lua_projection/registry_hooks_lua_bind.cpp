#include "script_host/bindings/lua_bind_common.hpp"
#include "script_host/bindings/lua_bindings.hpp"
#include "script_host/lua_json_codec.hpp"

#include "hook_service/hook_arbitration_service.hpp"
#include "host/net_transport.hpp"
#include "registry_service/registry_service.hpp"

#include <optional>
#include <string>
#include <string_view>

namespace ark::runtime {

using lua_bind::caller_mod_id;
using lua_bind::get_host;
using lua_bind::retain_lua_ref;
using lua_bind::set_string_field;

inline void encode_host_profile_base(lua_State* L, const HostProfile& value);
inline void encode_capability_status(lua_State* L, const CapabilityStatus& value);
inline void encode_module_capability(lua_State* L, const ModuleCapabilityStatus& value);

int lua_registry_host_profile(lua_State* L) {
    auto* host = get_host(L);
    HostProfile p{};
    if (host && host->service<RegistryService>()) {
        p = host->service<RegistryService>()->host_profile();
    } else if (host) {
        p.build_id = host->build_id();
        p.loader_version = host->loader_version();
        p.sandbox_mode = host->sandbox_mode();
    }
    encode_host_profile_base(L, p);
    lua_createtable(L, 0, static_cast<int>(p.module_capabilities.size()));
    for (const auto& mc : p.module_capabilities) {
        encode_module_capability(L, mc);
        lua_createtable(L, 0, static_cast<int>(mc.capability_statuses.size()));
        for (const auto& cs : mc.capability_statuses) {
            encode_capability_status(L, cs);
            lua_setfield(L, -2, cs.capability.c_str());
        }
        lua_setfield(L, -2, "capability_statuses");
        lua_setfield(L, -2, mc.module_id.c_str());
    }
    lua_setfield(L, -2, "module_capabilities");
    lua_createtable(L, 0, static_cast<int>(p.capability_statuses.size()));
    for (const auto& cs : p.capability_statuses) {
        encode_capability_status(L, cs);
        lua_setfield(L, -2, cs.capability.c_str());
    }
    lua_setfield(L, -2, "capability_statuses");
    return 1;
}

namespace {

struct LuaHookStackPayload {
    lua_State* L = nullptr;
    int value_index = 0;
};

enum class StackHook { Observe, Modify, Replace };

bool invoke_stack_hook(LuaScriptHost& host, lua_State* vm, int ref, const LuaHookStackPayload& payload,
                       StackHook operation) {
    lua_rawgeti(payload.L, LUA_REGISTRYINDEX, LUA_RIDX_MAINTHREAD);
    const bool same_registry = lua_tothread(payload.L, -1) == vm;
    lua_pop(payload.L, 1);
    const bool returns_value = operation != StackHook::Observe;
    host.reset_watchdog();
    if (same_registry) {
        lua_rawgeti(payload.L, LUA_REGISTRYINDEX, ref);
        lua_pushvalue(payload.L, payload.value_index);
        if (lua_pcall(payload.L, 1, returns_value ? 1 : 0, 0) != LUA_OK) {
            const char* message = lua_tostring(payload.L, -1);
            host.log(ARK_LOG_ERROR, message ? message : "Lua hook failed");
            lua_pop(payload.L, 1);
            return false;
        }
        if (returns_value) {
            if (operation == StackHook::Replace || !lua_isnil(payload.L, -1)) lua_replace(payload.L, payload.value_index);
            else lua_pop(payload.L, 1);
        }
        return true;
    }

    std::string encoded;
    json::JsonVal value;
    if (!lua_bind::encode_json(payload.L, payload.value_index, encoded) ||
        !json::MiniJsonParser(encoded).parse(value) || !lua_checkstack(vm, 2)) return false;

    struct Call {
        const json::JsonVal& arg;
        int ref;
        StackHook operation;
    } call{value, ref, operation};
    lua_pushcfunction(vm, [](lua_State* state) {
        const auto& call = *static_cast<const Call*>(lua_touserdata(state, 1));
        luaL_checkstack(state, lua_bind::kJsonDecodeStackSlots, "hook payload nesting");
        lua_bind::push_json(state, call.arg, true);
        lua_rawgeti(state, LUA_REGISTRYINDEX, call.ref);
        lua_pushvalue(state, -2);
        const bool returns_value = call.operation != StackHook::Observe;
        lua_call(state, 1, returns_value ? 1 : 0);
        if (call.operation == StackHook::Modify && lua_isnil(state, -1)) lua_pop(state, 1);
        return returns_value ? 1 : 0;
    });
    lua_pushlightuserdata(vm, &call);
    if (lua_pcall(vm, 1, returns_value ? 1 : 0, 0) != LUA_OK) {
        const char* message = lua_tostring(vm, -1);
        host.log(ARK_LOG_ERROR, message ? message : "Lua hook failed");
        lua_pop(vm, 1);
        return false;
    }
    if (!returns_value) return true;
    encoded.clear();
    const bool converted = lua_bind::encode_json(vm, -1, encoded) && json::MiniJsonParser(encoded).parse(value);
    lua_pop(vm, 1);
    if (!converted || !lua_checkstack(payload.L, lua_bind::kJsonDecodeStackSlots)) return false;
    lua_bind::push_json(payload.L, value, true);
    lua_replace(payload.L, payload.value_index);
    return true;
}

} // namespace

int lua_hooks_observe(lua_State* L) {
    auto* host = get_host(L);
    const char* point_id = luaL_checkstring(L, 1);
    luaL_checktype(L, 2, LUA_TFUNCTION);
    const int32_t prio = static_cast<int32_t>(luaL_optinteger(L, 3, 0));
    if (!host || !host->service<HookArbitrationService>()) {
        lua_pushnil(L);
        lua_pushliteral(L, "HookArbitrationService unavailable");
        return 2;
    }
    auto ref = retain_lua_ref(L, host, 2);
    const std::string mod_id = caller_mod_id(L);
    std::string err;
    const HookHandle handle = host->service<HookArbitrationService>()->add_observer(
        point_id, mod_id, prio,
        [host, ref, mod_id](const HookPayload& payload) {
            if (ref->vm_token.expired()) return;
            std::lock_guard lock(host->vm_mutex());
            LuaScriptHost::ScopedVm selected(*host, ref->vm_token.lock());
            if (!selected.state()) return;
            LuaScriptHost::ScopedModExecution exec(host, mod_id, "lua.hooks.observe", false);
            lua_State* vm = host->vm_state();
            if (payload.type_tag == "lua_stack" && payload.data) {
                const auto* lp = static_cast<const LuaHookStackPayload*>(payload.data);
                if (!invoke_stack_hook(*host, vm, ref->ref, *lp, StackHook::Observe)) exec.mark_error();
                return;
            }
            lua_rawgeti(vm, LUA_REGISTRYINDEX, ref->ref);
            if (const auto adapter = host->find_hook_payload(payload.type_tag);
                       payload.data && adapter && adapter->push) {
                adapter->push(vm, payload.data);
            } else {
                lua_pushnil(vm);
            }
            host->reset_watchdog();
            if (lua_pcall(vm, 1, 0, 0) != LUA_OK) {
                exec.mark_error();
                const char* emsg = lua_tostring(vm, -1);
                host->log(ARK_LOG_ERROR, std::string("ark.hooks observer error: ") + (emsg ? emsg : ""));
                lua_pop(vm, 1);
            }
        },
        &err);
    if (handle == kInvalidHookHandle) {
        lua_pushnil(L);
        lua_pushlstring(L, err.data(), err.size());
        return 2;
    }
    lua_pushinteger(L, static_cast<lua_Integer>(handle));
    return 1;
}

int lua_hooks_modify(lua_State* L) {
    auto* host = get_host(L);
    const char* point_id = luaL_checkstring(L, 1);
    luaL_checktype(L, 2, LUA_TFUNCTION);
    const int32_t prio = static_cast<int32_t>(luaL_optinteger(L, 3, 0));
    if (!host || !host->service<HookArbitrationService>()) {
        lua_pushnil(L);
        lua_pushliteral(L, "HookArbitrationService unavailable");
        return 2;
    }
    auto ref = retain_lua_ref(L, host, 2);
    const std::string mod_id = caller_mod_id(L);
    std::string err;
    const HookHandle handle = host->service<HookArbitrationService>()->add_modifier(
        point_id, mod_id, prio,
        [host, ref, mod_id](HookPayload& payload) {
            if (ref->vm_token.expired()) return;
            std::lock_guard lock(host->vm_mutex());
            LuaScriptHost::ScopedVm selected(*host, ref->vm_token.lock());
            if (!selected.state()) return;
            LuaScriptHost::ScopedModExecution exec(host, mod_id, "lua.hooks.modify", false);
            lua_State* vm = host->vm_state();
            if (payload.type_tag == "lua_stack" && payload.data) {
                const auto* lp = static_cast<const LuaHookStackPayload*>(payload.data);
                if (!invoke_stack_hook(*host, vm, ref->ref, *lp, StackHook::Modify)) exec.mark_error();
            } else if (const auto adapter = host->find_hook_payload(payload.type_tag);
                       payload.data && adapter && adapter->modify) {
                adapter->modify(host, ref->ref, payload.data);
            }
        },
        &err);
    if (handle == kInvalidHookHandle) {
        lua_pushnil(L);
        lua_pushlstring(L, err.data(), err.size());
        return 2;
    }
    lua_pushinteger(L, static_cast<lua_Integer>(handle));
    return 1;
}

int lua_hooks_claim_replace(lua_State* L) {
    auto* host = get_host(L);
    const char* point_id = luaL_checkstring(L, 1);
    luaL_checktype(L, 2, LUA_TFUNCTION);

    ClaimOptions opts;
    std::shared_ptr<lua_bind::LuaRefGuard> release_ref;
    if (lua_istable(L, 3)) {
        opts.priority = lua_bind::int_field(L, 3, "priority", opts.priority);
        if (lua_bind::string_field(L, 3, "conflict") == "priority") opts.conflict_policy = HookConflictPolicy::Priority;
        opts.reason = lua_bind::string_field(L, 3, "reason");
        lua_getfield(L, 3, "on_release");
        if (lua_isfunction(L, -1) && host) {
            release_ref = std::make_shared<lua_bind::LuaRefGuard>(host, host->vm_token(), luaL_ref(L, LUA_REGISTRYINDEX));
        } else {
            lua_pop(L, 1);
        }
    }

    if (!host || !host->service<HookArbitrationService>()) {
        lua_createtable(L, 0, 2);
        lua_pushboolean(L, 0); lua_setfield(L, -2, "ok");
        lua_pushliteral(L, "HookArbitrationService unavailable"); lua_setfield(L, -2, "reason");
        return 1;
    }

    auto fn_ref = retain_lua_ref(L, host, 2);
    const std::string mod_id = caller_mod_id(L);
    HookReleaseFn on_release_cb;
    if (release_ref) {
        on_release_cb = [host, release_ref, mod_id](std::string_view reason) {
            if (release_ref->vm_token.expired()) return;
            std::lock_guard lock(host->vm_mutex());
            LuaScriptHost::ScopedVm selected(*host, release_ref->vm_token.lock());
            if (!selected.state()) return;
            LuaScriptHost::ScopedModExecution exec(host, mod_id, "lua.hooks.on_release", false);
            lua_State* vm = host->vm_state();
            lua_rawgeti(vm, LUA_REGISTRYINDEX, release_ref->ref);
            lua_pushlstring(vm, reason.data(), reason.size());
            host->reset_watchdog();
            if (lua_pcall(vm, 1, 0, 0) != LUA_OK) {
                exec.mark_error();
                const char* emsg = lua_tostring(vm, -1);
                host->log(ARK_LOG_ERROR, std::string("ark.hooks on_release error: ") + (emsg ? emsg : ""));
                lua_pop(vm, 1);
            }
        };
    }

    const auto res = host->service<HookArbitrationService>()->claim_replace(
        point_id, mod_id, std::move(opts),
        [host, fn_ref, mod_id](HookPayload& payload) -> bool {
            if (fn_ref->vm_token.expired()) return false;
            std::lock_guard lock(host->vm_mutex());
            LuaScriptHost::ScopedVm selected(*host, fn_ref->vm_token.lock());
            if (!selected.state()) return false;
            LuaScriptHost::ScopedModExecution exec(host, mod_id, "lua.hooks.replace", false);
            lua_State* vm = host->vm_state();
            if (payload.type_tag == "lua_stack" && payload.data) {
                const auto* lp = static_cast<const LuaHookStackPayload*>(payload.data);
                const bool invoked = invoke_stack_hook(*host, vm, fn_ref->ref, *lp, StackHook::Replace);
                if (!invoked) exec.mark_error();
                return invoked;
            }
            const auto adapter = host->find_hook_payload(payload.type_tag);
            return payload.data && adapter && adapter->replace && adapter->replace(host, fn_ref->ref, payload.data);
        },
        std::move(on_release_cb));

    lua_createtable(L, 0, 5);
    lua_pushboolean(L, res.ok ? 1 : 0); lua_setfield(L, -2, "ok");
    lua_pushinteger(L, static_cast<lua_Integer>(res.handle)); lua_setfield(L, -2, "handle");
    set_string_field(L, "active_owner", res.active_owner);
    set_string_field(L, "superseded_owner", res.superseded_owner);
    set_string_field(L, "reason", res.reason);
    return 1;
}

int lua_hooks_dispatch_observers(lua_State* L) {
    auto* host = get_host(L);
    const char* point_id = luaL_checkstring(L, 1);
    if (!host || !host->service<HookArbitrationService>()) {
        lua_pushinteger(L, 0);
        return 1;
    }
    if (lua_gettop(L) < 2) lua_pushnil(L);
    LuaHookStackPayload lp{L, 2};
    HookPayload payload{"lua_stack", &lp};
    lua_pushinteger(L, static_cast<lua_Integer>(host->service<HookArbitrationService>()->dispatch_observers(point_id, payload)));
    return 1;
}

int lua_hooks_run_modifiers(lua_State* L) {
    auto* host = get_host(L);
    const char* point_id = luaL_checkstring(L, 1);
    if (lua_gettop(L) < 2) lua_pushnil(L);
    size_t count = 0;
    if (host && host->service<HookArbitrationService>()) {
        LuaHookStackPayload lp{L, 2};
        HookPayload payload{"lua_stack", &lp};
        count = host->service<HookArbitrationService>()->run_modifiers(point_id, payload);
    }
    lua_pushvalue(L, 2);
    lua_pushinteger(L, static_cast<lua_Integer>(count));
    return 2;
}

int lua_hooks_invoke_replacement(lua_State* L) {
    auto* host = get_host(L);
    const char* point_id = luaL_checkstring(L, 1);
    if (lua_gettop(L) < 2) lua_pushnil(L);
    bool handled = false;
    if (host && host->service<HookArbitrationService>()) {
        LuaHookStackPayload lp{L, 2};
        HookPayload payload{"lua_stack", &lp};
        handled = host->service<HookArbitrationService>()->invoke_replacement(point_id, payload);
    }
    lua_pushboolean(L, handled ? 1 : 0);
    lua_pushvalue(L, 2);
    return 2;
}

int lua_registry_api_metadata(lua_State* L) {
    auto* host = get_host(L);
    const char* ns_filter = luaL_optstring(L, 1, "");
    const char* stab_filter_raw = luaL_optstring(L, 2, "");
    std::optional<LuaApiStability> stab_filter;
    if (stab_filter_raw && stab_filter_raw[0] != '\0') {
        stab_filter = parse_lua_api_stability(stab_filter_raw);
        if (!stab_filter) {
            lua_pushnil(L);
            lua_pushliteral(L, "invalid stability filter (expected 'stable', 'experimental', or 'deprecated')");
            return 2;
        }
    }
    lua_newtable(L);
    if (!host) return 1;
    const auto entries = host->list_bindings(ns_filter ? std::string_view(ns_filter) : std::string_view{});
    lua_Integer out_idx = 1;
    for (const auto& e : entries) {
        if (stab_filter && e.stability != *stab_filter) continue;
        lua_createtable(L, 0, 10);
        set_string_field(L, "namespace", e.namespace_path);
        set_string_field(L, "name", e.name);
        const std::string full = e.namespace_path.empty() ? ("ark." + e.name) : ("ark." + e.namespace_path + "." + e.name);
        set_string_field(L, "full_name", full);
        lua_pushinteger(L, static_cast<lua_Integer>(e.required_capability)); lua_setfield(L, -2, "capability");
        lua_pushstring(L, lua_access_tier_name(e.tier));       lua_setfield(L, -2, "tier");
        lua_pushstring(L, lua_thread_affinity_name(e.thread)); lua_setfield(L, -2, "thread");
        lua_pushstring(L, lua_api_stability_name(e.stability)); lua_setfield(L, -2, "stability");
        set_string_field(L, "signature", e.signature);
        set_string_field(L, "since", e.since);
        set_string_field(L, "doc", e.doc);
        lua_rawseti(L, -2, out_idx++);
    }
    return 1;
}

#include "generated/idl_registry_hooks_lua_bind.generated.hpp"

namespace lua_bind {

void register_registry(ILuaBindingRegistrar& reg) {
    idl_register_registry(reg);
    if (auto* host = dynamic_cast<LuaScriptHost*>(&reg)) {
        host->set_descriptor_unregistrar([host](std::string_view kind, std::string_view id, std::string_view owner) {
            if (auto* rs = host->service<RegistryService>()) rs->unregister_descriptor(kind, id, owner);
        });
    }
}

void register_hooks(ILuaBindingRegistrar& reg) {
    idl_register_hooks(reg);
}

} // namespace lua_bind

} // namespace ark::runtime
