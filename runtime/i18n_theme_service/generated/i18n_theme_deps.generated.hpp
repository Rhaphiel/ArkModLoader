// =============================================================================
// AUTO-GENERATED FROM runtime/i18n_theme_service/module.yaml — DO NOT EDIT BY HAND
// Regenerate via: python tools/gen_module_topology.py
// =============================================================================
#pragma once

#include "ark/core/core_facets.hpp"
#include "audio_service/audio_port.hpp"
#include "host/runtime_module.hpp"
#include "host/service_locator.hpp"
#include "song_select_service/song_select_port.hpp"
#include "ui_service/scene_lifecycle_port.hpp"
#include "ui_service/ui_tree_port.hpp"
#include "vfs_service/vfs_port.hpp"

namespace ark::runtime {

struct I18nThemeDeps {
    IAudioPort* audio = nullptr;
    ISceneLifecyclePort* scene_lifecycle = nullptr;
    ISongSelectPort* song_select = nullptr;
    IUiTreePort* ui_tree = nullptr;
    IVfsPort* vfs = nullptr;
    core::IHookFacet* hook_facet = nullptr;
    const core::IRttiFacet* rtti_facet = nullptr;
    core::IVfsFacet* vfs_facet = nullptr;
    core::IModBusFacet* mod_bus_facet = nullptr;
};

class I18nThemeModuleBase : public ManifestRuntimeModule {
public:
    I18nThemeModuleBase() : ManifestRuntimeModule(manifests::kI18nTheme) {}

    void bind_dependencies(const ServiceLocator& services,
                           const core::CoreFacetBundle& facets) final {
        (void)services;
        (void)facets;
        deps_.audio = services.get<IAudioPort>();
        deps_.scene_lifecycle = services.get<ISceneLifecyclePort>();
        deps_.song_select = services.get<ISongSelectPort>();
        deps_.ui_tree = services.get<IUiTreePort>();
        deps_.vfs = services.get<IVfsPort>();
        deps_.hook_facet = facets.hook;
        deps_.rtti_facet = facets.rtti;
        deps_.vfs_facet = facets.vfs;
        deps_.mod_bus_facet = facets.mod_bus;
    }

protected:
    [[nodiscard]] const I18nThemeDeps& deps() const noexcept { return deps_; }

private:
    I18nThemeDeps deps_{};
};

} // namespace ark::runtime
