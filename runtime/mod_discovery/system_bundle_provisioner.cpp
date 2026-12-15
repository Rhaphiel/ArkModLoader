#include "mod_discovery/hot_reload_internal.hpp"

#include <algorithm>
#include <cstdint>
#include <filesystem>

#include "ark/core/fs_utf8.hpp"
#include "wasm_host/wasm_host_port.hpp"

namespace ark::runtime {

namespace fs = std::filesystem;

namespace hot_reload_detail {

bool is_reserved_system_mod_id(std::string_view id) noexcept {
    static constexpr std::string_view ids[] = {
        "ark.mod_manager", "ark.live_art", "ark.world", "ark.partners", "ark.story",
        "ark.modes", "ark.replay", "ark.diagnostics", "ark.updater",
    };
    return std::ranges::find(ids, id) != std::end(ids);
}

} // namespace hot_reload_detail

bool HotReloadManager::load_script_entries(const core::ModManifest& mod, std::string& error) {
    if (!mod.wasm_entry.empty()) {
        if (!b_.wasm_host) {
            error = "WebAssembly host is unavailable";
            return false;
        }
        if (!b_.wasm_host->load(mod.id, core::path_from_utf8(derive_mod_dir(mod)), mod.wasm_entry,
                               mod.wasm_memory_limit_mib, mod.capabilities, error)) return false;
    }
    if (!b_.script_engine || !mod.has_lua_entry()) return true;

    b_.script_engine->set_mod_capabilities(mod.id, mod.capabilities);
    b_.script_engine->set_mod_capability_ids(mod.id, mod.effective_capability_ids());
    b_.script_engine->set_mod_experimental_apis(mod.id, mod.allows_experimental_apis());
    b_.script_engine->set_mod_memory_limit(mod.id, mod.lua_memory_limit_mib);
    if (mod.id == kBuiltinModManagerId && b_.embedded_manager && b_.load_embedded_manager) {
        return b_.load_embedded_manager(mod.priority, error);
    }
    if (!mod.mod_directory.empty()) {
        std::error_code ec;
        const fs::path root_canon = fs::weakly_canonical(core::path_from_utf8(mod.mod_directory), ec);
        const fs::path script_canon = ec ? fs::path{} : fs::weakly_canonical(core::path_from_utf8(mod.entry_script), ec);
        if (ec || !hot_reload_detail::is_strictly_inside_root(script_canon, root_canon)) {
            error = "Refusing to execute entry_script outside mod directory";
            return false;
        }
    }
    return b_.script_engine->execute_file(mod.id, mod.priority, mod.entry_script, &error);
}

void HotReloadManager::teardown_mod_resources(std::string_view mod_id) {
    if (mod_id.empty()) return;
    if (b_.main_thread) b_.main_thread->end_mod_generation(mod_id);
    {
        std::lock_guard lock(mutex_);
        high_risk_edit_mods_.erase(std::string(mod_id));
    }
    if (b_.script_engine)   b_.script_engine->remove_callbacks_for_mod(mod_id);
    if (b_.wasm_host) b_.wasm_host->unload(mod_id);
    if (b_.module_registry) b_.module_registry->notify_mod_unload(mod_id);
    if (b_.on_mod_unload)   b_.on_mod_unload(mod_id);
    if (b_.vfs) {
        b_.vfs->unmount_mod(mod_id);
    }
}

void HotReloadManager::mount_mod_assets(const core::ModManifest& mod) {
    if (mod.asset_root.empty()) return;
    if (!mod.mod_directory.empty()) {
        std::error_code ec;
        const fs::path root_canon = fs::weakly_canonical(core::path_from_utf8(mod.mod_directory), ec);
        const fs::path asset_canon = ec ? fs::path{} : fs::weakly_canonical(core::path_from_utf8(mod.asset_root), ec);
        if (ec || (asset_canon != root_canon && !hot_reload_detail::is_strictly_inside_root(asset_canon, root_canon))) {
            return;
        }
    }
    if (b_.vfs) {
        if (mod.id == kBuiltinModManagerId) {
            // Keep ark.mod_manager's bundled CJK font strictly scoped to ark.mod_manager/*
            // so it only styles Mod Manager / loader UI and never leaks into stock game Fonts/*.
            b_.vfs->mount_directory(mod.id, mod.priority, mod.id, mod.asset_root);
            std::error_code ec;
            const fs::path asset_root = core::path_from_utf8(mod.asset_root);
            const fs::path img_dir = asset_root / "img";
            if (fs::is_directory(img_dir, ec) && !ec) {
                b_.vfs->mount_directory(mod.id, mod.priority, "img", core::path_to_generic_utf8(img_dir));
            }
            ec.clear();
            const fs::path semibold_font = asset_root / "Fonts" / "L2-Semibold.ttf";
            if (fs::is_regular_file(semibold_font, ec) && !ec) {
                b_.vfs->mount_file(mod.id, INT32_MAX - 100, "ark.mod_manager/Fonts/L2-Semibold.ttf",
                                   core::path_to_generic_utf8(semibold_font));
            }
        } else {
            b_.vfs->mount_directory(mod.id, mod.priority, "", mod.asset_root);
            b_.vfs->mount_directory(mod.id, mod.priority, mod.id, mod.asset_root);
        }
        std::error_code ec;
        const fs::path atlas_dir = core::path_from_utf8(mod.asset_root) / core::path_from_utf8(mod.id) / "atlases";
        if (fs::is_directory(atlas_dir, ec) && !ec) {
            b_.vfs->mount_directory(mod.id, mod.priority, mod.id + "/atlases", core::path_to_generic_utf8(atlas_dir));
        }
    }
    if (b_.on_mod_assets_mounted) {
        b_.on_mod_assets_mounted(mod.id, mod.asset_root);
    }
}


} // namespace ark::runtime
