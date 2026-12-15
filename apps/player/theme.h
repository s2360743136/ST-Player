#pragma once

#include <QColor>
#include <QString>

class QApplication;

namespace mp::ui::theme {

// 深色主题配色，界面各处统一从这里取，改配色只改这一处。
// 0.2.11 起是"暖色影院"：底色是带一点暖调的炭黑，主色是琥珀金，主按钮、选中态用琥珀金到橙的渐变、深色字
// （手机版是冷色的蓝紫渐变、白字，两边各是一种口味）
inline const QColor kAccent{245, 165, 36};        // 主色（琥珀金）：播放按钮、进度条、选中态
inline const QColor kAccentHover{251, 191, 84};
inline const QColor kAccentEnd{255, 122, 69};     // 渐变的另一头（橙）：主按钮、播放按钮从 kAccent 渐变到它
inline const QColor kOnAccent{28, 20, 8};         // 主色底上的字和图标（深色：琥珀底上白字看不清）
inline const QColor kWindow{17, 16, 15};          // 窗口底色
inline const QColor kSurface{25, 24, 22};         // 控制栏、对话框、输入框
inline const QColor kSurfaceRaised{36, 34, 31};   // 按钮、菜单、提示框、海报占位
inline const QColor kBorder{56, 52, 48};
inline const QColor kText{240, 236, 230};         // 主要文字
inline const QColor kTextSecondary{170, 162, 152};
inline const QColor kTextDisabled{96, 90, 83};
inline const QColor kDanger{248, 113, 113};       // 错误提示
inline const QColor kRecord{239, 68, 68};         // 录制中的红色

// 主色带透明度（选中的列表项、勾选的按钮的底）：样式表里用的 rgba(...) 写法
[[nodiscard]] QString accent_rgba(int alpha);
// 主按钮的渐变（样式表写法）：从左到右 kAccent → kAccentEnd
[[nodiscard]] QString accent_gradient();

// 应用主题：Fusion 风格 + 深色调色板 + 全局样式表，并让 Windows 标题栏也用深色。
// 在创建任何窗口之前调用。
void apply(QApplication& app);

}  // namespace mp::ui::theme
