// =============================================================================
// AUTO-GENERATED FROM runtime/**/module.yaml — DO NOT EDIT BY HAND
// Regenerate via: python tools/gen_module_topology.py
// =============================================================================
#pragma once

#include <array>
#include <span>
#include <string_view>

#include "script_host/bindings/lua_bindings.hpp"

namespace ark::runtime::lua_bind::generated {

using LuaRegistrarFn = void (*)(ILuaBindingRegistrar&);

struct ModuleLuaRegistrarEntry {
    std::string_view module_id;
    std::span<const LuaRegistrarFn> registrars;
};

inline constexpr std::array<LuaRegistrarFn, 6> kBaseLuaRegistrars = {
    &lua_bind::register_root,
    &lua_bind::register_events,
    &lua_bind::register_manager,
    &lua_bind::register_json,
    &lua_bind::register_reflect,
    &lua_bind::register_wasm,
};

namespace detail {

inline constexpr std::array<LuaRegistrarFn, 1> kAnomalyLuaRegistrars = {&lua_bind::register_anomaly};
inline constexpr std::array<LuaRegistrarFn, 2> kRegistryLuaRegistrars = {&lua_bind::register_registry, &lua_bind::register_hooks};
inline constexpr std::array<LuaRegistrarFn, 1> kNotePipelineLuaRegistrars = {&lua_bind::register_notes};
inline constexpr std::array<LuaRegistrarFn, 3> kStorageLuaRegistrars = {&lua_bind::register_storage, &lua_bind::register_history, &lua_bind::register_profile};
inline constexpr std::array<LuaRegistrarFn, 1> kNetLuaRegistrars = {&lua_bind::register_net};
inline constexpr std::array<LuaRegistrarFn, 1> kUiBridgeLuaRegistrars = {&lua_bind::register_ui_extensions};
inline constexpr std::array<LuaRegistrarFn, 1> kIpcLuaRegistrars = {&lua_bind::register_ipc};
inline constexpr std::array<LuaRegistrarFn, 2> kPlatformBridgeLuaRegistrars = {&lua_bind::register_platform, &lua_bind::register_import_assets};
inline constexpr std::array<LuaRegistrarFn, 2> kTouchLuaRegistrars = {&lua_bind::register_ui, &lua_bind::register_fx};
inline constexpr std::array<LuaRegistrarFn, 2> kVfsLuaRegistrars = {&lua_bind::register_vfs, &lua_bind::register_song_assets};
inline constexpr std::array<LuaRegistrarFn, 1> kAudioLuaRegistrars = {&lua_bind::register_audio};
inline constexpr std::array<LuaRegistrarFn, 5> kCatalogLuaRegistrars = {&lua_bind::register_charts, &lua_bind::register_aff, &lua_bind::register_unlocks, &lua_bind::register_parser, &lua_bind::register_object};
inline constexpr std::array<LuaRegistrarFn, 1> kChartPipelineLuaRegistrars = {&lua_bind::register_chart_pipeline};
inline constexpr std::array<LuaRegistrarFn, 1> kLiveCatalogLuaRegistrars = {&lua_bind::register_catalog};
inline constexpr std::array<LuaRegistrarFn, 1> kGameplayLuaRegistrars = {&lua_bind::register_game};
inline constexpr std::array<LuaRegistrarFn, 1> kGfxLuaRegistrars = {&lua_bind::register_gfx};
inline constexpr std::array<LuaRegistrarFn, 1> kInputPipelineLuaRegistrars = {&lua_bind::register_input_pipeline};
inline constexpr std::array<LuaRegistrarFn, 4> kSongSelectLuaRegistrars = {&lua_bind::register_song_select, &lua_bind::register_play, &lua_bind::register_results, &lua_bind::register_scenes};
inline constexpr std::array<LuaRegistrarFn, 2> kI18nThemeLuaRegistrars = {&lua_bind::register_i18n, &lua_bind::register_theme};
inline constexpr std::array<LuaRegistrarFn, 1> kWebviewLuaRegistrars = {&lua_bind::register_webview};
inline constexpr std::array<LuaRegistrarFn, 2> kNativeMenuLuaRegistrars = {&lua_bind::register_pause_ui, &lua_bind::register_settings};

} // namespace detail

inline constexpr std::array<ModuleLuaRegistrarEntry, 21> kModuleLuaRegistrars = {
    ModuleLuaRegistrarEntry{"anomaly", std::span<const LuaRegistrarFn>{detail::kAnomalyLuaRegistrars}},
    ModuleLuaRegistrarEntry{"registry", std::span<const LuaRegistrarFn>{detail::kRegistryLuaRegistrars}},
    ModuleLuaRegistrarEntry{"note_pipeline", std::span<const LuaRegistrarFn>{detail::kNotePipelineLuaRegistrars}},
    ModuleLuaRegistrarEntry{"storage", std::span<const LuaRegistrarFn>{detail::kStorageLuaRegistrars}},
    ModuleLuaRegistrarEntry{"net", std::span<const LuaRegistrarFn>{detail::kNetLuaRegistrars}},
    ModuleLuaRegistrarEntry{"ui_bridge", std::span<const LuaRegistrarFn>{detail::kUiBridgeLuaRegistrars}},
    ModuleLuaRegistrarEntry{"ipc", std::span<const LuaRegistrarFn>{detail::kIpcLuaRegistrars}},
    ModuleLuaRegistrarEntry{"platform_bridge", std::span<const LuaRegistrarFn>{detail::kPlatformBridgeLuaRegistrars}},
    ModuleLuaRegistrarEntry{"touch", std::span<const LuaRegistrarFn>{detail::kTouchLuaRegistrars}},
    ModuleLuaRegistrarEntry{"vfs", std::span<const LuaRegistrarFn>{detail::kVfsLuaRegistrars}},
    ModuleLuaRegistrarEntry{"audio", std::span<const LuaRegistrarFn>{detail::kAudioLuaRegistrars}},
    ModuleLuaRegistrarEntry{"catalog", std::span<const LuaRegistrarFn>{detail::kCatalogLuaRegistrars}},
    ModuleLuaRegistrarEntry{"chart_pipeline", std::span<const LuaRegistrarFn>{detail::kChartPipelineLuaRegistrars}},
    ModuleLuaRegistrarEntry{"live_catalog", std::span<const LuaRegistrarFn>{detail::kLiveCatalogLuaRegistrars}},
    ModuleLuaRegistrarEntry{"gameplay", std::span<const LuaRegistrarFn>{detail::kGameplayLuaRegistrars}},
    ModuleLuaRegistrarEntry{"gfx", std::span<const LuaRegistrarFn>{detail::kGfxLuaRegistrars}},
    ModuleLuaRegistrarEntry{"input_pipeline", std::span<const LuaRegistrarFn>{detail::kInputPipelineLuaRegistrars}},
    ModuleLuaRegistrarEntry{"song_select", std::span<const LuaRegistrarFn>{detail::kSongSelectLuaRegistrars}},
    ModuleLuaRegistrarEntry{"i18n_theme", std::span<const LuaRegistrarFn>{detail::kI18nThemeLuaRegistrars}},
    ModuleLuaRegistrarEntry{"webview", std::span<const LuaRegistrarFn>{detail::kWebviewLuaRegistrars}},
    ModuleLuaRegistrarEntry{"native_menu", std::span<const LuaRegistrarFn>{detail::kNativeMenuLuaRegistrars}},
};

[[nodiscard]] constexpr std::span<const LuaRegistrarFn> find_module_lua_registrars(
    std::string_view module_id) noexcept {
    for (const auto& entry : kModuleLuaRegistrars) {
        if (entry.module_id == module_id) return entry.registrars;
    }
    return {};
}

inline void register_base_lua_projections(ILuaBindingRegistrar& reg) {
    for (const LuaRegistrarFn fn : kBaseLuaRegistrars) {
        fn(reg);
    }
}

inline bool register_module_lua_projections(std::string_view module_id, ILuaBindingRegistrar& reg) {
    const auto regs = find_module_lua_registrars(module_id);
    for (const LuaRegistrarFn fn : regs) {
        fn(reg);
    }
    return !regs.empty();
}

inline void register_all_kernel_lua_projections(ILuaBindingRegistrar& reg) {
    register_base_lua_projections(reg);
    for (const auto& entry : kModuleLuaRegistrars) {
        for (const LuaRegistrarFn fn : entry.registrars) {
            fn(reg);
        }
    }
}

} // namespace ark::runtime::lua_bind::generated
