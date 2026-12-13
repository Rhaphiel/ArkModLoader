#pragma once

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "host/script_engine.hpp"

struct lua_State;

namespace ark::runtime {

class LuaScriptHost;

// One token per registry. Services may release a callback while holding their
// own mutex, so retiring a reference must never enter the VM or lock its host.
class LuaVmToken {
public:
    void retire(int ref) noexcept;
    void drain_locked(lua_State* L);

private:
    // VM selection runs on every frame. Only lock when a service retired a reference.
    std::atomic<bool> has_retired_{false};
    std::mutex mutex_;
    std::vector<int> retired_;
};

/**
 * Cohesive Lua 5.4 VM core:
 *  - Owns `lua_State*`, bounded OOM-guarded `lua_Alloc`, VM lifetime token, and VM mutex.
 *  - Installs safe standard libraries, locked metatables, instruction watchdog, and
 *    per-mod execution resource accounting (`ModResourceMetrics` + nested call stack).
 */
class LuaVmCore {
public:
    using LuaCFunction = int (*)(lua_State*);

    struct MemoryBudget {
        std::atomic<size_t> used{0};
        std::atomic<size_t> peak{0};
        std::atomic<size_t> limit{0};
    };

    explicit LuaVmCore(size_t max_memory_bytes, std::shared_ptr<MemoryBudget> budget = {});
    ~LuaVmCore();

    LuaVmCore(const LuaVmCore&) = delete;
    LuaVmCore& operator=(const LuaVmCore&) = delete;

    /* VM lifecycle (caller holds mutex() except during construction/destruction) */
    lua_State* open_vm_locked(LuaScriptHost* host_ptr,
                              const char* const* locked_meta_names,
                              size_t locked_meta_count,
                              LuaCFunction mod_identity_gc);
    void close_vm_locked();

    void collect_garbage();

    /* Watchdog hook control (caller holds mutex()) */
    void arm_watchdog_locked(bool debug_active);
    [[nodiscard]] bool consume_watchdog_budget(int step) noexcept;
    [[nodiscard]] bool watchdog_tripped() const noexcept { return watchdog_tripped_; }

    /* Allocator / memory limits */
    void set_memory_limit_bytes(size_t max_bytes) noexcept;
    [[nodiscard]] size_t memory_bytes() const noexcept;
    [[nodiscard]] size_t peak_memory_bytes() const noexcept;

    /* Per-mod resource accounting */
    void begin_mod_execution_locked(std::string_view mod_id,
                                    std::string_view phase,
                                    bool is_frame) noexcept;
    void end_mod_execution_locked(bool had_error) noexcept;
    [[nodiscard]] std::string current_exec_mod_id_locked() const;
    [[nodiscard]] std::vector<ModResourceMetrics> list_mod_metrics() const;
    [[nodiscard]] std::optional<ModResourceMetrics> mod_metrics(std::string_view mod_id) const;
    bool reset_mod_metrics(std::string_view mod_id = {});
    void erase_mod_metrics_locked(std::string_view mod_id);
    void clear_metrics_and_stack_locked();

    [[nodiscard]] std::recursive_mutex& mutex() const noexcept { return mutex_; }
    [[nodiscard]] lua_State* state() const noexcept { return L_; }
    [[nodiscard]] const std::shared_ptr<LuaVmToken>& token() const noexcept { return vm_token_; }

private:
    struct AllocatorState {
        std::atomic<size_t> used_bytes{0};
        std::atomic<size_t> peak_bytes{0};
        std::atomic<size_t> limit_bytes{64u * 1024u * 1024u};
        std::atomic<uint64_t> total_alloc_bytes{0};
        std::atomic<uint64_t> total_freed_bytes{0};
        std::shared_ptr<MemoryBudget> budget;
    };

    struct ActiveExecFrame {
        std::string mod_id;
        std::string phase;
        bool is_frame = false;
        std::chrono::steady_clock::time_point seg_start{};
        uint64_t seg_alloc = 0;
        uint64_t seg_freed = 0;
        uint64_t acc_ns = 0;
        uint64_t acc_alloc = 0;
        uint64_t acc_freed = 0;
    };

    static void* bounded_alloc(void* ud, void* ptr, size_t osize, size_t nsize);

    AllocatorState alloc_state_{};
    lua_State* L_ = nullptr;
    std::shared_ptr<LuaVmToken> vm_token_;
    mutable std::recursive_mutex mutex_;
    int watchdog_remaining_ = 0;
    bool watchdog_tripped_ = false;
    std::unordered_map<std::string, ModResourceMetrics> mod_metrics_;
    std::vector<ActiveExecFrame> exec_stack_;
};

} // namespace ark::runtime
