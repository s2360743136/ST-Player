#pragma once

// 截图用到的几何计算：选区拖动/缩放、把手判定、放大镜和工具栏的摆放、鼠标下窗口的识别。
// 都是纯计算，不依赖界面库，方便单元测试。
//
// 坐标约定：物理像素、相对整个虚拟桌面（多块显示器拼成的大画布，主屏左上角是原点，
// 左边或上边的副屏坐标为负）。矩形的 right()/bottom() 是开区间边界（x + width），和 Win32 的 RECT 一致。

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

namespace mp::snip {

struct Point {
    int x = 0;
    int y = 0;

    friend bool operator==(const Point&, const Point&) = default;
};

struct Size {
    int width = 0;
    int height = 0;

    friend bool operator==(const Size&, const Size&) = default;
};

struct Rect {
    int x = 0;
    int y = 0;
    int width = 0;
    int height = 0;

    [[nodiscard]] int right() const noexcept { return x + width; }
    [[nodiscard]] int bottom() const noexcept { return y + height; }
    [[nodiscard]] bool empty() const noexcept { return width <= 0 || height <= 0; }
    [[nodiscard]] bool contains(Point p) const noexcept {
        return p.x >= x && p.x < right() && p.y >= y && p.y < bottom();
    }
    // 面积用 64 位：两块 8K 屏拼起来的虚拟桌面面积会超过 int 范围
    [[nodiscard]] long long area() const noexcept { return empty() ? 0 : 1LL * width * height; }

    friend bool operator==(const Rect&, const Rect&) = default;
};

// 两个对角点围成的矩形，不分先后。例：(10,10) 和 (4,20) -> x=4, y=10, 宽 6, 高 10
[[nodiscard]] Rect rect_from_points(Point a, Point b);

// 交集；不相交时返回空矩形（宽高为 0）
[[nodiscard]] Rect intersect(const Rect& a, const Rect& b);

// 把点限制在矩形内（最右、最下只能到最后一个像素，即 right()-1、bottom()-1）
[[nodiscard]] Point clamp_point(Point p, const Rect& bounds);

// 选区上的拖动把手：四条边、四个角，以及在选区内部拖动（移动）
enum class Handle { None, Move, Left, Top, Right, Bottom, TopLeft, TopRight, BottomLeft, BottomRight };

// 鼠标在选区的哪个把手上。grip 是把手的判定半径（物理像素）。
// 选区很小时把手会自动缩小，免得四周的把手连成一片、选区里再也点不到"移动"
[[nodiscard]] Handle hit_test(const Rect& selection, Point p, int grip);

// 拖动把手后的新选区。start 是按下鼠标时的选区，delta 是鼠标从按下到现在的总位移。
// 结果限制在 bounds（虚拟桌面）内。缩放时拖过了对边会自动翻转，
// 例：把左边拖到右边以外，选区就翻到原来右边的右侧。每次都从 start 重新算，所以来回拖不会累积误差
[[nodiscard]] Rect drag_handle(const Rect& start, Handle handle, Point delta, const Rect& bounds);

// 跟随鼠标的小框（放大镜）：默认放在鼠标右下方 offset 处，右边放不下翻到左边、下边放不下翻到上边，
// 最后再夹回屏幕内。返回小框左上角
[[nodiscard]] Point place_near_cursor(Point cursor, Size box, const Rect& screen, int offset);

// 工具栏位置：优先放在选区下方、和选区右边对齐；下方放不下就放上方；
// 上下都放不下（选区几乎占满屏幕）就放进选区内部的右下角。返回工具栏左上角
[[nodiscard]] Point place_toolbar(const Rect& selection, Size toolbar, const Rect& screen, int gap);

// 自动识别窗口用：一个窗口（或控件）的范围
struct WindowRect {
    Rect rect;
    int level = 0;            // 0 = 顶层窗口，1 = 它的子窗口，2 = 孙窗口……
    std::uint64_t handle = 0;  // 系统的窗口句柄（不透明的数值，这里不解释）；进一步识别网页里的控件时要用
};

// 鼠标下面是哪个窗口。windows 按 Z 序排好（最上面的在前），每个顶层窗口后面紧跟它的子孙窗口。
// 先找最上面一个包含该点的顶层窗口，再在它的子孙里挑包含该点、面积最小的（最具体的控件）；
// 子窗口超出顶层窗口的部分实际看不见，会被裁掉。没有任何窗口包含该点时返回空
[[nodiscard]] std::optional<Rect> pick_window(std::span<const WindowRect> windows, Point p);

// 最上面一个包含该点的顶层窗口在 windows 里的下标；没有时返回空
[[nodiscard]] std::optional<std::size_t> top_level_at(std::span<const WindowRect> windows, Point p);

}  // namespace mp::snip
