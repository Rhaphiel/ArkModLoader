#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "host/lua_binding_registrar.hpp"

struct lua_State;

namespace ark::runtime {

class LuaScriptHost;

/**
 * Cohesive per-mod Lua sandbox & binding environment:
 *  - Owns per-mod isolated `_ENV` tables, lazy read-only `ark` proxy caches,
 *    C-closure upvalue identity records, and the shared `ark` template registry ref.
 *  - Owns declarative `LuaNamespaceSpec` storage, custom namespace hooks,
 *    capability/stability gates, and hook payload codecs.
 */
class LuaSandboxEnv {
public:
    using CustomNamespaceHook = ILuaBindingRegistrar::CustomNamespaceHook;

    static constexpr const char* kGatedFnMarkerMetaName = "ark.gated_fn_marker";

    static int lua_mod_identity_gc(lua_State* L);

    /* Template lifecycle (caller holds VM mutex) */
    void init_template_locked(lua_State* L, const std::function<void()>& replay_native_namespaces);
    void reset_for_vm_close_locked();
    void forget_vm_locked(lua_State* L);

    /* Per-mod environment & isolation (caller holds VM mutex) */
    int ensure_mod_env_locked(lua_State* L,
                              LuaScriptHost* host,
                              const std::string& mod_id,
                              int32_t priority);
    void remove_mod_locked(lua_State* L, std::string_view mod_id);
    void invalidate_mod_ark_cache_locked(lua_State* L, std::string_view top_key);
    [[nodiscard]] size_t mod_env_count_locked() const noexcept { return mod_envs_.size(); }
    [[nodiscard]] int ark_template_ref(lua_State* L) const noexcept;

    /* Declarative namespaces & hooks (caller holds VM mutex) */
    void register_namespace_locked(lua_State* L, const LuaNamespaceSpec& spec);
    void register_custom_namespace_hook_locked(lua_State* L,
                                               std::string_view key,
                                               CustomNamespaceHook hook);
    [[nodiscard]] bool has_builtin_namespace_locked(std::string_view path) const;
    void append_builtin_bindings_locked(std::string_view ns_filter,
                                        std::vector<LuaBindingMetaEntry>& out) const;

    /* Hook payload codecs (caller holds VM mutex) */
    void register_hook_payload_locked(std::string_view type_tag, LuaHookPayloadSpec spec);
    void unregister_hook_payload_locked(std::string_view type_tag);
    [[nodiscard]] const LuaHookPayloadSpec* find_hook_payload_locked(std::string_view type_tag) const;

    /* Capability & ADR-003/ADR-004 stability & capability policy (caller holds VM mutex) */
    void set_mod_script_root_locked(std::string_view mod_id, std::string root_dir);
    [[nodiscard]] std::string mod_script_root_locked(std::string_view mod_id) const;
    void set_mod_capabilities_locked(std::string_view mod_id, uint32_t capabilities);
    void set_mod_capability_ids_locked(std::string_view mod_id,
                                       const std::vector<std::string>& capability_ids);
    void set_mod_experimental_apis_locked(std::string_view mod_id, bool allowed);
    [[nodiscard]] uint32_t mod_capabilities_locked(std::string_view mod_id) const;
    [[nodiscard]] bool has_mod_capability_entry_locked(std::string_view mod_id) const;
    [[nodiscard]] bool has_capability_id_locked(std::string_view mod_id,
                                                std::string_view capability_id) const;
    [[nodiscard]] bool allows_experimental_apis_locked(std::string_view mod_id) const;
    [[nodiscard]] bool record_deprecated_warning_locked(std::string_view mod_id,
                                                        std::string_view full_api_name);
    [[nodiscard]] size_t deprecated_warning_count_locked() const noexcept { return deprecated_warned_.size(); }

private:
    struct OwnedFunctionSpec {
        std::string namespace_path;
        std::string name;
        std::string full_name;
        std::string signature;
        std::string since;
        std::string doc;
        LuaFunctionSpec spec{};
    };

    struct OwnedNamespaceRecord {
        std::string path;
        std::string since;
        std::string doc;
        std::vector<const OwnedFunctionSpec*> functions;
    };

    struct ModEnvRecord {
        lua_State* state = nullptr;
        int env_ref = -2; /* LUA_NOREF */
        int ark_cache_ref = -2; /* LUA_NOREF: per-mod lazy `ark` proxy cache */
        std::shared_ptr<void> identity_handle; /* owns lua_bind::ModIdentity */
        int32_t* priority_slot = nullptr;      /* points into identity_handle->priority */
    };

    void apply_namespace_to_template_locked(lua_State* L, const OwnedNamespaceRecord& ns);

    std::unordered_map<lua_State*, int> ark_templates_;
    std::deque<OwnedFunctionSpec> owned_fn_specs_;
    std::vector<OwnedNamespaceRecord> registered_namespaces_;
    std::vector<std::pair<std::string, CustomNamespaceHook>> custom_namespace_hooks_;
    std::vector<std::pair<std::string, LuaHookPayloadSpec>> hook_payloads_;
    std::unordered_map<std::string, ModEnvRecord> mod_envs_;
    std::unordered_map<std::string, std::string> mod_script_roots_;
    std::unordered_map<std::string, uint32_t> mod_capabilities_;
    std::unordered_map<std::string, std::unordered_set<std::string>> mod_capability_ids_;
    std::unordered_map<std::string, bool> mod_experimental_apis_;
    std::unordered_set<std::string> deprecated_warned_;
};

} // namespace ark::runtime
