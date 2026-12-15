#include "screen_snapshot.h"

#import <AppKit/AppKit.h>
#import <CoreGraphics/CoreGraphics.h>
#import <CoreMedia/CoreMedia.h>
#import <CoreVideo/CoreVideo.h>
#import <Foundation/Foundation.h>
#import <ScreenCaptureKit/ScreenCaptureKit.h>

#include <QCursor>
#include <QGuiApplication>
#include <QPainter>
#include <QScreen>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <limits>
#include <mutex>
#include <vector>

#include <unistd.h>

#include "core/log.h"

@interface MpRegionGrabDelegate : NSObject <SCStreamOutput, SCStreamDelegate>
@property(nonatomic, assign) std::mutex* mutexPtr;
@property(nonatomic, assign) std::condition_variable* cvPtr;
@property(nonatomic, assign) std::vector<std::uint32_t>* framePtr;
@property(nonatomic, assign) bool* hasFramePtr;
@property(nonatomic, assign) int targetWidth;
@property(nonatomic, assign) int targetHeight;
@end

@implementation MpRegionGrabDelegate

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
        for (int y = 0; y < copy_h; ++y) {
            const auto* row = reinterpret_cast<const std::uint32_t*>(src + static_cast<std::size_t>(y) * bpr);
            std::uint32_t* dst =
                self.framePtr->data() + static_cast<std::size_t>(y) * static_cast<std::size_t>(self.targetWidth);
            for (int x = 0; x < copy_w; ++x) {
                dst[x] = row[x] | 0xFF000000u;
            }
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
    (void)error;
}

@end

namespace mp::ui {

namespace {

constexpr int kMinWindowSize = 4;

// 取全部在线屏幕的最大 DPR（1.0 或 2.0），用于无重叠地排布多屏虚拟物理原点
qreal max_screen_dpr() {
    qreal m = 1.0;
    for (QScreen* s : QGuiApplication::screens()) {
        if (s != nullptr) {
            m = std::max(m, s->devicePixelRatio());
        }
    }
    return m;
}

// 从 CGImageRef 转为紧凑的 QImage::Format_RGB32
QImage cgimage_to_qimage(CGImageRef cg_image) {
    if (cg_image == nullptr) {
        return {};
    }
    const size_t w = CGImageGetWidth(cg_image);
    const size_t h = CGImageGetHeight(cg_image);
    if (w == 0 || h == 0) {
        return {};
    }
    QImage out(static_cast<int>(w), static_cast<int>(h), QImage::Format_RGB32);
    if (out.isNull()) {
        return {};
    }
    CGColorSpaceRef cs = CGColorSpaceCreateDeviceRGB();
    CGContextRef ctx = CGBitmapContextCreate(
        out.bits(), w, h, 8, static_cast<size_t>(out.bytesPerLine()), cs,
        static_cast<uint32_t>(kCGImageAlphaNoneSkipFirst) | static_cast<uint32_t>(kCGBitmapByteOrder32Little));
    CGColorSpaceRelease(cs);
    if (ctx == nullptr) {
        return {};
    }
    CGContextDrawImage(ctx, CGRectMake(0, 0, static_cast<CGFloat>(w), static_cast<CGFloat>(h)), cg_image);
    CGContextRelease(ctx);
    // 统一补齐最高位 alpha 为 0xFF，保证 Format_RGB32 一致性
    for (int y = 0; y < out.height(); ++y) {
        auto* row = reinterpret_cast<quint32*>(out.scanLine(y));
        for (int x = 0; x < out.width(); ++x) {
            row[x] |= 0xFF000000u;
        }
    }
    return out;
}

// 通过几何坐标把 SCDisplay 匹配到对应的 QScreen
QScreen* qscreen_for_display(CGDirectDisplayID display_id) {
    const CGRect b = CGDisplayBounds(display_id);
    const QRect target(static_cast<int>(std::lround(b.origin.x)), static_cast<int>(std::lround(b.origin.y)),
                       static_cast<int>(std::lround(b.size.width)), static_cast<int>(std::lround(b.size.height)));
    for (QScreen* s : QGuiApplication::screens()) {
        if (s->geometry() == target) {
            return s;
        }
    }
    // 容错按中心点最近匹配
    QScreen* best = QGuiApplication::primaryScreen();
    qint64 best_dist = std::numeric_limits<qint64>::max();
    const QPoint c = target.center();
    for (QScreen* s : QGuiApplication::screens()) {
        const QPoint sc = s->geometry().center();
        const qint64 dx = c.x() - sc.x();
        const qint64 dy = c.y() - sc.y();
        if (dx * dx + dy * dy < best_dist) {
            best_dist = dx * dx + dy * dy;
            best = s;
        }
    }
    return best;
}

// 用 ScreenCaptureKit 抓取指定 SCDisplay 上的一个逻辑点子矩形，输出为给定物理像素大小的 QImage
QImage capture_display_rect(SCDisplay* display, CGRect logical_subrect, int out_w, int out_h) {
    if (@available(macOS 14.0, *)) {
        @autoreleasepool {
            SCContentFilter* filter = [[SCContentFilter alloc] initWithDisplay:display excludingWindows:@[]];
            SCStreamConfiguration* cfg = [[SCStreamConfiguration alloc] init];
            cfg.sourceRect = logical_subrect;
            cfg.width = static_cast<size_t>(std::max(1, out_w));
            cfg.height = static_cast<size_t>(std::max(1, out_h));
            cfg.showsCursor = NO;
            cfg.capturesAudio = NO;
            cfg.pixelFormat = kCVPixelFormatType_32BGRA;

            __block CGImageRef captured = nullptr;
            __block NSError* cap_err = nil;
            dispatch_semaphore_t sem = dispatch_semaphore_create(0);
            [SCScreenshotManager captureImageWithFilter:filter
                                          configuration:cfg
                                      completionHandler:^(CGImageRef image, NSError* error) {
                                          if (image != nullptr) {
                                              CGImageRetain(image);
                                              captured = image;
                                          }
                                          cap_err = error;
                                          dispatch_semaphore_signal(sem);
                                      }];
            if (dispatch_semaphore_wait(sem, dispatch_time(DISPATCH_TIME_NOW, 4LL * NSEC_PER_SEC)) != 0 ||
                captured == nullptr) {
                if (cap_err != nil && cap_err.localizedDescription.UTF8String != nullptr) {
                    log_warn("macOS 截屏失败：{}", cap_err.localizedDescription.UTF8String);
                }
                return {};
            }
            QImage out = cgimage_to_qimage(captured);
            CGImageRelease(captured);
            return out;
        }
    }
    log_warn("当前 macOS 版本低于 14.0，不支持 SCScreenshotManager");
    return {};
}

SCShareableContent* fetch_shareable_content() {
    if (!CGPreflightScreenCaptureAccess()) {
        static std::atomic<bool> requested_once{false};
        if (!requested_once.exchange(true)) {
            CGRequestScreenCaptureAccess();
        }
        log_warn("尚未授予 macOS「屏幕与系统音频录制」权限（如更新应用后已失效，请在系统设置中先移除再重新勾选 ST-Player）");
        return nil;
    }
    __block SCShareableContent* content = nil;
    __block NSError* err = nil;
    dispatch_semaphore_t sem = dispatch_semaphore_create(0);
    [SCShareableContent getShareableContentExcludingDesktopWindows:NO
                                               onScreenWindowsOnly:YES
                                                 completionHandler:^(SCShareableContent* c, NSError* e) {
                                                     content = c;
                                                     err = e;
                                                     dispatch_semaphore_signal(sem);
                                                 }];
    if (dispatch_semaphore_wait(sem, dispatch_time(DISPATCH_TIME_NOW, 4LL * NSEC_PER_SEC)) != 0 || content == nil) {
        if (err != nil && err.localizedDescription.UTF8String != nullptr) {
            log_warn("获取 macOS 屏幕列表失败：{}", err.localizedDescription.UTF8String);
        }
        return nil;
    }
    return content;
}

// 逻辑点矩形 -> 虚拟物理像素矩形（按其中心所在屏幕映射）
QRect logical_rect_to_physical(const CGRect& r) {
    const QPointF center(r.origin.x + r.size.width * 0.5, r.origin.y + r.size.height * 0.5);
    QScreen* scr = QGuiApplication::screenAt(center.toPoint());
    if (scr == nullptr) {
        scr = QGuiApplication::primaryScreen();
    }
    if (scr == nullptr) {
        return {};
    }
    const qreal dpr = scr->devicePixelRatio();
    const QPoint log_origin = scr->geometry().topLeft();
    const QPoint phys_origin = physical_geometry(scr).topLeft();
    const int x = phys_origin.x() + static_cast<int>(std::lround((r.origin.x - log_origin.x()) * dpr));
    const int y = phys_origin.y() + static_cast<int>(std::lround((r.origin.y - log_origin.y()) * dpr));
    const int w = static_cast<int>(std::lround(r.size.width * dpr));
    const int h = static_cast<int>(std::lround(r.size.height * dpr));
    return QRect(x, y, w, h);
}

void collect_windows(const QRect& bounds, std::vector<snip::WindowRect>& out) {
    @autoreleasepool {
        CFArrayRef list = CGWindowListCopyWindowInfo(
            kCGWindowListOptionOnScreenOnly | kCGWindowListExcludeDesktopElements, kCGNullWindowID);
        if (list == nullptr) {
            return;
        }
        const pid_t self_pid = ::getpid();
        NSArray* arr = (__bridge NSArray*)list;
        for (NSDictionary* info in arr) {
            NSNumber* layer = info[(__bridge NSString*)kCGWindowLayer];
            if (layer == nil || [layer intValue] != 0) {
                continue;
            }
            NSNumber* alpha = info[(__bridge NSString*)kCGWindowAlpha];
            if (alpha != nil && [alpha doubleValue] <= 0.01) {
                continue;
            }
            // 跳过空名称的系统辅助透明窗口；保留正常应用窗口
            NSNumber* owner_pid = info[(__bridge NSString*)kCGWindowOwnerPID];
            if (owner_pid != nil && [owner_pid intValue] == self_pid) {
                // 不跳过自己正在展示的播放器窗口，仅靠 layer/size 过滤
            }
            NSDictionary* bounds_dict = info[(__bridge NSString*)kCGWindowBounds];
            CGRect cg_rect{};
            if (bounds_dict == nil ||
                !CGRectMakeWithDictionaryRepresentation((__bridge CFDictionaryRef)bounds_dict, &cg_rect)) {
                continue;
            }
            const QRect phys = logical_rect_to_physical(cg_rect).intersected(bounds);
            if (phys.width() < kMinWindowSize || phys.height() < kMinWindowSize) {
                continue;
            }
            NSNumber* wid = info[(__bridge NSString*)kCGWindowNumber];
            const std::uint64_t handle = wid != nil ? static_cast<std::uint64_t>([wid unsignedLongLongValue]) : 0;
            out.push_back({to_snip(phys), 0, handle});
        }
        CFRelease(list);
    }
}

struct MacGrabberState {
    QRect region;
    std::mutex mutex;
    std::condition_variable cv;
    std::vector<std::uint32_t> latest;
    bool has_frame = false;
    SCStream* stream = nil;
    MpRegionGrabDelegate* delegate = nil;
    dispatch_queue_t queue = nullptr;
};

}  // namespace

QImage grab_screen_rect(const QRect& physical) {
    if (physical.width() <= 0 || physical.height() <= 0) {
        return {};
    }
    @autoreleasepool {
        SCShareableContent* content = fetch_shareable_content();
        if (content == nil || content.displays.count == 0) {
            return {};
        }
        QScreen* screen = screen_at_physical(physical.center());
        if (screen == nullptr) {
            return {};
        }
        const QRect screen_phys = physical_geometry(screen);
        const QRect clipped = physical.intersected(screen_phys);
        if (clipped.isEmpty()) {
            return {};
        }
        SCDisplay* target = content.displays.firstObject;
        for (SCDisplay* d in content.displays) {
            if (qscreen_for_display(d.displayID) == screen) {
                target = d;
                break;
            }
        }
        const qreal dpr = std::max<qreal>(1.0, screen->devicePixelRatio());
        const CGRect subrect =
            CGRectMake((clipped.x() - screen_phys.x()) / dpr, (clipped.y() - screen_phys.y()) / dpr,
                       clipped.width() / dpr, clipped.height() / dpr);
        return capture_display_rect(target, subrect, clipped.width(), clipped.height());
    }
}

ScreenRegionGrabber::ScreenRegionGrabber(const QRect& physical) : region_(physical) {
    if (region_.width() <= 0 || region_.height() <= 0) {
        return;
    }
    @autoreleasepool {
        SCShareableContent* content = fetch_shareable_content();
        if (content == nil || content.displays.count == 0) {
            return;
        }
        QScreen* screen = screen_at_physical(region_.center());
        if (screen == nullptr) {
            return;
        }
        const QRect screen_phys = physical_geometry(screen);
        const QRect clipped = region_.intersected(screen_phys);
        if (clipped.isEmpty()) {
            return;
        }
        SCDisplay* target = content.displays.firstObject;
        for (SCDisplay* d in content.displays) {
            if (qscreen_for_display(d.displayID) == screen) {
                target = d;
                break;
            }
        }

        auto* state = new MacGrabberState();
        state->region = clipped;
        state->latest.assign(static_cast<std::size_t>(region_.width()) * static_cast<std::size_t>(region_.height()),
                             0xFF000000u);

        const qreal dpr = std::max<qreal>(1.0, screen->devicePixelRatio());
        SCContentFilter* filter = [[SCContentFilter alloc] initWithDisplay:target excludingWindows:@[]];
        SCStreamConfiguration* cfg = [[SCStreamConfiguration alloc] init];
        cfg.sourceRect = CGRectMake((clipped.x() - screen_phys.x()) / dpr, (clipped.y() - screen_phys.y()) / dpr,
                                    clipped.width() / dpr, clipped.height() / dpr);
        cfg.width = static_cast<size_t>(region_.width());
        cfg.height = static_cast<size_t>(region_.height());
        cfg.showsCursor = NO;
        cfg.capturesAudio = NO;
        cfg.pixelFormat = kCVPixelFormatType_32BGRA;
        cfg.minimumFrameInterval = CMTimeMake(1, 30);
        cfg.queueDepth = 3;

        state->delegate = [[MpRegionGrabDelegate alloc] init];
        state->delegate.mutexPtr = &state->mutex;
        state->delegate.cvPtr = &state->cv;
        state->delegate.framePtr = &state->latest;
        state->delegate.hasFramePtr = &state->has_frame;
        state->delegate.targetWidth = region_.width();
        state->delegate.targetHeight = region_.height();

        state->stream = [[SCStream alloc] initWithFilter:filter configuration:cfg delegate:state->delegate];
        state->queue = dispatch_queue_create("local.stplayer.regiongrab", DISPATCH_QUEUE_SERIAL);
        NSError* add_err = nil;
        if (![state->stream addStreamOutput:state->delegate
                                       type:SCStreamOutputTypeScreen
                         sampleHandlerQueue:state->queue
                                      error:&add_err]) {
            delete state;
            return;
        }

        __block NSError* start_err = nil;
        dispatch_semaphore_t sem = dispatch_semaphore_create(0);
        [state->stream startCaptureWithCompletionHandler:^(NSError* e) {
            start_err = e;
            dispatch_semaphore_signal(sem);
        }];
        if (dispatch_semaphore_wait(sem, dispatch_time(DISPATCH_TIME_NOW, 4LL * NSEC_PER_SEC)) != 0 ||
            start_err != nil) {
            delete state;
            return;
        }
        {
            std::unique_lock lock(state->mutex);
            state->cv.wait_for(lock, std::chrono::milliseconds(800), [state] { return state->has_frame; });
        }
        bits_ = state;
    }
}

ScreenRegionGrabber::~ScreenRegionGrabber() {
    auto* state = static_cast<MacGrabberState*>(bits_);
    if (state == nullptr) {
        return;
    }
    @autoreleasepool {
        if (state->stream != nil) {
            dispatch_semaphore_t sem = dispatch_semaphore_create(0);
            [state->stream stopCaptureWithCompletionHandler:^(NSError* e) {
                (void)e;
                dispatch_semaphore_signal(sem);
            }];
            dispatch_semaphore_wait(sem, dispatch_time(DISPATCH_TIME_NOW, 2LL * NSEC_PER_SEC));
            state->stream = nil;
        }
        state->delegate = nil;
    }
    delete state;
    bits_ = nullptr;
}

bool ScreenRegionGrabber::grab(std::vector<std::uint32_t>& out) {
    auto* state = static_cast<MacGrabberState*>(bits_);
    if (state == nullptr) {
        return false;
    }
    std::lock_guard lock(state->mutex);
    if (!state->has_frame) {
        return false;
    }
    out = state->latest;
    return true;
}

std::optional<QRect> foreground_window_rect() {
    @autoreleasepool {
        NSRunningApplication* front = [[NSWorkspace sharedWorkspace] frontmostApplication];
        if (front == nil) {
            return std::nullopt;
        }
        const pid_t front_pid = [front processIdentifier];
        CFArrayRef list = CGWindowListCopyWindowInfo(
            kCGWindowListOptionOnScreenOnly | kCGWindowListExcludeDesktopElements, kCGNullWindowID);
        if (list == nullptr) {
            return std::nullopt;
        }
        QRect bounds;
        for (QScreen* s : QGuiApplication::screens()) {
            bounds = bounds.united(physical_geometry(s));
        }
        std::optional<QRect> result;
        NSArray* arr = (__bridge NSArray*)list;
        for (NSDictionary* info in arr) {
            NSNumber* pid = info[(__bridge NSString*)kCGWindowOwnerPID];
            NSNumber* layer = info[(__bridge NSString*)kCGWindowLayer];
            if (pid == nil || [pid intValue] != front_pid || layer == nil || [layer intValue] != 0) {
                continue;
            }
            NSDictionary* bounds_dict = info[(__bridge NSString*)kCGWindowBounds];
            CGRect cg_rect{};
            if (bounds_dict == nil ||
                !CGRectMakeWithDictionaryRepresentation((__bridge CFDictionaryRef)bounds_dict, &cg_rect)) {
                continue;
            }
            const QRect phys = logical_rect_to_physical(cg_rect).intersected(bounds);
            if (phys.width() >= kMinWindowSize && phys.height() >= kMinWindowSize) {
                result = phys;
                break;
            }
        }
        CFRelease(list);
        return result;
    }
}

std::optional<DesktopSnapshot> take_desktop_snapshot(bool with_windows) {
    @autoreleasepool {
        SCShareableContent* content = fetch_shareable_content();
        if (content == nil || content.displays.count == 0) {
            return std::nullopt;
        }

        DesktopSnapshot snapshot;
        struct ShotPart {
            QRect phys_rect;
            QImage img;
        };
        std::vector<ShotPart> parts;

        for (SCDisplay* d in content.displays) {
            QScreen* screen = qscreen_for_display(d.displayID);
            if (screen == nullptr) {
                continue;
            }
            const QRect phys = physical_geometry(screen);
            const CGRect b = CGDisplayBounds(d.displayID);
            const QImage img =
                capture_display_rect(d, CGRectMake(0, 0, b.size.width, b.size.height), phys.width(), phys.height());
            if (img.isNull()) {
                continue;
            }
            snapshot.bounds = snapshot.bounds.united(phys);
            snapshot.monitors.push_back({screen, phys, screen->devicePixelRatio()});
            parts.push_back({phys, img});
        }
        if (snapshot.monitors.empty() || snapshot.bounds.isEmpty()) {
            return std::nullopt;
        }

        snapshot.image = QImage(snapshot.bounds.size(), QImage::Format_RGB32);
        snapshot.image.fill(Qt::black);
        {
            QPainter painter(&snapshot.image);
            for (const ShotPart& p : parts) {
                painter.drawImage(p.phys_rect.topLeft() - snapshot.bounds.topLeft(), p.img);
            }
        }
        if (with_windows) {
            collect_windows(snapshot.bounds, snapshot.windows);
        }
        log_debug("macOS 截图：桌面 {}x{}{:+}{:+}，{} 块显示器，{} 个窗口", snapshot.bounds.width(),
                  snapshot.bounds.height(), snapshot.bounds.x(), snapshot.bounds.y(), snapshot.monitors.size(),
                  snapshot.windows.size());
        return snapshot;
    }
}

QScreen* screen_at_physical(QPoint physical) {
    QScreen* nearest = QGuiApplication::primaryScreen();
    qint64 best = std::numeric_limits<qint64>::max();
    for (QScreen* screen : QGuiApplication::screens()) {
        const QRect rect = physical_geometry(screen);
        if (rect.contains(physical)) {
            return screen;
        }
        const qint64 dx = std::max({rect.left() - physical.x(), 0, physical.x() - rect.right()});
        const qint64 dy = std::max({rect.top() - physical.y(), 0, physical.y() - rect.bottom()});
        if (dx * dx + dy * dy < best) {
            best = dx * dx + dy * dy;
            nearest = screen;
        }
    }
    return nearest;
}

QRect physical_geometry(QScreen* screen) {
    if (screen == nullptr) {
        return {};
    }
    const QRect logical = screen->geometry();
    const qreal dpr = std::max<qreal>(1.0, screen->devicePixelRatio());
    const qreal origin_scale = max_screen_dpr();
    const QPoint origin(static_cast<int>(std::lround(logical.x() * origin_scale)),
                        static_cast<int>(std::lround(logical.y() * origin_scale)));
    const QSize size(std::max(1, static_cast<int>(std::lround(logical.width() * dpr))),
                     std::max(1, static_cast<int>(std::lround(logical.height() * dpr))));
    return {origin, size};
}

QPointF physical_to_logical(QPoint physical, QScreen* screen) {
    if (screen == nullptr) {
        return physical;
    }
    const QPoint origin = physical_geometry(screen).topLeft();
    return QPointF(screen->geometry().topLeft()) + QPointF(physical - origin) / screen->devicePixelRatio();
}

QPoint cursor_physical_pos() {
    const QPoint logical = QCursor::pos();
    QScreen* screen = QGuiApplication::screenAt(logical);
    if (screen == nullptr) {
        screen = QGuiApplication::primaryScreen();
    }
    if (screen == nullptr) {
        return logical;
    }
    const QPoint phys_origin = physical_geometry(screen).topLeft();
    const QPoint log_origin = screen->geometry().topLeft();
    const qreal dpr = screen->devicePixelRatio();
    return phys_origin + ((QPointF(logical - log_origin)) * dpr).toPoint();
}

void set_cursor_physical_pos(QPoint physical) {
    QScreen* screen = screen_at_physical(physical);
    const QPointF logical = physical_to_logical(physical, screen);
    CGWarpMouseCursorPosition(CGPointMake(logical.x(), logical.y()));
    CGAssociateMouseAndMouseCursorPosition(true);
}

}  // namespace mp::ui
