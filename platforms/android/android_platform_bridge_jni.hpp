#pragma once

#include <jni.h>

#include <string>

#include "ark/core/vfs.hpp"

namespace ark::core {
class ILogger;
} // namespace ark::core

namespace ark::runtime {
class PlatformBridgeService;
} // namespace ark::runtime

namespace ark::android {

void try_bind_platform_bridge_jni(JavaVM* vm,
                                  runtime::PlatformBridgeService& bridge,
                                  std::string staging_root,
                                  core::ILogger* logger);
void init_platform_bridge_activity(JavaVM* vm);
core::VfsApkAssetLister make_android_apk_asset_lister(JavaVM* vm);
void set_android_static_bridge_active(bool active) noexcept;
[[nodiscard]] bool is_android_static_bridge_active() noexcept;

} // namespace ark::android
