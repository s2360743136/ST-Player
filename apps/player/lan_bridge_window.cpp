#include "lan_bridge_window.h"

#include "app_icon.h"
#include "icons.h"
#if defined(__APPLE__)
#include "mac_permissions_widget.h"
#endif

#include <QAbstractItemView>
#include <QCheckBox>
#include <QComboBox>
#include <QDateTime>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPushButton>
#include <QSpinBox>
#include <QTimer>
#include <QVBoxLayout>

namespace mp::ui {

namespace {

QFrame* make_card(QWidget* parent) {
    auto* frame = new QFrame(parent);
    frame->setFrameShape(QFrame::StyledPanel);
    frame->setStyleSheet(QStringLiteral(
        "QFrame { background: rgba(255, 255, 255, 10); border: 1px solid rgba(255, 255, 255, 24); border-radius: 10px; } "
        "QFrame QLabel { background: transparent; border: none; }"));
    return frame;
}

QString format_bytes(int bytes) {
    if (bytes < 1024) {
        return QStringLiteral("%1 B").arg(bytes);
    }
    return QStringLiteral("%1 KB").arg(static_cast<double>(bytes) / 1024.0, 0, 'f', 1);
}

QString short_device_name(const QString& name) {
    QString out = name;
    if (out.endsWith(QStringLiteral(".local"), Qt::CaseInsensitive)) {
        out.chop(6);
    }
    return out;
}

}  // namespace

LanBridgeWindow::LanBridgeWindow(LanBridgeController* controller, QWidget* parent)
    : QDialog(parent, Qt::Window), controller_(controller) {
    setWindowTitle(QStringLiteral("局域网键鼠、剪贴板与共享屏幕互通 - ST-Player"));
    setWindowIcon(app_icon());
    resize(980, 710);
    setMinimumSize(880, 640);

    build_ui();

    connect(controller_, &LanBridgeController::status_changed, this, &LanBridgeWindow::apply_status);
    apply_status(controller_->status());
    controller_->refresh_now();
}

void LanBridgeWindow::build_ui() {
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(16, 14, 16, 14);
    root->setSpacing(12);

    // ---- 1. 顶部状态栏（双行排版，高 DPI 下标题与徽章均不挤压截断） ----
    auto* header_card = make_card(this);
    auto* header_lay = new QVBoxLayout(header_card);
    header_lay->setContentsMargins(16, 12, 16, 12);
    header_lay->setSpacing(8);

    auto* top_row = new QHBoxLayout();
    top_row->setSpacing(12);
    auto* title = new QLabel(QStringLiteral("局域网键鼠、剪贴板与共享屏幕互通"), header_card);
    title->setProperty("section", true);
    top_row->addWidget(title);
    top_row->addStretch(1);

    enable_check_ = new QCheckBox(QStringLiteral("随 ST-Player 后台启用"), header_card);
    enable_check_->setChecked(controller_->enabled());
    connect(enable_check_, &QCheckBox::toggled, this, [this](bool on) {
        if (!updating_ui_) {
            controller_->set_enabled(on);
        }
    });
    top_row->addWidget(enable_check_);
    header_lay->addLayout(top_row);

    auto* badge_row = new QHBoxLayout();
    badge_row->setSpacing(8);
    conn_badge_ = new QLabel(QStringLiteral("未连接"), header_card);
    mode_badge_ = new QLabel(QStringLiteral("本地操作"), header_card);
    rtt_badge_ = new QLabel(QStringLiteral("延迟 --"), header_card);
    for (QLabel* badge : {conn_badge_, mode_badge_, rtt_badge_}) {
        badge->setStyleSheet(QStringLiteral(
            "padding: 3px 10px; border-radius: 9px; background: rgba(255,255,255,14); border: 1px solid rgba(255,255,255,26);"));
        badge_row->addWidget(badge);
    }
    badge_row->addStretch(1);
#if defined(__APPLE__)
    auto* perm_guide_btn = new QPushButton(QStringLiteral("系统权限检测与引导…"), header_card);
    perm_guide_btn->setProperty("primary", true);
    perm_guide_btn->setStyleSheet(QStringLiteral("padding: 3px 12px;"));
    connect(perm_guide_btn, &QPushButton::clicked, this, [this] {
        auto* dlg = new MacPermissionsDialog(this);
        dlg->setAttribute(Qt::WA_DeleteOnClose);
        dlg->show();
        dlg->raise();
        dlg->activateWindow();
    });
    badge_row->addWidget(perm_guide_btn);
#endif
    header_lay->addLayout(badge_row);

    self_info_label_ = new QLabel(QStringLiteral("正在读取本机网络与屏幕状态…"), header_card);
    self_info_label_->setProperty("secondary", true);
    self_info_label_->setWordWrap(true);
    header_lay->addWidget(self_info_label_);

    perm_label_ = new QLabel(header_card);
    perm_label_->setProperty("error", true);
    perm_label_->setWordWrap(true);
    perm_label_->hide();
    header_lay->addWidget(perm_label_);

    error_label_ = new QLabel(header_card);
    error_label_->setProperty("error", true);
    error_label_->setWordWrap(true);
    error_label_->hide();
    header_lay->addWidget(error_label_);
    root->addWidget(header_card);

    // ---- 2. 中部双栏主体 ----
    auto* body = new QHBoxLayout();
    body->setSpacing(12);
    root->addLayout(body, 1);

    // 左栏：连接、局域网发现、屏幕拼接
    auto* left_col = new QVBoxLayout();
    left_col->setSpacing(12);
    body->addLayout(left_col, 11);

    auto* conn_card = make_card(this);
    auto* conn_lay = new QVBoxLayout(conn_card);
    conn_lay->setContentsMargins(16, 12, 16, 12);
    conn_lay->setSpacing(10);

    auto* conn_title = new QLabel(QStringLiteral("设备连接与自动发现"), conn_card);
    conn_title->setProperty("section", true);
    conn_lay->addWidget(conn_title);

    auto* dial_row = new QHBoxLayout();
    dial_row->setSpacing(8);
    addr_edit_ = new QLineEdit(conn_card);
    addr_edit_->setPlaceholderText(QStringLiteral("输入对端局域网 IP（如 192.168.1.50）"));
    auto_connect_check_ = new QCheckBox(QStringLiteral("自动重连"), conn_card);
    auto_connect_check_->setChecked(true);
    connect_btn_ = new QPushButton(QStringLiteral("连接"), conn_card);
    connect_btn_->setProperty("primary", true);
    connect(connect_btn_, &QPushButton::clicked, this, &LanBridgeWindow::connect_manual);
    connect(addr_edit_, &QLineEdit::returnPressed, this, &LanBridgeWindow::connect_manual);
    dial_row->addWidget(addr_edit_, 1);
    dial_row->addWidget(auto_connect_check_);
    dial_row->addWidget(connect_btn_);
    conn_lay->addLayout(dial_row);

    // 独立操作按钮栏：与标题分行排布，确保高 DPI 下四个按钮文字完整无裁切
    auto* action_row = new QHBoxLayout();
    action_row->setSpacing(8);
    remote_screen_btn_ = new QPushButton(make_icon(Icon::Screen), QStringLiteral("共享屏幕 / 控屏"), conn_card);
    remote_screen_btn_->setProperty("primary", true);
    connect(remote_screen_btn_, &QPushButton::clicked, this, [this] { controller_->open_remote_screen(this); });

    toggle_btn_ = new QPushButton(QStringLiteral("切换控制权"), conn_card);
    connect(toggle_btn_, &QPushButton::clicked, controller_, &LanBridgeController::toggle_remote);
    force_local_btn_ = new QPushButton(QStringLiteral("回切本地"), conn_card);
    connect(force_local_btn_, &QPushButton::clicked, controller_, &LanBridgeController::force_local);
    disconnect_btn_ = new QPushButton(QStringLiteral("断开"), conn_card);
    connect(disconnect_btn_, &QPushButton::clicked, controller_, &LanBridgeController::disconnect_peer);

    for (QPushButton* btn : {remote_screen_btn_, toggle_btn_, force_local_btn_, disconnect_btn_}) {
        btn->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Fixed);
    }
    action_row->addWidget(remote_screen_btn_);
    action_row->addWidget(toggle_btn_);
    action_row->addWidget(force_local_btn_);
    action_row->addWidget(disconnect_btn_);
    action_row->addStretch(1);
    conn_lay->addLayout(action_row);

    auto* iface_row = new QHBoxLayout();
    iface_row->setSpacing(8);
    auto* iface_lbl = new QLabel(QStringLiteral("搜索网卡："), conn_card);
    iface_lbl->setProperty("secondary", true);
    iface_combo_ = new QComboBox(conn_card);
    iface_combo_->setMinimumHeight(30);
    iface_combo_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    iface_combo_->setMinimumContentsLength(18);
    iface_combo_->addItem(QStringLiteral("自动（全部局域网网卡）"), QString());
    connect(iface_combo_, &QComboBox::activated, this, [this](int index) {
        if (!updating_ui_ && index >= 0) {
            set_discovery_interface(iface_combo_->itemData(index).toString());
        }
    });

    rescan_btn_ = new QPushButton(QStringLiteral("重新搜索"), conn_card);
    rescan_btn_->setToolTip(QStringLiteral("立即刷新本机网卡列表，并向所选网卡发送局域网主动探测广播"));
    rescan_btn_->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Fixed);
    connect(rescan_btn_, &QPushButton::clicked, this, [this] {
        last_iface_signature_.clear();
        controller_->rescan_discovery();
    });
    iface_row->addWidget(iface_lbl);
    iface_row->addWidget(iface_combo_, 1);
    iface_row->addWidget(rescan_btn_);
    conn_lay->addLayout(iface_row);

    auto* disc_hint = new QLabel(QStringLiteral("同网段自动发现的设备（双击即可一键加密连接）："), conn_card);
    disc_hint->setProperty("secondary", true);
    conn_lay->addWidget(disc_hint);

    peers_list_ = new QListWidget(conn_card);
    peers_list_->setMaximumHeight(106);
    peers_list_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    peers_list_->setTextElideMode(Qt::ElideRight);
    connect(peers_list_, &QListWidget::itemDoubleClicked, this, [this](QListWidgetItem* item) {
        const QString addr = item->data(Qt::UserRole).toString();
        if (!addr.isEmpty()) {
            addr_edit_->setText(addr);
            controller_->connect_to(addr, auto_connect_check_->isChecked());
        }
    });
    conn_lay->addWidget(peers_list_);
    left_col->addWidget(conn_card);

    // 屏幕拼接卡片
    auto* stage_card = make_card(this);
    auto* stage_lay = new QVBoxLayout(stage_card);
    stage_lay->setContentsMargins(16, 12, 16, 12);
    stage_lay->setSpacing(8);

    auto* stage_title = new QLabel(QStringLiteral("屏幕拼接方向（点击选择对端位于本机哪一侧）"), stage_card);
    stage_title->setProperty("section", true);
    stage_lay->addWidget(stage_title);

    auto* grid = new QGridLayout();
    grid->setSpacing(8);
    auto make_edge_btn = [this, stage_card](const QString& text, const QString& edge) {
        auto* btn = new QPushButton(text, stage_card);
        btn->setCheckable(true);
        btn->setMinimumHeight(38);
        connect(btn, &QPushButton::clicked, this, [this, edge] { set_peer_edge(edge); });
        return btn;
    };
    edge_top_btn_ = make_edge_btn(QStringLiteral("对端在上方"), QStringLiteral("top"));
    edge_bottom_btn_ = make_edge_btn(QStringLiteral("对端在下方"), QStringLiteral("bottom"));
    edge_left_btn_ = make_edge_btn(QStringLiteral("对端在左侧"), QStringLiteral("left"));
    edge_right_btn_ = make_edge_btn(QStringLiteral("对端在右侧"), QStringLiteral("right"));

    self_stage_label_ = new QLabel(QStringLiteral("本机"), stage_card);
    self_stage_label_->setAlignment(Qt::AlignCenter);
    self_stage_label_->setMinimumSize(130, 56);
    self_stage_label_->setStyleSheet(QStringLiteral(
        "background: rgba(255, 255, 255, 16); border: 1.5px solid rgba(255, 255, 255, 65); border-radius: 8px; font-weight: 600;"));

    grid->addWidget(edge_top_btn_, 0, 1);
    grid->addWidget(edge_left_btn_, 1, 0);
    grid->addWidget(self_stage_label_, 1, 1);
    grid->addWidget(edge_right_btn_, 1, 2);
    grid->addWidget(edge_bottom_btn_, 2, 1);
    stage_lay->addLayout(grid);

    auto* stage_hint = new QLabel(
        QStringLiteral("快捷键：手动切换 Ctrl+Alt+S（光标直达对端屏幕中央） · 紧急释放 Ctrl+Alt+Esc"), stage_card);
    stage_hint->setProperty("secondary", true);
    stage_hint->setWordWrap(true);
    stage_lay->addWidget(stage_hint);
    left_col->addWidget(stage_card);

    // 右栏：偏好设置 + 剪贴板流水
    auto* right_col = new QVBoxLayout();
    right_col->setSpacing(12);
    body->addLayout(right_col, 10);

    auto* cfg_card = make_card(this);
    auto* cfg_lay = new QVBoxLayout(cfg_card);
    cfg_lay->setContentsMargins(16, 12, 16, 12);
    cfg_lay->setSpacing(10);

    auto* cfg_head = new QHBoxLayout();
    auto* cfg_title = new QLabel(QStringLiteral("互通偏好与加密设置"), cfg_card);
    cfg_title->setProperty("section", true);
    cfg_head->addWidget(cfg_title);
    cfg_head->addStretch(1);
    save_cfg_btn_ = new QPushButton(QStringLiteral("保存并生效"), cfg_card);
    save_cfg_btn_->setProperty("primary", true);
    connect(save_cfg_btn_, &QPushButton::clicked, this, &LanBridgeWindow::save_config_from_ui);
    cfg_head->addWidget(save_cfg_btn_);
    cfg_lay->addLayout(cfg_head);

    auto* form = new QFormLayout();
    form->setSpacing(9);
    form->setFieldGrowthPolicy(QFormLayout::ExpandingFieldsGrow);
    form->setLabelAlignment(Qt::AlignLeft | Qt::AlignVCenter);

    auto* sec_row = new QHBoxLayout();
    sec_row->setSpacing(8);
    secret_edit_ = new QLineEdit(cfg_card);
    secret_edit_->setEchoMode(QLineEdit::Password);
    show_secret_check_ = new QCheckBox(QStringLiteral("显示"), cfg_card);
    connect(show_secret_check_, &QCheckBox::toggled, this, [this](bool show) {
        secret_edit_->setEchoMode(show ? QLineEdit::Normal : QLineEdit::Password);
    });
    sec_row->addWidget(secret_edit_, 1);
    sec_row->addWidget(show_secret_check_);
    form->addRow(QStringLiteral("配对口令："), sec_row);

    edge_switch_check_ = new QCheckBox(QStringLiteral("启用鼠标滑边缘自动跨屏"), cfg_card);
    form->addRow(QString(), edge_switch_check_);

    dwell_spin_ = new QSpinBox(cfg_card);
    dwell_spin_->setRange(0, 500);
    dwell_spin_->setSingleStep(10);
    dwell_spin_->setSuffix(QStringLiteral(" ms"));
    dwell_spin_->setMinimumHeight(30);
    form->addRow(QStringLiteral("边缘停留防误触："), dwell_spin_);

    clip_sync_check_ = new QCheckBox(QStringLiteral("双向同步剪贴板（文本 + PNG 截图）"), cfg_card);
    form->addRow(QString(), clip_sync_check_);

    swap_ctrl_meta_check_ = new QCheckBox(QStringLiteral("被控时互换 Ctrl ↔ Command"), cfg_card);
    form->addRow(QString(), swap_ctrl_meta_check_);

    invert_scroll_check_ = new QCheckBox(QStringLiteral("被控时反转垂直滚轮方向"), cfg_card);
    form->addRow(QString(), invert_scroll_check_);

    scroll_scale_spin_ = new QDoubleSpinBox(cfg_card);
    scroll_scale_spin_->setRange(0.2, 5.0);
    scroll_scale_spin_->setSingleStep(0.1);
    scroll_scale_spin_->setDecimals(1);
    scroll_scale_spin_->setMinimumHeight(30);
    form->addRow(QStringLiteral("滚轮倍率："), scroll_scale_spin_);

    cfg_lay->addLayout(form);

    save_hint_label_ = new QLabel(cfg_card);
    save_hint_label_->setProperty("secondary", true);
    save_hint_label_->hide();
    cfg_lay->addWidget(save_hint_label_);
    right_col->addWidget(cfg_card);

    auto mark_dirty = [this] {
        if (!updating_ui_) {
            config_dirty_ = true;
            save_hint_label_->setText(QStringLiteral("有未保存的修改，请点击上方「保存并生效」。"));
            save_hint_label_->show();
        }
    };
    connect(secret_edit_, &QLineEdit::textEdited, this, mark_dirty);
    connect(edge_switch_check_, &QCheckBox::toggled, this, mark_dirty);
    connect(dwell_spin_, &QSpinBox::valueChanged, this, mark_dirty);
    connect(clip_sync_check_, &QCheckBox::toggled, this, mark_dirty);
    connect(swap_ctrl_meta_check_, &QCheckBox::toggled, this, mark_dirty);
    connect(invert_scroll_check_, &QCheckBox::toggled, this, mark_dirty);
    connect(scroll_scale_spin_, &QDoubleSpinBox::valueChanged, this, mark_dirty);

    // 剪贴板同步流水
    auto* clip_card = make_card(this);
    auto* clip_lay = new QVBoxLayout(clip_card);
    clip_lay->setContentsMargins(16, 12, 16, 12);
    clip_lay->setSpacing(8);

    auto* clip_head = new QHBoxLayout();
    auto* clip_title = new QLabel(QStringLiteral("剪贴板实时同步流水"), clip_card);
    clip_title->setProperty("section", true);
    clip_head->addWidget(clip_title);
    clip_head->addStretch(1);

    test_clip_btn_ = new QPushButton(QStringLiteral("发测试文本"), clip_card);
    connect(test_clip_btn_, &QPushButton::clicked, this, [this] {
        controller_->send_test_clipboard(
            QStringLiteral("ST-Player 剪贴板同步测试 @ %1").arg(QDateTime::currentDateTime().toString(QStringLiteral("HH:mm:ss"))));
    });
    clip_head->addWidget(test_clip_btn_);
    clip_lay->addLayout(clip_head);

    clip_list_ = new QListWidget(clip_card);
    clip_list_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    clip_list_->setTextElideMode(Qt::ElideRight);
    clip_lay->addWidget(clip_list_, 1);

    share_status_label_ = new QLabel(
        QStringLiteral("局域网共享屏幕：连接后点击左侧「共享屏幕 / 控屏」即可低延迟查看并远程操控对端屏幕。"),
        clip_card);
    share_status_label_->setProperty("secondary", true);
    share_status_label_->setWordWrap(true);
    clip_lay->addWidget(share_status_label_);

    right_col->addWidget(clip_card, 1);
}

void LanBridgeWindow::apply_status(const LanBridgeStatus& s) {
    updating_ui_ = true;
    enable_check_->setChecked(controller_->enabled());

    const QString selected_iface = s.config.value(QStringLiteral("discovery_interface")).toString().trimmed();
    const LanBridgeInterface* active_iface = nullptr;
    if (!selected_iface.isEmpty()) {
        for (const auto& iface : s.lan_interfaces) {
            if (iface.id == selected_iface || iface.name == selected_iface || iface.ip == selected_iface) {
                active_iface = &iface;
                break;
            }
        }
    }

    if (!s.running) {
        self_info_label_->setText(QStringLiteral("局域网互通服务当前已关闭，勾选上方「随 ST-Player 后台启用」即可开启。"));
        self_info_label_->setToolTip({});
        conn_badge_->setText(QStringLiteral("已关闭"));
        conn_badge_->setToolTip({});
        mode_badge_->setText(QStringLiteral("本地操作"));
        rtt_badge_->setText(QStringLiteral("延迟 --"));
    } else {
        const QString all_ips = s.local_ips.isEmpty() ? QStringLiteral("无局域网 IP") : s.local_ips.join(QStringLiteral(", "));
        if (active_iface != nullptr) {
            self_info_label_->setText(QStringLiteral("%1 · 分辨率 %2×%3 · 搜索网卡: %4 (%5/%6) · 端口 %7")
                                          .arg(short_device_name(s.device_name))
                                          .arg(s.screen_width)
                                          .arg(s.screen_height)
                                          .arg(active_iface->name, active_iface->ip)
                                          .arg(active_iface->prefix_len)
                                          .arg(s.tcp_port));
            self_info_label_->setToolTip(QStringLiteral("全部本机局域网 IP：%1").arg(all_ips));
        } else if (!selected_iface.isEmpty()) {
            self_info_label_->setText(QStringLiteral("%1 · 分辨率 %2×%3 · 搜索网卡: %4（未连接） · 端口 %5")
                                          .arg(short_device_name(s.device_name))
                                          .arg(s.screen_width)
                                          .arg(s.screen_height)
                                          .arg(selected_iface)
                                          .arg(s.tcp_port));
            self_info_label_->setToolTip(QStringLiteral("全部本机局域网 IP：%1").arg(all_ips));
        } else {
            self_info_label_->setText(QStringLiteral("%1 · 分辨率 %2×%3 · 本机 IP: %4 (端口 %5)")
                                          .arg(short_device_name(s.device_name))
                                          .arg(s.screen_width)
                                          .arg(s.screen_height)
                                          .arg(all_ips)
                                          .arg(s.tcp_port));
            self_info_label_->setToolTip({});
        }
        self_stage_label_->setText(QStringLiteral("本机\n%1×%2").arg(s.screen_width).arg(s.screen_height));

        if (s.connected) {
            conn_badge_->setText(QStringLiteral("已连 %1").arg(short_device_name(s.peer_name)));
            conn_badge_->setToolTip(QStringLiteral("对端：%1 (%2)").arg(s.peer_name, s.connected_addr));
        } else {
            conn_badge_->setText(QStringLiteral("等待连接"));
            conn_badge_->setToolTip({});
        }

        if (s.mode == QStringLiteral("controlling_remote")) {
            mode_badge_->setText(QStringLiteral("正在主控对端"));
        } else if (s.mode == QStringLiteral("controlled_by_remote")) {
            mode_badge_->setText(QStringLiteral("正被对端遥控"));
        } else {
            mode_badge_->setText(QStringLiteral("本地操作中"));
        }

        rtt_badge_->setText(s.rtt_ms >= 0 ? QStringLiteral("延迟 %1 ms").arg(s.rtt_ms) : QStringLiteral("延迟 --"));
    }

    if (s.running && (!s.accessibility_granted || !s.screen_recording_granted)) {
        perm_label_->setText(QStringLiteral("权限未就绪：%1").arg(s.permission_hint));
        perm_label_->show();
    } else {
        perm_label_->hide();
    }

    QStringList errs;
    if (!s.last_error.isEmpty()) {
        errs << QStringLiteral("连接提示：%1").arg(s.last_error);
    }
    if (!s.screen_share_error.isEmpty()) {
        errs << QStringLiteral("共享屏幕提示：%1").arg(s.screen_share_error);
    }
    if (!errs.isEmpty()) {
        error_label_->setText(errs.join(QStringLiteral("\n")));
        error_label_->show();
    } else {
        error_label_->hide();
    }

    if (s.sharing_local_screen) {
        share_status_label_->setText(QStringLiteral("状态：正在向对端实时共享本机屏幕画面（硬件低延迟编码）。"));
    } else if (s.connected) {
        share_status_label_->setText(
            QStringLiteral("共享屏幕就绪：点击「共享屏幕 / 控屏」即可查看并操控 %1 的屏幕。")
                .arg(short_device_name(s.peer_name)));
    } else {
        share_status_label_->setText(
            QStringLiteral("局域网共享屏幕：连接对端设备后即可双向低延迟查看与远程控屏。"));
    }

    remote_screen_btn_->setEnabled(s.running && s.connected);
    toggle_btn_->setEnabled(s.running && s.connected);
    disconnect_btn_->setEnabled(s.running && s.connected);
    test_clip_btn_->setEnabled(s.running && s.connected);
    force_local_btn_->setEnabled(s.running);
    rescan_btn_->setEnabled(s.running);

    sync_interface_combo(s);

    // 刷新局域网发现列表
    peers_list_->clear();
    if (s.discovered_peers.empty()) {
        QString empty_text;
        if (!selected_iface.isEmpty() && active_iface == nullptr) {
            empty_text = QStringLiteral("所选网卡「%1」当前未连接或无 IPv4 地址，请检查网络或切回「自动」").arg(selected_iface);
        } else if (active_iface != nullptr) {
            empty_text = QStringLiteral("暂未在「%1 (%2/%3)」网段发现其他设备（也可上方直填 IP 连接）")
                             .arg(active_iface->name, active_iface->ip)
                             .arg(active_iface->prefix_len);
        } else {
            empty_text = QStringLiteral("暂未发现同网段其他设备（也可在上方直接填 IP 连接）");
        }
        auto* empty_item = new QListWidgetItem(empty_text);
        empty_item->setFlags(Qt::NoItemFlags);
        empty_item->setToolTip(empty_text);
        peers_list_->addItem(empty_item);
    } else {
        for (const auto& p : s.discovered_peers) {
            const QString via_tag =
                (selected_iface.isEmpty() && !p.via_interface.isEmpty())
                    ? QStringLiteral(" · %1").arg(p.via_interface)
                    : QString();
            const QString label = QStringLiteral("%1 (%2) · %3:%4 · %5×%6%7")
                                      .arg(short_device_name(p.name), p.os.toUpper(), p.ip)
                                      .arg(p.tcp_port)
                                      .arg(p.screen_width)
                                      .arg(p.screen_height)
                                      .arg(via_tag);
            auto* item = new QListWidgetItem(make_icon(Icon::Link), label);
            const QString tip_via = p.via_interface.isEmpty()
                                        ? QString()
                                        : QStringLiteral(" · 来源网卡 %1").arg(p.via_interface);
            item->setToolTip(QStringLiteral("%1 (%2) · %3:%4 · %5×%6%7 · %8秒前在线")
                                 .arg(p.name, p.os.toUpper(), p.ip)
                                 .arg(p.tcp_port)
                                 .arg(p.screen_width)
                                 .arg(p.screen_height)
                                 .arg(tip_via)
                                 .arg(p.last_seen_secs_ago));
            item->setData(Qt::UserRole, QStringLiteral("%1:%2").arg(p.ip).arg(p.tcp_port));
            peers_list_->addItem(item);
        }
    }

    // 刷新剪贴板流水
    clip_list_->clear();
    if (s.clipboard_logs.empty()) {
        auto* empty_item = new QListWidgetItem(QStringLiteral("暂无同步记录。连接后在任一端复制文本或截图即可自动同步。"));
        empty_item->setFlags(Qt::NoItemFlags);
        clip_list_->addItem(empty_item);
    } else {
        for (const auto& c : s.clipboard_logs) {
            const QString dir = c.direction == QStringLiteral("recv") ? QStringLiteral("收到") : QStringLiteral("发出");
            const QString kind = c.kind == QStringLiteral("image") ? QStringLiteral("图片") : QStringLiteral("文本");
            const QString text =
                QStringLiteral("[%1] %2%3 · %4 (%5)").arg(c.time_str, dir, kind, c.summary, format_bytes(c.size_bytes));
            auto* item = new QListWidgetItem(text);
            item->setToolTip(text);
            clip_list_->addItem(item);
        }
    }

    if (!s.config.isEmpty()) {
        current_config_ = s.config;
        const QString edge = s.config.value(QStringLiteral("peer_edge")).toString(QStringLiteral("right"));
        edge_top_btn_->setChecked(edge == QStringLiteral("top"));
        edge_bottom_btn_->setChecked(edge == QStringLiteral("bottom"));
        edge_left_btn_->setChecked(edge == QStringLiteral("left"));
        edge_right_btn_->setChecked(edge == QStringLiteral("right"));
        hydrate_config(s.config);
    }

    updating_ui_ = false;
}

void LanBridgeWindow::sync_interface_combo(const LanBridgeStatus& s) {
    if (!iface_combo_) {
        return;
    }
    // 用户正展开下拉菜单挑选网卡时不重建选项，避免 1 秒轮询把下拉框打断合上
    if (iface_combo_->view() && iface_combo_->view()->isVisible()) {
        return;
    }
    const QString selected = s.config.value(QStringLiteral("discovery_interface")).toString().trimmed();
    QString sig = selected + QLatin1Char('#');
    for (const auto& iface : s.lan_interfaces) {
        sig += iface.id + QLatin1Char('|') + iface.ip + QLatin1Char('/') + QString::number(iface.prefix_len) +
               QLatin1Char(';');
    }
    if (sig == last_iface_signature_) {
        return;
    }
    last_iface_signature_ = sig;

    iface_combo_->clear();
    iface_combo_->addItem(QStringLiteral("自动（全部局域网网卡）"), QString());
    iface_combo_->setItemData(0, QStringLiteral("向全部可用局域网网卡广播并接收所有同网段设备"), Qt::ToolTipRole);

    int target_index = 0;
    for (const auto& iface : s.lan_interfaces) {
        const QString vtag = iface.is_virtual ? QStringLiteral(" [虚拟]") : QString();
        const QString text = QStringLiteral("%1 · %2/%3%4").arg(iface.name, iface.ip).arg(iface.prefix_len).arg(vtag);
        const int idx = iface_combo_->count();
        iface_combo_->addItem(text, iface.id);
        iface_combo_->setItemData(
            idx,
            QStringLiteral("网卡：%1\nIP：%2/%3\n定向广播：%4").arg(iface.name, iface.ip).arg(iface.prefix_len).arg(iface.broadcast),
            Qt::ToolTipRole);
        if (!selected.isEmpty() && (iface.id == selected || iface.name == selected || iface.ip == selected)) {
            target_index = idx;
        }
    }

    if (!selected.isEmpty() && target_index == 0) {
        const int idx = iface_combo_->count();
        iface_combo_->addItem(QStringLiteral("%1（当前未连接）").arg(selected), selected);
        iface_combo_->setItemData(idx, QStringLiteral("该网卡当前未连接或未获取 IPv4 地址"), Qt::ToolTipRole);
        target_index = idx;
    }

    iface_combo_->setCurrentIndex(target_index);
}

void LanBridgeWindow::hydrate_config(const QJsonObject& cfg) {
    if (config_dirty_) {
        return;
    }
    secret_edit_->setText(cfg.value(QStringLiteral("secret")).toString());
    edge_switch_check_->setChecked(cfg.value(QStringLiteral("edge_switch_enabled")).toBool(true));
    dwell_spin_->setValue(cfg.value(QStringLiteral("edge_dwell_ms")).toInt(55));
    clip_sync_check_->setChecked(cfg.value(QStringLiteral("clipboard_sync_enabled")).toBool(true));

    const QJsonObject inj = cfg.value(QStringLiteral("injection")).toObject();
    swap_ctrl_meta_check_->setChecked(inj.value(QStringLiteral("swap_ctrl_meta")).toBool(true));
    invert_scroll_check_->setChecked(inj.value(QStringLiteral("invert_scroll")).toBool(true));
    scroll_scale_spin_->setValue(inj.value(QStringLiteral("scroll_scale")).toDouble(1.0));

    const QString auto_addr = cfg.value(QStringLiteral("auto_connect_addr")).toString();
    if (!addr_edit_->hasFocus() && addr_edit_->text().isEmpty() && !auto_addr.isEmpty()) {
        addr_edit_->setText(auto_addr);
    }
}

void LanBridgeWindow::set_peer_edge(const QString& edge) {
    if (current_config_.isEmpty()) {
        return;
    }
    QJsonObject cfg = current_config_;
    cfg.insert(QStringLiteral("peer_edge"), edge);
    controller_->update_config(cfg);
}

void LanBridgeWindow::set_discovery_interface(const QString& iface_id) {
    if (current_config_.isEmpty()) {
        return;
    }
    QJsonObject cfg = current_config_;
    cfg.insert(QStringLiteral("discovery_interface"), iface_id.trimmed());
    current_config_ = cfg;
    last_iface_signature_.clear();
    controller_->update_config(cfg);
    // 切换网卡后核心层会自动清缓存并触发主动探测，补两次短轮询让界面秒出结果
    QTimer::singleShot(260, controller_, &LanBridgeController::refresh_now);
    QTimer::singleShot(900, controller_, &LanBridgeController::refresh_now);
}

void LanBridgeWindow::save_config_from_ui() {
    if (current_config_.isEmpty()) {
        return;
    }
    QJsonObject cfg = current_config_;
    cfg.insert(QStringLiteral("secret"), secret_edit_->text());
    cfg.insert(QStringLiteral("edge_switch_enabled"), edge_switch_check_->isChecked());
    cfg.insert(QStringLiteral("edge_dwell_ms"), dwell_spin_->value());
    cfg.insert(QStringLiteral("clipboard_sync_enabled"), clip_sync_check_->isChecked());
    cfg.insert(QStringLiteral("auto_connect_addr"), addr_edit_->text().trimmed());
    if (iface_combo_ && iface_combo_->currentIndex() >= 0) {
        cfg.insert(QStringLiteral("discovery_interface"), iface_combo_->currentData().toString().trimmed());
    }

    QJsonObject inj = cfg.value(QStringLiteral("injection")).toObject();
    inj.insert(QStringLiteral("swap_ctrl_meta"), swap_ctrl_meta_check_->isChecked());
    inj.insert(QStringLiteral("invert_scroll"), invert_scroll_check_->isChecked());
    inj.insert(QStringLiteral("scroll_scale"), scroll_scale_spin_->value());
    cfg.insert(QStringLiteral("injection"), inj);

    config_dirty_ = false;
    if (controller_->update_config(cfg)) {
        save_hint_label_->setText(QStringLiteral("配置已保存并即时生效。"));
        save_hint_label_->show();
    } else {
        save_hint_label_->setText(QStringLiteral("保存配置失败，请检查配置内容。"));
        save_hint_label_->show();
    }
}

void LanBridgeWindow::connect_manual() {
    const QString addr = addr_edit_->text().trimmed();
    if (addr.isEmpty()) {
        return;
    }
    controller_->connect_to(addr, auto_connect_check_->isChecked());
}

}  // namespace mp::ui
