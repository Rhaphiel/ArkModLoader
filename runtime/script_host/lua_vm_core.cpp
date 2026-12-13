#include "script_host/lua_vm_core.hpp"

#include "ark/core/trace_marker.hpp"

#include "script_host/bindings/lua_bind_common.hpp"
#include "script_host/lua_script_host.hpp"

#include <algorithm>
#include <cstdlib>

extern "C" {
#include "lauxlib.h"
#include "lua.h"
#include "lualib.h"
}

namespace ark::runtime {

namespace {

int kHostRegistryKey = 0;
constexpr int kMaxInstructionsPerCall = 500000;
constexpr int kWatchdogStep = 2000;
constexpr char kWatchdogError[] = "ArkModLoader watchdog: script exceeded instruction budget";

LuaVmCore& vm_for(lua_State* L) noexcept {
    return **static_cast<LuaVmCore**>(lua_getextraspace(L));
}

void lua_debug_and_watchdog_hook(lua_State* L, lua_Debug* ar) {
    if (ar->event == LUA_HOOKCOUNT) {
        if (!vm_for(L).consume_watchdog_budget(kWatchdogStep)) luaL_error(L, "%s", kWatchdogError);
    } else if (ar->event == LUA_HOOKLINE) {
        if (auto* host = lua_bind::get_host(L)) host->handle_debug_line_hook(L, ar);
    }
}

int checked_results(lua_State* L, int, lua_KContext) {
    if (vm_for(L).watchdog_tripped()) return luaL_error(L, "%s", kWatchdogError);
    return lua_gettop(L);
}

int forward_checked(lua_State* L) {
    const int argc = lua_gettop(L);
    lua_pushvalue(L, lua_upvalueindex(1));
    lua_insert(L, 1);
    lua_callk(L, argc, LUA_MULTRET, 0, &checked_results);
    return checked_results(L, LUA_OK, 0);
}

int protected_error_handler(lua_State* L) {
    // Lua may call an error handler before restoring the interrupted hook state.
    if (vm_for(L).watchdog_tripped()) return 1;
    return forward_checked(L);
}

int checked_xpcall(lua_State* L) {
    luaL_checktype(L, 2, LUA_TFUNCTION);
    lua_pushvalue(L, 2);
    lua_pushcclosure(L, &protected_error_handler, 1);
    lua_replace(L, 2);
    return forward_checked(L);
}

int charge_coroutine(lua_State* L) {
    if (!vm_for(L).consume_watchdog_budget(kWatchdogStep)) return luaL_error(L, "%s", kWatchdogError);
    return forward_checked(L);
}

int wrap_coroutine(lua_State* L) {
    if (charge_coroutine(L) != 1) return luaL_error(L, "coroutine.wrap failed");
    lua_pushcclosure(L, &charge_coroutine, 1);
    return 1;
}

int query_gc(lua_State* L) {
    if (std::string_view(luaL_optstring(L, 1, "collect")) != "count") {
        lua_pushnil(L);
        lua_pushliteral(L, "collectgarbage control disabled in sandbox");
        return 2;
    }
    const int kib = lua_gc(L, LUA_GCCOUNT);
    const int extra = lua_gc(L, LUA_GCCOUNTB);
    lua_pushnumber(L, static_cast<lua_Number>(kib) + static_cast<lua_Number>(extra) / 1024);
    return 1;
}

int bounded_pattern_call(lua_State* L) {
    size_t input_size = 0;
    size_t pattern_size = 0;
    luaL_checklstring(L, 1, &input_size);
    const char* pattern = luaL_checklstring(L, 2, &pattern_size);
    const auto work_factors = std::string_view(pattern, pattern_size);
    size_t complexity = 0;
    for (const char c : work_factors) {
        if (c == '*' || c == '+' || c == '-' || c == '?') ++complexity;
    }
    if (complexity > 32 || (complexity != 0 && input_size > 4'000'000 / complexity)) {
        return luaL_error(L, "pattern exceeds sandbox complexity limit");
    }
    const size_t work = (complexity == 0)
        ? std::min<size_t>(kMaxInstructionsPerCall, 16u + input_size / 32u + pattern_size)
        : std::min<size_t>(kMaxInstructionsPerCall, 64u + (input_size / 16u + pattern_size) * (1u + complexity));
    if (!vm_for(L).consume_watchdog_budget(static_cast<int>(work))) return luaL_error(L, "%s", kWatchdogError);
    return forward_checked(L);
}

void wrap_field(lua_State* L, const char* name, lua_CFunction wrapper) {
    lua_getfield(L, -1, name);
    lua_pushcclosure(L, wrapper, 1);
    lua_setfield(L, -2, name);
}

void push_shallow_table_copy(lua_State* L, int src_idx) {
    const int src = lua_absindex(L, src_idx);
    lua_newtable(L);
    const int dst = lua_gettop(L);
    lua_pushnil(L);
    while (lua_next(L, src) != 0) {
        lua_pushvalue(L, -2);
        lua_insert(L, -2);
        lua_rawset(L, dst);
    }
}

} // namespace

namespace lua_bind {

LuaScriptHost* get_host(lua_State* L) {
    lua_rawgetp(L, LUA_REGISTRYINDEX, &kHostRegistryKey);
    auto* host = static_cast<LuaScriptHost*>(lua_touserdata(L, -1));
    lua_pop(L, 1);
    return host;
}

} // namespace lua_bind

LuaVmCore::LuaVmCore(size_t max_memory_bytes, std::shared_ptr<MemoryBudget> budget) {
    alloc_state_.limit_bytes.store(max_memory_bytes, std::memory_order_relaxed);
    alloc_state_.budget = std::move(budget);
}

LuaVmCore::~LuaVmCore() {
    std::lock_guard lock(mutex_);
    close_vm_locked();
}

void* LuaVmCore::bounded_alloc(void* ud, void* ptr, size_t osize, size_t nsize) {
    auto* st = static_cast<AllocatorState*>(ud);
    const size_t old_bytes = ptr ? osize : 0;

    if (nsize == 0) {
        if (ptr) {
            std::free(ptr);
            const size_t prev = st->used_bytes.fetch_sub(old_bytes, std::memory_order_relaxed);
            if (prev < old_bytes) st->used_bytes.store(0, std::memory_order_relaxed);
            st->total_freed_bytes.fetch_add(old_bytes, std::memory_order_relaxed);
            if (st->budget) st->budget->used.fetch_sub(old_bytes, std::memory_order_relaxed);
        }
        return nullptr;
    }

    const size_t limit = st->limit_bytes.load(std::memory_order_relaxed);
    const size_t growth = nsize > old_bytes ? nsize - old_bytes : 0;
    if (growth) {
        const size_t cur = st->used_bytes.load(std::memory_order_relaxed);
        if (limit > 0 && (growth > limit || cur > limit - growth)) {
            return nullptr;
        }
        if (auto& budget = st->budget) {
            const size_t group_limit = budget->limit.load(std::memory_order_relaxed);
            size_t group_used = budget->used.load(std::memory_order_relaxed);
            do {
                if (group_limit > 0 && (growth > group_limit || group_used > group_limit - growth)) return nullptr;
            } while (!budget->used.compare_exchange_weak(group_used, group_used + growth, std::memory_order_relaxed));
        }
    }

    void* next = std::realloc(ptr, nsize);
    if (!next) {
        if (st->budget && growth) st->budget->used.fetch_sub(growth, std::memory_order_relaxed);
        return nullptr;
    }

    if (nsize >= old_bytes) {
        const size_t delta = nsize - old_bytes;
        const size_t after = st->used_bytes.fetch_add(delta, std::memory_order_relaxed) + delta;
        st->total_alloc_bytes.fetch_add(delta, std::memory_order_relaxed);
        size_t peak = st->peak_bytes.load(std::memory_order_relaxed);
        while (after > peak && !st->peak_bytes.compare_exchange_weak(peak, after, std::memory_order_relaxed)) {}
        if (auto& budget = st->budget) {
            const size_t group_after = budget->used.load(std::memory_order_relaxed);
            size_t group_peak = budget->peak.load(std::memory_order_relaxed);
            while (group_after > group_peak &&
                   !budget->peak.compare_exchange_weak(group_peak, group_after, std::memory_order_relaxed)) {}
        }
    } else {
        const size_t delta = old_bytes - nsize;
        const size_t prev = st->used_bytes.fetch_sub(delta, std::memory_order_relaxed);
        if (prev < delta) st->used_bytes.store(0, std::memory_order_relaxed);
        st->total_freed_bytes.fetch_add(delta, std::memory_order_relaxed);
        if (st->budget) st->budget->used.fetch_sub(delta, std::memory_order_relaxed);
    }
    return next;
}

lua_State* LuaVmCore::open_vm_locked(LuaScriptHost* host_ptr,
                                     const char* const* locked_meta_names,
                                     size_t locked_meta_count,
                                     LuaCFunction mod_identity_gc) {
    alloc_state_.used_bytes.store(0, std::memory_order_relaxed);
    alloc_state_.peak_bytes.store(0, std::memory_order_relaxed);
    alloc_state_.total_alloc_bytes.store(0, std::memory_order_relaxed);
    alloc_state_.total_freed_bytes.store(0, std::memory_order_relaxed);

    L_ = lua_newstate(&LuaVmCore::bounded_alloc, &alloc_state_);
    if (!L_) return nullptr;
    *static_cast<LuaVmCore**>(lua_getextraspace(L_)) = this;
    vm_token_ = std::make_shared<LuaVmToken>();

    struct VmSettings {
        LuaScriptHost* host_ptr;
        const char* const* locked_meta_names;
        size_t locked_meta_count;
        LuaCFunction mod_identity_gc;
    } init{host_ptr, locked_meta_names, locked_meta_count, mod_identity_gc};
    lua_pushcfunction(L_, ([](lua_State* L) {
        const auto& settings = *static_cast<const VmSettings*>(lua_touserdata(L, 1));
        static constexpr luaL_Reg kSafeLibs[] = {
            {LUA_GNAME, luaopen_base},
            {LUA_COLIBNAME, luaopen_coroutine},
            {LUA_TABLIBNAME, luaopen_table},
            {LUA_STRLIBNAME, luaopen_string},
            {LUA_MATHLIBNAME, luaopen_math},
            {LUA_UTF8LIBNAME, luaopen_utf8},
        };
        for (const auto& lib : kSafeLibs) {
            luaL_requiref(L, lib.name, lib.func, 1);
            lua_pop(L, 1);
        }

        for (const char* blocked : {"dofile", "loadfile", "load"}) {
            lua_pushnil(L);
            lua_setglobal(L, blocked);
        }

        lua_pushglobaltable(L);
        wrap_field(L, "pcall", &forward_checked);
        wrap_field(L, "xpcall", &checked_xpcall);
        lua_pop(L, 1);
        lua_pushcfunction(L, &query_gc);
        lua_setglobal(L, "collectgarbage");

        lua_getglobal(L, LUA_COLIBNAME);
        for (const char* name : {"create", "resume", "close"}) wrap_field(L, name, &charge_coroutine);
        wrap_field(L, "wrap", &wrap_coroutine);
        lua_pop(L, 1);

        lua_getglobal(L, LUA_STRLIBNAME);
        for (const char* name : {"find", "match", "gsub", "gmatch"}) wrap_field(L, name, &bounded_pattern_call);
        lua_pop(L, 1);

        if (luaL_newmetatable(L, lua_bind::kModIdentityMetaName)) {
            if (settings.mod_identity_gc) {
                lua_pushcfunction(L, settings.mod_identity_gc);
                lua_setfield(L, -2, "__gc");
            }
            lua_pushstring(L, lua_bind::kLockedMetaTag);
            lua_setfield(L, -2, "__metatable");
        }
        lua_pop(L, 1);

        for (size_t i = 0; i < settings.locked_meta_count; ++i) {
            const char* meta_name = settings.locked_meta_names ? settings.locked_meta_names[i] : nullptr;
            if (!meta_name || !meta_name[0]) continue;
            if (luaL_newmetatable(L, meta_name)) {
                lua_pushstring(L, lua_bind::kLockedMetaTag);
                lua_setfield(L, -2, "__metatable");
            }
            lua_pop(L, 1);
        }

        // Lock the shared string metatable so no mod can tamper with string methods globally.
        lua_pushliteral(L, "");
        if (lua_getmetatable(L, -1)) {
            lua_getfield(L, -1, "__index");
            if (lua_istable(L, -1)) {
                push_shallow_table_copy(L, -1);
                lua_setfield(L, -3, "__index");
            }
            lua_pop(L, 1);
            lua_pushstring(L, lua_bind::kLockedMetaTag);
            lua_setfield(L, -2, "__metatable");
            lua_pop(L, 1);
        }
        lua_pop(L, 1);

        lua_pushlightuserdata(L, settings.host_ptr);
        lua_rawsetp(L, LUA_REGISTRYINDEX, &kHostRegistryKey);
        return 0;
    }));
    lua_pushlightuserdata(L_, &init);
    if (lua_pcall(L_, 1, 0, 0) != LUA_OK) close_vm_locked();
    return L_;
}

void LuaVmCore::close_vm_locked() {
    clear_metrics_and_stack_locked();
    vm_token_.reset();
    if (L_) {
        lua_close(L_);
        L_ = nullptr;
    }
}

void LuaVmToken::retire(int ref) noexcept {
    if (ref < 0) return;
    std::lock_guard lock(mutex_);
    try {
        retired_.push_back(ref);
        has_retired_.store(true, std::memory_order_release);
    } catch (const std::bad_alloc&) {
        // Retain the reference until lua_close rather than throw from a destructor.
    }
}

void LuaVmToken::drain_locked(lua_State* L) {
    if (!has_retired_.load(std::memory_order_acquire)) return;
    std::vector<int> refs;
    {
        std::lock_guard lock(mutex_);
        refs.swap(retired_);
        has_retired_.store(false, std::memory_order_release);
    }
    for (int ref : refs) luaL_unref(L, LUA_REGISTRYINDEX, ref);
}

void LuaVmCore::collect_garbage() {
    std::lock_guard lock(mutex_);
    if (L_) {
        vm_token_->drain_locked(L_);
        lua_gc(L_, LUA_GCCOLLECT, 0);
    }
}

void LuaVmCore::arm_watchdog_locked(bool debug_active) {
    if (!L_) return;
    if (exec_stack_.size() > 1) return;
    watchdog_remaining_ = kMaxInstructionsPerCall;
    watchdog_tripped_ = false;
    const int mask = debug_active ? LUA_MASKLINE | LUA_MASKCOUNT : LUA_MASKCOUNT;
    lua_sethook(L_, &lua_debug_and_watchdog_hook, mask, kWatchdogStep);
}

bool LuaVmCore::consume_watchdog_budget(int step) noexcept {
    if (!watchdog_tripped_) {
        watchdog_remaining_ -= step;
        watchdog_tripped_ = watchdog_remaining_ <= 0;
    }
    return !watchdog_tripped_;
}

void LuaVmCore::set_memory_limit_bytes(size_t max_bytes) noexcept {
    alloc_state_.limit_bytes.store(max_bytes, std::memory_order_relaxed);
}

size_t LuaVmCore::memory_bytes() const noexcept {
    return alloc_state_.used_bytes.load(std::memory_order_relaxed);
}

size_t LuaVmCore::peak_memory_bytes() const noexcept {
    return alloc_state_.peak_bytes.load(std::memory_order_relaxed);
}

void LuaVmCore::begin_mod_execution_locked(std::string_view mod_id,
                                           std::string_view phase,
                                           bool is_frame) noexcept {
    try {
        const auto now = std::chrono::steady_clock::now();
        const uint64_t alloc_now = alloc_state_.total_alloc_bytes.load(std::memory_order_relaxed);
        const uint64_t freed_now = alloc_state_.total_freed_bytes.load(std::memory_order_relaxed);

        if (!exec_stack_.empty()) {
            auto& parent = exec_stack_.back();
            const auto dt_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(now - parent.seg_start).count();
            if (dt_ns > 0) parent.acc_ns += static_cast<uint64_t>(dt_ns);
            if (alloc_now >= parent.seg_alloc) parent.acc_alloc += (alloc_now - parent.seg_alloc);
            if (freed_now >= parent.seg_freed) parent.acc_freed += (freed_now - parent.seg_freed);
        }

        ActiveExecFrame frame;
        frame.mod_id = std::string(mod_id);
        frame.phase = std::string(phase);
        frame.is_frame = is_frame;
        frame.seg_start = now;
        frame.seg_alloc = alloc_now;
        frame.seg_freed = freed_now;
        exec_stack_.push_back(std::move(frame));
    } catch (...) {
    }
}

void LuaVmCore::end_mod_execution_locked(bool had_error) noexcept {
    try {
        if (exec_stack_.empty()) return;
        const auto now = std::chrono::steady_clock::now();
        const uint64_t alloc_now = alloc_state_.total_alloc_bytes.load(std::memory_order_relaxed);
        const uint64_t freed_now = alloc_state_.total_freed_bytes.load(std::memory_order_relaxed);

        ActiveExecFrame frame = std::move(exec_stack_.back());
        exec_stack_.pop_back();

        const auto dt_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(now - frame.seg_start).count();
        if (dt_ns > 0) frame.acc_ns += static_cast<uint64_t>(dt_ns);
        if (alloc_now >= frame.seg_alloc) frame.acc_alloc += (alloc_now - frame.seg_alloc);
        if (freed_now >= frame.seg_freed) frame.acc_freed += (freed_now - frame.seg_freed);

        const uint64_t elapsed_us = frame.acc_ns / 1000ull;
        auto& m = mod_metrics_[frame.mod_id];
        if (m.mod_id.empty()) m.mod_id = frame.mod_id;
        ++m.callback_count;
        if (had_error) ++m.error_count;
        m.total_time_us += elapsed_us;
        if (elapsed_us > m.max_call_time_us) m.max_call_time_us = elapsed_us;
        m.total_alloc_bytes += frame.acc_alloc;
        m.net_alloc_bytes += static_cast<int64_t>(frame.acc_alloc) - static_cast<int64_t>(frame.acc_freed);
        m.last_phase = frame.phase;
        if (frame.is_frame) {
            ++m.frame_callback_count;
            m.total_frame_time_us += elapsed_us;
            m.last_frame_time_us = elapsed_us;
            if (elapsed_us > m.max_frame_time_us) m.max_frame_time_us = elapsed_us;
            const double frame_ms = static_cast<double>(frame.acc_ns) / 1000000.0;
            m.last_frame_time_ms = frame_ms;
            m.avg_frame_time_ms = (m.frame_callback_count == 1)
                                      ? frame_ms
                                      : (m.avg_frame_time_ms * 0.85 + frame_ms * 0.15);
            if (elapsed_us > ModResourceMetrics::kFrameBudgetWarnUs) {
                ++m.frame_budget_overruns;
                if (core::TraceMarker::is_enabled()) {
                    core::ScopedTraceSection overrun_trace("ark.perf.frame_budget_overrun", frame.mod_id);
                }
            }
        }

        if (!exec_stack_.empty()) {
            auto& parent = exec_stack_.back();
            parent.seg_start = now;
            parent.seg_alloc = alloc_now;
            parent.seg_freed = freed_now;
        }
    } catch (...) {
    }
}

std::string LuaVmCore::current_exec_mod_id_locked() const {
    return exec_stack_.empty() ? std::string{} : exec_stack_.back().mod_id;
}

std::vector<ModResourceMetrics> LuaVmCore::list_mod_metrics() const {
    std::lock_guard lock(mutex_);
    std::vector<ModResourceMetrics> out;
    out.reserve(mod_metrics_.size());
    for (const auto& [_, m] : mod_metrics_) {
        out.push_back(m);
    }
    std::sort(out.begin(), out.end(), [](const ModResourceMetrics& a, const ModResourceMetrics& b) {
        if (a.total_time_us != b.total_time_us) return a.total_time_us > b.total_time_us;
        return a.mod_id < b.mod_id;
    });
    return out;
}

std::optional<ModResourceMetrics> LuaVmCore::mod_metrics(std::string_view mod_id) const {
    std::lock_guard lock(mutex_);
    const auto it = mod_metrics_.find(std::string(mod_id));
    if (it == mod_metrics_.end()) return std::nullopt;
    return it->second;
}

bool LuaVmCore::reset_mod_metrics(std::string_view mod_id) {
    std::lock_guard lock(mutex_);
    if (mod_id.empty()) {
        mod_metrics_.clear();
        return true;
    }
    return mod_metrics_.erase(std::string(mod_id)) > 0;
}

void LuaVmCore::erase_mod_metrics_locked(std::string_view mod_id) {
    mod_metrics_.erase(std::string(mod_id));
}

void LuaVmCore::clear_metrics_and_stack_locked() {
    mod_metrics_.clear();
    exec_stack_.clear();
}

} // namespace ark::runtime
