#include "script_host/bindings/lua_bind_common.hpp"
#include "script_host/bindings/lua_bindings.hpp"

#include "chart_service/catalog_port.hpp"
#include "chart_service/custom_chart_port.hpp"
#include "chart_service/live_catalog_service.hpp"
#include "sandbox_service/isolation_port.hpp"
#include "ui_service/ui_bridge_port.hpp"

#include <optional>
#include <string>
#include <string_view>

namespace ark::runtime {

using lua_bind::push_pack_table;
using lua_bind::push_song_table;

inline LiveSongSpec decode_live_song_spec(lua_State* L, int idx, const std::string& owner);

namespace {

void read_rc_file_map(lua_State* L, int table_idx, const char* field, std::map<int32_t, std::string>& out) {
    lua_getfield(L, lua_absindex(L, table_idx), field);
    if (lua_istable(L, -1)) {
        for (lua_pushnil(L); lua_next(L, -2) != 0; lua_pop(L, 1)) {
            lua_Integer rc = -1;
            if (lua_isinteger(L, -2)) {
                rc = lua_tointeger(L, -2);
            } else if (lua_type(L, -2) == LUA_TSTRING) {
                // Never coerce numeric keys while iterating with lua_next.
                size_t size = 0;
                const char* key = lua_tolstring(L, -2, &size);
                if (size == 1 && key[0] >= '0' && key[0] <= '4') rc = key[0] - '0';
            }
            if (rc >= 0 && rc <= 4 && lua_isstring(L, -1)) {
                size_t len = 0;
                if (const char* v = lua_tolstring(L, -1, &len); v && len > 0) out[static_cast<int32_t>(rc)].assign(v, len);
            }
        }
    }
    lua_pop(L, 1);
}

LiveSongSpec decode_live_song_spec_ext(lua_State* L, int idx, const std::string& owner) {
    LiveSongSpec spec = decode_live_song_spec(L, idx, owner);
    read_rc_file_map(L, idx, "aff_files", spec.aff_files);
    read_rc_file_map(L, idx, "jacket_files", spec.jacket_files);
    read_rc_file_map(L, idx, "small_jacket_files", spec.small_jacket_files);
    read_rc_file_map(L, idx, "audio_files", spec.audio_files);
    read_rc_file_map(L, idx, "background_files", spec.background_files);
    return spec;
}

std::optional<CustomSongScorePolicy> parse_custom_score_policy(std::string_view sv) noexcept {
    if (sv == "local_only") return CustomSongScorePolicy::LocalOnly;
    return sv == "not_saved" ? std::optional{CustomSongScorePolicy::NotSaved} : std::nullopt;
}
const char* custom_score_policy_name(CustomSongScorePolicy pol) noexcept {
    return pol == CustomSongScorePolicy::LocalOnly ? "local_only" : "not_saved";
}

} // namespace

std::optional<std::string> resolve_bg_path_lua(ICatalogPort& catalog, lua_State* L) {
    const char* song_id = luaL_checkstring(L, 1);
    if (!song_id || song_id[0] == '\0') return std::nullopt;
    int32_t diff = -1;
    int oi = 0;
    if (lua_isinteger(L, 2)) {
        diff = static_cast<int32_t>(lua_tointeger(L, 2));
        if (lua_istable(L, 3)) oi = 3;
    } else if (lua_istable(L, 2)) {
        oi = 2;
    }
    CatalogBgResolveOptions opts;
    if (oi > 0) {
        lua_getfield(L, oi, "prefer_inverse");
        if (lua_isboolean(L, -1)) opts.prefer_inverse = lua_toboolean(L, -1) != 0;
        lua_pop(L, 1);
        if (lua_bind::string_field(L, oi, "time_of_day") == "night") opts.night = true;
        if (auto res = lua_bind::string_field(L, oi, "resolution"); !res.empty()) opts.resolution = std::move(res);
    }
    return catalog.resolve_bg_path(song_id, diff, opts);
}

bool read_cascade_flag(lua_State* L) {
    if (lua_isboolean(L, 2)) return lua_toboolean(L, 2) != 0;
    if (lua_istable(L, 2)) {
        lua_getfield(L, 2, "cascade_songs");
        const bool v = lua_isboolean(L, -1) && lua_toboolean(L, -1) != 0;
        lua_pop(L, 1);
        return v;
    }
    return false;
}

#include "generated/idl_live_catalog_lua_bind.generated.hpp"

namespace lua_bind {

void register_catalog(ILuaBindingRegistrar& reg) {
    idl_register_catalog(reg);
}

} // namespace lua_bind

} // namespace ark::runtime
