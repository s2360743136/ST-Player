#pragma once

class QWidget;

namespace mp::ui {

// 截图、录屏保护（Windows 的窗口显示保护，SetWindowDisplayAffinity）：打开后，截图工具、录屏软件、远程桌面
// 拿到的画面里看不到这个窗口的内容（Windows 10 2004 起窗口直接不出现；更早的系统是一块黑），
// 本程序自己的截图、录屏也一样。拦不住手机翻拍，也拦不住会用调试工具的人。
// window 必须是顶层窗口；返回是否设置成功（关掉保护时一般都成功）
bool set_capture_protection(QWidget& window, bool on);

}  // namespace mp::ui
