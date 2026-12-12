#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "ark/core/event_result.hpp"
#include "host/generated/ark_events.generated.hpp"

struct lua_State;

namespace ark::runtime {

class LuaScriptHost;

/**
 * Cohesive IDL descriptor-driven Lua event dispatcher:
 *  - Owns copy-on-write (COW) per-slot subscriber snapshots with O(1) atomic liveness.
 *  - Owns domain-free erased payload pushers (`LuaEventPayloadPusher`) registered by
 *    domain Lua binding modules, keeping `script_host` completely free of domain types.
 */
class LuaEventDispatcher {
public:
    using PayloadPusher = std::function<void(lua_State*, const void* payload)>;
    using RawArgPusher = void (*)(lua_State*, void*);

    void subscribe_locked(idl::LuaEventSlot slot, int ref, std::string owner_mod_id,
                          int32_t priority = 0, core::EventFilter filter = {}, bool intercept = false);
    [[nodiscard]] size_t subscriber_count_locked(idl::LuaEventSlot slot) const noexcept;

    void set_payload_pusher_locked(idl::LuaEventSlot slot, PayloadPusher pusher);

    bool dispatch_slot(LuaScriptHost& host,
                       idl::LuaEventSlot slot,
                       RawArgPusher push_args,
                       void* push_ctx, const core::EventKeys& keys = {});

    bool dispatch_payload(LuaScriptHost& host,
                          idl::LuaEventSlot slot,
                          const void* payload, const core::EventKeys& keys = {});

    void prune_mod_locked(lua_State* L, std::string_view mod_id);
    void clear_all_locked();

private:
    struct LuaEventEntry {
        int ref = 0;
        std::string owner_mod_id;
        int32_t priority = 0;
        core::EventFilter filter;
        bool intercept = false;
        bool filtered = false;
        bool result_requested = false;
        std::atomic<bool> alive{true};
    };

    using LuaEventList = std::vector<std::shared_ptr<LuaEventEntry>>;

    struct LuaEventChannel {
        std::shared_ptr<const LuaEventList> snapshot;
    };

    std::array<LuaEventChannel, idl::kLuaEventSlotCount> event_channels_{};
    std::array<PayloadPusher, idl::kLuaEventSlotCount> payload_pushers_{};
};

} // namespace ark::runtime
