#pragma once

#include <memory>
#include <string>

#include "ark/core/hal.hpp"
#include "ark/core/ios_debug_mode.hpp"
#include "ark/core/ios_static_bridge.hpp"

struct mach_header_64;

namespace ark::ios {

const struct mach_header_64* find_ios_main_executable(const char** out_name = nullptr) noexcept;
core::IosCodeSignProbeResult probe_ios_codesign_status() noexcept;
core::IosAdaptivePolicy evaluate_ios_adaptive_policy(
    const core::StaticBridgeTable* static_bridge,
    bool allow_adaptive_dynamic = true) noexcept;
std::shared_ptr<core::StaticBridgeTable> discover_ios_static_bridge();
std::unique_ptr<core::IBinaryImage> create_macho_binary_image(
    std::shared_ptr<core::StaticBridgeTable> static_bridge = nullptr);
std::unique_ptr<core::IHookBackend> create_ios_hook_backend(
    std::shared_ptr<core::StaticBridgeTable> static_bridge = nullptr);
std::unique_ptr<core::ILogger> create_ios_logger(const std::string& logs_dir);
std::unique_ptr<core::IStorageProvider> create_ios_storage(const std::string& base_dir);

} // namespace ark::ios
