#include "script_host/bindings/lua_bind_common.hpp"
#include "script_host/bindings/lua_bindings.hpp"

#include <algorithm>
#include <iterator>

#ifndef ARK_LOADER_VERSION
#define ARK_LOADER_VERSION "3.1.1-beta"
#endif

namespace ark::runtime {

using lua_bind::get_host;
using lua_bind::caller_mod_id;

int lua_ark_log(lua_State* L) {
    auto* host = get_host(L);
    if (!host) return 0;
    ArkLogLevel lvl = ARK_LOG_INFO;
    const char* msg = nullptr;
    if (lua_gettop(L) >= 2 && lua_isstring(L, 1)) {
        std::string_view lstr = lua_tostring(L, 1);
        if (lstr == "debug") lvl = ARK_LOG_DEBUG;
        else if (lstr == "warn") lvl = ARK_LOG_WARN;
        else if (lstr == "error") lvl = ARK_LOG_ERROR;
        msg = luaL_checkstring(L, 2);
    } else {
        msg = luaL_checkstring(L, 1);
    }
    host->log(lvl, std::string("[") + caller_mod_id(L) + "] " + (msg ? msg : ""));
    return 0;
}

static const char* sandbox_mode_name(const LuaScriptHost* host) {
    return host && host->sandbox_mode() == ARK_SANDBOX_OFFLINE ? "offline" : "standard";
}

static const char* loader_version_name(const LuaScriptHost* host) {
    return host && !host->loader_version().empty() ? host->loader_version().c_str() : ARK_LOADER_VERSION;
}

#include "generated/idl_lua_bind_root.generated.hpp"

namespace lua_bind {

void register_root(ILuaBindingRegistrar& reg) {
    idl_register_root(reg);
    reg.register_custom_namespace_hook("root_constants", [](lua_State* L_, int ark_idx) {
        // Binary-verified judgement & early/late enum constants (UILayer::showJudge 0x7c5ee8..0x7c6180)
        lua_pushinteger(L_, 0); lua_setfield(L_, ark_idx, "JUDGE_MAX_PURE");
        lua_pushinteger(L_, 1); lua_setfield(L_, ark_idx, "JUDGE_PURE");
        lua_pushinteger(L_, 2); lua_setfield(L_, ark_idx, "JUDGE_FAR");
        lua_pushinteger(L_, 3); lua_setfield(L_, ark_idx, "JUDGE_LOST");
        lua_pushinteger(L_, 0); lua_setfield(L_, ark_idx, "EARLY_LATE_NONE");
        lua_pushinteger(L_, 1); lua_setfield(L_, ark_idx, "EARLY_LATE_EARLY");
        lua_pushinteger(L_, 2); lua_setfield(L_, ark_idx, "EARLY_LATE_LATE");
        lua_pushinteger(L_, static_cast<lua_Integer>(ARK_CAP_LOCAL_IPC));     lua_setfield(L_, ark_idx, "CAP_LOCAL_IPC");
        lua_pushinteger(L_, static_cast<lua_Integer>(ARK_CAP_AUDIO_CONTROL)); lua_setfield(L_, ark_idx, "CAP_AUDIO_CONTROL");
        lua_pushinteger(L_, static_cast<lua_Integer>(ARK_CAP_SONG_SELECT));   lua_setfield(L_, ark_idx, "CAP_SONG_SELECT");
        lua_pushinteger(L_, static_cast<lua_Integer>(ARK_CAP_NET_ROUTE));        lua_setfield(L_, ark_idx, "CAP_NET_ROUTE");
        lua_pushinteger(L_, static_cast<lua_Integer>(ARK_CAP_NATIVE_HOOK));      lua_setfield(L_, ark_idx, "CAP_NATIVE_HOOK");
        lua_pushinteger(L_, static_cast<lua_Integer>(ARK_CAP_PLATFORM_UI));      lua_setfield(L_, ark_idx, "CAP_PLATFORM_UI");
        lua_pushinteger(L_, static_cast<lua_Integer>(ARK_CAP_FILE_IMPORT));      lua_setfield(L_, ark_idx, "CAP_FILE_IMPORT");
        lua_pushinteger(L_, static_cast<lua_Integer>(ARK_CAP_TIMELINE_CONTROL)); lua_setfield(L_, ark_idx, "CAP_TIMELINE_CONTROL");
        lua_pushinteger(L_, static_cast<lua_Integer>(ARK_CAP_COMMUNITY_SERVER)); lua_setfield(L_, ark_idx, "CAP_COMMUNITY_SERVER");
        lua_pushinteger(L_, static_cast<lua_Integer>(ARK_CAP_ENGINE_REFLECT));   lua_setfield(L_, ark_idx, "CAP_ENGINE_REFLECT");
    });
}

void register_events(ILuaBindingRegistrar& reg) {
    idl_register_events(reg);
    reg.register_custom_namespace_hook("events", [](lua_State* L, int ark_idx) {
        lua_getfield(L, ark_idx, "events");
        lua_pushinteger(L, ARK_EVENT_PROPAGATE); lua_setfield(L, -2, "PROPAGATE");
        lua_pushinteger(L, ARK_EVENT_STOP); lua_setfield(L, -2, "STOP");
        lua_pushinteger(L, ARK_EVENT_CANCEL_DEFAULT); lua_setfield(L, -2, "CANCEL_DEFAULT");
        lua_pop(L, 1);
    });
}

std::string_view scene_api_name(std::string_view native_name) {
    static constexpr std::string_view kPrimaryScenes[] = {
        "Start", "MainMenu", "PackSelect", "SongSelect", "GameScene",
        "Results", "StoryBrowser", "StoryPlay", "WorldMap", "CourseSelect"
    };
    struct SceneCompatAlias {
        std::string_view legacy;
        std::string_view canonical;
    };
    static constexpr SceneCompatAlias kSceneCompatAliases[] = {
        {"StartScene", "Start"},
        {"MainMenuScene", "MainMenu"},
        {"SongSelectScene", "SongSelect"},
        {"NormalGameResultScene", "Results"},
        {"CourseGameResultScene", "Results"},
        {"WorldGameResultScene", "Results"},
        {"StorySceneV2", "StoryBrowser"},
        {"VNScene", "StoryPlay"},
        {"MapScene", "WorldMap"},
        {"ChapterSelectScene", "WorldMap"},
        {"MapSelectScene", "WorldMap"},
        {"CourseSelectScene", "CourseSelect"},
    };
    for (const auto& alias : kSceneCompatAliases) {
        if (native_name == alias.legacy) return alias.canonical;
    }
    const auto match = std::find(std::begin(kPrimaryScenes), std::end(kPrimaryScenes), native_name);
    return match == std::end(kPrimaryScenes) ? std::string_view{} : *match;
}

} // namespace lua_bind

} // namespace ark::runtime
