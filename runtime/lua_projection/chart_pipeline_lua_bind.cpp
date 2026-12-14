#include "script_host/bindings/lua_bind_common.hpp"
#include "script_host/bindings/lua_bindings.hpp"

#include "chart_pipeline/chart_compilation_service.hpp"
#include "registry_service/registry_service.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <utility>

namespace ark::runtime {

using lua_bind::caller_mod_id;
using lua_bind::get_host;
using lua_bind::invoke_lua_callback_ret;
using lua_bind::raw_get_field;
using lua_bind::retain_lua_ref;
using lua_bind::set_string_field;

inline void encode_chart_pipeline_status(lua_State* L, const ChartCompilationStatus& value);

namespace {

std::vector<ChartTimeRange> read_chart_ranges(lua_State* L, int value) {
    std::vector<ChartTimeRange> ranges;
    const int index = lua_absindex(L, value);
    const auto count = std::min<size_t>(lua_rawlen(L, index), 1024);
    for (size_t i = 1; i <= count; ++i) {
        lua_rawgeti(L, index, static_cast<lua_Integer>(i));
        if (lua_istable(L, -1)) {
            lua_rawgeti(L, -1, 1);
            lua_rawgeti(L, -2, 2);
            const auto first = lua_tointeger(L, -2);
            const auto last = lua_tointeger(L, -1);
            if (lua_isinteger(L, -2) && lua_isinteger(L, -1) &&
                std::in_range<int32_t>(first) && std::in_range<int32_t>(last) && first <= last) {
                ranges.push_back({static_cast<int32_t>(first), static_cast<int32_t>(last)});
            }
            lua_pop(L, 2);
        }
        lua_pop(L, 1);
    }
    return ranges;
}

void push_aff_context(lua_State* L, const AffPreprocessContext& ctx) {
    lua_createtable(L, 0, 7);
    set_string_field(L, "origin", ctx.origin);
    auto integer = [L](const char* key, uint64_t value) {
        lua_pushinteger(L, static_cast<lua_Integer>(value));
        lua_setfield(L, -2, key);
    };
    integer("pass_id", ctx.pass_id);
    if (!ctx.song_id.empty()) set_string_field(L, "song_id", ctx.song_id);
    if (ctx.difficulty >= 0) integer("difficulty", static_cast<uint64_t>(ctx.difficulty));
    if (ctx.scene_generation) integer("scene_generation", ctx.scene_generation);
    if (ctx.revision) integer("revision", ctx.revision);
    if (ctx.parse_mode) integer("parse_mode", *ctx.parse_mode);
}

void push_timinggroup_props(lua_State* L, const ArkTimingGroupProps& p) {
    lua_pushinteger(L, p.anglex_tenths); lua_setfield(L, -2, "anglex");
    lua_pushinteger(L, p.angley_tenths); lua_setfield(L, -2, "angley");
    lua_pushboolean(L, p.has_trace_color ? 1 : 0); lua_setfield(L, -2, "has_trace_color");
    if (p.has_trace_color) {
        lua_createtable(L, 3, 0);
        lua_pushinteger(L, p.trace_r); lua_rawseti(L, -2, 1);
        lua_pushinteger(L, p.trace_g); lua_rawseti(L, -2, 2);
        lua_pushinteger(L, p.trace_b); lua_rawseti(L, -2, 3);
        lua_setfield(L, -2, "trace_rgb");
    }
}

} // namespace

int lua_chart_pipeline_set_extended_chart_rules(lua_State* L) {
    auto* host = get_host(L);
    if (!host || !host->service<ChartCompilationService>()) {
        lua_pushboolean(L, 0);
        return 1;
    }
    ExtendedChartRulesConfig cfg{};
    if (lua_istable(L, 1)) {
        auto read_bool = [&](const char* key) {
            raw_get_field(L, 1, key);
            const bool v = lua_toboolean(L, -1) != 0;
            lua_pop(L, 1);
            return v;
        };
        cfg.all_scenecontrol = read_bool("all_scenecontrol");
        cfg.all_camera = read_bool("all_camera");
        cfg.extended_arc_colors = read_bool("extended_arc_colors");
        cfg.extended_arc_rules = read_bool("extended_arc_rules");
    } else {
        const bool all = lua_toboolean(L, 1) != 0;
        cfg.all_scenecontrol = cfg.all_camera = cfg.extended_arc_colors = cfg.extended_arc_rules = all;
    }
    const std::string owner = caller_mod_id(L).empty() ? "unknown" : caller_mod_id(L);
    lua_pushboolean(L, host->service<ChartCompilationService>()->set_extended_chart_rules(owner, cfg) ? 1 : 0);
    return 1;
}

int lua_chart_pipeline_register_directive(lua_State* L) {
    auto* host = get_host(L);
    const char* kw = luaL_checkstring(L, 1);
    luaL_checktype(L, 2, LUA_TFUNCTION);
    if (!host || !host->service<ChartCompilationService>()) {
        lua_pushinteger(L, 0);
        return 1;
    }
    const std::string owner = caller_mod_id(L).empty() ? "unknown" : caller_mod_id(L);
    auto fn_ref = retain_lua_ref(L, host, 2);
    const uint64_t h = host->service<ChartCompilationService>()->register_lua_directive(
        owner, kw,
        [host, fn_ref, owner](uintptr_t ast_token, std::string_view keyword,
                              const std::vector<std::string>& args,
                              std::unordered_map<std::string, bool>& out_flags) {
            invoke_lua_callback_ret(
                host, fn_ref, owner, "chart_pipeline.register_directive error", 1, 1,
                [&](lua_State* vm) {
                    lua_createtable(vm, 0, 3);
                    lua_pushinteger(vm, static_cast<lua_Integer>(ast_token)); lua_setfield(vm, -2, "ast_token");
                    set_string_field(vm, "keyword", keyword);
                    lua_createtable(vm, static_cast<int>(args.size()), 0);
                    for (size_t i = 0; i < args.size(); ++i) {
                        lua_pushlstring(vm, args[i].data(), args[i].size());
                        lua_rawseti(vm, -2, static_cast<lua_Integer>(i + 1));
                    }
                    lua_setfield(vm, -2, "args");
                },
                [&](lua_State* vm) {
                    if (!lua_istable(vm, -1)) return;
                    lua_pushnil(vm);
                    while (lua_next(vm, -2) != 0) {
                        if (lua_type(vm, -2) == LUA_TSTRING) {
                            const char* k = lua_tostring(vm, -2);
                            if (k && k[0]) out_flags[k] = (lua_toboolean(vm, -1) != 0);
                        }
                        lua_pop(vm, 1);
                    }
                },
                false);
        });
    lua_pushinteger(L, static_cast<lua_Integer>(h));
    return 1;
}

int lua_chart_pipeline_on_timinggroup_attrs(lua_State* L) {
    auto* host = get_host(L);
    luaL_checktype(L, 1, LUA_TFUNCTION);
    if (!host || !host->service<ChartCompilationService>()) {
        lua_pushinteger(L, 0);
        return 1;
    }
    const std::string owner = caller_mod_id(L).empty() ? "unknown" : caller_mod_id(L);
    auto fn_ref = retain_lua_ref(L, host, 1);
    const uint64_t h = host->service<ChartCompilationService>()->register_lua_timinggroup_hook(
        owner,
        [host, fn_ref, owner](int32_t group_index, std::string_view raw_attrs, ArkTimingGroupProps& io_props) {
            invoke_lua_callback_ret(
                host, fn_ref, owner, "chart_pipeline.on_timinggroup_attrs error", 1, 1,
                [&](lua_State* vm) {
                    lua_createtable(vm, 0, 6);
                    lua_pushinteger(vm, group_index); lua_setfield(vm, -2, "group_index");
                    set_string_field(vm, "raw", raw_attrs);
                    push_timinggroup_props(vm, io_props);
                },
                [&](lua_State* vm) {
                    if (!lua_istable(vm, -1)) return;
                    const int t = lua_gettop(vm);
                    lua_getfield(vm, t, "anglex"); if (lua_isnumber(vm, -1)) io_props.anglex_tenths = static_cast<int32_t>(lua_tointeger(vm, -1)); lua_pop(vm, 1);
                    lua_getfield(vm, t, "angley"); if (lua_isnumber(vm, -1)) io_props.angley_tenths = static_cast<int32_t>(lua_tointeger(vm, -1)); lua_pop(vm, 1);
                    lua_getfield(vm, t, "override_solid_arc"); if (lua_isboolean(vm, -1)) io_props.override_solid_arc_color = lua_toboolean(vm, -1) ? 1 : 0; lua_pop(vm, 1);
                    lua_getfield(vm, t, "trace_rgb");
                    if (lua_istable(vm, -1)) {
                        auto ch = [&](int ci) -> uint8_t {
                            lua_geti(vm, -1, ci);
                            const int c = static_cast<int>(lua_tointeger(vm, -1));
                            lua_pop(vm, 1);
                            return static_cast<uint8_t>(std::clamp(c, 0, 255));
                        };
                        io_props.has_trace_color = 1;
                        io_props.trace_r = ch(1); io_props.trace_g = ch(2); io_props.trace_b = ch(3);
                    }
                    lua_pop(vm, 1);
                },
                false);
        });
    lua_pushinteger(L, static_cast<lua_Integer>(h));
    return 1;
}

int lua_chart_pipeline_on_chart_build(lua_State* L) {
    auto* host = get_host(L);
    luaL_checktype(L, 1, LUA_TFUNCTION);
    const int32_t priority = static_cast<int32_t>(luaL_optinteger(L, 2, 0));
    if (!host || !host->service<ChartCompilationService>()) {
        lua_pushinteger(L, 0);
        return 1;
    }
    const std::string owner = caller_mod_id(L).empty() ? "unknown" : caller_mod_id(L);
    auto fn_ref = retain_lua_ref(L, host, 1);
    const uint64_t h = host->service<ChartCompilationService>()->register_lua_chart_build_hook(
        owner, priority,
        [host, fn_ref, owner](const LuaChartBuildSummary& summary, LuaChartBuildMutations& out_mut) {
            invoke_lua_callback_ret(
                host, fn_ref, owner, "chart_pipeline.on_chart_build error", 1, 1,
                [&](lua_State* vm) {
                    lua_createtable(vm, 0, 8);
                    set_string_field(vm, "song_id", summary.song_id);
                    lua_pushboolean(vm, summary.mirror ? 1 : 0); lua_setfield(vm, -2, "mirror");
                    lua_pushnumber(vm, summary.scroll_factor); lua_setfield(vm, -2, "scroll_factor");
                    lua_pushinteger(vm, static_cast<lua_Integer>(summary.note_count)); lua_setfield(vm, -2, "note_count");
                    lua_pushinteger(vm, summary.duration_ms); lua_setfield(vm, -2, "duration_ms");
                    lua_createtable(vm, static_cast<int>(summary.base_timing.size()), 0);
                    for (size_t i = 0; i < summary.base_timing.size(); ++i) {
                        const auto& ev = summary.base_timing[i];
                        lua_createtable(vm, 0, 3);
                        lua_pushinteger(vm, ev.time_ms); lua_setfield(vm, -2, "time_ms");
                        lua_pushnumber(vm, ev.raw_bpm); lua_setfield(vm, -2, "bpm");
                        lua_pushnumber(vm, ev.beats_per_bar); lua_setfield(vm, -2, "beats");
                        lua_seti(vm, -2, static_cast<lua_Integer>(i + 1));
                    }
                    lua_setfield(vm, -2, "base_timing");
                    lua_createtable(vm, static_cast<int>(summary.arcs.size()), 0);
                    for (size_t i = 0; i < summary.arcs.size(); ++i) {
                        lua_createtable(vm, 2, 0);
                        lua_pushinteger(vm, summary.arcs[i].start_ms); lua_seti(vm, -2, 1);
                        lua_pushinteger(vm, summary.arcs[i].end_ms); lua_seti(vm, -2, 2);
                        lua_seti(vm, -2, static_cast<lua_Integer>(i + 1));
                    }
                    lua_setfield(vm, -2, "arc_ranges");
                    lua_createtable(vm, 0, static_cast<int>(summary.flags.size()));
                    for (const auto& [fk, fv] : summary.flags) {
                        lua_pushboolean(vm, fv ? 1 : 0); lua_setfield(vm, -2, fk.c_str());
                    }
                    lua_setfield(vm, -2, "flags");
                },
                [&](lua_State* vm) {
                    if (!lua_istable(vm, -1)) return;
                    const int t = lua_gettop(vm);
                    lua_getfield(vm, t, "not_saved"); if (lua_toboolean(vm, -1)) out_mut.mark_not_saved = true; lua_pop(vm, 1);
                    lua_getfield(vm, t, "lower_hidden");
                    if (lua_toboolean(vm, -1)) {
                        out_mut.enable_lower_hidden = true;
                        if (lua_istable(vm, -1)) {
                            const int lh = lua_gettop(vm);
                            out_mut.lower_hidden_start_z = lua_bind::int_field(vm, lh, "start_z", out_mut.lower_hidden_start_z);
                            out_mut.lower_hidden_end_z = lua_bind::int_field(vm, lh, "end_z", out_mut.lower_hidden_end_z);
                            out_mut.lower_hidden_arc_floor = lua_bind::float_field(vm, lh, "arc_floor", out_mut.lower_hidden_arc_floor);
                            raw_get_field(vm, lh, "time_ranges");
                            if (lua_istable(vm, -1)) out_mut.lower_hidden_ranges = read_chart_ranges(vm, -1);
                            lua_pop(vm, 1);
                        }
                    }
                    lua_pop(vm, 1);
                    lua_getfield(vm, t, "widen_color3_arctaps"); if (lua_toboolean(vm, -1)) out_mut.widen_color3_arctaps = true; lua_pop(vm, 1);
                    lua_getfield(vm, t, "color3_arctap_scale_x");
                    if (lua_isnumber(vm, -1)) {
                        const float sx = static_cast<float>(lua_tonumber(vm, -1));
                        if (std::isfinite(sx) && sx > 0.0f) out_mut.color3_arctap_scale_x = sx;
                    }
                    lua_pop(vm, 1);
                    lua_getfield(vm, t, "maya_groups");
                    if (lua_istable(vm, -1)) {
                        lua_pushnil(vm);
                        while (lua_next(vm, -2) != 0) {
                            if (lua_toboolean(vm, -1) && lua_isinteger(vm, -2)) {
                                out_mut.maya_groups.insert(static_cast<int32_t>(
                                    lua_isinteger(vm, -1) ? lua_tointeger(vm, -1) : lua_tointeger(vm, -2)));
                            }
                            lua_pop(vm, 1);
                        }
                    }
                    lua_pop(vm, 1);
                    lua_getfield(vm, t, "enable_extended_arc_rules");
                    if (lua_isboolean(vm, -1)) out_mut.enable_extended_arc_rules = (lua_toboolean(vm, -1) != 0);
                    lua_pop(vm, 1);
                    lua_getfield(vm, t, "timing_events");
                    if (lua_istable(vm, -1)) {
                        const lua_Integer n = static_cast<lua_Integer>(luaL_len(vm, -1));
                        for (lua_Integer i = 1; i <= n; ++i) {
                            lua_geti(vm, -1, i);
                            if (lua_istable(vm, -1)) {
                                const int et = lua_gettop(vm);
                                ArkTimingInjectionEvent ev{};
                                ev.timing_group = lua_bind::int_field(vm, et, "group", 0);
                                ev.time_ms = lua_bind::int_field(vm, et, "time_ms", 0);
                                ev.raw_bpm = lua_bind::float_field(vm, et, "bpm", 120.0f);
                                ev.beats_per_bar = lua_bind::float_field(vm, et, "beats", 4.0f);
                                ev.scroll_speed = lua_bind::float_field(vm, et, "speed", summary.scroll_factor);
                                out_mut.timing_events.push_back(ev);
                            }
                            lua_pop(vm, 1);
                        }
                    }
                    lua_pop(vm, 1);
                },
                false);
        });
    lua_pushinteger(L, static_cast<lua_Integer>(h));
    return 1;
}

int lua_chart_pipeline_sky_ranges(lua_State* L) {
    auto* host = get_host(L);
    luaL_checktype(L, 1, LUA_TFUNCTION);
    if (!host || !host->service<ChartCompilationService>()) {
        lua_pushinteger(L, 0);
        return 1;
    }
    const std::string owner = caller_mod_id(L);
    auto ref = retain_lua_ref(L, host, 1);
    const uint64_t handle = host->service<ChartCompilationService>()->register_sky_ranges(
        owner, [host, ref, owner](const ChartPrepareSummary& chart) {
            std::vector<ChartTimeRange> ranges;
            if (host->sandbox_mode() != ARK_SANDBOX_OFFLINE) return ranges;
            invoke_lua_callback_ret(
                host, ref, owner, "chart_pipeline.sky_ranges failed", 1, 1,
                [&](lua_State* vm) {
                    lua_createtable(vm, 0, 2);
                    set_string_field(vm, "song_id", chart.song_id);
                    lua_pushinteger(vm, chart.last_note_ms); lua_setfield(vm, -2, "duration_ms");
                },
                [&](lua_State* vm) {
                    if (lua_isboolean(vm, -1) && lua_toboolean(vm, -1)) ranges.push_back({INT32_MIN, INT32_MAX});
                    else if (lua_istable(vm, -1)) ranges = read_chart_ranges(vm, -1);
                },
                false);
            return ranges;
        });
    lua_pushinteger(L, static_cast<lua_Integer>(handle));
    return 1;
}

int lua_chart_pipeline_parse_timinggroup_attrs(lua_State* L) {
    const char* raw = luaL_checkstring(L, 1);
    const ArkTimingGroupProps p = ChartCompilationService::parse_standard_timinggroup_attrs(raw ? raw : "");
    lua_newtable(L);
    push_timinggroup_props(L, p);
    return 1;
}

#include "generated/idl_chart_pipeline_lua_bind.generated.hpp"

namespace lua_bind {

void register_chart_pipeline(ILuaBindingRegistrar& reg) {
    idl_register_chart_pipeline(reg);
}

} // namespace lua_bind

} // namespace ark::runtime
