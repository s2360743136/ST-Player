#pragma once

#include <QString>

#include <functional>

class QWidget;

namespace mp::ui {

#if defined(__APPLE__)

// macOS 原生窗口与系统能力桥接（实现在 mac_window_util.mm，避免在纯 C++ 文件中引入 Objective-C++ 头文件）

// 设置窗口截图/录屏保护（NSWindowSharingNone / NSWindowSharingReadOnly）
bool mac_set_capture_protection(QWidget& window, bool on);

// 设置窗口置顶级别（NSFloatingWindowLevel / NSNormalWindowLevel），不触发 Qt 窗口重建闪烁
void mac_set_window_topmost(QWidget& window, bool topmost);

// 将截图遮罩/选区框提升到菜单栏与全屏空间之上（NSScreenSaverWindowLevel）
void mac_elevate_overlay_window(QWidget& window);

// 设置窗口是否鼠标穿透（ignoresMouseEvents）
void mac_set_window_click_through(QWidget& window, bool click_through);

// 注入一次垂直滚轮事件（delta_120 按 Windows WHEEL_DELTA=120 为一格约定：正数向上滚、负数向下滚）
void mac_inject_scroll_wheel(int delta_120);

// 读取本机硬件平台 UUID（IOPlatformUUID），用于派生本机绑定密钥
QString mac_platform_uuid();

// 检查是否已授予系统「屏幕录制」权限；request_if_needed 为 true 时向系统发起一次授权提示
bool mac_screen_capture_permission(bool request_if_needed);

// macOS 系统权限实时检测快照
struct MacPermissionState {
    bool accessibility = false;     // 辅助功能（必需：跨屏键鼠互通、远程控屏、截图控件探测）
    bool screen_recording = false;  // 屏幕与系统音频录制（必需：截图、长截图、录屏、共享屏幕）
    // 麦克风（可选：录屏/录音采集麦克风）：0 = 未请求, 1 = 已拒绝/受限, 2 = 已授权
    int microphone_status = 0;
};

// 实时查询本进程当前生效的各项 macOS 系统权限
MacPermissionState mac_query_permissions();

// 触发系统官方授权弹窗（仅调用 Apple 公开 API，用于将应用加入系统列表或发起一次确认）
void mac_request_accessibility_prompt();
void mac_request_screen_recording_prompt();
void mac_request_microphone_prompt(std::function<void(bool)> on_finished);

// 直接跳转至「系统设置 → 隐私与安全性」指定子页面（如 Accessibility / ScreenCapture / Microphone）
void mac_open_privacy_pane(const QString& pane_key);

// 在访达（Finder）中定位当前运行的 ST-Player.app，方便用户直接拖入系统设置权限列表
void mac_reveal_app_in_finder();

// 调用系统自带 tccutil 清理本应用已失效的旧版授权条目（用于覆盖更新后消除旧哈希假勾选状态）
bool mac_reset_stale_permissions();

// 平滑重启当前 ST-Player.app（授予「屏幕与系统音频录制」权限后需重启生效）
void mac_restart_application();

// 控制应用是否在程序坞（Dock）中显示图标：
// visible=true 切为 Regular（有窗口时显示程序坞图标并激活前台）；
// visible=false 切为 Accessory（关闭全部窗口后从程序坞退出，仅保留顶部菜单栏图标与后台常驻）。
void mac_set_dock_visible(bool visible);

// 激活应用到前台（从菜单栏打开窗口时确保窗口浮到最上层获得焦点）
void mac_activate_app();

// 注册 macOS 重新打开应用（kAEReopenApplication，如访达/聚焦搜索再次点开 ST-Player.app）回调
void mac_install_reopen_handler(std::function<void()> on_reopen);

#endif

}  // namespace mp::ui
