#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

#include "ark_api.h"

namespace ark::runtime {

struct ReloadSummary {
    bool safe_mode = false;
    bool requires_restart = false;
    bool safe_mode_exit_scheduled = false;
    size_t discovered = 0;
    size_t loaded = 0;
    size_t quarantined = 0;
    ArkSandboxMode effective_sandbox = ARK_SANDBOX_STANDARD;
    bool busy = false; // A concurrent lifecycle operation prevented the reload.
};

struct PlatformSecurityStatus {
    std::string platform = "unknown";
    std::string native_abi;
    bool private_dcl_available = false;
    bool allow_unbundled_native_extensions = false;
    uint32_t staged_dcl_count = 0;
    bool ios_cs_debugged = false;
    uint32_t ios_cs_flags = 0;
    std::string ios_execution_mode = "standard";
    bool aot_static_bridge = false;
};

} // namespace ark::runtime
