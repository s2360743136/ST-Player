#include "mac_window_util.h"

#import <AVFoundation/AVFoundation.h>
#import <AppKit/AppKit.h>
#import <ApplicationServices/ApplicationServices.h>
#import <Carbon/Carbon.h>
#import <CoreGraphics/CoreGraphics.h>
#import <IOKit/IOKitLib.h>

#include <QApplication>
#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QProcess>
#include <QWidget>

#include <cmath>
#include <memory>
#include <utility>

@interface MpReopenHandler : NSObject
@property(nonatomic, assign) std::function<void()>* callback;
- (void)handleReopenEvent:(NSAppleEventDescriptor*)event withReplyEvent:(NSAppleEventDescriptor*)reply;
@end

@implementation MpReopenHandler
- (void)handleReopenEvent:(NSAppleEventDescriptor*)event withReplyEvent:(NSAppleEventDescriptor*)reply {
    (void)event;
    (void)reply;
    if (self.callback != nullptr && *self.callback) {
        (*self.callback)();
    }
}
@end

namespace mp::ui {

namespace {

NSWindow* ns_window_for(QWidget& widget) {
    // winId() 在 Qt macOS 上返回对应的 NSView*（ARC 下需经 __bridge 转换）
    NSView* view = (__bridge NSView*)reinterpret_cast<void*>(widget.winId());
    if (view == nil) {
        return nil;
    }
    return [view window];
}

int g_dock_state = -1;  // -1 未初始化，0=Accessory(隐藏程序坞)，1=Regular(显示程序坞)
std::function<void()> g_reopen_callback;
MpReopenHandler* g_reopen_handler = nil;

}  // namespace

bool mac_set_capture_protection(QWidget& window, bool on) {
    @autoreleasepool {
        NSWindow* ns_win = ns_window_for(window);
        if (ns_win == nil) {
            return false;
        }
        [ns_win setSharingType:(on ? NSWindowSharingNone : NSWindowSharingReadOnly)];
        return true;
    }
}

void mac_set_window_topmost(QWidget& window, bool topmost) {
    @autoreleasepool {
        NSWindow* ns_win = ns_window_for(window);
        if (ns_win == nil) {
            return;
        }
        [ns_win setLevel:(topmost ? NSFloatingWindowLevel : NSNormalWindowLevel)];
    }
}

void mac_elevate_overlay_window(QWidget& window) {
    @autoreleasepool {
        NSWindow* ns_win = ns_window_for(window);
        if (ns_win == nil) {
            return;
        }
        [ns_win setLevel:NSScreenSaverWindowLevel];
        [ns_win setCollectionBehavior:NSWindowCollectionBehaviorCanJoinAllSpaces |
                                      NSWindowCollectionBehaviorFullScreenAuxiliary |
                                      NSWindowCollectionBehaviorStationary];
    }
}

void mac_set_window_click_through(QWidget& window, bool click_through) {
    @autoreleasepool {
        NSWindow* ns_win = ns_window_for(window);
        if (ns_win == nil) {
            return;
        }
        [ns_win setIgnoresMouseEvents:(click_through ? YES : NO)];
    }
}

void mac_inject_scroll_wheel(int delta_120) {
    // Windows 的一格（120）对应 macOS 上大约 3 行滚动
    const double lines_f = (static_cast<double>(delta_120) / 120.0) * 3.0;
    int32_t lines = static_cast<int32_t>(std::lround(lines_f));
    if (lines == 0 && delta_120 != 0) {
        lines = delta_120 > 0 ? 1 : -1;
    }
    CGEventRef event = CGEventCreateScrollWheelEvent(nullptr, kCGScrollEventUnitLine, 1, lines);
    if (event != nullptr) {
        CGEventPost(kCGHIDEventTap, event);
        CFRelease(event);
    }
}

QString mac_platform_uuid() {
    @autoreleasepool {
        io_service_t platform_expert =
            IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("IOPlatformExpertDevice"));
        if (platform_expert == 0) {
            return {};
        }
        CFTypeRef uuid_ref =
            IORegistryEntryCreateCFProperty(platform_expert, CFSTR(kIOPlatformUUIDKey), kCFAllocatorDefault, 0);
        IOObjectRelease(platform_expert);
        if (uuid_ref == nullptr) {
            return {};
        }
        QString out;
        if (CFGetTypeID(uuid_ref) == CFStringGetTypeID()) {
            NSString* str = (__bridge NSString*)uuid_ref;
            out = QString::fromUtf8([str UTF8String]);
        }
        CFRelease(uuid_ref);
        return out;
    }
}

bool mac_screen_capture_permission(bool request_if_needed) {
    if (CGPreflightScreenCaptureAccess()) {
        return true;
    }
    if (request_if_needed) {
        return CGRequestScreenCaptureAccess();
    }
    return false;
}

MacPermissionState mac_query_permissions() {
    @autoreleasepool {
        MacPermissionState state;
        state.accessibility = AXIsProcessTrusted() != false;
        state.screen_recording = CGPreflightScreenCaptureAccess() != false;
        const AVAuthorizationStatus mic = [AVCaptureDevice authorizationStatusForMediaType:AVMediaTypeAudio];
        if (mic == AVAuthorizationStatusAuthorized) {
            state.microphone_status = 2;
        } else if (mic == AVAuthorizationStatusNotDetermined) {
            state.microphone_status = 0;
        } else {
            state.microphone_status = 1;
        }
        return state;
    }
}

void mac_request_accessibility_prompt() {
    @autoreleasepool {
        NSDictionary* opts = @{(__bridge id)kAXTrustedCheckOptionPrompt : @YES};
        AXIsProcessTrustedWithOptions((__bridge CFDictionaryRef)opts);
    }
}

void mac_request_screen_recording_prompt() {
    @autoreleasepool {
        CGRequestScreenCaptureAccess();
    }
}

void mac_request_microphone_prompt(std::function<void(bool)> on_finished) {
    @autoreleasepool {
        auto cb = std::make_shared<std::function<void(bool)>>(std::move(on_finished));
        [AVCaptureDevice requestAccessForMediaType:AVMediaTypeAudio
                                 completionHandler:^(BOOL granted) {
                                     if (*cb) {
                                         (*cb)(granted != NO);
                                     }
                                 }];
    }
}

void mac_open_privacy_pane(const QString& pane_key) {
    QProcess::startDetached(
        QStringLiteral("open"),
        {QStringLiteral("x-apple.systempreferences:com.apple.preference.security?Privacy_%1").arg(pane_key)});
}

namespace {

QString current_app_bundle_path() {
    // /Applications/ST-Player.app/Contents/MacOS/ST-Player -> /Applications/ST-Player.app
    QDir dir(QCoreApplication::applicationDirPath());
    if (dir.cdUp() && dir.cdUp() && dir.absolutePath().endsWith(QStringLiteral(".app"))) {
        return dir.absolutePath();
    }
    return QStringLiteral("/Applications/ST-Player.app");
}

}  // namespace

void mac_reveal_app_in_finder() {
    QProcess::startDetached(QStringLiteral("open"), {QStringLiteral("-R"), current_app_bundle_path()});
}

bool mac_reset_stale_permissions() {
    // 调用系统官方 tccutil 清理本应用旧版无效记录，用户随后可在系统设置里干净重勾
    const int r1 = QProcess::execute(QStringLiteral("/usr/bin/tccutil"),
                                     {QStringLiteral("reset"), QStringLiteral("Accessibility"),
                                      QStringLiteral("local.stplayer.app")});
    const int r2 = QProcess::execute(QStringLiteral("/usr/bin/tccutil"),
                                     {QStringLiteral("reset"), QStringLiteral("ScreenCapture"),
                                      QStringLiteral("local.stplayer.app")});
    return r1 == 0 || r2 == 0;
}

void mac_restart_application() {
    const QString app_path = current_app_bundle_path();
    const QString escaped = QString(app_path).replace(QLatin1Char('\''), QStringLiteral("'\\''"));
    // 延迟 0.6s 重新拉起自身（确保旧进程完全退出并释放 24881 端口与单实例锁）
    QProcess::startDetached(QStringLiteral("/bin/sh"),
                            {QStringLiteral("-c"),
                             QStringLiteral("sleep 0.6; open -a '%1'").arg(escaped)});
    QApplication::quit();
}

void mac_set_dock_visible(bool visible) {
    @autoreleasepool {
        if (NSApp == nil) {
            return;
        }
        const int target = visible ? 1 : 0;
        if (g_dock_state == target) {
            return;
        }
        g_dock_state = target;
        if (visible) {
            [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
            [NSApp activateIgnoringOtherApps:YES];
        } else {
            // 全部普通窗口关闭/隐藏后切换为 Accessory：程序坞图标立即退出消失，顶部菜单栏与后台常驻不受影响
            [NSApp setActivationPolicy:NSApplicationActivationPolicyAccessory];
        }
    }
}

void mac_activate_app() {
    @autoreleasepool {
        if (NSApp != nil) {
            [NSApp activateIgnoringOtherApps:YES];
        }
    }
}

void mac_install_reopen_handler(std::function<void()> on_reopen) {
    @autoreleasepool {
        g_reopen_callback = std::move(on_reopen);
        if (g_reopen_handler == nil) {
            g_reopen_handler = [[MpReopenHandler alloc] init];
            g_reopen_handler.callback = &g_reopen_callback;
            [[NSAppleEventManager sharedAppleEventManager]
                setEventHandler:g_reopen_handler
                    andSelector:@selector(handleReopenEvent:withReplyEvent:)
                  forEventClass:kCoreEventClass
                     andEventID:kAEReopenApplication];
        }
    }
}

}  // namespace mp::ui
