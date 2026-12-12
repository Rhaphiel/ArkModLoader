#include "script_host/lua_debug_session.hpp"

#include "script_host/lua_script_host.hpp"

#include <algorithm>
#include <cstdio>

extern "C" {
#include "lauxlib.h"
#include "lua.h"
}

namespace ark::runtime {

namespace {

std::string normalize_debug_source(std::string_view src) {
    if (!src.empty() && src.front() == '@') {
        src.remove_prefix(1);
    }
    std::string out(src);
    std::replace(out.begin(), out.end(), '\\', '/');
    return out;
}

} // namespace

std::string LuaDebugSession::format_lua_value_safe(lua_State* L, int idx) {
    const int abs_idx = lua_absindex(L, idx);
    const int t = lua_type(L, abs_idx);
    switch (t) {
        case LUA_TNIL:
            return "nil";
        case LUA_TBOOLEAN:
            return lua_toboolean(L, abs_idx) ? "true" : "false";
        case LUA_TNUMBER: {
            if (lua_isinteger(L, abs_idx)) {
                return std::to_string(static_cast<long long>(lua_tointeger(L, abs_idx)));
            }
            char buf[64]{};
            std::snprintf(buf, sizeof(buf), "%.17g", static_cast<double>(lua_tonumber(L, abs_idx)));
            return std::string(buf);
        }
        case LUA_TSTRING: {
            size_t len = 0;
            const char* s = lua_tolstring(L, abs_idx, &len);
            if (!s) return "";
            if (len <= 512) return std::string(s, len);
            return std::string(s, 512) + "...";
        }
        case LUA_TTABLE: {
            const lua_Unsigned arr_len = lua_rawlen(L, abs_idx);
            std::string out = "{";
            int shown = 0;
            lua_pushnil(L);
            while (lua_next(L, abs_idx) != 0) {
                if (shown >= 8) {
                    out += ", ...";
                    lua_pop(L, 2);
                    break;
                }
                if (shown > 0) out += ", ";
                const int kt = lua_type(L, -2);
                if (kt == LUA_TSTRING) {
                    out += lua_tostring(L, -2);
                    out += "=";
                } else if (kt == LUA_TNUMBER) {
                    out += "[";
                    out += std::to_string(static_cast<long long>(lua_tointeger(L, -2)));
                    out += "]=";
                }
                const int vt = lua_type(L, -1);
                if (vt == LUA_TTABLE) {
                    out += "table";
                } else if (vt == LUA_TSTRING) {
                    out += "\"";
                    size_t vlen = 0;
                    const char* vs = lua_tolstring(L, -1, &vlen);
                    if (vs) out.append(vs, std::min<size_t>(vlen, 64));
                    out += "\"";
                } else if (vt == LUA_TNUMBER) {
                    if (lua_isinteger(L, -1)) {
                        out += std::to_string(static_cast<long long>(lua_tointeger(L, -1)));
                    } else {
                        char nbuf[64]{};
                        std::snprintf(nbuf, sizeof(nbuf), "%.17g", static_cast<double>(lua_tonumber(L, -1)));
                        out += nbuf;
                    }
                } else if (vt == LUA_TBOOLEAN) {
                    out += lua_toboolean(L, -1) ? "true" : "false";
                } else {
                    out += lua_typename(L, vt);
                }
                lua_pop(L, 1);
                ++shown;
            }
            out += "}";
            if (shown == 0 && arr_len > 0) {
                out = "table(len=" + std::to_string(arr_len) + ")";
            }
            return out;
        }
        case LUA_TFUNCTION:
            return "function";
        case LUA_TUSERDATA:
            return "userdata";
        case LUA_TLIGHTUSERDATA:
            return "lightuserdata";
        case LUA_TTHREAD:
            return "thread";
        default:
            return lua_typename(L, t);
    }
}

std::vector<int> LuaDebugSession::set_breakpoints_locked(std::string_view source,
                                                         const std::vector<int>& lines) {
    const std::string key = normalize_debug_source(source);
    std::vector<int> verified;
    if (key.empty()) return verified;

    std::unordered_set<int> set;
    for (int ln : lines) {
        if (ln > 0 && set.insert(ln).second) {
            verified.push_back(ln);
        }
    }
    std::sort(verified.begin(), verified.end());
    if (set.empty()) {
        debug_breakpoints_.erase(key);
    } else {
        debug_breakpoints_[key] = std::move(set);
    }
    return verified;
}

void LuaDebugSession::clear_breakpoints_locked(std::string_view source) {
    if (source.empty()) {
        debug_breakpoints_.clear();
        debug_step_requested_ = false;
    } else {
        debug_breakpoints_.erase(normalize_debug_source(source));
    }
}

std::unordered_map<std::string, std::vector<int>> LuaDebugSession::list_breakpoints_locked() const {
    std::unordered_map<std::string, std::vector<int>> out;
    for (const auto& [src, set] : debug_breakpoints_) {
        std::vector<int> sorted(set.begin(), set.end());
        std::sort(sorted.begin(), sorted.end());
        out.emplace(src, std::move(sorted));
    }
    return out;
}

void LuaDebugSession::request_step_locked(bool enable) {
    debug_step_requested_ = enable;
}

void LuaDebugSession::set_stop_callback_locked(DebugStopCallback cb) {
    debug_stop_cb_ = std::move(cb);
}

std::optional<LuaDebugStopEvent> LuaDebugSession::last_stop_locked() const {
    return last_debug_stop_;
}

void LuaDebugSession::clear_stop_locked() {
    last_debug_stop_.reset();
}

void LuaDebugSession::reset_runtime_state_locked() {
    last_debug_stop_.reset();
    debug_step_requested_ = false;
    in_debug_hook_ = false;
}

void LuaDebugSession::handle_line_hook_locked(lua_State* L,
                                              void* lua_debug_ptr,
                                              std::string_view current_mod_id) {
    if (!L || !lua_debug_ptr || in_debug_hook_) return;
    if (debug_breakpoints_.empty() && !debug_step_requested_) return;

    auto* ar = static_cast<lua_Debug*>(lua_debug_ptr);
    if (!lua_getinfo(L, "Sl", ar) || ar->currentline <= 0) return;

    const std::string src = normalize_debug_source(ar->source ? ar->source : "");
    const auto breakpoint = debug_breakpoints_.find(src);
    const bool matched_bp = breakpoint != debug_breakpoints_.end() && breakpoint->second.contains(ar->currentline);
    const bool matched_step = debug_step_requested_;
    if (!matched_bp && !matched_step) return;

    in_debug_hook_ = true;
    debug_step_requested_ = false;

    LuaDebugStopEvent ev;
    ev.stop_seq = next_debug_stop_seq_++;
    ev.reason = matched_bp ? "breakpoint" : "step";
    ev.mod_id = std::string(current_mod_id);
    ev.source = src;
    ev.line = ar->currentline;

    for (int level = 0; level < 32; ++level) {
        lua_Debug frame_ar{};
        if (!lua_getstack(L, level, &frame_ar)) break;
        if (!lua_getinfo(L, "nSl", &frame_ar)) continue;
        LuaDebugFrame f;
        f.level = level;
        f.name = (frame_ar.name && frame_ar.name[0])
                     ? std::string(frame_ar.name)
                     : (frame_ar.what && std::string_view(frame_ar.what) == "main" ? "<main>" : "<anonymous>");
        f.source = normalize_debug_source(frame_ar.source ? frame_ar.source : "");
        f.line = frame_ar.currentline;
        f.what = frame_ar.what ? frame_ar.what : "";
        ev.frames.push_back(std::move(f));
    }

    lua_Debug top_ar{};
    if (lua_getstack(L, 0, &top_ar)) {
        for (int local_idx = 1; local_idx <= 64; ++local_idx) {
            const char* name = lua_getlocal(L, &top_ar, local_idx);
            if (!name) break;
            if (name[0] != '(') {
                LuaDebugVariable v;
                v.name = name;
                v.type = lua_typename(L, lua_type(L, -1));
                v.value = format_lua_value_safe(L, -1);
                ev.locals.push_back(std::move(v));
            }
            lua_pop(L, 1);
        }
    }

    last_debug_stop_ = ev;
    DebugStopCallback cb = debug_stop_cb_;
    in_debug_hook_ = false;

    if (cb) {
        cb(ev);
    }
}

LuaEvalResult LuaDebugSession::eval_repl(LuaScriptHost& host,
                                         std::string_view mod_id,
                                         std::string_view code,
                                         bool try_expression) {
    LuaEvalResult out;
    std::lock_guard lock(host.vm_mutex());
    const std::string target_mod = mod_id.empty() ? std::string("ark.repl") : std::string(mod_id);
    LuaScriptHost::ScopedVm selected(host, target_mod, true);
    lua_State* L = selected.state();
    if (!L) {
        out.error = "Lua VM not initialized";
        return out;
    }

    const int env_ref = host.ensure_mod_env_locked(target_mod, 0);
    if (env_ref == LUA_NOREF) {
        out.error = "Lua environment allocation failed";
        return out;
    }
    const std::string chunk_name = "@" + target_mod + ":repl";
    const int base_top = lua_gettop(L);

    LuaScriptHost::ScopedModExecution exec(&host, target_mod, "lua.repl", false);

    bool loaded = false;
    if (try_expression) {
        std::string expr_src = "return " + std::string(code);
        if (luaL_loadbufferx(L, expr_src.data(), expr_src.size(), chunk_name.c_str(), "t") == LUA_OK) {
            loaded = true;
        } else {
            lua_pop(L, 1);
        }
    }
    if (!loaded) {
        if (luaL_loadbufferx(L, code.data(), code.size(), chunk_name.c_str(), "t") != LUA_OK) {
            exec.mark_error();
            const char* err = lua_tostring(L, -1);
            out.error = err ? err : "Lua syntax error";
            lua_settop(L, base_top);
            return out;
        }
    }

    lua_rawgeti(L, LUA_REGISTRYINDEX, env_ref);
    if (!lua_setupvalue(L, -2, 1)) {
        lua_pop(L, 1);
    }

    host.reset_watchdog();
    if (lua_pcall(L, 0, LUA_MULTRET, 0) != LUA_OK) {
        exec.mark_error();
        const char* err = lua_tostring(L, -1);
        out.error = err ? err : "Lua runtime error";
        lua_settop(L, base_top);
        return out;
    }

    const int nret = lua_gettop(L) - base_top;
    out.ok = true;
    if (nret <= 0) {
        out.result = "nil";
        out.result_type = "nil";
    } else {
        out.result_type = lua_typename(L, lua_type(L, base_top + 1));
        std::string joined;
        for (int i = 1; i <= nret; ++i) {
            if (i > 1) joined += "\t";
            joined += format_lua_value_safe(L, base_top + i);
        }
        out.result = std::move(joined);
    }
    lua_settop(L, base_top);
    return out;
}

} // namespace ark::runtime
