#include "mac_permissions_widget.h"

#if defined(__APPLE__)

#include "app_icon.h"
#include "mac_window_util.h"

#include <QFrame>
#include <QHBoxLayout>
#include <QHideEvent>
#include <QLabel>
#include <QMessageBox>
#include <QMetaObject>
#include <QPushButton>
#include <QShowEvent>
#include <QStyle>
#include <QVBoxLayout>

namespace mp::ui {

namespace {

QFrame* make_perm_card(QWidget* parent) {
    auto* frame = new QFrame(parent);
    frame->setFrameShape(QFrame::StyledPanel);
    frame->setStyleSheet(QStringLiteral(
        "QFrame { background: rgba(255, 255, 255, 10); border: 1px solid rgba(255, 255, 255, 24); border-radius: 10px; } "
        "QFrame QLabel { background: transparent; border: none; }"));
    return frame;
}

}  // namespace

MacPermissionsWidget::MacPermissionsWidget(QWidget* parent) : QWidget(parent) {
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(12, 12, 12, 12);
    root->setSpacing(10);

    // 顶部总览横幅
    auto* summary_card = make_perm_card(this);
    auto* sum_lay = new QVBoxLayout(summary_card);
    sum_lay->setContentsMargins(14, 10, 14, 10);
    sum_lay->setSpacing(4);

    auto* header = new QLabel(QStringLiteral("macOS 系统权限检测与快捷开启"), summary_card);
    header->setProperty("section", true);
    sum_lay->addWidget(header);

    summary_label_ = new QLabel(QStringLiteral("正在实时检测系统权限状态…"), summary_card);
    summary_label_->setWordWrap(true);
    sum_lay->addWidget(summary_label_);
    root->addWidget(summary_card);

    // 三张权限卡片
    acc_row_ = build_permission_card(
        QStringLiteral("辅助功能（Accessibility）"), QStringLiteral("必需"),
        QStringLiteral("用于局域网跨屏键鼠互通、远程控屏输入注入，以及截图时自动识别窗口内控件边界。"),
        QStringLiteral("请求授权"), QStringLiteral("打开辅助功能设置"),
        [this] {
            mac_request_accessibility_prompt();
            mac_open_privacy_pane(QStringLiteral("Accessibility"));
            action_hint_label_->setText(
                QStringLiteral("已打开「辅助功能」设置：请勾选 ST-Player；勾选后本页会自动刷新为绿色。"));
            action_hint_label_->show();
        },
        [] { mac_open_privacy_pane(QStringLiteral("Accessibility")); });
    root->addWidget(acc_row_.badge->parentWidget());

    scr_row_ = build_permission_card(
        QStringLiteral("屏幕与系统音频录制"), QStringLiteral("必需"),
        QStringLiteral("用于 F1 截图、长截图、录屏、系统音频内录，以及局域网共享本机屏幕给 Windows。授权后需重启应用生效。"),
        QStringLiteral("请求授权"), QStringLiteral("打开屏幕录制设置"),
        [this] {
            mac_request_screen_recording_prompt();
            mac_open_privacy_pane(QStringLiteral("ScreenCapture"));
            action_hint_label_->setText(
                QStringLiteral("已打开「屏幕与系统音频录制」设置：请勾选 ST-Player，完成后点击下方「立即重启 ST-Player」生效。"));
            action_hint_label_->show();
        },
        [] { mac_open_privacy_pane(QStringLiteral("ScreenCapture")); });
    root->addWidget(scr_row_.badge->parentWidget());

    mic_row_ = build_permission_card(
        QStringLiteral("麦克风（Microphone）"), QStringLiteral("可选"),
        QStringLiteral("仅在录屏同时录制人声或单独录音时需要，不影响截图、播放与局域网跨屏互通。"),
        QStringLiteral("请求授权"), QStringLiteral("打开麦克风设置"),
        [this] {
            mac_request_microphone_prompt([this](bool /*granted*/) {
                QMetaObject::invokeMethod(this, &MacPermissionsWidget::refresh_now, Qt::QueuedConnection);
            });
        },
        [] { mac_open_privacy_pane(QStringLiteral("Microphone")); });
    root->addWidget(mic_row_.badge->parentWidget());

    // 底部提示与一键辅助操作栏
    action_hint_label_ = new QLabel(this);
    action_hint_label_->setProperty("secondary", true);
    action_hint_label_->setWordWrap(true);
    action_hint_label_->hide();
    root->addWidget(action_hint_label_);

    auto* footer = new QHBoxLayout();
    footer->setSpacing(8);

    auto* reveal_btn = new QPushButton(QStringLiteral("访达中定位 ST-Player"), this);
    reveal_btn->setToolTip(QStringLiteral("在访达中选中 ST-Player.app，可直接拖进系统设置的权限列表中"));
    connect(reveal_btn, &QPushButton::clicked, this, [] { mac_reveal_app_in_finder(); });

    auto* reset_btn = new QPushButton(QStringLiteral("清理旧授权记录"), this);
    reset_btn->setToolTip(
        QStringLiteral("覆盖更新应用后若系统开关看着已开但仍未生效，点此清理旧版本失效记录后重新勾选即可"));
    connect(reset_btn, &QPushButton::clicked, this, [this] {
        const auto reply = QMessageBox::question(
            this, QStringLiteral("清理旧授权记录"),
            QStringLiteral("将调用系统自带 tccutil 清理 ST-Player 的旧版「辅助功能」和「屏幕录制」失效记录。\n"
                           "清理后点击对应「请求授权」重新勾选一次即可彻底生效。是否继续？"));
        if (reply != QMessageBox::Yes) {
            return;
        }
        mac_reset_stale_permissions();
        refresh_now();
        action_hint_label_->setText(
            QStringLiteral("旧记录已清理。现在依次点击上方「请求授权」并在系统设置里重新勾选 ST-Player，最后点击右侧「重启生效」。"));
        action_hint_label_->show();
    });

    auto* refresh_btn = new QPushButton(QStringLiteral("刷新状态"), this);
    connect(refresh_btn, &QPushButton::clicked, this, &MacPermissionsWidget::refresh_now);

    auto* restart_btn = new QPushButton(QStringLiteral("重启 ST-Player 使权限生效"), this);
    restart_btn->setProperty("primary", true);
    connect(restart_btn, &QPushButton::clicked, this, [this] {
        emit restart_requested();
        mac_restart_application();
    });

    footer->addWidget(reveal_btn);
    footer->addWidget(reset_btn);
    footer->addStretch(1);
    footer->addWidget(refresh_btn);
    footer->addWidget(restart_btn);
    root->addLayout(footer);
    root->addStretch(1);

    poll_timer_.setInterval(1200);
    connect(&poll_timer_, &QTimer::timeout, this, &MacPermissionsWidget::refresh_now);
    refresh_now();
}

MacPermissionsWidget::RowUi MacPermissionsWidget::build_permission_card(
    const QString& title, const QString& level_tag, const QString& desc, const QString& request_text,
    const QString& open_text, const std::function<void()>& on_request, const std::function<void()>& on_open) {
    auto* card = make_perm_card(this);
    auto* lay = new QVBoxLayout(card);
    lay->setContentsMargins(14, 10, 14, 10);
    lay->setSpacing(6);

    auto* top = new QHBoxLayout();
    top->setSpacing(8);
    auto* title_lbl = new QLabel(title, card);
    QFont bold = title_lbl->font();
    bold.setBold(true);
    title_lbl->setFont(bold);
    top->addWidget(title_lbl);

    auto* tag_lbl = new QLabel(level_tag, card);
    tag_lbl->setStyleSheet(QStringLiteral(
        "padding: 2px 7px; border-radius: 6px; font-size: 11px; background: rgba(255,255,255,14); border: 1px solid rgba(255,255,255,26);"));
    top->addWidget(tag_lbl);
    top->addStretch(1);

    auto* badge = new QLabel(QStringLiteral("检测中"), card);
    top->addWidget(badge);
    lay->addLayout(top);

    auto* desc_lbl = new QLabel(desc, card);
    desc_lbl->setProperty("secondary", true);
    desc_lbl->setWordWrap(true);
    lay->addWidget(desc_lbl);

    auto* btns = new QHBoxLayout();
    btns->setSpacing(8);
    auto* req_btn = new QPushButton(request_text, card);
    req_btn->setProperty("primary", true);
    connect(req_btn, &QPushButton::clicked, this, on_request);

    auto* open_btn = new QPushButton(open_text, card);
    connect(open_btn, &QPushButton::clicked, this, on_open);

    btns->addWidget(req_btn);
    btns->addWidget(open_btn);
    btns->addStretch(1);
    lay->addLayout(btns);

    return {badge, req_btn, open_btn};
}

void MacPermissionsWidget::apply_badge(QLabel* badge, bool ok, const QString& text, bool optional_warn) {
    badge->setText(text);
    if (ok) {
        badge->setStyleSheet(QStringLiteral(
            "padding: 2px 9px; border-radius: 8px; color: #86efac; background: rgba(34,197,94,28); border: 1px solid rgba(34,197,94,85);"));
    } else if (optional_warn) {
        badge->setStyleSheet(QStringLiteral(
            "padding: 2px 9px; border-radius: 8px; color: #fde68a; background: rgba(245,158,11,26); border: 1px solid rgba(245,158,11,80);"));
    } else {
        badge->setStyleSheet(QStringLiteral(
            "padding: 2px 9px; border-radius: 8px; color: #fca5a5; background: rgba(239,68,68,28); border: 1px solid rgba(239,68,68,90);"));
    }
}

void MacPermissionsWidget::refresh_now() {
    const MacPermissionState st = mac_query_permissions();

    apply_badge(acc_row_.badge, st.accessibility,
                st.accessibility ? QStringLiteral("已生效") : QStringLiteral("未授权 / 已失效"));
    acc_row_.request_btn->setVisible(!st.accessibility);

    apply_badge(scr_row_.badge, st.screen_recording,
                st.screen_recording ? QStringLiteral("已生效") : QStringLiteral("未授权 / 需重启"));
    scr_row_.request_btn->setVisible(!st.screen_recording);

    if (st.microphone_status == 2) {
        apply_badge(mic_row_.badge, true, QStringLiteral("已生效"));
        mic_row_.request_btn->setVisible(false);
    } else if (st.microphone_status == 0) {
        apply_badge(mic_row_.badge, false, QStringLiteral("未开启（可选）"), true);
        mic_row_.request_btn->setVisible(true);
    } else {
        apply_badge(mic_row_.badge, false, QStringLiteral("已拒绝（可选）"), true);
        mic_row_.request_btn->setVisible(false);
    }

    const bool all_required = st.accessibility && st.screen_recording;
    if (all_required) {
        summary_label_->setText(
            QStringLiteral("全部必需权限均已生效：F1/F3 全局快捷键截图贴图、Apple Vision 离线识字、录屏、跨屏键鼠与局域网共享屏幕均已就绪。"));
        summary_label_->setProperty("error", false);
        summary_label_->setProperty("secondary", true);
    } else {
        int missing = (st.accessibility ? 0 : 1) + (st.screen_recording ? 0 : 1);
        summary_label_->setText(
            QStringLiteral("检测到有 %1 项必需权限尚未生效。若系统设置里开关看起来已经打开，通常是更新应用导致旧授权失效："
                           "点击下方「清理旧授权记录」或先点「-」移除再点「+」重新添加 ST-Player，完成后点击「重启 ST-Player 使权限生效」。")
                .arg(missing));
        summary_label_->setProperty("error", true);
        summary_label_->setProperty("secondary", false);
    }
    summary_label_->style()->unpolish(summary_label_);
    summary_label_->style()->polish(summary_label_);
    emit permissions_updated(all_required);
}

void MacPermissionsWidget::showEvent(QShowEvent* event) {
    QWidget::showEvent(event);
    refresh_now();
    poll_timer_.start();
}

void MacPermissionsWidget::hideEvent(QHideEvent* event) {
    poll_timer_.stop();
    QWidget::hideEvent(event);
}

MacPermissionsDialog::MacPermissionsDialog(QWidget* parent) : QDialog(parent, Qt::Window) {
    setWindowTitle(QStringLiteral("系统权限检测与快捷开启 - ST-Player"));
    setWindowIcon(app_icon());
    resize(660, 520);
    setMinimumSize(600, 480);

    auto* lay = new QVBoxLayout(this);
    lay->setContentsMargins(6, 6, 6, 6);
    panel_ = new MacPermissionsWidget(this);
    lay->addWidget(panel_, 1);
}

}  // namespace mp::ui

#endif
