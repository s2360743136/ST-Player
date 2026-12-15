// macOS 原生屏幕捕获实现（基于 Apple ScreenCaptureKit）
// 同时支撑：macOS 录屏、macOS 录 GIF、以及局域网共享屏幕推流。
// 要求 macOS「系统设置 → 隐私与安全性 → 屏幕与系统音频录制」权限。

#include "recorder/screen_capture.h"

#import <CoreGraphics/CoreGraphics.h>
#import <CoreMedia/CoreMedia.h>
#import <CoreVideo/CoreVideo.h>
#import <Foundation/Foundation.h>
#import <ScreenCaptureKit/ScreenCaptureKit.h>

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstring>
#include <mutex>
#include <stdexcept>
#include <vector>

#include "core/log.h"

@interface MpScreenStreamDelegate : NSObject <SCStreamOutput, SCStreamDelegate>
@property(nonatomic, assign) std::mutex* mutexPtr;
@property(nonatomic, assign) std::condition_variable* cvPtr;
@property(nonatomic, assign) std::vector<std::uint8_t>* framePtr;
@property(nonatomic, assign) bool* hasFramePtr;
@property(nonatomic, assign) int targetWidth;
@property(nonatomic, assign) int targetHeight;
@end

@implementation MpScreenStreamDelegate

- (void)stream:(SCStream*)stream
    didOutputSampleBuffer:(CMSampleBufferRef)sampleBuffer
                   ofType:(SCStreamOutputType)type {
    (void)stream;
    if (type != SCStreamOutputTypeScreen || sampleBuffer == nullptr) {
        return;
    }
    CVImageBufferRef imgBuf = CMSampleBufferGetImageBuffer(sampleBuffer);
    if (imgBuf == nullptr) {
        return;
    }
    if (CVPixelBufferLockBaseAddress(imgBuf, kCVPixelBufferLock_ReadOnly) != kCVReturnSuccess) {
        return;
    }
    const size_t w = CVPixelBufferGetWidth(imgBuf);
    const size_t h = CVPixelBufferGetHeight(imgBuf);
    const size_t bpr = CVPixelBufferGetBytesPerRow(imgBuf);
    const auto* src = static_cast<const std::uint8_t*>(CVPixelBufferGetBaseAddress(imgBuf));

    if (src != nullptr && w > 0 && h > 0 && self.mutexPtr != nullptr && self.framePtr != nullptr) {
        std::lock_guard lock(*self.mutexPtr);
        const int copy_w = std::min(static_cast<int>(w), self.targetWidth);
        const int copy_h = std::min(static_cast<int>(h), self.targetHeight);
        const std::size_t dst_stride = static_cast<std::size_t>(self.targetWidth) * 4;
        for (int y = 0; y < copy_h; ++y) {
            std::memcpy(self.framePtr->data() + static_cast<std::size_t>(y) * dst_stride,
                        src + static_cast<std::size_t>(y) * bpr, static_cast<std::size_t>(copy_w) * 4);
        }
        if (self.hasFramePtr != nullptr) {
            *self.hasFramePtr = true;
        }
        if (self.cvPtr != nullptr) {
            self.cvPtr->notify_all();
        }
    }
    CVPixelBufferUnlockBaseAddress(imgBuf, kCVPixelBufferLock_ReadOnly);
}

- (void)stream:(SCStream*)stream didStopWithError:(NSError*)error {
    (void)stream;
    if (error != nil) {
        mp::log_warn("macOS ScreenCaptureKit 屏幕流停止：{}",
                     error.localizedDescription.UTF8String ? error.localizedDescription.UTF8String : "未知错误");
    }
}

@end

namespace mp {

namespace {

// 读取显示器真实的物理像素尺寸（HiDPI/Retina 下 CGDisplayPixelsWide 返回点尺寸，需经 CGDisplayMode 获取物理像素）
std::pair<int, int> display_pixel_size(CGDirectDisplayID did) {
    if (CGDisplayModeRef mode = CGDisplayCopyDisplayMode(did)) {
        const int pw = static_cast<int>(CGDisplayModeGetPixelWidth(mode));
        const int ph = static_cast<int>(CGDisplayModeGetPixelHeight(mode));
        CGDisplayModeRelease(mode);
        if (pw > 0 && ph > 0) {
            return {pw, ph};
        }
    }
    const CGRect b = CGDisplayBounds(did);
    return {std::max(1, static_cast<int>(b.size.width)), std::max(1, static_cast<int>(b.size.height))};
}

}  // namespace

std::vector<ScreenInfo> enumerate_screens() {
    std::vector<ScreenInfo> out;
    uint32_t count = 0;
    if (CGGetOnlineDisplayList(0, nullptr, &count) != kCGErrorSuccess || count == 0) {
        return out;
    }
    std::vector<CGDirectDisplayID> ids(count);
    if (CGGetOnlineDisplayList(count, ids.data(), &count) != kCGErrorSuccess) {
        return out;
    }
    double max_scale = 1.0;
    for (uint32_t i = 0; i < count; ++i) {
        const CGRect b = CGDisplayBounds(ids[i]);
        const auto [pw, ph] = display_pixel_size(ids[i]);
        if (b.size.width > 0) {
            max_scale = std::max(max_scale, static_cast<double>(pw) / b.size.width);
        }
    }
    const CGDirectDisplayID main_id = CGMainDisplayID();
    for (uint32_t i = 0; i < count; ++i) {
        const CGDirectDisplayID did = ids[i];
        const CGRect b = CGDisplayBounds(did);
        const auto [pw, ph] = display_pixel_size(did);
        ScreenInfo info;
        info.device_name = "display:" + std::to_string(did);
        info.left = static_cast<int>(std::lround(b.origin.x * max_scale));
        info.top = static_cast<int>(std::lround(b.origin.y * max_scale));
        info.width = pw;
        info.height = ph;
        info.primary = (did == main_id);
        out.push_back(std::move(info));
    }
    return out;
}

struct ScreenCapture::Impl {
    int width = 0;
    int height = 0;
    std::mutex mutex;
    std::condition_variable cv;
    std::vector<std::uint8_t> latest_frame;
    bool has_frame = false;
    SCStream* stream = nil;
    MpScreenStreamDelegate* delegate = nil;
    dispatch_queue_t queue = nullptr;

    Impl(const std::string& device_name, const std::optional<CaptureRegion>& region, bool draw_cursor) {
        @autoreleasepool {
            if (!CGPreflightScreenCaptureAccess()) {
                // 单进程生命周期内最多请求一次系统弹窗，避免反复弹窗打扰
                static std::atomic<bool> requested_once{false};
                if (!requested_once.exchange(true)) {
                    CGRequestScreenCaptureAccess();
                }
                throw std::runtime_error(
                    "缺少 macOS「屏幕与系统音频录制」权限（如已勾过但更新了应用，请先点「-」移除 ST-Player 再点「+」重新勾选并重启）");
            }

            __block SCShareableContent* content = nil;
            __block NSError* fetch_err = nil;
            dispatch_semaphore_t sem = dispatch_semaphore_create(0);
            [SCShareableContent getShareableContentExcludingDesktopWindows:NO
                                                       onScreenWindowsOnly:YES
                                                         completionHandler:^(SCShareableContent* c, NSError* e) {
                                                             content = c;
                                                             fetch_err = e;
                                                             dispatch_semaphore_signal(sem);
                                                         }];
            if (dispatch_semaphore_wait(sem, dispatch_time(DISPATCH_TIME_NOW, 5LL * NSEC_PER_SEC)) != 0 ||
                content == nil || content.displays.count == 0) {
                const char* msg = fetch_err != nil ? fetch_err.localizedDescription.UTF8String : "获取可录制显示器超时";
                throw std::runtime_error(msg != nullptr ? msg : "无法获取 macOS 屏幕列表");
            }

            SCDisplay* target = content.displays.firstObject;
            CGDirectDisplayID want_id = CGMainDisplayID();
            if (device_name.rfind("display:", 0) == 0) {
                try {
                    want_id = static_cast<CGDirectDisplayID>(std::stoul(device_name.substr(8)));
                } catch (...) {
                }
            }
            for (SCDisplay* d in content.displays) {
                if (d.displayID == want_id) {
                    target = d;
                    break;
                }
            }

            const CGRect bounds = CGDisplayBounds(target.displayID);
            const auto [phys_w, phys_h] = display_pixel_size(target.displayID);
            const double scale =
                bounds.size.width > 0 ? (static_cast<double>(phys_w) / bounds.size.width) : 1.0;

            CGRect src_rect = CGRectMake(0, 0, bounds.size.width, bounds.size.height);
            int out_w = phys_w;
            int out_h = phys_h;
            if (region) {
                // 上层 CaptureRegion 以当前显示器的相对物理像素传入；ScreenCaptureKit 的 sourceRect 使用逻辑点
                const double rx = std::clamp(static_cast<double>(region->x) / scale, 0.0,
                                             std::max(0.0, bounds.size.width - 2.0));
                const double ry = std::clamp(static_cast<double>(region->y) / scale, 0.0,
                                             std::max(0.0, bounds.size.height - 2.0));
                const double rw = std::clamp(static_cast<double>(region->width) / scale, 1.0,
                                             std::max(1.0, bounds.size.width - rx));
                const double rh = std::clamp(static_cast<double>(region->height) / scale, 1.0,
                                             std::max(1.0, bounds.size.height - ry));
                src_rect = CGRectMake(rx, ry, rw, rh);
                out_w = std::clamp(region->width, 2, phys_w);
                out_h = std::clamp(region->height, 2, phys_h);
            }

            // H.264 编码器要求宽高为偶数
            width = std::max(2, out_w & ~1);
            height = std::max(2, out_h & ~1);
            latest_frame.assign(static_cast<std::size_t>(width) * height * 4, 0);

            SCContentFilter* filter = [[SCContentFilter alloc] initWithDisplay:target excludingWindows:@[]];
            SCStreamConfiguration* cfg = [[SCStreamConfiguration alloc] init];
            cfg.width = static_cast<size_t>(width);
            cfg.height = static_cast<size_t>(height);
            cfg.sourceRect = src_rect;
            cfg.pixelFormat = kCVPixelFormatType_32BGRA;
            cfg.showsCursor = draw_cursor ? YES : NO;
            cfg.minimumFrameInterval = CMTimeMake(1, 60);
            cfg.queueDepth = 3;

            delegate = [[MpScreenStreamDelegate alloc] init];
            delegate.mutexPtr = &mutex;
            delegate.cvPtr = &cv;
            delegate.framePtr = &latest_frame;
            delegate.hasFramePtr = &has_frame;
            delegate.targetWidth = width;
            delegate.targetHeight = height;

            stream = [[SCStream alloc] initWithFilter:filter configuration:cfg delegate:delegate];
            queue = dispatch_queue_create("local.stplayer.screencapture", DISPATCH_QUEUE_SERIAL);
            NSError* add_err = nil;
            if (![stream addStreamOutput:delegate
                                    type:SCStreamOutputTypeScreen
                      sampleHandlerQueue:queue
                                   error:&add_err]) {
                const char* msg = add_err != nil ? add_err.localizedDescription.UTF8String : "绑定 ScreenCaptureKit 输出失败";
                throw std::runtime_error(msg != nullptr ? msg : "绑定 ScreenCaptureKit 输出失败");
            }

            __block NSError* start_err = nil;
            dispatch_semaphore_t start_sem = dispatch_semaphore_create(0);
            [stream startCaptureWithCompletionHandler:^(NSError* e) {
                start_err = e;
                dispatch_semaphore_signal(start_sem);
            }];
            if (dispatch_semaphore_wait(start_sem, dispatch_time(DISPATCH_TIME_NOW, 5LL * NSEC_PER_SEC)) != 0 ||
                start_err != nil) {
                const char* msg = start_err != nil ? start_err.localizedDescription.UTF8String : "启动屏幕捕获超时";
                throw std::runtime_error(msg != nullptr ? msg : "启动屏幕捕获失败");
            }

            // 等待首帧到达（最多 1.2 秒），避免首帧全黑
            std::unique_lock lock(mutex);
            cv.wait_for(lock, std::chrono::milliseconds(1200), [this] { return has_frame; });
        }
    }

    ~Impl() {
        @autoreleasepool {
            if (stream != nil) {
                dispatch_semaphore_t sem = dispatch_semaphore_create(0);
                [stream stopCaptureWithCompletionHandler:^(NSError* e) {
                    (void)e;
                    dispatch_semaphore_signal(sem);
                }];
                dispatch_semaphore_wait(sem, dispatch_time(DISPATCH_TIME_NOW, 2LL * NSEC_PER_SEC));
                stream = nil;
            }
            delegate = nil;
        }
    }
};

ScreenCapture::ScreenCapture(const std::string& device_name, const std::optional<CaptureRegion>& region, bool draw_cursor)
    : impl_(std::make_unique<Impl>(device_name, region, draw_cursor)) {}

ScreenCapture::~ScreenCapture() = default;

int ScreenCapture::width() const { return impl_->width; }

int ScreenCapture::height() const { return impl_->height; }

void ScreenCapture::grab(std::uint8_t* out) {
    std::lock_guard lock(impl_->mutex);
    std::memcpy(out, impl_->latest_frame.data(), impl_->latest_frame.size());
}

}  // namespace mp
