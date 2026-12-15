#include "script_host/native_lua_bridge_adapter.hpp"

#include "script_host/bindings/lua_bind_common.hpp"
#include "script_host/lua_script_host.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <deque>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "ark/core/crash_breadcrumb.hpp"

struct ArkLuaCallContext {
    lua_State* L = nullptr;
    ark::runtime::LuaScriptHost* host = nullptr;
    std::string caller_mod_id;
    int table_arena_idx = 0;   /* Lua table: integer handle -> Lua table */
    int cb_arena_idx = 0;      /* Lua table: integer handle -> transient Lua function */
    int results_idx = 0;       /* Lua table: 1..result_count -> pushed results */
    uint64_t next_table_handle = 1;
    uint64_t next_cb_handle = 1;
    size_t result_count = 0;
    std::deque<std::string> pinned_strings;
    std::string error_message;
};

namespace ark::runtime {

namespace {

constexpr uint32_t kMaxNativeBridgeResults = 32;
constexpr uint32_t kMaxNativeBridgeTables = 16384;

bool is_valid_namespace_path(std::string_view path) noexcept {
    if (path.empty() || path.size() > 128) return false;
    if (path.front() == '.' || path.back() == '.') return false;
    bool prev_dot = false;
    for (unsigned char c : path) {
        if (c == '.') {
            if (prev_dot) return false;
            prev_dot = true;
            continue;
        }
        prev_dot = false;
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                        (c >= '0' && c <= '9') || c == '_' || c == '-';
        if (!ok) return false;
    }
    return true;
}

bool is_valid_lua_ident(std::string_view name) noexcept {
    if (name.empty() || name.size() > 96) return false;
    const unsigned char first = static_cast<unsigned char>(name.front());
    if (!((first >= 'a' && first <= 'z') || (first >= 'A' && first <= 'Z') || first == '_')) {
        return false;
    }
    for (unsigned char c : name) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                        (c >= '0' && c <= '9') || c == '_';
        if (!ok) return false;
    }
    return true;
}

std::string_view first_namespace_segment(std::string_view path) noexcept {
    const size_t dot = path.find('.');
    return dot == std::string_view::npos ? path : path.substr(0, dot);
}

bool is_reserved_core_namespace(std::string_view top_segment) noexcept {
    static constexpr std::array<std::string_view, 9> kReserved = {
        "", "events", "json", "dispatch", "vfs", "manager", "registry", "hooks", "scenes",
    };
    return std::ranges::find(kReserved, top_segment) != kReserved.end();
}

ArkValue lua_stack_to_ark_value(ArkLuaCallContext& call, int idx) {
    ArkValue out{};
    out.type = ARK_VAL_NIL;
    lua_State* L = call.L;
    if (!L) return out;
    const int abs_idx = lua_absindex(L, idx);
    switch (lua_type(L, abs_idx)) {
        case LUA_TNIL:
        case LUA_TNONE:
            out.type = ARK_VAL_NIL;
            break;
        case LUA_TBOOLEAN:
            out.type = ARK_VAL_BOOL;
            out.bool_val = (lua_toboolean(L, abs_idx) != 0);
            break;
        case LUA_TNUMBER:
            if (lua_isinteger(L, abs_idx)) {
                out.type = ARK_VAL_INT;
                out.int_val = static_cast<int64_t>(lua_tointeger(L, abs_idx));
                out.num_val = static_cast<double>(out.int_val);
            } else {
                out.type = ARK_VAL_NUMBER;
                out.num_val = static_cast<double>(lua_tonumber(L, abs_idx));
                // INT64_MAX rounds to 2^63 as a double. Keep the upper bound exclusive.
                if (out.num_val >= -0x1p63 && out.num_val < 0x1p63) {
                    out.int_val = static_cast<int64_t>(out.num_val);
                }
            }
            break;
        case LUA_TSTRING: {
            size_t len = 0;
            const char* ptr = lua_tolstring(L, abs_idx, &len);
            call.pinned_strings.emplace_back(ptr ? ptr : "", len);
            const std::string& pinned = call.pinned_strings.back();
            out.type = ARK_VAL_STRING;
            out.str_val = ArkStringView{pinned.c_str(), pinned.size()};
            break;
        }
        case LUA_TTABLE: {
            if (call.next_table_handle <= kMaxNativeBridgeTables) {
                const ArkLuaTableHandle h = call.next_table_handle++;
                lua_pushvalue(L, abs_idx);
                lua_rawseti(L, call.table_arena_idx, static_cast<lua_Integer>(h));
                out.type = ARK_VAL_TABLE;
                out.table_handle = h;
            }
            break;
        }
        case LUA_TFUNCTION: {
            const ArkLuaCallbackRef ref = call.next_cb_handle++;
            lua_pushvalue(L, abs_idx);
            lua_rawseti(L, call.cb_arena_idx, static_cast<lua_Integer>(ref));
            out.type = ARK_VAL_CALLBACK;
            out.callback_ref = ref;
            break;
        }
        default:
            out.type = ARK_VAL_NIL;
            break;
    }
    return out;
}

bool push_ark_value_to_lua(ArkLuaCallContext& call, const ArkValue& val) {
    lua_State* L = call.L;
    if (!L) return false;
    switch (val.type) {
        case ARK_VAL_NIL:
            lua_pushnil(L);
            return true;
        case ARK_VAL_BOOL:
            lua_pushboolean(L, val.bool_val ? 1 : 0);
            return true;
        case ARK_VAL_INT:
            lua_pushinteger(L, static_cast<lua_Integer>(val.int_val));
            return true;
        case ARK_VAL_NUMBER:
            lua_pushnumber(L, static_cast<lua_Number>(val.num_val));
            return true;
        case ARK_VAL_STRING: {
            if (!val.str_val.data) {
                lua_pushlstring(L, "", 0);
            } else {
                const size_t len = val.str_val.length;
                lua_pushlstring(L, val.str_val.data, len);
            }
            return true;
        }
        case ARK_VAL_TABLE: {
            if (val.table_handle == ARK_INVALID_LUA_TABLE_HANDLE) {
                lua_pushnil(L);
                return false;
            }
            lua_rawgeti(L, call.table_arena_idx, static_cast<lua_Integer>(val.table_handle));
            if (!lua_istable(L, -1)) {
                lua_pop(L, 1);
                return false;
            }
            return true;
        }
        case ARK_VAL_CALLBACK: {
            if (val.callback_ref == ARK_INVALID_LUA_CALLBACK_REF) {
                lua_pushnil(L);
                return false;
            }
            lua_rawgeti(L, call.cb_arena_idx, static_cast<lua_Integer>(val.callback_ref));
            if (!lua_isfunction(L, -1)) {
                lua_pop(L, 1);
                return false;
            }
            return true;
        }
        default:
            return false;
    }
}

bool push_table_from_arena(ArkLuaCallContext& call, ArkLuaTableHandle handle) {
    if (!call.L || handle == ARK_INVALID_LUA_TABLE_HANDLE || call.table_arena_idx <= 0) return false;
    lua_rawgeti(call.L, call.table_arena_idx, static_cast<lua_Integer>(handle));
    if (!lua_istable(call.L, -1)) {
        lua_pop(call.L, 1);
        return false;
    }
    return true;
}

struct NativeBridgeCallFrame {
    ArkLuaCallContext call{};
    std::vector<ArkValue> args;
    bool destroyed = false;
};

int gc_native_bridge_call_frame(lua_State* L) {
    auto* frame = static_cast<NativeBridgeCallFrame*>(lua_touserdata(L, 1));
    if (frame && !frame->destroyed) {
        frame->destroyed = true;
        frame->~NativeBridgeCallFrame();
    }
    return 0;
}

} // namespace

int NativeLuaBridgeAdapter::lua_native_bridge_trampoline(lua_State* L) {
    bool raise_lua_error = false;
    int result_count = 0;

    {
        const auto* id = lua_bind::get_mod_identity(L, 1);
        const auto* entry =
            static_cast<const NativeLuaFunctionEntry*>(lua_touserdata(L, lua_upvalueindex(2)));
        if (!id || !id->host || !entry) {
            lua_pushnil(L);
            lua_pushliteral(L, "LuaScriptHost unavailable");
            return 2;
        }
        if (!entry->alive.load(std::memory_order_acquire) || !entry->fn) {
            lua_pushnil(L);
            lua_pushfstring(L, "native Lua API '%s' has been unloaded", entry->full_name.c_str());
            return 2;
        }

        LuaScriptHost* host = id->host;
        const std::string& caller_mod = id->mod_id;
        const char* api_label = entry->full_name.c_str();

        if (entry->auto_gate_capability &&
            entry->required_capability != ARK_CAP_NONE &&
            !host->has_capability(caller_mod, entry->required_capability)) {
            lua_pushnil(L);
            lua_pushfstring(L, "missing required capability for '%s'", api_label);
            return 2;
        }
        if (entry->tier == ARK_LUA_TIER_OFFLINE_ONLY &&
            host->sandbox_mode() != ARK_SANDBOX_OFFLINE) {
            lua_pushnil(L);
            lua_pushfstring(L, "offline sandbox required for '%s'", api_label);
            return 2;
        }
        if (entry->stability == ARK_LUA_STABILITY_EXPERIMENTAL &&
            !host->allows_experimental_apis(caller_mod)) {
            lua_pushnil(L);
            lua_pushfstring(
                L,
                "experimental API '%s' requires '\"experimental_apis\": true' in mod.json (ADR-003)",
                api_label);
            return 2;
        }
        if (entry->stability == ARK_LUA_STABILITY_DEPRECATED) {
            host->warn_deprecated_api_once(caller_mod, api_label);
        }

        const int argc = lua_gettop(L);
        if (!lua_checkstack(L, 20)) {
            lua_pushliteral(L, "native Lua bridge stack overflow");
            return lua_error(L);
        }

        lua_newtable(L);
        const int table_arena_idx = lua_gettop(L);
        lua_newtable(L);
        const int cb_arena_idx = lua_gettop(L);
        lua_newtable(L);
        const int results_idx = lua_gettop(L);

        // Allocate the C++ call frame inside a GC-managed Lua userdata so any Lua C API
        // longjmp (e.g. OOM inside entry->fn) still deterministically destroys C++ state.
        void* frame_mem = lua_newuserdatauv(L, sizeof(NativeBridgeCallFrame), 0);
        auto* frame = new (frame_mem) NativeBridgeCallFrame();
        const int frame_idx = lua_gettop(L);
        lua_createtable(L, 0, 1);
        lua_pushcfunction(L, &gc_native_bridge_call_frame);
        lua_setfield(L, -2, "__gc");
        lua_setmetatable(L, frame_idx);

        frame->call.L = L;
        frame->call.host = host;
        frame->call.caller_mod_id = caller_mod;
        frame->call.table_arena_idx = table_arena_idx;
        frame->call.cb_arena_idx = cb_arena_idx;
        frame->call.results_idx = results_idx;

        frame->args.reserve(static_cast<size_t>(std::max(0, argc)));
        for (int i = 1; i <= argc; ++i) {
            frame->args.push_back(lua_stack_to_ark_value(frame->call, i));
        }

        bool ok = false;
        {
            core::CrashBreadcrumb::Scope bc(entry->owner_mod_id, "native.lua_fn");
            ok = entry->fn(&frame->call,
                           caller_mod.c_str(),
                           frame->args.empty() ? nullptr : frame->args.data(),
                           frame->args.size(),
                           entry->user_data);
        }

        if (!ok || !frame->call.error_message.empty()) {
            const char* err_ptr = frame->call.error_message.empty()
                                      ? entry->full_name.c_str()
                                      : frame->call.error_message.c_str();
            const size_t err_len = frame->call.error_message.empty()
                                       ? entry->full_name.size()
                                       : frame->call.error_message.size();
            const bool custom_err = !frame->call.error_message.empty();
            if (custom_err) {
                lua_pushlstring(L, err_ptr, err_len);
            } else {
                lua_pushfstring(L, "native Lua call failed: %s", err_ptr);
            }
            lua_replace(L, table_arena_idx);
            frame->destroyed = true;
            frame->~NativeBridgeCallFrame();
            lua_settop(L, table_arena_idx);
            raise_lua_error = true;
        } else {
            const int nres = static_cast<int>(frame->call.result_count);
            frame->destroyed = true;
            frame->~NativeBridgeCallFrame();
            if (!lua_checkstack(L, nres + 4)) {
                lua_settop(L, argc);
                lua_pushliteral(L, "native Lua bridge result stack overflow");
                raise_lua_error = true;
            } else {
                lua_remove(L, frame_idx);
                for (int i = 1; i <= nres; ++i) {
                    lua_rawgeti(L, results_idx, i);
                }
                lua_remove(L, results_idx);
                lua_remove(L, cb_arena_idx);
                lua_remove(L, table_arena_idx);
                result_count = nres;
            }
        }
    }

    if (raise_lua_error) {
        return lua_error(L);
    }
    return result_count;
}

void NativeLuaBridgeAdapter::replay_namespaces_to_template_locked(lua_State* L, int ark_template_ref) {
    for (const auto& ns : native_lua_namespaces_) {
        apply_namespace_to_template_locked(L, ark_template_ref, ns);
    }
}

void NativeLuaBridgeAdapter::append_native_bindings_locked(std::string_view ns_filter,
                                                           std::vector<LuaBindingMetaEntry>& out) const {
    for (const auto& ns : native_lua_namespaces_) {
        if (!ns_filter.empty() && ns.path != ns_filter) continue;
        for (const NativeLuaFunctionEntry* e : ns.functions) {
            if (!e || !e->alive.load(std::memory_order_acquire)) continue;
            LuaBindingMetaEntry item;
            item.namespace_path = e->namespace_path;
            item.name = e->name;
            item.required_capability = e->required_capability;
            item.tier = (e->tier == ARK_LUA_TIER_OFFLINE_ONLY)
                            ? LuaAccessTier::OfflineOnly
                            : (e->tier == ARK_LUA_TIER_PRIVILEGED ? LuaAccessTier::Privileged
                                                                  : LuaAccessTier::Standard);
            item.thread = (e->thread == ARK_LUA_THREAD_ANY) ? LuaThreadAffinity::Any
                                                            : LuaThreadAffinity::MainGl;
            item.stability = (e->stability == ARK_LUA_STABILITY_EXPERIMENTAL)
                                 ? LuaApiStability::Experimental
                                 : (e->stability == ARK_LUA_STABILITY_DEPRECATED
                                        ? LuaApiStability::Deprecated
                                        : LuaApiStability::Stable);
            item.signature = e->signature;
            item.since = e->since;
            item.doc = e->doc;
            out.push_back(std::move(item));
        }
    }
}

void NativeLuaBridgeAdapter::apply_namespace_to_template_locked(lua_State* L,
                                                                int ark_template_ref,
                                                                const NativeLuaNamespaceRecord& ns) {
    if (!L || ark_template_ref == LUA_NOREF) return;

    lua_rawgeti(L, LUA_REGISTRYINDEX, ark_template_ref);
    int target_idx = lua_gettop(L);

    if (!ns.path.empty()) {
        size_t pos = 0;
        while (pos < ns.path.size()) {
            const size_t dot = ns.path.find('.', pos);
            const std::string seg = (dot == std::string::npos)
                                        ? ns.path.substr(pos)
                                        : ns.path.substr(pos, dot - pos);
            if (!seg.empty()) {
                lua_pushlstring(L, seg.data(), seg.size());
                lua_rawget(L, target_idx);
                if (!lua_istable(L, -1)) {
                    lua_pop(L, 1);
                    lua_newtable(L);
                    lua_pushlstring(L, seg.data(), seg.size());
                    lua_pushvalue(L, -2);
                    lua_rawset(L, target_idx);
                }
                lua_remove(L, target_idx);
                target_idx = lua_gettop(L);
            }
            if (dot == std::string::npos) break;
            pos = dot + 1;
        }
    }

    for (const NativeLuaFunctionEntry* entry : ns.functions) {
        if (!entry || !entry->alive.load(std::memory_order_acquire) || !entry->fn || entry->name.empty()) {
            continue;
        }
        lua_pushlstring(L, entry->name.data(), entry->name.size());
        auto* marker = static_cast<NativeLuaFnMarker*>(
            lua_newuserdatauv(L, sizeof(NativeLuaFnMarker), 0));
        marker->entry = entry;
        luaL_setmetatable(L, kNativeLuaFnMarkerMetaName);
        lua_rawset(L, target_idx);
    }

    lua_pop(L, 1);
}

void NativeLuaBridgeAdapter::remove_namespace_from_template_locked(lua_State* L,
                                                                   int ark_template_ref,
                                                                   std::string_view path) {
    if (!L || ark_template_ref == LUA_NOREF || path.empty()) return;

    std::vector<std::string_view> segs;
    size_t pos = 0;
    while (pos < path.size()) {
        const size_t dot = path.find('.', pos);
        if (dot == std::string_view::npos) {
            segs.push_back(path.substr(pos));
            break;
        }
        segs.push_back(path.substr(pos, dot - pos));
        pos = dot + 1;
    }
    if (segs.empty()) return;

    lua_rawgeti(L, LUA_REGISTRYINDEX, ark_template_ref);
    int cur = lua_gettop(L);
    for (size_t i = 0; i + 1 < segs.size(); ++i) {
        lua_pushlstring(L, segs[i].data(), segs[i].size());
        lua_rawget(L, cur);
        if (!lua_istable(L, -1)) {
            lua_pop(L, 2);
            return;
        }
        lua_remove(L, cur);
        cur = lua_gettop(L);
    }

    const std::string_view leaf = segs.back();
    lua_pushlstring(L, leaf.data(), leaf.size());
    lua_pushnil(L);
    lua_rawset(L, cur);
    lua_pop(L, 1);
}

bool NativeLuaBridgeAdapter::register_namespace(LuaScriptHost& host,
                                                std::string_view owner_mod_id,
                                                bool allow_first_party_ark_namespace,
                                                const ArkNativeLuaNamespaceSpec& spec) {
    if (owner_mod_id.empty() || !spec.namespace_path || !spec.functions || spec.function_count == 0) {
        return false;
    }
    const std::string path(spec.namespace_path);
    if (!is_valid_namespace_path(path)) return false;

    const std::string_view top_seg = first_namespace_segment(path);
    if (is_reserved_core_namespace(top_seg)) return false;

    if (!allow_first_party_ark_namespace) {
        const std::string required_prefix = "ext." + std::string(owner_mod_id);
        const bool exact = (path == required_prefix);
        const bool nested = (path.size() > required_prefix.size() &&
                             path.compare(0, required_prefix.size(), required_prefix) == 0 &&
                             path[required_prefix.size()] == '.');
        if (!exact && !nested) {
            return false;
        }
    }

    std::lock_guard lock(host.vm_mutex());

    if (host.sandbox().has_builtin_namespace_locked(path)) {
        return false;
    }

    auto existing_it = std::find_if(native_lua_namespaces_.begin(), native_lua_namespaces_.end(),
                                    [&](const NativeLuaNamespaceRecord& r) { return r.path == path; });
    if (existing_it != native_lua_namespaces_.end() && existing_it->owner_mod_id != owner_mod_id) {
        return false;
    }

    for (size_t i = 0; i < spec.function_count; ++i) {
        const auto& fn = spec.functions[i];
        if (!fn.name || !is_valid_lua_ident(fn.name) || !fn.fn) {
            return false;
        }
    }

    if (existing_it != native_lua_namespaces_.end()) {
        for (NativeLuaFunctionEntry* old_fn : existing_it->functions) {
            if (old_fn) {
                old_fn->alive.store(false, std::memory_order_release);
                old_fn->fn = nullptr;
            }
        }
        existing_it->functions.clear();
        existing_it->since = spec.since ? spec.since : "1.0";
        existing_it->doc = spec.doc ? spec.doc : "";
    } else {
        NativeLuaNamespaceRecord rec;
        rec.owner_mod_id = std::string(owner_mod_id);
        rec.path = path;
        rec.since = spec.since ? spec.since : "1.0";
        rec.doc = spec.doc ? spec.doc : "";
        native_lua_namespaces_.push_back(std::move(rec));
        existing_it = std::prev(native_lua_namespaces_.end());
    }

    for (size_t i = 0; i < spec.function_count; ++i) {
        const auto& fn = spec.functions[i];
        auto& stored = native_lua_fn_entries_.emplace_back();
        stored.owner_mod_id = std::string(owner_mod_id);
        stored.namespace_path = path;
        stored.name = fn.name;
        stored.full_name = "ark." + path + "." + stored.name;
        stored.signature = fn.signature ? fn.signature : "";
        stored.since = fn.since ? fn.since : existing_it->since;
        stored.doc = fn.doc ? fn.doc : "";
        stored.fn = fn.fn;
        stored.user_data = fn.user_data;
        stored.required_capability = fn.required_capability;
        stored.tier = fn.tier;
        stored.thread = fn.thread;
        stored.stability = (fn.stability == ARK_LUA_STABILITY_STABLE &&
                            spec.default_stability != ARK_LUA_STABILITY_STABLE)
                               ? spec.default_stability
                               : fn.stability;
        stored.auto_gate_capability = fn.auto_gate_capability;
        stored.alive.store(true, std::memory_order_release);
        existing_it->functions.push_back(&stored);
    }

    host.for_each_vm_state_locked([&](lua_State* L) {
        apply_namespace_to_template_locked(L, host.sandbox().ark_template_ref(L), *existing_it);
        host.sandbox().invalidate_mod_ark_cache_locked(L, top_seg);
    });
    return true;
}

bool NativeLuaBridgeAdapter::unregister_namespace(LuaScriptHost& host,
                                                  std::string_view owner_mod_id,
                                                  std::string_view namespace_path) {
    if (owner_mod_id.empty() || namespace_path.empty()) return false;
    std::lock_guard lock(host.vm_mutex());
    auto it = std::find_if(native_lua_namespaces_.begin(), native_lua_namespaces_.end(),
                           [&](const NativeLuaNamespaceRecord& r) {
                               return r.path == namespace_path && r.owner_mod_id == owner_mod_id;
                           });
    if (it == native_lua_namespaces_.end()) return false;

    for (NativeLuaFunctionEntry* fn : it->functions) {
        if (fn) {
            fn->alive.store(false, std::memory_order_release);
            fn->fn = nullptr;
        }
    }
    const std::string path_copy = it->path;
    native_lua_namespaces_.erase(it);
    host.for_each_vm_state_locked([&](lua_State* L) {
        remove_namespace_from_template_locked(L, host.sandbox().ark_template_ref(L), path_copy);
        host.sandbox().invalidate_mod_ark_cache_locked(L, first_namespace_segment(path_copy));
    });
    return true;
}

void NativeLuaBridgeAdapter::unregister_owner(LuaScriptHost& host, std::string_view owner_mod_id) {
    if (owner_mod_id.empty()) return;
    std::lock_guard lock(host.vm_mutex());
    std::vector<std::string> removed_paths;
    for (auto it = native_lua_namespaces_.begin(); it != native_lua_namespaces_.end();) {
        if (it->owner_mod_id == owner_mod_id) {
            for (NativeLuaFunctionEntry* fn : it->functions) {
                if (fn) {
                    fn->alive.store(false, std::memory_order_release);
                    fn->fn = nullptr;
                }
            }
            removed_paths.push_back(it->path);
            it = native_lua_namespaces_.erase(it);
        } else {
            ++it;
        }
    }
    host.for_each_vm_state_locked([&](lua_State* L) {
        for (const auto& path : removed_paths) {
            remove_namespace_from_template_locked(L, host.sandbox().ark_template_ref(L), path);
            host.sandbox().invalidate_mod_ark_cache_locked(L, first_namespace_segment(path));
        }
    });

    for (auto it = native_lua_callbacks_.begin(); it != native_lua_callbacks_.end();) {
        if (it->second.owner_mod_id == owner_mod_id) {
            LuaScriptHost::ScopedVm selected(host, it->second.caller_mod_id);
            lua_State* L = selected.state();
            if (L && it->second.lua_ref != LUA_NOREF && it->second.lua_ref != LUA_REFNIL) {
                luaL_unref(L, LUA_REGISTRYINDEX, it->second.lua_ref);
            }
            it = native_lua_callbacks_.erase(it);
        } else {
            ++it;
        }
    }

    for (auto it = native_hook_payload_owners_.begin(); it != native_hook_payload_owners_.end();) {
        if (it->second == owner_mod_id) {
            host.sandbox().unregister_hook_payload_locked(it->first);
            it = native_hook_payload_owners_.erase(it);
        } else {
            ++it;
        }
    }
}

void NativeLuaBridgeAdapter::prune_callbacks_for_caller_locked(lua_State* L,
                                                               std::string_view caller_mod_id) {
    for (auto it = native_lua_callbacks_.begin(); it != native_lua_callbacks_.end();) {
        if (it->second.caller_mod_id == caller_mod_id) {
            if (L && it->second.lua_ref != LUA_NOREF && it->second.lua_ref != LUA_REFNIL) {
                luaL_unref(L, LUA_REGISTRYINDEX, it->second.lua_ref);
            }
            it = native_lua_callbacks_.erase(it);
        } else {
            ++it;
        }
    }
}

void NativeLuaBridgeAdapter::clear_callbacks_on_vm_reset_locked() {
    native_lua_callbacks_.clear();
}

ArkLuaTableHandle NativeLuaBridgeAdapter::create_table(LuaScriptHost& host,
                                                       ArkLuaCallContext* call,
                                                       size_t array_hint,
                                                       size_t hash_hint) {
    if (!call || !call->L || call->host != &host || call->table_arena_idx <= 0) {
        return ARK_INVALID_LUA_TABLE_HANDLE;
    }
    if (call->next_table_handle > kMaxNativeBridgeTables) {
        return ARK_INVALID_LUA_TABLE_HANDLE;
    }
    const int narr = static_cast<int>(std::min<size_t>(array_hint, 1024));
    const int nrec = static_cast<int>(std::min<size_t>(hash_hint, 1024));
    lua_createtable(call->L, narr, nrec);
    const ArkLuaTableHandle h = call->next_table_handle++;
    lua_rawseti(call->L, call->table_arena_idx, static_cast<lua_Integer>(h));
    return h;
}

bool NativeLuaBridgeAdapter::table_get_field(LuaScriptHost& host,
                                             ArkLuaCallContext* call,
                                             ArkLuaTableHandle table,
                                             const char* key,
                                             ArkValue* out_val) {
    if (!call || !call->L || call->host != &host || !key || !out_val) return false;
    if (!push_table_from_arena(*call, table)) return false;
    lua_pushstring(call->L, key);
    lua_rawget(call->L, -2);
    *out_val = lua_stack_to_ark_value(*call, -1);
    lua_pop(call->L, 2);
    return out_val->type != ARK_VAL_NIL;
}

bool NativeLuaBridgeAdapter::table_set_field(LuaScriptHost& host,
                                             ArkLuaCallContext* call,
                                             ArkLuaTableHandle table,
                                             const char* key,
                                             const ArkValue* val) {
    if (!call || !call->L || call->host != &host || !key || !val) return false;
    if (!push_table_from_arena(*call, table)) return false;
    lua_pushstring(call->L, key);
    if (!push_ark_value_to_lua(*call, *val)) {
        lua_pop(call->L, 2);
        return false;
    }
    lua_rawset(call->L, -3);
    lua_pop(call->L, 1);
    return true;
}

bool NativeLuaBridgeAdapter::table_get_index(LuaScriptHost& host,
                                             ArkLuaCallContext* call,
                                             ArkLuaTableHandle table,
                                             int64_t index,
                                             ArkValue* out_val) {
    if (!call || !call->L || call->host != &host || !out_val) return false;
    if (!push_table_from_arena(*call, table)) return false;
    lua_rawgeti(call->L, -1, static_cast<lua_Integer>(index));
    *out_val = lua_stack_to_ark_value(*call, -1);
    lua_pop(call->L, 2);
    return out_val->type != ARK_VAL_NIL;
}

bool NativeLuaBridgeAdapter::table_set_index(LuaScriptHost& host,
                                             ArkLuaCallContext* call,
                                             ArkLuaTableHandle table,
                                             int64_t index,
                                             const ArkValue* val) {
    if (!call || !call->L || call->host != &host || !val) return false;
    if (!push_table_from_arena(*call, table)) return false;
    if (!push_ark_value_to_lua(*call, *val)) {
        lua_pop(call->L, 1);
        return false;
    }
    lua_rawseti(call->L, -2, static_cast<lua_Integer>(index));
    lua_pop(call->L, 1);
    return true;
}

size_t NativeLuaBridgeAdapter::table_length(LuaScriptHost& host,
                                            ArkLuaCallContext* call,
                                            ArkLuaTableHandle table) {
    if (!call || !call->L || call->host != &host) return 0u;
    if (!push_table_from_arena(*call, table)) return 0u;
    const size_t len = static_cast<size_t>(lua_rawlen(call->L, -1));
    lua_pop(call->L, 1);
    return len;
}

bool NativeLuaBridgeAdapter::push_result(LuaScriptHost& host,
                                         ArkLuaCallContext* call,
                                         const ArkValue* val) {
    if (!call || !call->L || call->host != &host || !val || call->results_idx <= 0) return false;
    if (call->result_count >= kMaxNativeBridgeResults) return false;
    if (!push_ark_value_to_lua(*call, *val)) return false;
    ++call->result_count;
    lua_rawseti(call->L, call->results_idx, static_cast<lua_Integer>(call->result_count));
    return true;
}

void NativeLuaBridgeAdapter::set_error(LuaScriptHost& host,
                                       ArkLuaCallContext* call,
                                       const char* message) {
    if (!call || call->host != &host) return;
    call->error_message = (message && message[0]) ? message : "native Lua error";
}

ArkLuaCallbackRef NativeLuaBridgeAdapter::retain_callback(LuaScriptHost& host,
                                                          std::string_view owner_mod_id,
                                                          ArkLuaCallContext* call,
                                                          ArkLuaCallbackRef transient_ref) {
    if (owner_mod_id.empty() || !call || !call->L || call->host != &host ||
        transient_ref == ARK_INVALID_LUA_CALLBACK_REF || call->cb_arena_idx <= 0) {
        return ARK_INVALID_LUA_CALLBACK_REF;
    }
    std::lock_guard lock(host.vm_mutex());
    if (!host.vm_state()) return ARK_INVALID_LUA_CALLBACK_REF;

    lua_rawgeti(call->L, call->cb_arena_idx, static_cast<lua_Integer>(transient_ref));
    if (!lua_isfunction(call->L, -1)) {
        lua_pop(call->L, 1);
        return ARK_INVALID_LUA_CALLBACK_REF;
    }
    const int lua_ref = luaL_ref(call->L, LUA_REGISTRYINDEX);
    if (lua_ref == LUA_NOREF || lua_ref == LUA_REFNIL) {
        return ARK_INVALID_LUA_CALLBACK_REF;
    }

    const ArkLuaCallbackRef handle = next_native_cb_handle_++;
    native_lua_callbacks_.emplace(
        handle,
        RetainedNativeLuaCallback{handle, std::string(owner_mod_id), call->caller_mod_id, lua_ref});
    return handle;
}

bool NativeLuaBridgeAdapter::invoke_callback_ex(LuaScriptHost& host,
                                                std::string_view owner_mod_id,
                                                ArkLuaCallbackRef cb_ref,
                                                ArkLuaInvokeSetupFn setup_args,
                                                void* setup_user_data,
                                                ArkLuaInvokeResultFn handle_results,
                                                void* result_user_data) {
    if (owner_mod_id.empty() || cb_ref == ARK_INVALID_LUA_CALLBACK_REF) return false;

    std::string caller_mod;
    std::string err_msg;
    LuaScriptHost::ModErrorCallback err_cb;
    bool ok = false;

    {
        std::lock_guard lock(host.vm_mutex());
        const auto it = native_lua_callbacks_.find(cb_ref);
        if (it == native_lua_callbacks_.end() ||
            it->second.owner_mod_id != owner_mod_id ||
            it->second.lua_ref == LUA_NOREF ||
            it->second.lua_ref == LUA_REFNIL) {
            return false;
        }
        caller_mod = it->second.caller_mod_id;
        LuaScriptHost::ScopedVm selected(host, caller_mod);
        lua_State* L = selected.state();
        if (!L) return false;
        const int lua_ref = it->second.lua_ref;

        ArkLuaCallContext args{}, results{};
        std::array<ArkValue, kMaxNativeBridgeResults> values{};
        auto init_context = [&](ArkLuaCallContext& call) {
            call.L = L;
            call.host = &host;
            call.caller_mod_id = caller_mod;
            lua_newtable(L);
            call.table_arena_idx = lua_gettop(L);
            lua_newtable(L);
            call.cb_arena_idx = lua_gettop(L);
            lua_newtable(L);
            call.results_idx = lua_gettop(L);
        };
        LuaScriptHost::ScopedModExecution exec(&host, caller_mod, "native.lua_callback");
        host.reset_watchdog();
        ok = lua_bind::protected_invoke(L, [&](lua_State*) {
            luaL_checkstack(L, kMaxNativeBridgeResults + 8, "native callback stack overflow");
            lua_rawgeti(L, LUA_REGISTRYINDEX, lua_ref);
            if (setup_args) {
                init_context(args);
                setup_args(&args, setup_user_data);
                if (!args.error_message.empty()) return;
                for (size_t i = 1; i <= args.result_count; ++i) {
                    lua_rawgeti(L, args.results_idx, static_cast<lua_Integer>(i));
                }
                lua_remove(L, args.results_idx);
                lua_remove(L, args.cb_arena_idx);
                lua_remove(L, args.table_arena_idx);
            }
            lua_call(L, static_cast<int>(args.result_count), handle_results ? LUA_MULTRET : 0);
            if (!handle_results) return;
            const size_t count = std::min(values.size(), static_cast<size_t>(lua_gettop(L)));
            luaL_checkstack(L, 12, "native callback result stack overflow");
            init_context(results);
            for (size_t i = 0; i < count; ++i) {
                values[i] = lua_stack_to_ark_value(results, static_cast<int>(i + 1));
            }
            handle_results(&results, count ? values.data() : nullptr, count, result_user_data);
        }, &err_msg);
        if (ok && (!args.error_message.empty() || !results.error_message.empty())) {
            err_msg = args.error_message.empty() ? std::move(results.error_message) : std::move(args.error_message);
            ok = false;
        }
        if (!ok) {
            exec.mark_error();
            host.log(ARK_LOG_ERROR, std::string(owner_mod_id) + " (" + caller_mod + "): " + err_msg);
            err_cb = host.error_callback();
        }
    }

    if (err_cb && !err_msg.empty()) {
        err_cb(caller_mod, err_msg, false);
    }
    return ok;
}

void NativeLuaBridgeAdapter::release_callback(LuaScriptHost& host,
                                              std::string_view owner_mod_id,
                                              ArkLuaCallbackRef cb_ref) {
    if (owner_mod_id.empty() || cb_ref == ARK_INVALID_LUA_CALLBACK_REF) return;
    std::lock_guard lock(host.vm_mutex());
    const auto it = native_lua_callbacks_.find(cb_ref);
    if (it == native_lua_callbacks_.end() || it->second.owner_mod_id != owner_mod_id) return;
    LuaScriptHost::ScopedVm selected(host, it->second.caller_mod_id);
    lua_State* L = selected.state();
    if (L && it->second.lua_ref != LUA_NOREF && it->second.lua_ref != LUA_REFNIL) {
        luaL_unref(L, LUA_REGISTRYINDEX, it->second.lua_ref);
    }
    native_lua_callbacks_.erase(it);
}

bool NativeLuaBridgeAdapter::table_foreach(LuaScriptHost& host,
                                           ArkLuaCallContext* call,
                                           ArkLuaTableHandle table,
                                           ArkLuaTableEntryFn visitor,
                                           void* user_data) {
    if (!call || !call->L || call->host != &host || !visitor) return false;
    if (!push_table_from_arena(*call, table)) return false;
    const int tbl_idx = lua_gettop(call->L);
    luaL_checkstack(call->L, 8, "native Lua table foreach stack overflow");
    lua_pushnil(call->L);
    while (lua_next(call->L, tbl_idx) != 0) {
        const ArkValue key = lua_stack_to_ark_value(*call, -2);
        const ArkValue val = lua_stack_to_ark_value(*call, -1);
        lua_pop(call->L, 1);
        if (!visitor(call, &key, &val, user_data)) {
            lua_pop(call->L, 1);
            break;
        }
    }
    lua_pop(call->L, 1);
    return true;
}

bool NativeLuaBridgeAdapter::register_scene_role(LuaScriptHost&,
                                                 std::string_view,
                                                 bool,
                                                 const ArkNativeLuaSceneRoleSpec&) {
    /* Scene proxy globals removed in v2.3.0 (WP-2.3.0-D); C-ABI v2.0 slot retained as no-op stub. */
    return false;
}

bool NativeLuaBridgeAdapter::unregister_scene_role(LuaScriptHost&,
                                                   std::string_view,
                                                   std::string_view) {
    return false;
}

bool NativeLuaBridgeAdapter::register_hook_payload(LuaScriptHost& host,
                                                   std::string_view owner_mod_id,
                                                   bool allow_first_party_ark_namespace,
                                                   const ArkNativeLuaHookPayloadSpec& spec) {
    if (owner_mod_id.empty() || !allow_first_party_ark_namespace ||
        !spec.type_tag || !spec.type_tag[0] || !spec.push) {
        return false;
    }
    const std::string tag(spec.type_tag);
    std::lock_guard lock(host.vm_mutex());
    if (const auto own = native_hook_payload_owners_.find(tag);
        own != native_hook_payload_owners_.end() && own->second != owner_mod_id) {
        return false;
    }

    auto push_fn = spec.push;
    auto mod_fn = spec.apply_modify;
    auto rep_fn = spec.apply_replace;
    void* ud = spec.user_data;
    LuaScriptHost* host_ptr = &host;

    LuaHookPayloadSpec wrapped{};
    wrapped.push = [host_ptr, push_fn, ud](lua_State* L, const void* payload_data) {
        if (!L || !payload_data) {
            if (L) lua_pushnil(L);
            return;
        }
        const int saved_top = lua_gettop(L);
        luaL_checkstack(L, 12, "native hook payload push stack overflow");
        lua_newtable(L);
        const int table_arena_idx = lua_gettop(L);
        lua_newtable(L);
        const int cb_arena_idx = lua_gettop(L);
        lua_newtable(L);
        const int results_idx = lua_gettop(L);

        ArkLuaCallContext call{};
        call.L = L;
        call.host = host_ptr;
        call.table_arena_idx = table_arena_idx;
        call.cb_arena_idx = cb_arena_idx;
        call.results_idx = results_idx;

        if (!push_fn(&call, payload_data, ud) || call.result_count == 0) {
            lua_settop(L, saved_top);
            lua_pushnil(L);
            return;
        }
        lua_rawgeti(L, results_idx, 1);
        lua_remove(L, results_idx);
        lua_remove(L, cb_arena_idx);
        lua_remove(L, table_arena_idx);
    };

    if (mod_fn) {
        wrapped.modify = [host_ptr, push_fn, mod_fn, ud](LuaScriptHost* h, int callback_ref, void* payload_data) {
            if (!h || !h->vm_state() || !payload_data) return;
            lua_State* L = h->vm_state();
            const int saved_top = lua_gettop(L);
            luaL_checkstack(L, 16, "native hook payload modify stack overflow");
            lua_newtable(L);
            const int table_arena_idx = lua_gettop(L);
            lua_newtable(L);
            const int cb_arena_idx = lua_gettop(L);
            lua_newtable(L);
            const int results_idx = lua_gettop(L);

            ArkLuaCallContext call{};
            call.L = L;
            call.host = host_ptr;
            call.table_arena_idx = table_arena_idx;
            call.cb_arena_idx = cb_arena_idx;
            call.results_idx = results_idx;

            if (!push_fn(&call, payload_data, ud) || call.result_count == 0) {
                lua_settop(L, saved_top);
                return;
            }
            lua_rawgeti(L, results_idx, 1);
            const int input_idx = lua_gettop(L);
            ArkLuaTableHandle input_tbl = ARK_INVALID_LUA_TABLE_HANDLE;
            if (lua_istable(L, input_idx)) {
                const ArkValue tv = lua_stack_to_ark_value(call, input_idx);
                if (tv.type == ARK_VAL_TABLE) input_tbl = tv.table_handle;
            }

            lua_rawgeti(L, LUA_REGISTRYINDEX, callback_ref);
            lua_pushvalue(L, input_idx);
            h->reset_watchdog();
            if (lua_pcall(L, 1, 1, 0) != LUA_OK) {
                const char* emsg = lua_tostring(L, -1);
                h->log(ARK_LOG_ERROR, std::string("ark.hooks modifier error: ") + (emsg ? emsg : ""));
                lua_settop(L, saved_top);
                return;
            }
            const ArkValue ret = lua_stack_to_ark_value(call, -1);
            mod_fn(&call, &ret, input_tbl, payload_data, ud);
            lua_settop(L, saved_top);
        };
    }

    if (rep_fn) {
        wrapped.replace = [host_ptr, push_fn, rep_fn, ud](LuaScriptHost* h, int callback_ref, void* payload_data) -> bool {
            if (!h || !h->vm_state() || !payload_data) return false;
            lua_State* L = h->vm_state();
            const int saved_top = lua_gettop(L);
            luaL_checkstack(L, 16, "native hook payload replace stack overflow");
            lua_newtable(L);
            const int table_arena_idx = lua_gettop(L);
            lua_newtable(L);
            const int cb_arena_idx = lua_gettop(L);
            lua_newtable(L);
            const int results_idx = lua_gettop(L);

            ArkLuaCallContext call{};
            call.L = L;
            call.host = host_ptr;
            call.table_arena_idx = table_arena_idx;
            call.cb_arena_idx = cb_arena_idx;
            call.results_idx = results_idx;

            if (!push_fn(&call, payload_data, ud) || call.result_count == 0) {
                lua_settop(L, saved_top);
                return false;
            }
            lua_rawgeti(L, results_idx, 1);
            const int input_idx = lua_gettop(L);

            lua_rawgeti(L, LUA_REGISTRYINDEX, callback_ref);
            lua_pushvalue(L, input_idx);
            h->reset_watchdog();
            if (lua_pcall(L, 1, 1, 0) != LUA_OK) {
                const char* emsg = lua_tostring(L, -1);
                h->log(ARK_LOG_ERROR, std::string("ark.hooks replacement error: ") + (emsg ? emsg : ""));
                lua_settop(L, saved_top);
                return false;
            }
            const ArkValue ret = lua_stack_to_ark_value(call, -1);
            const bool handled = rep_fn(&call, &ret, payload_data, ud);
            lua_settop(L, saved_top);
            return handled;
        };
    }

    host.sandbox().register_hook_payload_locked(tag, std::move(wrapped));
    native_hook_payload_owners_[tag] = std::string(owner_mod_id);
    return true;
}

bool NativeLuaBridgeAdapter::unregister_hook_payload(LuaScriptHost& host,
                                                     std::string_view owner_mod_id,
                                                     std::string_view type_tag) {
    if (owner_mod_id.empty() || type_tag.empty()) return false;
    std::lock_guard lock(host.vm_mutex());
    const std::string key(type_tag);
    const auto it = native_hook_payload_owners_.find(key);
    if (it == native_hook_payload_owners_.end() || it->second != owner_mod_id) return false;
    host.sandbox().unregister_hook_payload_locked(key);
    native_hook_payload_owners_.erase(it);
    return true;
}

} // namespace ark::runtime
