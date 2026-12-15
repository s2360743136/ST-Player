#pragma once

#include <QIcon>
#include <QObject>
#include <QString>

#include <functional>

class QMenu;
class QSystemTrayIcon;

namespace mp::ui {

// 通知区域（托盘）图标。
// - 常驻模式：一直显示，关掉主窗口后程序在这里待命（截图、贴图、录制、重新打开窗口）
// - 非常驻模式（--auto-exit 脚本运行）：和以前一样，只在录制期间显示
// 录制中图标右下角加红点，提示文字显示已录时长。
class TrayIcon : public QObject {
    Q_OBJECT

public:
    explicit TrayIcon(QObject* parent = nullptr);

    TrayIcon(const TrayIcon&) = delete;
    TrayIcon& operator=(const TrayIcon&) = delete;

    // 系统有没有通知区域（极少数精简系统、某些远程桌面会话没有）
    [[nodiscard]] static bool available();
    // 图标此刻是否显示着（显示着才能弹通知气泡）
    [[nodiscard]] bool visible() const;

    void set_menu(QMenu* menu);
    void set_resident(bool resident);
    void set_recording(bool recording);
    // 平时的悬停提示，如"ST-Player · 截图 F1"
    void set_default_tooltip(const QString& text);
    // 临时提示（如录制时长）；传空字符串恢复成默认提示
    void set_tooltip(const QString& text);

    // 右下角的通知气泡；on_click 不为空时，用户点击气泡会调用它（如"打开所在文件夹"）。
    // 图标没显示时不弹（非常驻模式下也没有地方可弹）
    void show_message(const QString& title, const QString& text, std::function<void()> on_click = {});

signals:
    // 左键单击或双击了图标
    void activated();

private:
    void update_visibility();

    QSystemTrayIcon* icon_ = nullptr;
    QIcon normal_icon_;
    QIcon recording_icon_;
    QString default_tooltip_;
    bool resident_ = false;
    bool recording_ = false;
    std::function<void()> message_action_;  // 当前气泡被点击时要做的事
};

}  // namespace mp::ui
