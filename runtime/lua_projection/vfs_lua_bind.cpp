#include "script_host/bindings/lua_bind_common.hpp"
#include "script_host/bindings/lua_bindings.hpp"
#include "lua_projection/text_asset.hpp"

#include "ark/core/fs_utf8.hpp"
#include "ark/core/vfs.hpp"
#include "data/zip_archive.hpp"
#include "platform_bridge/platform_bridge_service.hpp"
#include "sandbox_service/isolation_port.hpp"
#include "storage_service/mod_storage_port.hpp"
#include "ui_service/scene_lifecycle_port.hpp"
#include "vfs_service/vfs_hook_service.hpp"

#include <filesystem>
#include <string>
#include <string_view>

namespace ark::runtime {

using lua_bind::get_host;
using lua_bind::caller_mod_id;
using lua_bind::arg_sv;

static std::optional<std::string> resolve_host_path_lua(LuaScriptHost* host, const char* vpath) {
    if (!host || !vpath || vpath[0] == '\0') return std::nullopt;
    if (auto* vfs_hook = host->service<VfsHookService>()) return vfs_hook->resolve_host_path(vpath);
    if (auto* vfs = host->service<core::VirtualFileSystem>()) {
        if (auto r = vfs->resolve(vpath)) return r->host_path;
    }
    return std::nullopt;
}

namespace {

namespace fs = std::filesystem;

int failed(lua_State* L, const char* message) {
    lua_pushnil(L);
    lua_pushstring(L, message);
    return 2;
}

bool safe_import_path(std::string_view path) {
    return SecureZipExtractor::is_safe_relative_entry_path(path) &&
           !SecureZipExtractor::is_blocked_executable_filename(path);
}

void read_str_or_array_field(lua_State* L, int idx, const char* field, std::vector<std::string>& out) {
    lua_getfield(L, idx, field);
    if (lua_istable(L, -1)) {
        const lua_Integer n = luaL_len(L, -1);
        for (lua_Integer i = 1; i <= n; ++i) {
            lua_geti(L, -1, i);
            if (const char* s = lua_tostring(L, -1)) out.emplace_back(s);
            lua_pop(L, 1);
        }
    } else if (const char* single = lua_tostring(L, -1)) {
        out.emplace_back(single);
    }
    lua_pop(L, 1);
}

std::optional<uint64_t> add_rewrite_rule_lua(core::VirtualFileSystem& vfs, const std::string& mod,
                                             std::string_view scope, std::string_view pattern,
                                             std::string_view target, int32_t default_priority,
                                             lua_State* L, std::string* err) {
    core::VfsRewriteRuleSpec spec;
    spec.priority = default_priority;
    spec.match_mode = core::VfsRewriteMatchMode::Glob;
    spec.pattern.assign(pattern);
    spec.target.assign(target);
    if (lua_istable(L, 4)) {
        spec.priority = lua_bind::int_field(L, 4, "priority", spec.priority);
        const std::string mode = lua_bind::string_field(L, 4, "match_mode");
        if (mode == "exact") spec.match_mode = core::VfsRewriteMatchMode::Exact;
        else if (mode == "prefix") spec.match_mode = core::VfsRewriteMatchMode::Prefix;
        else if (!mode.empty() && mode != "glob") {
            if (err) *err = "match_mode must be 'exact', 'prefix', or 'glob'";
            return std::nullopt;
        }
        read_str_or_array_field(L, 4, "exclude", spec.excludes);
        read_str_or_array_field(L, 4, "excludes", spec.excludes);
        read_str_or_array_field(L, 4, "scenes", spec.scene_filters);
    }
    return vfs.add_rewrite_rule_scoped(mod, scope, std::move(spec), err);
}

core::VfsListOptions decode_vfs_list_options(lua_State* L) {
    core::VfsListOptions opts;
    if (!lua_istable(L, 2)) return opts;
    auto read_bool = [&](const char* k, bool& dst) {
        lua_getfield(L, 2, k);
        if (lua_isboolean(L, -1)) dst = lua_toboolean(L, -1) != 0;
        lua_pop(L, 1);
    };
    read_bool("recursive", opts.recursive);
    read_bool("include_apk", opts.include_apk);
    read_bool("include_vfs", opts.include_vfs);
    const int lim = lua_bind::int_field(L, 2, "limit", 0);
    if (lim > 0) opts.limit = static_cast<size_t>(lim);
    read_str_or_array_field(L, 2, "ext", opts.extensions);
    return opts;
}

} // namespace

int lua_vfs_find_song_asset(lua_State* L) {
    const auto song = arg_sv(L, 1);
    const auto filename = arg_sv(L, 2);
    auto* host = get_host(L);
    auto* vfs = host ? host->service<core::VirtualFileSystem>() : nullptr;
    if (!vfs || !is_valid_custom_song_id(song) || !safe_import_path(filename)) {
        return failed(L, "Invalid song asset path");
    }
    const std::string owner = "live_catalog:" + std::string(song);
    const auto resolved = vfs->resolve("songs/" + std::string(song) + "/" + std::string(filename));
    std::error_code ec;
    if (!resolved || (resolved->owner_mod_id != owner && resolved->owner_mod_id != caller_mod_id(L)) ||
        !fs::is_regular_file(core::path_from_utf8(resolved->host_path), ec)) {
        return failed(L, "Song asset is not mounted");
    }
    lua_pushlstring(L, resolved->host_path.data(), resolved->host_path.size());
    return 1;
}

int lua_vfs_read_song_text(lua_State* L) {
    const int results = lua_vfs_find_song_asset(L);
    if (results != 1) return results;
    const fs::path path = core::path_from_utf8(arg_sv(L, -1));
    return lua_bind::read_text_asset(L, path, 2 * 1024 * 1024, /*allow_empty=*/false);
}

int lua_vfs_describe_asset(lua_State* L) {
    const auto raw_path = arg_sv(L, 1);
    auto* host = get_host(L);
    auto* vfs = host ? host->service<core::VirtualFileSystem>() : nullptr;
    if (!vfs) return failed(L, "VFS service unavailable");
    if (raw_path.empty()) return failed(L, "virtual_path is required");

    auto desc = vfs->describe_asset(raw_path, true);
    if (desc.virtual_path.empty()) return failed(L, "Invalid virtual asset path");

    // If not overridden by VFS, consult VfsHookService for base/APK host resolution if available.
    if (!desc.exists) {
        if (auto* vfs_hook = host->service<VfsHookService>()) {
            if (auto base_hp = vfs_hook->resolve_host_path(desc.virtual_path)) {
                desc.exists = true;
                desc.source = core::VfsAssetSource::ApkOrBase;
                desc.host_path = std::move(*base_hp);
            }
        }
    }

    const std::string caller = caller_mod_id(L);
    const bool is_manager = caller.empty() || caller == "ark.mod_manager";
    const bool owned_by_caller =
        !desc.owner_mod_id.empty() && !caller.empty() &&
        core::VirtualFileSystem::owner_matches_scope_public(desc.owner_mod_id, caller);

    bool authorized = is_manager || owned_by_caller ||
                      desc.source == core::VfsAssetSource::Missing ||
                      desc.source == core::VfsAssetSource::ApkOrBase;
    if (!authorized && !desc.host_path.empty()) {
        if (auto* pb = host->service<PlatformBridgeService>()) {
            const std::string mod_root =
                host->service<IModStoragePort>() ? host->service<IModStoragePort>()->mod_files_root(caller) : "";
            authorized = pb->is_confined_import_path(caller, desc.host_path, mod_root, true, false);
        }
    }

    auto source_str = [](core::VfsAssetSource s) -> const char* {
        switch (s) {
            case core::VfsAssetSource::ExactFile: return "exact_file";
            case core::VfsAssetSource::DirectoryMount: return "dir_mount";
            case core::VfsAssetSource::RewriteRule: return "rewrite_rule";
            case core::VfsAssetSource::ApkOrBase: return "apk_or_base";
            case core::VfsAssetSource::Missing:
            default: return "missing";
        }
    };

    lua_newtable(L);
    lua_pushboolean(L, desc.exists ? 1 : 0);
    lua_setfield(L, -2, "exists");
    lua_pushlstring(L, desc.virtual_path.data(), desc.virtual_path.size());
    lua_setfield(L, -2, "virtual_path");
    lua_pushstring(L, source_str(desc.source));
    lua_setfield(L, -2, "source");
    lua_pushboolean(L, desc.is_override ? 1 : 0);
    lua_setfield(L, -2, "is_override");
    lua_pushboolean(L, desc.is_virtual_alias ? 1 : 0);
    lua_setfield(L, -2, "is_virtual_alias");
    lua_pushboolean(L, owned_by_caller ? 1 : 0);
    lua_setfield(L, -2, "owned_by_caller");
    lua_pushboolean(L, authorized ? 1 : 0);
    lua_setfield(L, -2, "authorized");
    lua_pushinteger(L, static_cast<lua_Integer>(desc.priority));
    lua_setfield(L, -2, "priority");
    lua_pushinteger(L, static_cast<lua_Integer>(desc.layer_count));
    lua_setfield(L, -2, "layer_count");
    lua_pushinteger(L, static_cast<lua_Integer>(desc.mount_generation));
    lua_setfield(L, -2, "mount_generation");
    lua_pushinteger(L, static_cast<lua_Integer>(desc.size_bytes));
    lua_setfield(L, -2, "size_bytes");
    lua_pushinteger(L, static_cast<lua_Integer>(desc.mtime_ms));
    lua_setfield(L, -2, "mtime_ms");
    lua_pushlstring(L, desc.active_scene.data(), desc.active_scene.size());
    lua_setfield(L, -2, "active_scene");
    if (!desc.virtual_target.empty()) {
        lua_pushlstring(L, desc.virtual_target.data(), desc.virtual_target.size());
        lua_setfield(L, -2, "virtual_target");
    }
    if (authorized && !desc.owner_mod_id.empty()) {
        lua_pushlstring(L, desc.owner_mod_id.data(), desc.owner_mod_id.size());
        lua_setfield(L, -2, "owner_mod_id");
    }
    if (authorized && !desc.scope.empty()) {
        lua_pushlstring(L, desc.scope.data(), desc.scope.size());
        lua_setfield(L, -2, "scope");
    }
    if (authorized && !desc.host_path.empty()) {
        lua_pushlstring(L, desc.host_path.data(), desc.host_path.size());
        lua_setfield(L, -2, "host_path");
    }
    return 1;
}

int lua_vfs_invalidate_scope(lua_State* L) {
    auto* host = get_host(L);
    auto* vfs = host ? host->service<core::VirtualFileSystem>() : nullptr;
    if (!vfs) return failed(L, "VFS service unavailable");

    std::string scope;
    int opts_idx = 2;
    if (lua_type(L, 1) == LUA_TSTRING) {
        scope = lua_tostring(L, 1);
    } else if (lua_istable(L, 1)) {
        opts_idx = 1;
    }
    if (!scope.empty() && !core::VirtualFileSystem::is_valid_scope(scope)) {
        return failed(L, "Invalid VFS scope name");
    }

    bool unmount = false;
    bool clear_rewrites = false;
    bool purge_textures = true;
    bool purge_path_cache = true;
    if (lua_istable(L, opts_idx)) {
        auto read_b = [&](const char* k, bool& dst) {
            lua_getfield(L, opts_idx, k);
            if (lua_isboolean(L, -1)) dst = lua_toboolean(L, -1) != 0;
            lua_pop(L, 1);
        };
        read_b("unmount", unmount);
        read_b("clear_rewrites", clear_rewrites);
        read_b("purge_textures", purge_textures);
        read_b("purge_path_cache", purge_path_cache);
    }

    const std::string caller = caller_mod_id(L);
    const size_t removed = vfs->invalidate_scope(caller, scope, unmount, clear_rewrites);
    bool path_purged = false;
    if (purge_path_cache) {
        if (auto* vfs_hook = host->service<VfsHookService>()) {
            path_purged = vfs_hook->purge_game_path_cache();
        } else {
            vfs->invalidate_caches();
            path_purged = true;
        }
    }
    bool tex_purged = false;
    if (purge_textures) {
        if (auto* scenes = host->service<ISceneLifecyclePort>()) {
            tex_purged = scenes->purge_texture_cache();
        }
    }

    lua_newtable(L);
    lua_pushboolean(L, 1);
    lua_setfield(L, -2, "ok");
    lua_pushlstring(L, scope.data(), scope.size());
    lua_setfield(L, -2, "scope");
    lua_pushinteger(L, static_cast<lua_Integer>(removed));
    lua_setfield(L, -2, "removed_entries");
    lua_pushinteger(L, static_cast<lua_Integer>(vfs->mount_generation()));
    lua_setfield(L, -2, "mount_generation");
    lua_pushboolean(L, path_purged ? 1 : 0);
    lua_setfield(L, -2, "path_cache_purged");
    lua_pushboolean(L, tex_purged ? 1 : 0);
    lua_setfield(L, -2, "texture_cache_purged");
    return 1;
}

#include "generated/idl_vfs_lua_bind.generated.hpp"

namespace lua_bind {

void register_vfs(ILuaBindingRegistrar& reg)         { idl_register_vfs(reg); }
void register_song_assets(ILuaBindingRegistrar& reg) { idl_register_song_assets(reg); }

} // namespace lua_bind

} // namespace ark::runtime
