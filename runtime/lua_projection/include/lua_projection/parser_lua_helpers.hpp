#pragma once

#include "script_host/bindings/lua_bind_common.hpp"
#include "script_host/lua_json_codec.hpp"

#include "chart_pipeline/chart_compilation_service.hpp"
#include "chart_service/live_catalog_service.hpp"
#include "chart_service/parser_extension_service.hpp"
#include "registry_service/registry_service.hpp"
#include "song_select_service/song_select_service.hpp"

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace ark::runtime::parser_lua_detail {

using lua_bind::caller_mod_id;
using lua_bind::get_host;
using lua_bind::retain_lua_ref;
using lua_bind::set_string_field;

template <typename PushArgsFn, typename HandleResultFn>
inline bool invoke_parser_lua_cb(LuaScriptHost* host,
                                 const std::shared_ptr<lua_bind::LuaRefGuard>& fn_guard,
                                 const std::string& mod_id,
                                 const char* phase,
                                 int nargs,
                                 int nresults,
                                 PushArgsFn&& push_args,
                                 HandleResultFn&& handle_results,
                                 std::string* out_error = nullptr) {
    if (!host || !fn_guard) {
        if (out_error) *out_error = "Lua callback reference expired";
        return false;
    }
    auto tok = fn_guard->vm_token.lock();
    if (!tok) {
        if (out_error) *out_error = "Mod VM no longer active";
        return false;
    }
    std::string err_msg;
    bool ok = false;
    {
        std::lock_guard lock(host->vm_mutex());
        LuaScriptHost::ScopedVm selected(*host, tok);
        lua_State* vm = selected.state();
        if (!vm) {
            if (out_error) *out_error = "Mod VM state unavailable";
            return false;
        }
        LuaScriptHost::ScopedModExecution exec(host, mod_id, phase, false);
        host->reset_watchdog();
        ok = lua_bind::protected_invoke(
            vm,
            [&](lua_State* state) {
                lua_rawgeti(state, LUA_REGISTRYINDEX, fn_guard->ref);
                push_args(state);
                lua_call(state, nargs, nresults);
                handle_results(state);
            },
            &err_msg);
        if (!ok) {
            exec.mark_error();
            host->log(ARK_LOG_ERROR, std::string(phase) + " (" + mod_id + "): " + err_msg);
        }
    }
    if (!ok && out_error) *out_error = std::move(err_msg);
    return ok;
}

inline void push_json_string(lua_State* L, std::string_view json_str, bool null_as_nil = false) {
    if (json_str.empty()) {
        lua_pushnil(L);
        return;
    }
    if (auto parsed = json::parse(json_str)) {
        luaL_checkstack(L, lua_bind::kJsonDecodeStackSlots, "parser JSON push");
        lua_bind::push_json(L, *parsed, null_as_nil);
    } else {
        lua_pushnil(L);
    }
}

inline void push_string_array(lua_State* L, const std::vector<std::string>& items) {
    lua_createtable(L, static_cast<int>(items.size()), 0);
    for (size_t i = 0; i < items.size(); ++i) {
        lua_pushlstring(L, items[i].data(), items[i].size());
        lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
    }
}

inline std::vector<std::string> read_string_array_field(lua_State* L, int idx, const char* key) {
    std::vector<std::string> out;
    lua_getfield(L, idx, key);
    if (lua_istable(L, -1)) {
        const lua_Integer n = static_cast<lua_Integer>(lua_rawlen(L, -1));
        for (lua_Integer i = 1; i <= n; ++i) {
            lua_rawgeti(L, -1, i);
            if (lua_type(L, -1) == LUA_TSTRING) {
                size_t len = 0;
                if (const char* s = lua_tolstring(L, -1, &len); s && len > 0) out.emplace_back(s, len);
            }
            lua_pop(L, 1);
        }
    }
    lua_pop(L, 1);
    return out;
}

inline std::vector<std::string> parse_path_arg(lua_State* L, int idx) {
    std::vector<std::string> out;
    if (lua_istable(L, idx)) {
        const lua_Integer n = static_cast<lua_Integer>(lua_rawlen(L, idx));
        for (lua_Integer i = 1; i <= n; ++i) {
            lua_rawgeti(L, idx, i);
            if (lua_type(L, -1) == LUA_TSTRING) {
                size_t len = 0;
                if (const char* s = lua_tolstring(L, -1, &len)) out.emplace_back(s, len);
            } else if (lua_isinteger(L, -1)) {
                out.push_back(std::to_string(lua_tointeger(L, -1)));
            }
            lua_pop(L, 1);
        }
        return out;
    }
    size_t len = 0;
    const char* raw = luaL_checklstring(L, idx, &len);
    std::string_view sv(raw ? raw : "", len);
    if (sv.empty() || sv == "/") return out;
    const char delim = (sv.front() == '/') ? '/' : '.';
    if (delim == '/') sv.remove_prefix(1);
    size_t start = 0;
    while (start <= sv.size()) {
        const size_t pos = sv.find(delim, start);
        const std::string_view seg = (pos == std::string_view::npos) ? sv.substr(start) : sv.substr(start, pos - start);
        if (!seg.empty()) {
            if (delim == '/') {
                std::string unesc;
                unesc.reserve(seg.size());
                for (size_t i = 0; i < seg.size(); ++i) {
                    if (seg[i] == '~' && i + 1 < seg.size()) {
                        if (seg[i + 1] == '1') { unesc.push_back('/'); ++i; continue; }
                        if (seg[i + 1] == '0') { unesc.push_back('~'); ++i; continue; }
                    }
                    unesc.push_back(seg[i]);
                }
                out.push_back(std::move(unesc));
            } else {
                out.emplace_back(seg);
            }
        }
        if (pos == std::string_view::npos) break;
        start = pos + 1;
    }
    return out;
}

inline void push_parser_context(lua_State* L, const ParserSourceContext& ctx) {
    lua_createtable(L, 0, 10);
    set_string_field(L, "target", ctx.target);
    set_string_field(L, "origin", ctx.origin.empty() ? "direct_parse" : ctx.origin);
    set_string_field(L, "format", ctx.format);
    if (!ctx.record_id.empty()) set_string_field(L, "record_id", ctx.record_id);
    if (!ctx.owner_mod_id.empty()) set_string_field(L, "owner_mod_id", ctx.owner_mod_id);
    if (ctx.difficulty >= 0) { lua_pushinteger(L, ctx.difficulty); lua_setfield(L, -2, "difficulty"); }
    if (ctx.scene_generation > 0) {
        lua_pushinteger(L, static_cast<lua_Integer>(ctx.scene_generation));
        lua_setfield(L, -2, "scene_generation");
    }
    if (ctx.revision > 0) {
        lua_pushinteger(L, static_cast<lua_Integer>(ctx.revision));
        lua_setfield(L, -2, "revision");
    }
    if (ctx.parse_mode) {
        lua_pushinteger(L, static_cast<lua_Integer>(*ctx.parse_mode));
        lua_setfield(L, -2, "parse_mode");
    }
    lua_pushinteger(L, static_cast<lua_Integer>(ctx.pass_id));
    lua_setfield(L, -2, "pass_id");
}

inline void push_diagnostic_item(lua_State* L, const ParserDiagnosticItem& d) {
    lua_createtable(L, 0, 12);
    set_string_field(L, "code", d.code);
    set_string_field(L, "severity", d.severity);
    set_string_field(L, "stage", d.stage);
    set_string_field(L, "target", d.target);
    if (!d.record_id.empty()) set_string_field(L, "record_id", d.record_id);
    if (!d.path.empty()) set_string_field(L, "path", d.path);
    if (!d.owner_mod_id.empty()) set_string_field(L, "owner_mod_id", d.owner_mod_id);
    set_string_field(L, "message", d.message);
    if (d.line > 0) { lua_pushinteger(L, d.line); lua_setfield(L, -2, "line"); }
    if (d.start_byte > 0) { lua_pushinteger(L, d.start_byte); lua_setfield(L, -2, "start_byte"); }
    if (d.end_byte > 0) { lua_pushinteger(L, d.end_byte); lua_setfield(L, -2, "end_byte"); }
    if (d.pass_id > 0) { lua_pushinteger(L, static_cast<lua_Integer>(d.pass_id)); lua_setfield(L, -2, "pass_id"); }
    if (d.sequence > 0) { lua_pushinteger(L, static_cast<lua_Integer>(d.sequence)); lua_setfield(L, -2, "sequence"); }
}

inline void push_diagnostics_array(lua_State* L, const std::vector<ParserDiagnosticItem>& diags) {
    lua_createtable(L, static_cast<int>(diags.size()), 0);
    for (size_t i = 0; i < diags.size(); ++i) {
        push_diagnostic_item(L, diags[i]);
        lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
    }
}

inline void push_process_result(lua_State* L, const ParserRecordProcessResult& res) {
    lua_createtable(L, 0, 7);
    lua_pushboolean(L, res.ok ? 1 : 0); lua_setfield(L, -2, "ok");
    lua_pushboolean(L, res.modified ? 1 : 0); lua_setfield(L, -2, "modified");
    lua_pushboolean(L, res.replaced_native ? 1 : 0); lua_setfield(L, -2, "replaced_native");
    if (!res.text.empty()) set_string_field(L, "text", res.text);
    if (!res.ir_json.empty()) {
        push_json_string(L, res.ir_json, false);
        lua_setfield(L, -2, "ir");
    }
    if (!res.error.empty()) set_string_field(L, "error", res.error);
    push_diagnostics_array(L, res.diagnostics);
    lua_setfield(L, -2, "diagnostics");
}

inline void push_managed_object_info(lua_State* L, const ManagedObjectInfo& info) {
    lua_createtable(L, 0, 10);
    lua_pushboolean(L, info.valid ? 1 : 0); lua_setfield(L, -2, "valid");
    lua_pushinteger(L, static_cast<lua_Integer>(info.handle)); lua_setfield(L, -2, "handle");
    set_string_field(L, "kind", info.kind);
    if (!info.id.empty()) set_string_field(L, "id", info.id);
    set_string_field(L, "state", managed_object_state_name(info.state));
    lua_pushinteger(L, static_cast<lua_Integer>(info.generation)); lua_setfield(L, -2, "generation");
    lua_pushinteger(L, static_cast<lua_Integer>(info.revision)); lua_setfield(L, -2, "revision");
    if (!info.owner_mod_id.empty()) set_string_field(L, "owner_mod_id", info.owner_mod_id);
    if (!info.fields_json.empty()) {
        push_json_string(L, info.fields_json, false);
        lua_setfield(L, -2, "fields");
    }
    if (!info.ir_json.empty()) {
        push_json_string(L, info.ir_json, false);
        lua_setfield(L, -2, "ir");
    }
}

inline void push_target_description(lua_State* L, const ParserTargetDescription& d) {
    lua_createtable(L, 0, 11);
    set_string_field(L, "target", d.target);
    lua_pushinteger(L, d.ir_version); lua_setfield(L, -2, "ir_version");
    push_string_array(L, d.input_formats); lua_setfield(L, -2, "input_formats");
    set_string_field(L, "output_ir_kind", d.output_ir_kind);
    lua_pushboolean(L, d.supports_observe ? 1 : 0); lua_setfield(L, -2, "supports_observe");
    lua_pushboolean(L, d.supports_transform ? 1 : 0); lua_setfield(L, -2, "supports_transform");
    lua_pushboolean(L, d.supports_extend ? 1 : 0); lua_setfield(L, -2, "supports_extend");
    lua_pushboolean(L, d.supports_replace ? 1 : 0); lua_setfield(L, -2, "supports_replace");
    lua_pushboolean(L, d.supports_native_independent_construct ? 1 : 0);
    lua_setfield(L, -2, "supports_native_independent_construct");
    lua_createtable(L, static_cast<int>(d.layers.size()), 0);
    for (size_t i = 0; i < d.layers.size(); ++i) {
        lua_createtable(L, 0, 3);
        set_string_field(L, "layer", d.layers[i].layer);
        set_string_field(L, "status", d.layers[i].status);
        set_string_field(L, "detail", d.layers[i].detail);
        lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
    }
    lua_setfield(L, -2, "layers");
    push_string_array(L, d.limitations); lua_setfield(L, -2, "limitations");
}

inline ParserRuntimeCapabilities collect_runtime_capabilities(LuaScriptHost* host) {
    ParserRuntimeCapabilities caps;
    if (!host) return caps;
    if (auto* live = host->service<LiveCatalogService>()) {
        const auto st = live->status();
        caps.live_catalog_hooks = st.hooks_installed;
        if (st.hooks_installed) caps.provided_capabilities.insert("live_catalog.native");
        caps.provided_capabilities.insert("live_catalog.host");
    }
    if (auto* ss = host->service<SongSelectService>()) {
        caps.song_select_available = true;
        caps.provided_capabilities.insert("song_select");
    }
    if (auto* cp = host->service<ChartCompilationService>()) {
        const auto st = cp->status();
        caps.chart_pipeline_installed = st.installed;
        caps.chart_aff_parse_hooked = st.aff_parse_hooked;
        caps.chart_ast_parse_hooked = st.ast_parse_hooked;
        caps.chart_logic_hooked = st.logic_stage_hooked;
        caps.chart_render_hooked = st.render_stage_hooked;
        if (st.installed) caps.provided_capabilities.insert("chart_pipeline.native");
        if (st.logic_stage_hooked) caps.provided_capabilities.insert("chart_pipeline.logic");
        if (st.render_stage_hooked) caps.provided_capabilities.insert("chart_pipeline.render");
    }
    if (auto* reg = host->service<RegistryService>()) {
        const auto hp = reg->host_profile();
        for (const auto& cs : hp.capability_statuses) {
            if (cs.active) caps.provided_capabilities.insert(cs.capability);
        }
    }
    return caps;
}

} // namespace ark::runtime::parser_lua_detail
