#include "script_host/lua_event_dispatcher.hpp"

#include "script_host/lua_script_host.hpp"

#include <algorithm>

extern "C" {
#include "lauxlib.h"
#include "lua.h"
}

namespace ark::runtime {

void LuaEventDispatcher::subscribe_locked(idl::LuaEventSlot slot, int ref, std::string owner_mod_id,
                                          int32_t priority, core::EventFilter filter, bool intercept) {
    const size_t idx = static_cast<size_t>(slot);
    if (idx >= event_channels_.size()) return;
    auto& ch = event_channels_[idx];
    auto next = ch.snapshot ? std::make_shared<LuaEventList>(*ch.snapshot)
                            : std::make_shared<LuaEventList>();
    auto entry = std::make_shared<LuaEventEntry>();
    entry->ref = ref;
    entry->owner_mod_id = std::move(owner_mod_id);
    entry->priority = priority;
    entry->filter = std::move(filter);
    entry->intercept = intercept;
    entry->filtered = !entry->filter.empty();
    entry->result_requested = intercept || idl::lua_event_descriptor(slot).returns_veto_bool;
    const auto pos = std::upper_bound(next->begin(), next->end(), priority,
                                     [](int32_t p, const auto& e) { return p > e->priority; });
    next->insert(pos, std::move(entry));
    ch.snapshot = std::move(next);
}

size_t LuaEventDispatcher::subscriber_count_locked(idl::LuaEventSlot slot) const noexcept {
    const size_t idx = static_cast<size_t>(slot);
    if (idx >= event_channels_.size()) return 0u;
    return event_channels_[idx].snapshot ? event_channels_[idx].snapshot->size() : 0u;
}

void LuaEventDispatcher::set_payload_pusher_locked(idl::LuaEventSlot slot, PayloadPusher pusher) {
    const size_t idx = static_cast<size_t>(slot);
    if (idx >= payload_pushers_.size()) return;
    payload_pushers_[idx] = std::move(pusher);
}

bool LuaEventDispatcher::dispatch_slot(LuaScriptHost& host,
                                       idl::LuaEventSlot slot,
                                       RawArgPusher push_args,
                                       void* push_ctx, const core::EventKeys& keys) {
    const size_t idx = static_cast<size_t>(slot);
    if (idx >= event_channels_.size()) return true;
    const auto& desc = idl::lua_event_descriptor(slot);

    std::vector<std::pair<std::string, std::string>> errors;
    LuaScriptHost::ModErrorCallback err_cb;
    core::EventDelivery delivery;
    {
        std::lock_guard lock(host.vm_mutex());
        const auto snap = event_channels_[idx].snapshot;
        if (!snap || snap->empty()) return true;
        err_cb = host.error_callback();
        for (const auto& entry : *snap) {
            if (!entry->alive.load(std::memory_order_acquire)) continue;
            if (entry->filtered && !entry->filter.matches(keys)) continue;
            LuaScriptHost::ScopedVm selected(host, entry->owner_mod_id);
            lua_State* L = selected.state();
            if (!L || !lua_checkstack(L, 2)) continue;
            const int nresults = entry->result_requested ? 1 : 0;
            LuaScriptHost::ScopedModExecution exec(&host, entry->owner_mod_id, desc.phase_name, desc.is_frame);
            struct Call {
                int ref;
                RawArgPusher push;
                void* ctx;
                int arg_count;
                int result_count;
            } call{entry->ref, push_args, push_ctx, desc.arg_count, nresults};
            lua_pushcfunction(L, [](lua_State* state) {
                const auto& call = *static_cast<const Call*>(lua_touserdata(state, 1));
                lua_rawgeti(state, LUA_REGISTRYINDEX, call.ref);
                if (call.push) call.push(state, call.ctx);
                lua_call(state, call.arg_count, call.result_count);
                return call.result_count;
            });
            lua_pushlightuserdata(L, &call);
            host.reset_watchdog();
            if (lua_pcall(L, 1, nresults, 0) != LUA_OK) {
                exec.mark_error();
                const char* err = lua_tostring(L, -1);
                std::string emsg = err ? err : (std::string(desc.lua_name) + " error");
                host.log(ARK_LOG_ERROR,
                         std::string(desc.lua_name) + " callback error (" + entry->owner_mod_id + "): " + emsg);
                lua_pop(L, 1);
                errors.emplace_back(entry->owner_mod_id, std::move(emsg));
            } else if (nresults != 0) {
                ArkEventResult result = ARK_EVENT_PROPAGATE;
                if (lua_isboolean(L, -1) && !lua_toboolean(L, -1)) {
                    result = ARK_EVENT_CANCEL_DEFAULT;
                } else if (entry->intercept && lua_isinteger(L, -1)) {
                    const auto flags = lua_tointeger(L, -1);
                    if (flags >= 0 && flags <= ARK_EVENT_STOP_AND_CANCEL_DEFAULT) {
                        result = static_cast<ArkEventResult>(flags);
                    }
                }
                lua_pop(L, 1);
                if (!delivery.add(result)) break;
            }
        }
    }
    if (err_cb) {
        for (const auto& [mid, emsg] : errors) err_cb(mid, emsg, false);
    }
    return delivery.allows_default();
}

bool LuaEventDispatcher::dispatch_payload(LuaScriptHost& host,
                                          idl::LuaEventSlot slot,
                                          const void* payload, const core::EventKeys& keys) {
    struct PayloadCtx {
        LuaEventDispatcher* self;
        idl::LuaEventSlot slot;
        const void* payload;
    } ctx{this, slot, payload};

    return dispatch_slot(
        host,
        slot,
        [](lua_State* L, void* raw) {
            const auto* c = static_cast<const PayloadCtx*>(raw);
            const size_t idx = static_cast<size_t>(c->slot);
            if (idx < c->self->payload_pushers_.size() && c->self->payload_pushers_[idx]) {
                c->self->payload_pushers_[idx](L, c->payload);
                return;
            }
            // Safe domain-free fallbacks when domain Lua bindings were not registered
            const auto& desc = idl::lua_event_descriptor(c->slot);
            if (c->slot == idl::LuaEventSlot::FrameTick) {
                const float dt = c->payload ? *static_cast<const float*>(c->payload) : 0.0f;
                lua_pushnumber(L, static_cast<lua_Number>(dt));
                lua_createtable(L, 0, 2);
                lua_pushboolean(L, 0);
                lua_setfield(L, -2, "paused");
                lua_pushboolean(L, 0);
                lua_setfield(L, -2, "finished");
            } else if (c->slot == idl::LuaEventSlot::NoteJudged) {
                lua_pushinteger(L, 0);
                lua_pushinteger(L, 0);
                lua_newtable(L);
                lua_newtable(L);
            } else if (c->slot == idl::LuaEventSlot::SpecialSceneAction) {
                lua_pushliteral(L, "");
                lua_newtable(L);
            } else {
                for (int i = 0; i < desc.arg_count; ++i) {
                    lua_pushnil(L);
                }
            }
        },
        &ctx, keys);
}

void LuaEventDispatcher::prune_mod_locked(lua_State* L, std::string_view mod_id) {
    for (auto& ch : event_channels_) {
        if (!ch.snapshot || ch.snapshot->empty()) continue;
        bool removed = false;
        LuaEventList kept;
        kept.reserve(ch.snapshot->size());
        for (const auto& entry : *ch.snapshot) {
            if (entry->owner_mod_id == mod_id) {
                entry->alive.store(false, std::memory_order_release);
                if (L) luaL_unref(L, LUA_REGISTRYINDEX, entry->ref);
                removed = true;
            } else {
                kept.push_back(entry);
            }
        }
        if (removed) {
            ch.snapshot = kept.empty() ? nullptr : std::make_shared<LuaEventList>(std::move(kept));
        }
    }
}

void LuaEventDispatcher::clear_all_locked() {
    for (auto& ch : event_channels_) {
        if (ch.snapshot) {
            for (const auto& entry : *ch.snapshot) {
                entry->alive.store(false, std::memory_order_release);
            }
            ch.snapshot.reset();
        }
    }
}

} // namespace ark::runtime
