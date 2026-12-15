#include "snip_overlay.h"

#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QScreen>
#include <QWheelEvent>

#include "screen_snapshot.h"
#include "snip_session.h"
#if defined(__APPLE__)
#include "mac_window_util.h"
#endif

namespace mp::ui {

SnipOverlay::SnipOverlay(SnipSession& session, const MonitorShot& monitor, QWidget* parent)
    // Qt::Tool：不在任务栏、Alt+Tab 里出现；置顶：盖住所有窗口（包括任务栏）
    : QWidget(parent, Qt::Window | Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint | Qt::Tool |
                          Qt::NoDropShadowWindowHint),
      session_(session),
      physical_(monitor.rect) {
    setAttribute(Qt::WA_OpaquePaintEvent);  // 每次都把要重画的区域画满，不用先擦背景，避免闪烁
    setAttribute(Qt::WA_NoSystemBackground);
    setMouseTracking(true);
    setCursor(Qt::CrossCursor);
    setFocusPolicy(Qt::StrongFocus);
    // 先指定屏幕再设位置：窗口一开始就按这块屏幕的缩放比例创建，不会先在主屏建好再挪过来
    setScreen(monitor.screen);
    setGeometry(monitor.screen->geometry());
#if defined(__APPLE__)
    mac_elevate_overlay_window(*this);
#endif
}

QPoint SnipOverlay::to_physical(const QPointF& local) const {
    return physical_.topLeft() + (local * scale()).toPoint();
}

QPointF SnipOverlay::to_local(const QPointF& physical) const {
    return (physical - QPointF(physical_.topLeft())) / scale();
}

QRectF SnipOverlay::to_local(const QRectF& physical) const {
    return {to_local(physical.topLeft()), physical.size() / scale()};
}

void SnipOverlay::refresh(const QRect& physical) {
    const QRect visible = physical.intersected(physical_);
    if (visible.isEmpty()) {
        return;
    }
    // 外扩 1 个逻辑像素：小数缩放比例下换算出的边界可能差半个像素，宁可多画一点
    update(to_local(QRectF(visible)).toAlignedRect().adjusted(-1, -1, 1, 1));
}

void SnipOverlay::paintEvent(QPaintEvent* /*event*/) {
    QPainter painter(this);
    session_.paint(*this, painter);
}

void SnipOverlay::mousePressEvent(QMouseEvent* event) { session_.mouse_press(*this, *event); }

void SnipOverlay::mouseMoveEvent(QMouseEvent* event) { session_.mouse_move(*this, *event); }

void SnipOverlay::mouseReleaseEvent(QMouseEvent* event) { session_.mouse_release(*this, *event); }

void SnipOverlay::mouseDoubleClickEvent(QMouseEvent* event) { session_.mouse_double_click(*this, *event); }

void SnipOverlay::wheelEvent(QWheelEvent* event) { session_.wheel(*this, *event); }

void SnipOverlay::keyPressEvent(QKeyEvent* event) { session_.key_press(*this, *event); }

}  // namespace mp::ui
