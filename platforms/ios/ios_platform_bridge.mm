#if defined(__APPLE__) && defined(__MACH__)

#include "ios_platform_internal.hpp"

#import <OSLog/OSLog.h>
#include <arpa/inet.h>
#include <mach-o/dyld.h>
#include <mach-o/getsect.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "ark/core/crypto.hpp"
#include "ark/core/json.hpp"
#include "data/package_repackager.hpp"
#include "host/runtime_host.hpp"
#include "ios_hal.hpp"

@implementation ArkIosMetricSubscriber
- (void)didReceiveDiagnosticPayloads:(NSArray<MXDiagnosticPayload*>*)payloads {
    @synchronized(self) {
        if (payloads) [self.incoming addObjectsFromArray:payloads];
    }
}
@end


namespace ark::ios {

using runtime::PlatformBridgeService;

std::shared_ptr<IosBridgeState>& shared_bridge_state() {
    static std::shared_ptr<IosBridgeState> st = std::make_shared<IosBridgeState>();
    return st;
}

UIWindow* find_key_window() {
    UIApplication* app = [UIApplication sharedApplication];
    if (!app) return nil;
    if ([app respondsToSelector:@selector(connectedScenes)]) {
        NSSet* scenes = [app performSelector:@selector(connectedScenes)];
        for (id scene in scenes) {
            if ([scene respondsToSelector:@selector(windows)]) {
                NSArray<UIWindow*>* wins = [scene performSelector:@selector(windows)];
                for (UIWindow* w in wins) {
                    if (w.isKeyWindow && !w.isHidden) return w;
                }
                if (wins.firstObject) return wins.firstObject;
            }
        }
    }
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
    if (app.keyWindow) return app.keyWindow;
    return app.windows.firstObject;
#pragma clang diagnostic pop
}

UIViewController* top_view_controller() {
    UIWindow* win = find_key_window();
    UIViewController* vc = win ? win.rootViewController : nil;
    while (vc && vc.presentedViewController && !vc.presentedViewController.isBeingDismissed) {
        vc = vc.presentedViewController;
    }
    return vc;
}

NSString* to_ns(const std::string& s) {
    return [NSString stringWithUTF8String:s.c_str()] ?: @"";
}

bool run_on_main_sync_bounded(int64_t timeout_ns, dispatch_block_t work) {
    if ([NSThread isMainThread]) {
        work();
        return true;
    }
    dispatch_semaphore_t done = dispatch_semaphore_create(0);
    dispatch_block_t queued = dispatch_block_create(static_cast<dispatch_block_flags_t>(0), ^{
        work();
        dispatch_semaphore_signal(done);
    });
    dispatch_async(dispatch_get_main_queue(), queued);
    if (dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, timeout_ns)) == 0) {
        return true;
    }
    dispatch_block_cancel(queued);
    return false;
}

std::string from_ns(NSString* s) {
    if (!s || !s.UTF8String) return {};
    return std::string(s.UTF8String);
}


void bind_ios_platform_bridge(runtime::PlatformBridgeService& bridge,
                              const std::string& staging_root,
                              core::ILogger* logger) {
    auto st = shared_bridge_state();
    {
        std::lock_guard lock(st->mutex);
        st->staging_root = staging_root;
        st->logger = logger;
    }

    runtime::PlatformBridgeService::JniDispatch dispatch{};
    bind_ios_dialogs_and_ui_dispatch(dispatch, st);
    bind_ios_files_and_media_dispatch(dispatch, st);

    // Ensure MetricKit crash diagnostic subscription on iOS 14+ (runtime class check for cross-linker safety)
    if (Class mxCls = NSClassFromString(@"MXMetricManager")) {
        if ([mxCls respondsToSelector:@selector(sharedManager)]) {
            MXMetricManager* mgr = [mxCls sharedManager];
            ArkIosMetricSubscriber* sub = [[ArkIosMetricSubscriber alloc] init];
            sub.incoming = [NSMutableArray array];
            [mgr addSubscriber:sub];
            if ([mgr respondsToSelector:@selector(pastDiagnosticPayloads)]) {
                [sub didReceiveDiagnosticPayloads:mgr.pastDiagnosticPayloads];
            }
            std::lock_guard lock(st->mutex);
            st->metric_subscriber = sub;
        }
    }

    auto copy_cstr_ios = [](char* dst, size_t cap, const std::string& src) {
        if (!dst || cap == 0) return;
        const size_t n = std::min(src.size(), cap - 1);
        if (n > 0) std::memcpy(dst, src.data(), n);
        dst[n] = '\0';
    };

    dispatch.get_host_app_info = [copy_cstr_ios](ArkHostAppInfo& info) -> bool {
        @autoreleasepool {
            NSBundle* mb = NSBundle.mainBundle;
            NSDictionary* dict = mb.infoDictionary ?: @{};
            const std::string bid = from_ns(mb.bundleIdentifier ?: @"");
            NSString* altBid = [dict[@"ALTBundleIdentifier"] isKindOfClass:[NSString class]]
                                   ? dict[@"ALTBundleIdentifier"]
                                   : nil;
            const std::string orig_bid = (altBid && altBid.length > 0) ? from_ns(altBid) : bid;
            const std::string ver = from_ns([dict[@"CFBundleShortVersionString"] description] ?: @"");
            const std::string bld = from_ns([dict[@"CFBundleVersion"] description] ?: @"");
            const std::string bpath = from_ns(mb.bundlePath ?: @"");
            copy_cstr_ios(info.platform, sizeof(info.platform), "ios");
            copy_cstr_ios(info.arch, sizeof(info.arch), "arm64");
            copy_cstr_ios(info.package_id, sizeof(info.package_id), bid);
            copy_cstr_ios(info.original_bundle_id, sizeof(info.original_bundle_id), orig_bid);
            copy_cstr_ios(info.app_version, sizeof(info.app_version), ver);
            copy_cstr_ios(info.app_build, sizeof(info.app_build), bld);
            copy_cstr_ios(info.source_path, sizeof(info.source_path), bpath);
            info.can_request_package_installs = 0;

            const auto* hdr = find_ios_main_executable();
            unsigned long seg_sz = 0;
            info.has_static_bridge = (hdr && getsegmentdata(hdr, "__ARK_DATA", &seg_sz) != nullptr && seg_sz > 0) ? 1u : 0u;
            return true;
        }
    };

    dispatch.collect_platform_diagnostics =
        [st](const std::string& session_dir, int64_t /*prev_pid*/,
             int64_t prev_start_ms, int64_t cur_start_ms,
             bool& out_prev_crash, std::string& /*err*/) -> bool {
            @autoreleasepool {
                namespace fs = std::filesystem;
                std::error_code ec;
                const fs::path sdir(session_dir);
                fs::create_directories(sdir, ec);

                // 1. Copy retained loader logs from Documents/ArkModLoader/logs/
                NSArray<NSString*>* docPaths =
                    NSSearchPathForDirectoriesInDomains(NSDocumentDirectory, NSUserDomainMask, YES);
                if (docPaths.firstObject && docPaths.firstObject.UTF8String) {
                    const fs::path logs_dir = fs::path(docPaths.firstObject.UTF8String) / "ArkModLoader" / "logs";
                    for (const char* lf : {"arkloader.prev.log", "arkloader.log"}) {
                        const fs::path src = logs_dir / lf;
                        if (fs::is_regular_file(src, ec) && !ec) {
                            fs::copy_file(src, sdir / lf, fs::copy_options::overwrite_existing, ec);
                        }
                    }
                }

                // 2. Collect process-scoped unified log (iOS 15+, runtime-guarded for cross-linker)
                if ([NSClassFromString(@"OSLogStore") respondsToSelector:@selector(storeWithScope:error:)]) {
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunguarded-availability-new"
                    NSError* logErr = nil;
                    OSLogStore* store = [OSLogStore storeWithScope:OSLogStoreCurrentProcessIdentifier error:&logErr];
                    NSDate* since = nil;
                    {
                        std::lock_guard lock(st->mutex);
                        since = st->last_unified_date;
                    }
                    OSLogPosition* pos = since ? [store positionWithDate:since] : nil;
                    OSLogEnumerator* entries =
                        store ? [store entriesEnumeratorWithOptions:0 position:pos predicate:nil error:&logErr] : nil;
                    if (entries) {
                        std::ofstream out(sdir / "game-unified.log", std::ios::binary | std::ios::app);
                        NSDate* newest = since;
                        for (OSLogEntry* entry in entries) {
                            if (since && [entry.date compare:since] != NSOrderedDescending) continue;
                            newest = entry.date;
                            out << (entry.date.description.UTF8String ?: "") << " "
                                << (entry.composedMessage.UTF8String ?: "") << '\n';
                        }
                        std::lock_guard lock(st->mutex);
                        st->last_unified_date = newest;
                    }
#pragma clang diagnostic pop
                }

                // 3. Drain MetricKit crash diagnostics (iOS 14+)
                ArkIosMetricSubscriber* sub = nil;
                {
                    std::lock_guard lock(st->mutex);
                    sub = st->metric_subscriber;
                }
                if (sub) {
                    NSArray<MXDiagnosticPayload*>* items = nil;
                    @synchronized(sub) {
                        items = [sub.incoming copy];
                        [sub.incoming removeAllObjects];
                    }
                    const double floor_sec = static_cast<double>(prev_start_ms > 0 ? prev_start_ms : cur_start_ms) / 1000.0;
                    for (MXDiagnosticPayload* p in items) {
                        if (!p.crashDiagnostics.count) continue;
                        if (p.timeStampEnd.timeIntervalSince1970 < floor_sec) continue;
                        NSData* bytes = p.JSONRepresentation;
                        if (!bytes.length) continue;
                        const std::string dig = core::crypto::sha256_hex(bytes.bytes, static_cast<size_t>(bytes.length)).substr(0, 16);
                        std::ofstream mf(sdir / ("metrickit-" + dig + ".log"), std::ios::binary | std::ios::trunc);
                        mf << "MetricKit crash diagnostic (OS-delivered JSON)\n";
                        mf.write(static_cast<const char*>(bytes.bytes), static_cast<std::streamsize>(bytes.length));
                        out_prev_crash = true;
                    }
                }
                return true;
            }
        };

    dispatch.repackage_and_install_update = [](uint64_t req_id, const std::string& spec_json) {
        dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
            @autoreleasepool {
                auto parsed = core::json::parse(spec_json);
                if (!parsed || !parsed->is_obj()) {
                    if (auto target = PlatformBridgeService::acquire_callback_target()) {
                        target->post_update_result(req_id, false, "", "Invalid update spec JSON");
                    }
                    return;
                }
                const std::string output_path = json_get_string(*parsed, "output_path");
                const std::string handoff = json_get_string(*parsed, "handoff", "share");
                bool restore_orig_bid = true;
                if (const auto* v = parsed->find("restore_original_bundle_id")) {
                    restore_orig_bid = v->as_bool(true);
                }

                NSBundle* mb = NSBundle.mainBundle;
                NSDictionary* origPlist = mb.infoDictionary ?: @{};
                NSMutableDictionary* mutPlist = [origPlist mutableCopy];
                mutPlist[@"UIFileSharingEnabled"] = @YES;
                mutPlist[@"UISupportsDocumentBrowser"] = @YES;
                mutPlist[@"LSSupportsOpeningDocumentsInPlace"] = @NO;
                if (!mutPlist[@"CFBundleDocumentTypes"]) {
                    mutPlist[@"CFBundleDocumentTypes"] = @[
                        @{
                            @"CFBundleTypeName": @"ArkModLoader Mod Package",
                            @"CFBundleTypeRole": @"Viewer",
                            @"LSHandlerRank": @"Owner",
                            @"LSItemContentTypes": @[@"com.arkmodloader.amod"],
                        },
                        @{
                            @"CFBundleTypeName": @"ZIP Archive",
                            @"CFBundleTypeRole": @"Viewer",
                            @"LSHandlerRank": @"Alternate",
                            @"LSItemContentTypes": @[@"public.zip-archive"],
                        },
                    ];
                }
                if (!mutPlist[@"UTImportedTypeDeclarations"]) {
                    mutPlist[@"UTImportedTypeDeclarations"] = @[
                        @{
                            @"UTTypeIdentifier": @"com.arkmodloader.amod",
                            @"UTTypeDescription": @"ArkModLoader Mod Package",
                            @"UTTypeConformsTo": @[@"public.data", @"public.zip-archive"],
                            @"UTTypeTagSpecification": @{
                                @"public.filename-extension": @[@"amod"],
                                @"public.mime-type": @[@"application/vnd.arkmodloader.amod"],
                            },
                        },
                    ];
                }
                if (restore_orig_bid && [mutPlist[@"ALTBundleIdentifier"] isKindOfClass:[NSString class]]) {
                    NSString* altBid = mutPlist[@"ALTBundleIdentifier"];
                    if (altBid.length > 0) {
                        mutPlist[@"CFBundleIdentifier"] = altBid;
                    }
                }
                NSData* plistData = [NSPropertyListSerialization dataWithPropertyList:mutPlist
                                                                               format:NSPropertyListBinaryFormat_v1_0
                                                                              options:0
                                                                                error:nil];

                runtime::data::IosIpaRepackageRequest req;
                req.bundle_dir = json_get_string(*parsed, "source_path", from_ns(mb.bundlePath ?: @""));
                req.executable_name = json_get_string(*parsed, "executable_name",
                                                      from_ns([origPlist[@"CFBundleExecutable"] description] ?: @""));
                req.output_ipa_path = output_path;
                if (plistData && plistData.length > 0) {
                    const auto* p = static_cast<const uint8_t*>(plistData.bytes);
                    req.info_plist_override.assign(p, p + plistData.length);
                }
                if (const auto* reps = parsed->find("replacements"); reps && reps->is_arr()) {
                    for (const auto& item : *reps->as_arr()) {
                        if (!item.is_obj()) continue;
                        const std::string ap = json_get_string(item, "arc_path");
                        const std::string sp = json_get_string(item, "src_path");
                        if (!ap.empty() && !sp.empty()) req.replacements[ap] = sp;
                    }
                }

                const auto res = runtime::data::repackage_ios_app_bundle_to_ipa(
                    req, [req_id](uint32_t pct, const std::string& stage) {
                        if (auto target = PlatformBridgeService::acquire_callback_target()) {
                            target->post_update_progress(req_id, pct, stage);
                        }
                    });

                if (!res.ok) {
                    if (auto target = PlatformBridgeService::acquire_callback_target()) {
                        target->post_update_result(req_id, false, "", res.error);
                    }
                    return;
                }

                // Exclude temporary IPA from iCloud backups so 1.2GB does not bloat user iCloud quota
                NSURL* outUrl = [NSURL fileURLWithPath:to_ns(res.output_path)];
                [outUrl setResourceValue:@YES forKey:NSURLIsExcludedFromBackupKey error:nil];

                auto present_share_sheet = [outUrl]() {
                    dispatch_async(dispatch_get_main_queue(), ^{
                        UIViewController* vc = top_view_controller();
                        if (!vc) return;
                        UIActivityViewController* avc =
                            [[UIActivityViewController alloc] initWithActivityItems:@[outUrl] applicationActivities:nil];
                        if (avc.popoverPresentationController) {
                            avc.popoverPresentationController.sourceView = vc.view;
                            avc.popoverPresentationController.sourceRect =
                                CGRectMake(vc.view.bounds.size.width * 0.5, vc.view.bounds.size.height * 0.5, 1, 1);
                        }
                        [vc presentViewController:avc animated:YES completion:nil];
                    });
                };

                if (handoff == "export_only") {
                    if (auto target = PlatformBridgeService::acquire_callback_target()) {
                        target->post_update_result(req_id, true, res.output_path,
                                                       "Unsigned IPA exported to Documents");
                    }
                    return;
                }

                // Optional URL scheme + loopback HTTP handoff for TrollStore / SideStore / AltStore
                std::string scheme;
                if (handoff == "trollstore") scheme = "apple-magnifier://install?url=";
                else if (handoff == "sidestore") scheme = "sidestore://install?url=";
                else if (handoff == "altstore") scheme = "altstore://install?url=";

                if (!scheme.empty()) {
                    int listen_fd = socket(AF_INET, SOCK_STREAM, 0);
                    if (listen_fd >= 0) {
                        int one = 1;
                        setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
                        sockaddr_in addr{};
                        addr.sin_family = AF_INET;
                        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
                        addr.sin_port = 0;
                        socklen_t alen = sizeof(addr);
                        if (bind(listen_fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0 &&
                            getsockname(listen_fd, reinterpret_cast<sockaddr*>(&addr), &alen) == 0 &&
                            listen(listen_fd, 4) == 0) {
                            const uint16_t port = ntohs(addr.sin_port);
                            const std::string ipa_path = res.output_path;
                            auto bg_task = std::make_shared<std::atomic<UIBackgroundTaskIdentifier>>(UIBackgroundTaskInvalid);
                            const UIBackgroundTaskIdentifier tid = [[UIApplication sharedApplication]
                                beginBackgroundTaskWithName:@"ArkIpaLoopback"
                                          expirationHandler:^{
                                              const UIBackgroundTaskIdentifier cur =
                                                  bg_task->exchange(UIBackgroundTaskInvalid);
                                              if (cur != UIBackgroundTaskInvalid) {
                                                  [[UIApplication sharedApplication] endBackgroundTask:cur];
                                              }
                                          }];
                            bg_task->store(tid);

                            std::thread([listen_fd, ipa_path, bg_task]() mutable {
                                timeval tv{45, 0};
                                setsockopt(listen_fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
                                for (int reqs = 0; reqs < 3; ++reqs) {
                                    int cfd = accept(listen_fd, nullptr, nullptr);
                                    if (cfd < 0) break;
                                    int no_sigpipe = 1;
                                    if (setsockopt(cfd, SOL_SOCKET, SO_NOSIGPIPE, &no_sigpipe,
                                                   sizeof(no_sigpipe)) != 0) {
                                        close(cfd);
                                        continue;
                                    }
                                    char rbuf[2048]{};
                                    const ssize_t rn = recv(cfd, rbuf, sizeof(rbuf) - 1, 0);
                                    const bool is_head = (rn >= 4 && std::strncmp(rbuf, "HEAD", 4) == 0);
                                    std::ifstream in(ipa_path, std::ios::binary | std::ios::ate);
                                    if (in.is_open()) {
                                        const uint64_t fsz = static_cast<uint64_t>(in.tellg());
                                        in.seekg(0, std::ios::beg);
                                        const std::string hdr =
                                            "HTTP/1.1 200 OK\r\n"
                                            "Content-Type: application/octet-stream\r\n"
                                            "Content-Length: " + std::to_string(fsz) + "\r\n"
                                            "Connection: close\r\n\r\n";
                                        (void)send(cfd, hdr.data(), hdr.size(), 0);
                                        if (!is_head) {
                                            std::vector<char> chunk(131072);
                                            while (in) {
                                                in.read(chunk.data(), static_cast<std::streamsize>(chunk.size()));
                                                const std::streamsize got = in.gcount();
                                                if (got <= 0) break;
                                                ssize_t sent = 0;
                                                while (sent < got) {
                                                    ssize_t w = send(cfd, chunk.data() + sent,
                                                                     static_cast<size_t>(got - sent), 0);
                                                    if (w <= 0) break;
                                                    sent += w;
                                                }
                                                if (sent < got) break;
                                            }
                                            close(cfd);
                                            break; // Finished GET transfer
                                        }
                                    }
                                    close(cfd);
                                }
                                close(listen_fd);
                                dispatch_async(dispatch_get_main_queue(), ^{
                                    const UIBackgroundTaskIdentifier cur =
                                        bg_task->exchange(UIBackgroundTaskInvalid);
                                    if (cur != UIBackgroundTaskInvalid) {
                                        [[UIApplication sharedApplication] endBackgroundTask:cur];
                                    }
                                });
                            }).detach();

                            const std::string local_url = "http%3A%2F%2F127.0.0.1%3A" + std::to_string(port) + "%2Fupdate.ipa";
                            NSURL* openTarget = [NSURL URLWithString:to_ns(scheme + local_url)];
                            dispatch_semaphore_t done = dispatch_semaphore_create(0);
                            __block BOOL launched = NO;
                            dispatch_async(dispatch_get_main_queue(), ^{
                                [[UIApplication sharedApplication] openURL:openTarget options:@{} completionHandler:^(BOOL ok) {
                                    launched = ok;
                                    dispatch_semaphore_signal(done);
                                }];
                            });
                            dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, 3 * NSEC_PER_SEC));
                            if (launched) {
                                if (auto target = PlatformBridgeService::acquire_callback_target()) {
                                    target->post_update_result(req_id, true, res.output_path,
                                                                   "Handed unsigned IPA to " + handoff);
                                }
                                return;
                            }
                        } else {
                            close(listen_fd);
                        }
                    }
                }

                // Default (or fallback if target URL scheme is unavailable): present iOS Share Sheet
                present_share_sheet();
                if (auto target = PlatformBridgeService::acquire_callback_target()) {
                    target->post_update_result(
                        req_id, true, res.output_path,
                        "Unsigned IPA ready; select SideStore / AltStore / TrollStore / Feather in Share Sheet");
                }
            }
        });
    };

    bridge.bind_jni_dispatch(std::move(dispatch));
    if (logger) {
        logger->log(ARK_LOG_INFO, "PlatformBridge",
                    "Bound iOS UIKit/CoreGraphics/MetricKit PlatformBridge (alerts, forms, toast, picker, image, diagnostics, IPA updater, safe-area)");
    }
}

} // namespace ark::ios

#endif // __APPLE__ && __MACH__
