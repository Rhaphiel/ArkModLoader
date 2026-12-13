#include "script_host/bindings/lua_bind_common.hpp"
#include "script_host/bindings/lua_bindings.hpp"

#include "chart_service/catalog_port.hpp"
#include "gameplay_service/gameplay_events.hpp"
#include "history_service/history_port.hpp"
#include "song_select_service/song_select_service.hpp"
#include "ui_service/ui_bridge_port.hpp"

#include <string>
#include <utility>

namespace ark::runtime {

using lua_bind::push_completed_run_table;
using lua_bind::push_pack_table;
using lua_bind::push_song_table;
using lua_bind::set_string_field;

inline void push_play_result_hook_table(lua_State* L, const PlayResultInfo& value);
inline void push_intro_cutscene_table(lua_State* L, const IntroCutsceneContext& value);
inline void push_results_before_show_table(lua_State* L, const ResultsBeforeShowContext& value);

namespace {

PlayLaunchOptions decode_play_launch_options(lua_State* L) {
    PlayLaunchOptions opts;
    if (lua_istable(L, 3)) {
        auto rstr = [&](const char* k, std::string& dst) {
            if (auto s = lua_bind::string_field(L, 3, k); !s.empty()) dst = std::move(s);
        };
        opts.game_mode = lua_bind::integer_field<int32_t>(L, 3, "game_mode", true).value_or(opts.game_mode);
        opts.partner_id = lua_bind::integer_field<int32_t>(L, 3, "partner_id", true);
        opts.side = lua_bind::integer_field<int32_t>(L, 3, "side", true).value_or(opts.side);
        lua_getfield(L, 3, "scroll_speed");
        if (lua_isnumber(L, -1)) opts.scroll_speed = static_cast<float>(lua_tonumber(L, -1));
        lua_pop(L, 1);
        rstr("aff_override", opts.aff_override);
        rstr("track_texture", opts.track_texture);
        rstr("background", opts.background_texture);
        rstr("title", opts.title);
        rstr("artist", opts.artist);
        rstr("difficulty_text", opts.difficulty_text);
        rstr("jacket", opts.jacket_path);
    } else if (lua_isinteger(L, 3)) {
        const auto mode = lua_tointeger(L, 3);
        if (std::in_range<int32_t>(mode)) opts.game_mode = static_cast<int32_t>(mode);
    }
    return opts;
}

std::optional<CompletedRunRecord> get_last_completed_run_lua(LuaScriptHost* host) {
    std::optional<CompletedRunRecord> run;
    if (host && host->service<SongSelectService>()) run = host->service<SongSelectService>()->last_completed_run();
    if (!run && host && host->service<IHistoryPort>()) run = host->service<IHistoryPort>()->last_completed_run();
    return run;
}

void push_play_launch_hook_table(lua_State* L, const PlayLaunchHookPayload& ctx) {
    lua_createtable(L, 0, 6);
    if (ctx.request) {
        set_string_field(L, "song_id", ctx.request->song_id);
        lua_pushinteger(L, ctx.request->difficulty);             lua_setfield(L, -2, "difficulty");
        lua_pushinteger(L, ctx.request->game_mode);              lua_setfield(L, -2, "game_mode");
        lua_pushboolean(L, ctx.request->programmatic ? 1 : 0);   lua_setfield(L, -2, "programmatic");
    }
    lua_pushboolean(L, ctx.allow ? 1 : 0); lua_setfield(L, -2, "allow");
    set_string_field(L, "reason", ctx.deny_reason);
}

void read_back_play_launch_table(lua_State* L, int tbl_idx, PlayLaunchHookPayload& ctx) {
    const int abs_idx = lua_absindex(L, tbl_idx);
    lua_getfield(L, abs_idx, "allow");
    if (lua_isboolean(L, -1)) ctx.allow = (lua_toboolean(L, -1) != 0);
    lua_pop(L, 1);
    lua_getfield(L, abs_idx, "reason");
    if (lua_isstring(L, -1)) {
        size_t len = 0;
        const char* s = lua_tolstring(L, -1, &len);
        ctx.deny_reason.assign(s, len);
    }
    lua_pop(L, 1);
}

template <typename T, typename PushFn, typename ApplyFn>
void run_hook_modifier(LuaScriptHost* host, int callback_ref, void* data, PushFn push_fn, ApplyFn apply_fn) {
    auto* ctx = static_cast<T*>(data);
    lua_State* L = host->vm_state();
    push_fn(L, *ctx);
    const int arg_tbl = lua_gettop(L);
    lua_rawgeti(L, LUA_REGISTRYINDEX, callback_ref);
    lua_pushvalue(L, arg_tbl);
    host->reset_watchdog();
    if (lua_pcall(L, 1, 1, 0) != LUA_OK) {
        const char* emsg = lua_tostring(L, -1);
        host->log(ARK_LOG_ERROR, std::string("ark.hooks modifier error: ") + (emsg ? emsg : ""));
        lua_pop(L, 2);
        return;
    }
    apply_fn(L, arg_tbl, *ctx);
    lua_pop(L, 2);
}

template <typename T, typename PushFn>
bool run_hook_replace(LuaScriptHost* host, int callback_ref, void* data, PushFn push_fn) {
    auto* ctx = static_cast<T*>(data);
    lua_State* L = host->vm_state();
    lua_rawgeti(L, LUA_REGISTRYINDEX, callback_ref);
    push_fn(L, *ctx);
    host->reset_watchdog();
    if (lua_pcall(L, 1, 1, 0) != LUA_OK) {
        const char* emsg = lua_tostring(L, -1);
        host->log(ARK_LOG_ERROR, std::string("ark.hooks replace error: ") + (emsg ? emsg : ""));
        lua_pop(L, 1);
        return false;
    }
    const bool handled = lua_isnil(L, -1) ? true : (lua_toboolean(L, -1) != 0);
    lua_pop(L, 1);
    return handled;
}

} // namespace

#include "generated/idl_song_select_lua_bind.generated.hpp"

namespace lua_bind {

void register_song_select(ILuaBindingRegistrar& reg) {
    reg.register_hook_payload("play_launch", {
        .push = [](lua_State* L, const void* data) {
            push_play_launch_hook_table(L, *static_cast<const PlayLaunchHookPayload*>(data));
        },
        .modify = [](LuaScriptHost* host, int ref, void* data) {
            run_hook_modifier<PlayLaunchHookPayload>(
                host, ref, data, push_play_launch_hook_table,
                [](lua_State* L, int arg_tbl, PlayLaunchHookPayload& ctx) {
                    if (lua_isboolean(L, -1)) {
                        if (lua_toboolean(L, -1) == 0) ctx.allow = false;
                    } else if (lua_istable(L, -1)) {
                        read_back_play_launch_table(L, -1, ctx);
                    } else if (lua_isnil(L, -1)) {
                        read_back_play_launch_table(L, arg_tbl, ctx);
                    }
                });
        },
        .replace = {},
    });
    reg.register_hook_payload("play_result", {
        .push = [](lua_State* L, const void* data) {
            push_play_result_hook_table(L, *static_cast<const PlayResultInfo*>(data));
        },
        .modify = {},
        .replace = {},
    });
    reg.register_hook_payload("intro_cutscene", {
        .push = [](lua_State* L, const void* data) {
            push_intro_cutscene_table(L, *static_cast<const IntroCutsceneContext*>(data));
        },
        .modify = [](LuaScriptHost* host, int ref, void* data) {
            run_hook_modifier<IntroCutsceneContext>(
                host, ref, data, push_intro_cutscene_table,
                [](lua_State* L, int arg_tbl, IntroCutsceneContext& ctx) {
                    lua_getfield(L, lua_istable(L, -1) ? -1 : arg_tbl, "skip");
                    if (lua_isboolean(L, -1)) ctx.skip = (lua_toboolean(L, -1) != 0);
                    lua_pop(L, 1);
                });
        },
        .replace = [](LuaScriptHost* host, int ref, void* data) {
            return run_hook_replace<IntroCutsceneContext>(host, ref, data, push_intro_cutscene_table);
        },
    });
    reg.register_hook_payload("results_before_show", {
        .push = [](lua_State* L, const void* data) {
            push_results_before_show_table(L, *static_cast<const ResultsBeforeShowContext*>(data));
        },
        .modify = [](LuaScriptHost* host, int ref, void* data) {
            run_hook_modifier<ResultsBeforeShowContext>(
                host, ref, data, push_results_before_show_table,
                [](lua_State* L, int arg_tbl, ResultsBeforeShowContext& ctx) {
                    lua_getfield(L, lua_istable(L, -1) ? -1 : arg_tbl, "return_route");
                    if (const char* s = lua_tostring(L, -1)) ctx.custom_return_route = s;
                    lua_pop(L, 1);
                });
        },
        .replace = [](LuaScriptHost* host, int ref, void* data) {
            return run_hook_replace<ResultsBeforeShowContext>(host, ref, data, push_results_before_show_table);
        },
    });
    idl_register_song_select(reg);
}

void register_play(ILuaBindingRegistrar& reg) {
    idl_register_play(reg);
}

void register_results(ILuaBindingRegistrar& reg) {
    idl_register_results(reg);
}

} // namespace lua_bind

} // namespace ark::runtime
