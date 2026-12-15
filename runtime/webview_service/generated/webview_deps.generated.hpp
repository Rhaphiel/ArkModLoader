// =============================================================================
// AUTO-GENERATED FROM runtime/webview_service/module.yaml — DO NOT EDIT BY HAND
// Regenerate via: python tools/gen_module_topology.py
// =============================================================================
#pragma once

#include "ark/core/core_facets.hpp"
#include "host/runtime_module.hpp"
#include "host/service_locator.hpp"

namespace ark::runtime {

struct WebviewDeps {
    core::IVfsFacet* vfs_facet = nullptr;
    core::IModBusFacet* mod_bus_facet = nullptr;
};

class WebviewModuleBase : public ManifestRuntimeModule {
public:
    WebviewModuleBase() : ManifestRuntimeModule(manifests::kWebview) {}

    void bind_dependencies(const ServiceLocator& services,
                           const core::CoreFacetBundle& facets) final {
        (void)services;
        (void)facets;
        deps_.vfs_facet = facets.vfs;
        deps_.mod_bus_facet = facets.mod_bus;
    }

protected:
    [[nodiscard]] const WebviewDeps& deps() const noexcept { return deps_; }

private:
    WebviewDeps deps_{};
};

} // namespace ark::runtime
