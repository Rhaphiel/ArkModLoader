#include "script_host/bindings/lua_bind_common.hpp"
#include "script_host/bindings/lua_bindings.hpp"

#include "audio_service/fmod_audio_service.hpp"
#include "chart_service/live_catalog_service.hpp"
#include "host/gameplay_probe.hpp"
#include "sandbox_service/isolation_port.hpp"
#include "ui_service/ui_bridge_port.hpp"
#include "vfs_service/vfs_port.hpp"

#include <algorithm>
#include <filesystem>
#include <string>

namespace ark::runtime {

using lua_bind::get_host;
using lua_bind::caller_mod_id;
using lua_bind::retain_lua_ref;
using lua_bind::invoke_lua_callback_ret;

static bool allow_live_gameplay_audio_mutation(const LuaScriptHost* host) noexcept {
    if (!host) return false;
    auto* probe = host->service<IGameplayActiveProbe>();
    const bool in_game = probe && probe->is_gameplay_active();
    if (!in_game) return true;
    return host->sandbox_mode() == ARK_SANDBOX_OFFLINE;
}

static void latch_gameplay_audio_mutation(ISandboxIsolationPort* isolator,
                                          const IGameplayActiveProbe* gameplay,
                                          std::string_view reason) {
    if (isolator && gameplay && gameplay->is_gameplay_active()) {
        isolator->latch_chart_not_saved(reason);
    }
}

static int32_t audio_get_length_ms_lua(FmodAudioService& audio, lua_State* L) {
    if (lua_isnoneornil(L, 1)) return audio.active_bgm_length_ms();
    const char* id = luaL_checkstring(L, 1);
    return is_valid_custom_song_id(id) ? audio.loaded_song_length_ms(id) : 0;
}

template <typename Method, typename... Args>
static bool change_gameplay_audio(FmodAudioService& audio, Method method, LuaScriptHost* host,
                                  std::string_view reason, Args... args) {
    const bool changed = (audio.*method)(args...);
    if (changed) {
        latch_gameplay_audio_mutation(host->service<ISandboxIsolationPort>(),
                                      host->service<IGameplayActiveProbe>(), reason);
    }
    return changed;
}

static bool any_audio_backend_ready(const FmodAudioService& audio) {
    return audio.ready() || audio.provider_ready();
}

inline void encode_waveform_result(lua_State* L, const WaveformResult& value);

static bool is_offline_sandbox_host(const LuaScriptHost* host) noexcept {
    return host && host->sandbox_mode() == ARK_SANDBOX_OFFLINE;
}

static void push_float_array(lua_State* L, const std::vector<float>& values) {
    lua_createtable(L, static_cast<int>(values.size()), 0);
    for (size_t i = 0; i < values.size(); ++i) {
        lua_pushnumber(L, static_cast<lua_Number>(values[i]));
        lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
    }
}

int lua_audio_extract_waveform(lua_State* L) {
    auto* host = get_host(L);
    luaL_checktype(L, 1, LUA_TTABLE);
    const int cb_idx = lua_isfunction(L, 2) ? 2 : 3;
    const int opts_idx = (cb_idx == 2) ? 0 : 2;
    luaL_checktype(L, cb_idx, LUA_TFUNCTION);
    auto* audio = host ? host->service<FmodAudioService>() : nullptr;
    if (!audio) { lua_pushnil(L); lua_pushliteral(L, "FmodAudioService unavailable"); return 2; }
    const std::string song_id = lua_bind::string_field(L, 1, "song_id");
    const int32_t diff = lua_bind::int_field(L, 1, "difficulty", -1);
    std::optional<std::string> custom_audio;
    if (!song_id.empty()) {
        if (auto* live = host->service<LiveCatalogService>()) custom_audio = live->resolve_custom_audio_path(song_id, diff, false);
    }
    auto* vfs = host->service<IVfsPort>();
    const std::string resolved = FmodAudioService::resolve_waveform_source_path(
        song_id, diff, lua_bind::string_field(L, 1, "path"), custom_audio,
        [vfs](std::string_view p) { return vfs ? vfs->resolve_host_path(p) : std::nullopt; });
    if (resolved.empty()) { lua_pushnil(L); lua_pushliteral(L, "Unable to resolve audio source path"); return 2; }
    WaveformRequest req{};
    req.resolved_path = resolved;
    if (!song_id.empty()) req.cache_key_hint = song_id + ":" + std::to_string(diff) + ":" + resolved;
    if (opts_idx != 0 && lua_istable(L, opts_idx)) {
        req.bins = std::clamp(lua_bind::int_field(L, opts_idx, "bins", 256), 16, 4096);
        req.start_ms = std::max(0, lua_bind::int_field(L, opts_idx, "start_ms", 0));
        req.end_ms = lua_bind::int_field(L, opts_idx, "end_ms", -1);
        req.rms_mode = (lua_bind::string_field(L, opts_idx, "mode") == "rms");
    }
    auto fn_guard = retain_lua_ref(L, host, cb_idx);
    const std::string mod_id = caller_mod_id(L);
    const uint64_t id = audio->extract_waveform(mod_id, std::move(req),
        [host, fn_guard, mod_id](uint64_t, const WaveformResult& res) {
            lua_bind::invoke_lua_callback(host, fn_guard, mod_id, "Waveform callback error", 1,
                [&res](lua_State* vm) { encode_waveform_result(vm, res); });
        });
    if (id == 0) { lua_pushnil(L); lua_pushliteral(L, "Failed to schedule waveform extraction"); return 2; }
    lua_pushinteger(L, static_cast<lua_Integer>(id));
    return 1;
}

int lua_audio_acquire_bgm_control(lua_State* L) {
    auto* host = get_host(L);
    auto* audio = host ? host->service<FmodAudioService>() : nullptr;
    if (!audio) {
        lua_pushboolean(L, 0);
        return 1;
    }
    const bool ok = audio->acquire_bgm_control(caller_mod_id(L));
    lua_pushboolean(L, ok ? 1 : 0);
    return 1;
}

int lua_audio_release_bgm_control(lua_State* L) {
    auto* host = get_host(L);
    auto* audio = host ? host->service<FmodAudioService>() : nullptr;
    if (!audio) {
        lua_pushboolean(L, 0);
        return 1;
    }
    const bool ok = audio->release_bgm_control(caller_mod_id(L));
    lua_pushboolean(L, ok ? 1 : 0);
    return 1;
}

int lua_audio_stop_all_bgm(lua_State* L) {
    auto* host = get_host(L);
    auto* audio = host ? host->service<FmodAudioService>() : nullptr;
    if (!audio) {
        lua_pushboolean(L, 0);
        return 1;
    }
    lua_pushboolean(L, audio->stop_all_bgm() ? 1 : 0);
    return 1;
}

#include "generated/idl_audio_lua_bind.generated.hpp"

namespace lua_bind {

void register_audio(ILuaBindingRegistrar& reg) {
    idl_register_audio(reg);
}

} // namespace lua_bind

} // namespace ark::runtime
