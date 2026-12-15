#pragma once

#include <QDialog>
#include <QTimer>
#include <QWidget>

#include <functional>

class QLabel;
class QPushButton;

namespace mp::ui {

#if defined(__APPLE__)

// macOS 系统权限检测与快捷引导面板（可嵌入「设置」标签页，也可独立弹窗展示）：
// 实时检测「辅助功能」「屏幕与系统音频录制」「麦克风」三项权限的实际生效状态，
// 提供一键系统授权请求、直达系统设置对应子页、访达定位应用、清理旧授权记录与一键重启生效。
class MacPermissionsWidget : public QWidget {
    Q_OBJECT

public:
    explicit MacPermissionsWidget(QWidget* parent = nullptr);

    void refresh_now();

signals:
    void permissions_updated(bool all_required_ready);
    void restart_requested();

protected:
    void showEvent(QShowEvent* event) override;
    void hideEvent(QHideEvent* event) override;

private:
    struct RowUi {
        QLabel* badge = nullptr;
        QPushButton* request_btn = nullptr;
        QPushButton* open_btn = nullptr;
    };

    RowUi build_permission_card(const QString& title, const QString& level_tag, const QString& desc,
                                const QString& request_text, const QString& open_text,
                                const std::function<void()>& on_request, const std::function<void()>& on_open);
    void apply_badge(QLabel* badge, bool ok, const QString& text, bool optional_warn = false);

    QLabel* summary_label_ = nullptr;
    QLabel* action_hint_label_ = nullptr;
    RowUi acc_row_;
    RowUi scr_row_;
    RowUi mic_row_;
    QTimer poll_timer_;
};

// 独立弹窗形式的 macOS 权限检测与快捷开启向导（可从菜单栏、互通窗口一键打开）
class MacPermissionsDialog : public QDialog {
    Q_OBJECT

public:
    explicit MacPermissionsDialog(QWidget* parent = nullptr);

private:
    MacPermissionsWidget* panel_ = nullptr;
};

#endif

}  // namespace mp::ui
