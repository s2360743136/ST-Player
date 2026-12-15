#include "core/snip_geometry.h"

#include <algorithm>
#include <cstdlib>

namespace mp::snip {

namespace {

// 夹到 [low, high]；high < low（框比屏幕还大）时贴着 low，保证左上角可见
int clamp_low_first(int value, int low, int high) { return std::max(low, std::min(value, high)); }

bool near(int value, int target, int grip) { return std::abs(value - target) <= grip; }

}  // namespace

Rect rect_from_points(Point a, Point b) {
    const int left = std::min(a.x, b.x);
    const int top = std::min(a.y, b.y);
    return {left, top, std::max(a.x, b.x) - left, std::max(a.y, b.y) - top};
}

Rect intersect(const Rect& a, const Rect& b) {
    const int left = std::max(a.x, b.x);
    const int top = std::max(a.y, b.y);
    const int right = std::min(a.right(), b.right());
    const int bottom = std::min(a.bottom(), b.bottom());
    if (right <= left || bottom <= top) {
        return {};
    }
    return {left, top, right - left, bottom - top};
}

Point clamp_point(Point p, const Rect& bounds) {
    return {std::clamp(p.x, bounds.x, std::max(bounds.x, bounds.right() - 1)),
            std::clamp(p.y, bounds.y, std::max(bounds.y, bounds.bottom() - 1))};
}

Handle hit_test(const Rect& selection, Point p, int grip) {
    if (selection.empty()) {
        return Handle::None;
    }
    // 把手半径不超过短边的四分之一：选区 12 像素宽时只有 3 像素算边，中间仍然能拖动
    grip = std::max(1, std::min(grip, std::min(selection.width, selection.height) / 4));
    const bool at_left = near(p.x, selection.x, grip);
    const bool at_right = near(p.x, selection.right(), grip);
    const bool at_top = near(p.y, selection.y, grip);
    const bool at_bottom = near(p.y, selection.bottom(), grip);
    // 边的判定范围沿边方向也放宽 grip，鼠标稍微出界一点照样能抓到
    const bool within_x = p.x >= selection.x - grip && p.x <= selection.right() + grip;
    const bool within_y = p.y >= selection.y - grip && p.y <= selection.bottom() + grip;

    // 先判角（角同时满足两条边），再判边，最后是内部
    if (at_left && at_top) {
        return Handle::TopLeft;
    }
    if (at_right && at_top) {
        return Handle::TopRight;
    }
    if (at_left && at_bottom) {
        return Handle::BottomLeft;
    }
    if (at_right && at_bottom) {
        return Handle::BottomRight;
    }
    if (at_left && within_y) {
        return Handle::Left;
    }
    if (at_right && within_y) {
        return Handle::Right;
    }
    if (at_top && within_x) {
        return Handle::Top;
    }
    if (at_bottom && within_x) {
        return Handle::Bottom;
    }
    return selection.contains(p) ? Handle::Move : Handle::None;
}

Rect drag_handle(const Rect& start, Handle handle, Point delta, const Rect& bounds) {
    if (handle == Handle::None) {
        return start;
    }
    if (handle == Handle::Move) {
        // 整体平移：大小不变，挪到边上就停住（不会被挤小）
        const int x = clamp_low_first(start.x + delta.x, bounds.x, bounds.right() - start.width);
        const int y = clamp_low_first(start.y + delta.y, bounds.y, bounds.bottom() - start.height);
        return {x, y, start.width, start.height};
    }

    int left = start.x;
    int top = start.y;
    int right = start.right();
    int bottom = start.bottom();
    if (handle == Handle::Left || handle == Handle::TopLeft || handle == Handle::BottomLeft) {
        left += delta.x;
    }
    if (handle == Handle::Right || handle == Handle::TopRight || handle == Handle::BottomRight) {
        right += delta.x;
    }
    if (handle == Handle::Top || handle == Handle::TopLeft || handle == Handle::TopRight) {
        top += delta.y;
    }
    if (handle == Handle::Bottom || handle == Handle::BottomLeft || handle == Handle::BottomRight) {
        bottom += delta.y;
    }
    // 边先各自夹到桌面范围内，再由 rect_from_points 处理"拖过对边"的翻转
    left = std::clamp(left, bounds.x, bounds.right());
    right = std::clamp(right, bounds.x, bounds.right());
    top = std::clamp(top, bounds.y, bounds.bottom());
    bottom = std::clamp(bottom, bounds.y, bounds.bottom());
    return rect_from_points({left, top}, {right, bottom});
}

Point place_near_cursor(Point cursor, Size box, const Rect& screen, int offset) {
    int x = cursor.x + offset;
    if (x + box.width > screen.right()) {
        x = cursor.x - offset - box.width;
    }
    int y = cursor.y + offset;
    if (y + box.height > screen.bottom()) {
        y = cursor.y - offset - box.height;
    }
    return {clamp_low_first(x, screen.x, screen.right() - box.width),
            clamp_low_first(y, screen.y, screen.bottom() - box.height)};
}

Point place_toolbar(const Rect& selection, Size toolbar, const Rect& screen, int gap) {
    const int x = selection.right() - toolbar.width;
    int y = selection.bottom() + gap;
    if (y + toolbar.height > screen.bottom()) {
        y = selection.y - gap - toolbar.height;
        if (y < screen.y) {
            y = selection.bottom() - gap - toolbar.height;
        }
    }
    return {clamp_low_first(x, screen.x, screen.right() - toolbar.width),
            clamp_low_first(y, screen.y, screen.bottom() - toolbar.height)};
}

std::optional<std::size_t> top_level_at(std::span<const WindowRect> windows, Point p) {
    for (std::size_t i = 0; i < windows.size(); ++i) {
        if (windows[i].level == 0 && windows[i].rect.contains(p)) {
            return i;
        }
    }
    return std::nullopt;
}

std::optional<Rect> pick_window(std::span<const WindowRect> windows, Point p) {
    const std::optional<std::size_t> found = top_level_at(windows, p);
    if (!found) {
        return std::nullopt;
    }
    // 找到最上面的顶层窗口，再看它的子孙（紧跟在后面、level > 0 的那些）
    const Rect top = windows[*found].rect;
    Rect best = top;
    for (std::size_t j = *found + 1; j < windows.size() && windows[j].level > 0; ++j) {
        const Rect visible = intersect(windows[j].rect, top);
        if (visible.contains(p) && visible.area() < best.area()) {
            best = visible;
        }
    }
    return best;
}

}  // namespace mp::snip
