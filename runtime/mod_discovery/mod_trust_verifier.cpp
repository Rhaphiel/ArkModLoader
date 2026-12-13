#include "mod_discovery/hot_reload_internal.hpp"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <sstream>

#include "ark/core/crypto.hpp"
#include "ark/core/fs_utf8.hpp"
#include "data/amod_package.hpp"
#include "data/private_native_dcl.hpp"

namespace ark::runtime {

namespace fs = std::filesystem;
using namespace hot_reload_detail;

namespace hot_reload_detail {

std::optional<data::AmodTrustStore> build_trust_store(const std::vector<AmodTrustedPublisher>& pubs,
                                                     std::string_view base_dir,
                                                     std::string& error) {
    data::AmodTrustStore store;
    for (const auto& p : pubs) {
        store.add_key(data::AmodTrustedKey{
            p.key_id, p.publisher, p.public_key_hex, p.allow_native_code, p.allow_binding_profiles});
    }
    if (!base_dir.empty()) {
        const fs::path root = core::path_from_utf8(base_dir);
        if (!store.load_keyring(root / "amod_trust.json", error) ||
            !store.load_revocations(root / "amod_revocations.json", error)) return std::nullopt;
    }
    return store;
}

} // namespace hot_reload_detail

void HotReloadManager::add_trusted_publisher(AmodTrustedPublisher pub) {
    std::lock_guard lock(mutex_);
    for (auto& existing : trusted_publishers_) {
        if (existing.key_id == pub.key_id) {
            existing = std::move(pub);
            return;
        }
    }
    trusted_publishers_.push_back(std::move(pub));
}

AmodInspectSummary HotReloadManager::verify_amod_package(std::string_view amod_path,
                                                         bool require_trusted) const {
    AmodInspectSummary out;
    if (amod_path.empty()) {
        out.error = "Empty .amod package path";
        return out;
    }
    std::vector<AmodTrustedPublisher> pubs_copy;
    {
        std::lock_guard lock(mutex_);
        pubs_copy = trusted_publishers_;
    }
    const auto store = build_trust_store(pubs_copy, effective_base_files_dir(), out.error);
    if (!store) return out;
    const fs::path stage_parent = !b_.import_dir.empty()
                                      ? core::path_from_utf8(b_.import_dir)
                                      : (!b_.mods_root_dir.empty() ? core::path_from_utf8(b_.mods_root_dir)
                                                                   : fs::temp_directory_path());
    std::error_code ec;
    fs::create_directories(stage_parent, ec);
    const fs::path stage_dir = stage_parent / (".ark_amod_verify_" + std::to_string(next_archive_stage_seq()));

    data::AmodVerifyOptions vopts;
    vopts.loader_api_version = b_.loader_api_version;
    vopts.require_trusted_signature = require_trusted || b_.require_trusted_amod_signatures;
    vopts.extract_payload = false;

    const auto vres = data::AmodPackageVerifier::verify_package(core::path_from_utf8(amod_path), stage_dir, &*store, vopts);
    out.ok = vres.ok;
    out.signature_valid = vres.signature_valid;
    out.signed_by_trusted_key = vres.signed_by_trusted_key;
    out.contains_native_binary = vres.contains_native_binary;
    out.loader_api_compatible = vres.loader_api_compatible;
    out.package_type = std::string(data::amod_package_type_name(vres.metadata.package_type));
    out.id = vres.metadata.id;
    out.name = vres.metadata.name;
    out.version = vres.metadata.version.to_string();
    out.loader_api = vres.metadata.loader_api;
    out.publisher = vres.publisher;
    out.key_id = vres.key_id;
    out.native_abi = vres.metadata.native_abi;
    out.package_sha256 = vres.package_sha256;
    if (vres.metadata.profile_target) {
        out.target_platform = vres.metadata.profile_target->platform;
        out.target_arch = vres.metadata.profile_target->arch;
        out.target_build_id = vres.metadata.profile_target->build_id;
        out.target_profile_id = vres.metadata.profile_target->profile_id;
        out.target_game_version = vres.metadata.profile_target->game_version;
    }
    out.permissions = vres.metadata.permissions;
    out.high_risk_permissions = vres.high_risk_permissions;
    out.error = vres.error;
    return out;
}

ProfileInstallSummary HotReloadManager::install_profile_package(std::string_view amod_path,
                                                                std::string_view expected_platform,
                                                                std::string_view expected_arch,
                                                                std::string_view expected_build_id) {
    ProfileInstallSummary out;
    LifecycleGate gate(*this, LifecycleOp::Install, &out.error);
    if (!gate) return out;
    if (amod_path.empty()) {
        out.error = "Empty .amod profile package path";
        return out;
    }
    const fs::path profiles_root = !b_.profiles_dir.empty()
                                       ? core::path_from_utf8(b_.profiles_dir)
                                       : (!b_.mods_root_dir.empty()
                                              ? (core::path_from_utf8(b_.mods_root_dir).parent_path() / "profiles")
                                              : fs::path{});
    if (profiles_root.empty()) {
        out.error = "profiles_dir is not configured";
        return out;
    }

    std::vector<AmodTrustedPublisher> pubs_copy;
    {
        std::lock_guard lock(mutex_);
        pubs_copy = trusted_publishers_;
    }
    const auto store = build_trust_store(pubs_copy, effective_base_files_dir(), out.error);
    if (!store) return out;
    const fs::path stage_parent = !b_.import_dir.empty()
                                      ? core::path_from_utf8(b_.import_dir)
                                      : profiles_root;
    std::error_code ec;
    fs::create_directories(stage_parent, ec);
    const fs::path stage_dir = stage_parent / (".ark_profile_stage_" + std::to_string(next_archive_stage_seq()));

    data::AmodProfileInstallOptions iopts;
    iopts.loader_api_version = b_.loader_api_version;
    iopts.expected_platform = std::string(expected_platform);
    iopts.expected_arch = std::string(expected_arch);
    iopts.expected_build_id = std::string(expected_build_id);

    const auto ires = data::AmodProfileInstaller::install_profile_package(
        core::path_from_utf8(amod_path), profiles_root, stage_dir, &*store, iopts);
    out.ok = ires.ok;
    out.requires_restart = ires.requires_restart;
    out.profile_id = ires.profile_id;
    out.platform = ires.platform;
    out.arch = ires.arch;
    out.build_id = ires.build_id;
    out.game_version = ires.game_version;
    out.installed_path = ires.installed_path;
    out.publisher = ires.publisher;
    out.key_id = ires.key_id;
    out.error = ires.error;
    if (out.ok && b_.logger) {
        b_.logger->log(ARK_LOG_INFO, "HotReload",
                       "Installed signed binding profile '" + out.profile_id + "' (" + out.platform + "/" +
                           out.arch + ", build_id=" + out.build_id + ") to " + out.installed_path +
                           " (restart required)");
    }
    return out;
}


void HotReloadManager::apply_sandbox_policy_locked(const core::ModManifest& m,
                                                   bool protected_mod,
                                                   ModRuntimeState& st) const {
    st.server_is_official = server_is_official_;
    if (protected_mod) {
        st.declared_type = "VIS";
        st.display_type = "VIS";
        st.sandbox_declared = false;
        st.sandbox_enforced = false;
        st.risk_warning = false;
        st.high_risk_edit = false;
        st.risk_reason.clear();
        return;
    }
    const auto edit_it = high_risk_edit_mods_.find(m.id);
    const bool has_runtime_edit = (edit_it != high_risk_edit_mods_.end());
    const std::string_view edit_reason = has_runtime_edit ? std::string_view(edit_it->second) : std::string_view{};
    const auto pol = m.evaluate_sandbox_policy(server_is_official_, has_runtime_edit, edit_reason);
    st.declared_type = std::string(core::ModManifest::mod_category_code(pol.declared_type));
    st.display_type = std::string(core::ModManifest::mod_category_code(pol.display_type));
    st.sandbox_declared = pol.sandbox_declared;
    st.sandbox_enforced = pol.sandbox_enforced;
    st.risk_warning = pol.risk_warning;
    st.high_risk_edit = pol.high_risk_edit;
    st.risk_reason = pol.risk_reason;
}

HotReloadManager::SandboxUpdate HotReloadManager::recompute_all_sandbox_policies_locked() {
    ArkSandboxMode next = ARK_SANDBOX_STANDARD;
    for (auto& st : mods_) {
        if (st.protected_mod) {
            core::ModManifest dummy{};
            dummy.id = st.id;
            apply_sandbox_policy_locked(dummy, true, st);
            continue;
        }
        auto mit = known_manifests_.find(st.id);
        if (mit != known_manifests_.end()) {
            apply_sandbox_policy_locked(mit->second, false, st);
        } else if (auto nit = active_native_mods_.find(st.id); nit != active_native_mods_.end()) {
            apply_sandbox_policy_locked(nit->second, false, st);
        } else {
            core::ModManifest synth{};
            synth.id = st.id;
            synth.capabilities = st.capabilities;
            apply_sandbox_policy_locked(synth, false, st);
        }
        if (st.loaded && st.sandbox_enforced) {
            next = ARK_SANDBOX_OFFLINE;
        }
    }
    for (const auto& [nid, nm] : active_native_mods_) {
        const auto edit_it = high_risk_edit_mods_.find(nid);
        const bool has_edit = (edit_it != high_risk_edit_mods_.end());
        if (nm.requires_offline_sandbox(server_is_official_, has_edit)) {
            next = ARK_SANDBOX_OFFLINE;
            break;
        }
    }
    return set_sandbox_locked(next);
}

void HotReloadManager::evaluate_manifest_gate(const core::ModManifest& m,
                                              uint32_t granted_mask,
                                              bool protected_mod,
                                              ModRuntimeState& st) const {
    st.manifest_version = m.manifest_version;
    st.loader_api = m.loader_api;
    st.high_risk_capabilities = m.high_risk_capabilities();
    st.granted_capabilities = granted_mask & st.high_risk_capabilities;
    st.incompatible_api = false;
    st.awaiting_consent = false;
    st.pending_permissions.clear();

    if (m.loader_api_range && !m.loader_api_range->matches(b_.loader_api_version)) {
        st.incompatible_api = true;
        st.last_error = "Incompatible loader_api '" + m.loader_api +
                        "' (current " + b_.loader_api_version.to_string() + ")";
        return;
    }

    if (m.abi_min_packed.has_value()) {
        const uint32_t provided_abi = core::ModManifest::current_c_abi_version();
        if (!core::ModManifest::is_abi_compatible(*m.abi_min_packed, provided_abi)) {
            st.incompatible_api = true;
            st.last_error = "Incompatible abi_min '" + m.abi_min + "' (host ABI " +
                            std::to_string(ARK_API_VERSION_MAJOR_OF(provided_abi)) + "." +
                            std::to_string(ARK_API_VERSION_MINOR_OF(provided_abi)) + ")";
            return;
        }
    }

    if (!protected_mod && b_.enforce_permission_consent && m.requires_user_consent()) {
        const uint32_t pending = st.high_risk_capabilities & ~granted_mask;
        if (pending != ARK_CAP_NONE) {
            st.awaiting_consent = true;
            st.pending_permissions = core::ModManifest::capability_names(pending);
            std::string joined;
            for (size_t i = 0; i < st.pending_permissions.size(); ++i) {
                if (i > 0) joined += ", ";
                joined += st.pending_permissions[i];
            }
            st.last_error = "Awaiting user consent for permissions: " + joined;
        }
    }
}


bool HotReloadManager::grant_mod_permissions(std::string_view mod_id, uint32_t mask,
                                             bool auto_reload, std::string* out_error) {
    LifecycleGate gate(*this, LifecycleOp::Toggle, out_error);
    if (!gate) return false;
    const std::string id(mod_id);
    bool should_reload = false;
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

        const auto before = granted_consents_.find(id);
        const uint32_t previous = before != granted_consents_.end() ? before->second : ARK_CAP_NONE;
        const uint32_t req = mod->high_risk_capabilities;
        const uint32_t granted = previous | (mask & req);
        granted_consents_[id] = granted;
        const auto saved = save_toggle_overrides_locked();
        if (!saved.ok()) {
            if (previous != ARK_CAP_NONE) granted_consents_[id] = previous;
            else granted_consents_.erase(id);
            return report_state_write_error_locked(id, saved.error().context, out_error);
        }

        state_write_errors_.erase(id);
        mod->granted_capabilities = granted & req;
        const uint32_t remaining = req & ~granted;
        mod->awaiting_consent = b_.enforce_permission_consent && mod->manifest_version >= 2 && remaining != 0;
        mod->pending_permissions = core::ModManifest::capability_names(remaining);
        if (mod->is_native_binary && !mod->awaiting_consent && !mod->incompatible_api && mod->enabled && !mod->loaded) {
            mod->requires_restart = true;
        }
        should_reload = auto_reload && !mod->is_native_binary && mod->enabled && !mod->incompatible_api;
    }
    return !should_reload || apply_saved_change_gated(id, true, out_error);
}

bool HotReloadManager::revoke_mod_permissions(std::string_view mod_id, bool auto_reload,
                                              std::string* out_error) {
    LifecycleGate gate(*this, LifecycleOp::Toggle, out_error);
    if (!gate) return false;
    const std::string id(mod_id);
    bool reload_lua = false;
    bool stop_native = false;
    bool downgrade_lua = false;
    uint32_t reduced_capabilities = 0;
    std::vector<std::string> reduced_capability_ids;
    std::string error;
    {
        std::lock_guard lock(mutex_);
        const auto mod = std::find_if(mods_.begin(), mods_.end(),
                                      [&](const auto& m) { return m.id == id; });
        if (mod == mods_.end() || mod->protected_mod) {
            if (out_error) *out_error = "Mod not found or protected";
            return false;
        }

        granted_consents_.erase(id);
        mod->granted_capabilities = 0;
        const uint32_t risk = mod->high_risk_capabilities;
        if (b_.enforce_permission_consent && mod->manifest_version >= 2 && risk != 0) {
            mod->awaiting_consent = true;
            mod->pending_permissions = core::ModManifest::capability_names(risk);
            stop_native = active_native_mods_.contains(id);
            downgrade_lua = mod->loaded && !mod->entry_script.empty();
            reduced_capabilities = mod->capabilities & ~risk;
            if (downgrade_lua) {
                const auto manifest = known_manifests_.find(id);
                if (manifest != known_manifests_.end()) {
                    reduced_capability_ids = manifest->second.effective_capability_ids();
                    std::erase_if(reduced_capability_ids, [&](const auto& cap) {
                        return (core::ModManifest::parse_capability_id_to_flag(cap) & risk) != 0;
                    });
                }
            }
        }
        reload_lua = auto_reload && !mod->is_native_binary;
        const auto saved = save_toggle_overrides_locked();
        if (!saved.ok()) error = "Permission revocation is not saved: " + saved.error().context;
        else state_write_errors_.erase(id);
    }

    // A failed write never reinstates permissions already withdrawn in this process.
    if (downgrade_lua && b_.script_engine) {
        b_.script_engine->set_mod_capabilities(id, reduced_capabilities);
        b_.script_engine->set_mod_capability_ids(id, reduced_capability_ids);
    }
    if (stop_native) {
        const bool stopped = b_.shutdown_native_mod && b_.shutdown_native_mod(id);
        if (stopped) {
            teardown_mod_resources(id);
            {
                std::lock_guard lock(mutex_);
                active_native_mods_.erase(id);
                std::erase(mounted_user_mod_ids_, id);
                for (auto& mod : mods_) {
                    if (mod.id != id) continue;
                    mod.native_active = false;
                    mod.loaded = false;
                    mod.requires_restart = true;
                }
            }
            if (auto_reload) (void)reload_after_mutation();
        } else {
            if (!error.empty()) error += ". ";
            error += "Restart required to stop the native Mod";
            std::lock_guard lock(mutex_);
            for (auto& mod : mods_) {
                if (mod.id == id) mod.requires_restart = true;
            }
        }
    }
    if (reload_lua) (void)reload_mod_impl(id, nullptr);
    if (error.empty()) return true;

    std::lock_guard lock(mutex_);
    return report_state_write_error_locked(id, std::move(error), out_error);
}

uint32_t HotReloadManager::granted_mod_permissions(std::string_view mod_id) const {
    std::lock_guard lock(mutex_);
    auto it = granted_consents_.find(std::string(mod_id));
    return (it != granted_consents_.end()) ? it->second : ARK_CAP_NONE;
}


bool HotReloadManager::allow_unbundled_native_extensions() const {
    std::lock_guard lock(mutex_);
    return allow_unbundled_native_extensions_;
}

bool HotReloadManager::set_allow_unbundled_native_extensions(bool allowed, std::string* out_error) {
    LifecycleGate gate(*this, LifecycleOp::Toggle, out_error);
    if (!gate) return false;
    {
        std::lock_guard lock(mutex_);
        const bool prev = allow_unbundled_native_extensions_;
        allow_unbundled_native_extensions_ = allowed;
        const auto saved = save_toggle_overrides_locked();
        if (!saved.ok()) {
            allow_unbundled_native_extensions_ = prev;
            if (out_error) *out_error = saved.error().context;
            return false;
        }
        for (auto& m : mods_) {
            if (m.is_native_binary && m.enabled) {
                m.requires_restart = true;
            }
        }
    }
    if (b_.logger) {
        b_.logger->log(allowed ? ARK_LOG_WARN : ARK_LOG_INFO, "HotReload",
                       std::string("Unbundled signed native extension DCL opt-in ") +
                           (allowed ? "ENABLED (high-risk, restart required)" : "DISABLED"));
    }
    return true;
}

PlatformSecurityStatus HotReloadManager::platform_security_status() const {
    PlatformSecurityStatus st{};
    if (b_.query_platform_security) {
        st = b_.query_platform_security();
    } else {
        st.platform = b_.platform;
        st.native_abi = b_.native_abi;
        st.private_dcl_available = b_.supports_private_native_dcl;
    }
    {
        std::lock_guard lock(mutex_);
        st.allow_unbundled_native_extensions = allow_unbundled_native_extensions_;
    }
    const fs::path priv_dir = b_.private_files_dir.empty()
                                  ? core::path_from_utf8(effective_base_files_dir())
                                  : core::path_from_utf8(b_.private_files_dir);
    if (!priv_dir.empty()) {
        st.staged_dcl_count = static_cast<uint32_t>(
            data::PrivateNativeDclStore::count_staged_libraries(priv_dir));
    }
    return st;
}


void HotReloadManager::set_server_environment(bool is_official,
                                              ArkNetworkMode network_mode,
                                              std::string_view connected_url) {
    SandboxUpdate update{};
    {
        std::lock_guard lock(mutex_);
        server_is_official_ = is_official;
        server_network_mode_ = network_mode;
        if (!connected_url.empty()) {
            connected_server_url_ = std::string(connected_url);
        } else if (is_official && network_mode == ARK_NET_MODE_OFFICIAL) {
            connected_server_url_.clear();
        }
        update = recompute_all_sandbox_policies_locked();
    }
    publish_sandbox(update);
}

ServerEnvironmentInfo HotReloadManager::server_environment() const {
    std::lock_guard lock(mutex_);
    return ServerEnvironmentInfo{server_is_official_, server_network_mode_, connected_server_url_};
}

void HotReloadManager::report_mod_high_risk_edit(std::string_view mod_id, std::string_view reason) {
    if (mod_id.empty() || mod_id == kBuiltinModManagerId) return;
    SandboxUpdate update{};
    {
        std::lock_guard lock(mutex_);
        high_risk_edit_mods_[std::string(mod_id)] =
            reason.empty() ? "检测到判定或上传数据包高风险修改 (EDIT)" : std::string(reason);
        update = recompute_all_sandbox_policies_locked();
    }
    publish_sandbox(update);
}

void HotReloadManager::clear_mod_high_risk_edit(std::string_view mod_id) {
    if (mod_id.empty()) return;
    SandboxUpdate update{};
    {
        std::lock_guard lock(mutex_);
        if (high_risk_edit_mods_.erase(std::string(mod_id)) == 0) return;
        update = recompute_all_sandbox_policies_locked();
    }
    publish_sandbox(update);
}


} // namespace ark::runtime
