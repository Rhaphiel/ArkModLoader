#include "script_host/bindings/lua_bind_common.hpp"
#include "script_host/bindings/lua_bindings.hpp"

#include "i18n_theme_service/i18n_theme_service.hpp"

#include <string>
#include <vector>

namespace ark::runtime {

namespace {

void read_theme_str_or_array(lua_State* L, int idx, const char* key, std::vector<std::string>& out) {
    lua_getfield(L, idx, key);
    if (lua_istable(L, -1)) {
        const lua_Integer n = luaL_len(L, -1);
        for (lua_Integer i = 1; i <= n; ++i) {
            lua_geti(L, -1, i);
            if (const char* s = lua_tostring(L, -1)) out.emplace_back(s);
            lua_pop(L, 1);
        }
    } else if (const char* s = lua_tostring(L, -1)) {
        out.emplace_back(s);
    }
    lua_pop(L, 1);
}

void read_theme_string_map(lua_State* L, int idx, const char* key, std::unordered_map<std::string, std::string>& out) {
    lua_getfield(L, idx, key);
    if (lua_istable(L, -1)) {
        lua_pushnil(L);
        while (lua_next(L, -2) != 0) {
            if (lua_type(L, -2) == LUA_TSTRING && lua_type(L, -1) == LUA_TSTRING) {
                out.insert_or_assign(lua_tostring(L, -2), lua_tostring(L, -1));
            }
            lua_pop(L, 1);
        }
    }
    lua_pop(L, 1);
}

} // namespace

static size_t load_i18n_table_lua(I18nThemeService& svc,
                                  const std::string& owner,
                                  const char* loc,
                                  int32_t prio,
                                  lua_State* L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    size_t count = 0;
    lua_pushnil(L);
    while (lua_next(L, 1) != 0) {
        if (lua_type(L, -2) == LUA_TSTRING && lua_type(L, -1) == LUA_TSTRING &&
            svc.set_translation(owner, loc, lua_tostring(L, -2), lua_tostring(L, -1), prio)) {
            ++count;
        }
        lua_pop(L, 1);
    }
    return count;
}

static bool register_theme_lua(I18nThemeService& svc, const std::string& owner, lua_State* L) {
    const char* id = luaL_checkstring(L, 1);
    luaL_checktype(L, 2, LUA_TTABLE);
    ThemeSpec spec{};
    spec.id = id ? id : "";
    spec.owner_mod_id = owner;
    spec.name = lua_bind::string_field(L, 2, "name");
    spec.author = lua_bind::string_field(L, 2, "author");
    spec.menu_bgm = lua_bind::string_field(L, 2, "menu_bgm");
    spec.song_select_bgm = lua_bind::string_field(L, 2, "song_select_bgm");
    spec.priority = lua_bind::int_field(L, 2, "priority", 200);
    read_theme_string_map(L, 2, "assets", spec.assets);
    read_theme_string_map(L, 2, "sfx", spec.sfx);
    read_theme_string_map(L, 2, "i18n", spec.i18n);

    lua_getfield(L, 2, "rewrite_rules");
    if (lua_istable(L, -1)) {
        const lua_Integer n = luaL_len(L, -1);
        for (lua_Integer i = 1; i <= n; ++i) {
            lua_geti(L, -1, i);
            if (lua_istable(L, -1)) {
                const int rt = lua_gettop(L);
                core::VfsRewriteRuleSpec rule{};
                rule.pattern = lua_bind::string_field(L, rt, "pattern");
                rule.target = lua_bind::string_field(L, rt, "target");
                rule.priority = lua_bind::int_field(L, rt, "priority", 0);
                const std::string mode = lua_bind::string_field(L, rt, "match_mode");
                if (mode == "exact") rule.match_mode = core::VfsRewriteMatchMode::Exact;
                else if (mode == "prefix") rule.match_mode = core::VfsRewriteMatchMode::Prefix;
                else rule.match_mode = core::VfsRewriteMatchMode::Glob;
                read_theme_str_or_array(L, rt, "exclude", rule.excludes);
                read_theme_str_or_array(L, rt, "excludes", rule.excludes);
                read_theme_str_or_array(L, rt, "scenes", rule.scene_filters);
                if (!rule.pattern.empty() && !rule.target.empty()) {
                    spec.rewrite_rules.push_back(std::move(rule));
                }
            }
            lua_pop(L, 1);
        }
    }
    lua_pop(L, 1);
    return svc.register_theme(std::move(spec));
}

int lua_theme_restore(lua_State* L) {
    auto* host = lua_bind::get_host(L);
    auto* svc = host ? host->service<I18nThemeService>() : nullptr;
    if (!svc) {
        lua_pushnil(L);
        lua_pushliteral(L, "i18n_theme service unavailable");
        return 2;
    }
    ThemeRestoreOptions opts{};
    if (lua_istable(L, 1)) {
        auto read_b = [&](const char* k, bool& dst) {
            lua_getfield(L, 1, k);
            if (lua_isboolean(L, -1)) dst = lua_toboolean(L, -1) != 0;
            lua_pop(L, 1);
        };
        read_b("clear_base", opts.clear_base);
        read_b("clear_scoped", opts.clear_scoped);
        read_b("purge_textures", opts.purge_textures);
        read_theme_str_or_array(L, 1, "scope", opts.vfs_scopes);
        read_theme_str_or_array(L, 1, "scopes", opts.vfs_scopes);
        read_theme_str_or_array(L, 1, "verify_paths", opts.verify_paths);
    } else if (lua_type(L, 1) == LUA_TSTRING) {
        opts.vfs_scopes.emplace_back(lua_tostring(L, 1));
    }

    const auto rep = svc->restore_theme(lua_bind::caller_mod_id(L), opts);
    lua_newtable(L);
    lua_pushboolean(L, rep.restored ? 1 : 0);
    lua_setfield(L, -2, "restored");
    lua_pushboolean(L, rep.had_base_theme ? 1 : 0);
    lua_setfield(L, -2, "had_base_theme");
    lua_pushboolean(L, rep.had_scoped_theme ? 1 : 0);
    lua_setfield(L, -2, "had_scoped_theme");
    lua_pushboolean(L, rep.path_cache_purged ? 1 : 0);
    lua_setfield(L, -2, "path_cache_purged");
    lua_pushboolean(L, rep.texture_cache_purged ? 1 : 0);
    lua_setfield(L, -2, "texture_cache_purged");
    lua_pushinteger(L, static_cast<lua_Integer>(rep.cleared_vfs_entries));
    lua_setfield(L, -2, "cleared_vfs_entries");
    lua_pushinteger(L, static_cast<lua_Integer>(rep.vfs_mount_generation));
    lua_setfield(L, -2, "vfs_mount_generation");
    lua_createtable(L, static_cast<int>(rep.synced_assets.size()), 0);
    for (size_t i = 0; i < rep.synced_assets.size(); ++i) {
        const auto& a = rep.synced_assets[i];
        lua_newtable(L);
        lua_pushlstring(L, a.virtual_path.data(), a.virtual_path.size());
        lua_setfield(L, -2, "path");
        lua_pushboolean(L, a.overridden ? 1 : 0);
        lua_setfield(L, -2, "overridden");
        lua_pushlstring(L, a.owner_mod_id.data(), a.owner_mod_id.size());
        lua_setfield(L, -2, "owner_mod_id");
        lua_pushlstring(L, a.source.data(), a.source.size());
        lua_setfield(L, -2, "source");
        lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
    }
    lua_setfield(L, -2, "synced_assets");
    return 1;
}

#include "generated/idl_i18n_theme_lua_bind.generated.hpp"

namespace lua_bind {

void register_i18n(ILuaBindingRegistrar& reg) {
    idl_register_i18n(reg);
}

void register_theme(ILuaBindingRegistrar& reg) {
    idl_register_theme(reg);
}

} // namespace lua_bind

} // namespace ark::runtime
