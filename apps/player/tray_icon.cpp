#include "tray_icon.h"

#include <QSystemTrayIcon>

#include <utility>

#include "app_icon.h"
#include "app_info.h"
#include "theme.h"

namespace mp::ui {

namespace {
constexpr int kMessageMs = 4000;  // 通知气泡显示多久（Windows 10/11 上转成系统通知，实际由系统决定）
}  // namespace

TrayIcon::TrayIcon(QObject* parent)
    : QObject(parent),
      normal_icon_(app_icon()),
      recording_icon_(app_icon_with_badge(theme::kRecord)),
      default_tooltip_(kAppName) {
    icon_ = new QSystemTrayIcon(normal_icon_, this);
    icon_->setToolTip(default_tooltip_);
    connect(icon_, &QSystemTrayIcon::activated, this, [this](QSystemTrayIcon::ActivationReason reason) {
        // 右键（Context）由系统弹菜单；中键不处理
        if (reason == QSystemTrayIcon::Trigger || reason == QSystemTrayIcon::DoubleClick) {
            emit activated();
        }
    });
    connect(icon_, &QSystemTrayIcon::messageClicked, this, [this] {
        // 取出后清空：同一个气泡的动作只做一次，也不会被后来没有动作的气泡误触发
        if (const auto action = std::exchange(message_action_, {})) {
            action();
        }
    });
}

bool TrayIcon::available() { return QSystemTrayIcon::isSystemTrayAvailable(); }

bool TrayIcon::visible() const { return icon_->isVisible(); }

void TrayIcon::set_menu(QMenu* menu) { icon_->setContextMenu(menu); }

void TrayIcon::set_resident(bool resident) {
    resident_ = resident;
    update_visibility();
}

void TrayIcon::set_recording(bool recording) {
    recording_ = recording;
    icon_->setIcon(recording ? recording_icon_ : normal_icon_);
    if (!recording) {
        icon_->setToolTip(default_tooltip_);
    }
    update_visibility();
}

void TrayIcon::set_default_tooltip(const QString& text) {
    default_tooltip_ = text;
    if (!recording_) {
        icon_->setToolTip(text);
    }
}

void TrayIcon::set_tooltip(const QString& text) { icon_->setToolTip(text.isEmpty() ? default_tooltip_ : text); }

void TrayIcon::show_message(const QString& title, const QString& text, std::function<void()> on_click) {
    if (!icon_->isVisible()) {
        return;
    }
    message_action_ = std::move(on_click);
    icon_->showMessage(title, text, QSystemTrayIcon::Information, kMessageMs);
}

void TrayIcon::update_visibility() { icon_->setVisible(available() && (resident_ || recording_)); }

}  // namespace mp::ui
