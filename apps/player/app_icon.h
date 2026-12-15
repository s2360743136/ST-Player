#pragma once

#include <QColor>
#include <QIcon>

namespace mp::ui {

// 程序图标：和嵌进 exe 的是同一份（resources/player.ico，见 player.rc.in）。
// 运行时直接从 exe 资源里按各个尺寸读出来，不依赖 Qt 的 ico 插件（发布目录里没带）；
// 万一读不到（比如资源被裁掉），退回矢量画的播放图标
[[nodiscard]] QIcon app_icon();

// 托盘用：在程序图标右下角加一个带白边的小圆点（录制中显示红点）
[[nodiscard]] QIcon app_icon_with_badge(const QColor& color);

}  // namespace mp::ui
