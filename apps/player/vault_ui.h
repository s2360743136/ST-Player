#pragma once

#include <QString>

class QLabel;
class QPushButton;
class QWidget;

namespace mp::ui {

// 加密、分享相关的几个窗口共用的小工具

// "2026-10-05 21:30"（本地时间）；0 表示没有，显示 "—"
[[nodiscard]] QString format_time(qint64 unix_seconds);
// 分享有效期：0 → "永久有效"，否则 "2026-10-12 21:30 到期"
[[nodiscard]] QString format_expiry(qint64 expires_at);
// 文件大小："1.5 GB"、"820 KB"
[[nodiscard]] QString format_size(qint64 bytes);
// 复制给对方的那段话：说清楚是什么、链接、提取码、有效期、怎么领取
[[nodiscard]] QString share_message(const QString& name, const QString& link, const QString& code,
                                    qint64 expires_at);

// 灰色的说明文字（自动换行）
[[nodiscard]] QLabel* make_hint(const QString& text, QWidget* parent);
// 红色的错误提示，平时隐藏；show_error 传空字符串就藏起来
[[nodiscard]] QLabel* make_error(QWidget* parent);
void show_error(QLabel* label, const QString& text);
// 主按钮（蓝底白字）。样式按属性匹配，属性要在按钮套上样式之前设好，所以统一在这里建
[[nodiscard]] QPushButton* make_primary(const QString& text, QWidget* parent);

}  // namespace mp::ui
