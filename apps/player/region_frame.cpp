#include "region_frame.h"

#if defined(_WIN32)
#include <windows.h>
#elif defined(__APPLE__)
#include "mac_window_util.h"
#endif

#include <QPainter>
#include <QScreen>

#include <algorithm>

#include "screen_snapshot.h"

namespace mp::ui {

namespace {

constexpr int kFrameMargin = 3;  // 框画在选区外面 3 个逻辑像素宽的一圈里
constexpr int kGap = 10;         // 面板离选区的距离（逻辑像素）

// 选区在它所在屏幕上的逻辑坐标范围（四个角分别换算，跨缩放比例不同的屏幕时也不至于偏太多）
QRectF logical_rect(const QRect& physical, QScreen* screen) {
    const QPointF top_left = physical_to_logical(physical.topLeft(), screen);
    const QPointF bottom_right =
        physical_to_logical(physical.topLeft() + QPoint(physical.width(), physical.height()), screen);
    return {top_left, bottom_right};
}

}  // namespace

RegionFrame::RegionFrame(const QRect& physical, const QColor& color)
    : QWidget(nullptr, Qt::Window | Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint | Qt::Tool |
                           Qt::WindowTransparentForInput | Qt::NoDropShadowWindowHint),
      color_(color) {
    setAttribute(Qt::WA_TranslucentBackground);
    setAttribute(Qt::WA_ShowWithoutActivating);
    QScreen* screen = screen_at_physical(physical.center());
    setScreen(screen);
    setGeometry(logical_rect(physical, screen).toAlignedRect().adjusted(-kFrameMargin, -kFrameMargin, kFrameMargin,
                                                                       kFrameMargin));
#if defined(__APPLE__)
    mac_elevate_overlay_window(*this);
#endif
}

void RegionFrame::paintEvent(QPaintEvent* /*event*/) {
    QPainter painter(this);
    painter.setPen(QPen(color_, 2.0, Qt::DashLine));
    painter.setBrush(Qt::NoBrush);
    painter.drawRect(QRectF(rect()).adjusted(1.0, 1.0, -1.0, -1.0));
}

void exclude_from_capture(QWidget* window) {
    if (window == nullptr) {
        return;
    }
#if defined(_WIN32)
    // WDA_EXCLUDEFROMCAPTURE = 0x11；老 SDK 里没有这个宏，直接写数值
    constexpr DWORD kExcludeFromCapture = 0x00000011;
    SetWindowDisplayAffinity(reinterpret_cast<HWND>(window->winId()), kExcludeFromCapture);
#elif defined(__APPLE__)
    mac_set_capture_protection(*window, true);
#endif
}

QPoint place_beside(const QRect& physical, QSize size) {
    QScreen* screen = screen_at_physical(physical.center());
    const QRect area = screen->availableGeometry();
    const QRectF region = logical_rect(physical, screen);
    const QPoint candidates[] = {
        QPoint(qRound(region.right()) + kGap, qRound(region.top())),                  // 右边
        QPoint(qRound(region.left()) - kGap - size.width(), qRound(region.top())),    // 左边
        QPoint(qRound(region.left()), qRound(region.bottom()) + kGap),                // 下面
        QPoint(qRound(region.left()), qRound(region.top()) - kGap - size.height()),   // 上面
    };
    for (QPoint position : candidates) {
        // 竖直方向放不下时往上挪一挪，只要水平方向不压住选区就行
        position.setY(std::clamp(position.y(), area.top(), std::max(area.top(), area.bottom() - size.height())));
        position.setX(std::clamp(position.x(), area.left(), std::max(area.left(), area.right() - size.width())));
        const QRect panel(position, size);
        if (area.contains(panel) && !panel.intersects(region.toAlignedRect())) {
            return position;
        }
    }
    return QPoint(qRound(region.right()) - size.width() - kGap, qRound(region.bottom()) - size.height() - kGap);
}

}  // namespace mp::ui
