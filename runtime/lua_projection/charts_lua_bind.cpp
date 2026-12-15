#include "script_host/bindings/lua_bind_common.hpp"
#include "script_host/bindings/lua_bindings.hpp"

#include "chart_service/aff_document.hpp"
#include "chart_service/catalog_service.hpp"
#include "chart_service/custom_chart_service.hpp"
#include "chart_service/parser_extension_port.hpp"
#include "sandbox_service/isolation_port.hpp"

#include <map>
#include <string>
#include <utility>
#include <vector>

namespace ark::runtime {

static bool register_custom_chart_impl(CustomChartService& charts,
                                       LuaScriptHost* host,
                                       const std::string& owner_mod_id,
                                       int32_t priority,
                                       const char* song_id,
                                       const char* song_json,
                                       const char* pack_id,
                                       const char* pack_json,
                                       const char* chart_dir,
                                       std::string* err) {
    CustomChartEntry entry;
    entry.owner_mod_id = owner_mod_id;
    entry.song_id = song_id;
    entry.song_json_object = song_json;
    entry.pack_id = pack_id;
    entry.pack_json_object = pack_json;
    entry.chart_host_dir = chart_dir;
    entry.priority = priority;
    const bool ok = charts.register_chart(std::move(entry), err);
    if (ok && host && host->service<ISandboxIsolationPort>()) {
        host->service<ISandboxIsolationPort>()->register_protected_song(song_id);
    }
    return ok;
}

#include "generated/idl_charts_lua_bind.generated.hpp"

namespace {

const char* aff_type_name(AffEventType t) noexcept {
    switch (t) {
        case AffEventType::Timing:       return "timing";
        case AffEventType::Tap:          return "tap";
        case AffEventType::Hold:         return "hold";
        case AffEventType::Arc:          return "arc";
        case AffEventType::Camera:       return "camera";
        case AffEventType::SceneControl: return "scenecontrol";
        default:                         return "custom";
    }
}

void push_string_list(lua_State* L, const std::vector<std::string>& items) {
    lua_createtable(L, static_cast<int>(items.size()), 0);
    for (size_t i = 0; i < items.size(); ++i) {
        lua_pushstring(L, items[i].c_str());
        lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
    }
}

void read_string_list(lua_State* L, int table_idx, const char* key, std::vector<std::string>& out) {
    lua_getfield(L, table_idx, key);
    if (lua_istable(L, -1)) {
        const lua_Integer n = luaL_len(L, -1);
        for (lua_Integer i = 1; i <= n; ++i) {
            lua_geti(L, -1, i);
            if (const char* s = lua_tostring(L, -1)) out.emplace_back(s);
            lua_pop(L, 1);
        }
    }
    lua_pop(L, 1);
}

// The editable map represents the last value of each key. Keep the original
// sequence so repeated extension headers survive unrelated edits.
void read_aff_headers(lua_State* L, AffDocument& doc) {
    std::map<std::string, std::string> values;
    lua_getfield(L, 1, "headers");
    if (lua_istable(L, -1)) {
        lua_pushnil(L);
        while (lua_next(L, -2)) {
            if (lua_type(L, -2) == LUA_TSTRING && lua_isstring(L, -1)) {
                const std::string key = lua_tostring(L, -2);
                if (key != "AudioOffset" && key != "TimingPointDensityFactor") {
                    values[key] = lua_tostring(L, -1);
                }
            }
            lua_pop(L, 1);
        }
    }
    lua_pop(L, 1);

    lua_getfield(L, 1, "source_headers");
    if (lua_istable(L, -1)) {
        for (size_t i = 1, count = lua_rawlen(L, -1); i <= count; ++i) {
            lua_rawgeti(L, -1, static_cast<lua_Integer>(i));
            if (lua_istable(L, -1)) {
                auto key = lua_bind::string_field(L, -1, "key");
                if (values.contains(key)) {
                    doc.extra_headers.emplace_back(std::move(key), lua_bind::string_field(L, -1, "value"));
                }
            }
            lua_pop(L, 1);
        }
    }
    lua_pop(L, 1);
    for (auto it = doc.extra_headers.rbegin(); it != doc.extra_headers.rend(); ++it) {
        if (auto node = values.extract(it->first); node) it->second = std::move(node.mapped());
    }
    doc.extra_headers.insert(doc.extra_headers.end(), values.begin(), values.end());
}

} // namespace

namespace lua_bind {

void push_pack_table(lua_State* L, const CatalogPack& p) {
    encode_catalog_pack(L, p);
    lua_pushstring(L, p.display_name("en").c_str());
    lua_setfield(L, -2, "name");
}

void push_song_table(lua_State* L, const CatalogSong& s) {
    encode_catalog_song(L, s);
    lua_pushstring(L, s.display_title("en").c_str());
    lua_setfield(L, -2, "title");
    {
        bool any_alias = false;
        for (const auto& d : s.difficulties) {
            if (d.rating_class_alias != 0) { any_alias = true; break; }
        }
        if (any_alias) {
            lua_getfield(L, -1, "difficulties");
            if (lua_istable(L, -1)) {
                for (size_t i = 0; i < s.difficulties.size(); ++i) {
                    if (s.difficulties[i].rating_class_alias != 0) {
                        lua_rawgeti(L, -1, static_cast<lua_Integer>(i + 1));
                        if (lua_istable(L, -1)) {
                            lua_pushinteger(L, s.difficulties[i].rating_class_alias);
                            lua_setfield(L, -2, "rating_class_alias");
                        }
                        lua_pop(L, 1);
                    }
                }
            }
            lua_pop(L, 1);
        }
    }
    if (!s.bg_day.empty() || !s.bg_night.empty()) {
        lua_createtable(L, 0, 2);
        lua_pushlstring(L, s.bg_day.data(), s.bg_day.size());
        lua_setfield(L, -2, "day");
        lua_pushlstring(L, s.bg_night.data(), s.bg_night.size());
        lua_setfield(L, -2, "night");
        lua_setfield(L, -2, "bg_daynight");
    }
    auto push_list_map = [&](const char* field_name,
                             const std::unordered_map<std::string, std::vector<std::string>>& m) {
        lua_createtable(L, 0, static_cast<int>(m.size()));
        for (const auto& [lang, items] : m) {
            push_string_list(L, items);
            lua_setfield(L, -2, lang.c_str());
        }
        lua_setfield(L, -2, field_name);
    };
    push_list_map("search_title", s.search_title);
    push_list_map("search_artist", s.search_artist);
}

static void set_source_range(lua_State* L, const AffSourceRange& range) {
    if (!range.line) return;
    lua_pushinteger(L, range.line); lua_setfield(L, -2, "source_line");
    lua_pushinteger(L, range.first); lua_setfield(L, -2, "source_start");
    lua_pushinteger(L, range.last); lua_setfield(L, -2, "source_end");
}

void push_aff_document(lua_State* L, const AffDocument& doc, const AffSourceMap* source) {
    lua_createtable(L, 0, 10);
    if (source) {
        auto push_range = [&](const char* key, const AffSourceRange& range) {
            if (!range.line) return;
            lua_createtable(L, 0, 3);
            set_source_range(L, range);
            lua_setfield(L, -2, key);
        };
        push_range("source_audio_offset", source->audio_offset);
        push_range("source_density_factor", source->density_factor);
    }
    lua_pushinteger(L, doc.audio_offset); lua_setfield(L, -2, "audio_offset");
    if (doc.has_density_factor) { lua_pushnumber(L, doc.timing_point_density_factor); lua_setfield(L, -2, "density_factor"); }
    lua_createtable(L, 0, static_cast<int>(doc.extra_headers.size()));
    for (const auto& [k, v] : doc.extra_headers) { lua_pushlstring(L, v.data(), v.size()); lua_setfield(L, -2, k.c_str()); }
    lua_setfield(L, -2, "headers");
    lua_createtable(L, static_cast<int>(doc.extra_headers.size()), 0);
    for (size_t i = 0; i < doc.extra_headers.size(); ++i) {
        const auto& [key, value] = doc.extra_headers[i];
        lua_createtable(L, 0, 5);
        if (source) set_source_range(L, source->extra_headers[i]);
        set_string_field(L, "key", key);
        set_string_field(L, "value", value);
        lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
    }
    lua_setfield(L, -2, "source_headers");
    lua_createtable(L, static_cast<int>(doc.timing_groups.size()), 0);
    for (size_t i = 0; i < doc.timing_groups.size(); ++i) {
        lua_createtable(L, 0, 5);
        if (source) set_source_range(L, source->timing_groups[i]);
        lua_pushinteger(L, doc.timing_groups[i].id); lua_setfield(L, -2, "id");
        lua_pushstring(L, doc.timing_groups[i].attributes.c_str()); lua_setfield(L, -2, "attributes");
        lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
    }
    lua_setfield(L, -2, "timing_groups");
    lua_createtable(L, static_cast<int>(doc.events.size()), 0);
    for (size_t i = 0; i < doc.events.size(); ++i) {
        const auto& ev = doc.events[i];
        lua_createtable(L, 0, 12);
        lua_pushstring(L, aff_type_name(ev.type)); lua_setfield(L, -2, "type");
        lua_pushinteger(L, ev.timing_group); lua_setfield(L, -2, "timing_group");
        lua_pushinteger(L, ev.time_ms); lua_setfield(L, -2, "time_ms");
        if (source) set_source_range(L, source->events[i]);
        switch (ev.type) {
            case AffEventType::Timing:
                lua_pushnumber(L, ev.bpm); lua_setfield(L, -2, "bpm");
                lua_pushnumber(L, ev.beats); lua_setfield(L, -2, "beats");
                break;
            case AffEventType::Tap:
                lua_pushnumber(L, ev.lane); lua_setfield(L, -2, "lane");
                break;
            case AffEventType::Hold:
                lua_pushinteger(L, ev.end_time_ms); lua_setfield(L, -2, "end_time_ms");
                lua_pushnumber(L, ev.lane); lua_setfield(L, -2, "lane");
                break;
            case AffEventType::Arc:
                lua_pushinteger(L, ev.end_time_ms); lua_setfield(L, -2, "end_time_ms");
                lua_pushnumber(L, ev.x1); lua_setfield(L, -2, "x1"); lua_pushnumber(L, ev.x2); lua_setfield(L, -2, "x2");
                lua_pushnumber(L, ev.y1); lua_setfield(L, -2, "y1"); lua_pushnumber(L, ev.y2); lua_setfield(L, -2, "y2");
                lua_pushstring(L, ev.easing.c_str()); lua_setfield(L, -2, "easing");
                lua_pushinteger(L, ev.color); lua_setfield(L, -2, "color");
                lua_pushstring(L, ev.fx.c_str()); lua_setfield(L, -2, "fx");
                set_string_field(L, "arctype", ev.arctype.empty() ? (ev.is_skyline ? "true" : "false") : ev.arctype);
                set_string_field(L, "source_arctype", ev.arctype);
                lua_pushboolean(L, ev.is_skyline ? 1 : 0); lua_setfield(L, -2, "is_skyline");
                lua_createtable(L, static_cast<int>(ev.arctaps.size()), 0);
                for (size_t j = 0; j < ev.arctaps.size(); ++j) { lua_pushinteger(L, ev.arctaps[j]); lua_rawseti(L, -2, static_cast<lua_Integer>(j + 1)); }
                lua_setfield(L, -2, "arctaps");
                break;
            case AffEventType::Camera:
                lua_pushnumber(L, ev.cam_tx); lua_setfield(L, -2, "tx"); lua_pushnumber(L, ev.cam_ty); lua_setfield(L, -2, "ty"); lua_pushnumber(L, ev.cam_tz); lua_setfield(L, -2, "tz");
                lua_pushnumber(L, ev.cam_rx); lua_setfield(L, -2, "rx"); lua_pushnumber(L, ev.cam_ry); lua_setfield(L, -2, "ry"); lua_pushnumber(L, ev.cam_rz); lua_setfield(L, -2, "rz");
                lua_pushstring(L, ev.cam_easing.c_str()); lua_setfield(L, -2, "easing");
                lua_pushinteger(L, ev.duration_ms); lua_setfield(L, -2, "duration_ms");
                break;
            case AffEventType::SceneControl:
                lua_pushstring(L, ev.sc_type.c_str()); lua_setfield(L, -2, "sc_type");
                push_string_list(L, ev.sc_params); lua_setfield(L, -2, "params");
                break;
            case AffEventType::Custom:
                lua_pushstring(L, ev.custom_keyword.c_str()); lua_setfield(L, -2, "keyword");
                lua_pushstring(L, ev.raw_line.c_str()); lua_setfield(L, -2, "raw");
                push_string_list(L, ev.custom_args); lua_setfield(L, -2, "args");
                break;
        }
        lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
    }
    lua_setfield(L, -2, "events");
    encode_aff_stats(L, doc.compute_stats()); lua_setfield(L, -2, "stats");
}

AffEvent parse_aff_event(lua_State* L, int idx) {
    const int abs = lua_absindex(L, idx);
    AffEvent ev;
    const std::string t = lua_bind::string_field(L, abs, "type");
    ev.timing_group = lua_bind::int_field(L, abs, "timing_group", 0);
    ev.time_ms = lua_bind::int_field(L, abs, "time_ms", 0);
    if (t == "timing") {
        ev.type = AffEventType::Timing;
        ev.bpm = lua_bind::float_field(L, abs, "bpm", 120.0f);
        ev.beats = lua_bind::float_field(L, abs, "beats", 4.0f);
    } else if (t == "tap") {
        ev.type = AffEventType::Tap;
        ev.lane = lua_bind::float_field(L, abs, "lane", 1.0f);
    } else if (t == "hold") {
        ev.type = AffEventType::Hold;
        ev.end_time_ms = lua_bind::int_field(L, abs, "end_time_ms", ev.time_ms);
        ev.lane = lua_bind::float_field(L, abs, "lane", 1.0f);
    } else if (t == "arc") {
        ev.type = AffEventType::Arc;
        ev.end_time_ms = lua_bind::int_field(L, abs, "end_time_ms", ev.time_ms);
        ev.x1 = lua_bind::float_field(L, abs, "x1", 0.0f); ev.x2 = lua_bind::float_field(L, abs, "x2", 0.0f);
        ev.y1 = lua_bind::float_field(L, abs, "y1", 0.0f); ev.y2 = lua_bind::float_field(L, abs, "y2", 0.0f);
        ev.easing = lua_bind::string_field(L, abs, "easing"); if (ev.easing.empty()) ev.easing = "s";
        ev.color = lua_bind::int_field(L, abs, "color", 0);
        ev.fx = lua_bind::string_field(L, abs, "fx"); if (ev.fx.empty()) ev.fx = "none";
        ev.arctype = lua_bind::string_field(L, abs, "arctype");
        ev.is_skyline = ev.arctype == "true" || ev.arctype == "1";
        lua_getfield(L, abs, "is_skyline");
        if (lua_isboolean(L, -1)) {
            const bool skyline = lua_toboolean(L, -1) != 0;
            // An explicitly edited token wins. Older mods only toggle is_skyline.
            if (skyline != ev.is_skyline && (ev.arctype.empty() ||
                ev.arctype == lua_bind::string_field(L, abs, "source_arctype"))) {
                ev.is_skyline = skyline;
                ev.arctype = skyline ? "true" : "false";
            }
        }
        lua_pop(L, 1);
        lua_getfield(L, abs, "arctaps");
        if (lua_istable(L, -1)) {
            for (lua_Integer j = 1, an = luaL_len(L, -1); j <= an; ++j) {
                lua_geti(L, -1, j);
                if (lua_isnumber(L, -1)) ev.arctaps.push_back(static_cast<int32_t>(lua_tointeger(L, -1)));
                lua_pop(L, 1);
            }
        }
        lua_pop(L, 1);
    } else if (t == "camera") {
        ev.type = AffEventType::Camera;
        ev.cam_tx = lua_bind::float_field(L, abs, "tx", 0.0f); ev.cam_ty = lua_bind::float_field(L, abs, "ty", 0.0f); ev.cam_tz = lua_bind::float_field(L, abs, "tz", 0.0f);
        ev.cam_rx = lua_bind::float_field(L, abs, "rx", 0.0f); ev.cam_ry = lua_bind::float_field(L, abs, "ry", 0.0f); ev.cam_rz = lua_bind::float_field(L, abs, "rz", 0.0f);
        ev.cam_easing = lua_bind::string_field(L, abs, "easing"); if (ev.cam_easing.empty()) ev.cam_easing = "l";
        ev.duration_ms = lua_bind::int_field(L, abs, "duration_ms", 0);
    } else if (t == "scenecontrol") {
        ev.type = AffEventType::SceneControl;
        ev.sc_type = lua_bind::string_field(L, abs, "sc_type");
        read_string_list(L, abs, "params", ev.sc_params);
    } else {
        ev.type = AffEventType::Custom;
        ev.custom_keyword = lua_bind::string_field(L, abs, "keyword");
        ev.raw_line = lua_bind::string_field(L, abs, "raw");
        read_string_list(L, abs, "args", ev.custom_args);
    }
    return ev;
}

} // namespace lua_bind

int lua_aff_parse(lua_State* L) {
    size_t len = 0;
    const char* src = luaL_checklstring(L, 1, &len);
    std::string working(src ? src : "", len);
    std::vector<std::string> warnings;
    if (auto* host = lua_bind::get_host(L)) {
        if (auto* pext = host->service<IParserExtensionPort>(); pext && pext->has_hooks_for("aff")) {
            ParserSourceContext pctx;
            pctx.target = "aff";
            pctx.origin = "direct_parse";
            pctx.format = "aff";
            pctx.owner_mod_id = lua_bind::caller_mod_id(L);
            auto pres = pext->process_source("aff", working, pctx);
            if (!pres.text.empty()) working = std::move(pres.text);
            for (const auto& d : pres.diagnostics) {
                if (d.code != "aff_warning") {
                    warnings.push_back(d.severity + ":" + d.code + ": " + d.message);
                }
            }
            if (!pres.ok && !pres.error.empty()) {
                warnings.push_back("error: " + pres.error);
            }
        }
    }
    AffSourceMap source;
    const auto doc = AffDocument::parse(working, &warnings, &source);
    lua_bind::push_aff_document(L, doc, &source);
    push_string_list(L, warnings);
    lua_setfield(L, -2, "warnings");
    return 1;
}

int lua_aff_serialize(lua_State* L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    AffDocument doc;
    read_aff_headers(L, doc);
    doc.audio_offset = lua_bind::int_field(L, 1, "audio_offset", 0);
    lua_getfield(L, 1, "density_factor");
    if (lua_isnumber(L, -1)) { doc.timing_point_density_factor = static_cast<float>(lua_tonumber(L, -1)); doc.has_density_factor = true; }
    lua_pop(L, 1);
    lua_getfield(L, 1, "timing_groups");
    if (lua_istable(L, -1)) {
        for (lua_Integer i = 1, n = luaL_len(L, -1); i <= n; ++i) {
            lua_geti(L, -1, i);
            if (lua_istable(L, -1)) doc.timing_groups.push_back(AffTimingGroup{lua_bind::int_field(L, -1, "id", 0), lua_bind::string_field(L, -1, "attributes")});
            lua_pop(L, 1);
        }
    }
    lua_pop(L, 1);
    if (doc.timing_groups.empty()) doc.timing_groups.push_back(AffTimingGroup{0, ""});
    lua_getfield(L, 1, "events");
    if (lua_istable(L, -1)) {
        for (lua_Integer i = 1, n = luaL_len(L, -1); i <= n; ++i) {
            lua_geti(L, -1, i);
            if (lua_istable(L, -1)) doc.events.push_back(lua_bind::parse_aff_event(L, -1));
            lua_pop(L, 1);
        }
    }
    lua_pop(L, 1);
    const std::string out = doc.serialize();
    lua_pushlstring(L, out.data(), out.size());
    return 1;
}

namespace lua_bind {

void register_charts(ILuaBindingRegistrar& reg)  { idl_register_charts(reg); }
void register_aff(ILuaBindingRegistrar& reg)     { idl_register_aff(reg); }
void register_unlocks(ILuaBindingRegistrar& reg) { idl_register_unlocks(reg); }

} // namespace lua_bind

} // namespace ark::runtime
