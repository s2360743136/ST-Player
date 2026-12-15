#include "element_probe.h"

#import <ApplicationServices/ApplicationServices.h>

#include <QGuiApplication>
#include <QMetaObject>
#include <QScreen>

#include <cmath>

#include "screen_snapshot.h"

namespace mp::ui {

namespace {

// 使用 macOS Auxiliary/Accessibility (AXUIElement) 接口探测鼠标下的控件边界。
// 未授予辅助功能权限时静默返回空，由截图界面平滑回退到窗口级识别，不弹扰民弹窗。
std::optional<QRect> probe_ax_element(QPoint physical_point) {
    if (!AXIsProcessTrusted()) {
        return std::nullopt;
    }
    QScreen* screen = screen_at_physical(physical_point);
    if (screen == nullptr) {
        return std::nullopt;
    }
    const QPointF logical_pt = physical_to_logical(physical_point, screen);
    AXUIElementRef system_wide = AXUIElementCreateSystemWide();
    if (system_wide == nullptr) {
        return std::nullopt;
    }

    AXUIElementRef element = nullptr;
    const AXError err = AXUIElementCopyElementAtPosition(system_wide, static_cast<float>(logical_pt.x()),
                                                         static_cast<float>(logical_pt.y()), &element);
    CFRelease(system_wide);
    if (err != kAXErrorSuccess || element == nullptr) {
        return std::nullopt;
    }

    CFTypeRef pos_ref = nullptr;
    CFTypeRef size_ref = nullptr;
    CGPoint ax_pos{};
    CGSize ax_size{};
    bool ok = false;
    if (AXUIElementCopyAttributeValue(element, kAXPositionAttribute, &pos_ref) == kAXErrorSuccess &&
        AXUIElementCopyAttributeValue(element, kAXSizeAttribute, &size_ref) == kAXErrorSuccess &&
        pos_ref != nullptr && size_ref != nullptr) {
        if (AXValueGetValue(static_cast<AXValueRef>(pos_ref), kAXValueTypeCGPoint, &ax_pos) &&
            AXValueGetValue(static_cast<AXValueRef>(size_ref), kAXValueTypeCGSize, &ax_size) &&
            ax_size.width >= 4.0 && ax_size.height >= 4.0) {
            ok = true;
        }
    }
    if (pos_ref != nullptr) {
        CFRelease(pos_ref);
    }
    if (size_ref != nullptr) {
        CFRelease(size_ref);
    }
    CFRelease(element);
    if (!ok) {
        return std::nullopt;
    }

    // 将 AX 返回的逻辑点矩形映射回对应屏幕的物理像素坐标
    const qreal dpr = screen->devicePixelRatio();
    const QPoint logical_origin = screen->geometry().topLeft();
    const QPoint phys_origin = physical_geometry(screen).topLeft();
    const int x = phys_origin.x() + static_cast<int>(std::lround((ax_pos.x - logical_origin.x()) * dpr));
    const int y = phys_origin.y() + static_cast<int>(std::lround((ax_pos.y - logical_origin.y()) * dpr));
    const int w = static_cast<int>(std::lround(ax_size.width * dpr));
    const int h = static_cast<int>(std::lround(ax_size.height * dpr));
    const QRect rect = QRect(x, y, w, h).intersected(physical_geometry(screen));
    if (rect.width() < 4 || rect.height() < 4) {
        return std::nullopt;
    }
    return rect;
}

}  // namespace

ElementProbe::ElementProbe(QObject* parent) : QObject(parent) {
    worker_ = std::thread([this] { run(); });
}

ElementProbe::~ElementProbe() {
    {
        const std::lock_guard lock(mutex_);
        stopping_ = true;
    }
    wake_.notify_all();
    if (worker_.joinable()) {
        worker_.join();
    }
}

void ElementProbe::request(quint64 window, QPoint point, quint64 ticket) {
    {
        const std::lock_guard lock(mutex_);
        pending_ = Request{window, point, ticket};
    }
    wake_.notify_one();
}

void ElementProbe::run() {
    while (true) {
        Request req;
        {
            std::unique_lock lock(mutex_);
            wake_.wait(lock, [this] { return stopping_ || pending_.has_value(); });
            if (stopping_) {
                break;
            }
            req = *pending_;
            pending_.reset();
        }
        if (const std::optional<QRect> rect = probe_ax_element(req.point)) {
            QMetaObject::invokeMethod(
                this, [this, ticket = req.ticket, element = *rect] { emit found(ticket, element); },
                Qt::QueuedConnection);
        }
    }
}

}  // namespace mp::ui
