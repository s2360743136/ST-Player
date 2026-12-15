#include "core/snip_geometry.h"

#include <gtest/gtest.h>

#include <vector>

namespace mp::snip {
namespace {

// 测试里统一用一块 1920x1080 的"虚拟桌面"
constexpr Rect kDesktop{0, 0, 1920, 1080};

TEST(SnipGeometryTest, RectFromPointsIgnoresOrder) {
    EXPECT_EQ(rect_from_points({10, 10}, {4, 20}), (Rect{4, 10, 6, 10}));
    EXPECT_EQ(rect_from_points({4, 20}, {10, 10}), (Rect{4, 10, 6, 10}));
    // 同一个点：宽高为 0，算空矩形
    EXPECT_TRUE(rect_from_points({5, 5}, {5, 5}).empty());
}

TEST(SnipGeometryTest, IntersectAndContains) {
    EXPECT_EQ(intersect({0, 0, 100, 100}, {50, 50, 100, 100}), (Rect{50, 50, 50, 50}));
    // 只是边挨着（右边界是开区间）不算相交
    EXPECT_TRUE(intersect({0, 0, 100, 100}, {100, 0, 10, 10}).empty());
    const Rect r{10, 10, 20, 20};
    EXPECT_TRUE(r.contains({10, 10}));
    EXPECT_TRUE(r.contains({29, 29}));   // 最后一个像素
    EXPECT_FALSE(r.contains({30, 29}));  // right() 本身在外面
}

TEST(SnipGeometryTest, AreaDoesNotOverflow) {
    // 50000 x 50000 = 25 亿，超过 int 的上限（约 21 亿），必须按 64 位算
    EXPECT_EQ((Rect{0, 0, 50000, 50000}).area(), 2'500'000'000LL);
    EXPECT_EQ((Rect{0, 0, -5, 10}).area(), 0);
}

TEST(SnipGeometryTest, ClampPointKeepsLastPixel) {
    EXPECT_EQ(clamp_point({5000, -3}, kDesktop), (Point{1919, 0}));
    // 负坐标的副屏（主屏左边的显示器）也要正确处理
    EXPECT_EQ(clamp_point({-3000, 500}, Rect{-2560, 0, 4480, 1440}), (Point{-2560, 500}));
}

TEST(SnipGeometryTest, HitTestFindsCornersEdgesAndInside) {
    const Rect sel{100, 100, 200, 100};  // 右边界 300，下边界 200
    constexpr int kGrip = 6;
    EXPECT_EQ(hit_test(sel, {100, 100}, kGrip), Handle::TopLeft);
    EXPECT_EQ(hit_test(sel, {304, 196}, kGrip), Handle::BottomRight);  // 稍微出界 4 像素也算
    EXPECT_EQ(hit_test(sel, {300, 100}, kGrip), Handle::TopRight);
    EXPECT_EQ(hit_test(sel, {100, 200}, kGrip), Handle::BottomLeft);
    EXPECT_EQ(hit_test(sel, {103, 150}, kGrip), Handle::Left);
    EXPECT_EQ(hit_test(sel, {200, 205}, kGrip), Handle::Bottom);
    EXPECT_EQ(hit_test(sel, {200, 150}, kGrip), Handle::Move);
    EXPECT_EQ(hit_test(sel, {400, 150}, kGrip), Handle::None);
    EXPECT_EQ(hit_test(Rect{}, {0, 0}, kGrip), Handle::None);
}

TEST(SnipGeometryTest, HitTestShrinksGripOnTinySelection) {
    // 12x12 的选区：把手半径缩到 12/4 = 3，正中间 (106,106) 离四边都是 6，应当判成移动
    const Rect tiny{100, 100, 12, 12};
    EXPECT_EQ(hit_test(tiny, {106, 106}, 10), Handle::Move);
    EXPECT_EQ(hit_test(tiny, {101, 106}, 10), Handle::Left);
}

TEST(SnipGeometryTest, MoveKeepsSizeAndStopsAtEdges) {
    const Rect start{100, 100, 200, 100};
    EXPECT_EQ(drag_handle(start, Handle::Move, {50, -30}, kDesktop), (Rect{150, 70, 200, 100}));
    // 往左上拖过头：停在桌面左上角，大小不变
    EXPECT_EQ(drag_handle(start, Handle::Move, {-500, -500}, kDesktop), (Rect{0, 0, 200, 100}));
    // 往右下拖过头：右下角贴住 1920x1080
    EXPECT_EQ(drag_handle(start, Handle::Move, {5000, 5000}, kDesktop), (Rect{1720, 980, 200, 100}));
}

TEST(SnipGeometryTest, ResizeEdgesAndCorners) {
    const Rect start{100, 100, 200, 100};
    EXPECT_EQ(drag_handle(start, Handle::Right, {40, 999}, kDesktop), (Rect{100, 100, 240, 100}));  // 只动右边
    EXPECT_EQ(drag_handle(start, Handle::TopLeft, {-10, -20}, kDesktop), (Rect{90, 80, 210, 120}));
    EXPECT_EQ(drag_handle(start, Handle::Bottom, {0, 5000}, kDesktop), (Rect{100, 100, 200, 980}));  // 夹到桌面底边
}

TEST(SnipGeometryTest, ResizeFlipsWhenDraggedPastOppositeEdge) {
    const Rect start{100, 100, 200, 100};
    // 左边 100 往右拖 250 到 350，越过右边 300：新选区是 300~350
    EXPECT_EQ(drag_handle(start, Handle::Left, {250, 0}, kDesktop), (Rect{300, 100, 50, 100}));
    // 右下角拖到左上角外面：选区翻到左上方
    EXPECT_EQ(drag_handle(start, Handle::BottomRight, {-250, -150}, kDesktop), (Rect{50, 50, 50, 50}));
}

TEST(SnipGeometryTest, MagnifierFlipsNearScreenEdges) {
    const Size box{130, 150};
    // 屏幕中间：放在右下方 20 像素处
    EXPECT_EQ(place_near_cursor({500, 500}, box, kDesktop, 20), (Point{520, 520}));
    // 靠近右下角：翻到左上方（1900-20-130=1750，1060-20-150=890）
    EXPECT_EQ(place_near_cursor({1900, 1060}, box, kDesktop, 20), (Point{1750, 890}));
    // 副屏在主屏左边、坐标为负时同样适用
    const Rect left_screen{-1920, 0, 1920, 1080};
    EXPECT_EQ(place_near_cursor({-10, 10}, box, left_screen, 20), (Point{-160, 30}));
}

TEST(SnipGeometryTest, ToolbarGoesBelowThenAboveThenInside) {
    const Size bar{400, 40};
    // 下方有空：选区下方 8 像素，右对齐（300-400 = -100，夹到 0）
    EXPECT_EQ(place_toolbar({100, 100, 200, 100}, bar, kDesktop, 8), (Point{0, 208}));
    // 选区贴着屏幕底部：放到上方
    EXPECT_EQ(place_toolbar({800, 900, 400, 180}, bar, kDesktop, 8), (Point{800, 852}));
    // 选区占满整个屏幕：放进选区内部右下角
    EXPECT_EQ(place_toolbar(kDesktop, bar, kDesktop, 8), (Point{1520, 1032}));
}

TEST(SnipGeometryTest, PickWindowPrefersTopmostThenSmallestChild) {
    const std::vector<WindowRect> windows = {
        {{0, 0, 300, 300}, 0},       // 最上面的窗口 A
        {{10, 10, 100, 50}, 1},      // A 的工具栏
        {{20, 20, 30, 20}, 2},       // 工具栏上的按钮
        {{200, 200, 400, 400}, 1},   // A 的子窗口，有一半伸出了 A 的范围
        {{0, 0, 1920, 1080}, 0},     // 下面的大窗口 B
    };
    EXPECT_EQ(pick_window(windows, {25, 25}), (Rect{20, 20, 30, 20}));      // 最具体的按钮
    EXPECT_EQ(pick_window(windows, {60, 15}), (Rect{10, 10, 100, 50}));     // 工具栏
    EXPECT_EQ(pick_window(windows, {250, 250}), (Rect{200, 200, 100, 100}));  // 子窗口被裁到 A 里面
    EXPECT_EQ(pick_window(windows, {150, 280}), (Rect{0, 0, 300, 300}));    // A 本身
    EXPECT_EQ(pick_window(windows, {1000, 800}), (Rect{0, 0, 1920, 1080}));  // A 外面落到 B
    EXPECT_FALSE(pick_window(windows, {3000, 3000}));
}

TEST(SnipGeometryTest, TopLevelAtSkipsChildrenAndReturnsIndex) {
    // handle 是窗口句柄：识别网页控件时要知道鼠标下是哪个顶层窗口
    const std::vector<WindowRect> windows = {
        {{0, 0, 300, 300}, 0, 11},     // 下标 0：窗口 A
        {{10, 10, 100, 50}, 1, 12},    // 下标 1：A 的子窗口，不算顶层
        {{0, 0, 1920, 1080}, 0, 13},   // 下标 2：窗口 B
    };
    EXPECT_EQ(top_level_at(windows, {20, 20}), 0u);   // 落在子窗口上，返回的仍是它的顶层窗口 A
    EXPECT_EQ(top_level_at(windows, {500, 500}), 2u);
    EXPECT_FALSE(top_level_at(windows, {-5, -5}));
}

}  // namespace
}  // namespace mp::snip
