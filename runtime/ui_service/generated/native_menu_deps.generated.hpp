// =============================================================================
// AUTO-GENERATED FROM runtime/ui_service/native_menu/module.yaml — DO NOT EDIT BY HAND
// Regenerate via: python tools/gen_module_topology.py
// =============================================================================
#pragma once

#include "ark/core/core_facets.hpp"
#include "gameplay_service/gameplay_port.hpp"
#include "host/runtime_module.hpp"
#include "host/runtime_services_port.hpp"
#include "host/service_locator.hpp"
#include "storage_service/settings_port.hpp"
#include "ui_service/touch_port.hpp"
#include "ui_service/ui_bridge_port.hpp"
#include "webview_service/webview_port.hpp"

namespace ark::runtime {

struct NativeMenuDeps {
    ISettingsPort* settings = nullptr;
    IUiBridgePort* ui_bridge = nullptr;
    IGameplayPort* gameplay = nullptr;
    IRuntimeServicesRegistryPort* runtime_services_registry = nullptr;
    ITouchRouterPort* touch_router = nullptr;
    IWebViewPort* web_view = nullptr;
    core::IHookFacet* hook_facet = nullptr;
    core::IVfsFacet* vfs_facet = nullptr;
};

class NativeMenuModuleBase : public ManifestRuntimeModule {
public:
    NativeMenuModuleBase() : ManifestRuntimeModule(manifests::kNativeMenu) {}

    void bind_dependencies(const ServiceLocator& services,
                           const core::CoreFacetBundle& facets) final {
        (void)services;
        (void)facets;
        deps_.settings = &services.require<ISettingsPort>();
        deps_.ui_bridge = &services.require<IUiBridgePort>();
        deps_.gameplay = services.get<IGameplayPort>();
        deps_.runtime_services_registry = services.get<IRuntimeServicesRegistryPort>();
        deps_.touch_router = services.get<ITouchRouterPort>();
        deps_.web_view = services.get<IWebViewPort>();
        deps_.hook_facet = facets.hook;
        deps_.vfs_facet = facets.vfs;
    }

protected:
    [[nodiscard]] const NativeMenuDeps& deps() const noexcept { return deps_; }

private:
    NativeMenuDeps deps_{};
};

} // namespace ark::runtime
