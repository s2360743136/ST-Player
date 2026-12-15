#pragma once

#include <QImage>
#include <QPoint>
#include <QPointF>
#include <QRect>

#include <cstdint>
#include <optional>
#include <vector>

#include "core/snip_geometry.h"

class QScreen;

namespace mp::ui {

// 截图那一刻某块显示器的信息
struct MonitorShot {
    QScreen* screen = nullptr;  // 对应的 Qt 屏幕：遮罩窗口建在它上面
    QRect rect;                 // 物理像素范围（虚拟桌面坐标）
    qreal dpr = 1.0;            // 缩放比例，如 150% 为 1.5
};

// 按下截图快捷键那一刻的整个桌面。之后的框选、标注都在这张"定格"的画面上进行，
// 屏幕上的东西再怎么变（视频在播、鼠标提示消失）也不影响截图结果
struct DesktopSnapshot {
    QImage image;                           // 所有显示器拼成的画面（Format_RGB32），(0,0) 对应 bounds 左上角
    QRect bounds;                           // 虚拟桌面范围（物理像素，副屏在主屏左/上方时坐标为负）
    std::vector<MonitorShot> monitors;
    std::vector<snip::WindowRect> windows;  // 自动识别用的窗口和控件，按 Z 序排好（见 snip::pick_window）
};

// 抓取整个桌面（GDI 截屏，带上分层窗口，如提示气泡、半透明窗口）。
// with_windows 为 true 时顺带记下各窗口和控件的位置。
// 失败（如正处在锁屏、UAC 这类安全桌面上）返回空
[[nodiscard]] std::optional<DesktopSnapshot> take_desktop_snapshot(bool with_windows);

// 抓取屏幕上一块矩形（物理像素，虚拟桌面坐标），Format_RGB32；失败返回空图。
// 长截图每隔几十毫秒抓一次选区就是用它
[[nodiscard]] QImage grab_screen_rect(const QRect& physical);

// 高频区域抓屏器：复用兼容 DC 与 DIBSection，长截图每秒 30 帧抓取时免去反复申请/释放 GDI 位图开销
class ScreenRegionGrabber {
public:
    explicit ScreenRegionGrabber(const QRect& physical);
    ~ScreenRegionGrabber();

    ScreenRegionGrabber(const ScreenRegionGrabber&) = delete;
    ScreenRegionGrabber& operator=(const ScreenRegionGrabber&) = delete;

    // 抓取当前选区原始 32 位像素（Format_RGB32 布局，每行宽度 == region.width()）
    [[nodiscard]] bool grab(std::vector<std::uint32_t>& out);

private:
    QRect region_;
    void* screen_dc_ = nullptr;
    void* memory_dc_ = nullptr;
    void* bitmap_ = nullptr;
    void* old_object_ = nullptr;
    void* bits_ = nullptr;
};

// 当前前台窗口看得见的范围（不含 Win10/11 窗口四周看不见的拖拽边框和阴影），物理像素。
// 桌面本身、没有前台窗口时返回空。"截取当前窗口"快捷键用
[[nodiscard]] std::optional<QRect> foreground_window_rect();

// ---- 物理像素和 Qt 逻辑坐标的换算 ----
// Qt 6 的高 DPI 坐标规则：每块屏幕左上角的逻辑坐标等于物理坐标，屏幕内部再按这块屏幕的缩放比例缩小。
// 所以混合缩放的多屏（如 100% + 150%）只能逐屏换算，不能整体乘一个比例。

// 包含该物理坐标的屏幕；不在任何屏幕上（如两块错开的屏幕之间的空隙）时取最近的一块
[[nodiscard]] QScreen* screen_at_physical(QPoint physical);
// 屏幕的物理像素范围（虚拟桌面坐标）
[[nodiscard]] QRect physical_geometry(QScreen* screen);
// 物理坐标 -> 该屏幕上的 Qt 逻辑坐标
[[nodiscard]] QPointF physical_to_logical(QPoint physical, QScreen* screen);
// 当前鼠标位置（物理像素）
[[nodiscard]] QPoint cursor_physical_pos();
// 把鼠标移到某个物理坐标（截图时用方向键逐像素微调位置）
void set_cursor_physical_pos(QPoint physical);

// snip:: 的纯几何类型和 Qt 类型互转（截图逻辑用 Qt 类型，几何计算用 core 里的函数）
[[nodiscard]] inline snip::Rect to_snip(const QRect& r) { return {r.x(), r.y(), r.width(), r.height()}; }
[[nodiscard]] inline snip::Point to_snip(const QPoint& p) { return {p.x(), p.y()}; }
[[nodiscard]] inline QRect to_qrect(const snip::Rect& r) { return {r.x, r.y, r.width, r.height}; }
[[nodiscard]] inline QPoint to_qpoint(const snip::Point& p) { return {p.x, p.y}; }

}  // namespace mp::ui
