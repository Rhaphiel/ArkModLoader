#pragma once

#if defined(__APPLE__) && defined(__MACH__)

#include "ios_platform_bridge.hpp"

#import <Foundation/Foundation.h>
#import <MetricKit/MetricKit.h>
#import <UIKit/UIKit.h>

#include <memory>
#include <mutex>
#include <string>
#include <string_view>

#include "ark/core/json.hpp"

@interface ArkIosDocumentPickerDelegate : NSObject <UIDocumentPickerDelegate>
@property (nonatomic, assign) uint64_t requestId;
@property (nonatomic, assign) BOOL directoryMode;
@property (nonatomic, assign) BOOL exportMode;
@property (nonatomic, copy) NSString* tempExportDirPath;
@property (nonatomic, copy) void (^customExportCompletion)(BOOL ok, NSString* exportedPath, NSString* error);
@end

@interface ArkIosMetricSubscriber : NSObject <MXMetricManagerSubscriber>
@property (nonatomic, strong) NSMutableArray<MXDiagnosticPayload*>* incoming;
@end

namespace ark::ios {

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

std::shared_ptr<IosBridgeState>& shared_bridge_state();
UIWindow* find_key_window();
UIViewController* top_view_controller();
NSString* to_ns(const std::string& s);
std::string from_ns(NSString* s);
bool run_on_main_sync_bounded(int64_t timeout_ns, dispatch_block_t work);

inline std::string json_get_string(const core::json::JsonVal& obj, std::string_view key,
                                   std::string_view fallback = {}) {
    if (const auto* v = obj.find(key)) {
        return v->as_str(fallback);
    }
    return std::string(fallback);
}

inline double json_get_number(const core::json::JsonVal& obj, std::string_view key, double fallback) {
    if (const auto* v = obj.find(key)) {
        return v->as_num(fallback);
    }
    return fallback;
}

void bind_ios_dialogs_and_ui_dispatch(runtime::PlatformBridgeService::JniDispatch& dispatch,
                                      const std::shared_ptr<IosBridgeState>& st);
void bind_ios_files_and_media_dispatch(runtime::PlatformBridgeService::JniDispatch& dispatch,
                                       const std::shared_ptr<IosBridgeState>& st);
void present_ios_export_file_picker(uint64_t req_id,
                                    const std::string& src_path,
                                    const std::string& suggested_name,
                                    void (^custom_completion)(BOOL ok, NSString* exportedPath, NSString* error));

} // namespace ark::ios

#endif
