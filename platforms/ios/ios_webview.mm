#if defined(__APPLE__) && defined(__MACH__)

#include "ios_webview.hpp"
#include "ios_platform_internal.hpp"

#import <Foundation/Foundation.h>
#import <UIKit/UIKit.h>
#import <WebKit/WebKit.h>
#include <objc/message.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "webview_service/webview_service.hpp"

@interface ArkIosWebViewDelegate : NSObject <WKURLSchemeHandler, WKNavigationDelegate, WKScriptMessageHandler>
@property (nonatomic, assign) uint64_t handle;
@property (nonatomic, weak) UIView* scrimView;
@property (nonatomic, weak) WKWebView* webView;
@property (nonatomic, assign) BOOL revealed;
@property (nonatomic, assign) BOOL backdropDismiss;
@property (nonatomic, assign) BOOL transparent;
- (void)revealIfNeeded;
- (void)handleBackdropTap:(UITapGestureRecognizer*)gr;
@end

namespace ark::ios {
namespace {
void ensure_ios_audio_session_mixable();
void push_ios_safe_area_to_webview(WKWebView* wv, UIView* refView);
} // namespace
} // namespace ark::ios

@implementation ArkIosWebViewDelegate

- (void)revealIfNeeded {
    if (self.revealed || !self.webView) return;
    self.revealed = YES;
    WKWebView* wv = self.webView;
    ark::ios::push_ios_safe_area_to_webview(wv, self.scrimView ?: wv);
    ark::ios::ensure_ios_audio_session_mixable();
    NSString* revealJs = @"window.__arkWebReceive && window.__arkWebReceive({type:'event',event:'ark:revealed',payload:{}});";
    if (self.transparent) {
        wv.alpha = 1.0;
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW, static_cast<int64_t>(0.055 * NSEC_PER_SEC)),
                       dispatch_get_main_queue(), ^{
                           if (self.webView) {
                               ark::ios::push_ios_safe_area_to_webview(self.webView, self.scrimView ?: self.webView);
                               [self.webView evaluateJavaScript:revealJs completionHandler:nil];
                           }
                       });
    } else {
        [UIView animateWithDuration:0.14 animations:^{
            wv.alpha = 1.0;
        } completion:^(BOOL) {
            if (self.webView) {
                ark::ios::push_ios_safe_area_to_webview(self.webView, self.scrimView ?: self.webView);
                [self.webView evaluateJavaScript:revealJs completionHandler:nil];
            }
        }];
    }
}

- (void)handleBackdropTap:(UITapGestureRecognizer*)gr {
    if (!self.backdropDismiss || !self.scrimView || !self.webView) return;
    CGPoint pt = [gr locationInView:self.scrimView];
    UIView* card = self.webView.superview;
    if (card && card != self.scrimView && CGRectContainsPoint(card.frame, pt)) {
        return;
    }
    const uint64_t h = self.handle;
    if (auto svc = ark::runtime::WebViewService::acquire_callback_target()) {
        svc->post_closed(h, "backdrop_dismiss");
    }
}

- (void)webView:(WKWebView*)webView startURLSchemeTask:(id<WKURLSchemeTask>)urlSchemeTask {
    (void)webView;
    NSURL* url = urlSchemeTask.request.URL;
    const std::string urlStr = ark::ios::from_ns(url.absoluteString ?: @"");

    ark::runtime::WebViewAssetResponse resp;
    if (auto svc = ark::runtime::WebViewService::acquire_callback_target()) {
        resp = svc->resolve_asset(self.handle, urlStr);
    } else {
        resp.status_code = 503;
        resp.mime_type = "text/plain; charset=utf-8";
        resp.csp_header = ark::runtime::WebViewService::strict_csp_header();
        resp.body = "WebViewService unavailable";
    }

    NSMutableDictionary<NSString*, NSString*>* headers = [NSMutableDictionary dictionary];
    headers[@"Content-Type"] = ark::ios::to_ns(resp.mime_type);
    if (!resp.csp_header.empty()) {
        headers[@"Content-Security-Policy"] = ark::ios::to_ns(resp.csp_header);
    }
    headers[@"Cache-Control"] = @"no-store";
    headers[@"X-Content-Type-Options"] = @"nosniff";
    headers[@"Access-Control-Allow-Origin"] = @"*";

    NSHTTPURLResponse* httpResp =
        [[NSHTTPURLResponse alloc] initWithURL:url
                                    statusCode:resp.status_code
                                   HTTPVersion:@"HTTP/1.1"
                                  headerFields:headers];
    NSData* data = [NSData dataWithBytes:resp.body.data() length:resp.body.size()];
    @try {
        [urlSchemeTask didReceiveResponse:httpResp];
        [urlSchemeTask didReceiveData:data];
        [urlSchemeTask didFinish];
    } @catch (NSException*) {
    }
}

- (void)webView:(WKWebView*)webView stopURLSchemeTask:(id<WKURLSchemeTask>)urlSchemeTask {
    (void)webView;
    (void)urlSchemeTask;
}

- (void)webView:(WKWebView*)webView
decidePolicyForNavigationAction:(WKNavigationAction*)navigationAction
decisionHandler:(void (^)(WKNavigationActionPolicy))decisionHandler {
    (void)webView;
    NSURL* url = navigationAction.request.URL;
    NSString* scheme = url.scheme.lowercaseString ?: @"";
    if ([scheme isEqualToString:@"ark-mod"] || [url.absoluteString isEqualToString:@"about:blank"]) {
        decisionHandler(WKNavigationActionPolicyAllow);
    } else {
        decisionHandler(WKNavigationActionPolicyCancel);
    }
}

- (void)webView:(WKWebView*)webView didFinishNavigation:(WKNavigation*)navigation {
    (void)webView;
    (void)navigation;
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, static_cast<int64_t>(0.30 * NSEC_PER_SEC)),
                   dispatch_get_main_queue(), ^{
                       [self revealIfNeeded];
                   });
}

- (void)webViewWebContentProcessDidTerminate:(WKWebView*)webView {
    (void)webView;
    const uint64_t h = self.handle;
    if (self.scrimView) {
        [self.scrimView removeFromSuperview];
    }
    if (auto svc = ark::runtime::WebViewService::acquire_callback_target()) {
        svc->post_render_process_gone(h, true);
    }
}

- (void)userContentController:(WKUserContentController*)userContentController
      didReceiveScriptMessage:(WKScriptMessage*)message {
    (void)userContentController;
    if (![message.body isKindOfClass:[NSString class]]) return;
    NSString* body = (NSString*)message.body;
    const std::string raw = ark::ios::from_ns(body);
    if (raw.find("\"type\":\"ready\"") != std::string::npos ||
        raw.find("\"type\": \"ready\"") != std::string::npos) {
        [self revealIfNeeded];
    }
    if (auto svc = ark::runtime::WebViewService::acquire_callback_target()) {
        svc->post_js_message(self.handle, raw);
    }
}

@end

namespace ark::ios {

namespace {

struct IosWebViewSlot {
    UIView* scrim = nil;
    WKWebView* webView = nil;
    ArkIosWebViewDelegate* delegate = nil;
    NSString* entryUrl = nil;
};

struct IosWebViewManagerState {
    std::mutex mutex;
    std::unordered_map<uint64_t, IosWebViewSlot> slots;
    WKContentRuleList* offlineRuleList = nil;
    bool ruleCompileStarted = false;
};

void compile_offline_content_rules_once(const std::shared_ptr<IosWebViewManagerState>& st) {
    {
        std::lock_guard lock(st->mutex);
        if (st->ruleCompileStarted) return;
        st->ruleCompileStarted = true;
    }
    Class storeCls = NSClassFromString(@"WKContentRuleListStore");
    if (!storeCls) return;
    WKContentRuleListStore* store = [storeCls defaultStore];
    if (!store) return;

    NSString* rulesJson =
        @"[{\"trigger\":{\"url-filter\":\"^(http|https|ws|wss)://\"},\"action\":{\"type\":\"block\"}}]";
    [store compileContentRuleListForIdentifier:@"ark.webview.offline.block"
                        encodedContentRuleList:rulesJson
                             completionHandler:^(WKContentRuleList* list, NSError* error) {
                                 (void)error;
                                 if (!list) return;
                                 std::lock_guard lock(st->mutex);
                                 st->offlineRuleList = list;
                             }];
}

std::mutex g_ios_safe_area_mutex;
runtime::WebViewSafeAreaInsets g_ios_cached_safe_area{};
std::atomic<bool> g_ios_audio_observer_installed{false};

// Dynamically configure AVAudioSession via Objective-C runtime (adds ZERO extra LC_LOAD_DYLIB
// dependencies!) with Playback + MixWithOthers so WKWebView WebAudio NEVER interrupts/suspends
// Arcaea's FMOD CoreAudio output and iPhone Ring/Silent switch does not silence game audio.
void ensure_ios_audio_session_mixable() {
    @autoreleasepool {
        Class cls = NSClassFromString(@"AVAudioSession");
        if (!cls) return;
        SEL sharedSel = NSSelectorFromString(@"sharedInstance");
        if (![cls respondsToSelector:sharedSel]) return;
        id session = reinterpret_cast<id (*)(id, SEL)>(objc_msgSend)(cls, sharedSel);
        if (!session) return;

        // AVAudioSessionCategoryPlayback = @"AVAudioSessionCategoryPlayback"
        // AVAudioSessionCategoryOptionMixWithOthers = (1 << 0) = 1
        SEL setCatOptsSel = NSSelectorFromString(@"setCategory:withOptions:error:");
        if ([session respondsToSelector:setCatOptsSel]) {
            NSError* err = nil;
            reinterpret_cast<BOOL (*)(id, SEL, NSString*, NSUInteger, NSError**)>(objc_msgSend)(
                session, setCatOptsSel, @"AVAudioSessionCategoryPlayback", static_cast<NSUInteger>(1), &err);
        }
        SEL setActiveSel = NSSelectorFromString(@"setActive:error:");
        if ([session respondsToSelector:setActiveSel]) {
            NSError* err = nil;
            reinterpret_cast<BOOL (*)(id, SEL, BOOL, NSError**)>(objc_msgSend)(
                session, setActiveSel, YES, &err);
        }
    }
}

void install_ios_audio_interruption_observer_once() {
    bool expected = false;
    if (!g_ios_audio_observer_installed.compare_exchange_strong(expected, true)) return;
    ensure_ios_audio_session_mixable();
    [NSNotificationCenter.defaultCenter
        addObserverForName:@"AVAudioSessionInterruptionNotification"
                    object:nil
                     queue:NSOperationQueue.mainQueue
                usingBlock:^(NSNotification* note) {
                    NSNumber* typeVal = note.userInfo[@"AVAudioSessionInterruptionTypeKey"];
                    // AVAudioSessionInterruptionTypeEnded == 0
                    if (typeVal && typeVal.unsignedIntegerValue == 0) {
                        ensure_ios_audio_session_mixable();
                    }
                }];
}

runtime::WebViewSafeAreaInsets sample_and_cache_safe_area_main(UIView* refView) {
    runtime::WebViewSafeAreaInsets out{};
    UIWindow* win = refView ? refView.window : nil;
    if (!win) win = find_key_window();
    UIView* basis = win ? static_cast<UIView*>(win) : refView;
    if (!basis) return out;
    const CGSize sz = basis.bounds.size;
    if (sz.width <= 1.0 || sz.height <= 1.0) return out;
    const UIEdgeInsets ins = basis.safeAreaInsets;
    out.top = static_cast<float>(std::clamp(static_cast<double>(std::max<CGFloat>(0.0, ins.top) / sz.height), 0.0, 0.45));
    out.bottom = static_cast<float>(std::clamp(static_cast<double>(std::max<CGFloat>(0.0, ins.bottom) / sz.height), 0.0, 0.45));
    out.left = static_cast<float>(std::clamp(static_cast<double>(std::max<CGFloat>(0.0, ins.left) / sz.width), 0.0, 0.45));
    out.right = static_cast<float>(std::clamp(static_cast<double>(std::max<CGFloat>(0.0, ins.right) / sz.width), 0.0, 0.45));
    {
        std::lock_guard lock(g_ios_safe_area_mutex);
        g_ios_cached_safe_area = out;
    }
    return out;
}

void push_ios_safe_area_to_webview(WKWebView* wv, UIView* refView) {
    if (!wv) return;
    UIWindow* win = (refView && refView.window) ? refView.window : (wv.window ?: find_key_window());
    UIView* basis = win ? static_cast<UIView*>(win) : (refView ?: wv);
    if (!basis) return;
    (void)sample_and_cache_safe_area_main(basis);
    const UIEdgeInsets ins = basis.safeAreaInsets;
    char js[320]{};
    std::snprintf(js, sizeof(js),
                  "(function(){var st=document.documentElement&&document.documentElement.style;if(!st)return;"
                  "st.setProperty('--ark-safe-top','%.1fpx');"
                  "st.setProperty('--ark-safe-bottom','%.1fpx');"
                  "st.setProperty('--ark-safe-left','%.1fpx');"
                  "st.setProperty('--ark-safe-right','%.1fpx');})();",
                  static_cast<double>(std::max<CGFloat>(0.0, ins.top)),
                  static_cast<double>(std::max<CGFloat>(0.0, ins.bottom)),
                  static_cast<double>(std::max<CGFloat>(0.0, ins.left)),
                  static_cast<double>(std::max<CGFloat>(0.0, ins.right)));
    [wv evaluateJavaScript:to_ns(js) completionHandler:nil];
}

bool read_confined_ios_media_from_root(const std::filesystem::path& root_dir,
                                       std::string_view rel_path,
                                       std::string& out_bytes) {
    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::path base = fs::weakly_canonical(root_dir, ec);
    if (ec || base.empty() || !fs::is_directory(base, ec)) return false;
    const fs::path candidate = fs::canonical(base / fs::path(std::string(rel_path)), ec);
    if (ec || !fs::is_regular_file(candidate, ec)) return false;

    auto bit = base.begin();
    auto cit = candidate.begin();
    for (; bit != base.end(); ++bit, ++cit) {
        if (cit == candidate.end() || *cit != *bit) return false;
    }
    const auto sz = fs::file_size(candidate, ec);
    if (ec || sz > runtime::WebViewService::kMaxVfsMediaBytes) return false;
    std::ifstream ifs(candidate, std::ios::binary);
    if (!ifs) return false;
    out_bytes.resize(static_cast<size_t>(sz));
    if (sz > 0 && !ifs.read(out_bytes.data(), static_cast<std::streamsize>(sz))) {
        out_bytes.clear();
        return false;
    }
    return true;
}

bool read_ios_bundle_media_asset(std::string_view rel_path, std::string& out_bytes) {
    @autoreleasepool {
        namespace fs = std::filesystem;
        std::vector<fs::path> roots;
        roots.reserve(6);

        // Arcaea 7.x on iOS extracts its active Content Bundle (all official pack covers, song jackets,
        // charts, and audio) into `Library/Application Support/cb/active/`. Check those container roots
        // BEFORE `NSBundle.mainBundle.resourcePath` so WebView covers & jackets load 100% on iOS!
        NSArray<NSString*>* appSupPaths =
            NSSearchPathForDirectoriesInDomains(NSApplicationSupportDirectory, NSUserDomainMask, YES);
        if (appSupPaths.firstObject && appSupPaths.firstObject.UTF8String) {
            const fs::path appSup(appSupPaths.firstObject.UTF8String);
            roots.push_back(appSup / "cb" / "active");
            roots.push_back(appSup / "cb");
        }
        NSArray<NSString*>* docPaths =
            NSSearchPathForDirectoriesInDomains(NSDocumentDirectory, NSUserDomainMask, YES);
        if (docPaths.firstObject && docPaths.firstObject.UTF8String) {
            const fs::path docs(docPaths.firstObject.UTF8String);
            roots.push_back(docs / "cb" / "active");
            roots.push_back(docs);
        }
        NSArray<NSString*>* cachePaths =
            NSSearchPathForDirectoriesInDomains(NSCachesDirectory, NSUserDomainMask, YES);
        if (cachePaths.firstObject && cachePaths.firstObject.UTF8String) {
            roots.push_back(fs::path(cachePaths.firstObject.UTF8String));
        }
        NSString* resPath = NSBundle.mainBundle.resourcePath;
        if (resPath && resPath.UTF8String) {
            roots.push_back(fs::path(resPath.UTF8String));
        }

        for (const auto& root : roots) {
            if (read_confined_ios_media_from_root(root, rel_path, out_bytes)) {
                return true;
            }
        }
        return false;
    }
}

} // namespace

void bind_ios_webview_backend(runtime::WebViewService& service, core::ILogger* logger) {
    if (!NSClassFromString(@"WKWebView") || !NSClassFromString(@"WKWebViewConfiguration")) {
        if (logger) {
            logger->log(ARK_LOG_WARN, "WebView", "WebKit.framework unavailable at runtime; WebView disabled");
        }
        return;
    }

    auto st = std::make_shared<IosWebViewManagerState>();
    dispatch_async(dispatch_get_main_queue(), ^{
        compile_offline_content_rules_once(st);
        install_ios_audio_interruption_observer_once();
        (void)sample_and_cache_safe_area_main(nil);
    });

    runtime::WebViewBackend backend;

    backend.open = [st](const runtime::WebViewBackendOpenRequest& req, std::string& out_error) -> bool {
        (void)out_error;
        const auto copy = req;
        dispatch_async(dispatch_get_main_queue(), ^{
            UIViewController* vc = top_view_controller();
            UIView* hostView = vc ? vc.view : find_key_window();
            if (!hostView) {
                if (auto svc = runtime::WebViewService::acquire_callback_target()) {
                    svc->post_closed(copy.handle, "no_host_view");
                }
                return;
            }

            ArkIosWebViewDelegate* del = [[ArkIosWebViewDelegate alloc] init];
            del.handle = copy.handle;
            del.backdropDismiss = copy.backdrop_dismiss ? YES : NO;
            del.transparent = copy.transparent ? YES : NO;

            WKWebViewConfiguration* cfg = [[WKWebViewConfiguration alloc] init];
            cfg.websiteDataStore = [WKWebsiteDataStore nonPersistentDataStore];
            cfg.allowsInlineMediaPlayback = YES;
            [cfg setURLSchemeHandler:del forURLScheme:@"ark-mod"];

            WKUserContentController* ucc = [[WKUserContentController alloc] init];
            WKUserScript* bootScript =
                [[WKUserScript alloc] initWithSource:to_ns(copy.bootstrap_js)
                                       injectionTime:WKUserScriptInjectionTimeAtDocumentStart
                                    forMainFrameOnly:YES];
            [ucc addUserScript:bootScript];
            [ucc addScriptMessageHandler:del name:@"arkNativeBridge"];
            {
                std::lock_guard lock(st->mutex);
                if (st->offlineRuleList) {
                    [ucc addContentRuleList:st->offlineRuleList];
                }
            }
            cfg.userContentController = ucc;

            UIView* scrim = [[UIView alloc] initWithFrame:hostView.bounds];
            scrim.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
            const bool isCard = (copy.mode == runtime::WebViewMode::Modal ||
                                 copy.mode == runtime::WebViewMode::Panel);
            if (copy.transparent && !isCard) {
                scrim.backgroundColor = [UIColor clearColor];
            } else if (isCard) {
                scrim.backgroundColor = [UIColor colorWithRed:0.04 green:0.03 blue:0.08 alpha:0.62];
            } else {
                scrim.backgroundColor = [UIColor colorWithRed:0.055 green:0.047 blue:0.094 alpha:1.0];
            }
            scrim.userInteractionEnabled = YES;

            if (copy.backdrop_dismiss && isCard) {
                UITapGestureRecognizer* tap =
                    [[UITapGestureRecognizer alloc] initWithTarget:del action:@selector(handleBackdropTap:)];
                tap.cancelsTouchesInView = NO;
                [scrim addGestureRecognizer:tap];
            }

            CGRect wvFrame = scrim.bounds;
            UIView* parentForWebView = scrim;
            if (isCard) {
                const CGFloat w = std::max<CGFloat>(240.0, scrim.bounds.size.width * std::clamp(copy.width_ratio, 0.25f, 1.0f));
                const CGFloat h = std::max<CGFloat>(180.0, scrim.bounds.size.height * std::clamp(copy.height_ratio, 0.25f, 1.0f));
                CGRect cardRect = CGRectMake((scrim.bounds.size.width - w) * 0.5,
                                             (scrim.bounds.size.height - h) * 0.5, w, h);
                UIView* card = [[UIView alloc] initWithFrame:cardRect];
                card.autoresizingMask = UIViewAutoresizingFlexibleLeftMargin | UIViewAutoresizingFlexibleRightMargin |
                                        UIViewAutoresizingFlexibleTopMargin | UIViewAutoresizingFlexibleBottomMargin;
                card.layer.cornerRadius = 14.0;
                card.layer.masksToBounds = YES;
                card.backgroundColor = copy.transparent
                                           ? [UIColor clearColor]
                                           : [UIColor colorWithRed:0.07 green:0.06 blue:0.12 alpha:0.96];
                if (!copy.transparent) {
                    card.layer.borderWidth = 1.0;
                    card.layer.borderColor = [UIColor colorWithRed:0.66 green:0.58 blue:1.0 alpha:0.38].CGColor;
                }
                [scrim addSubview:card];
                parentForWebView = card;
                wvFrame = card.bounds;
            }

            WKWebView* webView = [[WKWebView alloc] initWithFrame:wvFrame configuration:cfg];
            webView.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
            webView.navigationDelegate = del;
            webView.opaque = copy.transparent ? NO : YES;
            webView.backgroundColor = copy.transparent
                                          ? [UIColor clearColor]
                                          : [UIColor colorWithRed:0.07 green:0.06 blue:0.12 alpha:1.0];
            webView.scrollView.backgroundColor = webView.backgroundColor;
            webView.scrollView.bounces = NO;
            if (@available(iOS 11.0, *)) {
                webView.scrollView.contentInsetAdjustmentBehavior = UIScrollViewContentInsetAdjustmentNever;
            }
            webView.alpha = 0.0;

            del.scrimView = scrim;
            del.webView = webView;

            [parentForWebView addSubview:webView];
            [hostView addSubview:scrim];
            (void)sample_and_cache_safe_area_main(hostView);
            ensure_ios_audio_session_mixable();

            NSString* entryUrl = to_ns(copy.entry_url);
            {
                std::lock_guard lock(st->mutex);
                st->slots[copy.handle] = IosWebViewSlot{scrim, webView, del, entryUrl};
            }

            NSURL* nsUrl = [NSURL URLWithString:entryUrl];
            if (nsUrl) {
                [webView loadRequest:[NSURLRequest requestWithURL:nsUrl]];
            }
            dispatch_after(dispatch_time(DISPATCH_TIME_NOW, static_cast<int64_t>(0.50 * NSEC_PER_SEC)),
                           dispatch_get_main_queue(), ^{
                               [del revealIfNeeded];
                           });
        });
        return true;
    };

    backend.close = [st](uint64_t handle) {
        dispatch_async(dispatch_get_main_queue(), ^{
            IosWebViewSlot slot{};
            {
                std::lock_guard lock(st->mutex);
                const auto it = st->slots.find(handle);
                if (it == st->slots.end()) return;
                slot = it->second;
                st->slots.erase(it);
            }
            if (slot.webView) {
                [slot.webView stopLoading];
                [slot.webView.configuration.userContentController removeScriptMessageHandlerForName:@"arkNativeBridge"];
                slot.webView.navigationDelegate = nil;
                [slot.webView removeFromSuperview];
            }
            if (slot.scrim) {
                [slot.scrim removeFromSuperview];
            }
            ensure_ios_audio_session_mixable();
        });
    };

    backend.set_visible = [st](uint64_t handle, bool visible) {
        dispatch_async(dispatch_get_main_queue(), ^{
            UIView* scrim = nil;
            {
                std::lock_guard lock(st->mutex);
                const auto it = st->slots.find(handle);
                if (it != st->slots.end()) scrim = it->second.scrim;
            }
            if (scrim) scrim.hidden = visible ? NO : YES;
        });
    };

    backend.set_paused = [st](uint64_t handle, bool paused) {
        dispatch_async(dispatch_get_main_queue(), ^{
            UIView* scrim = nil;
            {
                std::lock_guard lock(st->mutex);
                const auto it = st->slots.find(handle);
                if (it != st->slots.end()) scrim = it->second.scrim;
            }
            if (scrim) scrim.userInteractionEnabled = paused ? NO : YES;
        });
    };

    backend.eval_js = [st](uint64_t handle, const std::string& js_code) {
        NSString* code = to_ns(js_code);
        dispatch_async(dispatch_get_main_queue(), ^{
            WKWebView* wv = nil;
            {
                std::lock_guard lock(st->mutex);
                const auto it = st->slots.find(handle);
                if (it != st->slots.end()) wv = it->second.webView;
            }
            if (wv && code.length > 0) {
                [wv evaluateJavaScript:code completionHandler:nil];
            }
        });
    };

    backend.reload = [st](uint64_t handle) {
        dispatch_async(dispatch_get_main_queue(), ^{
            WKWebView* wv = nil;
            NSString* entryUrl = nil;
            {
                std::lock_guard lock(st->mutex);
                const auto it = st->slots.find(handle);
                if (it != st->slots.end()) {
                    wv = it->second.webView;
                    entryUrl = it->second.entryUrl;
                }
            }
            if (wv && entryUrl) {
                NSURL* url = [NSURL URLWithString:entryUrl];
                if (url) [wv loadRequest:[NSURLRequest requestWithURL:url]];
            }
        });
    };

    backend.get_safe_area = []() -> runtime::WebViewSafeAreaInsets {
        if ([NSThread isMainThread]) {
            return sample_and_cache_safe_area_main(nil);
        }
        std::lock_guard lock(g_ios_safe_area_mutex);
        return g_ios_cached_safe_area;
    };

    backend.read_host_bundle_asset = &read_ios_bundle_media_asset;

    service.bind_backend(std::move(backend));
    if (logger) {
        logger->log(ARK_LOG_INFO, "WebView", "Bound iOS WKWebView backend");
    }
}

} // namespace ark::ios

#endif
