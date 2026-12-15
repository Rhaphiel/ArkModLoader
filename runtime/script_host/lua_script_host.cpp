#include "script_host/lua_script_host.hpp"

#include "ark/core/fs_utf8.hpp"
#include "host/reflect_host_port.hpp"

#include <algorithm>
#include <array>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <utility>

extern "C" {
#include "lauxlib.h"
#include "lua.h"
}

namespace ark::runtime {
namespace {
constexpr size_t kMib = 1024u * 1024u;
constexpr size_t kSystemMemory = 16 * kMib;
constexpr size_t kDefaultUserMemory = 16 * kMib;
constexpr std::string_view kManagerId = "ark.mod_manager";
}

void LuaScriptHost::set_embedded_manager_reader(EmbeddedScriptReader reader) {
    std::lock_guard lock(vm_mutex());
    embedded_manager_reader_ = reader;
}

LuaScriptHost::EmbeddedScriptReader LuaScriptHost::embedded_manager_reader() const {
    std::lock_guard lock(vm_mutex());
    return embedded_manager_reader_;
}

LuaScriptHost::LuaScriptHost(ScriptHostConfig config)
    : config_(std::move(config)),
      user_budget_(std::make_shared<LuaVmCore::MemoryBudget>()),
      system_vm_(std::make_shared<LuaVmCore>(kSystemMemory)) {
    std::lock_guard lock(vm_mutex());
    set_memory_limit_bytes(config_.max_vm_memory_bytes);
    init_vm_locked(*system_vm_);
}

LuaScriptHost::~LuaScriptHost() {
    std::lock_guard lock(vm_mutex());
    mod_interop_.clear_all(config_.mod_bus);
    sandbox_.reset_for_vm_close_locked();
    native_bridge_.clear_callbacks_on_vm_reset_locked();
    events_.clear_all_locked();
    debug_.reset_runtime_state_locked();
    user_vms_.clear();
    system_vm_->close_vm_locked();
}

bool LuaScriptHost::init_vm_locked(LuaVmCore& core) {
    static constexpr std::array<const char*, 2> kLockedMetas = {
        LuaSandboxEnv::kGatedFnMarkerMetaName,
        NativeLuaBridgeAdapter::kNativeLuaFnMarkerMetaName,
    };
    lua_State* L = core.open_vm_locked(
        this, kLockedMetas.data(), kLockedMetas.size(), &LuaSandboxEnv::lua_mod_identity_gc);
    if (!L) return false;

    auto* previous = std::exchange(selected_vm_, &core);
    lua_pushcfunction(L, [](lua_State* state) {
        auto* host = static_cast<LuaScriptHost*>(lua_touserdata(state, 1));
        host->sandbox_.init_template_locked(state, [host, state]() {
            host->native_bridge_.replay_namespaces_to_template_locked(state, host->sandbox_.ark_template_ref(state));
        });
        return 0;
    });
    lua_pushlightuserdata(L, this);
    const int status = lua_pcall(L, 1, 0, 0);
    selected_vm_ = previous;
    if (status == LUA_OK) return true;
    sandbox_.forget_vm_locked(L);
    core.close_vm_locked();
    return false;
}

std::shared_ptr<LuaVmCore> LuaScriptHost::find_vm_locked(std::string_view mod_id, bool create) {
    if (mod_id == kManagerId) return system_vm_;
    const std::string key(mod_id);
    if (const auto it = user_vms_.find(key); it != user_vms_.end()) return it->second;
    if (!create) return {};
    const auto limit = user_vm_limits_.find(key);
    auto core = std::make_shared<LuaVmCore>(limit == user_vm_limits_.end() ? kDefaultUserMemory : limit->second,
                                            user_budget_);
    if (!init_vm_locked(*core)) return {};
    user_vms_.emplace(key, core);
    return core;
}

std::shared_ptr<LuaVmCore> LuaScriptHost::find_vm_locked(const std::shared_ptr<LuaVmToken>& token) {
    if (!token) return {};
    if (system_vm_->token() == token) return system_vm_;
    for (const auto& [_, vm] : user_vms_) {
        if (vm->token() == token) return vm;
    }
    return {};
}

LuaScriptHost::ScopedVm::ScopedVm(LuaScriptHost& host, std::string_view mod_id, bool create)
    : ScopedVm(host, host.find_vm_locked(mod_id, create)) {}

LuaScriptHost::ScopedVm::ScopedVm(LuaScriptHost& host, const std::shared_ptr<LuaVmToken>& token)
    : ScopedVm(host, host.find_vm_locked(token)) {}

LuaScriptHost::ScopedVm::ScopedVm(LuaScriptHost& host, std::shared_ptr<LuaVmCore> vm)
    : host_(host), previous_(host.selected_vm_), current_(std::move(vm)) {
    if (!current_) return;
    host_.selected_vm_ = current_.get();
    if (auto* L = current_->state()) current_->token()->drain_locked(L);
}

LuaScriptHost::ScopedVm::~ScopedVm() {
    host_.selected_vm_ = previous_;
}

void LuaScriptHost::for_each_vm_state_locked(const std::function<void(lua_State*)>& visit) {
    if (auto* L = system_vm_->state()) visit(L);
    for (const auto& [_, vm] : user_vms_) {
        if (auto* L = vm->state()) visit(L);
    }
}

void LuaScriptHost::log(ArkLogLevel level, std::string_view msg) const {
    if (config_.logger) {
        config_.logger->log(level, "LuaHost", msg);
    }
}

/* --------------------------------------------------------------------------
 * ILuaBindingRegistrar
 * -------------------------------------------------------------------------- */

void LuaScriptHost::register_namespace(const LuaNamespaceSpec& spec) {
    std::lock_guard lock(vm_mutex());
    sandbox_.register_namespace_locked(vm().state(), spec);
}

void LuaScriptHost::register_custom_namespace_hook(std::string_view key, CustomNamespaceHook hook) {
    std::lock_guard lock(vm_mutex());
    sandbox_.register_custom_namespace_hook_locked(vm().state(), key, std::move(hook));
}

void LuaScriptHost::register_hook_payload(std::string_view type_tag, LuaHookPayloadSpec spec) {
    std::lock_guard lock(vm_mutex());
    sandbox_.register_hook_payload_locked(type_tag, std::move(spec));
}

std::optional<LuaHookPayloadSpec> LuaScriptHost::find_hook_payload(std::string_view type_tag) const {
    std::lock_guard lock(vm_mutex());
    const auto* payload = sandbox_.find_hook_payload_locked(type_tag);
    if (!payload) return std::nullopt;
    return *payload;
}

ServiceLocator& LuaScriptHost::services() noexcept {
    return config_.services ? *config_.services : owned_services_;
}

const ServiceLocator& LuaScriptHost::services() const noexcept {
    return config_.services ? *config_.services : owned_services_;
}

std::vector<LuaBindingMetaEntry> LuaScriptHost::list_bindings(std::string_view ns_filter) const {
    std::lock_guard lock(vm_mutex());
    std::vector<LuaBindingMetaEntry> out;
    sandbox_.append_builtin_bindings_locked(ns_filter, out);
    native_bridge_.append_native_bindings_locked(ns_filter, out);
    return out;
}

/* --------------------------------------------------------------------------
 * core::INativeLuaBridge (delegated to NativeLuaBridgeAdapter)
 * -------------------------------------------------------------------------- */

bool LuaScriptHost::register_native_lua_namespace(std::string_view owner_mod_id,
                                                  bool allow_first_party_ark_namespace,
                                                  const ArkNativeLuaNamespaceSpec& spec) {
    return native_bridge_.register_namespace(*this, owner_mod_id, allow_first_party_ark_namespace, spec);
}

bool LuaScriptHost::unregister_native_lua_namespace(std::string_view owner_mod_id,
                                                    std::string_view namespace_path) {
    return native_bridge_.unregister_namespace(*this, owner_mod_id, namespace_path);
}

void LuaScriptHost::unregister_native_lua_owner(std::string_view owner_mod_id) {
    native_bridge_.unregister_owner(*this, owner_mod_id);
}

ArkLuaTableHandle LuaScriptHost::lua_create_table(ArkLuaCallContext* call,
                                                  size_t array_hint,
                                                  size_t hash_hint) {
    return native_bridge_.create_table(*this, call, array_hint, hash_hint);
}

bool LuaScriptHost::lua_table_get_field(ArkLuaCallContext* call,
                                        ArkLuaTableHandle table,
                                        const char* key,
                                        ArkValue* out_val) {
    return native_bridge_.table_get_field(*this, call, table, key, out_val);
}

bool LuaScriptHost::lua_table_set_field(ArkLuaCallContext* call,
                                        ArkLuaTableHandle table,
                                        const char* key,
                                        const ArkValue* val) {
    return native_bridge_.table_set_field(*this, call, table, key, val);
}

bool LuaScriptHost::lua_table_get_index(ArkLuaCallContext* call,
                                        ArkLuaTableHandle table,
                                        int64_t index,
                                        ArkValue* out_val) {
    return native_bridge_.table_get_index(*this, call, table, index, out_val);
}

bool LuaScriptHost::lua_table_set_index(ArkLuaCallContext* call,
                                        ArkLuaTableHandle table,
                                        int64_t index,
                                        const ArkValue* val) {
    return native_bridge_.table_set_index(*this, call, table, index, val);
}

size_t LuaScriptHost::lua_table_length(ArkLuaCallContext* call, ArkLuaTableHandle table) {
    return native_bridge_.table_length(*this, call, table);
}

bool LuaScriptHost::lua_push_result(ArkLuaCallContext* call, const ArkValue* val) {
    return native_bridge_.push_result(*this, call, val);
}

void LuaScriptHost::lua_set_error(ArkLuaCallContext* call, const char* message) {
    native_bridge_.set_error(*this, call, message);
}

ArkLuaCallbackRef LuaScriptHost::lua_retain_callback(std::string_view owner_mod_id,
                                                     ArkLuaCallContext* call,
                                                     ArkLuaCallbackRef transient_ref) {
    return native_bridge_.retain_callback(*this, owner_mod_id, call, transient_ref);
}

bool LuaScriptHost::lua_invoke_callback(std::string_view owner_mod_id,
                                        ArkLuaCallbackRef cb_ref,
                                        ArkLuaInvokeSetupFn setup_args,
                                        void* setup_user_data) {
    return native_bridge_.invoke_callback_ex(
        *this, owner_mod_id, cb_ref, setup_args, setup_user_data, nullptr, nullptr);
}

void LuaScriptHost::lua_release_callback(std::string_view owner_mod_id,
                                         ArkLuaCallbackRef cb_ref) {
    native_bridge_.release_callback(*this, owner_mod_id, cb_ref);
}

bool LuaScriptHost::lua_table_foreach(ArkLuaCallContext* call,
                                      ArkLuaTableHandle table,
                                      ArkLuaTableEntryFn visitor,
                                      void* user_data) {
    return native_bridge_.table_foreach(*this, call, table, visitor, user_data);
}

bool LuaScriptHost::lua_invoke_callback_ex(std::string_view owner_mod_id,
                                           ArkLuaCallbackRef cb_ref,
                                           ArkLuaInvokeSetupFn setup_args,
                                           void* setup_user_data,
                                           ArkLuaInvokeResultFn handle_results,
                                           void* result_user_data) {
    return native_bridge_.invoke_callback_ex(
        *this, owner_mod_id, cb_ref, setup_args, setup_user_data, handle_results, result_user_data);
}

bool LuaScriptHost::register_native_lua_scene_role(std::string_view owner_mod_id,
                                                   bool allow_first_party_ark_namespace,
                                                   const ArkNativeLuaSceneRoleSpec& spec) {
    return native_bridge_.register_scene_role(*this, owner_mod_id, allow_first_party_ark_namespace, spec);
}

bool LuaScriptHost::unregister_native_lua_scene_role(std::string_view owner_mod_id,
                                                     std::string_view role_name) {
    return native_bridge_.unregister_scene_role(*this, owner_mod_id, role_name);
}

bool LuaScriptHost::register_native_lua_hook_payload(std::string_view owner_mod_id,
                                                     bool allow_first_party_ark_namespace,
                                                     const ArkNativeLuaHookPayloadSpec& spec) {
    return native_bridge_.register_hook_payload(*this, owner_mod_id, allow_first_party_ark_namespace, spec);
}

bool LuaScriptHost::unregister_native_lua_hook_payload(std::string_view owner_mod_id,
                                                       std::string_view type_tag) {
    return native_bridge_.unregister_hook_payload(*this, owner_mod_id, type_tag);
}

/* --------------------------------------------------------------------------
 * Integration Hooks & Scene Helpers
 * -------------------------------------------------------------------------- */

void LuaScriptHost::set_scene_hooks(SceneApiNameResolver name_resolver,
                                    CustomSceneProxyPusher proxy_pusher,
                                    CustomSceneCloser closer,
                                    CustomSceneAliveChecker alive_checker) {
    std::lock_guard lock(vm_mutex());
    scenes_.set_hooks(std::move(name_resolver), std::move(proxy_pusher),
                      std::move(closer), std::move(alive_checker));
}

void LuaScriptHost::set_descriptor_unregistrar(DescriptorUnregistrar unregistrar) {
    std::lock_guard lock(vm_mutex());
    descriptor_unregistrar_ = std::move(unregistrar);
}

void LuaScriptHost::release_custom_scene_type_refs(CustomSceneTypeSpec& spec) {
    ScopedVm selected(*this, spec.owner_mod_id);
    LuaSceneRegistry::release_type_refs(selected.state(), spec);
}

void LuaScriptHost::push_custom_scene_proxy(lua_State* L, std::string_view type_id, ArkNodeHandle root) {
    scenes_.push_custom_proxy(this, L, type_id, root);
}

bool LuaScriptHost::close_custom_scene(ArkNodeHandle root) {
    return scenes_.close_custom_scene(this, root);
}

bool LuaScriptHost::is_scene_handle_alive(std::string_view role, ArkNodeHandle bound_root) const {
    return scenes_.is_scene_handle_alive(this, role, bound_root);
}

/* --------------------------------------------------------------------------
 * Watchdog, DAP Debugger & Sandboxed REPL
 * -------------------------------------------------------------------------- */

void LuaScriptHost::reset_watchdog() {
    vm().arm_watchdog_locked(debug_.has_active_hooks_locked());
}

void LuaScriptHost::handle_debug_line_hook(lua_State* L, void* lua_debug_ptr) {
    debug_.handle_line_hook_locked(L, lua_debug_ptr, vm().current_exec_mod_id_locked());
}

LuaScriptHost::LuaEvalResult LuaScriptHost::eval_repl(std::string_view mod_id,
                                                      std::string_view code,
                                                      bool try_expression) {
    return debug_.eval_repl(*this, mod_id, code, try_expression);
}

std::vector<int> LuaScriptHost::set_debug_breakpoints(std::string_view source,
                                                      const std::vector<int>& lines) {
    std::lock_guard lock(vm_mutex());
    return debug_.set_breakpoints_locked(source, lines);
}

void LuaScriptHost::clear_debug_breakpoints(std::string_view source) {
    std::lock_guard lock(vm_mutex());
    debug_.clear_breakpoints_locked(source);
}

std::unordered_map<std::string, std::vector<int>> LuaScriptHost::list_debug_breakpoints() const {
    std::lock_guard lock(vm_mutex());
    return debug_.list_breakpoints_locked();
}

void LuaScriptHost::request_debug_step(bool enable) {
    std::lock_guard lock(vm_mutex());
    debug_.request_step_locked(enable);
}

void LuaScriptHost::set_debug_stop_callback(DebugStopCallback cb) {
    std::lock_guard lock(vm_mutex());
    debug_.set_stop_callback_locked(std::move(cb));
}

std::optional<LuaScriptHost::LuaDebugStopEvent> LuaScriptHost::last_debug_stop() const {
    std::lock_guard lock(vm_mutex());
    return debug_.last_stop_locked();
}

void LuaScriptHost::clear_debug_stop() {
    std::lock_guard lock(vm_mutex());
    debug_.clear_stop_locked();
}

/* --------------------------------------------------------------------------
 * Sandbox Policy, Lifecycle & Resource Accounting
 * -------------------------------------------------------------------------- */

void LuaScriptHost::set_sandbox_mode(ArkSandboxMode mode) {
    std::lock_guard lock(vm_mutex());
    config_.sandbox_mode = mode;
}

void LuaScriptHost::set_manager_bindings(HotReloadManager* manager, CrashGuard* crash_guard) {
    provide_service(manager);
    provide_service(crash_guard);
}

void LuaScriptHost::set_mod_capabilities(std::string_view mod_id, uint32_t capabilities) {
    std::lock_guard lock(vm_mutex());
    sandbox_.set_mod_capabilities_locked(mod_id, capabilities);
}

void LuaScriptHost::set_mod_capability_ids(std::string_view mod_id, const std::vector<std::string>& capability_ids) {
    std::lock_guard lock(vm_mutex());
    sandbox_.set_mod_capability_ids_locked(mod_id, capability_ids);
}

void LuaScriptHost::set_mod_experimental_apis(std::string_view mod_id, bool allowed) {
    std::lock_guard lock(vm_mutex());
    sandbox_.set_mod_experimental_apis_locked(mod_id, allowed);
}

uint32_t LuaScriptHost::mod_capabilities(std::string_view mod_id) const {
    std::lock_guard lock(vm_mutex());
    return sandbox_.mod_capabilities_locked(mod_id);
}

bool LuaScriptHost::has_mod_capability_entry(std::string_view mod_id) const {
    std::lock_guard lock(vm_mutex());
    return sandbox_.has_mod_capability_entry_locked(mod_id);
}

bool LuaScriptHost::has_capability(std::string_view mod_id, uint32_t cap) const {
    return (mod_capabilities(mod_id) & cap) == cap;
}

bool LuaScriptHost::has_capability_id(std::string_view mod_id, std::string_view capability_id) const {
    std::lock_guard lock(vm_mutex());
    return sandbox_.has_capability_id_locked(mod_id, capability_id);
}

bool LuaScriptHost::allows_experimental_apis(std::string_view mod_id) const {
    std::lock_guard lock(vm_mutex());
    return sandbox_.allows_experimental_apis_locked(mod_id);
}

void LuaScriptHost::warn_deprecated_api_once(std::string_view mod_id, std::string_view full_api_name) {
    std::lock_guard lock(vm_mutex());
    if (sandbox_.record_deprecated_warning_locked(mod_id, full_api_name)) {
        log(ARK_LOG_WARN,
            "Mod '" + std::string(mod_id) + "' invoked deprecated Lua API '" +
                std::string(full_api_name) + "' (see ADR-003)");
    }
}

size_t LuaScriptHost::deprecated_warning_count() const {
    std::lock_guard lock(vm_mutex());
    return sandbox_.deprecated_warning_count_locked();
}

void LuaScriptHost::set_mod_error_callback(ModErrorCallback cb) {
    std::lock_guard lock(vm_mutex());
    error_cb_ = std::move(cb);
}

LuaScriptHost::ModErrorCallback LuaScriptHost::error_callback() const {
    std::lock_guard lock(vm_mutex());
    return error_cb_;
}

void LuaScriptHost::reset_vm() {
    std::lock_guard lock(vm_mutex());
    scenes_.close_all_and_reset(this, nullptr);
    mod_interop_.clear_all(config_.mod_bus);
    events_.clear_all_locked();
    sandbox_.reset_for_vm_close_locked();
    native_bridge_.clear_callbacks_on_vm_reset_locked();
    debug_.reset_runtime_state_locked();
    user_vms_.clear();
    user_vm_limits_.clear();
    system_vm_ = std::make_shared<LuaVmCore>(kSystemMemory);
    user_budget_->peak.store(user_budget_->used.load());
    init_vm_locked(*system_vm_);
}

void LuaScriptHost::set_mod_memory_limit(std::string_view mod_id, uint32_t mib) {
    std::lock_guard lock(vm_mutex());
    if (mod_id != kManagerId) {
        const size_t limit = mib == 32 ? 32 * kMib : kDefaultUserMemory;
        user_vm_limits_.insert_or_assign(std::string(mod_id), limit);
        if (auto core = find_vm_locked(mod_id, false)) core->set_memory_limit_bytes(limit);
    }
}

void LuaScriptHost::remove_callbacks_for_mod(std::string_view mod_id) {
    std::lock_guard lock(vm_mutex());
    ScopedVm selected(*this, mod_id);
    lua_State* L = selected.state();
    scenes_.prune_mod(this, L, mod_id, descriptor_unregistrar_);
    if (L) vm().erase_mod_metrics_locked(mod_id);
    sandbox_.remove_mod_locked(L, mod_id);
    native_bridge_.prune_callbacks_for_caller_locked(L, mod_id);
    mod_interop_.prune_mod(config_.mod_bus, mod_id);
    events_.prune_mod_locked(L, mod_id);
    if (auto* reflect = service<IReflectHostPort>()) reflect->on_mod_unloaded(mod_id);
    sandbox_.forget_vm_locked(L);
    if (mod_id == kManagerId) {
        system_vm_ = std::make_shared<LuaVmCore>(kSystemMemory);
        init_vm_locked(*system_vm_);
    } else {
        user_vms_.erase(std::string(mod_id));
        user_vm_limits_.erase(std::string(mod_id));
    }
}

LuaScriptHost::ScopedModExecution::ScopedModExecution(LuaScriptHost* host,
                                                      std::string_view mod_id,
                                                      std::string_view phase,
                                                      bool is_frame) noexcept
    : host_(host), breadcrumb_(mod_id, phase), trace_(phase, mod_id) {
    if (host_ && !mod_id.empty()) {
        host_->vm().begin_mod_execution_locked(mod_id, phase, is_frame);
        active_ = true;
    }
}

LuaScriptHost::ScopedModExecution::~ScopedModExecution() noexcept {
    if (active_ && host_) {
        host_->vm().end_mod_execution_locked(had_error_);
        active_ = false;
    }
}

std::vector<ModResourceMetrics> LuaScriptHost::list_mod_metrics() const {
    std::lock_guard lock(vm_mutex());
    auto metrics = system_vm_->list_mod_metrics();
    for (const auto& [_, vm] : user_vms_) {
        auto own = vm->list_mod_metrics();
        metrics.insert(metrics.end(), std::make_move_iterator(own.begin()), std::make_move_iterator(own.end()));
    }
    std::sort(metrics.begin(), metrics.end(), [](const auto& a, const auto& b) { return a.mod_id < b.mod_id; });
    return metrics;
}

std::optional<ModResourceMetrics> LuaScriptHost::mod_metrics(std::string_view mod_id) const {
    std::lock_guard lock(vm_mutex());
    if (mod_id == kManagerId) return system_vm_->mod_metrics(mod_id);
    const auto it = user_vms_.find(std::string(mod_id));
    return it == user_vms_.end() ? std::nullopt : it->second->mod_metrics(mod_id);
}

bool LuaScriptHost::reset_mod_metrics(std::string_view mod_id) {
    std::lock_guard lock(vm_mutex());
    if (!mod_id.empty()) {
        if (auto core = find_vm_locked(mod_id, false)) return core->reset_mod_metrics(mod_id);
        return false;
    }
    bool reset = system_vm_->reset_mod_metrics();
    for (const auto& [_, vm] : user_vms_) reset |= vm->reset_mod_metrics();
    return reset;
}

int LuaScriptHost::ensure_mod_env_locked(std::string_view mod_id, int32_t priority) {
    auto* L = vm_state();
    if (!L || !lua_checkstack(L, 2)) return LUA_NOREF;
    struct Init {
        LuaScriptHost* host;
        std::string id;
        int32_t priority;
        int ref = LUA_NOREF;
    } init{this, std::string(mod_id), priority};
    lua_pushcfunction(L, [](lua_State* state) {
        auto& init = *static_cast<Init*>(lua_touserdata(state, 1));
        init.ref = init.host->sandbox_.ensure_mod_env_locked(state, init.host, init.id, init.priority);
        return 0;
    });
    lua_pushlightuserdata(L, &init);
    if (lua_pcall(L, 1, 0, 0) != LUA_OK) lua_pop(L, 1);
    return init.ref;
}

bool LuaScriptHost::execute_script(std::string_view mod_id,
                                   int32_t priority,
                                   std::string_view script_source,
                                   std::string* out_error) {
    std::lock_guard lock(vm_mutex());
    ScopedVm selected(*this, mod_id, true);
    lua_State* L = selected.state();
    if (!L) {
        if (out_error) *out_error = "Lua VM allocation or initialization failed";
        return false;
    }

    const std::string mod_id_str(mod_id);
    const int env_ref = ensure_mod_env_locked(mod_id_str, priority);
    if (env_ref == LUA_NOREF) {
        if (out_error) *out_error = "Lua environment allocation failed";
        return false;
    }
    const std::string chunk_name = "@" + mod_id_str;

    ScopedModExecution exec(this, mod_id_str, "lua.load", false);

    if (luaL_loadbufferx(L, script_source.data(), script_source.size(), chunk_name.c_str(), "t") != LUA_OK) {
        exec.mark_error();
        std::string err = lua_tostring(L, -1) ? lua_tostring(L, -1) : "Lua syntax error";
        lua_pop(L, 1);
        log(ARK_LOG_ERROR, "Script load failed (" + mod_id_str + "): " + err);
        if (out_error) *out_error = std::move(err);
        return false;
    }

    lua_rawgeti(L, LUA_REGISTRYINDEX, env_ref);
    if (!lua_setupvalue(L, -2, 1)) {
        lua_pop(L, 1);
    }

    reset_watchdog();
    if (lua_pcall(L, 0, 0, 0) != LUA_OK) {
        exec.mark_error();
        std::string err = lua_tostring(L, -1) ? lua_tostring(L, -1) : "Lua runtime error";
        lua_pop(L, 1);
        log(ARK_LOG_ERROR, "Script execution failed (" + mod_id_str + "): " + err);
        if (out_error) *out_error = std::move(err);
        return false;
    }

    return true;
}

bool LuaScriptHost::execute_file(std::string_view mod_id,
                                 int32_t priority,
                                 std::string_view file_path,
                                 std::string* out_error) {
    const std::filesystem::path script_path = core::path_from_utf8(file_path);
    std::ifstream ifs(script_path, std::ios::binary);
    if (!ifs) {
        std::string err = "Failed to open Lua script: " + std::string(file_path);
        if (out_error) *out_error = err;
        return false;
    }
    const std::filesystem::path parent_dir = script_path.parent_path();
    if (!parent_dir.empty()) {
        set_mod_script_root(mod_id, core::path_to_utf8(parent_dir));
    }
    std::ostringstream ss;
    ss << ifs.rdbuf();
    return execute_script(mod_id, priority, ss.str(), out_error);
}

/* --------------------------------------------------------------------------
 * Unified IDL Event Dispatch
 * -------------------------------------------------------------------------- */

void LuaScriptHost::subscribe_lua_event(idl::LuaEventSlot slot, int ref, std::string owner_mod_id,
                                        int32_t priority, core::EventFilter filter, bool intercept) {
    std::lock_guard lock(vm_mutex());
    events_.subscribe_locked(slot, ref, std::move(owner_mod_id), priority, std::move(filter), intercept);
}

size_t LuaScriptHost::lua_event_subscriber_count(idl::LuaEventSlot slot) const {
    std::lock_guard lock(vm_mutex());
    return events_.subscriber_count_locked(slot);
}

void LuaScriptHost::set_event_payload_pusher(idl::LuaEventSlot slot, LuaEventPayloadPusher pusher) {
    std::lock_guard lock(vm_mutex());
    events_.set_payload_pusher_locked(slot, std::move(pusher));
}

bool LuaScriptHost::dispatch_event_payload(idl::LuaEventSlot slot, const void* payload,
                                           const core::EventKeys& keys) {
    return events_.dispatch_payload(*this, slot, payload, keys);
}

void LuaScriptHost::dispatch_gl_ready() {
    (void)events_.dispatch_slot(*this, idl::LuaEventSlot::GlReady, nullptr, nullptr);
}

namespace {

struct SceneEventArguments {
    std::string_view name;
    ArkNodeHandle root;
};

void push_scene_event_arguments(lua_State* L, void* raw) {
    const auto& args = *static_cast<const SceneEventArguments*>(raw);
    lua_pushlstring(L, args.name.data(), args.name.size());
    lua_pushinteger(L, static_cast<lua_Integer>(args.root));
}

} // namespace

void LuaScriptHost::dispatch_scene_init(std::string_view scene_name, ArkNodeHandle root_handle,
                                        std::string_view node_id) {
    SceneEventArguments args{scene_name, root_handle};
    (void)events_.dispatch_slot(*this, idl::LuaEventSlot::SceneInit, &push_scene_event_arguments,
                                &args, {.scene_name = scene_name, .node_id = node_id});
}

void LuaScriptHost::dispatch_scene_enter(std::string_view scene_name, ArkNodeHandle root_handle,
                                         std::string_view node_id) {
    {
        std::lock_guard lock(vm_mutex());
        scenes_.record_scene_enter(scene_name, root_handle);
    }
    SceneEventArguments args{scene_name, root_handle};
    (void)events_.dispatch_slot(*this, idl::LuaEventSlot::SceneEnter, &push_scene_event_arguments,
                                &args, {.scene_name = scene_name, .node_id = node_id});
}

void LuaScriptHost::dispatch_scene_exit(std::string_view scene_name, ArkNodeHandle root_handle,
                                        std::string_view node_id) {
    bool retire_custom = false;
    {
        std::lock_guard lock(vm_mutex());
        if (root_handle != kInvalidNodeHandle && scenes_.is_active_custom(root_handle)) {
            retire_custom = true;
        } else {
            scenes_.record_scene_exit(scene_name, root_handle);
        }
    }
    if (retire_custom) {
        // Externally replaced custom scene (e.g. Director::replaceScene(GameLoadingScene)):
        // invoke its registered on_exit callback and let close_custom_scene emit SceneExit once.
        std::lock_guard lock(vm_mutex());
        (void)scenes_.close_custom_scene(this, root_handle);
        return;
    }
    SceneEventArguments args{scene_name, root_handle};
    (void)events_.dispatch_slot(*this, idl::LuaEventSlot::SceneExit, &push_scene_event_arguments,
                                &args, {.scene_name = scene_name, .node_id = node_id});
}

void LuaScriptHost::dispatch_frame(float dt) {
    core::ScopedTraceSection frame_trace("ark.lua.frame");
    (void)events_.dispatch_payload(*this, idl::LuaEventSlot::FrameTick, &dt);

    std::vector<std::pair<std::string, std::string>> errors;
    ModErrorCallback err_cb;
    {
        std::lock_guard lock(vm_mutex());
        const auto custom_roots = scenes_.active_custom_roots();
        if (custom_roots.empty()) return;
        err_cb = error_cb_;
        for (const auto root : custom_roots) {
            const auto target = scenes_.resolve_update_target(root);
            if (!target) continue;
            ScopedVm selected(*this, target->owner_mod_id);
            lua_State* L = selected.state();
            if (!L) continue;
            ScopedModExecution exec(this, target->owner_mod_id, "lua.custom_scene.on_update", true);
            lua_rawgeti(L, LUA_REGISTRYINDEX, target->on_update_ref);
            push_custom_scene_proxy(L, target->type_id, root);
            lua_pushnumber(L, static_cast<lua_Number>(dt));
            reset_watchdog();
            if (lua_pcall(L, 2, 0, 0) != LUA_OK) {
                exec.mark_error();
                const char* err = lua_tostring(L, -1);
                std::string emsg = err ? err : "custom scene on_update error";
                log(ARK_LOG_ERROR, "custom scene on_update error (" + target->type_id + "): " + emsg);
                lua_pop(L, 1);
                errors.emplace_back(target->owner_mod_id, std::move(emsg));
            }
        }
    }
    if (err_cb) {
        for (const auto& [mid, emsg] : errors) err_cb(mid, emsg, false);
    }
}

bool LuaScriptHost::dispatch_anomaly_event(std::string_view class_name, size_t slot_index, float dt) {
    struct Args {
        std::string_view cls;
        size_t slot;
        float dt;
    } args{class_name, slot_index, dt};
    return events_.dispatch_slot(
        *this,
        idl::LuaEventSlot::AnomalyEvent,
        [](lua_State* L, void* raw) {
            const auto* a = static_cast<const Args*>(raw);
            lua_pushlstring(L, a->cls.data(), a->cls.size());
            lua_pushinteger(L, static_cast<lua_Integer>(a->slot));
            lua_pushnumber(L, static_cast<lua_Number>(a->dt));
        },
        &args);
}

/* --------------------------------------------------------------------------
 * Memory & Status Queries
 * -------------------------------------------------------------------------- */

void LuaScriptHost::collect_garbage() {
    std::lock_guard lock(vm_mutex());
    system_vm_->collect_garbage();
    for (const auto& [_, vm] : user_vms_) vm->collect_garbage();
}

size_t LuaScriptHost::vm_memory_bytes() const {
    return system_vm_->memory_bytes() + user_budget_->used.load(std::memory_order_relaxed);
}

size_t LuaScriptHost::vm_peak_memory_bytes() const {
    return system_vm_->peak_memory_bytes() + user_budget_->peak.load(std::memory_order_relaxed);
}

size_t LuaScriptHost::mod_env_count() const {
    std::lock_guard lock(vm_mutex());
    return sandbox_.mod_env_count_locked();
}

void LuaScriptHost::set_memory_limit_bytes(size_t max_bytes) {
    user_budget_->limit.store(max_bytes > kSystemMemory ? max_bytes - kSystemMemory : max_bytes,
                              std::memory_order_relaxed);
}

} // namespace ark::runtime
