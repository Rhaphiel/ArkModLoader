#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "ark_api.h"

namespace ark::runtime {

/**
 * Deterministic TypedEventBus priority bands for converged single-backbone dispatch.
 * Higher priority executes first; equal priority preserves subscription order.
 */
namespace event_priority {

/* FrameTickEvent: modules (topological) -> Lua projection -> C-ABI native projection */
inline constexpr int32_t kFrameModule = 100;
inline constexpr int32_t kFrameLuaProjection = 0;
inline constexpr int32_t kFrameCAbiProjection = -100;

/* SceneInitEvent: modules (topological) -> C-ABI and Lua projections */
inline constexpr int32_t kSceneInitModule = 0;
inline constexpr int32_t kSceneInitCAbiProjection = -100;
inline constexpr int32_t kSceneInitLuaProjection = -200;

/* SceneEnterEvent: modules (topological) -> C-ABI projection (attaches state before Lua) */
inline constexpr int32_t kSceneEnterModule = 0;
inline constexpr int32_t kSceneEnterCAbiProjection = -100;

/* PostSceneEnterEvent: modules (topological) -> Lua on_scene_enter projection */
inline constexpr int32_t kPostSceneEnterModule = 0;
inline constexpr int32_t kPostSceneEnterLuaProjection = -200;

/* SceneExitPreEvent: modules -> Lua on_scene_exit projection */
inline constexpr int32_t kSceneExitPreModule = 0;
inline constexpr int32_t kSceneExitPreLuaProjection = -200;

/* SceneExitEvent: C-ABI projection (notifies native mods & retires ArkSceneHandle) -> modules */
inline constexpr int32_t kSceneExitCAbiProjection = 100;
inline constexpr int32_t kSceneExitModule = 0;

/* SandboxChangedEvent: runtime modules (topological) -> host Lua/core propagation */
inline constexpr int32_t kSandboxModule = 0;
inline constexpr int32_t kSandboxHostPropagation = -100;

} // namespace event_priority

/**
 * Core domain-neutral runtime lifecycle events carried over `TypedEventBus`.
 * Replaces the former broadcast virtual methods on `IRuntimeModule`.
 */
struct SandboxChangedEvent {
    ArkSandboxMode mode = ARK_SANDBOX_STANDARD;
};

struct NetworkModeChangedEvent {
    ArkNetworkMode mode = ARK_NET_MODE_OFFICIAL;
};

struct ServerEnvironmentChangedEvent {
    bool is_official = true;
    ArkNetworkMode network_mode = ARK_NET_MODE_OFFICIAL;
    std::string connected_url;
};

struct ModHighRiskEditEvent {
    std::string mod_id;
    std::string reason;
};

struct ModUnloadEvent {
    std::string_view mod_id;
};

struct CatalogChangedEvent {
    uint64_t revision = 0;
    std::vector<std::string> song_ids;
    std::vector<std::string> pack_ids;
    bool metadata = false;
    bool covers = false;
    bool assets = false;
    bool song_select = false;
};

} // namespace ark::runtime
