// =============================================================================
// AUTO-GENERATED FROM runtime/chart_service/live_catalog/module.yaml — DO NOT EDIT BY HAND
// Regenerate via: python tools/gen_module_topology.py
// =============================================================================
#pragma once

#include "ark/core/core_facets.hpp"
#include "chart_service/catalog_port.hpp"
#include "chart_service/custom_chart_port.hpp"
#include "chart_service/parser_extension_port.hpp"
#include "host/runtime_module.hpp"
#include "host/service_locator.hpp"
#include "sandbox_service/isolation_port.hpp"
#include "ui_service/scene_lifecycle_port.hpp"

namespace ark::runtime {

struct LiveCatalogDeps {
    ICatalogPort* catalog = nullptr;
    ICustomChartPort* custom_chart = nullptr;
    IParserExtensionPort* parser_extension = nullptr;
    ISandboxIsolationPort* sandbox_isolation = nullptr;
    ISceneLifecyclePort* scene_lifecycle = nullptr;
    core::IHookFacet* hook_facet = nullptr;
    const core::IRttiFacet* rtti_facet = nullptr;
    core::IVfsFacet* vfs_facet = nullptr;
    core::IModBusFacet* mod_bus_facet = nullptr;
};

class LiveCatalogModuleBase : public ManifestRuntimeModule {
public:
    LiveCatalogModuleBase() : ManifestRuntimeModule(manifests::kLiveCatalog) {}

    void bind_dependencies(const ServiceLocator& services,
                           const core::CoreFacetBundle& facets) final {
        (void)services;
        (void)facets;
        deps_.catalog = &services.require<ICatalogPort>();
        deps_.custom_chart = &services.require<ICustomChartPort>();
        deps_.parser_extension = services.get<IParserExtensionPort>();
        deps_.sandbox_isolation = services.get<ISandboxIsolationPort>();
        deps_.scene_lifecycle = services.get<ISceneLifecyclePort>();
        deps_.hook_facet = facets.hook;
        deps_.rtti_facet = facets.rtti;
        deps_.vfs_facet = facets.vfs;
        deps_.mod_bus_facet = facets.mod_bus;
    }

protected:
    [[nodiscard]] const LiveCatalogDeps& deps() const noexcept { return deps_; }

private:
    LiveCatalogDeps deps_{};
};

} // namespace ark::runtime
