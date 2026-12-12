#if defined(__APPLE__) && defined(__MACH__)

#include "ios_platform_bridge.hpp"

#import <CoreGraphics/CoreGraphics.h>
#import <Foundation/Foundation.h>
#import <ImageIO/ImageIO.h>
#import <MetricKit/MetricKit.h>
#import <OSLog/OSLog.h>
#import <UIKit/UIKit.h>
#import <objc/runtime.h>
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

@interface ArkIosDocumentPickerDelegate : NSObject <UIDocumentPickerDelegate>
@property (nonatomic, assign) uint64_t requestId;
@property (nonatomic, assign) BOOL directoryMode;
@end

@interface ArkIosMetricSubscriber : NSObject <MXMetricManagerSubscriber>
@property (nonatomic, strong) NSMutableArray<MXDiagnosticPayload*>* incoming;
@end

@implementation ArkIosMetricSubscriber
- (void)didReceiveDiagnosticPayloads:(NSArray<MXDiagnosticPayload*>*)payloads {
    @synchronized(self) {
        if (payloads) [self.incoming addObjectsFromArray:payloads];
    }
}
@end

namespace ark::ios {
namespace {

using runtime::PlatformBridgeService;

struct IosBridgeState {
    std::string staging_root;
    std::string base_dir;
    core::ILogger* logger = nullptr;
    std::mutex mutex;
    UIView* input_blocker = nil;
    ArkIosDocumentPickerDelegate* active_picker_delegate = nil;
    ArkIosMetricSubscriber* metric_subscriber = nil;
    NSDate* last_unified_date = nil;
    runtime::SafeAreaInsets cached_safe_area_norm{};
    bool escape_hatch_installed = false;
    bool escape_hatch_triggered = false;
    bool open_url_swizzled = false;
};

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

void parse_rgba_hex(const std::string& hex, CGFloat out[4],
                    CGFloat def_r, CGFloat def_g, CGFloat def_b, CGFloat def_a) {
    out[0] = def_r;
    out[1] = def_g;
    out[2] = def_b;
    out[3] = def_a;
    std::string s = hex;
    if (!s.empty() && s[0] == '#') s.erase(0, 1);
    if (s.size() != 6 && s.size() != 8) return;
    auto hex_byte = [&](size_t idx) -> int {
        auto nibble = [](char c) -> int {
            if (c >= '0' && c <= '9') return c - '0';
            if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
            if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
            return -1;
        };
        const int hi = nibble(s[idx]);
        const int lo = nibble(s[idx + 1]);
        return (hi >= 0 && lo >= 0) ? ((hi << 4) | lo) : -1;
    };
    const int r = hex_byte(0);
    const int g = hex_byte(2);
    const int b = hex_byte(4);
    const int a = (s.size() == 8) ? hex_byte(6) : 255;
    if (r < 0 || g < 0 || b < 0 || a < 0) return;
    out[0] = static_cast<CGFloat>(r) / 255.0;
    out[1] = static_cast<CGFloat>(g) / 255.0;
    out[2] = static_cast<CGFloat>(b) / 255.0;
    out[3] = static_cast<CGFloat>(a) / 255.0;
}

std::string json_get_string(const core::json::JsonVal& obj, std::string_view key,
                            std::string_view fallback = {}) {
    if (const auto* v = obj.find(key)) {
        return v->as_str(fallback);
    }
    return std::string(fallback);
}

double json_get_number(const core::json::JsonVal& obj, std::string_view key, double fallback) {
    if (const auto* v = obj.find(key)) {
        return v->as_num(fallback);
    }
    return fallback;
}

runtime::ImageProcessResult process_image_ios_impl(const std::string& spec_json) {
    runtime::ImageProcessResult res{};
    @autoreleasepool {
        auto parsed = core::json::parse(spec_json);
        if (!parsed || !parsed->is_obj()) {
            res.error = "Invalid process_image JSON payload";
            return res;
        }
        const auto& obj = *parsed;
        const std::string src_path = json_get_string(obj, "src_path");
        const std::string dst_path = json_get_string(obj, "dst_path");
        const int32_t width = std::clamp(static_cast<int32_t>(json_get_number(obj, "width", 512)), 16, 4096);
        const int32_t height = std::clamp(static_cast<int32_t>(json_get_number(obj, "height", 512)), 16, 4096);
        const std::string fit = json_get_string(obj, "fit", "cover_crop");
        std::string format = json_get_string(obj, "format");
        const int32_t quality = std::clamp(static_cast<int32_t>(json_get_number(obj, "quality", 92)), 1, 100);
        const std::string bg_color = json_get_string(obj, "bg_color", "#000000FF");
        const uint64_t max_px = std::clamp<uint64_t>(
            static_cast<uint64_t>(json_get_number(obj, "max_input_pixels", 33554432.0)),
            256ull, 67108864ull);

        if (src_path.empty() || dst_path.empty()) {
            res.error = "src_path and dst_path are required";
            return res;
        }

        NSURL* srcUrl = [NSURL fileURLWithPath:to_ns(src_path)];
        CGImageSourceRef src = CGImageSourceCreateWithURL((__bridge CFURLRef)srcUrl, nil);
        if (!src) {
            res.error = "Failed to open source image";
            return res;
        }
        CFDictionaryRef props = CGImageSourceCopyPropertiesAtIndex(src, 0, nil);
        uint64_t src_w = 0, src_h = 0;
        if (props) {
            NSNumber* wn = (__bridge NSNumber*)CFDictionaryGetValue(props, kCGImagePropertyPixelWidth);
            NSNumber* hn = (__bridge NSNumber*)CFDictionaryGetValue(props, kCGImagePropertyPixelHeight);
            src_w = wn ? wn.unsignedLongLongValue : 0;
            src_h = hn ? hn.unsignedLongLongValue : 0;
            CFRelease(props);
        }
        if (src_w == 0 || src_h == 0 || (src_w * src_h) > max_px) {
            CFRelease(src);
            res.error = "Source image dimensions invalid or exceed max_input_pixels";
            return res;
        }

        CGImageRef cgImg = CGImageSourceCreateImageAtIndex(src, 0, nil);
        CFRelease(src);
        if (!cgImg) {
            res.error = "Failed to decode source image";
            return res;
        }

        CGColorSpaceRef cs = CGColorSpaceCreateDeviceRGB();
        CGContextRef ctx = CGBitmapContextCreate(
            nullptr, static_cast<size_t>(width), static_cast<size_t>(height), 8,
            static_cast<size_t>(width) * 4u, cs,
            static_cast<uint32_t>(kCGImageAlphaPremultipliedLast) |
                static_cast<uint32_t>(kCGBitmapByteOrder32Big));
        CGColorSpaceRelease(cs);
        if (!ctx) {
            CGImageRelease(cgImg);
            res.error = "Failed to allocate CoreGraphics bitmap context";
            return res;
        }

        CGFloat bg[4];
        parse_rgba_hex(bg_color, bg, 0.0, 0.0, 0.0, 1.0);
        CGContextSetRGBFillColor(ctx, bg[0], bg[1], bg[2], bg[3]);
        CGContextFillRect(ctx, CGRectMake(0, 0, width, height));
        CGContextSetInterpolationQuality(ctx, kCGInterpolationHigh);

        const CGFloat sw = static_cast<CGFloat>(CGImageGetWidth(cgImg));
        const CGFloat sh = static_cast<CGFloat>(CGImageGetHeight(cgImg));
        const CGFloat dw = static_cast<CGFloat>(width);
        const CGFloat dh = static_cast<CGFloat>(height);
        CGRect draw_rect = CGRectMake(0, 0, dw, dh);
        if (fit == "contain") {
            const CGFloat scale = std::min(dw / sw, dh / sh);
            const CGFloat rw = sw * scale;
            const CGFloat rh = sh * scale;
            draw_rect = CGRectMake((dw - rw) * 0.5, (dh - rh) * 0.5, rw, rh);
        } else if (fit != "stretch") {
            // cover_crop
            const CGFloat scale = std::max(dw / sw, dh / sh);
            const CGFloat rw = sw * scale;
            const CGFloat rh = sh * scale;
            draw_rect = CGRectMake((dw - rw) * 0.5, (dh - rh) * 0.5, rw, rh);
        }
        CGContextDrawImage(ctx, draw_rect, cgImg);
        CGImageRelease(cgImg);

        CGImageRef outCg = CGBitmapContextCreateImage(ctx);
        CGContextRelease(ctx);
        if (!outCg) {
            res.error = "Failed to snapshot resized CGImage";
            return res;
        }

        if (format.empty()) {
            const auto ext = std::filesystem::path(dst_path).extension().string();
            if (ext == ".jpg" || ext == ".JPG" || ext == ".jpeg" || ext == ".JPEG") {
                format = "jpeg";
            } else {
                format = "png";
            }
        }
        UIImage* outUi = [UIImage imageWithCGImage:outCg];
        CGImageRelease(outCg);
        NSData* encoded = (format == "jpeg" || format == "jpg")
                              ? UIImageJPEGRepresentation(outUi, static_cast<CGFloat>(quality) / 100.0)
                              : UIImagePNGRepresentation(outUi);
        if (!encoded) {
            res.error = "Failed to encode output image";
            return res;
        }

        std::error_code ec;
        std::filesystem::path dst(dst_path);
        if (dst.has_parent_path()) {
            std::filesystem::create_directories(dst.parent_path(), ec);
        }
        NSError* writeErr = nil;
        if (![encoded writeToFile:to_ns(dst_path) options:NSDataWritingAtomic error:&writeErr]) {
            res.error = writeErr ? from_ns(writeErr.localizedDescription) : "Failed writing output image";
            return res;
        }

        res.ok = true;
        res.width = width;
        res.height = height;
        res.bytes = static_cast<uint64_t>(encoded.length);
        return res;
    }
}

runtime::ImageProcessResult render_placeholder_cover_ios_impl(const std::string& spec_json) {
    runtime::ImageProcessResult res{};
    @autoreleasepool {
        auto parsed = core::json::parse(spec_json);
        if (!parsed || !parsed->is_obj()) {
            res.error = "Invalid render_placeholder_cover JSON payload";
            return res;
        }
        const auto& obj = *parsed;
        const std::string dst_path = json_get_string(obj, "dst_path");
        const std::string title = json_get_string(obj, "title");
        const std::string subtitle = json_get_string(obj, "subtitle");
        const int32_t width = std::clamp(static_cast<int32_t>(json_get_number(obj, "width", 272)), 16, 4096);
        const int32_t height = std::clamp(static_cast<int32_t>(json_get_number(obj, "height", 360)), 16, 4096);
        const std::string top_hex = json_get_string(obj, "bg_top_color", "#2A2440");
        const std::string bot_hex = json_get_string(obj, "bg_bottom_color", "#141124");
        const std::string acc_hex = json_get_string(obj, "accent_color", "#9A7CFF");

        if (dst_path.empty()) {
            res.error = "dst_path is required";
            return res;
        }

        CGSize sz = CGSizeMake(width, height);
        UIGraphicsBeginImageContextWithOptions(sz, YES, 1.0);
        CGContextRef ctx = UIGraphicsGetCurrentContext();
        if (!ctx) {
            UIGraphicsEndImageContext();
            res.error = "Failed to create CoreGraphics image context";
            return res;
        }

        CGFloat topC[4], botC[4], accC[4];
        parse_rgba_hex(top_hex, topC, 0.16, 0.14, 0.25, 1.0);
        parse_rgba_hex(bot_hex, botC, 0.08, 0.07, 0.14, 1.0);
        parse_rgba_hex(acc_hex, accC, 0.60, 0.49, 1.0, 1.0);

        CGColorSpaceRef cs = CGColorSpaceCreateDeviceRGB();
        CGFloat comps[8] = {topC[0], topC[1], topC[2], topC[3], botC[0], botC[1], botC[2], botC[3]};
        CGFloat locs[2] = {0.0, 1.0};
        CGGradientRef grad = CGGradientCreateWithColorComponents(cs, comps, locs, 2);
        CGContextDrawLinearGradient(ctx, grad, CGPointMake(0, 0), CGPointMake(0, height), 0);
        CGGradientRelease(grad);
        CGColorSpaceRelease(cs);

        // Accent border & top stripe
        CGContextSetRGBFillColor(ctx, accC[0], accC[1], accC[2], 0.85);
        CGContextFillRect(ctx, CGRectMake(0, 0, width, std::max<CGFloat>(4.0, height * 0.02)));
        CGContextSetRGBStrokeColor(ctx, accC[0], accC[1], accC[2], 0.45);
        CGContextSetLineWidth(ctx, 2.0);
        CGContextStrokeRect(ctx, CGRectMake(6, 6, width - 12, height - 12));

        NSMutableParagraphStyle* para = [[NSMutableParagraphStyle alloc] init];
        para.alignment = NSTextAlignmentCenter;
        para.lineBreakMode = NSLineBreakByWordWrapping;

        const CGFloat titleSize = std::max<CGFloat>(14.0, std::min<CGFloat>(width, height) * 0.10);
        NSDictionary* titleAttrs = @{
            NSFontAttributeName: [UIFont boldSystemFontOfSize:titleSize],
            NSForegroundColorAttributeName: [UIColor whiteColor],
            NSParagraphStyleAttributeName: para,
        };
        [to_ns(title) drawInRect:CGRectMake(16, height * 0.36, width - 32, height * 0.32)
                  withAttributes:titleAttrs];

        if (!subtitle.empty()) {
            const CGFloat subSize = std::max<CGFloat>(11.0, titleSize * 0.62);
            NSDictionary* subAttrs = @{
                NSFontAttributeName: [UIFont systemFontOfSize:subSize],
                NSForegroundColorAttributeName: [UIColor colorWithWhite:0.84 alpha:1.0],
                NSParagraphStyleAttributeName: para,
            };
            [to_ns(subtitle) drawInRect:CGRectMake(16, height * 0.68, width - 32, height * 0.22)
                         withAttributes:subAttrs];
        }

        UIImage* img = UIGraphicsGetImageFromCurrentImageContext();
        UIGraphicsEndImageContext();
        NSData* png = img ? UIImagePNGRepresentation(img) : nil;
        if (!png) {
            res.error = "Failed to render placeholder cover PNG";
            return res;
        }
        std::error_code ec;
        std::filesystem::path dst(dst_path);
        if (dst.has_parent_path()) {
            std::filesystem::create_directories(dst.parent_path(), ec);
        }
        NSError* writeErr = nil;
        if (![png writeToFile:to_ns(dst_path) options:NSDataWritingAtomic error:&writeErr]) {
            res.error = writeErr ? from_ns(writeErr.localizedDescription) : "Failed writing placeholder cover";
            return res;
        }

        res.ok = true;
        res.width = width;
        res.height = height;
        res.bytes = static_cast<uint64_t>(png.length);
        return res;
    }
}

void copy_picked_item_to_staging(uint64_t req_id, BOOL directory_mode, NSURL* url) {
    auto st = shared_bridge_state();
    std::string staging_root;
    {
        std::lock_guard lock(st->mutex);
        staging_root = st->staging_root;
    }
    if (!url) {
        if (auto target = PlatformBridgeService::acquire_callback_target())
            target->post_picker_result(req_id, false, "", "Selection cancelled");
        return;
    }

    const bool accessed = [url startAccessingSecurityScopedResource];
    std::string staged_path;
    std::string error;
    bool ok = false;

    @autoreleasepool {
        const std::string src = from_ns(url.path);
        const std::string leaf = std::filesystem::path(src).filename().string();
        std::filesystem::path stage_dir =
            std::filesystem::path(staging_root) / ("pick_" + std::to_string(req_id));
        std::error_code ec;
        std::filesystem::remove_all(stage_dir, ec);
        ec.clear();
        std::filesystem::create_directories(stage_dir, ec);
        if (ec) {
            error = "Failed to create staging directory: " + ec.message();
        } else if (directory_mode) {
            std::filesystem::copy(src, stage_dir,
                                  std::filesystem::copy_options::recursive |
                                      std::filesystem::copy_options::overwrite_existing,
                                  ec);
            if (ec) {
                error = "Failed copying selected directory: " + ec.message();
            } else {
                staged_path = stage_dir.string();
                ok = true;
            }
        } else {
            const std::filesystem::path dst = stage_dir / (leaf.empty() ? "picked.bin" : leaf);
            std::filesystem::copy_file(src, dst, std::filesystem::copy_options::overwrite_existing, ec);
            if (ec) {
                error = "Failed copying selected file: " + ec.message();
            } else {
                staged_path = dst.string();
                ok = true;
            }
        }
    }

    if (accessed) {
        [url stopAccessingSecurityScopedResource];
    }
    if (auto target = PlatformBridgeService::acquire_callback_target()) {
        target->post_picker_result(req_id, ok, std::move(staged_path), std::move(error));
    }
}

} // namespace
} // namespace ark::ios

@implementation ArkIosDocumentPickerDelegate

- (void)documentPicker:(UIDocumentPickerViewController*)controller
didPickDocumentsAtURLs:(NSArray<NSURL*>*)urls {
    (void)controller;
    NSURL* first = urls.firstObject;
    const uint64_t reqId = self.requestId;
    const BOOL dirMode = self.directoryMode;
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
        ark::ios::copy_picked_item_to_staging(reqId, dirMode, first);
    });
    auto st = ark::ios::shared_bridge_state();
    if (st) {
        std::lock_guard lock(st->mutex);
        if (st->active_picker_delegate == self) st->active_picker_delegate = nil;
    }
}

- (void)documentPickerWasCancelled:(UIDocumentPickerViewController*)controller {
    (void)controller;
    auto st = ark::ios::shared_bridge_state();
    if (auto target = ark::runtime::PlatformBridgeService::acquire_callback_target()) {
        target->post_picker_result(self.requestId, false, "", "Selection cancelled");
    }
    if (st) {
        std::lock_guard lock(st->mutex);
        if (st->active_picker_delegate == self) st->active_picker_delegate = nil;
    }
}

@end

namespace ark::ios {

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

    dispatch.pick_directory = [st](uint64_t req_id) {
        dispatch_async(dispatch_get_main_queue(), ^{
            UIViewController* vc = top_view_controller();
            if (!vc) {
                if (auto target = PlatformBridgeService::acquire_callback_target()) {
                    target->post_picker_result(req_id, false, "", "No active UIViewController");
                }
                return;
            }
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
            UIDocumentPickerViewController* picker =
                [[UIDocumentPickerViewController alloc] initWithDocumentTypes:@[@"public.folder"]
                                                                       inMode:UIDocumentPickerModeOpen];
#pragma clang diagnostic pop
            ArkIosDocumentPickerDelegate* del = [[ArkIosDocumentPickerDelegate alloc] init];
            del.requestId = req_id;
            del.directoryMode = YES;
            {
                std::lock_guard lock(st->mutex);
                st->active_picker_delegate = del;
            }
            picker.delegate = del;
            picker.allowsMultipleSelection = NO;
            [vc presentViewController:picker animated:YES completion:nil];
        });
    };

    dispatch.pick_file = [st](uint64_t req_id, const std::string& /*mime_type*/) {
        dispatch_async(dispatch_get_main_queue(), ^{
            UIViewController* vc = top_view_controller();
            if (!vc) {
                if (auto target = PlatformBridgeService::acquire_callback_target()) {
                    target->post_picker_result(req_id, false, "", "No active UIViewController");
                }
                return;
            }
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
            UIDocumentPickerViewController* picker =
                [[UIDocumentPickerViewController alloc] initWithDocumentTypes:@[@"public.item", @"public.data"]
                                                                       inMode:UIDocumentPickerModeImport];
#pragma clang diagnostic pop
            ArkIosDocumentPickerDelegate* del = [[ArkIosDocumentPickerDelegate alloc] init];
            del.requestId = req_id;
            del.directoryMode = NO;
            {
                std::lock_guard lock(st->mutex);
                st->active_picker_delegate = del;
            }
            picker.delegate = del;
            picker.allowsMultipleSelection = NO;
            [vc presentViewController:picker animated:YES completion:nil];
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

    dispatch.process_image = [](uint64_t req_id, const std::string& spec_json) {
        dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
            auto result = process_image_ios_impl(spec_json);
            if (auto target = PlatformBridgeService::acquire_callback_target()) {
                target->post_image_result(req_id, std::move(result));
            }
        });
    };

    dispatch.render_placeholder_cover = [](uint64_t req_id, const std::string& spec_json) {
        dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
            auto result = render_placeholder_cover_ios_impl(spec_json);
            if (auto target = PlatformBridgeService::acquire_callback_target()) {
                target->post_image_result(req_id, std::move(result));
            }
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

            const auto* hdr = reinterpret_cast<const struct mach_header_64*>(_dyld_get_image_header(0));
            unsigned long seg_sz = 0;
            info.has_static_bridge = (hdr && getsegmentdata(hdr, "__ARK_DATA", &seg_sz) != nullptr && seg_sz > 0) ? 1u : 0u;
            return true;
        }
    };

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

    bridge.bind_jni_dispatch(std::move(dispatch));
    if (logger) {
        logger->log(ARK_LOG_INFO, "PlatformBridge",
                    "Bound iOS UIKit/CoreGraphics/MetricKit PlatformBridge (alerts, forms, toast, picker, image, diagnostics, IPA updater, safe-area)");
    }
}

core::VfsApkAssetLister make_ios_bundle_asset_lister() {
    return [](std::string_view prefix, bool recursive,
              const std::function<bool(std::string_view)>& emit) {
        if (!emit) return;
        @autoreleasepool {
            NSString* resRoot = NSBundle.mainBundle.resourcePath;
            if (!resRoot || !resRoot.UTF8String) return;
            const std::filesystem::path root(resRoot.UTF8String);
            std::filesystem::path dir = root;
            if (!prefix.empty()) {
                dir /= std::string(prefix);
            }
            std::error_code ec;
            if (!std::filesystem::is_directory(dir, ec) || ec) {
                return;
            }
            std::vector<std::string> results;
            auto collect_entry = [&](const std::filesystem::directory_entry& entry) {
                std::error_code st_ec;
                if (!entry.is_regular_file(st_ec) || st_ec) return;
                const std::string rel = std::filesystem::relative(entry.path(), root, st_ec).generic_string();
                if (!st_ec && !rel.empty() && rel[0] != '.') {
                    results.push_back(rel);
                }
            };
            if (recursive) {
                for (const auto& entry : std::filesystem::recursive_directory_iterator(dir, ec)) {
                    if (ec) break;
                    collect_entry(entry);
                }
            } else {
                for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
                    if (ec) break;
                    collect_entry(entry);
                }
            }
            std::sort(results.begin(), results.end());
            for (const auto& rel : results) {
                if (!emit(rel)) break;
            }
        }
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
                                      NSURL* fileUrl = [NSURL fileURLWithPath:ark::ios::to_ns(zip_path)];
                                      UIActivityViewController* avc = [[UIActivityViewController alloc]
                                          initWithActivityItems:@[fileUrl]
                                          applicationActivities:nil];
                                      if (avc.popoverPresentationController) {
                                          avc.popoverPresentationController.sourceView = vc.view;
                                          avc.popoverPresentationController.sourceRect = CGRectMake(
                                              vc.view.bounds.size.width * 0.5,
                                              vc.view.bounds.size.height * 0.5, 1, 1);
                                      }
                                      [vc presentViewController:avc animated:YES completion:nil];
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
