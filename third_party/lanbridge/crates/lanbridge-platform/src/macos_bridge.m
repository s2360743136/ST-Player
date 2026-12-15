// macOS 原生桥接：CoreGraphics 键鼠捕获/注入 + AppKit NSPasteboard 文本/图片读写 + 权限检测
#import <Cocoa/Cocoa.h>
#import <CoreGraphics/CoreGraphics.h>
#import <ApplicationServices/ApplicationServices.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

static const int64_t LB_INJECTED_TAG = 0x4C414E42;

typedef struct {
    int32_t x;
    int32_t y;
    int32_t width;
    int32_t height;
} LbRect;

// 向 Rust 上报的事件结构
typedef struct {
    int32_t kind;     // 1=move, 2=btn, 3=wheel, 4=key, 5=flags
    int32_t x;        // 光标绝对位置 X
    int32_t y;        // 光标绝对位置 Y
    int32_t dx;       // 相对位移 X 或 水平滚轮
    int32_t dy;       // 相对位移 Y 或 垂直滚轮
    int32_t code;     // 按钮编号(1..5) 或 CGKeyCode
    int32_t down;     // 1=按下, 0=抬起
    uint64_t flags;   // CGEventFlags
} LbMacEvent;

// Rust 回调：返回 true 表示吞掉该事件（不传递给 macOS 本地应用）
typedef bool (*LbMacEventCallback)(const LbMacEvent *ev);

static CFMachPortRef g_event_tap = NULL;
static CFRunLoopRef g_tap_runloop = NULL;
static LbMacEventCallback g_event_cb = NULL;
static CGEventSourceRef g_event_source = NULL;

static CGEventSourceRef ensure_event_source(void) {
    if (g_event_source == NULL) {
        g_event_source = CGEventSourceCreate(kCGEventSourceStateHIDSystemState);
        if (g_event_source != NULL) {
            CGEventSourceSetLocalEventsSuppressionInterval(g_event_source, 0.0);
        }
    }
    return g_event_source;
}

LbRect lb_mac_main_screen_bounds(void) {
    CGDirectDisplayID main_id = CGMainDisplayID();
    CGRect b = CGDisplayBounds(main_id);
    LbRect r;
    r.x = (int32_t)b.origin.x;
    r.y = (int32_t)b.origin.y;
    r.width = (int32_t)b.size.width;
    r.height = (int32_t)b.size.height;
    return r;
}

bool lb_mac_check_accessibility(bool prompt) {
    @autoreleasepool {
        NSDictionary *opts = @{ (__bridge id)kAXTrustedCheckOptionPrompt: @(prompt) };
        return AXIsProcessTrustedWithOptions((__bridge CFDictionaryRef)opts);
    }
}

bool lb_mac_check_screen_recording(void) {
    return CGPreflightScreenCaptureAccess();
}

void lb_mac_set_cursor_associated(bool associated) {
    CGAssociateMouseAndMouseCursorPosition(associated ? true : false);
}

void lb_mac_warp_cursor(int32_t x, int32_t y) {
    CGPoint pt = CGPointMake((CGFloat)x, (CGFloat)y);
    CGWarpMouseCursorPosition(pt);
}

void lb_mac_inject_mouse_move(int32_t x, int32_t y, int32_t dx, int32_t dy, int32_t drag_btn) {
    CGEventSourceRef src = ensure_event_source();
    CGPoint pt = CGPointMake((CGFloat)x, (CGFloat)y);
    CGEventType ev_type = kCGEventMouseMoved;
    CGMouseButton btn = kCGMouseButtonLeft;
    if (drag_btn == 1) {
        ev_type = kCGEventLeftMouseDragged;
        btn = kCGMouseButtonLeft;
    } else if (drag_btn == 2) {
        ev_type = kCGEventRightMouseDragged;
        btn = kCGMouseButtonRight;
    } else if (drag_btn >= 3) {
        ev_type = kCGEventOtherMouseDragged;
        btn = kCGMouseButtonCenter;
    }
    CGEventRef ev = CGEventCreateMouseEvent(src, ev_type, pt, btn);
    if (!ev) return;
    CGEventSetIntegerValueField(ev, kCGEventSourceUserData, LB_INJECTED_TAG);
    CGEventSetIntegerValueField(ev, kCGMouseEventDeltaX, dx);
    CGEventSetIntegerValueField(ev, kCGMouseEventDeltaY, dy);
    if (drag_btn >= 3) {
        CGEventSetIntegerValueField(ev, kCGMouseEventButtonNumber, drag_btn - 1);
    }
    CGEventPost(kCGHIDEventTap, ev);
    CFRelease(ev);
}

void lb_mac_inject_mouse_button(int32_t x, int32_t y, int32_t button, bool down, int32_t click_state) {
    CGEventSourceRef src = ensure_event_source();
    CGPoint pt = CGPointMake((CGFloat)x, (CGFloat)y);
    CGEventType ev_type;
    CGMouseButton cg_btn;
    int64_t btn_num = 0;

    switch (button) {
        case 1:
            ev_type = down ? kCGEventLeftMouseDown : kCGEventLeftMouseUp;
            cg_btn = kCGMouseButtonLeft;
            btn_num = 0;
            break;
        case 2:
            ev_type = down ? kCGEventRightMouseDown : kCGEventRightMouseUp;
            cg_btn = kCGMouseButtonRight;
            btn_num = 1;
            break;
        case 3:
            ev_type = down ? kCGEventOtherMouseDown : kCGEventOtherMouseUp;
            cg_btn = kCGMouseButtonCenter;
            btn_num = 2;
            break;
        case 4:
            ev_type = down ? kCGEventOtherMouseDown : kCGEventOtherMouseUp;
            cg_btn = (CGMouseButton)3;
            btn_num = 3;
            break;
        case 5:
            ev_type = down ? kCGEventOtherMouseDown : kCGEventOtherMouseUp;
            cg_btn = (CGMouseButton)4;
            btn_num = 4;
            break;
        default:
            return;
    }

    CGEventRef ev = CGEventCreateMouseEvent(src, ev_type, pt, cg_btn);
    if (!ev) return;
    CGEventSetIntegerValueField(ev, kCGEventSourceUserData, LB_INJECTED_TAG);
    CGEventSetIntegerValueField(ev, kCGMouseEventClickState, click_state > 0 ? click_state : 1);
    if (button >= 3) {
        CGEventSetIntegerValueField(ev, kCGMouseEventButtonNumber, btn_num);
    }
    CGEventPost(kCGHIDEventTap, ev);
    CFRelease(ev);
}

void lb_mac_inject_scroll(int32_t dx_px, int32_t dy_px) {
    CGEventSourceRef src = ensure_event_source();
    CGEventRef ev = CGEventCreateScrollWheelEvent(src, kCGScrollEventUnitPixel, 2, dy_px, dx_px);
    if (!ev) return;
    CGEventSetIntegerValueField(ev, kCGEventSourceUserData, LB_INJECTED_TAG);
    CGEventPost(kCGHIDEventTap, ev);
    CFRelease(ev);
}

void lb_mac_inject_key(uint16_t keycode, bool down, bool is_modifier, uint64_t cg_flags) {
    CGEventSourceRef src = ensure_event_source();
    CGEventRef ev = CGEventCreateKeyboardEvent(src, (CGKeyCode)keycode, down ? true : false);
    if (!ev) return;
    if (is_modifier) {
        CGEventSetType(ev, kCGEventFlagsChanged);
    }
    CGEventSetFlags(ev, (CGEventFlags)cg_flags);
    CGEventSetIntegerValueField(ev, kCGEventSourceUserData, LB_INJECTED_TAG);
    CGEventPost(kCGHIDEventTap, ev);
    CFRelease(ev);
}

static CGEventRef tap_callback(CGEventTapProxy proxy, CGEventType type, CGEventRef event, void *refcon) {
    (void)proxy;
    (void)refcon;

    if (type == kCGEventTapDisabledByTimeout || type == kCGEventTapDisabledByUserInput) {
        if (g_event_tap != NULL) {
            CGEventTapEnable(g_event_tap, true);
        }
        return event;
    }

    if (g_event_cb == NULL || event == NULL) {
        return event;
    }

    // 100% 放行本程序自身注入的事件，杜绝回环
    if (CGEventGetIntegerValueField(event, kCGEventSourceUserData) == LB_INJECTED_TAG) {
        return event;
    }

    LbMacEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.flags = (uint64_t)CGEventGetFlags(event);

    switch (type) {
        case kCGEventMouseMoved:
        case kCGEventLeftMouseDragged:
        case kCGEventRightMouseDragged:
        case kCGEventOtherMouseDragged: {
            CGPoint loc = CGEventGetLocation(event);
            ev.kind = 1;
            ev.x = (int32_t)loc.x;
            ev.y = (int32_t)loc.y;
            ev.dx = (int32_t)CGEventGetIntegerValueField(event, kCGMouseEventDeltaX);
            ev.dy = (int32_t)CGEventGetIntegerValueField(event, kCGMouseEventDeltaY);
            break;
        }
        case kCGEventLeftMouseDown:
        case kCGEventLeftMouseUp: {
            ev.kind = 2;
            ev.code = 1;
            ev.down = (type == kCGEventLeftMouseDown) ? 1 : 0;
            break;
        }
        case kCGEventRightMouseDown:
        case kCGEventRightMouseUp: {
            ev.kind = 2;
            ev.code = 2;
            ev.down = (type == kCGEventRightMouseDown) ? 1 : 0;
            break;
        }
        case kCGEventOtherMouseDown:
        case kCGEventOtherMouseUp: {
            int64_t num = CGEventGetIntegerValueField(event, kCGMouseEventButtonNumber);
            ev.kind = 2;
            ev.code = (int32_t)(num + 1);
            ev.down = (type == kCGEventOtherMouseDown) ? 1 : 0;
            break;
        }
        case kCGEventScrollWheel: {
            ev.kind = 3;
            ev.dy = (int32_t)CGEventGetIntegerValueField(event, kCGScrollWheelEventPointDeltaAxis1);
            ev.dx = (int32_t)CGEventGetIntegerValueField(event, kCGScrollWheelEventPointDeltaAxis2);
            if (ev.dy == 0 && ev.dx == 0) {
                ev.dy = (int32_t)CGEventGetIntegerValueField(event, kCGScrollWheelEventDeltaAxis1) * 30;
                ev.dx = (int32_t)CGEventGetIntegerValueField(event, kCGScrollWheelEventDeltaAxis2) * 30;
            }
            break;
        }
        case kCGEventKeyDown:
        case kCGEventKeyUp: {
            ev.kind = 4;
            ev.code = (int32_t)CGEventGetIntegerValueField(event, kCGKeyboardEventKeycode);
            ev.down = (type == kCGEventKeyDown) ? 1 : 0;
            break;
        }
        case kCGEventFlagsChanged: {
            ev.kind = 5;
            ev.code = (int32_t)CGEventGetIntegerValueField(event, kCGKeyboardEventKeycode);
            break;
        }
        default:
            return event;
    }

    if (g_event_cb(&ev)) {
        return NULL;
    }
    return event;
}

// 在专用线程上启动 CGEventTap 与 CFRunLoop；若缺辅助功能权限则返回 false
bool lb_mac_run_event_tap(LbMacEventCallback cb) {
    g_event_cb = cb;
    CGEventMask mask =
        CGEventMaskBit(kCGEventMouseMoved) |
        CGEventMaskBit(kCGEventLeftMouseDown) |
        CGEventMaskBit(kCGEventLeftMouseUp) |
        CGEventMaskBit(kCGEventLeftMouseDragged) |
        CGEventMaskBit(kCGEventRightMouseDown) |
        CGEventMaskBit(kCGEventRightMouseUp) |
        CGEventMaskBit(kCGEventRightMouseDragged) |
        CGEventMaskBit(kCGEventOtherMouseDown) |
        CGEventMaskBit(kCGEventOtherMouseUp) |
        CGEventMaskBit(kCGEventOtherMouseDragged) |
        CGEventMaskBit(kCGEventScrollWheel) |
        CGEventMaskBit(kCGEventKeyDown) |
        CGEventMaskBit(kCGEventKeyUp) |
        CGEventMaskBit(kCGEventFlagsChanged);

    g_event_tap = CGEventTapCreate(
        kCGSessionEventTap,
        kCGHeadInsertEventTap,
        kCGEventTapOptionDefault,
        mask,
        tap_callback,
        NULL
    );
    if (g_event_tap == NULL) {
        return false;
    }

    CFRunLoopSourceRef source = CFMachPortCreateRunLoopSource(kCFAllocatorDefault, g_event_tap, 0);
    g_tap_runloop = CFRunLoopGetCurrent();
    CFRunLoopAddSource(g_tap_runloop, source, kCFRunLoopCommonModes);
    CGEventTapEnable(g_event_tap, true);
    CFRunLoopRun();

    g_tap_runloop = NULL;
    CFRelease(source);
    CFRelease(g_event_tap);
    g_event_tap = NULL;
    return true;
}

void lb_mac_stop_event_tap(void) {
    if (g_tap_runloop != NULL) {
        CFRunLoopStop(g_tap_runloop);
    }
}

// ===== 剪贴板（NSPasteboard）：支持 UTF-8 文本 + PNG / TIFF 自动无损转 PNG =====

int64_t lb_mac_clipboard_change_count(void) {
    @autoreleasepool {
        return (int64_t)[[NSPasteboard generalPasteboard] changeCount];
    }
}

// 返回值: 0=空或不支持, 1=UTF-8文本, 2=PNG图片；调用方必须用 lb_mac_free 释放 *out_ptr
int32_t lb_mac_clipboard_read(uint8_t **out_ptr, size_t *out_len) {
    *out_ptr = NULL;
    *out_len = 0;
    @autoreleasepool {
        NSPasteboard *pb = [NSPasteboard generalPasteboard];
        // 1. 优先读取原生 PNG
        NSData *png = [pb dataForType:NSPasteboardTypePNG];
        if (png != nil && png.length > 0) {
            uint8_t *buf = (uint8_t *)malloc(png.length);
            if (!buf) return 0;
            memcpy(buf, png.bytes, png.length);
            *out_ptr = buf;
            *out_len = png.length;
            return 2;
        }
        // 2. 次选读取 macOS 截图常见的 TIFF 并直接原生转无损 PNG
        NSData *tiff = [pb dataForType:NSPasteboardTypeTIFF];
        if (tiff != nil && tiff.length > 0) {
            NSBitmapImageRep *rep = [NSBitmapImageRep imageRepWithData:tiff];
            if (rep != nil) {
                NSData *converted = [rep representationUsingType:NSBitmapImageFileTypePNG properties:@{}];
                if (converted != nil && converted.length > 0) {
                    uint8_t *buf = (uint8_t *)malloc(converted.length);
                    if (!buf) return 0;
                    memcpy(buf, converted.bytes, converted.length);
                    *out_ptr = buf;
                    *out_len = converted.length;
                    return 2;
                }
            }
        }
        // 3. 文本
        NSString *str = [pb stringForType:NSPasteboardTypeString];
        if (str != nil && str.length > 0) {
            NSData *utf8 = [str dataUsingEncoding:NSUTF8StringEncoding];
            if (utf8 != nil && utf8.length > 0) {
                uint8_t *buf = (uint8_t *)malloc(utf8.length);
                if (!buf) return 0;
                memcpy(buf, utf8.bytes, utf8.length);
                *out_ptr = buf;
                *out_len = utf8.length;
                return 1;
            }
        }
        return 0;
    }
}

void lb_mac_free(uint8_t *ptr) {
    if (ptr != NULL) {
        free(ptr);
    }
}

// 写入文本并返回新的 changeCount
int64_t lb_mac_clipboard_write_text(const uint8_t *ptr, size_t len) {
    @autoreleasepool {
        NSPasteboard *pb = [NSPasteboard generalPasteboard];
        NSString *str = [[NSString alloc] initWithBytes:ptr length:len encoding:NSUTF8StringEncoding];
        if (str == nil) return -1;
        [pb clearContents];
        [pb setString:str forType:NSPasteboardTypeString];
        return (int64_t)[pb changeCount];
    }
}

// 写入 PNG 图片并返回新的 changeCount
int64_t lb_mac_clipboard_write_png(const uint8_t *ptr, size_t len) {
    @autoreleasepool {
        NSPasteboard *pb = [NSPasteboard generalPasteboard];
        NSData *data = [NSData dataWithBytes:ptr length:len];
        if (data == nil) return -1;
        [pb clearContents];
        [pb setData:data forType:NSPasteboardTypePNG];
        return (int64_t)[pb changeCount];
    }
}
