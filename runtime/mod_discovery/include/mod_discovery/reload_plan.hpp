#pragma once

#include <set>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "ark/core/manifest.hpp"

namespace ark::runtime::hot_reload_detail {

using ManifestMap = std::unordered_map<std::string, core::ModManifest>;

struct RunningMod {
    core::SemVer version;
    std::vector<core::ModDependency> dependencies;
    std::vector<core::ModIncompatibility> conflicts;
    bool native;
};

struct RunningMods {
    std::vector<std::string> order;
    std::unordered_map<std::string, RunningMod> instances;
};

RunningMods snapshot_running(const std::vector<std::string>& mounted, const ManifestMap& known,
                             const ManifestMap& active_native);

struct ReloadCandidates {
    ManifestMap disk;
    std::unordered_map<std::string, std::string> unavailable;
    std::vector<core::ProvidedDependency> host;
    std::unordered_set<std::string> high_risk_edits;
    core::SemVer loader_api;
    bool official = true;
};

struct ReloadPlan {
    std::set<std::string> affected;
    std::vector<std::string> stop;
    std::vector<std::string> keep;
    core::PartialLoadPlan activation;
    std::string error;
    bool requires_restart = false;
};

// A quarantine only follows live dependents. A reload additionally considers
// candidate dependencies and versioned incompatibilities.
ReloadPlan plan_quarantine(const std::string& target, const RunningMods& running);
ReloadPlan plan_reload(const std::string& target, const RunningMods& running, const ReloadCandidates& candidates);

} // namespace ark::runtime::hot_reload_detail
