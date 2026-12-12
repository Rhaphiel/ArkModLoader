#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "ark/core/manifest.hpp"
#include "host/capability_graph.hpp"
#include "host/module_registry.hpp"

namespace ark::runtime {

/**
 * Shared Pre-Flight Validation & CapabilityGraph Accounting for Native Extensions.
 *
 * Used identically by `RuntimeHost` (bundled first-party extensions) and `HotReloadManager`
 * (third-party native extensions) so both paths enforce the exact same Manifest v3 contract:
 *   1. `loader_api` SemVer range & `abi_min` C-ABI compatibility
 *   2. Topological `depends` / `dependencies` readiness
 *   3. Pre-load `required_binding_keys` evaluation against `ModuleRegistry` / `CapabilityGraph`
 */
struct NativeExtensionPreflightResult {
    bool ok = false;
    ModuleActivationState state = ModuleActivationState::Active;
    size_t required_bindings_total = 0;
    size_t required_bindings_satisfied = 0;
    std::vector<std::string> missing_bindings;
    std::string error;
};

[[nodiscard]] inline NativeExtensionPreflightResult evaluate_native_extension_preflight(
    const core::ModManifest& manifest,
    uint32_t provided_abi,
    const core::SemVer& loader_api_version,
    const ModuleRegistry* registry,
    const std::unordered_set<std::string>& active_extension_ids,
    const std::unordered_map<std::string, std::string>* unavailable_reasons = nullptr) {
    NativeExtensionPreflightResult out{};

    if (manifest.loader_api_range && !manifest.loader_api_range->matches(loader_api_version)) {
        out.state = ModuleActivationState::DegradedHookFailed;
        out.error = "Incompatible loader_api '" + manifest.loader_api +
                    "' (current " + loader_api_version.to_string() + ")";
        return out;
    }

    if (manifest.abi_min_packed.has_value() &&
        !core::ModManifest::is_abi_compatible(*manifest.abi_min_packed, provided_abi)) {
        out.state = ModuleActivationState::DegradedHookFailed;
        out.error = "Incompatible abi_min '" + manifest.abi_min + "' (host ABI " +
                    std::to_string(provided_abi >> 16) + "." + std::to_string(provided_abi & 0xFFFFu) + ")";
        return out;
    }

    for (const auto& dep : manifest.dependencies) {
        const bool active_ext = active_extension_ids.contains(dep.id);
        const bool active_kernel = registry && registry->is_module_active(dep.id);
        if (!active_ext && !active_kernel) {
            out.state = ModuleActivationState::DegradedHookFailed;
            std::string detail;
            if (unavailable_reasons) {
                if (const auto it = unavailable_reasons->find(dep.id); it != unavailable_reasons->end()) {
                    detail = it->second;
                }
            }
            if (detail.empty() && registry) {
                if (const auto* dep_node = registry->capability_graph().find_module(dep.id)) {
                    if (!dep_node->reason.empty()) {
                        detail = dep_node->reason;
                    } else if (is_activation_state_degraded(dep_node->state)) {
                        detail = std::string(module_activation_state_name(dep_node->state));
                    }
                }
            }
            out.error = detail.empty()
                            ? ("Required dependency not active: " + dep.id)
                            : ("Required dependency '" + dep.id + "' unavailable (" + detail + ")");
            return out;
        }
    }

    if (registry && !manifest.required_binding_keys.empty()) {
        const auto check = registry->evaluate_binding_keys(manifest.required_binding_keys);
        out.required_bindings_total = check.total;
        out.required_bindings_satisfied = check.satisfied;
        out.missing_bindings = check.missing;
        if (!check.ok()) {
            out.state = ModuleActivationState::DegradedMissingBindings;
            out.error = "Missing required game binding(s): ";
            for (size_t i = 0; i < check.missing.size() && i < 4u; ++i) {
                if (i > 0) out.error += ", ";
                out.error += check.missing[i];
            }
            if (check.missing.size() > 4u) {
                out.error += " (+" + std::to_string(check.missing.size() - 4u) + " more)";
            }
            return out;
        }
        out.state = check.enforcement_active ? ModuleActivationState::Active
                                             : ModuleActivationState::HostStubMode;
    } else {
        out.state = ModuleActivationState::Active;
    }

    out.ok = true;
    return out;
}

[[nodiscard]] inline bool verify_loaded_extension_abi(const core::ModManifest& manifest,
                                                      uint32_t reported_min_abi,
                                                      uint32_t provided_abi,
                                                      std::string& out_error) {
    if (!core::ModManifest::is_abi_compatible(reported_min_abi, provided_abi)) {
        out_error = "Native extension '" + manifest.id + "' requires incompatible ABI " +
                    std::to_string(reported_min_abi >> 16) + "." +
                    std::to_string(reported_min_abi & 0xFFFFu) +
                    " (host ABI " + std::to_string(provided_abi >> 16) + "." +
                    std::to_string(provided_abi & 0xFFFFu) + ")";
        return false;
    }
    if (manifest.abi_min_packed.has_value() && reported_min_abi > *manifest.abi_min_packed) {
        out_error = "Native extension '" + manifest.id + "' binary ABI requirement (" +
                    std::to_string(reported_min_abi >> 16) + "." +
                    std::to_string(reported_min_abi & 0xFFFFu) +
                    ") exceeds manifest abi_min '" + manifest.abi_min + "'";
        return false;
    }
    return true;
}

[[nodiscard]] inline ModuleCapabilityStatus make_native_extension_capability_node(
    const core::ModManifest& manifest,
    const NativeExtensionPreflightResult& preflight,
    ModuleActivationState final_state,
    std::string_view reason_override = {}) {
    ModuleCapabilityStatus node{};
    node.module_id = manifest.id;
    node.state = final_state;
    if (!reason_override.empty()) {
        node.reason.assign(reason_override);
    } else if (is_activation_state_degraded(final_state)) {
        node.reason = preflight.error;
    }
    node.required_bindings_total = preflight.required_bindings_total;
    node.required_bindings_satisfied = preflight.required_bindings_satisfied;
    node.missing_bindings = preflight.missing_bindings;
    node.declared_capabilities = manifest.provided_capabilities;
    if (!is_activation_state_degraded(final_state)) {
        node.active_capabilities = manifest.provided_capabilities;
    }
    return node;
}

} // namespace ark::runtime
