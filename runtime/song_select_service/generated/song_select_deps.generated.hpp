// =============================================================================
// AUTO-GENERATED FROM runtime/song_select_service/module.yaml — DO NOT EDIT BY HAND
// Regenerate via: python tools/gen_module_topology.py
// =============================================================================
#pragma once

#include "ark/core/core_facets.hpp"
#include "chart_service/catalog_port.hpp"
#include "chart_service/parser_extension_port.hpp"
#include "gameplay_service/gameplay_port.hpp"
#include "history_service/history_port.hpp"
#include "hook_service/hook_arbitration_port.hpp"
#include "host/runtime_module.hpp"
#include "host/service_locator.hpp"
#include "ui_service/ui_bridge_port.hpp"

namespace ark::runtime {

struct SongSelectDeps {
    ICatalogPort* catalog = nullptr;
    IHistoryPort* history = nullptr;
    IHookArbitrationPort* hook_arbitration = nullptr;
    IUiBridgePort* ui_bridge = nullptr;
    IGameplayPort* gameplay = nullptr;
    IParserExtensionPort* parser_extension = nullptr;
    core::IHookFacet* hook_facet = nullptr;
    const core::IRttiFacet* rtti_facet = nullptr;
};

class SongSelectModuleBase : public ManifestRuntimeModule {
public:
    SongSelectModuleBase() : ManifestRuntimeModule(manifests::kSongSelect) {}

    void bind_dependencies(const ServiceLocator& services,
                           const core::CoreFacetBundle& facets) final {
        (void)services;
        (void)facets;
        deps_.catalog = &services.require<ICatalogPort>();
        deps_.history = &services.require<IHistoryPort>();
        deps_.hook_arbitration = &services.require<IHookArbitrationPort>();
        deps_.ui_bridge = &services.require<IUiBridgePort>();
        deps_.gameplay = services.get<IGameplayPort>();
        deps_.parser_extension = services.get<IParserExtensionPort>();
        deps_.hook_facet = facets.hook;
        deps_.rtti_facet = facets.rtti;
    }

protected:
    [[nodiscard]] const SongSelectDeps& deps() const noexcept { return deps_; }

private:
    SongSelectDeps deps_{};
};

} // namespace ark::runtime
