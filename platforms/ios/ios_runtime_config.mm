#if defined(__APPLE__) && defined(__MACH__)

#include "ios_runtime_config.hpp"

#import <Foundation/Foundation.h>

#include <fcntl.h>
#include <signal.h>
#include <unistd.h>

#include <cstring>
#include <filesystem>
#include <memory>
#include <string>

#include "ark/core/crash_breadcrumb.hpp"
#include "ark/core/vfs.hpp"
#include "extensions/first_party_extensions.hpp"
#include "host/platform_adapters.hpp"
#include "ios_hal.hpp"
#include "ios_http.hpp"
#include "ios_native_plugins.hpp"
#include "ios_platform_bridge.hpp"
#include "ios_webview.hpp"
#include "platform_bridge/platform_bridge_service.hpp"
#include "webview_service/webview_service.hpp"

namespace ark::ios {
namespace {

// Async-signal-safe crash attribution state (matches Android POSIX CrashBreadcrumb contract)
char g_ios_crash_marker_path[512]{};
struct sigaction g_ios_prev_sigsegv{};
struct sigaction g_ios_prev_sigabrt{};
struct sigaction g_ios_prev_sigbus{};
struct sigaction g_ios_prev_sigfpe{};
alignas(16) uint8_t g_ios_alt_stack[65536]{};

void ark_ios_crash_signal_handler(int sig, siginfo_t* info, void* uctx) {
    if (g_ios_crash_marker_path[0] != '\0') {
        const int fd = open(g_ios_crash_marker_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (fd >= 0) {
            char report[256]{};
            const size_t len = core::CrashBreadcrumb::format_crash_report(sig, report, sizeof(report));
            if (len > 0) {
                (void)write(fd, report, len);
            }
            close(fd);
        }
    }

    const struct sigaction* prev = nullptr;
    if (sig == SIGSEGV) prev = &g_ios_prev_sigsegv;
    else if (sig == SIGABRT) prev = &g_ios_prev_sigabrt;
    else if (sig == SIGBUS) prev = &g_ios_prev_sigbus;
    else if (sig == SIGFPE) prev = &g_ios_prev_sigfpe;

    if (prev && (prev->sa_flags & SA_SIGINFO) && prev->sa_sigaction) {
        prev->sa_sigaction(sig, info, uctx);
    } else if (prev && prev->sa_handler != SIG_DFL && prev->sa_handler != SIG_IGN) {
        prev->sa_handler(sig);
    } else {
        signal(sig, SIG_DFL);
        raise(sig);
    }
}

void install_ios_crash_guard(const std::string& marker_path) {
    if (marker_path.size() >= sizeof(g_ios_crash_marker_path)) return;
    std::memcpy(g_ios_crash_marker_path, marker_path.c_str(), marker_path.size() + 1);

    stack_t ss{};
    ss.ss_sp = g_ios_alt_stack;
    ss.ss_size = sizeof(g_ios_alt_stack);
    ss.ss_flags = 0;
    sigaltstack(&ss, nullptr);

    struct sigaction sa{};
    sa.sa_sigaction = &ark_ios_crash_signal_handler;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK | SA_RESETHAND;
    sigaction(SIGSEGV, &sa, &g_ios_prev_sigsegv);
    sigaction(SIGABRT, &sa, &g_ios_prev_sigabrt);
    sigaction(SIGBUS, &sa, &g_ios_prev_sigbus);
    sigaction(SIGFPE, &sa, &g_ios_prev_sigfpe);
}

void ensure_ios_dir(const std::string& dir) {
    if (dir.empty()) return;
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
}

} // namespace

runtime::RuntimeHostConfig make_ios_runtime_config(const std::string& base_files_dir) {
    runtime::RuntimeHostConfig cfg;
    runtime::configure_first_party_extensions(cfg);
    cfg.platform = "ios-arm64";
    cfg.arch = "arm64";
    cfg.base_files_dir = base_files_dir;
    @autoreleasepool {
        NSString* fwPath = NSBundle.mainBundle.privateFrameworksPath;
        if (fwPath && fwPath.UTF8String && fwPath.UTF8String[0]) {
            cfg.bundled_profiles_dir = std::string(fwPath.UTF8String) + "/ark_profiles";
        }
    }
    auto static_bridge = discover_ios_static_bridge();
    cfg.supports_private_native_dcl = false; // Hard Redline #1: stock non-JB iOS never dlopens external dylibs
    cfg.image = create_macho_binary_image(static_bridge);
    cfg.hook_backend = create_ios_hook_backend(static_bridge);
    cfg.logger = create_ios_logger(base_files_dir + "/logs");
    cfg.storage = create_ios_storage(base_files_dir);
    cfg.query_platform_security = [static_bridge]() {
#if defined(ARK_DEBUG_ALLOW_DYNAMIC_TEXT_PATCH)
        constexpr bool allow_dynamic_text_patch = true;
#else
        constexpr bool allow_dynamic_text_patch = false;
#endif
        const auto policy = evaluate_ios_adaptive_policy(static_bridge.get(), allow_dynamic_text_patch);
        runtime::PlatformSecurityStatus st{};
        st.platform = "ios-arm64";
        st.native_abi = "arm64";
        st.private_dcl_available = false;
        st.aot_static_bridge = policy.aot_static_bridge;
        st.ios_cs_debugged = policy.cs_debugged;
        st.ios_cs_flags = policy.cs_flags;
        st.ios_execution_mode = std::string(core::ios_execution_mode_name(policy.mode));
        return st;
    };
    cfg.ensure_dir = &ensure_ios_dir;
    cfg.install_crash_signal_handler = &install_ios_crash_guard;
    cfg.http_transport = make_ios_http_transport();
    cfg.platform_adapters.set<runtime::PlatformBridgeBinder>(
        runtime::kPlatformBridgeBinderKey,
        [](runtime::PlatformBridgeService& bridge,
           const std::string& staging_root,
           core::ILogger* logger) {
            bind_ios_platform_bridge(bridge, staging_root, logger);
        });
    cfg.platform_adapters.set<runtime::WebViewBinder>(
        runtime::kWebViewBinderKey,
        [](runtime::WebViewService& webview, core::ILogger* logger) {
            bind_ios_webview_backend(webview, logger);
        });
    cfg.platform_adapters.set<core::VfsApkAssetLister>(
        runtime::kApkAssetListerAdapterKey,
        make_ios_bundle_asset_lister());
    cfg.create_native_plugin_loader = [](core::ArkLoader& loader) {
        auto plugins = std::make_shared<IosNativePlugins>(loader);
        return [plugins](const core::ModManifest& mod, std::string& error) {
            return plugins->load(mod, error);
        };
    };
    if (!cfg.open_first_party_extension) {
        cfg.open_first_party_extension = &open_first_party_extension_ios;
    }
    return cfg;
}

} // namespace ark::ios

#endif // __APPLE__ && __MACH__
