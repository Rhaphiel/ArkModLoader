// =============================================================================
// AUTO-GENERATED FROM runtime/chart_pipeline/module.yaml — DO NOT EDIT BY HAND
// Regenerate via: python tools/gen_module_topology.py
// =============================================================================
#pragma once

#include "ark/core/core_facets.hpp"
#include "chart_service/parser_extension_port.hpp"
#include "host/runtime_module.hpp"
#include "host/service_locator.hpp"
#include "note_pipeline/note_pipeline_port.hpp"
#include "sandbox_service/isolation_port.hpp"

namespace ark::runtime {

struct ChartPipelineDeps {
    INotePipelinePort* note_pipeline = nullptr;
    ISandboxIsolationPort* sandbox_isolation = nullptr;
    IParserExtensionPort* parser_extension = nullptr;
    core::IHookFacet* hook_facet = nullptr;
    core::IModBusFacet* mod_bus_facet = nullptr;
};

class ChartPipelineModuleBase : public ManifestRuntimeModule {
public:
    ChartPipelineModuleBase() : ManifestRuntimeModule(manifests::kChartPipeline) {}

    void bind_dependencies(const ServiceLocator& services,
                           const core::CoreFacetBundle& facets) final {
        (void)services;
        (void)facets;
        deps_.note_pipeline = &services.require<INotePipelinePort>();
        deps_.sandbox_isolation = &services.require<ISandboxIsolationPort>();
        deps_.parser_extension = services.get<IParserExtensionPort>();
        deps_.hook_facet = facets.hook;
        deps_.mod_bus_facet = facets.mod_bus;
    }

protected:
    [[nodiscard]] const ChartPipelineDeps& deps() const noexcept { return deps_; }

private:
    ChartPipelineDeps deps_{};
};

} // namespace ark::runtime
