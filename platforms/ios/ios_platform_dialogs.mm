#if defined(__APPLE__) && defined(__MACH__)

#include "ios_platform_internal.hpp"

#import <objc/runtime.h>

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

#include "ark/core/json.hpp"
#include "host/runtime_host.hpp"

namespace ark::ios {

using runtime::PlatformBridgeService;

void bind_ios_dialogs_and_ui_dispatch(runtime::PlatformBridgeService::JniDispatch& dispatch,
                                      const std::shared_ptr<IosBridgeState>& st) {
    dispatch.show_alert = [](uint64_t req_id, const std::string& title,
                               const std::string& message, const std::string& ok_label) {
        dispatch_async(dispatch_get_main_queue(), ^{
            UIViewController* vc = top_view_controller();
            if (!vc) {
                if (auto target = PlatformBridgeService::acquire_callback_target()) {
                    target->post_dialog_result(req_id, false, "No active UIViewController");
                }
                return;
            }
            UIAlertController* ac = [UIAlertController alertControllerWithTitle:to_ns(title)
                                                                        message:to_ns(message)
                                                                 preferredStyle:UIAlertControllerStyleAlert];
            NSString* okTitle = ok_label.empty() ? @"OK" : to_ns(ok_label);
            [ac addAction:[UIAlertAction actionWithTitle:okTitle
                                                   style:UIAlertActionStyleDefault
                                                 handler:^(UIAlertAction*) {
                                                     if (auto target = PlatformBridgeService::acquire_callback_target()) {
                                                         target->post_dialog_result(req_id, true, "");
                                                     }
                                                 }]];
            [vc presentViewController:ac animated:YES completion:nil];
        });
    };

    dispatch.show_confirm = [](uint64_t req_id, const std::string& title, const std::string& message,
                                 const std::string& ok_label, const std::string& cancel_label) {
        dispatch_async(dispatch_get_main_queue(), ^{
            UIViewController* vc = top_view_controller();
            if (!vc) {
                if (auto target = PlatformBridgeService::acquire_callback_target()) {
                    target->post_dialog_result(req_id, false, "No active UIViewController");
                }
                return;
            }
            UIAlertController* ac = [UIAlertController alertControllerWithTitle:to_ns(title)
                                                                        message:to_ns(message)
                                                                 preferredStyle:UIAlertControllerStyleAlert];
            NSString* cancelTitle = cancel_label.empty() ? @"Cancel" : to_ns(cancel_label);
            NSString* okTitle = ok_label.empty() ? @"OK" : to_ns(ok_label);
            [ac addAction:[UIAlertAction actionWithTitle:cancelTitle
                                                   style:UIAlertActionStyleCancel
                                                 handler:^(UIAlertAction*) {
                                                     if (auto target = PlatformBridgeService::acquire_callback_target()) {
                                                         target->post_dialog_result(req_id, false, "");
                                                     }
                                                 }]];
            [ac addAction:[UIAlertAction actionWithTitle:okTitle
                                                   style:UIAlertActionStyleDefault
                                                 handler:^(UIAlertAction*) {
                                                     if (auto target = PlatformBridgeService::acquire_callback_target()) {
                                                         target->post_dialog_result(req_id, true, "");
                                                     }
                                                 }]];
            [vc presentViewController:ac animated:YES completion:nil];
        });
    };

    dispatch.show_text_input = [](uint64_t req_id, const std::string& title, const std::string& hint,
                                    const std::string& initial_text, const std::string& ok_label,
                                    const std::string& cancel_label) {
        dispatch_async(dispatch_get_main_queue(), ^{
            UIViewController* vc = top_view_controller();
            if (!vc) {
                if (auto target = PlatformBridgeService::acquire_callback_target()) {
                    target->post_dialog_result(req_id, false, "");
                }
                return;
            }
            UIAlertController* ac = [UIAlertController alertControllerWithTitle:to_ns(title)
                                                                        message:nil
                                                                 preferredStyle:UIAlertControllerStyleAlert];
            [ac addTextFieldWithConfigurationHandler:^(UITextField* tf) {
                tf.placeholder = to_ns(hint);
                tf.text = to_ns(initial_text);
            }];
            NSString* cancelTitle = cancel_label.empty() ? @"Cancel" : to_ns(cancel_label);
            NSString* okTitle = ok_label.empty() ? @"OK" : to_ns(ok_label);
            [ac addAction:[UIAlertAction actionWithTitle:cancelTitle
                                                   style:UIAlertActionStyleCancel
                                                 handler:^(UIAlertAction*) {
                                                     if (auto target = PlatformBridgeService::acquire_callback_target()) {
                                                         target->post_dialog_result(req_id, false, "");
                                                     }
                                                 }]];
            [ac addAction:[UIAlertAction actionWithTitle:okTitle
                                                   style:UIAlertActionStyleDefault
                                                 handler:^(UIAlertAction*) {
                                                     UITextField* tf = ac.textFields.firstObject;
                                                     if (auto target = PlatformBridgeService::acquire_callback_target()) {
                                                         target->post_dialog_result(req_id, true, from_ns(tf.text));
                                                     }
                                                 }]];
            [vc presentViewController:ac animated:YES completion:nil];
        });
    };

    dispatch.show_form = [](uint64_t req_id, const std::string& title, const std::string& message,
                              const std::string& fields_json, const std::string& ok_label,
                              const std::string& cancel_label) {
        dispatch_async(dispatch_get_main_queue(), ^{
            UIViewController* vc = top_view_controller();
            if (!vc) {
                if (auto target = PlatformBridgeService::acquire_callback_target()) {
                    target->post_dialog_result(req_id, false, "");
                }
                return;
            }
            auto parsed = core::json::parse(fields_json);
            std::vector<std::string> keys;
            UIAlertController* ac = [UIAlertController alertControllerWithTitle:to_ns(title)
                                                                        message:message.empty() ? nil : to_ns(message)
                                                                 preferredStyle:UIAlertControllerStyleAlert];
            if (parsed && parsed->is_arr()) {
                for (const auto& item : *parsed->as_arr()) {
                    if (!item.is_obj()) continue;
                    const std::string key = json_get_string(item, "key");
                    const std::string label = json_get_string(item, "label");
                    const std::string hint = json_get_string(item, "hint");
                    const std::string initial = json_get_string(item, "initial");
                    bool is_pw = false;
                    if (const auto* pv = item.find("password")) {
                        is_pw = pv->as_bool(false);
                    }
                    keys.push_back(key);
                    const std::string ph = !label.empty() ? (hint.empty() ? label : (label + " — " + hint)) : hint;
                    [ac addTextFieldWithConfigurationHandler:^(UITextField* tf) {
                        tf.placeholder = to_ns(ph);
                        tf.text = to_ns(initial);
                        tf.secureTextEntry = is_pw ? YES : NO;
                    }];
                }
            }

            NSString* cancelTitle = cancel_label.empty() ? @"Cancel" : to_ns(cancel_label);
            NSString* okTitle = ok_label.empty() ? @"OK" : to_ns(ok_label);
            [ac addAction:[UIAlertAction actionWithTitle:cancelTitle
                                                   style:UIAlertActionStyleCancel
                                                 handler:^(UIAlertAction*) {
                                                     if (auto target = PlatformBridgeService::acquire_callback_target()) {
                                                         target->post_dialog_result(req_id, false, "");
                                                     }
                                                 }]];
            [ac addAction:[UIAlertAction actionWithTitle:okTitle
                                                   style:UIAlertActionStyleDefault
                                                 handler:^(UIAlertAction*) {
                                                     core::json::JsonObject out;
                                                     NSArray<UITextField*>* tfs = ac.textFields;
                                                     for (size_t i = 0; i < keys.size() && i < tfs.count; ++i) {
                                                         out.emplace_back(keys[i], core::json::JsonVal{from_ns(tfs[i].text)});
                                                     }
                                                     const std::string payload =
                                                         core::json::serialize(core::json::JsonVal{std::move(out)});
                                                     if (auto target = PlatformBridgeService::acquire_callback_target()) {
                                                         target->post_dialog_result(req_id, true, payload);
                                                     }
                                                 }]];
            [vc presentViewController:ac animated:YES completion:nil];
        });
    };

    dispatch.show_toast = [](const std::string& message, bool long_duration) {
        dispatch_async(dispatch_get_main_queue(), ^{
            UIWindow* win = find_key_window();
            if (!win) return;
            UILabel* lbl = [[UILabel alloc] init];
            lbl.text = to_ns(message);
            lbl.textColor = [UIColor whiteColor];
            lbl.backgroundColor = [UIColor colorWithWhite:0.08 alpha:0.84];
            lbl.font = [UIFont systemFontOfSize:14.0 weight:UIFontWeightMedium];
            lbl.textAlignment = NSTextAlignmentCenter;
            lbl.numberOfLines = 0;
            lbl.layer.cornerRadius = 10.0;
            lbl.layer.masksToBounds = YES;
            lbl.alpha = 0.0;

            const CGFloat maxW = std::max<CGFloat>(160.0, win.bounds.size.width - 64.0);
            CGSize fit = [lbl sizeThatFits:CGSizeMake(maxW - 28.0, 200.0)];
            const CGFloat w = std::min(maxW, fit.width + 28.0);
            const CGFloat h = fit.height + 16.0;
            lbl.frame = CGRectMake((win.bounds.size.width - w) * 0.5,
                                   win.bounds.size.height - h - 56.0, w, h);
            [win addSubview:lbl];

            const NSTimeInterval hold = long_duration ? 3.2 : 1.8;
            [UIView animateWithDuration:0.20 animations:^{
                lbl.alpha = 1.0;
            } completion:^(BOOL) {
                [UIView animateWithDuration:0.25 delay:hold options:UIViewAnimationOptionCurveEaseIn animations:^{
                    lbl.alpha = 0.0;
                } completion:^(BOOL) {
                    [lbl removeFromSuperview];
                }];
            }];
        });
    };


    dispatch.set_window_input_block = [st](bool block_touch, bool /*block_back*/, bool /*block_kb*/) {
        dispatch_async(dispatch_get_main_queue(), ^{
            std::lock_guard lock(st->mutex);
            if (block_touch) {
                if (!st->input_blocker) {
                    UIWindow* win = find_key_window();
                    if (!win) return;
                    UIView* blocker = [[UIView alloc] initWithFrame:win.bounds];
                    blocker.backgroundColor = [UIColor clearColor];
                    blocker.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
                    blocker.userInteractionEnabled = YES;
                    [win addSubview:blocker];
                    st->input_blocker = blocker;
                }
            } else if (st->input_blocker) {
                [st->input_blocker removeFromSuperview];
                st->input_blocker = nil;
            }
        });
    };

    dispatch.set_key_forwarding_enabled = [](bool) {};

    dispatch.copy_text_to_clipboard = [](const std::string& text, std::string& err) -> bool {
        @autoreleasepool {
            NSData* bytes = [NSData dataWithBytes:text.data() length:text.size()];
            __block BOOL ok = NO;
            const bool finished = run_on_main_sync_bounded(5 * NSEC_PER_SEC, ^{
                @try {
                    [[UIPasteboard generalPasteboard] setData:bytes forPasteboardType:@"public.utf8-plain-text"];
                    ok = YES;
                } @catch (NSException* exception) {
                    (void)exception;
                }
            });
            if (!finished || !ok) {
                err = "iOS pasteboard write timed out or failed";
                return false;
            }
            return true;
        }
    };

    dispatch.share_file = [](const std::string& file_path, const std::string& /*mime*/,
                             const std::string& /*title*/, std::string& err) -> bool {
        @autoreleasepool {
            if (file_path.empty() || !std::filesystem::exists(file_path)) {
                err = "File to share does not exist";
                return false;
            }
            NSURL* fileUrl = [NSURL fileURLWithPath:to_ns(file_path)];
            dispatch_async(dispatch_get_main_queue(), ^{
                UIViewController* vc = top_view_controller();
                if (!vc) return;
                UIActivityViewController* avc =
                    [[UIActivityViewController alloc] initWithActivityItems:@[fileUrl] applicationActivities:nil];
                if (avc.popoverPresentationController) {
                    avc.popoverPresentationController.sourceView = vc.view;
                    avc.popoverPresentationController.sourceRect =
                        CGRectMake(vc.view.bounds.size.width * 0.5, vc.view.bounds.size.height * 0.5, 1, 1);
                }
                [vc presentViewController:avc animated:YES completion:nil];
            });
            return true;
        }
    };

    dispatch.open_url = [](const std::string& url_str, std::string& err) -> bool {
        @autoreleasepool {
            NSURL* nsUrl = [NSURL URLWithString:to_ns(url_str)];
            if (!nsUrl) {
                err = "Invalid URL";
                return false;
            }
            if ([NSThread isMainThread]) {
                // UIKit reports the outcome asynchronously on the main queue.
                [[UIApplication sharedApplication] openURL:nsUrl options:@{} completionHandler:nil];
                return true;
            }
            dispatch_semaphore_t done = dispatch_semaphore_create(0);
            __block BOOL opened = NO;
            dispatch_async(dispatch_get_main_queue(), ^{
                [[UIApplication sharedApplication] openURL:nsUrl options:@{} completionHandler:^(BOOL success) {
                    opened = success;
                    dispatch_semaphore_signal(done);
                }];
            });
            if (dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, 4 * NSEC_PER_SEC)) || !opened) {
                err = "Failed opening URL (target app may not be installed)";
                return false;
            }
            return true;
        }
    };

    dispatch.get_safe_area_insets_normalized = [st](runtime::SafeAreaInsets& out_norm) -> bool {
        auto read_on_main = [&]() -> runtime::SafeAreaInsets {
            UIWindow* win = find_key_window();
            if (!win) return {};
            const CGSize sz = win.bounds.size;
            if (sz.width <= 1.0 || sz.height <= 1.0) return {};
            const UIEdgeInsets ins = win.safeAreaInsets;
            return runtime::SafeAreaInsets{
                static_cast<float>(std::max<CGFloat>(0.0, ins.top) / sz.height),
                static_cast<float>(std::max<CGFloat>(0.0, ins.bottom) / sz.height),
                static_cast<float>(std::max<CGFloat>(0.0, ins.left) / sz.width),
                static_cast<float>(std::max<CGFloat>(0.0, ins.right) / sz.width),
            };
        };
        if ([NSThread isMainThread]) {
            const auto cur = read_on_main();
            std::lock_guard lock(st->mutex);
            st->cached_safe_area_norm = cur;
            out_norm = cur;
            return true;
        }
        dispatch_async(dispatch_get_main_queue(), ^{
            UIWindow* win = find_key_window();
            if (!win) return;
            const CGSize sz = win.bounds.size;
            if (sz.width <= 1.0 || sz.height <= 1.0) return;
            const UIEdgeInsets ins = win.safeAreaInsets;
            runtime::SafeAreaInsets fresh{
                static_cast<float>(std::max<CGFloat>(0.0, ins.top) / sz.height),
                static_cast<float>(std::max<CGFloat>(0.0, ins.bottom) / sz.height),
                static_cast<float>(std::max<CGFloat>(0.0, ins.left) / sz.width),
                static_cast<float>(std::max<CGFloat>(0.0, ins.right) / sz.width),
            };
            std::lock_guard lock(st->mutex);
            st->cached_safe_area_norm = fresh;
        });
        std::lock_guard lock(st->mutex);
        out_norm = st->cached_safe_area_norm;
        return true;
    };

}

namespace {

bool is_supported_mod_archive_name(std::string_view name) {
    std::string lower(name);
    std::transform(lower.begin(), lower.end(), lower.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return lower.ends_with(".amod") || lower.ends_with(".zip");
}

void write_plain_recovery_flag(const std::string& base_dir, const char* filename, const char* reason) {
    if (base_dir.empty()) return;
    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::path cache_dir = fs::path(base_dir) / "cache";
    fs::create_directories(cache_dir, ec);
    const fs::path flag_path = cache_dir / filename;
    std::ofstream ofs(flag_path, std::ios::binary | std::ios::trunc);
    if (ofs) {
        ofs << (reason ? reason : "escape_hatch") << "\n";
        ofs.flush();
    }
}

void present_ios_escape_hatch_share_sheet(const std::string& zip_copy) {
    UIViewController* curVc = top_view_controller();
    if (!curVc) return;
    NSURL* fileUrl = [NSURL fileURLWithPath:to_ns(zip_copy)];
    UIActivityViewController* avc = [[UIActivityViewController alloc]
        initWithActivityItems:@[fileUrl]
        applicationActivities:nil];
    if (avc.popoverPresentationController) {
        avc.popoverPresentationController.sourceView = curVc.view;
        avc.popoverPresentationController.sourceRect = CGRectMake(
            curVc.view.bounds.size.width * 0.5,
            curVc.view.bounds.size.height * 0.5, 1, 1);
    }
    [curVc presentViewController:avc animated:YES completion:nil];
}

void present_ios_escape_hatch_export_flow(const std::string& zip_copy) {
    const std::string fname = std::filesystem::path(zip_copy).filename().string();
    present_ios_export_file_picker(
        0, zip_copy, fname,
        ^(BOOL ok, NSString* exportedPath, NSString* error) {
            UIViewController* curVc = top_view_controller();
            if (!curVc) return;
            const BOOL cancelled = [error isEqualToString:@"Cancelled"];
            NSString* title = ok
                ? @"诊断日志已导出"
                : (cancelled ? @"未选择导出目录" : @"自选目录导出失败");
            NSString* msg = ok
                ? [NSString stringWithFormat:@"已导出至自选目录:\n%@\n\n应用内路径:\n%s",
                                             exportedPath, zip_copy.c_str()]
                : [NSString stringWithFormat:@"%@\n\n应用内路径:\n%s",
                                             cancelled
                                                 ? @"已取消选择导出目录，可重新选择或使用系统分享面板。"
                                                 : (error ?: @"导出失败"),
                                             zip_copy.c_str()];
            UIAlertController* done = [UIAlertController
                alertControllerWithTitle:title
                                 message:msg
                          preferredStyle:UIAlertControllerStyleAlert];
            [done addAction:[UIAlertAction
                                actionWithTitle:ok ? @"导出到其他目录" : @"重新选择目录"
                                          style:UIAlertActionStyleDefault
                                        handler:^(UIAlertAction*) {
                                            present_ios_escape_hatch_export_flow(zip_copy);
                                        }]];
            [done addAction:[UIAlertAction
                                actionWithTitle:@"系统分享面板"
                                          style:UIAlertActionStyleDefault
                                        handler:^(UIAlertAction*) {
                                            present_ios_escape_hatch_share_sheet(zip_copy);
                                        }]];
            [done addAction:[UIAlertAction actionWithTitle:@"确定"
                                                     style:UIAlertActionStyleCancel
                                                   handler:nil]];
            [curVc presentViewController:done animated:YES completion:nil];
        });
}

void stage_ios_incoming_url(NSURL* url, bool remove_source_after_copy) {
    if (!url || !url.isFileURL) return;
    auto st = shared_bridge_state();
    std::string base_dir;
    {
        std::lock_guard lock(st->mutex);
        base_dir = st->base_dir;
    }
    if (base_dir.empty()) return;

    const bool accessed = [url startAccessingSecurityScopedResource];
    std::string staged_path;
    @autoreleasepool {
        const std::string src_str = from_ns(url.path);
        const std::filesystem::path src(src_str);
        const std::string fname = src.filename().string();
        if (!fname.empty() && is_supported_mod_archive_name(fname)) {
            std::error_code ec;
            const std::filesystem::path import_dir = std::filesystem::path(base_dir) / "import";
            std::filesystem::create_directories(import_dir, ec);
            if (!ec) {
                std::filesystem::path dst = import_dir / fname;
                if (std::filesystem::exists(dst, ec)) {
                    const std::string stem = src.stem().string();
                    const std::string ext = src.extension().string();
                    dst = import_dir / (stem + "_" + std::to_string(static_cast<long long>(time(nullptr))) + ext);
                }
                std::filesystem::copy_file(src, dst, std::filesystem::copy_options::overwrite_existing, ec);
                if (!ec) {
                    staged_path = dst.generic_string();
                    if (remove_source_after_copy) {
                        std::error_code rm_ec;
                        std::filesystem::remove(src, rm_ec);
                    }
                }
            }
        }
    }
    if (accessed) {
        [url stopAccessingSecurityScopedResource];
    }
    if (!staged_path.empty()) {
        if (auto* host = runtime::RuntimeHost::active_instance()) {
            host->notify_external_archive_dropped(staged_path);
        }
    }
}

void scan_ios_documents_inbox() {
    @autoreleasepool {
        NSArray<NSString*>* docPaths =
            NSSearchPathForDirectoriesInDomains(NSDocumentDirectory, NSUserDomainMask, YES);
        if (!docPaths.firstObject || !docPaths.firstObject.UTF8String) return;
        const std::filesystem::path inbox = std::filesystem::path(docPaths.firstObject.UTF8String) / "Inbox";
        std::error_code ec;
        if (!std::filesystem::is_directory(inbox, ec)) return;
        for (const auto& entry : std::filesystem::directory_iterator(inbox, ec)) {
            if (ec) break;
            std::error_code f_ec;
            if (!entry.is_regular_file(f_ec)) continue;
            NSURL* fileUrl = [NSURL fileURLWithPath:to_ns(entry.path().string())];
            stage_ios_incoming_url(fileUrl, /*remove_source_after_copy=*/true);
        }
    }
}

void refresh_ios_safe_area_cache() {
    auto st = shared_bridge_state();
    UIWindow* win = find_key_window();
    if (!win) return;
    const CGSize sz = win.bounds.size;
    if (sz.width <= 1.0 || sz.height <= 1.0) return;
    const UIEdgeInsets ins = win.safeAreaInsets;
    runtime::SafeAreaInsets fresh{
        static_cast<float>(std::max<CGFloat>(0.0, ins.top) / sz.height),
        static_cast<float>(std::max<CGFloat>(0.0, ins.bottom) / sz.height),
        static_cast<float>(std::max<CGFloat>(0.0, ins.left) / sz.width),
        static_cast<float>(std::max<CGFloat>(0.0, ins.right) / sz.width),
    };
    std::lock_guard lock(st->mutex);
    st->cached_safe_area_norm = fresh;
}

typedef BOOL (*ArkIosOpenUrlImp)(id, SEL, UIApplication*, NSURL*, NSDictionary*);
ArkIosOpenUrlImp g_orig_open_url_imp = nullptr;

BOOL ark_swizzled_app_open_url(id self, SEL _cmd, UIApplication* app, NSURL* url, NSDictionary* options) {
    if (url && url.isFileURL) {
        const std::string fname = std::filesystem::path(from_ns(url.path)).filename().string();
        if (is_supported_mod_archive_name(fname)) {
            dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
                stage_ios_incoming_url(url, /*remove_source_after_copy=*/false);
            });
            return YES;
        }
    }
    if (g_orig_open_url_imp) {
        return g_orig_open_url_imp(self, _cmd, app, url, options);
    }
    return NO;
}

void install_ios_open_url_swizzle() {
    auto st = shared_bridge_state();
    {
        std::lock_guard lock(st->mutex);
        if (st->open_url_swizzled) return;
    }
    id<UIApplicationDelegate> del = [UIApplication sharedApplication].delegate;
    if (!del) return;
    Class cls = object_getClass(del);
    if (!cls) return;
    SEL sel = @selector(application:openURL:options:);
    Method orig = class_getInstanceMethod(cls, sel);
    if (orig) {
        g_orig_open_url_imp = reinterpret_cast<ArkIosOpenUrlImp>(method_getImplementation(orig));
        method_setImplementation(orig, reinterpret_cast<IMP>(&ark_swizzled_app_open_url));
    } else {
        class_addMethod(cls, sel, reinterpret_cast<IMP>(&ark_swizzled_app_open_url), "B@:@@@");
    }
    std::lock_guard lock(st->mutex);
    st->open_url_swizzled = true;
}

} // namespace
} // namespace ark::ios

@interface ArkIosEscapeHatchCoordinator : NSObject <UIGestureRecognizerDelegate>
@property (nonatomic, weak) UIWindow* attachedWindow;
@property (nonatomic, strong) UILongPressGestureRecognizer* threeFingerPress;
@property (nonatomic, strong) UITapGestureRecognizer* cornerTap;
@property (nonatomic, assign) NSInteger cornerTapCount;
@property (nonatomic, assign) NSTimeInterval lastCornerTapTime;
@property (nonatomic, assign) BOOL armed;
@end

@implementation ArkIosEscapeHatchCoordinator

- (BOOL)gestureRecognizer:(UIGestureRecognizer*)gestureRecognizer
    shouldRecognizeSimultaneouslyWithGestureRecognizer:(UIGestureRecognizer*)otherGestureRecognizer {
    (void)gestureRecognizer;
    (void)otherGestureRecognizer;
    return YES;
}

- (void)armOnKeyWindowWithRetry:(NSInteger)attemptsLeft {
    UIWindow* win = ark::ios::find_key_window();
    if (!win) {
        if (attemptsLeft > 0) {
            dispatch_after(dispatch_time(DISPATCH_TIME_NOW, static_cast<int64_t>(0.15 * NSEC_PER_SEC)),
                           dispatch_get_main_queue(), ^{
                               [self armOnKeyWindowWithRetry:attemptsLeft - 1];
                           });
        }
        return;
    }

    ark::ios::refresh_ios_safe_area_cache();
    ark::ios::install_ios_open_url_swizzle();
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
        ark::ios::scan_ios_documents_inbox();
    });

    if (self.attachedWindow == win && self.armed) return;
    self.attachedWindow = win;
    self.armed = YES;
    self.cornerTapCount = 0;
    self.lastCornerTapTime = 0;

    UILongPressGestureRecognizer* lp =
        [[UILongPressGestureRecognizer alloc] initWithTarget:self action:@selector(handleThreeFingerPress:)];
    lp.numberOfTouchesRequired = 3;
    lp.minimumPressDuration = 1.2;
    lp.cancelsTouchesInView = NO;
    lp.delaysTouchesBegan = NO;
    lp.delegate = self;
    [win addGestureRecognizer:lp];
    self.threeFingerPress = lp;

    UITapGestureRecognizer* tap =
        [[UITapGestureRecognizer alloc] initWithTarget:self action:@selector(handleCornerTap:)];
    tap.numberOfTapsRequired = 1;
    tap.cancelsTouchesInView = NO;
    tap.delaysTouchesBegan = NO;
    tap.delegate = self;
    [win addGestureRecognizer:tap];
    self.cornerTap = tap;

    // Auto-disarm after the 3-second startup window so gameplay touches are completely untouched.
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, static_cast<int64_t>(3.0 * NSEC_PER_SEC)),
                   dispatch_get_main_queue(), ^{
                       [self disarm];
                   });
}

- (void)disarm {
    self.armed = NO;
    if (self.threeFingerPress && self.threeFingerPress.view) {
        [self.threeFingerPress.view removeGestureRecognizer:self.threeFingerPress];
    }
    if (self.cornerTap && self.cornerTap.view) {
        [self.cornerTap.view removeGestureRecognizer:self.cornerTap];
    }
    self.threeFingerPress = nil;
    self.cornerTap = nil;
}

- (void)handleThreeFingerPress:(UILongPressGestureRecognizer*)gr {
    if (!self.armed || gr.state != UIGestureRecognizerStateBegan) return;
    [self triggerEscapeHatch];
}

- (void)handleCornerTap:(UITapGestureRecognizer*)gr {
    if (!self.armed || gr.state != UIGestureRecognizerStateEnded) return;
    UIWindow* win = self.attachedWindow;
    if (!win) return;
    const CGPoint pt = [gr locationInView:win];
    const UIEdgeInsets ins = win.safeAreaInsets;
    const CGFloat x0 = ins.left;
    const CGFloat y0 = ins.top;
    if (pt.x < x0 || pt.x > x0 + 120.0 || pt.y < y0 || pt.y > y0 + 120.0) {
        self.cornerTapCount = 0;
        return;
    }
    const NSTimeInterval now = [NSDate timeIntervalSinceReferenceDate];
    if (self.lastCornerTapTime > 0 && (now - self.lastCornerTapTime) > 1.8) {
        self.cornerTapCount = 0;
    }
    self.lastCornerTapTime = now;
    self.cornerTapCount += 1;
    if (self.cornerTapCount >= 5) {
        self.cornerTapCount = 0;
        [self triggerEscapeHatch];
    }
}

- (void)triggerEscapeHatch {
    auto st = ark::ios::shared_bridge_state();
    std::string base_dir;
    {
        std::lock_guard lock(st->mutex);
        if (st->escape_hatch_triggered) return;
        st->escape_hatch_triggered = true;
        base_dir = st->base_dir;
    }
    [self disarm];

    UIViewController* vc = ark::ios::top_view_controller();
    if (!vc) return;

    UIAlertController* ac = [UIAlertController
        alertControllerWithTitle:@"ArkModLoader 安全恢复面板"
                         message:@"已触发启动期主动恢复（不依赖游戏引擎与 Lua）。请选择恢复操作："
                  preferredStyle:UIAlertControllerStyleAlert];

    auto schedule_exit = ^(NSString* msg) {
        UIAlertController* done = [UIAlertController alertControllerWithTitle:@"恢复操作已就绪"
                                                                      message:msg
                                                               preferredStyle:UIAlertControllerStyleAlert];
        [done addAction:[UIAlertAction actionWithTitle:@"立即关闭应用"
                                                 style:UIAlertActionStyleDestructive
                                               handler:^(UIAlertAction*) {
                                                   _exit(0);
                                               }]];
        [vc presentViewController:done animated:YES completion:nil];
    };

    [ac addAction:[UIAlertAction
                      actionWithTitle:@"本次以安全模式重启"
                                style:UIAlertActionStyleDefault
                              handler:^(UIAlertAction*) {
                                  bool ok = false;
                                  if (auto* host = ark::runtime::RuntimeHost::active_instance()) {
                                      ok = host->execute_escape_hatch_action(
                                                   ark::runtime::EscapeHatchAction::SafeModeRestart)
                                               .ok;
                                  }
                                  if (!ok) {
                                      ark::ios::write_plain_recovery_flag(
                                          base_dir, "force_safe_mode.flag", "iOS UIKit escape hatch");
                                  }
                                  schedule_exit(@"已写入一次性安全模式标志。关闭后请重新打开游戏，本次将跳过全部用户 Mod。");
                              }]];

    [ac addAction:[UIAlertAction
                      actionWithTitle:@"禁用最近安装/修改的 Mod 并重启"
                                style:UIAlertActionStyleDefault
                              handler:^(UIAlertAction*) {
                                  std::string detail = "已预约禁用最近修改的 Mod";
                                  bool ok = false;
                                  if (auto* host = ark::runtime::RuntimeHost::active_instance()) {
                                      auto res = host->execute_escape_hatch_action(
                                          ark::runtime::EscapeHatchAction::DisableRecentModAndRestart);
                                      ok = res.ok;
                                      if (!res.detail.empty()) detail = res.detail;
                                  }
                                  if (!ok) {
                                      ark::ios::write_plain_recovery_flag(
                                          base_dir, "disable_recent_mod.flag", "iOS UIKit escape hatch");
                                  }
                                  schedule_exit([NSString stringWithFormat:@"%s。关闭后请重新打开游戏。", detail.c_str()]);
                              }]];

    [ac addAction:[UIAlertAction
                      actionWithTitle:@"导出崩溃与启动日志"
                                style:UIAlertActionStyleDefault
                              handler:^(UIAlertAction*) {
                                  std::string zip_path;
                                  std::string detail = "无法导出日志（运行时未就绪）";
                                  if (auto* host = ark::runtime::RuntimeHost::active_instance()) {
                                      auto res = host->execute_escape_hatch_action(
                                          ark::runtime::EscapeHatchAction::ExportLogs);
                                      if (res.ok) {
                                          zip_path = res.artifact_path;
                                          detail = res.detail;
                                      } else if (!res.detail.empty()) {
                                          detail = res.detail;
                                      }
                                  }
                                  if (!zip_path.empty()) {
                                      ark::ios::present_ios_escape_hatch_export_flow(zip_path);
                                  } else {
                                      UIAlertController* err = [UIAlertController
                                          alertControllerWithTitle:@"日志导出"
                                                           message:ark::ios::to_ns(detail)
                                                    preferredStyle:UIAlertControllerStyleAlert];
                                      [err addAction:[UIAlertAction actionWithTitle:@"好"
                                                                              style:UIAlertActionStyleCancel
                                                                            handler:nil]];
                                      [vc presentViewController:err animated:YES completion:nil];
                                  }
                              }]];

    [ac addAction:[UIAlertAction actionWithTitle:@"取消"
                                           style:UIAlertActionStyleCancel
                                         handler:^(UIAlertAction*) {
                                             std::lock_guard lock(st->mutex);
                                             st->escape_hatch_triggered = false;
                                         }]];

    [vc presentViewController:ac animated:YES completion:nil];
}

@end

namespace ark::ios {

void install_ios_startup_escape_hatch_and_handoff(const std::string& base_dir) {
    auto st = shared_bridge_state();
    {
        std::lock_guard lock(st->mutex);
        st->base_dir = base_dir;
        if (st->escape_hatch_installed) return;
        st->escape_hatch_installed = true;
    }
    static ArkIosEscapeHatchCoordinator* s_coordinator = nil;
    dispatch_async(dispatch_get_main_queue(), ^{
        if (!s_coordinator) {
            s_coordinator = [[ArkIosEscapeHatchCoordinator alloc] init];
        }
        [s_coordinator armOnKeyWindowWithRetry:40];
        [[NSNotificationCenter defaultCenter]
            addObserverForName:UIApplicationDidBecomeActiveNotification
                        object:nil
                         queue:[NSOperationQueue mainQueue]
                    usingBlock:^(NSNotification*) {
                        refresh_ios_safe_area_cache();
                        install_ios_open_url_swizzle();
                        dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
                            scan_ios_documents_inbox();
                        });
                    }];
        [[NSNotificationCenter defaultCenter]
            addObserverForName:UIDeviceOrientationDidChangeNotification
                        object:nil
                         queue:[NSOperationQueue mainQueue]
                    usingBlock:^(NSNotification*) {
                        refresh_ios_safe_area_cache();
                    }];
    });
}

} // namespace ark::ios

#endif // __APPLE__ && __MACH__
