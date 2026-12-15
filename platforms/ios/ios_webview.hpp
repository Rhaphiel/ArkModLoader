#pragma once

namespace ark::core {
class ILogger;
} // namespace ark::core

namespace ark::runtime {
class WebViewService;
} // namespace ark::runtime

namespace ark::ios {

void bind_ios_webview_backend(runtime::WebViewService& service, core::ILogger* logger);

} // namespace ark::ios
