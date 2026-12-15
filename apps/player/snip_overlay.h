#pragma once

#include <QRect>
#include <QRectF>
#include <QWidget>

namespace mp::ui {

class SnipSession;
struct MonitorShot;

// 截图时铺满一块显示器的遮罩窗口：显示定格的画面，把鼠标、键盘交给 SnipSession 处理。
//
// 每块显示器单独一个窗口：一个 Qt 窗口只能有一个缩放比例，跨越 100% 和 150% 两块屏幕的大窗口
// 总有一边对不齐像素。分开以后各用各的比例，混合缩放的多屏也能逐像素对齐。
// 截图逻辑一律用物理像素（虚拟桌面坐标），本窗口负责和自己的 Qt 逻辑坐标互相换算。
class SnipOverlay : public QWidget {
    Q_OBJECT

public:
    // parent 为空的是"主遮罩"（鼠标所在屏幕那个）；其余遮罩挂在主遮罩下面，见 SnipSession::start
    SnipOverlay(SnipSession& session, const MonitorShot& monitor, QWidget* parent);

    // 这块显示器的物理像素范围（虚拟桌面坐标）
    [[nodiscard]] const QRect& physical_rect() const noexcept { return physical_; }
    // 本窗口的缩放比例（设备像素比），如 150% 为 1.5
    [[nodiscard]] qreal scale() const { return devicePixelRatioF(); }

    // 本窗口里的逻辑坐标 -> 物理坐标。拖动时鼠标跑到别的屏幕上，事件仍然发给按下时的窗口，
    // 坐标会超出本窗口范围，但 Qt 用的是本窗口的比例换算的，这里按同一个比例换回去仍然准确
    [[nodiscard]] QPoint to_physical(const QPointF& local) const;
    [[nodiscard]] QPointF to_local(const QPointF& physical) const;
    [[nodiscard]] QRectF to_local(const QRectF& physical) const;

    // 物理坐标的一块区域需要重画（和本屏幕不相交时什么也不做）
    void refresh(const QRect& physical);

protected:
    void paintEvent(QPaintEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void mouseDoubleClickEvent(QMouseEvent* event) override;
    void wheelEvent(QWheelEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;

private:
    SnipSession& session_;
    QRect physical_;
};

}  // namespace mp::ui
