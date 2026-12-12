#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "ark_api.h"

namespace ark::runtime {

/**
 * Per-mod runtime resource accounting metrics collected at host callback boundaries.
 */
struct ModResourceMetrics {
    static constexpr uint64_t kFrameBudgetWarnUs = 2000ull; // 2.0 ms single-mod alert threshold (120Hz = 8.33 ms/frame)

    std::string mod_id;
    uint64_t callback_count = 0;
    uint64_t frame_callback_count = 0;
    uint64_t error_count = 0;
    uint64_t total_time_us = 0;
    uint64_t max_call_time_us = 0;
    uint64_t total_frame_time_us = 0;
    uint64_t max_frame_time_us = 0;
    uint64_t last_frame_time_us = 0;
    uint64_t frame_budget_overruns = 0;
    double last_frame_time_ms = 0.0;
    double avg_frame_time_ms = 0.0;
    uint64_t total_alloc_bytes = 0;
    int64_t net_alloc_bytes = 0;
    std::string last_phase;
};

/**
 * Abstract Script Runtime Contract.
 *
 * Breaks the former `HotReloadManager <-> LuaScriptHost` bidirectional cycle:
 *  - `mod_discovery/` (`HotReloadManager`) depends ONLY on `IScriptEngine` and `ModuleRegistry`,
 *    never including `script_host/lua_script_host.hpp`.
 *  - `LuaScriptHost` (`script_host/`) implements `IScriptEngine`.
 */
class IScriptEngine {
public:
    virtual ~IScriptEngine() = default;

    virtual void set_sandbox_mode(ArkSandboxMode mode) = 0;
    virtual void set_mod_capabilities(std::string_view mod_id, uint32_t capabilities) = 0;
    /* ADR-004: Propagates full extensible string capability IDs alongside 32-bit compatibility mask. */
    virtual void set_mod_capability_ids(std::string_view mod_id,
                                        const std::vector<std::string>& capability_ids) {
        (void)mod_id;
        (void)capability_ids;
    }
    /* (ADR-003): Controls whether a mod may invoke stability=experimental Lua APIs. */
    virtual void set_mod_experimental_apis(std::string_view mod_id, bool allowed) {
        (void)mod_id;
        (void)allowed;
    }
    virtual void reset_vm() = 0;
    virtual void set_mod_memory_limit(std::string_view, uint32_t) {}
    virtual void remove_callbacks_for_mod(std::string_view mod_id) = 0;
    virtual void collect_garbage() {}
    [[nodiscard]] virtual size_t vm_memory_bytes() const { return 0; }
    [[nodiscard]] virtual std::vector<ModResourceMetrics> list_mod_metrics() const { return {}; }
    [[nodiscard]] virtual std::optional<ModResourceMetrics> mod_metrics(std::string_view mod_id) const {
        (void)mod_id;
        return std::nullopt;
    }
    virtual bool reset_mod_metrics(std::string_view mod_id = {}) {
        (void)mod_id;
        return false;
    }
    virtual bool execute_file(std::string_view mod_id,
                              int32_t priority,
                              std::string_view file_path,
                              std::string* out_error = nullptr) = 0;
};

} // namespace ark::runtime
