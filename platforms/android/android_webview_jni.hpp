#pragma once

#include <jni.h>

namespace ark::core {
class ILogger;
} // namespace ark::core

namespace ark::runtime {
class WebViewService;
} // namespace ark::runtime

namespace ark::android {

void try_bind_webview_jni(JavaVM* vm, runtime::WebViewService& service, core::ILogger* logger);

} // namespace ark::android
