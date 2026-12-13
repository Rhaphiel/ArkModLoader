#include "script_host/bindings/lua_bind_common.hpp"
#include "script_host/bindings/lua_bindings.hpp"

#include "chart_service/catalog_port.hpp"
#include "gameplay_service/live_chart_port.hpp"
#include "gameplay_service/gameplay_port.hpp"
#include "gameplay_service/telemetry_port.hpp"
#include "gameplay_service/timing_port.hpp"
#include "sandbox_service/isolation_port.hpp"
#include "ui_service/ui_bridge_port.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <limits>
#include <utility>
#include <vector>

namespace ark::runtime {

using lua_bind::get_host;
using lua_bind::caller_mod_id;
using lua_bind::check_handle;
using lua_bind::float_field;
using lua_bind::push_live_game_state;
using lua_bind::push_telemetry_table;

static void push_active_note(lua_State* L, const LiveNoteSnapshot& n);
static void push_track_quad(lua_State* L, const std::array<ArkVec3, 4>& quad);

static uint64_t register_mesh_3d_checked(IGameplayPort& game,
                                         ArkNodeHandle track,
                                         const std::string& mod_id,
                                         const char* id) {
    if (!id || !*id) return 0;
    return game.register_track_mesh_3d(track, mod_id, id);
}

template <typename Setter, typename Value>
static bool change_owned_timing(IGameplayTimingPort& timing, Setter setter,
                                const std::string& owner, Value value) {
    const bool changed = (timing.*setter)(value);
    if (changed) timing.claim_control(owner);
    return changed;
}

static int32_t current_chart_time(const LuaScriptHost* host) {
    const auto* timing = host ? host->service<IGameplayTimingPort>() : nullptr;
    const auto* game = host ? host->service<IGameplayPort>() : nullptr;
    return timing && timing->clock_hooked() ? timing->chart_time_ms()
                                            : (game ? game->current_time_ms() : 0);
}

#include "generated/idl_gameplay_lua_bind.generated.hpp"

namespace lua_bind {

void push_telemetry_table(lua_State* L, const GameplayTelemetry& stats) {
    encode_telemetry(L, stats);
}

void push_live_game_state(lua_State* L, const LiveGameplayState& st) {
    encode_live_game_state(L, st);
}

void push_note_hitbox(lua_State* L, const NoteHitbox& box) {
    encode_note_hitbox(L, box);
}

} // namespace lua_bind

static void push_active_note(lua_State* L, const LiveNoteSnapshot& n) {
    encode_active_note(L, n);
    if (!n.components.owner_mod_id.empty()) {
        lua_pushstring(L, n.components.owner_mod_id.c_str()); lua_setfield(L, -2, "owner_mod_id");
        lua_pushstring(L, n.components.custom_type.c_str());  lua_setfield(L, -2, "custom_type");
    }
}

static void push_track_quad(lua_State* L, const std::array<ArkVec3, 4>& quad) {
    lua_createtable(L, 4, 0);
    for (size_t i = 0; i < quad.size(); ++i) {
        encode_track_point(L, quad[i]);
        lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
    }
}

namespace {

struct LuaChartEditOpts {
    std::optional<int32_t> preserve_time_ms;
    uint64_t expected_revision = 0;
    void* expected_root = nullptr;
    const char* error = nullptr;
};

LuaChartEditOpts parse_chart_edit_opts(lua_State* L, int idx, IUiBridgePort* ui) {
    LuaChartEditOpts out;
    if (!lua_istable(L, idx)) return out;
    const int abs_idx = lua_absindex(L, idx);
    out.preserve_time_ms = lua_bind::integer_field<int32_t>(L, abs_idx, "preserve_time_ms");
    lua_getfield(L, abs_idx, "expected_revision");
    if (!lua_isnil(L, -1)) {
        int valid = 0;
        const lua_Integer r = lua_tointegerx(L, -1, &valid);
        if (!valid || r < 0) out.error = "expected_revision must be a non-negative integer";
        else out.expected_revision = static_cast<uint64_t>(r);
    }
    lua_pop(L, 1);
    lua_getfield(L, abs_idx, "root");
    if (!lua_isnil(L, -1)) {
        const ArkNodeHandle h = check_handle(L, -1);
        out.expected_root = ui ? ui->owner_scene_of(h) : nullptr;
        if (!out.expected_root) out.error = "Stale GameScene root handle";
    }
    lua_pop(L, 1);
    return out;
}

int push_chart_edit_result(lua_State* L, const ChartEditResult& res) {
    lua_pushboolean(L, res.ok ? 1 : 0);
    if (res.ok) lua_pushinteger(L, static_cast<lua_Integer>(res.revision));
    else lua_pushlstring(L, res.error.data(), res.error.size());
    return 2;
}

template <typename ServiceT>
bool prepare_chart_edit(lua_State* L, int opts_idx, ServiceT*& out_game,
                        LuaChartEditOpts& out_opts, int& out_err_ret) {
    auto* host = get_host(L);
    out_game = host ? host->service<ServiceT>() : nullptr;
    if (!out_game) {
        out_err_ret = push_chart_edit_result(L, {false, 0, "GameplayContext unavailable"});
        return false;
    }
    out_opts = parse_chart_edit_opts(L, opts_idx, host->service<IUiBridgePort>());
    if (out_opts.error) {
        out_err_ret = push_chart_edit_result(L, {false, out_game->chart_revision(), out_opts.error});
        return false;
    }
    return true;
}

bool matches_optional_scene(lua_State* L, int idx, const auto* game) {
    return game && (lua_isnoneornil(L, idx) || check_handle(L, idx) == game->scene_handle());
}

uint8_t mesh_channel(lua_State* L, int vertex, const char* key) {
    lua_pushstring(L, key);
    lua_rawget(L, vertex);
    const bool missing = lua_isnil(L, -1);
    const auto value = static_cast<uint8_t>(std::clamp<lua_Integer>(lua_tointeger(L, -1), 0, 255));
    lua_pop(L, 1);
    return missing ? uint8_t{255} : value;
}

float mesh_coord(lua_State* L, int vertex, const char* key) {
    lua_pushstring(L, key);
    lua_rawget(L, vertex);
    int valid = 0;
    const float value = static_cast<float>(lua_tonumberx(L, -1, &valid));
    lua_pop(L, 1);
    return valid ? value : std::numeric_limits<float>::quiet_NaN();
}

template <typename Vertex, typename MakeFn>
bool read_mesh_vertices(lua_State* L, size_t max_vertices, std::vector<Vertex>& out, MakeFn&& make_vertex) {
    const size_t count = lua_rawlen(L, 2);
    if (count > max_vertices || count % 3 != 0) return false;
    out.reserve(count);
    for (size_t i = 1; i <= count; ++i) {
        lua_rawgeti(L, 2, static_cast<lua_Integer>(i));
        const int vertex = lua_gettop(L);
        if (!lua_istable(L, vertex)) {
            lua_pop(L, 1);
            return false;
        }
        out.push_back(make_vertex(vertex));
        lua_pop(L, 1);
    }
    return true;
}

void push_note_judged_event_table(lua_State* L, int judge_type, int early_late, const NoteJudgedEvent* detail) {
    const NoteJudgedEvent fallback{};
    encode_note_judged_detail(L, detail ? *detail : fallback);
    lua_pushinteger(L, judge_type); lua_setfield(L, -2, "judge_type");
    lua_pushinteger(L, early_late); lua_setfield(L, -2, "early_late");
}

} // namespace

int lua_game_get_scene(lua_State* L) {
    auto* host = get_host(L);
    auto* game = host ? host->service<IGameplayPort>() : nullptr;
    const auto root = game ? game->scene_handle() : kInvalidNodeHandle;
    if (root == kInvalidNodeHandle || (!lua_isnoneornil(L, 1) && check_handle(L, 1) != root)) {
        lua_pushnil(L);
        return 1;
    }
    lua_createtable(L, 0, 7);
    lua_pushinteger(L, static_cast<lua_Integer>(root));                            lua_setfield(L, -2, "root");
    lua_pushinteger(L, static_cast<lua_Integer>(game->ui_layer_handle()));         lua_setfield(L, -2, "hud");
    lua_pushinteger(L, static_cast<lua_Integer>(game->track_layer_handle()));      lua_setfield(L, -2, "track");
    lua_pushinteger(L, static_cast<lua_Integer>(game->background_layer_handle())); lua_setfield(L, -2, "background");
    lua_pushinteger(L, static_cast<lua_Integer>(game->hp_bar_handle()));           lua_setfield(L, -2, "hp_bar");
    push_live_game_state(L, game->read_state());                                   lua_setfield(L, -2, "state");

    lua_createtable(L, 0, 4);
    const auto identity = game->chart_identity();
    lua_pushinteger(L, identity.difficulty);   lua_setfield(L, -2, "difficulty");
    lua_pushboolean(L, game->chart_is_mirrored()); lua_setfield(L, -2, "mirror");
    if (!identity.song_id.empty()) {
        lua_bind::set_string_field(L, "song_id", identity.song_id);
        if (auto* cat = host->service<ICatalogPort>()) {
            if (const auto song = cat->get_song(identity.song_id); song && song->bpm_base > 0.0) {
                lua_pushnumber(L, song->bpm_base);
                lua_setfield(L, -2, "bpm_base");
            }
        }
    }
    lua_setfield(L, -2, "chart");
    return 1;
}

int lua_game_get_not_saved_state(lua_State* L) {
    auto* host = get_host(L);
    auto* iso = host ? host->service<ISandboxIsolationPort>() : nullptr;
    if (!iso) {
        lua_newtable(L);
        lua_pushboolean(L, 0); lua_setfield(L, -2, "not_saved");
        return 1;
    }
    const auto st = iso->runtime_status();
    const std::string sid = iso->active_song_id();
    encode_isolation_status(L, st);
    lua_pushboolean(L, iso->should_force_result_not_saved(sid) ? 1 : 0); lua_setfield(L, -2, "not_saved");
    lua_pushboolean(L, iso->is_session_modified() ? 1 : 0);              lua_setfield(L, -2, "session_modified");
    lua_pushstring(L, sid.c_str());                                      lua_setfield(L, -2, "active_song_id");
    lua_pushboolean(L, iso->should_block_online_submit(sid, 0) ? 1 : 0); lua_setfield(L, -2, "online_submit_blocked");
    lua_pushboolean(L, (st.cloud_scores_hooked && st.cloud_clears_hooked) ? 1 : 0);
    lua_setfield(L, -2, "cloud_filter_active");
    lua_newtable(L);
    int idx = 1;
    for (const auto& r : iso->modification_reasons()) {
        lua_pushlstring(L, r.data(), r.size());
        lua_rawseti(L, -2, idx++);
    }
    lua_setfield(L, -2, "reasons");
    return 1;
}

int lua_game_set_side(lua_State* L) {
    auto* host = get_host(L);
    const auto side = luaL_checkinteger(L, 1);
    const char* track_tex = luaL_optstring(L, 2, "");
    const char* bg_tex = luaL_optstring(L, 3, "");
    auto* game = host ? host->service<IGameplayPort>() : nullptr;
    const bool ok = side >= 0 && side <= 2 && matches_optional_scene(L, 4, game) &&
                    game->set_side(static_cast<int32_t>(side), track_tex, bg_tex);
    lua_pushboolean(L, ok ? 1 : 0);
    return 1;
}

int lua_game_get_chart_doc(lua_State* L) {
    auto* host = get_host(L);
    auto* game = host ? host->service<ILiveChartPort>() : nullptr;
    if (matches_optional_scene(L, 1, game)) {
        if (auto chart = game->live_chart_snapshot()) {
            lua_bind::push_aff_document(L, chart->document, /*include_arctype=*/true);
            lua_pushinteger(L, static_cast<lua_Integer>(chart->revision));
            lua_setfield(L, -2, "revision");
            return 1;
        }
    }
    lua_pushnil(L);
    return 1;
}

int lua_game_apply_chart_aff(lua_State* L) {
    size_t len = 0;
    const char* src = luaL_checklstring(L, 1, &len);
    IGameplayPort* game = nullptr;
    LuaChartEditOpts opts;
    int err_ret = 0;
    if (!prepare_chart_edit(L, 2, game, opts, err_ret)) return err_ret;
    return push_chart_edit_result(
        L, game->apply_chart_aff(std::string_view(src, len), opts.preserve_time_ms,
                                 opts.expected_revision, opts.expected_root));
}

int lua_game_edit_chart(lua_State* L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    ILiveChartPort* game = nullptr;
    LuaChartEditOpts opts;
    int err_ret = 0;
    if (!prepare_chart_edit(L, 2, game, opts, err_ret)) return err_ret;

    std::vector<ChartMutationOp> ops;
    const lua_Integer n = luaL_len(L, 1);
    for (lua_Integer i = 1; i <= n; ++i) {
        lua_geti(L, 1, i);
        if (!lua_istable(L, -1)) {
            lua_pop(L, 1);
            return push_chart_edit_result(L, {false, game->chart_revision(), "Each edit op must be a table"});
        }
        ChartMutationOp op;
        const std::string kind = lua_bind::string_field(L, -1, "op");
        auto read_index1 = [&](const char* err_msg, size_t& out_idx) -> bool {
            lua_getfield(L, -1, "index");
            const lua_Integer idx1 = lua_isnumber(L, -1) ? lua_tointeger(L, -1) : 0;
            lua_pop(L, 1);
            if (idx1 < 1) {
                lua_pop(L, 1);
                err_ret = push_chart_edit_result(L, {false, game->chart_revision(), err_msg});
                return false;
            }
            out_idx = static_cast<size_t>(idx1 - 1);
            return true;
        };
        auto read_event_field = [&](const char* err_msg, AffEvent& out_ev) -> bool {
            lua_getfield(L, -1, "event");
            if (!lua_istable(L, -1)) {
                lua_pop(L, 2);
                err_ret = push_chart_edit_result(L, {false, game->chart_revision(), err_msg});
                return false;
            }
            out_ev = lua_bind::parse_aff_event(L, -1);
            lua_pop(L, 1);
            return true;
        };
        if (kind == "add") {
            op.kind = ChartMutationKind::AddEvent;
            if (!read_event_field("add op requires event table", op.event)) return err_ret;
        } else if (kind == "update") {
            op.kind = ChartMutationKind::UpdateEvent;
            if (!read_index1("update op requires 1-based index >= 1", op.index)) return err_ret;
            if (!read_event_field("update op requires event table", op.event)) return err_ret;
        } else if (kind == "remove") {
            op.kind = ChartMutationKind::RemoveEvent;
            if (!read_index1("remove op requires 1-based index >= 1", op.index)) return err_ret;
        } else if (kind == "set_header") {
            op.kind = ChartMutationKind::SetHeader;
            op.header_key = lua_bind::string_field(L, -1, "key");
            op.header_value = lua_bind::string_field(L, -1, "value");
        } else if (kind == "replace_all") {
            op.kind = ChartMutationKind::ReplaceAll;
            op.raw_aff = lua_bind::string_field(L, -1, "aff");
        } else {
            lua_pop(L, 1);
            return push_chart_edit_result(L, {false, game->chart_revision(), "Unknown chart edit op: " + kind});
        }
        lua_pop(L, 1);
        ops.push_back(std::move(op));
    }
    return push_chart_edit_result(
        L, game->apply_chart_batch(ops, opts.preserve_time_ms, opts.expected_revision, opts.expected_root));
}

int lua_game_add_note(lua_State* L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    ILiveChartPort* game = nullptr;
    LuaChartEditOpts opts;
    int err_ret = 0;
    if (!prepare_chart_edit(L, 2, game, opts, err_ret)) return err_ret;
    ChartMutationOp op{ChartMutationKind::AddEvent, 0, lua_bind::parse_aff_event(L, 1), {}, {}, {}};
    return push_chart_edit_result(
        L, game->apply_chart_batch({&op, 1}, opts.preserve_time_ms,
                                   opts.expected_revision, opts.expected_root));
}

int lua_game_update_note(lua_State* L) {
    const lua_Integer idx1 = luaL_checkinteger(L, 1);
    luaL_checktype(L, 2, LUA_TTABLE);
    ILiveChartPort* game = nullptr;
    LuaChartEditOpts opts;
    int err_ret = 0;
    if (!prepare_chart_edit(L, 3, game, opts, err_ret)) return err_ret;
    if (idx1 < 1) return push_chart_edit_result(L, {false, game->chart_revision(), "Index must be >= 1"});
    ChartMutationOp op{ChartMutationKind::UpdateEvent, static_cast<size_t>(idx1 - 1),
                       lua_bind::parse_aff_event(L, 2), {}, {}, {}};
    return push_chart_edit_result(
        L, game->apply_chart_batch({&op, 1}, opts.preserve_time_ms,
                                   opts.expected_revision, opts.expected_root));
}

int lua_game_remove_note(lua_State* L) {
    const lua_Integer idx1 = luaL_checkinteger(L, 1);
    ILiveChartPort* game = nullptr;
    LuaChartEditOpts opts;
    int err_ret = 0;
    if (!prepare_chart_edit(L, 2, game, opts, err_ret)) return err_ret;
    if (idx1 < 1) return push_chart_edit_result(L, {false, game->chart_revision(), "Index must be >= 1"});
    ChartMutationOp op{ChartMutationKind::RemoveEvent, static_cast<size_t>(idx1 - 1), {}, {}, {}, {}};
    return push_chart_edit_result(
        L, game->apply_chart_batch({&op, 1}, opts.preserve_time_ms,
                                   opts.expected_revision, opts.expected_root));
}

int lua_game_set_scroll_speed(lua_State* L) {
    const float speed = static_cast<float>(luaL_checknumber(L, 1));
    IGameplayPort* game = nullptr;
    LuaChartEditOpts opts;
    int err_ret = 0;
    if (!prepare_chart_edit(L, 2, game, opts, err_ret)) return err_ret;
    return push_chart_edit_result(L, game->set_scroll_speed(speed, opts.expected_revision, opts.expected_root));
}

int lua_game_set_bpm_base(lua_State* L) {
    std::optional<float> bpm;
    if (!lua_isnoneornil(L, 1)) bpm = static_cast<float>(luaL_checknumber(L, 1));
    IGameplayPort* game = nullptr;
    LuaChartEditOpts opts;
    int err_ret = 0;
    if (!prepare_chart_edit(L, 2, game, opts, err_ret)) return err_ret;
    return push_chart_edit_result(L, game->set_bpm_base_override(bpm, opts.expected_revision, opts.expected_root));
}

int lua_game_register_track_lane(lua_State* L) {
    auto* host = get_host(L);
    const auto track = check_handle(L, 1);
    size_t id_len = 0;
    const char* id = luaL_checklstring(L, 2, &id_len);
    luaL_checktype(L, 3, LUA_TTABLE);
    auto* game = (host && host->flag("track_lanes_available")) ? host->service<IGameplayPort>() : nullptr;
    if (!game) {
        lua_pushinteger(L, 0);
        return 1;
    }
    const auto missing = std::numeric_limits<float>::quiet_NaN();
    lua_getfield(L, 3, "origin");
    if (!lua_istable(L, -1)) {
        lua_pushinteger(L, 0);
        return 1;
    }
    const int origin = lua_gettop(L);
    ArkTrackLaneSpec spec{};
    spec.origin = {float_field(L, origin, "x", missing), float_field(L, origin, "y", missing),
                   float_field(L, origin, "z", missing)};
    lua_pop(L, 1);
    spec.width = float_field(L, 3, "width", missing);
    spec.tilt_deg = float_field(L, 3, "tilt_deg", 0.0f);
    spec.min_z = float_field(L, 3, "min_z", missing);
    spec.max_z = float_field(L, 3, "max_z", missing);
    lua_pushinteger(L, static_cast<lua_Integer>(
                           game->register_track_lane(track, caller_mod_id(L), std::string_view(id, id_len), spec)));
    return 1;
}

int lua_game_set_track_lane_mesh(lua_State* L) {
    auto* host = get_host(L);
    const auto lane = check_handle(L, 1);
    luaL_checktype(L, 2, LUA_TTABLE);
    auto* game = (host && host->flag("track_lanes_available")) ? host->service<IGameplayPort>() : nullptr;
    std::vector<ArkTrackMeshVertex> vertices;
    const bool ok = game &&
                    read_mesh_vertices(L, ARK_TRACK_MESH_MAX_VERTICES, vertices, [L](int v) {
                        return ArkTrackMeshVertex{mesh_coord(L, v, "x"), mesh_coord(L, v, "z"),
                                                  mesh_channel(L, v, "r"), mesh_channel(L, v, "g"),
                                                  mesh_channel(L, v, "b"), mesh_channel(L, v, "a")};
                    }) &&
                    game->set_track_lane_mesh(caller_mod_id(L), lane, vertices);
    lua_pushboolean(L, ok);
    return 1;
}

int lua_game_set_mesh_3d(lua_State* L) {
    auto* host = get_host(L);
    const auto mesh = check_handle(L, 1);
    luaL_checktype(L, 2, LUA_TTABLE);
    auto* game = (host && host->flag("track_mesh_3d_available")) ? host->service<IGameplayPort>() : nullptr;
    std::vector<ArkTrackMesh3DVertex> vertices;
    const bool ok = game &&
                    read_mesh_vertices(L, ARK_TRACK_MESH_3D_MAX_VERTICES, vertices, [L](int v) {
                        return ArkTrackMesh3DVertex{mesh_coord(L, v, "x"), mesh_coord(L, v, "y"), mesh_coord(L, v, "z"),
                                                    mesh_channel(L, v, "r"), mesh_channel(L, v, "g"),
                                                    mesh_channel(L, v, "b"), mesh_channel(L, v, "a")};
                    }) &&
                    game->set_track_mesh_3d(caller_mod_id(L), mesh, vertices);
    lua_pushboolean(L, ok);
    return 1;
}

int lua_game_read_track_touches(lua_State* L) {
    auto* host = get_host(L);
    const lua_Integer after = luaL_optinteger(L, 1, 0);
    luaL_argcheck(L, after >= 0, 1, "sequence must be non-negative");
    std::array<ArkTrackTouch, 64> events{};
    auto* game = (host && host->flag("track_lanes_available")) ? host->service<IGameplayPort>() : nullptr;
    const size_t count = game ? game->read_track_touches(static_cast<uint64_t>(after), events.data(), events.size()) : 0;
    lua_createtable(L, static_cast<int>(count), 0);
    for (size_t i = 0; i < count; ++i) {
        encode_track_touch(L, events[i]);
        if (events[i].hit.lane) {
            encode_track_hit(L, events[i].hit);
            lua_setfield(L, -2, "hit");
        }
        lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
    }
    return 1;
}

int lua_game_preview_seek(lua_State* L) {
    auto* host = get_host(L);
    auto* game = host ? host->service<IGameplayPort>() : nullptr;
    PreviewSeekRequest req{};
    if (lua_istable(L, 1)) {
        req.target_ms = lua_bind::int_field(L, 1, "target_ms", 0);
        lua_getfield(L, 1, "preview_id");
        if (lua_isnumber(L, -1) && lua_tointeger(L, -1) > 0) req.preview_id = static_cast<uint64_t>(lua_tointeger(L, -1));
        lua_pop(L, 1);
        lua_getfield(L, 1, "scene_generation");
        if (lua_isnumber(L, -1) && lua_tointeger(L, -1) > 0) req.expected_scene_generation = static_cast<uint64_t>(lua_tointeger(L, -1));
        lua_pop(L, 1);
        lua_getfield(L, 1, "chart_revision");
        if (lua_isnumber(L, -1) && lua_tointeger(L, -1) > 0) req.expected_chart_revision = static_cast<uint64_t>(lua_tointeger(L, -1));
        lua_pop(L, 1);
        lua_getfield(L, 1, "keep_audio_paused");
        if (!lua_isnil(L, -1)) req.keep_audio_paused = (lua_toboolean(L, -1) != 0);
        lua_pop(L, 1);
        lua_getfield(L, 1, "reset_notes");
        if (!lua_isnil(L, -1)) req.reset_notes = (lua_toboolean(L, -1) != 0);
        lua_pop(L, 1);
    } else {
        req.target_ms = static_cast<int32_t>(luaL_checkinteger(L, 1));
        if (lua_isnumber(L, 2) && lua_tointeger(L, 2) > 0) req.preview_id = static_cast<uint64_t>(lua_tointeger(L, 2));
    }
    PreviewSeekResult res{};
    if (game) {
        res = game->execute_preview_transaction(req);
    } else {
        res.error_code = "unavailable";
        res.error = "GameplayPort unavailable";
    }
    encode_preview_seek_result(L, res);
    return 1;
}

int lua_game_cancel_preview(lua_State* L) {
    auto* host = get_host(L);
    auto* game = host ? host->service<IGameplayPort>() : nullptr;
    std::optional<int32_t> restore_ms;
    if (!lua_isnoneornil(L, 1)) {
        restore_ms = static_cast<int32_t>(luaL_checkinteger(L, 1));
    }
    PreviewSeekResult res{};
    if (game) {
        res = game->cancel_preview(restore_ms);
    } else {
        res.error_code = "unavailable";
        res.error = "GameplayPort unavailable";
    }
    encode_preview_seek_result(L, res);
    return 1;
}

namespace lua_bind {

void register_game(ILuaBindingRegistrar& reg) {
    idl_register_game(reg);
    if (auto* host = dynamic_cast<LuaScriptHost*>(&reg)) {
        host->set_event_payload_pusher(idl::LuaEventSlot::FrameTick, [host](lua_State* L, const void* raw) {
            lua_pushnumber(L, static_cast<lua_Number>(raw ? *static_cast<const float*>(raw) : 0.0f));
            auto* gp = host->service<IGameplayPort>();
            push_live_game_state(L, gp ? gp->read_state() : LiveGameplayState{});
        });
        host->set_event_payload_pusher(idl::LuaEventSlot::NoteJudged, [](lua_State* L, const void* raw) {
            const auto* p = static_cast<const NoteJudgedLuaPayload*>(raw);
            const int judge_type = p ? p->judge_type : 0;
            const int early_late = p ? p->early_late : 0;
            lua_pushinteger(L, judge_type);
            lua_pushinteger(L, early_late);
            const GameplayTelemetry empty_stats{};
            push_telemetry_table(L, (p && p->stats) ? *p->stats : empty_stats);
            push_note_judged_event_table(L, judge_type, early_late, p ? p->detail : nullptr);
        });
    }
}

} // namespace lua_bind

} // namespace ark::runtime
