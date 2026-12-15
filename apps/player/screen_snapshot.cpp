#include "screen_snapshot.h"

#include <windows.h>
#include <dwmapi.h>

#include <QGuiApplication>
#include <QScreen>
#include <QString>

#include <algorithm>
#include <cstring>
#include <cwchar>
#include <iterator>
#include <limits>

#include "core/log.h"

namespace mp::ui {

namespace {

constexpr int kMinWindowSize = 4;            // 比这还小的窗口/控件点不中，也没有截图价值
constexpr int kMaxChildrenPerWindow = 2000;  // 个别老程序有上万个子控件，限个数免得截图前卡一下

struct MonitorEntry {
    QString device;  // 如 "\\.\DISPLAY1"，和 QScreen::name() 一致
    QRect rect;      // 物理像素
};

BOOL CALLBACK collect_monitor(HMONITOR monitor, HDC /*dc*/, LPRECT /*rect*/, LPARAM data) {
    MONITORINFOEXW info{};
    info.cbSize = sizeof(info);
    if (GetMonitorInfoW(monitor, &info) != 0) {
        const RECT& r = info.rcMonitor;
        reinterpret_cast<std::vector<MonitorEntry>*>(data)->push_back(
            {QString::fromWCharArray(info.szDevice), QRect(r.left, r.top, r.right - r.left, r.bottom - r.top)});
    }
    return TRUE;
}

// Qt 6 默认是"每显示器 DPI 感知 v2"，这里拿到的都是物理像素
std::vector<MonitorEntry> enumerate_monitors() {
    std::vector<MonitorEntry> monitors;
    EnumDisplayMonitors(nullptr, nullptr, &collect_monitor, reinterpret_cast<LPARAM>(&monitors));
    return monitors;
}

QScreen* qscreen_for(const MonitorEntry& monitor) {
    const QList<QScreen*> screens = QGuiApplication::screens();
    for (QScreen* screen : screens) {
        if (screen->name() == monitor.device) {
            return screen;
        }
    }
    // 名字对不上（理论上不会）：Qt 6 里屏幕左上角的逻辑坐标就是物理坐标，按位置找
    for (QScreen* screen : screens) {
        if (screen->geometry().topLeft() == monitor.rect.topLeft()) {
            return screen;
        }
    }
    return nullptr;
}

// ---------------------------------------------------------------------------
// 窗口枚举
// ---------------------------------------------------------------------------

struct TopLevelContext {
    QRect bounds;
    std::vector<snip::WindowRect>* windows;
};

struct ChildContext {
    HWND top;
    QRect top_rect;
    std::vector<snip::WindowRect>* windows;
    int count = 0;
};

bool is_cloaked(HWND hwnd) {
    // 被"隐藏"的窗口：其它虚拟桌面上的窗口、挂起的 UWP 应用、系统的输入法面板等，
    // IsWindowVisible 说它可见，实际屏幕上看不到
    DWORD cloaked = 0;
    return SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked != 0;
}

QRect top_level_rect(HWND hwnd) {
    RECT r{};
    // Win10/11 的窗口四周有一圈看不见的拖拽边框（约 7 像素）和阴影，GetWindowRect 会把它算进去；
    // DWM 的"扩展边框"才是眼睛看到的窗口范围
    if (FAILED(DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &r, sizeof(r)))) {
        GetWindowRect(hwnd, &r);
    }
    return {r.left, r.top, r.right - r.left, r.bottom - r.top};
}

bool too_small(const QRect& rect) { return rect.width() < kMinWindowSize || rect.height() < kMinWindowSize; }

BOOL CALLBACK collect_child(HWND child, LPARAM data) {
    auto* context = reinterpret_cast<ChildContext*>(data);
    if (context->count >= kMaxChildrenPerWindow) {
        return FALSE;
    }
    if (IsWindowVisible(child) == 0) {  // 会连带检查父窗口是否可见
        return TRUE;
    }
    RECT r{};
    GetWindowRect(child, &r);
    const QRect rect = QRect(r.left, r.top, r.right - r.left, r.bottom - r.top).intersected(context->top_rect);
    if (too_small(rect)) {
        return TRUE;
    }
    // 往上数到顶层窗口有几层：子窗口 1、孙窗口 2……
    int level = 0;
    for (HWND parent = child; parent != nullptr && parent != context->top; parent = GetAncestor(parent, GA_PARENT)) {
        ++level;
    }
    context->windows->push_back({to_snip(rect), level, reinterpret_cast<std::uint64_t>(child)});
    ++context->count;
    return TRUE;
}

BOOL CALLBACK collect_top_level(HWND hwnd, LPARAM data) {
    auto* context = reinterpret_cast<TopLevelContext*>(data);
    if (IsWindowVisible(hwnd) == 0 || IsIconic(hwnd) != 0 || is_cloaked(hwnd)) {
        return TRUE;
    }
    const LONG_PTR ex_style = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    // 鼠标穿透的悬浮层（显卡驱动的帧率显示、录屏软件的提示框等）：用户看不出它是个"窗口"，
    // 而且常常铺满全屏，不跳过的话下面的窗口全都识别不到
    if ((ex_style & WS_EX_TRANSPARENT) != 0) {
        return TRUE;
    }
    if ((ex_style & WS_EX_LAYERED) != 0) {
        BYTE alpha = 255;
        DWORD flags = 0;
        if (GetLayeredWindowAttributes(hwnd, nullptr, &alpha, &flags) != 0 && (flags & LWA_ALPHA) != 0 && alpha == 0) {
            return TRUE;  // 完全透明的分层窗口
        }
    }
    wchar_t class_name[64] = {};
    GetClassNameW(hwnd, class_name, static_cast<int>(std::size(class_name)));
    // 桌面本身（图标层）不算窗口：鼠标落在桌面上时改为选中整块显示器
    if (std::wcscmp(class_name, L"Progman") == 0 || std::wcscmp(class_name, L"WorkerW") == 0) {
        return TRUE;
    }
    const QRect rect = top_level_rect(hwnd).intersected(context->bounds);
    if (too_small(rect)) {
        return TRUE;
    }
    context->windows->push_back({to_snip(rect), 0, reinterpret_cast<std::uint64_t>(hwnd)});
    ChildContext children{hwnd, rect, context->windows};
    EnumChildWindows(hwnd, &collect_child, reinterpret_cast<LPARAM>(&children));
    return TRUE;
}

}  // namespace

// ---------------------------------------------------------------------------
// 截屏
// ---------------------------------------------------------------------------

QImage grab_screen_rect(const QRect& bounds) {
    const HDC screen_dc = GetDC(nullptr);
    if (screen_dc == nullptr) {
        return {};
    }
    const HDC memory_dc = CreateCompatibleDC(screen_dc);
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = bounds.width();
    info.bmiHeader.biHeight = -bounds.height();  // 负数表示自上而下存放，和 QImage 一致
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    const HBITMAP bitmap = CreateDIBSection(screen_dc, &info, DIB_RGB_COLORS, &bits, nullptr, 0);

    QImage image;
    if (memory_dc != nullptr && bitmap != nullptr) {
        const HGDIOBJ old = SelectObject(memory_dc, bitmap);
        // CAPTUREBLT：把分层窗口（半透明窗口、提示气泡、部分右键菜单）也截进来
        const BOOL copied = BitBlt(memory_dc, 0, 0, bounds.width(), bounds.height(), screen_dc, bounds.x(),
                                   bounds.y(), SRCCOPY | CAPTUREBLT);
        GdiFlush();
        if (copied != 0) {
            image = QImage(bounds.width(), bounds.height(), QImage::Format_RGB32);
            if (!image.isNull()) {
                // GDI 不写 alpha（全是 0），而 Format_RGB32 要求最高字节是 0xFF，拷贝时顺手补上
                const auto* source = static_cast<const quint32*>(bits);
                for (int y = 0; y < bounds.height(); ++y) {
                    auto* line = reinterpret_cast<quint32*>(image.scanLine(y));
                    const quint32* row = source + static_cast<qsizetype>(y) * bounds.width();
                    for (int x = 0; x < bounds.width(); ++x) {
                        line[x] = row[x] | 0xFF000000u;
                    }
                }
            }
        } else {
            log_warn("截屏失败（错误码 {}），可能正处在锁屏或 UAC 等安全桌面", GetLastError());
        }
        SelectObject(memory_dc, old);
    }
    if (bitmap != nullptr) {
        DeleteObject(bitmap);
    }
    if (memory_dc != nullptr) {
        DeleteDC(memory_dc);
    }
    ReleaseDC(nullptr, screen_dc);
    return image;
}

ScreenRegionGrabber::ScreenRegionGrabber(const QRect& physical) : region_(physical) {
    if (region_.width() <= 0 || region_.height() <= 0) {
        return;
    }
    const HDC screen_dc = GetDC(nullptr);
    if (screen_dc == nullptr) {
        return;
    }
    const HDC memory_dc = CreateCompatibleDC(screen_dc);
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = region_.width();
    info.bmiHeader.biHeight = -region_.height();  // 自上而下
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    const HBITMAP bitmap = CreateDIBSection(screen_dc, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (memory_dc != nullptr && bitmap != nullptr && bits != nullptr) {
        screen_dc_ = screen_dc;
        memory_dc_ = memory_dc;
        bitmap_ = bitmap;
        bits_ = bits;
        old_object_ = SelectObject(memory_dc, bitmap);
    } else {
        if (bitmap != nullptr) {
            DeleteObject(bitmap);
        }
        if (memory_dc != nullptr) {
            DeleteDC(memory_dc);
        }
        ReleaseDC(nullptr, screen_dc);
    }
}

ScreenRegionGrabber::~ScreenRegionGrabber() {
    if (memory_dc_ != nullptr && old_object_ != nullptr) {
        SelectObject(static_cast<HDC>(memory_dc_), static_cast<HGDIOBJ>(old_object_));
    }
    if (bitmap_ != nullptr) {
        DeleteObject(static_cast<HBITMAP>(bitmap_));
    }
    if (memory_dc_ != nullptr) {
        DeleteDC(static_cast<HDC>(memory_dc_));
    }
    if (screen_dc_ != nullptr) {
        ReleaseDC(nullptr, static_cast<HDC>(screen_dc_));
    }
}

bool ScreenRegionGrabber::grab(std::vector<std::uint32_t>& out) {
    if (memory_dc_ == nullptr || screen_dc_ == nullptr || bits_ == nullptr) {
        return false;
    }
    const BOOL copied = BitBlt(static_cast<HDC>(memory_dc_), 0, 0, region_.width(), region_.height(),
                               static_cast<HDC>(screen_dc_), region_.x(), region_.y(), SRCCOPY | CAPTUREBLT);
    GdiFlush();
    if (copied == 0) {
        return false;
    }
    const std::size_t count = static_cast<std::size_t>(region_.width()) * static_cast<std::size_t>(region_.height());
    out.resize(count);
    const auto* src = static_cast<const std::uint32_t*>(bits_);
    for (std::size_t i = 0; i < count; ++i) {
        out[i] = src[i] | 0xFF000000u;
    }
    return true;
}

std::optional<QRect> foreground_window_rect() {
    const HWND hwnd = GetForegroundWindow();
    // 看不见的窗口不算"当前窗口"：从托盘菜单触发时，前台常常是 Qt 弹菜单用的隐藏窗口
    if (hwnd == nullptr || IsIconic(hwnd) != 0 || IsWindowVisible(hwnd) == 0) {
        return std::nullopt;
    }
    wchar_t class_name[64] = {};
    GetClassNameW(hwnd, class_name, static_cast<int>(std::size(class_name)));
    // 焦点在桌面上（点了一下桌面）时没有"当前窗口"
    if (std::wcscmp(class_name, L"Progman") == 0 || std::wcscmp(class_name, L"WorkerW") == 0) {
        return std::nullopt;
    }
    const QRect rect = top_level_rect(hwnd).intersected(
        QRect(GetSystemMetrics(SM_XVIRTUALSCREEN), GetSystemMetrics(SM_YVIRTUALSCREEN),
              GetSystemMetrics(SM_CXVIRTUALSCREEN), GetSystemMetrics(SM_CYVIRTUALSCREEN)));
    if (too_small(rect)) {
        return std::nullopt;
    }
    return rect;
}

std::optional<DesktopSnapshot> take_desktop_snapshot(bool with_windows) {
    DesktopSnapshot snapshot;
    snapshot.bounds = QRect(GetSystemMetrics(SM_XVIRTUALSCREEN), GetSystemMetrics(SM_YVIRTUALSCREEN),
                            GetSystemMetrics(SM_CXVIRTUALSCREEN), GetSystemMetrics(SM_CYVIRTUALSCREEN));
    if (snapshot.bounds.isEmpty()) {
        return std::nullopt;
    }
    // 先截图：画面要尽量是按下快捷键那一刻的样子，枚举窗口慢一点无所谓
    snapshot.image = grab_screen_rect(snapshot.bounds);
    if (snapshot.image.isNull()) {
        return std::nullopt;
    }
    for (const MonitorEntry& monitor : enumerate_monitors()) {
        QScreen* screen = qscreen_for(monitor);
        if (screen == nullptr) {
            log_warn("显示器 {} 找不到对应的 Qt 屏幕，截图时跳过它", monitor.device.toStdString());
            continue;
        }
        snapshot.monitors.push_back({screen, monitor.rect, screen->devicePixelRatio()});
    }
    if (snapshot.monitors.empty()) {
        return std::nullopt;
    }
    if (with_windows) {
        TopLevelContext context{snapshot.bounds, &snapshot.windows};
        EnumWindows(&collect_top_level, reinterpret_cast<LPARAM>(&context));
    }
    log_debug("截图：桌面 {}x{}{:+}{:+}，{} 块显示器，{} 个窗口/控件", snapshot.bounds.width(),
              snapshot.bounds.height(), snapshot.bounds.x(), snapshot.bounds.y(), snapshot.monitors.size(),
              snapshot.windows.size());
    return snapshot;
}

QScreen* screen_at_physical(QPoint physical) {
    QScreen* nearest = QGuiApplication::primaryScreen();
    qint64 best = std::numeric_limits<qint64>::max();
    for (QScreen* screen : QGuiApplication::screens()) {
        const QRect rect = physical_geometry(screen);
        if (rect.contains(physical)) {
            return screen;
        }
        // 到矩形的距离（平方），点在两块错开的屏幕之间的空隙里时用
        const qint64 dx = std::max({rect.left() - physical.x(), 0, physical.x() - rect.right()});
        const qint64 dy = std::max({rect.top() - physical.y(), 0, physical.y() - rect.bottom()});
        if (dx * dx + dy * dy < best) {
            best = dx * dx + dy * dy;
            nearest = screen;
        }
    }
    return nearest;
}

QRect physical_geometry(QScreen* screen) {
    if (screen == nullptr) {
        return {};
    }
    for (const MonitorEntry& monitor : enumerate_monitors()) {
        if (monitor.device == screen->name()) {
            return monitor.rect;
        }
    }
    // 退而求其次：左上角就是物理坐标，大小按缩放比例放大（小数缩放时可能差一个像素）
    const QRect logical = screen->geometry();
    return {logical.topLeft(), (QSizeF(logical.size()) * screen->devicePixelRatio()).toSize()};
}

QPointF physical_to_logical(QPoint physical, QScreen* screen) {
    if (screen == nullptr) {
        return physical;
    }
    const QPoint origin = physical_geometry(screen).topLeft();
    return QPointF(screen->geometry().topLeft()) + QPointF(physical - origin) / screen->devicePixelRatio();
}

QPoint cursor_physical_pos() {
    POINT point{};
    GetCursorPos(&point);
    return {point.x, point.y};
}

void set_cursor_physical_pos(QPoint physical) { SetCursorPos(physical.x(), physical.y()); }

}  // namespace mp::ui
