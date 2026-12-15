#pragma once

// 设为默认的看图、播放软件。
// Windows 8 起不允许程序自己把自己设成某类文件的默认程序（偷偷改会被系统重置），正规做法是：
// 安装包把本程序登记成"能打开这些类型"（packaging/installer.iss 写的 Capabilities 和 RegisteredApplications），
// 再由用户在系统设置的"默认应用"里点选。这里负责把用户带到那个页面。

namespace mp::ui {

// 安装包在 HKEY_CURRENT_USER\Software\RegisteredApplications 下登记本程序用的值名，两边必须一致
inline constexpr const char* kRegisteredAppName = "STPlayer";

// 本程序有没有在系统里登记过（用安装包装过）。开发时直接运行编译出来的 exe 是没有登记的
[[nodiscard]] bool registered_as_default_app_candidate();

// 打开系统设置里"默认应用"中本程序的那一页（Windows 11）；Windows 10 不支持直达，打开"默认应用"总页面。
// 返回是否打开成功
bool open_default_apps_settings();

}  // namespace mp::ui
