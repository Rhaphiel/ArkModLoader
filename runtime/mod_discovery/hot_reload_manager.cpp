#include "mod_discovery/hot_reload_internal.hpp"
#include "mod_discovery/reload_plan.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <unordered_set>
#include <utility>

#include "ark/core/crash_breadcrumb.hpp"
#include "ark/core/crypto.hpp"
#include "ark/core/fs_utf8.hpp"
#include "data/private_native_dcl.hpp"
#include "host/native_extension_lifecycle.hpp"
#include "host/registry_port.hpp"
#include "wasm_host/wasm_host_port.hpp"

namespace ark::runtime {

namespace fs = std::filesystem;

namespace hot_reload_detail {

uint64_t next_archive_stage_seq() noexcept {
    static std::atomic<uint64_t> seq{1};
    return seq.fetch_add(1, std::memory_order_relaxed);
}

bool is_strictly_inside_root(const fs::path& target_canon, const fs::path& root_canon) {
    const std::string root_str = core::path_to_generic_utf8(root_canon);
    const std::string target_str = core::path_to_generic_utf8(target_canon);
    return !root_str.empty() &&
           target_str.size() > root_str.size() + 1 &&
           target_str.compare(0, root_str.size(), root_str) == 0 &&
           target_str[root_str.size()] == '/';
}

void prune_empty_ancestors(fs::path dir, const fs::path& root_canon) {
    std::error_code ec;
    while (!dir.empty()) {
        const fs::path canon = fs::weakly_canonical(dir, ec);
        if (ec || !is_strictly_inside_root(canon, root_canon)) break;
        if (!fs::is_directory(canon, ec) || !fs::is_empty(canon, ec)) break;
        fs::remove(canon, ec);
        if (ec) break;
        dir = dir.parent_path();
    }
}

bool paths_refer_to_same_dir(const fs::path& a, const fs::path& b) {
    if (a.empty() || b.empty()) return false;
    std::error_code ec_a;
    std::error_code ec_b;
    const fs::path ca = fs::weakly_canonical(a, ec_a);
    const fs::path cb = fs::weakly_canonical(b, ec_b);
    if (!ec_a && !ec_b) return ca == cb;
    return a.lexically_normal() == b.lexically_normal();
}

using PersistenceResult = core::Result<std::monostate>;

PersistenceResult io_failure(std::string message) {
    return PersistenceResult::failure({core::ErrorCode::IoError, std::move(message)});
}

std::string format_utc_stamp_compact() {
    const auto now = std::chrono::system_clock::now();
    const std::time_t t = std::chrono::system_clock::to_time_t(now);
    std::tm tm_utc{};
#ifdef _WIN32
    gmtime_s(&tm_utc, &t);
#else
    gmtime_r(&t, &tm_utc);
#endif
    std::ostringstream oss;
    oss << std::put_time(&tm_utc, "%Y%m%d_%H%M%S");
    return oss.str();
}

std::string format_utc_iso8601() {
    const auto now = std::chrono::system_clock::now();
    const std::time_t t = std::chrono::system_clock::to_time_t(now);
    std::tm tm_utc{};
#ifdef _WIN32
    gmtime_s(&tm_utc, &t);
#else
    gmtime_r(&t, &tm_utc);
#endif
    std::ostringstream oss;
    oss << std::put_time(&tm_utc, "%Y-%m-%dT%H:%M:%SZ");
    return oss.str();
}

} // namespace hot_reload_detail

using namespace hot_reload_detail;

namespace {

std::vector<core::ProvidedDependency> host_dependencies(const HotReloadConfig& config) {
    std::vector<core::ProvidedDependency> provided_deps;
    std::unordered_set<std::string> provided_ids;
    if (config.query_host_dependencies) {
        for (auto& hd : config.query_host_dependencies()) {
            if (!hd.id.empty() && provided_ids.insert(hd.id).second) {
                provided_deps.push_back(std::move(hd));
            }
        }
    } else if (config.module_registry) {
        for (const auto& node : config.module_registry->capability_graph().modules) {
            if (node.module_id.empty() || !provided_ids.insert(node.module_id).second) continue;
            core::ProvidedDependency dep{};
            dep.id = node.module_id;
            dep.version = config.loader_api_version;
            dep.active = node.is_active();
            dep.unavailable_reason = node.reason.empty() && !dep.active
                ? std::string(module_activation_state_name(node.state))
                : node.reason;
            provided_deps.push_back(std::move(dep));
        }
    }
    return provided_deps;
}

fs::file_time_type newest_mod_mtime(const fs::path& mod_dir) {
    std::error_code ec;
    fs::file_time_type best = fs::file_time_type::min();
    auto consider = [&](const fs::path& p) {
        std::error_code tec;
        const auto t = fs::last_write_time(p, tec);
        if (!tec && t > best) best = t;
    };
    consider(mod_dir);
    consider(mod_dir / "mod.json");
    size_t visited = 0;
    for (auto it = fs::recursive_directory_iterator(
             mod_dir, fs::directory_options::skip_permission_denied, ec);
         !ec && it != fs::recursive_directory_iterator() && visited < 256u;
         it.increment(ec)) {
        std::error_code e_ec;
        if (it->is_symlink(e_ec)) continue;
        consider(it->path());
        ++visited;
    }
    return best;
}

} // namespace

HotReloadManager::HotReloadManager(HotReloadConfig config)
    : b_(std::move(config)), trusted_publishers_(b_.trusted_publishers) {
    b_.base_files_dir = effective_base_files_dir();
    std::string error;
    if (!recover_interrupted_restore(b_, error)) {
        restore_recovery_pending_ = true;
        if (b_.logger) b_.logger->log(ARK_LOG_ERROR, "HotReload", error);
        return;
    }
    {
        std::lock_guard lock(mutex_);
        load_toggle_overrides_locked();
    }
    (void)recover_interrupted_installs_gated();
}

const char* HotReloadManager::busy_message(LifecycleOp op) noexcept {
    switch (op) {
        case LifecycleOp::Reload: return "A mod reload is already in progress";
        case LifecycleOp::Install: return "Another mod installation is already in progress";
        case LifecycleOp::Delete: return "A mod deletion is already in progress";
        case LifecycleOp::Restore: return "A backup restore is already in progress";
        case LifecycleOp::Export: return "A backup export is already in progress";
        case LifecycleOp::Toggle: return "A mod state update is already in progress";
        case LifecycleOp::Quarantine: return "A mod quarantine is already in progress";
        default: return "Another mod operation is already in progress";
    }
}

HotReloadManager::LifecycleGate::LifecycleGate(const HotReloadManager& owner, LifecycleOp op,
                                               std::string* busy_error) {
    std::lock_guard lock(owner.mutex_);
    if (owner.active_op_ != LifecycleOp::None) {
        if (busy_error) *busy_error = busy_message(owner.active_op_);
        return;
    }
    owner.active_op_ = op;
    owner_ = &owner;
}

HotReloadManager::LifecycleGate::~LifecycleGate() {
    if (!owner_) return;
    std::lock_guard lock(owner_->mutex_);
    owner_->active_op_ = LifecycleOp::None;
}

void HotReloadManager::set_sandbox_changed_callback(SandboxChangedCallback cb) {
    std::optional<ArkSandboxMode> current;
    {
        std::lock_guard lock(mutex_);
        sandbox_cb_ = cb;
        if (sandbox_initialized_) current = sandbox_mode_;
    }
    if (current && cb) cb(*current);
}

HotReloadManager::SandboxUpdate HotReloadManager::set_sandbox_locked(ArkSandboxMode mode) {
    if (sandbox_initialized_ && sandbox_mode_ == mode) return {mode, {}, false};
    sandbox_initialized_ = true;
    sandbox_mode_ = mode;
    return {mode, sandbox_cb_, true};
}

void HotReloadManager::publish_sandbox(const SandboxUpdate& update) {
    if (!update.changed) return;
    if (b_.script_engine) b_.script_engine->set_sandbox_mode(update.mode);
    if (update.callback) update.callback(update.mode);
}

bool HotReloadManager::is_safe_mod_folder_name(std::string_view id) noexcept {
    if (id.empty() || id.size() > 96) return false;
    if (id == "." || id == ".." || id.find("..") != std::string_view::npos) return false;
    for (unsigned char c : id) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                        (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.';
        if (!ok) return false;
    }
    return true;
}

std::string HotReloadManager::derive_mod_dir(const core::ModManifest& m) {
    if (!m.mod_directory.empty()) return m.mod_directory;
    if (!m.entry_script.empty()) {
        return core::path_to_generic_utf8(core::path_from_utf8(m.entry_script).parent_path());
    }
    if (!m.native_entry.empty()) {
        return core::path_to_generic_utf8(core::path_from_utf8(m.native_entry).parent_path());
    }
    if (!m.asset_root.empty()) {
        fs::path p = core::path_from_utf8(m.asset_root);
        if (fs::exists(p / "mod.json")) return core::path_to_generic_utf8(p);
        return core::path_to_generic_utf8(p.parent_path());
    }
    return {};
}


ReloadSummary HotReloadManager::load_initial_mods() {
    if (restore_recovery_pending_) return {.requires_restart = true};
    if (b_.crash_guard && b_.crash_guard->consume_disable_recent_mod_request()) {
        std::string disabled_id;
        std::string err;
        if (disable_most_recent_mod(&disabled_id, &err)) {
            if (b_.logger) {
                b_.logger->log(ARK_LOG_WARN, "HotReload",
                               "Startup escape hatch disabled most recently modified mod: " + disabled_id);
            }
        } else if (b_.logger) {
            b_.logger->log(ARK_LOG_WARN, "HotReload",
                           "Startup escape hatch requested disabling recent mod, but none disabled: " + err);
        }
    }
    std::string busy_err;
    LifecycleGate gate(*this, LifecycleOp::Reload, &busy_err);
    if (!gate) {
        if (b_.logger) b_.logger->log(ARK_LOG_WARN, "HotReload", "Skipped load_initial_mods: " + busy_err);
        return {.safe_mode = in_safe_mode(), .effective_sandbox = effective_sandbox_mode(), .busy = true};
    }
    return reload_internal(true, true);
}

ReloadSummary HotReloadManager::reload_after_mutation() {
    if (restore_recovery_pending_) return {.requires_restart = true};
    // Re-entrancy safe: keeps protected system mods (like ark.mod_manager) live!
    bool need_sys = false;
    {
        std::lock_guard lock(mutex_);
        need_sys = !system_mods_loaded_;
    }
    return reload_internal(need_sys);
}

ReloadSummary HotReloadManager::reload_all_mods() {
    if (restore_recovery_pending_) return {.requires_restart = true};
    std::string busy_err;
    LifecycleGate gate(*this, LifecycleOp::Reload, &busy_err);
    if (!gate) {
        if (b_.logger) b_.logger->log(ARK_LOG_WARN, "HotReload", "Skipped reload_all_mods: " + busy_err);
        return {.safe_mode = in_safe_mode(), .effective_sandbox = effective_sandbox_mode(), .busy = true};
    }
    return reload_after_mutation();
}

ReloadSummary HotReloadManager::reload_internal(bool include_protected_system_mods, bool native_startup) {
    (void)recover_interrupted_installs_gated();
    ReloadSummary summary{};
    std::vector<std::string> prev_user_mounted;
    std::vector<std::string> prev_sys_mounted;
    std::unordered_map<std::string, bool> overrides_copy;
    std::unordered_map<std::string, uint32_t> consents_copy;
    std::unordered_map<std::string, core::ModManifest> active_native;
    std::unordered_map<std::string, std::string> edit_mods_copy;
    bool server_is_official = true;

    bool allow_unbundled_native = false;
    std::vector<AmodTrustedPublisher> trusted_pubs_copy;
    {
        std::lock_guard lock(mutex_);
        prev_user_mounted = mounted_user_mod_ids_;
        mounted_user_mod_ids_.clear();
        if (include_protected_system_mods) {
            prev_sys_mounted = mounted_system_mod_ids_;
            mounted_system_mod_ids_.clear();
        }
        overrides_copy = toggle_overrides_;
        consents_copy = granted_consents_;
        active_native = active_native_mods_;
        edit_mods_copy = high_risk_edit_mods_;
        server_is_official = server_is_official_;
        allow_unbundled_native = allow_unbundled_native_extensions_;
        trusted_pubs_copy = trusted_publishers_;
        if (native_startup) {
            const bool has_native_loader =
                static_cast<bool>(b_.load_native_mod) ||
                (b_.supports_private_native_dcl && static_cast<bool>(b_.load_private_dcl_native_mod));
            native_startup = !native_startup_attempted_ && has_native_loader;
            native_startup_attempted_ = true;
        }
    }

    // 1. Clean teardown of previous user mods (and system mods only on cold initial load)
    for (auto it = prev_user_mounted.rbegin(); it != prev_user_mounted.rend(); ++it) {
        const auto running = active_native.find(*it);
        if (running != active_native.end() && !running->second.has_lua_entry()) {
            if (b_.vfs) b_.vfs->unmount_mod(*it);
        } else {
            teardown_mod_resources(*it);
        }
    }
    if (include_protected_system_mods) {
        for (auto it = prev_sys_mounted.rbegin(); it != prev_sys_mounted.rend(); ++it) {
            teardown_mod_resources(*it);
        }
        if (b_.script_engine) {
            b_.script_engine->reset_vm();
        }
    }
    if (b_.script_engine) {
        b_.script_engine->collect_garbage();
    }
    if (b_.purge_vfs_cache) {
        b_.purge_vfs_cache();
    }

    std::vector<std::string> warnings;
    std::vector<core::ModManifest> scanned_sys;
    if (b_.embedded_manager) {
        scanned_sys.push_back(*b_.embedded_manager);
    } else if (!b_.system_mods_root_dir.empty()) {
        if (b_.provision_builtin_manager) b_.provision_builtin_manager(b_.system_mods_root_dir);
        scanned_sys = ModScanner::scan_directory(b_.system_mods_root_dir, &warnings, /*include_disabled=*/true);
    }
    auto scanned_user = ModScanner::scan_directory(b_.mods_root_dir, &warnings, /*include_disabled=*/true);
    std::erase_if(scanned_user, [&](const core::ModManifest& manifest) {
        if (!is_reserved_system_mod_id(manifest.id)) return false;
        warnings.push_back("ReservedIdConflict: " + manifest.id + " at " + manifest.mod_directory);
        return true;
    });
    if (b_.logger) {
        for (const auto& warning : warnings) b_.logger->log(ARK_LOG_WARN, "HotReload", warning);
    }

    // Notify scan-time declarative settings listeners for ALL discovered mods (including disabled ones)
    // so users can pre-configure declarative settings before enabling a mod.
    if (b_.on_mod_discovered) {
        for (const auto& m : scanned_sys) b_.on_mod_discovered(m);
    }

    const bool safe_mode = b_.crash_guard && b_.crash_guard->in_safe_mode();
    summary.safe_mode = safe_mode;
    summary.safe_mode_exit_scheduled = b_.crash_guard && b_.crash_guard->safe_mode_exit_scheduled();

    std::vector<ModRuntimeState> next_states;
    std::vector<std::string> newly_sys_mounted;
    std::vector<std::string> newly_user_mounted;

    // 3. Process protected built-in system mods (ALWAYS enabled & active, even in Safe Mode!)
    for (const auto& m : scanned_sys) {
        ModRuntimeState st;
        st.id = m.id;
        st.name = m.name.empty() ? m.id : m.name;
        st.version = std::to_string(m.version.major) + "." +
                     std::to_string(m.version.minor) + "." +
                     std::to_string(m.version.patch);
        st.priority = m.priority;
        st.enabled = true;
        st.protected_mod = true;
        st.mod_dir = derive_mod_dir(m);
        st.asset_root = m.asset_root;
        st.entry_script = m.entry_script;
        st.capabilities = m.capabilities;
        evaluate_manifest_gate(m, 0xFFFFFFFFu, true, st);

        if (include_protected_system_mods) {
            bool ok = true;
            std::string err;
            if (b_.main_thread) b_.main_thread->begin_mod_generation(m.id);
            mount_mod_assets(m);
            ok = load_script_entries(m, err);
            st.loaded = ok;
            if (!ok) {
                teardown_mod_resources(m.id);
                st.last_error = err;
                if (b_.logger) {
                    b_.logger->log(ARK_LOG_ERROR, "HotReload",
                                   "Built-in system mod failed (" + m.id + "): " + err);
                }
            } else {
                newly_sys_mounted.push_back(m.id);
                ++summary.loaded;
            }
        } else {
            // Already running in the live VM
            st.loaded = true;
            ++summary.loaded;
        }
        next_states.push_back(std::move(st));
    }
    if (include_protected_system_mods) {
        std::lock_guard lock(mutex_);
        system_mods_loaded_ = true;
    }

    // 4. Process user mods (deduplicated against protected system mod IDs)
    for (const auto& [id, running] : active_native) {
        const auto found = std::find_if(scanned_user.begin(), scanned_user.end(),
                                        [&](const core::ModManifest& mod) { return mod.id == id; });
        if (found == scanned_user.end()) {
            scanned_user.push_back(running);
        } else {
            *found = running;
        }
    }
    std::vector<core::ModManifest> user_candidates;
    std::unordered_set<std::string> native_candidates;
    std::unordered_map<std::string, core::ModManifest> scanned_manifest_map;
    for (const auto& m : scanned_user) {
        const bool collides_existing = std::any_of(
            next_states.begin(), next_states.end(),
            [&](const ModRuntimeState& s) { return s.id == m.id; });
        if (collides_existing) continue;
        scanned_manifest_map.insert_or_assign(m.id, m);
        if (b_.on_mod_discovered) b_.on_mod_discovered(m);

        ModRuntimeState st;
        st.id = m.id;
        st.name = m.name.empty() ? m.id : m.name;
        st.version = std::to_string(m.version.major) + "." +
                     std::to_string(m.version.minor) + "." +
                     std::to_string(m.version.patch);
        st.priority = m.priority;
        st.protected_mod = false;
        st.mod_dir = derive_mod_dir(m);
        st.asset_root = m.asset_root;
        st.entry_script = m.entry_script;
        st.native_entry = m.effective_native_entry();
        st.capabilities = m.capabilities;
        st.is_native_binary = m.is_native_entry();

        const uint32_t granted_mask =
            consents_copy.contains(m.id) ? consents_copy.at(m.id) : ARK_CAP_NONE;
        evaluate_manifest_gate(m, granted_mask, false, st);

        auto ov_it = overrides_copy.find(m.id);
        st.enabled = (ov_it != overrides_copy.end()) ? ov_it->second : m.default_enabled;

        if (b_.crash_guard) {
            if (auto q = b_.crash_guard->quarantine_info(m.id)) {
                st.quarantined = true;
                st.last_error = q->reason;
                ++summary.quarantined;
            }
        }

        if (active_native.contains(m.id)) {
            st.native_active = true;
            st.requires_restart = !st.enabled || st.quarantined || st.awaiting_consent || st.incompatible_api;
            if (!m.has_lua_entry() || !st.quarantined) {
                st.loaded = true;
                ++summary.loaded;
            }
        } else if (st.is_native_binary) {
            st.requires_restart = st.enabled && !st.quarantined && !st.incompatible_api &&
                                  !st.awaiting_consent && !native_startup;
            if (!b_.load_native_mod &&
                !(b_.supports_private_native_dcl && b_.load_private_dcl_native_mod) &&
                st.last_error.empty()) {
                st.last_error = "Native plugins are unavailable on this host";
            }
        }

        const bool gate_blocked = st.incompatible_api || st.awaiting_consent;
        const bool will_start = st.enabled && !st.quarantined && !gate_blocked &&
                                (!st.is_native_binary || native_startup);
        if (!safe_mode && (st.loaded || will_start)) {
            user_candidates.push_back(m);
            if (st.is_native_binary) native_candidates.insert(m.id);
        }
        next_states.push_back(std::move(st));
    }

    if (b_.on_mod_deleted) {
        std::vector<std::string> removed;
        {
            std::lock_guard lock(mutex_);
            for (const auto& [id, _] : known_manifests_) {
                if (!scanned_manifest_map.contains(id)) removed.push_back(id);
            }
        }
        for (const auto& id : removed) b_.on_mod_deleted(id);
    }
    summary.discovered = next_states.size();

    // 5. Resolve user mod dependency order & enforce sandbox mode
    const bool native_needs_offline = std::any_of(active_native.begin(), active_native.end(),
        [&](const auto& mod) {
            return mod.second.requires_offline_sandbox(server_is_official, edit_mods_copy.contains(mod.first));
        });
    ArkSandboxMode eff_sandbox = native_needs_offline ? ARK_SANDBOX_OFFLINE : ARK_SANDBOX_STANDARD;

    bool cap_graph_dirty = false;
    if (!safe_mode && !user_candidates.empty()) {
        auto provided_deps = host_dependencies(b_);
        std::unordered_set<std::string> provided_ids;
        for (const auto& dep : provided_deps) provided_ids.insert(dep.id);
        std::unordered_set<std::string> candidate_ids;
        candidate_ids.reserve(user_candidates.size());
        for (const auto& cm : user_candidates) candidate_ids.insert(cm.id);
        for (const auto& st : next_states) {
            if (st.protected_mod || candidate_ids.contains(st.id) || !provided_ids.insert(st.id).second) {
                continue;
            }
            core::ProvidedDependency dep{};
            dep.id = st.id;
            dep.version = core::SemVer::parse(st.version).value_or(core::SemVer{0, 0, 0});
            dep.active = false;
            if (!st.enabled) {
                dep.unavailable_reason = "Disabled";
            } else if (st.quarantined) {
                dep.unavailable_reason = st.last_error.empty() ? "Quarantined" : ("Quarantined: " + st.last_error);
            } else if (!st.last_error.empty()) {
                dep.unavailable_reason = st.last_error;
            } else if (st.requires_restart) {
                dep.unavailable_reason = "Requires restart";
            } else {
                dep.unavailable_reason = "Not active";
            }
            provided_deps.push_back(std::move(dep));
        }

        auto plan = core::ModResolver::resolve_partial(
            user_candidates, provided_deps,
            b_.loader_api_version, core::ModManifest::current_c_abi_version(), server_is_official);

        for (const auto& rej : plan.rejected_mods) {
            if (b_.logger) {
                b_.logger->log(ARK_LOG_WARN, "HotReload",
                               "Mod '" + rej.id + "' skipped: " + rej.reason);
            }
            for (auto& st : next_states) {
                if (st.id == rej.id) {
                    if (!st.native_active) {
                        st.loaded = false;
                    }
                    st.last_error = rej.reason;
                    break;
                }
            }
        }

        if (plan.offline_sandbox_required) eff_sandbox = ARK_SANDBOX_OFFLINE;
        for (const auto& mod : plan.ordered_mods) {
            if (mod.requires_offline_sandbox(server_is_official, edit_mods_copy.contains(mod.id))) {
                eff_sandbox = ARK_SANDBOX_OFFLINE;
                break;
            }
        }
        SandboxUpdate before_start{};
        {
            std::lock_guard lock(mutex_);
            before_start = set_sandbox_locked(eff_sandbox);
        }
        publish_sandbox(before_start);

        const uint32_t provided_abi = core::ModManifest::current_c_abi_version();
        std::unordered_map<std::string, std::string> failed_in_pass;

        for (const auto& mod : plan.ordered_mods) {
            const bool native_already_active = active_native.contains(mod.id);
            if (native_already_active && !mod.has_lua_entry()) {
                const auto state = std::ranges::find(next_states, mod.id, &ModRuntimeState::id);
                if (state != next_states.end() && state->enabled && !state->requires_restart) {
                    mount_mod_assets(mod);
                    newly_user_mounted.push_back(mod.id);
                }
                continue;
            }

            if (b_.crash_guard) b_.crash_guard->set_active_loading_mod(mod.id);
            const bool native_mod = native_candidates.contains(mod.id) && !native_already_active;
            core::CrashBreadcrumb::Scope load_bc(mod.id, native_mod ? "boot.load_native" : "boot.load_script");

            std::string failed_dep_id;
            std::string failed_dep_reason;
            for (const auto& dep : mod.dependencies) {
                if (const auto fit = failed_in_pass.find(dep.id); fit != failed_in_pass.end()) {
                    failed_dep_id = dep.id;
                    failed_dep_reason = fit->second;
                    break;
                }
            }
            bool mod_ok = failed_dep_id.empty();
            const bool dependency_failed = !failed_dep_id.empty();
            bool degraded_missing_bindings = false;
            std::string mod_err;
            NativeExtensionPreflightResult native_pre{};
            const bool track_native_cap =
                native_mod && b_.module_registry &&
                (mod.manifest_version >= 3 || !mod.provided_capabilities.empty() ||
                 !mod.required_binding_keys.empty());

            if (mod_ok && native_mod) {
                std::unordered_set<std::string> active_ext_ids;
                active_ext_ids.reserve(active_native.size() + newly_user_mounted.size() + provided_deps.size());
                for (const auto& [nid, _] : active_native) active_ext_ids.insert(nid);
                for (const auto& uid : newly_user_mounted) active_ext_ids.insert(uid);
                for (const auto& pd : provided_deps) {
                    if (pd.active) active_ext_ids.insert(pd.id);
                }

                native_pre = evaluate_native_extension_preflight(
                    mod, provided_abi, b_.loader_api_version, b_.module_registry, active_ext_ids);
                if (!native_pre.ok) {
                    mod_ok = false;
                    mod_err = native_pre.error;
                    degraded_missing_bindings =
                        (native_pre.state == ModuleActivationState::DegradedMissingBindings);
                    if (track_native_cap) {
                        b_.module_registry->record_external_capability_node(
                            make_native_extension_capability_node(mod, native_pre, native_pre.state));
                        cap_graph_dirty = true;
                    }
                }
            }

            bool native_started_this_pass = false;
            bool dcl_awaiting_opt_in = false;
            if (mod_ok) {
                if (b_.main_thread) b_.main_thread->begin_mod_generation(mod.id);
                mount_mod_assets(mod);
                if (native_mod) {
                    if (b_.load_native_mod) {
                        mod_ok = b_.load_native_mod(mod, mod_err);
                    } else {
                        mod_ok = false;
                    }
                    if (!mod_ok && b_.supports_private_native_dcl && b_.load_private_dcl_native_mod) {
                        const fs::path priv_dir = b_.private_files_dir.empty()
                                                      ? core::path_from_utf8(effective_base_files_dir())
                                                      : core::path_from_utf8(b_.private_files_dir);
                        const bool has_att =
                            !priv_dir.empty() && data::PrivateNativeDclStore::has_attestation(priv_dir, mod.id);
                        if (!allow_unbundled_native) {
                            if (has_att) {
                                dcl_awaiting_opt_in = true;
                                mod_err = "Unbundled signed native extension requires enabling "
                                          "'Allow unbundled signed native extensions (High Risk)' and restarting";
                            } else if (mod_err.empty()) {
                                mod_err = "Unbundled native extension is disabled (opt-in required)";
                            }
                        } else {
                            std::string dcl_err;
                            const auto store = build_trust_store(
                                trusted_pubs_copy, effective_base_files_dir(), dcl_err);
                            if (!store) {
                                mod_err = dcl_err;
                            } else {
                                const auto staged = data::PrivateNativeDclStore::verify_and_stage(
                                    priv_dir, mod, *store, b_.native_abi, b_.loader_api_version, &dcl_err);
                                if (!staged) {
                                    mod_err = dcl_err;
                                } else {
                                    mod_err.clear();
                                    mod_ok = b_.load_private_dcl_native_mod(
                                        mod, staged->staged_path, staged->sha256, mod_err);
                                }
                            }
                        }
                    }
                    native_started_this_pass = mod_ok;
                }
                if (mod_ok) mod_ok = load_script_entries(mod, mod_err);
            } else if (mod_err.empty()) {
                mod_err = failed_dep_reason.empty()
                    ? ("Required dependency '" + failed_dep_id + "' did not start")
                    : ("Required dependency '" + failed_dep_id + "' did not start (" + failed_dep_reason + ")");
                if (track_native_cap) {
                    NativeExtensionPreflightResult dep_pre{};
                    dep_pre.state = ModuleActivationState::DegradedHookFailed;
                    dep_pre.error = mod_err;
                    b_.module_registry->record_external_capability_node(
                        make_native_extension_capability_node(mod, dep_pre, ModuleActivationState::DegradedHookFailed));
                    cap_graph_dirty = true;
                }
            }

            if (b_.crash_guard) b_.crash_guard->clear_active_loading_mod();

            if (!mod_ok) {
                failed_in_pass[mod.id] = mod_err;
                teardown_mod_resources(mod.id);
                bool native_still_active = false;
                if (native_started_this_pass) {
                    const bool revoked = b_.shutdown_native_mod && b_.shutdown_native_mod(mod.id);
                    if (!revoked) {
                        active_native.emplace(mod.id, mod);
                        native_still_active = true;
                        mod_err = "Lua entry failed while native plugin remains active (restart required): " +
                                  mod_err;
                    }
                } else if (native_already_active) {
                    native_still_active = true;
                    mod_err = "Lua entry failed while native plugin remains active (restart required): " + mod_err;
                }
                if (track_native_cap && !degraded_missing_bindings) {
                    b_.module_registry->record_external_capability_node(
                        make_native_extension_capability_node(
                            mod, native_pre, ModuleActivationState::DegradedHookFailed, mod_err));
                    cap_graph_dirty = true;
                }
                const bool should_quarantine =
                    !degraded_missing_bindings && !dependency_failed && !dcl_awaiting_opt_in;
                if (should_quarantine && b_.crash_guard) {
                    b_.crash_guard->record_mod_error(mod.id, mod_err, true);
                }
                for (auto& st : next_states) {
                    if (st.id == mod.id) {
                        if (st.loaded && summary.loaded > 0) --summary.loaded;
                        st.loaded = false;
                        st.native_active = native_still_active;
                        st.requires_restart = native_still_active || dcl_awaiting_opt_in;
                        st.quarantined = should_quarantine;
                        st.last_error = mod_err;
                        if (should_quarantine) ++summary.quarantined;
                        break;
                    }
                }
            } else {
                if (native_mod) {
                    active_native.emplace(mod.id, mod);
                }
                if (track_native_cap) {
                    b_.module_registry->record_external_capability_node(
                        make_native_extension_capability_node(mod, native_pre, ModuleActivationState::Active));
                    if (!mod.provided_capabilities.empty() && b_.registry_port) {
                        b_.registry_port->add_host_capabilities(mod.provided_capabilities);
                    }
                    cap_graph_dirty = true;
                }
                newly_user_mounted.push_back(mod.id);
                if (!native_already_active) {
                    ++summary.loaded;
                }
                for (auto& st : next_states) {
                    if (st.id == mod.id) {
                        st.loaded = true;
                        st.native_active = (native_mod || native_already_active);
                        st.last_error.clear();
                        break;
                    }
                }
            }
        }
    }

    if (cap_graph_dirty && b_.on_capability_graph_changed) {
        b_.on_capability_graph_changed();
    }

    if (b_.purge_vfs_cache) {
        b_.purge_vfs_cache();
    }

    SandboxUpdate after_start{};
    {
        std::lock_guard lock(mutex_);
        mods_ = std::move(next_states);
        known_manifests_ = std::move(scanned_manifest_map);
        mounted_user_mod_ids_ = std::move(newly_user_mounted);
        active_native_mods_ = std::move(active_native);
        if (include_protected_system_mods) {
            mounted_system_mod_ids_ = std::move(newly_sys_mounted);
        }
        after_start = recompute_all_sandbox_policies_locked();
    }

    publish_sandbox(after_start);
    summary.effective_sandbox = after_start.mode;
    return summary;
}


SingleReloadResult HotReloadManager::reload_mod(std::string_view mod_id) {
    SingleReloadResult busy{};
    LifecycleGate gate(*this, LifecycleOp::Reload, &busy.error);
    if (!gate) {
        busy.effective_sandbox = effective_sandbox_mode();
        return busy;
    }
    return reload_mod_impl(mod_id, nullptr);
}

SingleReloadResult HotReloadManager::reload_mod_impl(std::string_view mod_id,
                                                     const std::vector<core::ModManifest>* pre_scanned) {
    SingleReloadResult result{};
    if (restore_recovery_pending_) {
        result.requires_restart = true;
        result.error = "Backup recovery pending";
        return result;
    }
    if (mod_id.empty()) {
        result.error = "Empty mod_id";
        return result;
    }

    const std::string target_id(mod_id);
    RunningMods running;
    ReloadCandidates candidates;
    candidates.loader_api = b_.loader_api_version;
    std::vector<std::string> sys_mounted;
    std::unordered_map<std::string, bool> overrides_copy;
    std::unordered_map<std::string, uint32_t> consents_copy;
    std::unordered_map<std::string, std::string> known_dirs;
    ArkSandboxMode prev_sandbox = ARK_SANDBOX_STANDARD;

    {
        std::lock_guard lock(mutex_);
        candidates.official = server_is_official_;
        for (const auto& [id, _] : high_risk_edit_mods_) candidates.high_risk_edits.insert(id);
        if (target_id == kBuiltinModManagerId) {
            result.error = "Cannot hot-reload protected system mod: " + target_id;
            result.effective_sandbox = sandbox_mode_;
            return result;
        }
        for (const auto& m : mods_) {
            known_dirs.emplace(m.id, m.mod_dir);
            if (m.id == target_id) {
                if (m.protected_mod) {
                    result.error = "Cannot hot-reload protected system mod: " + target_id;
                    result.effective_sandbox = sandbox_mode_;
                    return result;
                }
                if (m.is_native_binary) {
                    result.requires_restart = true;
                    result.error = "Native binary mods require app restart to reload: " + target_id;
                    result.effective_sandbox = sandbox_mode_;
                    return result;
                }
            }
        }
        if (active_native_mods_.contains(target_id)) {
            result.requires_restart = true;
            result.error = "Native binary mods require app restart to reload: " + target_id;
            result.effective_sandbox = sandbox_mode_;
            return result;
        }
        running = snapshot_running(mounted_user_mod_ids_, known_manifests_, active_native_mods_);
        sys_mounted = mounted_system_mod_ids_;
        overrides_copy = toggle_overrides_;
        consents_copy = granted_consents_;
        prev_sandbox = sandbox_mode_;
    }

    if (in_safe_mode()) {
        result.error = "Cannot reload user mods while in Safe Mode";
        result.effective_sandbox = prev_sandbox;
        return result;
    }

    // Fresh scan of mods_root_dir to capture any disk edits (or reuse immutable snapshot from same operation)
    std::vector<std::string> warnings;
    std::vector<core::ModManifest> scanned;
    if (pre_scanned) {
        scanned = *pre_scanned;
    } else if (!b_.mods_root_dir.empty()) {
        scanned = ModScanner::scan_directory(b_.mods_root_dir, &warnings, /*include_disabled=*/true);
    }
    if (b_.logger) {
        for (const auto& w : warnings) {
            b_.logger->log(ARK_LOG_WARN, "HotReload", w);
        }
    }

    std::unordered_set<std::string> sys_set(sys_mounted.begin(), sys_mounted.end());
    sys_set.insert(std::string(kBuiltinModManagerId));

    auto& disk_manifests = candidates.disk;
    for (auto& m : scanned) {
        if (sys_set.contains(m.id) || is_reserved_system_mod_id(m.id)) continue;
        disk_manifests.try_emplace(m.id, std::move(m));
    }

    if (!disk_manifests.contains(target_id) && !known_dirs.contains(target_id)) {
        result.error = "Mod not found: " + target_id;
        result.unaffected_ids = running.order;
        result.effective_sandbox = prev_sandbox;
        return result;
    }

    auto is_enabled = [&](const std::string& id) -> bool {
        auto it = overrides_copy.find(id);
        if (it != overrides_copy.end()) return it->second;
        auto dit = disk_manifests.find(id);
        return (dit != disk_manifests.end()) ? dit->second.default_enabled : true;
    };
    auto consent_for = [&](const std::string& id) -> uint32_t {
        auto it = consents_copy.find(id);
        return (it != consents_copy.end()) ? it->second : ARK_CAP_NONE;
    };

    // Snapshot external state once. Planning cannot call back into the host.
    candidates.host = host_dependencies(b_);
    std::unordered_map<std::string, std::string> quarantine;
    std::unordered_map<std::string, std::string> error_by_id;
    for (const auto& [id, mod] : disk_manifests) {
        if (b_.crash_guard) {
            if (auto q = b_.crash_guard->quarantine_info(id)) quarantine.emplace(id, q->reason);
        }
        if (!is_enabled(id)) {
            candidates.unavailable.emplace(id, "Disabled");
        } else if (auto q = quarantine.find(id); q != quarantine.end()) {
            candidates.unavailable.emplace(id, "Quarantined: " + q->second);
        } else {
            ModRuntimeState gate;
            evaluate_manifest_gate(mod, consent_for(id), false, gate);
            if (gate.incompatible_api || gate.awaiting_consent) {
                candidates.unavailable.emplace(id, gate.last_error);
                error_by_id.emplace(id, gate.last_error);
            }
        }
    }

    const auto reload = plan_reload(target_id, running, candidates);
    if (!reload.error.empty()) {
        result.error = reload.error;
        result.requires_restart = reload.requires_restart;
        result.effective_sandbox = prev_sandbox;
        result.unaffected_ids = running.order;
        return result;
    }

    // The scanner omits malformed manifests. A dependent can be mid-write too.
    // Only check this plan's missing entries, before any unload or deletion notification.
    for (const auto& id : reload.affected) {
        if (disk_manifests.contains(id)) continue;
        const auto known = known_dirs.find(id);
        if (known == known_dirs.end() || known->second.empty()) continue;
        std::error_code ec;
        const auto path = core::path_from_utf8(known->second) / "mod.json";
        if (fs::exists(path, ec) || ec) {
            result.error = "Cannot read a valid manifest for: " + id;
            result.unaffected_ids = running.order;
            result.effective_sandbox = prev_sandbox;
            return result;
        }
    }

    result.unaffected_ids = reload.keep;
    const auto& plan = reload.activation;
    std::unordered_set<std::string> newly_quarantined;
    for (const auto& id : reload.stop) teardown_mod_resources(id);
    if (b_.purge_vfs_cache) b_.purge_vfs_cache();

    for (const auto& id : reload.affected) {
        if (auto found = disk_manifests.find(id); found != disk_manifests.end()) {
            if (b_.on_mod_discovered) b_.on_mod_discovered(found->second);
        } else if (known_dirs.contains(id) && b_.on_mod_deleted) {
            b_.on_mod_deleted(id);
        }
    }

    std::erase_if(error_by_id, [&](const auto& item) { return !reload.affected.contains(item.first); });
    result.ok = !error_by_id.contains(target_id);
    if (!result.ok) result.error = error_by_id.at(target_id);
    if (!plan.ordered_mods.empty() || !plan.rejected_mods.empty()) {
        for (const auto& rej : plan.rejected_mods) {
            error_by_id[rej.id] = rej.reason;
            if (rej.id == target_id) {
                result.ok = false;
                result.error = rej.reason;
            }
        }

        if (plan.offline_sandbox_required) {
            SandboxUpdate before_start{};
            {
                std::lock_guard lock(mutex_);
                before_start = set_sandbox_locked(ARK_SANDBOX_OFFLINE);
            }
            publish_sandbox(before_start);
        }

        for (const auto& mod : plan.ordered_mods) {
            std::string failed_dep;
            std::string failed_dep_reason;
            for (const auto& dep : mod.dependencies) {
                if (const auto fit = error_by_id.find(dep.id); fit != error_by_id.end()) {
                    failed_dep = dep.id;
                    failed_dep_reason = fit->second;
                    break;
                }
            }
            if (!failed_dep.empty()) {
                const std::string err_msg = failed_dep_reason.empty()
                    ? ("Required dependency '" + failed_dep + "' did not start")
                    : ("Required dependency '" + failed_dep + "' did not start (" + failed_dep_reason + ")");
                error_by_id[mod.id] = err_msg;
                if (mod.id == target_id) {
                    result.ok = false;
                    result.error = err_msg;
                }
                continue;
            }

            if (b_.crash_guard) b_.crash_guard->set_active_loading_mod(mod.id);
            core::CrashBreadcrumb::Scope reload_bc(mod.id, "reload.load_script");
            bool mod_ok = true;
            std::string mod_err;
            if (b_.main_thread) b_.main_thread->begin_mod_generation(mod.id);
            mount_mod_assets(mod);
            mod_ok = load_script_entries(mod, mod_err);
            if (b_.crash_guard) b_.crash_guard->clear_active_loading_mod();

            if (!mod_ok) {
                teardown_mod_resources(mod.id);
                if (b_.crash_guard) {
                    b_.crash_guard->record_mod_error(mod.id, mod_err, true);
                }
                newly_quarantined.insert(mod.id);
                error_by_id[mod.id] = mod_err;
                if (mod.id == target_id) {
                    result.ok = false;
                    result.error = mod_err;
                }
            } else {
                result.reloaded_ids.push_back(mod.id);
            }
        }
    }

    if (b_.purge_vfs_cache) {
        b_.purge_vfs_cache();
    }

    // Commit updated runtime state & recompute effective sandbox mode across all live mods
    std::unordered_set<std::string> newly_reloaded_set(result.reloaded_ids.begin(), result.reloaded_ids.end());
    SandboxUpdate after_start{};
    {
        std::lock_guard lock(mutex_);
        for (const auto& aid : reload.affected) {
            auto it = std::find_if(mods_.begin(), mods_.end(),
                                   [&](const ModRuntimeState& s) { return s.id == aid; });
            if (!disk_manifests.contains(aid)) {
                known_manifests_.erase(aid);
                if (it != mods_.end()) mods_.erase(it);
                continue;
            }
            const auto& m = disk_manifests.at(aid);
            known_manifests_.insert_or_assign(aid, m);
            ModRuntimeState st;
            st.id = m.id;
            st.name = m.name.empty() ? m.id : m.name;
            st.version = std::to_string(m.version.major) + "." +
                         std::to_string(m.version.minor) + "." +
                         std::to_string(m.version.patch);
            st.priority = m.priority;
            st.enabled = is_enabled(aid);
            st.loaded = newly_reloaded_set.contains(aid);
            st.quarantined = newly_quarantined.contains(aid) || quarantine.contains(aid);
            st.protected_mod = false;
            st.is_native_binary = false;
            st.requires_restart = false;
            st.mod_dir = derive_mod_dir(m);
            st.asset_root = m.asset_root;
            st.entry_script = m.entry_script;
            st.native_entry = m.effective_native_entry();
            st.capabilities = m.capabilities;
            evaluate_manifest_gate(m, consent_for(aid), false, st);
            if (auto eit = error_by_id.find(aid); eit != error_by_id.end()) {
                st.last_error = eit->second;
            } else if (auto q = quarantine.find(aid); q != quarantine.end()) {
                st.last_error = q->second;
            }
            if (it != mods_.end()) {
                *it = std::move(st);
            } else {
                mods_.push_back(std::move(st));
            }
        }

        mounted_user_mod_ids_ = reload.keep;
        mounted_user_mod_ids_.insert(mounted_user_mod_ids_.end(), result.reloaded_ids.begin(), result.reloaded_ids.end());

        after_start = recompute_all_sandbox_policies_locked();
    }

    publish_sandbox(after_start);
    result.effective_sandbox = after_start.mode;
    return result;
}

bool HotReloadManager::apply_saved_change_gated(const std::string& id, bool enabling, std::string* error) {
    const auto result = reload_mod_impl(id, nullptr);
    const bool activated = std::ranges::find(result.reloaded_ids, id) != result.reloaded_ids.end();
    if (result.ok && (!enabling || activated)) return true;
    if (error) {
        *error = "Change saved, but not applied: " +
            (result.error.empty() ? "Mod did not start: " + id : result.error);
    }
    return false;
}

bool HotReloadManager::set_mod_enabled(std::string_view mod_id, bool enabled, std::string* out_error) {
    LifecycleGate gate(*this, LifecycleOp::Toggle, out_error);
    if (!gate) return false;
    const std::string id(mod_id);
    bool is_native = false;
    if (pending_committed_install_) (void)recover_interrupted_installs_gated();
    {
        std::lock_guard lock(mutex_);
        const auto mod = std::find_if(mods_.begin(), mods_.end(),
                                      [&](const auto& m) { return m.id == id; });
        if (mod == mods_.end() || mod->protected_mod) {
            if (out_error) *out_error = "Mod not found or protected";
            return false;
        }
        if (pending_committed_install_) {
            return report_state_write_error_locked(id, "An installation is waiting for mod state to be saved", out_error);
        }

        const auto before = toggle_overrides_.find(id);
        const auto previous = before == toggle_overrides_.end() ? std::nullopt
                                                                : std::optional<bool>(before->second);
        toggle_overrides_[id] = enabled;
        const auto saved = save_toggle_overrides_locked();
        if (!saved.ok()) {
            if (previous) toggle_overrides_[id] = *previous;
            else toggle_overrides_.erase(id);
            return report_state_write_error_locked(id, saved.error().context, out_error);
        }

        state_write_errors_.erase(id);
        mod->enabled = enabled;
        is_native = mod->is_native_binary;
        if (is_native) mod->requires_restart = true;
    }
    if (enabled && b_.crash_guard) (void)b_.crash_guard->clear_quarantine(id);
    if (!is_native) {
        return apply_saved_change_gated(id, enabled, out_error);
    } else if (!enabled && b_.vfs) {
        b_.vfs->unmount_mod(id);
    }
    return true;
}


bool HotReloadManager::rollback_and_quarantine(std::string_view mod_id, std::string_view reason) {
    if (mod_id.empty()) return false;
    std::string busy_err;
    LifecycleGate gate(*this, LifecycleOp::Quarantine, &busy_err);
    if (!gate) {
        if (b_.logger) b_.logger->log(ARK_LOG_WARN, "HotReload", "Skipped rollback_and_quarantine: " + busy_err);
        return false;
    }
    bool had_active_native = false;
    RunningMods running;
    {
        std::lock_guard lock(mutex_);
        for (const auto& m : mods_) {
            if (m.id != mod_id) continue;
            if (m.protected_mod) return false;
            had_active_native = m.native_active || active_native_mods_.contains(m.id);
            break;
        }
        if (!had_active_native) {
            had_active_native = active_native_mods_.contains(std::string(mod_id));
        }
        running = snapshot_running(mounted_user_mod_ids_, known_manifests_, active_native_mods_);
    }

    const auto plan = plan_quarantine(std::string(mod_id), running);
    const auto& affected = plan.affected;
    for (const auto& dependent : plan.stop) {
        if (dependent != mod_id) teardown_mod_resources(dependent);
    }
    teardown_mod_resources(mod_id);
    bool native_still_active = false;
    if (had_active_native) {
        const bool revoked = b_.shutdown_native_mod && b_.shutdown_native_mod(mod_id);
        native_still_active = !revoked;
    }
    if (b_.purge_vfs_cache) {
        b_.purge_vfs_cache();
    }
    const std::string effective_reason = native_still_active
        ? ("Quarantined while native plugin remains active (restart required): " + std::string(reason))
        : std::string(reason);
    if (b_.crash_guard) {
        b_.crash_guard->record_mod_error(mod_id, effective_reason, true);
    }
    SandboxUpdate update{};
    {
        std::lock_guard lock(mutex_);
        if (had_active_native && !native_still_active) {
            active_native_mods_.erase(std::string(mod_id));
        }
        for (auto& m : mods_) {
            if (m.id == mod_id) {
                m.loaded = false;
                m.native_active = native_still_active;
                m.quarantined = true;
                m.requires_restart = native_still_active;
                m.last_error = effective_reason;
                if (native_still_active) {
                    m.enabled = false;
                    toggle_overrides_[m.id] = false;
                    const auto saved = save_toggle_overrides_locked();
                    if (!saved.ok()) {
                        report_state_write_error_locked(
                            m.id, "Quarantined for this session. " + saved.error().context, nullptr);
                    }
                }
            } else if (affected.contains(m.id)) {
                m.loaded = m.native_active;
                m.requires_restart = m.native_active;
                m.last_error = "Dependency quarantined: " + std::string(mod_id);
            }
        }
        std::erase_if(mounted_user_mod_ids_, [&](const auto& id) {
            return id == mod_id || (affected.contains(id) && !active_native_mods_.contains(id));
        });
        update = recompute_all_sandbox_policies_locked();
    }
    publish_sandbox(update);
    return true;
}


ReloadSummary HotReloadManager::reset_safe_mode_and_reload() {
    std::string busy_err;
    LifecycleGate gate(*this, LifecycleOp::Reload, &busy_err);
    if (!gate) {
        if (b_.logger) b_.logger->log(ARK_LOG_WARN, "HotReload", "Skipped reset_safe_mode_and_reload: " + busy_err);
        return {.safe_mode = in_safe_mode(), .effective_sandbox = effective_sandbox_mode(), .busy = true};
    }
    const bool was_safe_mode = b_.crash_guard && b_.crash_guard->in_safe_mode();
    if (b_.crash_guard) {
        b_.crash_guard->exit_safe_mode();
    }
    ReloadSummary summary = reload_after_mutation();
    if (was_safe_mode) {
        summary.safe_mode = true;
        summary.requires_restart = true;
        summary.safe_mode_exit_scheduled =
            b_.crash_guard && b_.crash_guard->safe_mode_exit_scheduled();
    }
    return summary;
}

std::vector<ModRuntimeState> HotReloadManager::list_mods() const {
    std::lock_guard lock(mutex_);
    auto visible = mods_;
    for (auto& mod : visible) {
        if (const auto error = state_write_errors_.find(mod.id); error != state_write_errors_.end()) {
            mod.last_error = error->second;
        }
    }
    return visible;
}

ArkSandboxMode HotReloadManager::effective_sandbox_mode() const {
    std::lock_guard lock(mutex_);
    return sandbox_mode_;
}

bool HotReloadManager::in_safe_mode() const {
    return b_.crash_guard && b_.crash_guard->in_safe_mode();
}

std::string HotReloadManager::effective_base_files_dir() const {
    if (!b_.base_files_dir.empty()) {
        return b_.base_files_dir;
    }
    if (!b_.mods_root_dir.empty()) {
        const fs::path parent = core::path_from_utf8(b_.mods_root_dir).parent_path();
        if (!parent.empty()) return core::path_to_generic_utf8(parent);
    }
    if (!b_.state_file_path.empty()) {
        const fs::path parent = core::path_from_utf8(b_.state_file_path).parent_path();
        if (!parent.empty()) return core::path_to_generic_utf8(parent);
    }
    if (!b_.import_dir.empty()) {
        const fs::path parent = core::path_from_utf8(b_.import_dir).parent_path();
        if (!parent.empty()) return core::path_to_generic_utf8(parent);
    }
    return {};
}

bool HotReloadManager::disable_most_recent_mod(std::string* out_disabled_id, std::string* out_error) {
    LifecycleGate gate(*this, LifecycleOp::Toggle, out_error);
    if (!gate) return false;
    struct Candidate {
        std::string id;
        fs::file_time_type mtime = fs::file_time_type::min();
        bool is_native = false;
    };

    std::unordered_map<std::string, bool> overrides_copy;
    bool had_live_mods = false;
    {
        std::lock_guard lock(mutex_);
        overrides_copy = toggle_overrides_;
        had_live_mods = !mods_.empty();
    }

    auto is_enabled = [&](const std::string& id, bool default_en) -> bool {
        auto it = overrides_copy.find(id);
        return (it != overrides_copy.end()) ? it->second : default_en;
    };

    std::vector<Candidate> candidates;
    std::vector<core::ModManifest> scanned_snapshot;
    bool has_scanned_snapshot = false;
    if (!b_.mods_root_dir.empty()) {
        scanned_snapshot = ModScanner::scan_directory(b_.mods_root_dir, nullptr, /*include_disabled=*/true);
        has_scanned_snapshot = true;
        for (const auto& m : scanned_snapshot) {
            if (m.id.empty() || m.id == kBuiltinModManagerId) continue;
            if (!is_enabled(m.id, m.default_enabled)) continue;
            const std::string dir = derive_mod_dir(m);
            const fs::file_time_type mtime =
                dir.empty() ? fs::file_time_type::min() : newest_mod_mtime(core::path_from_utf8(dir));
            candidates.push_back(Candidate{m.id, mtime, m.is_native_entry()});
        }
    }
    if (candidates.empty()) {
        std::lock_guard lock(mutex_);
        for (const auto& m : mods_) {
            if (m.protected_mod || !m.enabled) continue;
            const fs::file_time_type mtime =
                m.mod_dir.empty() ? fs::file_time_type::min() : newest_mod_mtime(core::path_from_utf8(m.mod_dir));
            candidates.push_back(Candidate{m.id, mtime, m.is_native_binary});
        }
    }

    if (candidates.empty()) {
        if (out_error) *out_error = "No enabled user mods available to disable";
        return false;
    }

    std::sort(candidates.begin(), candidates.end(), [](const Candidate& a, const Candidate& b) {
        if (a.mtime != b.mtime) return a.mtime > b.mtime;
        return a.id < b.id;
    });
    const Candidate winner = candidates.front();

    {
        std::lock_guard lock(mutex_);
        const auto before = toggle_overrides_.find(winner.id);
        const auto previous = before == toggle_overrides_.end()
                                  ? std::nullopt
                                  : std::optional<bool>(before->second);
        toggle_overrides_[winner.id] = false;
        const auto saved = save_toggle_overrides_locked();
        if (!saved.ok()) {
            if (previous) toggle_overrides_[winner.id] = *previous;
            else toggle_overrides_.erase(winner.id);
            return report_state_write_error_locked(winner.id, saved.error().context, out_error);
        }
        state_write_errors_.erase(winner.id);
        for (auto& m : mods_) {
            if (m.id == winner.id) {
                m.enabled = false;
                if (m.is_native_binary) m.requires_restart = true;
                break;
            }
        }
    }

    if (had_live_mods && !winner.is_native) {
        (void)reload_mod_impl(winner.id, has_scanned_snapshot ? &scanned_snapshot : nullptr);
    }
    if (out_disabled_id) *out_disabled_id = winner.id;
    return true;
}


} // namespace ark::runtime
