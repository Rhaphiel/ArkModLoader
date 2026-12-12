#include "mod_discovery/reload_plan.hpp"

#include <algorithm>
#include <unordered_set>

namespace ark::runtime::hot_reload_detail {

RunningMods snapshot_running(const std::vector<std::string>& mounted, const ManifestMap& known,
                             const ManifestMap& active_native) {
    RunningMods running;
    running.order = mounted;
    for (const auto& id : mounted) {
        if (auto it = known.find(id); it != known.end()) {
            const auto& m = it->second;
            running.instances.emplace(id, RunningMod{m.version, m.dependencies, m.incompatibilities, false});
        }
    }
    for (const auto& [id, m] : active_native) {
        running.instances.insert_or_assign(id, RunningMod{m.version, m.dependencies, m.incompatibilities, true});
    }
    return running;
}

namespace {

ReloadPlan affected_mods(const std::string& target, const RunningMods& running, const ReloadCandidates* next) {
    std::unordered_map<std::string, std::vector<std::string>> dependents;
    auto add = [&](const std::string& id, const auto& dependencies, const auto& conflicts) {
        for (const auto& dep : dependencies) dependents[dep.id].push_back(id);
        if (!next) return;
        // Only the declaring mod needs reconsideration. A conflicting provider
        // must not be silently upgraded just because its consumer was edited.
        for (const auto& conflict : conflicts) {
            const auto live = running.instances.find(conflict.id);
            const auto disk = next->disk.find(conflict.id);
            if ((live != running.instances.end() && conflict.matches_version(live->second.version)) ||
                (disk != next->disk.end() && !next->unavailable.contains(conflict.id) &&
                 conflict.matches_version(disk->second.version))) {
                dependents[conflict.id].push_back(id);
            }
        }
    };
    for (const auto& [id, m] : running.instances) add(id, m.dependencies, m.conflicts);
    if (next) {
        for (const auto& [id, m] : next->disk) {
            if (m.is_native_entry() || next->unavailable.contains(id)) continue;
            add(id, m.dependencies, m.incompatibilities);
        }
    }

    ReloadPlan plan;
    plan.affected.insert(target);
    std::vector<std::string> queue{target};
    for (size_t i = 0; i < queue.size(); ++i) {
        auto it = dependents.find(queue[i]);
        if (it == dependents.end()) continue;
        for (const auto& id : it->second) {
            if (plan.affected.insert(id).second) queue.push_back(id);
        }
    }
    for (const auto& id : running.order) {
        if (!plan.affected.contains(id)) {
            plan.keep.push_back(id);
        } else if (auto it = running.instances.find(id); it == running.instances.end() || !it->second.native) {
            plan.stop.push_back(id);
        }
    }
    std::ranges::reverse(plan.stop);
    return plan;
}

} // namespace

ReloadPlan plan_quarantine(const std::string& target, const RunningMods& running) {
    return affected_mods(target, running, nullptr);
}

ReloadPlan plan_reload(const std::string& target, const RunningMods& running, const ReloadCandidates& next) {
    auto plan = affected_mods(target, running, &next);
    std::vector<core::ModManifest> candidates;
    std::unordered_set<std::string> ids;
    for (const auto& id : plan.affected) {
        auto live = running.instances.find(id);
        auto disk = next.disk.find(id);
        if ((live != running.instances.end() && live->second.native) ||
            (disk != next.disk.end() && disk->second.is_native_entry())) {
            plan.requires_restart = true;
            plan.error = "Restart required for native mod: " + id;
            return plan;
        }
        if (disk != next.disk.end() && !next.unavailable.contains(id)) {
            candidates.push_back(disk->second);
            ids.insert(id);
        }
    }

    auto provided = next.host;
    for (const auto& p : provided) ids.insert(p.id);
    for (const auto& [id, live] : running.instances) {
        if (!plan.affected.contains(id) && ids.insert(id).second) {
            provided.push_back({id, live.version, true, {}});
        }
    }
    for (const auto& [id, m] : next.disk) {
        if (!ids.insert(id).second) continue;
        auto reason = next.unavailable.find(id);
        provided.push_back({id, m.version, false,
                            reason == next.unavailable.end() ? "Not active" : reason->second});
    }
    plan.activation = core::ModResolver::resolve_partial(
        candidates, provided, next.loader_api, core::ModManifest::current_c_abi_version(), next.official);
    for (const auto& mod : plan.activation.ordered_mods) {
        if (next.high_risk_edits.contains(mod.id) && mod.requires_offline_sandbox(next.official, true)) {
            plan.activation.offline_sandbox_required = true;
            break;
        }
    }
    for (const auto& rejected : plan.activation.rejected_mods) {
        if (rejected.id == target && running.instances.contains(target)) {
            plan.error = rejected.reason;
            break;
        }
    }
    return plan;
}

} // namespace ark::runtime::hot_reload_detail
