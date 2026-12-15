#include "capture_guard.h"

#if defined(_WIN32)
#include <windows.h>
#elif defined(__APPLE__)
#include "mac_window_util.h"
#endif

#include <QWidget>

#include "core/log.h"

namespace mp::ui {

#if defined(_WIN32)
namespace {

// Windows 10 2004（SDK 10.0.19041）起才有的值：窗口在截图、录屏里完全不出现。老 SDK 的头文件里没有，自己补上
#ifndef WDA_EXCLUDEFROMCAPTURE
constexpr DWORD WDA_EXCLUDEFROMCAPTURE = 0x00000011;
#endif

}  // namespace

bool set_capture_protection(QWidget& window, bool on) {
    const auto hwnd = reinterpret_cast<HWND>(window.winId());
    if (!on) {
        return SetWindowDisplayAffinity(hwnd, WDA_NONE) != 0;
    }
    if (SetWindowDisplayAffinity(hwnd, WDA_EXCLUDEFROMCAPTURE) != 0) {
        return true;
    }
    // 2004 之前的 Windows 不认 WDA_EXCLUDEFROMCAPTURE：退一步用 WDA_MONITOR，截出来的这块是黑的
    if (SetWindowDisplayAffinity(hwnd, WDA_MONITOR) != 0) {
        return true;
    }
    log_warn("打不开截图、录屏保护（错误码 {}）", GetLastError());
    return false;
}
#elif defined(__APPLE__)
bool set_capture_protection(QWidget& window, bool on) { return mac_set_capture_protection(window, on); }
#else
bool set_capture_protection(QWidget& /*window*/, bool /*on*/) { return false; }
#endif

}  // namespace mp::ui
