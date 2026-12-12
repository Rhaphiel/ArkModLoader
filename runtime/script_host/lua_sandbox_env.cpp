#include "script_host/lua_sandbox_env.hpp"

#include "ark/core/fs_utf8.hpp"
#include "ark/core/manifest.hpp"
#include "lua_stdlib_bundle.hpp"
#include "script_host/bindings/lua_bind_common.hpp"
#include "script_host/lua_script_host.hpp"
#include "script_host/native_lua_bridge_adapter.hpp"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <new>
#include <sstream>

extern "C" {
#include "lauxlib.h"
#include "lua.h"
}

namespace ark::runtime {

namespace {

struct GatedFnMarker {
    const LuaFunctionSpec* spec = nullptr;
    const char* full_name = nullptr;
};

int lua_capability_gate_trampoline(lua_State* L) {
    const auto* id = lua_bind::get_mod_identity(L, 1);
    const auto* spec = static_cast<const LuaFunctionSpec*>(lua_touserdata(L, lua_upvalueindex(2)));
    const char* full_name = static_cast<const char*>(lua_touserdata(L, lua_upvalueindex(3)));
    if (!id || !id->host || !spec || !spec->fn) {
        lua_pushnil(L);
        lua_pushliteral(L, "LuaScriptHost unavailable");
        return 2;
    }
    const char* api_label = (full_name && full_name[0]) ? full_name : (spec->name ? spec->name : "api");
    if (spec->auto_gate_capability &&
        spec->required_capability != ARK_CAP_NONE &&
        !id->host->has_capability(id->mod_id, spec->required_capability)) {
        lua_pushnil(L);
        lua_pushfstring(L, "missing required capability for '%s'", api_label);
        return 2;
    }
    if (spec->stability == LuaApiStability::Experimental &&
        !id->host->allows_experimental_apis(id->mod_id)) {
        lua_pushnil(L);
        lua_pushfstring(
            L,
            "experimental API '%s' requires '\"experimental_apis\": true' in mod.json (ADR-003)",
            api_label);
        return 2;
    }
    if (spec->stability == LuaApiStability::Deprecated) {
        id->host->warn_deprecated_api_once(id->mod_id, api_label);
    }
    return spec->fn(L);
}

int lua_readonly_newindex(lua_State* L) {
    return luaL_error(L, "attempt to modify read-only Ark API table");
}

int lua_readonly_next(lua_State* L) {
    lua_settop(L, 2);
    if (lua_next(L, lua_upvalueindex(1)) != 0) {
        return 2;
    }
    lua_pushnil(L);
    return 1;
}

int lua_readonly_pairs(lua_State* L) {
    lua_pushvalue(L, lua_upvalueindex(1));
    lua_pushcclosure(L, lua_readonly_next, 1);
    lua_pushvalue(L, 1);
    lua_pushnil(L);
    return 3;
}

int lua_readonly_len(lua_State* L) {
    lua_pushinteger(L, static_cast<lua_Integer>(lua_rawlen(L, lua_upvalueindex(1))));
    return 1;
}

int lua_sandbox_rawset(lua_State* L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    luaL_checkany(L, 2);
    luaL_checkany(L, 3);
    if (lua_getmetatable(L, 1)) {
        lua_getfield(L, -1, "__metatable");
        bool blocked = false;
        if (lua_type(L, -1) == LUA_TSTRING) {
            const std::string_view tag = lua_tostring(L, -1);
            blocked = (tag == lua_bind::kReadOnlyProxyMetaTag || tag == lua_bind::kLockedMetaTag);
        }
        lua_pop(L, 2);
        if (blocked) {
            return luaL_error(L, "attempt to modify read-only Ark API table via rawset");
        }
    }
    lua_settop(L, 3);
    lua_rawset(L, 1);
    return 1;
}

bool normalize_sandbox_module_path(std::string_view raw, std::string& out_rel) {
    if (raw.empty() || raw.size() > 128u) return false;
    if (raw.ends_with(".lua")) raw.remove_suffix(4);
    if (raw.empty()) return false;
    if (raw.front() == '/' || raw.front() == '.' || raw.back() == '/' || raw.back() == '.') return false;

    std::string rel;
    rel.reserve(raw.size());
    bool prev_sep = false;
    for (char ch : raw) {
        if (ch == '.' || ch == '/') {
            if (prev_sep) return false; // rejects ".." and "//"
            rel.push_back('/');
            prev_sep = true;
            continue;
        }
        const unsigned char uc = static_cast<unsigned char>(ch);
        if (!std::isalnum(uc) && ch != '_' && ch != '-') return false;
        rel.push_back(ch);
        prev_sep = false;
    }
    if (rel.empty() || prev_sep) return false;
    out_rel = std::move(rel);
    return true;
}

bool is_path_strictly_inside_root(const std::filesystem::path& root_canon,
                                  const std::filesystem::path& target_canon) {
    auto r_it = root_canon.begin();
    auto t_it = target_canon.begin();
    for (; r_it != root_canon.end(); ++r_it, ++t_it) {
        if (t_it == target_canon.end() || *t_it != *r_it) return false;
    }
    return t_it != target_canon.end();
}

void push_readonly_table_proxy(lua_State* L, int backing_idx, const char* meta_tag);

void push_readonly_stdlib_value(lua_State* L, int val_idx, int depth = 0) {
    if (depth > 8 || !lua_istable(L, val_idx)) {
        lua_pushvalue(L, val_idx);
        return;
    }
    luaL_checkstack(L, 12, "ark_stdlib proxy stack overflow");
    const int src = lua_absindex(L, val_idx);
    lua_newtable(L);
    const int backing = lua_gettop(L);
    lua_pushnil(L);
    while (lua_next(L, src) != 0) {
        lua_pushvalue(L, -2);
        push_readonly_stdlib_value(L, -2, depth + 1);
        lua_rawset(L, backing);
        lua_pop(L, 1);
    }
    push_readonly_table_proxy(L, backing, lua_bind::kReadOnlyProxyMetaTag);
    lua_remove(L, backing);
}

// Helper so all C++ RAII locals (std::string, fs::path, std::ifstream) are destroyed
// before lua_error() performs longjmp. On error, pushes the error message onto the Lua stack
// and returns -1; on success, leaves the module result on the stack and returns 1.
int lua_sandbox_require_impl(lua_State* L) {
    size_t name_len = 0;
    const char* raw_cstr = luaL_checklstring(L, 1, &name_len);
    const std::string_view raw_name(raw_cstr, name_len);

    const auto* id = lua_bind::get_mod_identity(L, 1);
    const int env_upval = lua_upvalueindex(2);
    const int loaded_upval = lua_upvalueindex(3);
    const int loading_upval = lua_upvalueindex(4);

    auto fail = [L](const std::string& msg) -> int {
        lua_pushlstring(L, msg.data(), msg.size());
        return -1;
    };

    if (!id || !id->host) {
        return fail("require('" + std::string(raw_name) + "'): mod sandbox host unavailable");
    }

    std::string rel;
    if (!normalize_sandbox_module_path(raw_name, rel)) {
        return fail("require('" + std::string(raw_name) + "'): invalid or unsafe module path");
    }

    /* Fast path: already loaded in this mod's private module cache */
    lua_pushlstring(L, rel.data(), rel.size());
    lua_rawget(L, loaded_upval);
    if (!lua_isnil(L, -1)) {
        return 1;
    }
    lua_pop(L, 1);

    /* Cycle detection */
    lua_pushlstring(L, rel.data(), rel.size());
    lua_rawget(L, loading_upval);
    if (lua_toboolean(L, -1) != 0) {
        lua_pop(L, 1);
        return fail("require('" + std::string(raw_name) + "'): circular module dependency detected");
    }
    lua_pop(L, 1);

    /* Embedded read-only standard library namespace (`ark_stdlib` / `ark_stdlib.*`).
     * Never falls through to host filesystem or mod script root. */
    if (rel == "ark_stdlib" || rel.starts_with("ark_stdlib/")) {
        const auto* mod = find_lua_stdlib_module(rel);
        if (!mod || !mod->source) {
            return fail("require('" + std::string(raw_name) + "'): unknown ark_stdlib module");
        }
        lua_pushlstring(L, rel.data(), rel.size());
        lua_pushboolean(L, 1);
        lua_rawset(L, loading_upval);

        const std::string chunk_name = "@" + rel + ".lua";
        if (luaL_loadbufferx(L, mod->source, mod->size, chunk_name.c_str(), "t") != LUA_OK) {
            lua_pushlstring(L, rel.data(), rel.size());
            lua_pushnil(L);
            lua_rawset(L, loading_upval);
            return -1;
        }
        lua_pushvalue(L, env_upval);
        if (!lua_setupvalue(L, -2, 1)) {
            lua_pop(L, 1);
        }
        if (lua_pcall(L, 0, 1, 0) != LUA_OK) {
            lua_pushlstring(L, rel.data(), rel.size());
            lua_pushnil(L);
            lua_rawset(L, loading_upval);
            return -1;
        }
        lua_pushlstring(L, rel.data(), rel.size());
        lua_pushnil(L);
        lua_rawset(L, loading_upval);

        if (lua_isnil(L, -1)) {
            lua_pop(L, 1);
            lua_pushboolean(L, 1);
        } else if (lua_istable(L, -1)) {
            push_readonly_stdlib_value(L, -1);
            lua_remove(L, -2);
        }
        lua_pushlstring(L, rel.data(), rel.size());
        lua_pushvalue(L, -2);
        lua_rawset(L, loaded_upval);
        return 1;
    }

    std::string code;
    const auto embedded = id->mod_id == "ark.mod_manager" ? id->host->embedded_manager_reader() : nullptr;
    if (embedded) {
        const std::string prefix = "ark.mod_manager/" + rel;
        if (!embedded(prefix + ".lua", code) && !embedded(prefix + "/init.lua", code)) {
            return fail("require('" + std::string(raw_name) + "'): embedded module not found");
        }
    } else {
        const std::string root_str = id->host->mod_script_root(id->mod_id);
        if (root_str.empty()) {
            return fail("require('" + std::string(raw_name) + "'): mod has no script root directory");
        }

        namespace fs = std::filesystem;
        std::error_code ec;
        const fs::path root_canon = fs::weakly_canonical(core::path_from_utf8(root_str), ec);
        if (ec || root_canon.empty()) {
            return fail("require('" + std::string(raw_name) + "'): invalid mod root directory");
        }

        const fs::path cand1 = root_canon / core::path_from_utf8(rel + ".lua");
        const fs::path cand2 = root_canon / core::path_from_utf8(rel) / "init.lua";
        fs::path chosen;
        for (const fs::path& cand : {cand1, cand2}) {
            std::error_code cec;
            if (!fs::is_regular_file(cand, cec) || cec) continue;
            const fs::path canon = fs::weakly_canonical(cand, cec);
            if (cec || !is_path_strictly_inside_root(root_canon, canon)) continue;
            chosen = canon;
            break;
        }
        if (chosen.empty()) {
            return fail("require('" + std::string(raw_name) + "'): module not found in mod directory");
        }

        constexpr uintmax_t kMaxModuleBytes = 2u * 1024u * 1024u;
        const uintmax_t fsize = fs::file_size(chosen, ec);
        if (ec || fsize > kMaxModuleBytes) {
            return fail("require('" + std::string(raw_name) + "'): module file exceeds size limit");
        }

        {
            std::ifstream ifs(chosen, std::ios::binary);
            if (!ifs) {
                return fail("require('" + std::string(raw_name) + "'): failed to open module file");
            }
            std::ostringstream ss;
            ss << ifs.rdbuf();
            code = ss.str();
        }
    }

    /* Mark loading = true */
    lua_pushlstring(L, rel.data(), rel.size());
    lua_pushboolean(L, 1);
    lua_rawset(L, loading_upval);

    const std::string chunk_name = "@" + id->mod_id + "/" + rel + ".lua";
    /* Strictly text-only ("t") — blocks precompiled Lua bytecode inside sandbox! */
    if (luaL_loadbufferx(L, code.data(), code.size(), chunk_name.c_str(), "t") != LUA_OK) {
        lua_pushlstring(L, rel.data(), rel.size());
        lua_pushnil(L);
        lua_rawset(L, loading_upval);
        return -1;
    }

    lua_pushvalue(L, env_upval);
    if (!lua_setupvalue(L, -2, 1)) {
        lua_pop(L, 1);
    }

    if (lua_pcall(L, 0, 1, 0) != LUA_OK) {
        lua_pushlstring(L, rel.data(), rel.size());
        lua_pushnil(L);
        lua_rawset(L, loading_upval);
        return -1;
    }

    /* Clear loading guard */
    lua_pushlstring(L, rel.data(), rel.size());
    lua_pushnil(L);
    lua_rawset(L, loading_upval);

    if (lua_isnil(L, -1)) {
        lua_pop(L, 1);
        lua_pushboolean(L, 1);
    }
    lua_pushlstring(L, rel.data(), rel.size());
    lua_pushvalue(L, -2);
    lua_rawset(L, loaded_upval);
    return 1;
}

int lua_sandbox_require(lua_State* L) {
    const int rc = lua_sandbox_require_impl(L);
    if (rc < 0) return lua_error(L);
    return rc;
}

void push_shallow_table_copy(lua_State* L, int src_idx) {
    const int src = lua_absindex(L, src_idx);
    lua_newtable(L);
    const int dst = lua_gettop(L);
    lua_pushnil(L);
    while (lua_next(L, src) != 0) {
        lua_pushvalue(L, -2);
        lua_insert(L, -2);
        lua_rawset(L, dst);
    }
}

void push_readonly_table_proxy(lua_State* L, int backing_idx, const char* meta_tag) {
    const int backing = lua_absindex(L, backing_idx);
    lua_newtable(L); // proxy
    lua_newtable(L); // metatable
    lua_pushvalue(L, backing);
    lua_setfield(L, -2, "__index");
    lua_pushcfunction(L, lua_readonly_newindex);
    lua_setfield(L, -2, "__newindex");
    lua_pushvalue(L, backing);
    lua_pushcclosure(L, lua_readonly_pairs, 1);
    lua_setfield(L, -2, "__pairs");
    lua_pushvalue(L, backing);
    lua_pushcclosure(L, lua_readonly_len, 1);
    lua_setfield(L, -2, "__len");
    lua_pushstring(L, meta_tag);
    lua_setfield(L, -2, "__metatable");
    lua_setmetatable(L, -2);
}

void build_mod_ark_proxy(lua_State* L, int template_idx, int identity_ud_idx, int depth);

void push_bound_template_value(lua_State* L, int val_idx, int identity_ud_idx, int depth) {
    const int val = lua_absindex(L, val_idx);
    const int id_ud = lua_absindex(L, identity_ud_idx);
    if (auto* native_marker = static_cast<NativeLuaBridgeAdapter::NativeLuaFnMarker*>(
            luaL_testudata(L, val, NativeLuaBridgeAdapter::kNativeLuaFnMarkerMetaName));
        native_marker && native_marker->entry) {
        lua_pushvalue(L, id_ud);
        lua_pushlightuserdata(
            L, const_cast<NativeLuaBridgeAdapter::NativeLuaFunctionEntry*>(native_marker->entry));
        lua_pushcclosure(L, NativeLuaBridgeAdapter::lua_native_bridge_trampoline, 2);
    } else if (auto* marker = static_cast<GatedFnMarker*>(
                   luaL_testudata(L, val, LuaSandboxEnv::kGatedFnMarkerMetaName));
               marker && marker->spec) {
        lua_pushvalue(L, id_ud);
        lua_pushlightuserdata(L, const_cast<LuaFunctionSpec*>(marker->spec));
        lua_pushlightuserdata(L, const_cast<char*>(marker->full_name));
        lua_pushcclosure(L, lua_capability_gate_trampoline, 3);
    } else if (lua_iscfunction(L, val)) {
        lua_bind::push_mod_cfunction(L, lua_tocfunction(L, val), id_ud);
    } else if (lua_istable(L, val)) {
        build_mod_ark_proxy(L, val, id_ud, depth);
    } else {
        lua_pushvalue(L, val);
    }
}

void build_mod_ark_proxy(lua_State* L, int template_idx, int identity_ud_idx, int depth) {
    luaL_checkstack(L, 16, "ark proxy build stack overflow");
    const int src = lua_absindex(L, template_idx);
    const int id_ud = lua_absindex(L, identity_ud_idx);

    lua_newtable(L);
    const int backing = lua_gettop(L);

    lua_pushnil(L);
    while (lua_next(L, src) != 0) {
        lua_pushvalue(L, -2); // push key copy
        push_bound_template_value(L, -2, id_ud, depth + 1);
        lua_rawset(L, backing);
        lua_pop(L, 1); // pop value, keep key
    }

    push_readonly_table_proxy(L, backing, lua_bind::kReadOnlyProxyMetaTag);
    lua_remove(L, backing); // leave only proxy on top
}

int lua_ark_root_index(lua_State* L) {
    const int id_ud = lua_upvalueindex(1);
    const int cache = lua_upvalueindex(2);
    const int tpl = lua_upvalueindex(3);

    lua_pushvalue(L, 2);
    lua_rawget(L, cache);
    if (!lua_isnil(L, -1)) {
        return 1;
    }
    lua_pop(L, 1);

    lua_pushvalue(L, 2);
    lua_rawget(L, tpl);
    if (lua_isnil(L, -1)) {
        return 1;
    }

    push_bound_template_value(L, lua_gettop(L), id_ud, 1);
    lua_remove(L, -2); // remove raw template value, keep bound proxy/closure

    lua_pushvalue(L, 2);
    lua_pushvalue(L, -2);
    lua_rawset(L, cache);
    return 1;
}

int lua_ark_root_pairs(lua_State* L) {
    const int id_ud = lua_upvalueindex(1);
    const int cache = lua_upvalueindex(2);
    const int tpl = lua_upvalueindex(3);

    lua_pushnil(L);
    while (lua_next(L, tpl) != 0) {
        lua_pushvalue(L, -2);
        lua_rawget(L, cache);
        const bool cached = !lua_isnil(L, -1);
        lua_pop(L, 1);
        if (!cached) {
            lua_pushvalue(L, -2); // key copy
            push_bound_template_value(L, -2, id_ud, 1);
            lua_rawset(L, cache);
        }
        lua_pop(L, 1); // pop tpl_val, keep key
    }

    lua_pushvalue(L, cache);
    lua_pushcclosure(L, lua_readonly_next, 1);
    lua_pushvalue(L, 1);
    lua_pushnil(L);
    return 3;
}

int push_lazy_mod_ark_proxy(lua_State* L, int template_idx, int identity_ud_idx) {
    const int tpl = lua_absindex(L, template_idx);
    const int id_ud = lua_absindex(L, identity_ud_idx);

    lua_newtable(L); // per-mod lazy cache
    const int cache = lua_gettop(L);
    lua_pushvalue(L, cache);
    const int cache_ref = luaL_ref(L, LUA_REGISTRYINDEX);

    lua_newtable(L); // empty read-only root `ark` proxy
    lua_newtable(L); // metatable

    lua_pushvalue(L, id_ud);
    lua_pushvalue(L, cache);
    lua_pushvalue(L, tpl);
    lua_pushcclosure(L, lua_ark_root_index, 3);
    lua_setfield(L, -2, "__index");

    lua_pushcfunction(L, lua_readonly_newindex);
    lua_setfield(L, -2, "__newindex");

    lua_pushvalue(L, id_ud);
    lua_pushvalue(L, cache);
    lua_pushvalue(L, tpl);
    lua_pushcclosure(L, lua_ark_root_pairs, 3);
    lua_setfield(L, -2, "__pairs");

    lua_pushstring(L, lua_bind::kReadOnlyProxyMetaTag);
    lua_setfield(L, -2, "__metatable");

    lua_setmetatable(L, -2);
    lua_remove(L, cache);
    return cache_ref;
}

} // namespace

int LuaSandboxEnv::lua_mod_identity_gc(lua_State* L) {
    auto* ud = static_cast<lua_bind::ModIdentityUserdata*>(
        luaL_testudata(L, 1, lua_bind::kModIdentityMetaName));
    if (ud) {
        ud->~ModIdentityUserdata();
    }
    return 0;
}

void LuaSandboxEnv::init_template_locked(lua_State* L,
                                         const std::function<void()>& replay_native_namespaces) {
    if (!L) return;
    lua_newtable(L);
    const int template_ref = luaL_ref(L, LUA_REGISTRYINDEX);
    ark_templates_.insert_or_assign(L, template_ref);

    for (const auto& ns : registered_namespaces_) {
        apply_namespace_to_template_locked(L, ns);
    }
    if (replay_native_namespaces) {
        replay_native_namespaces();
    }
    lua_rawgeti(L, LUA_REGISTRYINDEX, template_ref);
    const int tpl_idx = lua_gettop(L);
    for (const auto& [key, hook] : custom_namespace_hooks_) {
        (void)key;
        if (hook) hook(L, tpl_idx);
    }
    lua_pop(L, 1);
}

void LuaSandboxEnv::reset_for_vm_close_locked() {
    mod_envs_.clear();
    mod_script_roots_.clear();
    deprecated_warned_.clear();
    ark_templates_.clear();
}

void LuaSandboxEnv::forget_vm_locked(lua_State* L) {
    ark_templates_.erase(L);
}

int LuaSandboxEnv::ark_template_ref(lua_State* L) const noexcept {
    const auto it = ark_templates_.find(L);
    return it == ark_templates_.end() ? LUA_NOREF : it->second;
}

void LuaSandboxEnv::apply_namespace_to_template_locked(lua_State* L, const OwnedNamespaceRecord& ns) {
    const int template_ref = ark_template_ref(L);
    if (template_ref == LUA_NOREF) return;

    lua_rawgeti(L, LUA_REGISTRYINDEX, template_ref);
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

    for (const OwnedFunctionSpec* entry : ns.functions) {
        if (!entry || !entry->spec.fn || entry->name.empty()) continue;
        lua_pushlstring(L, entry->name.data(), entry->name.size());
        const bool needs_gate =
            (entry->spec.auto_gate_capability && entry->spec.required_capability != ARK_CAP_NONE) ||
            entry->spec.stability != LuaApiStability::Stable;
        if (needs_gate) {
            auto* marker = static_cast<GatedFnMarker*>(
                lua_newuserdatauv(L, sizeof(GatedFnMarker), 0));
            marker->spec = &entry->spec;
            marker->full_name = entry->full_name.c_str();
            luaL_setmetatable(L, kGatedFnMarkerMetaName);
        } else {
            lua_pushcfunction(L, entry->spec.fn);
        }
        lua_rawset(L, target_idx);
    }

    lua_pop(L, 1);
}

int LuaSandboxEnv::ensure_mod_env_locked(lua_State* L,
                                         LuaScriptHost* host,
                                         const std::string& key,
                                         int32_t priority) {
    if (auto it = mod_envs_.find(key); it != mod_envs_.end() && it->second.env_ref != LUA_NOREF) {
        if (it->second.priority_slot) {
            *it->second.priority_slot = priority;
        }
        return it->second.env_ref;
    }

    auto* mem = lua_newuserdatauv(L, sizeof(lua_bind::ModIdentityUserdata), 0);
    luaL_setmetatable(L, lua_bind::kModIdentityMetaName);
    auto* identity = new (mem) lua_bind::ModIdentityUserdata{
        std::make_shared<lua_bind::ModIdentity>(lua_bind::ModIdentity{host, key, priority})};
    const int identity_ud_idx = lua_gettop(L);

    lua_newtable(L);
    const int env_idx = lua_gettop(L);

    lua_rawgeti(L, LUA_REGISTRYINDEX, LUA_RIDX_GLOBALS);
    const int base_g_idx = lua_gettop(L);
    lua_pushnil(L);
    while (lua_next(L, base_g_idx) != 0) {
        bool skip = false;
        if (lua_type(L, -2) == LUA_TSTRING) {
            const std::string_view k = lua_tostring(L, -2);
            if (k == "_G" || k == "ark" || k == "rawset") {
                skip = true;
            }
        }
        if (!skip) {
            lua_pushvalue(L, -2);
            if (lua_istable(L, -2)) {
                push_shallow_table_copy(L, -2);
            } else {
                lua_pushvalue(L, -2);
            }
            lua_rawset(L, env_idx);
        }
        lua_pop(L, 1);
    }
    lua_pop(L, 1);

    lua_pushvalue(L, env_idx);
    lua_setfield(L, env_idx, "_G");

    lua_pushcfunction(L, lua_sandbox_rawset);
    lua_setfield(L, env_idx, "rawset");

    /* Strictly confined, text-only, per-mod sandboxed `require(modname)` */
    lua_pushvalue(L, identity_ud_idx);
    lua_pushvalue(L, env_idx);
    lua_newtable(L); /* per-mod loaded module cache */
    lua_newtable(L); /* per-mod active loading guard for cycle detection */
    lua_pushcclosure(L, lua_sandbox_require, 4);
    lua_setfield(L, env_idx, "require");

    int ark_cache_ref = LUA_NOREF;
    if (const int template_ref = ark_template_ref(L); template_ref != LUA_NOREF) {
        lua_rawgeti(L, LUA_REGISTRYINDEX, template_ref);
        const int tpl_idx = lua_gettop(L);
        ark_cache_ref = push_lazy_mod_ark_proxy(L, tpl_idx, identity_ud_idx);
        lua_setfield(L, env_idx, "ark");
        lua_pop(L, 1);
    }

    lua_pushvalue(L, env_idx);
    const int env_ref = luaL_ref(L, LUA_REGISTRYINDEX);
    lua_pop(L, 2);

    int32_t* prio_slot = &identity->identity->priority;
    mod_envs_[key] = ModEnvRecord{L, env_ref, ark_cache_ref, identity->identity, prio_slot};
    return env_ref;
}

void LuaSandboxEnv::remove_mod_locked(lua_State* L, std::string_view mod_id) {
    const std::string key(mod_id);
    mod_script_roots_.erase(key);
    mod_capabilities_.erase(key);
    mod_capability_ids_.erase(key);
    mod_experimental_apis_.erase(key);

    const std::string prefix = key + "|";
    for (auto it = deprecated_warned_.begin(); it != deprecated_warned_.end();) {
        if (it->starts_with(prefix)) {
            it = deprecated_warned_.erase(it);
        } else {
            ++it;
        }
    }

    if (auto eit = mod_envs_.find(key); eit != mod_envs_.end()) {
        if (L && eit->second.env_ref != LUA_NOREF) {
            luaL_unref(L, LUA_REGISTRYINDEX, eit->second.env_ref);
        }
        if (L && eit->second.ark_cache_ref != LUA_NOREF) {
            luaL_unref(L, LUA_REGISTRYINDEX, eit->second.ark_cache_ref);
        }
        mod_envs_.erase(eit);
    }
}

void LuaSandboxEnv::invalidate_mod_ark_cache_locked(lua_State* L, std::string_view top_key) {
    if (!L || top_key.empty()) return;
    for (const auto& [_, rec] : mod_envs_) {
        if (rec.state != L) continue;
        if (rec.ark_cache_ref == LUA_NOREF || rec.ark_cache_ref == LUA_REFNIL) continue;
        lua_rawgeti(L, LUA_REGISTRYINDEX, rec.ark_cache_ref);
        if (lua_istable(L, -1)) {
            lua_pushlstring(L, top_key.data(), top_key.size());
            lua_pushnil(L);
            lua_rawset(L, -3);
        }
        lua_pop(L, 1);
    }
}

void LuaSandboxEnv::register_namespace_locked(lua_State* L, const LuaNamespaceSpec& spec) {
    const std::string path = spec.path ? spec.path : "";
    auto ns_it = std::find_if(registered_namespaces_.begin(), registered_namespaces_.end(),
                              [&](const OwnedNamespaceRecord& r) { return r.path == path; });
    if (ns_it == registered_namespaces_.end()) {
        OwnedNamespaceRecord rec;
        rec.path = path;
        rec.since = spec.since ? spec.since : "0.1";
        rec.doc = spec.doc ? spec.doc : "";
        registered_namespaces_.push_back(std::move(rec));
        ns_it = std::prev(registered_namespaces_.end());
    }

    for (size_t i = 0; i < spec.function_count; ++i) {
        const auto& fn = spec.functions[i];
        if (!fn.name || !fn.name[0] || !fn.fn) continue;
        const std::string fname(fn.name);

        auto dup_it = std::find_if(ns_it->functions.begin(), ns_it->functions.end(),
                                   [&](const OwnedFunctionSpec* e) { return e && e->name == fname; });

        OwnedFunctionSpec owned;
        owned.namespace_path = path;
        owned.name = fname;
        owned.full_name = path.empty() ? ("ark." + fname) : ("ark." + path + "." + fname);
        owned.signature = fn.signature ? fn.signature : "";
        owned.since = fn.since ? fn.since : ns_it->since;
        owned.doc = fn.doc ? fn.doc : "";
        owned.spec = fn;
        if (owned.spec.stability == LuaApiStability::Stable &&
            spec.default_stability != LuaApiStability::Stable) {
            owned.spec.stability = spec.default_stability;
        }
        owned_fn_specs_.push_back(std::move(owned));
        OwnedFunctionSpec& stored = owned_fn_specs_.back();
        stored.spec.name = stored.name.c_str();
        stored.spec.signature = stored.signature.c_str();
        stored.spec.since = stored.since.c_str();
        stored.spec.doc = stored.doc.c_str();

        if (dup_it != ns_it->functions.end()) {
            *dup_it = &stored;
        } else {
            ns_it->functions.push_back(&stored);
        }
    }

    (void)L;
    for (const auto& [state, _] : ark_templates_) apply_namespace_to_template_locked(state, *ns_it);
}

void LuaSandboxEnv::register_custom_namespace_hook_locked(lua_State* L,
                                                          std::string_view key,
                                                          CustomNamespaceHook hook) {
    const std::string k(key);
    auto it = std::find_if(custom_namespace_hooks_.begin(), custom_namespace_hooks_.end(),
                           [&](const auto& kv) { return kv.first == k; });
    if (it != custom_namespace_hooks_.end()) {
        it->second = std::move(hook);
    } else {
        custom_namespace_hooks_.emplace_back(k, std::move(hook));
        it = std::prev(custom_namespace_hooks_.end());
    }
    (void)L;
    if (it->second) {
        for (const auto& [state, ref] : ark_templates_) {
            lua_rawgeti(state, LUA_REGISTRYINDEX, ref);
            it->second(state, lua_gettop(state));
            lua_pop(state, 1);
        }
    }
}

bool LuaSandboxEnv::has_builtin_namespace_locked(std::string_view path) const {
    return std::any_of(registered_namespaces_.begin(), registered_namespaces_.end(),
                       [&](const OwnedNamespaceRecord& r) { return r.path == path; });
}

void LuaSandboxEnv::append_builtin_bindings_locked(std::string_view ns_filter,
                                                   std::vector<LuaBindingMetaEntry>& out) const {
    for (const auto& ns : registered_namespaces_) {
        if (!ns_filter.empty() && ns.path != ns_filter) continue;
        for (const OwnedFunctionSpec* e : ns.functions) {
            if (!e) continue;
            LuaBindingMetaEntry item;
            item.namespace_path = e->namespace_path;
            item.name = e->name;
            item.required_capability = e->spec.required_capability;
            item.tier = e->spec.tier;
            item.thread = e->spec.thread;
            item.stability = e->spec.stability;
            item.signature = e->signature;
            item.since = e->since;
            item.doc = e->doc;
            out.push_back(std::move(item));
        }
    }
}

void LuaSandboxEnv::register_hook_payload_locked(std::string_view type_tag, LuaHookPayloadSpec spec) {
    auto it = std::ranges::find(hook_payloads_, type_tag, &decltype(hook_payloads_)::value_type::first);
    if (it == hook_payloads_.end()) {
        hook_payloads_.emplace_back(type_tag, std::move(spec));
    } else {
        it->second = std::move(spec);
    }
}

void LuaSandboxEnv::unregister_hook_payload_locked(std::string_view type_tag) {
    std::erase_if(hook_payloads_, [&](const auto& p) { return p.first == type_tag; });
}

const LuaHookPayloadSpec* LuaSandboxEnv::find_hook_payload_locked(std::string_view type_tag) const {
    const auto it = std::ranges::find(hook_payloads_, type_tag, &decltype(hook_payloads_)::value_type::first);
    return it == hook_payloads_.end() ? nullptr : &it->second;
}

void LuaSandboxEnv::set_mod_script_root_locked(std::string_view mod_id, std::string root_dir) {
    const std::string key(mod_id);
    if (root_dir.empty()) {
        mod_script_roots_.erase(key);
    } else {
        mod_script_roots_[key] = std::move(root_dir);
    }
}

std::string LuaSandboxEnv::mod_script_root_locked(std::string_view mod_id) const {
    const auto it = mod_script_roots_.find(std::string(mod_id));
    return (it != mod_script_roots_.end()) ? it->second : std::string{};
}

void LuaSandboxEnv::set_mod_capabilities_locked(std::string_view mod_id, uint32_t capabilities) {
    const std::string key(mod_id);
    mod_capabilities_[key] = capabilities;
    auto& ids = mod_capability_ids_[key];
    for (const auto& cid : core::ModManifest::capability_ids_from_mask(capabilities)) {
        ids.insert(cid);
    }
}

void LuaSandboxEnv::set_mod_capability_ids_locked(std::string_view mod_id,
                                                  const std::vector<std::string>& capability_ids) {
    const std::string key(mod_id);
    std::unordered_set<std::string> ids;
    uint32_t projected = mod_capabilities_locked(mod_id);
    for (const auto& raw : capability_ids) {
        const uint32_t flag = core::ModManifest::parse_capability_id_to_flag(raw);
        if (flag != ARK_CAP_NONE) projected |= flag;
        std::string norm = core::ModManifest::normalize_capability_id(raw);
        if (!norm.empty()) ids.insert(std::move(norm));
    }
    for (const auto& cid : core::ModManifest::capability_ids_from_mask(projected)) {
        ids.insert(cid);
    }
    mod_capabilities_[key] = projected;
    mod_capability_ids_[key] = std::move(ids);
}

void LuaSandboxEnv::set_mod_experimental_apis_locked(std::string_view mod_id, bool allowed) {
    mod_experimental_apis_[std::string(mod_id)] = allowed;
}

uint32_t LuaSandboxEnv::mod_capabilities_locked(std::string_view mod_id) const {
    const auto it = mod_capabilities_.find(std::string(mod_id));
    return (it != mod_capabilities_.end()) ? it->second : ARK_CAP_NONE;
}

bool LuaSandboxEnv::has_mod_capability_entry_locked(std::string_view mod_id) const {
    return mod_capabilities_.find(std::string(mod_id)) != mod_capabilities_.end();
}

bool LuaSandboxEnv::has_capability_id_locked(std::string_view mod_id,
                                             std::string_view capability_id) const {
    if (capability_id.empty()) return false;
    const uint32_t flag = core::ModManifest::parse_capability_id_to_flag(capability_id);
    if (flag != ARK_CAP_NONE && (mod_capabilities_locked(mod_id) & flag) == flag) {
        return true;
    }
    const std::string norm = core::ModManifest::normalize_capability_id(capability_id);
    if (norm.empty()) return false;
    const auto it = mod_capability_ids_.find(std::string(mod_id));
    return it != mod_capability_ids_.end() && it->second.contains(norm);
}

bool LuaSandboxEnv::allows_experimental_apis_locked(std::string_view mod_id) const {
    const auto it = mod_experimental_apis_.find(std::string(mod_id));
    return it != mod_experimental_apis_.end() && it->second;
}

bool LuaSandboxEnv::record_deprecated_warning_locked(std::string_view mod_id,
                                                     std::string_view full_api_name) {
    std::string key;
    key.reserve(mod_id.size() + 1 + full_api_name.size());
    key.append(mod_id);
    key.push_back('|');
    key.append(full_api_name);
    return deprecated_warned_.insert(std::move(key)).second;
}

} // namespace ark::runtime
