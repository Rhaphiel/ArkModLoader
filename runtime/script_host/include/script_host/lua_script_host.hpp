#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "ark/core/crash_breadcrumb.hpp"
#include "ark/core/hal.hpp"
#include "ark/core/native_lua_bridge.hpp"
#include "ark/core/trace_marker.hpp"
#include "host/generated/ark_events.generated.hpp"
#include "host/lua_binding_registrar.hpp"
#include "host/node_handle.hpp"
#include "host/script_debug_port.hpp"
#include "host/script_engine.hpp"
#include "script_host/lua_debug_session.hpp"
#include "script_host/lua_event_dispatcher.hpp"
#include "script_host/lua_mod_interop_registry.hpp"
#include "script_host/lua_sandbox_env.hpp"
#include "script_host/lua_scene_registry.hpp"
#include "script_host/lua_vm_core.hpp"
#include "script_host/native_lua_bridge_adapter.hpp"

struct lua_State;

namespace ark::core {
class ModBus;
} // namespace ark::core

namespace ark::runtime {

class HotReloadManager;
class CrashGuard;

/**
 * Lean host configuration for LuaScriptHost.
 *
 * Domain services self-register via `IRuntimeModule::register_lua(ILuaBindingRegistrar&)`
 * using type-safe `provide_service<T>()` + declarative `register_namespace()`.
 */
struct ScriptHostConfig {
    core::ModBus* mod_bus = nullptr;
    core::ILogger* logger = nullptr;
    ServiceLocator* services = nullptr; /* Shared ModuleRegistry locator; null uses internal fallback */
    ArkSandboxMode sandbox_mode = ARK_SANDBOX_STANDARD;
    size_t max_vm_memory_bytes = 96u * 1024u * 1024u;
    std::string build_id;
    std::string loader_version;
};

/**
 * Sandboxed Lua 5.4.7 Script Runtime Coordinator (ADR-001 single VM, decomposed).
 *
 * Composes seven cohesive single-responsibility components with zero `friend`
 * declarations, zero domain-service headers/forward-declarations, and zero exposed
 * mutable internal containers:
 *  - `LuaVmCore`: `lua_State*`, bounded OOM allocator, watchdog, VM mutex, resource metrics.
 *  - `LuaSandboxEnv`: per-mod `_ENV`, lazy read-only `ark` proxy, capability/stability gates.
 *  - `LuaEventDispatcher`: IDL descriptor-driven COW event channels & domain-free payload pushers.
 *  - `LuaSceneRegistry`: primary scene stack & custom scenes.
 *  - `LuaModInteropRegistry`: per-mod `ark.dispatch` endpoint ownership.
 *  - `LuaDebugSession`: sandboxed REPL & DAP breakpoints/step/stack inspection.
 *  - `NativeLuaBridgeAdapter`: C-ABI v2.0 (`ark:lua_bridge`) native extension Lua bridge.
 */
class LuaScriptHost : public IScriptEngine,
                      public IScriptDebugPort,
                      public ILuaBindingRegistrar,
                      public core::INativeLuaBridge {
public:
    /* Public type aliases preserved for callers & IPC/DAP integration */
    using CustomSceneTypeSpec = ark::runtime::CustomSceneTypeSpec;
    using ActiveCustomScene = ark::runtime::ActiveCustomScene;
    using LuaEvalResult = ark::runtime::LuaEvalResult;
    using LuaDebugFrame = ark::runtime::LuaDebugFrame;
    using LuaDebugVariable = ark::runtime::LuaDebugVariable;
    using LuaDebugStopEvent = ark::runtime::LuaDebugStopEvent;
    using DebugStopCallback = LuaDebugSession::DebugStopCallback;
    using LuaEventPayloadPusher = LuaEventDispatcher::PayloadPusher;
    using SceneApiNameResolver = LuaSceneRegistry::SceneApiNameResolver;
    using CustomSceneProxyPusher = LuaSceneRegistry::CustomSceneProxyPusher;
    using CustomSceneCloser = LuaSceneRegistry::CustomSceneCloser;
    using CustomSceneAliveChecker = LuaSceneRegistry::CustomSceneAliveChecker;
    using DescriptorUnregistrar = LuaSceneRegistry::DescriptorUnregistrar;
    using ModErrorCallback = std::function<void(std::string_view mod_id, std::string_view error, bool fatal)>;

    explicit LuaScriptHost(ScriptHostConfig config = {});
    ~LuaScriptHost() override;

    LuaScriptHost(const LuaScriptHost&) = delete;
    LuaScriptHost& operator=(const LuaScriptHost&) = delete;

    /* IScriptEngine */
    void set_sandbox_mode(ArkSandboxMode mode) override;
    void set_mod_script_root(std::string_view mod_id, std::string_view root_dir) {
        std::lock_guard lock(vm_mutex());
        sandbox_.set_mod_script_root_locked(mod_id, std::string(root_dir));
    }
    [[nodiscard]] std::string mod_script_root(std::string_view mod_id) const {
        std::lock_guard lock(vm_mutex());
        return sandbox_.mod_script_root_locked(mod_id);
    }
    using EmbeddedScriptReader = bool (*)(std::string_view, std::string&);
    void set_embedded_manager_reader(EmbeddedScriptReader reader);
    [[nodiscard]] EmbeddedScriptReader embedded_manager_reader() const;
    void set_mod_capabilities(std::string_view mod_id, uint32_t capabilities) override;
    void set_mod_capability_ids(std::string_view mod_id,
                                const std::vector<std::string>& capability_ids) override;
    void set_mod_experimental_apis(std::string_view mod_id, bool allowed) override;
    void reset_vm() override;
    void set_mod_memory_limit(std::string_view mod_id, uint32_t mib) override;
    void remove_callbacks_for_mod(std::string_view mod_id) override;
    void collect_garbage() override;
    [[nodiscard]] size_t vm_memory_bytes() const override;
    [[nodiscard]] std::vector<ModResourceMetrics> list_mod_metrics() const override;
    [[nodiscard]] std::optional<ModResourceMetrics> mod_metrics(std::string_view mod_id) const override;
    bool reset_mod_metrics(std::string_view mod_id = {}) override;
    bool execute_file(std::string_view mod_id,
                      int32_t priority,
                      std::string_view file_path,
                      std::string* out_error = nullptr) override;

    /**
     * RAII per-mod execution accounting & signal-safe crash breadcrumb guard.
     * Caller MUST hold `vm_mutex()` for the lifetime of this guard.
     */
    class ScopedModExecution {
    public:
        ScopedModExecution(LuaScriptHost* host,
                           std::string_view mod_id,
                           std::string_view phase,
                           bool is_frame = false) noexcept;
        ~ScopedModExecution() noexcept;

        ScopedModExecution(const ScopedModExecution&) = delete;
        ScopedModExecution& operator=(const ScopedModExecution&) = delete;

        void mark_error() noexcept { had_error_ = true; }

    private:
        LuaScriptHost* host_ = nullptr;
        core::CrashBreadcrumb::Scope breadcrumb_;
        core::ScopedTraceSection trace_;
        bool active_ = false;
        bool had_error_ = false;
    };

    // Select the registry that owns a reference. The caller holds vm_mutex().
    class ScopedVm {
    public:
        ScopedVm(LuaScriptHost& host, std::string_view mod_id, bool create = false);
        ScopedVm(LuaScriptHost& host, const std::shared_ptr<bool>& token);
        ~ScopedVm();
        ScopedVm(const ScopedVm&) = delete;
        ScopedVm& operator=(const ScopedVm&) = delete;
        [[nodiscard]] lua_State* state() const noexcept { return current_ ? current_->state() : nullptr; }
    private:
        LuaScriptHost& host_;
        LuaVmCore* previous_;
        std::shared_ptr<LuaVmCore> current_;
    };

    /* ILuaBindingRegistrar */
    void register_namespace(const LuaNamespaceSpec& spec) override;
    void register_custom_namespace_hook(std::string_view key, CustomNamespaceHook hook) override;
    void register_hook_payload(std::string_view type_tag, LuaHookPayloadSpec spec) override;
    [[nodiscard]] std::optional<LuaHookPayloadSpec> find_hook_payload(std::string_view type_tag) const;
    [[nodiscard]] ServiceLocator& services() noexcept override;
    [[nodiscard]] const ServiceLocator& services() const noexcept override;
    [[nodiscard]] std::vector<LuaBindingMetaEntry> list_bindings(
        std::string_view ns_filter = {}) const override;

    /* core::INativeLuaBridge */
    bool register_native_lua_namespace(std::string_view owner_mod_id,
                                       bool allow_first_party_ark_namespace,
                                       const ArkNativeLuaNamespaceSpec& spec) override;
    bool unregister_native_lua_namespace(std::string_view owner_mod_id,
                                         std::string_view namespace_path) override;
    void unregister_native_lua_owner(std::string_view owner_mod_id) override;
    ArkLuaTableHandle lua_create_table(ArkLuaCallContext* call,
                                       size_t array_hint,
                                       size_t hash_hint) override;
    bool lua_table_get_field(ArkLuaCallContext* call,
                             ArkLuaTableHandle table,
                             const char* key,
                             ArkValue* out_val) override;
    bool lua_table_set_field(ArkLuaCallContext* call,
                             ArkLuaTableHandle table,
                             const char* key,
                             const ArkValue* val) override;
    bool lua_table_get_index(ArkLuaCallContext* call,
                             ArkLuaTableHandle table,
                             int64_t index,
                             ArkValue* out_val) override;
    bool lua_table_set_index(ArkLuaCallContext* call,
                             ArkLuaTableHandle table,
                             int64_t index,
                             const ArkValue* val) override;
    size_t lua_table_length(ArkLuaCallContext* call, ArkLuaTableHandle table) override;
    bool lua_push_result(ArkLuaCallContext* call, const ArkValue* val) override;
    void lua_set_error(ArkLuaCallContext* call, const char* message) override;
    ArkLuaCallbackRef lua_retain_callback(std::string_view owner_mod_id,
                                          ArkLuaCallContext* call,
                                          ArkLuaCallbackRef transient_ref) override;
    bool lua_invoke_callback(std::string_view owner_mod_id,
                             ArkLuaCallbackRef cb_ref,
                             ArkLuaInvokeSetupFn setup_args,
                             void* setup_user_data) override;
    void lua_release_callback(std::string_view owner_mod_id,
                              ArkLuaCallbackRef cb_ref) override;
    bool lua_table_foreach(ArkLuaCallContext* call,
                           ArkLuaTableHandle table,
                           ArkLuaTableEntryFn visitor,
                           void* user_data) override;
    bool lua_invoke_callback_ex(std::string_view owner_mod_id,
                                ArkLuaCallbackRef cb_ref,
                                ArkLuaInvokeSetupFn setup_args,
                                void* setup_user_data,
                                ArkLuaInvokeResultFn handle_results,
                                void* result_user_data) override;
    bool register_native_lua_scene_role(std::string_view owner_mod_id,
                                        bool allow_first_party_ark_namespace,
                                        const ArkNativeLuaSceneRoleSpec& spec) override;
    bool unregister_native_lua_scene_role(std::string_view owner_mod_id,
                                          std::string_view role_name) override;
    bool register_native_lua_hook_payload(std::string_view owner_mod_id,
                                          bool allow_first_party_ark_namespace,
                                          const ArkNativeLuaHookPayloadSpec& spec) override;
    bool unregister_native_lua_hook_payload(std::string_view owner_mod_id,
                                            std::string_view type_tag) override;

    /* Script execution & runtime controls */
    void set_manager_bindings(HotReloadManager* manager, CrashGuard* crash_guard);
    [[nodiscard]] uint32_t mod_capabilities(std::string_view mod_id) const;
    [[nodiscard]] bool has_mod_capability_entry(std::string_view mod_id) const;
    [[nodiscard]] bool has_capability(std::string_view mod_id, uint32_t cap) const;
    [[nodiscard]] bool has_capability_id(std::string_view mod_id, std::string_view capability_id) const;
    [[nodiscard]] bool allows_experimental_apis(std::string_view mod_id) const;
    void warn_deprecated_api_once(std::string_view mod_id, std::string_view full_api_name);
    [[nodiscard]] size_t deprecated_warning_count() const;
    void release_registry_ref(const std::shared_ptr<bool>& token, int ref);
    void set_mod_error_callback(ModErrorCallback cb);

    [[nodiscard]] size_t vm_peak_memory_bytes() const override;
    [[nodiscard]] size_t mod_env_count() const;
    void set_memory_limit_bytes(size_t max_bytes);

    bool execute_script(std::string_view mod_id,
                        int32_t priority,
                        std::string_view script_source,
                        std::string* out_error = nullptr);
    int ensure_mod_env_locked(std::string_view mod_id, int32_t priority);

    /* Sandboxed Lua REPL & DAP debugging controls (`IScriptDebugPort`) */
    LuaEvalResult eval_repl(std::string_view mod_id,
                            std::string_view code,
                            bool try_expression = true) override;
    std::vector<int> set_debug_breakpoints(std::string_view source, const std::vector<int>& lines) override;
    void clear_debug_breakpoints(std::string_view source = {}) override;
    [[nodiscard]] std::unordered_map<std::string, std::vector<int>> list_debug_breakpoints() const override;
    void request_debug_step(bool enable = true) override;
    void set_debug_stop_callback(DebugStopCallback cb) override;
    [[nodiscard]] std::optional<LuaDebugStopEvent> last_debug_stop() const override;
    void clear_debug_stop() override;
    void handle_debug_line_hook(lua_State* L, void* lua_debug_ptr);

    /* Domain-free IDL event registration & dispatch */
    void subscribe_lua_event(idl::LuaEventSlot slot, int ref, std::string owner_mod_id,
                             int32_t priority = 0, core::EventFilter filter = {}, bool intercept = false);
    [[nodiscard]] size_t lua_event_subscriber_count(idl::LuaEventSlot slot) const;
    void set_event_payload_pusher(idl::LuaEventSlot slot, LuaEventPayloadPusher pusher);
    bool dispatch_event_payload(idl::LuaEventSlot slot, const void* payload, const core::EventKeys& keys = {});

    void dispatch_gl_ready();
    void dispatch_scene_init(std::string_view scene_name, ArkNodeHandle root_handle, std::string_view node_id = {});
    void dispatch_scene_enter(std::string_view scene_name, ArkNodeHandle root_handle, std::string_view node_id = {});
    void dispatch_scene_exit(std::string_view scene_name, ArkNodeHandle root_handle, std::string_view node_id = {});
    void dispatch_frame(float dt);
    bool dispatch_anomaly_event(std::string_view class_name, size_t slot_index, float dt);

    [[nodiscard]] bool is_scene_handle_alive(std::string_view role, ArkNodeHandle bound_root) const;

    /* Integration hooks */
    void set_scene_hooks(SceneApiNameResolver name_resolver,
                         CustomSceneProxyPusher proxy_pusher,
                         CustomSceneCloser closer,
                         CustomSceneAliveChecker alive_checker);
    void set_descriptor_unregistrar(DescriptorUnregistrar unregistrar);

    /* Public runtime accessors */
    [[nodiscard]] ArkSandboxMode sandbox_mode() const noexcept { return config_.sandbox_mode; }
    [[nodiscard]] const std::string& build_id() const noexcept override { return config_.build_id; }
    [[nodiscard]] const std::string& loader_version() const noexcept override { return config_.loader_version; }
    [[nodiscard]] core::ModBus* mod_bus() const noexcept { return config_.mod_bus; }
    [[nodiscard]] core::ILogger* logger() const noexcept { return config_.logger; }
    [[nodiscard]] std::recursive_mutex& vm_mutex() const noexcept { return vm_mutex_; }
    [[nodiscard]] lua_State* vm_state() const noexcept { return vm().state(); }
    [[nodiscard]] const std::shared_ptr<bool>& vm_token() const noexcept { return vm().token(); }
    void for_each_vm_state_locked(const std::function<void(lua_State*)>& visit);
    [[nodiscard]] ModErrorCallback error_callback() const;

    /* Cohesive component accessors (zero raw mutable internal containers) */
    [[nodiscard]] LuaVmCore& vm() noexcept { return selected_vm_ ? *selected_vm_ : *system_vm_; }
    [[nodiscard]] const LuaVmCore& vm() const noexcept { return selected_vm_ ? *selected_vm_ : *system_vm_; }
    [[nodiscard]] LuaSandboxEnv& sandbox() noexcept { return sandbox_; }
    [[nodiscard]] const LuaSandboxEnv& sandbox() const noexcept { return sandbox_; }
    [[nodiscard]] LuaEventDispatcher& events() noexcept { return events_; }
    [[nodiscard]] const LuaEventDispatcher& events() const noexcept { return events_; }
    [[nodiscard]] LuaSceneRegistry& scenes() noexcept { return scenes_; }
    [[nodiscard]] const LuaSceneRegistry& scenes() const noexcept { return scenes_; }
    [[nodiscard]] LuaModInteropRegistry& mod_interop() noexcept { return mod_interop_; }
    [[nodiscard]] const LuaModInteropRegistry& mod_interop() const noexcept { return mod_interop_; }
    [[nodiscard]] LuaDebugSession& debug() noexcept { return debug_; }
    [[nodiscard]] const LuaDebugSession& debug() const noexcept { return debug_; }

    void reset_watchdog();
    void log(ArkLogLevel level, std::string_view msg) const;
    void release_custom_scene_type_refs(CustomSceneTypeSpec& spec);
    void push_custom_scene_proxy(lua_State* L, std::string_view type_id, ArkNodeHandle root);
    bool close_custom_scene(ArkNodeHandle root);

private:
    bool init_vm_locked(LuaVmCore& vm);
    std::shared_ptr<LuaVmCore> find_vm_locked(std::string_view mod_id, bool create);
    std::shared_ptr<LuaVmCore> find_vm_locked(const std::shared_ptr<bool>& token);

    ScriptHostConfig config_;
    ServiceLocator owned_services_;
    mutable std::recursive_mutex vm_mutex_;
    std::shared_ptr<LuaVmCore::MemoryBudget> user_budget_;
    std::shared_ptr<LuaVmCore> system_vm_;
    std::unordered_map<std::string, std::shared_ptr<LuaVmCore>> user_vms_;
    std::unordered_map<std::string, size_t> user_vm_limits_;
    LuaVmCore* selected_vm_ = nullptr;
    LuaSandboxEnv sandbox_;
    EmbeddedScriptReader embedded_manager_reader_ = nullptr;
    LuaEventDispatcher events_;
    LuaSceneRegistry scenes_;
    LuaModInteropRegistry mod_interop_;
    LuaDebugSession debug_;
    NativeLuaBridgeAdapter native_bridge_;
    DescriptorUnregistrar descriptor_unregistrar_;
    ModErrorCallback error_cb_;
};

} // namespace ark::runtime
