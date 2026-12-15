#pragma once

#include <QString>

namespace mp::ui {

// 给用户看的程序名：窗口标题、托盘提示、关于、通知都用它。
// 改名时一起改：exe 的版本信息（player.rc.in 的 FileDescription、ProductName，任务管理器和"打开方式"列表显示它）、
// 安装包（packaging/installer.iss 的 AppName）。
// 内部名字 mediaplayer 不跟着改：设置的存放位置、开机启动项、单实例互斥量都用它，改了用户的设置和开机自启就丢了
inline const QString kAppName = QStringLiteral("ST-Player");

}  // namespace mp::ui
