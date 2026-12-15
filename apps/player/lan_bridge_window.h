#pragma once

#include "lan_bridge_controller.h"

#include <QDialog>

class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QPushButton;
class QSpinBox;

namespace mp::ui {

// 局域网跨屏键鼠与剪贴板互通原生管理窗口（非模态，关闭只隐藏，不中断后台服务）
class LanBridgeWindow : public QDialog {
    Q_OBJECT

public:
    explicit LanBridgeWindow(LanBridgeController* controller, QWidget* parent = nullptr);

private:
    void build_ui();
    void apply_status(const LanBridgeStatus& status);
    void sync_interface_combo(const LanBridgeStatus& status);
    void hydrate_config(const QJsonObject& cfg);
    void set_peer_edge(const QString& edge);
    void set_discovery_interface(const QString& iface_id);
    void save_config_from_ui();
    void connect_manual();

    LanBridgeController* controller_ = nullptr;
    QJsonObject current_config_;
    QString last_iface_signature_;
    bool config_dirty_ = false;
    bool updating_ui_ = false;

    // 顶部状态区
    QCheckBox* enable_check_ = nullptr;
    QLabel* self_info_label_ = nullptr;
    QLabel* conn_badge_ = nullptr;
    QLabel* mode_badge_ = nullptr;
    QLabel* rtt_badge_ = nullptr;
    QLabel* perm_label_ = nullptr;
    QLabel* error_label_ = nullptr;

    // 连接与设备发现
    QLineEdit* addr_edit_ = nullptr;
    QCheckBox* auto_connect_check_ = nullptr;
    QPushButton* connect_btn_ = nullptr;
    QPushButton* remote_screen_btn_ = nullptr;
    QPushButton* toggle_btn_ = nullptr;
    QPushButton* force_local_btn_ = nullptr;
    QPushButton* disconnect_btn_ = nullptr;
    QComboBox* iface_combo_ = nullptr;
    QPushButton* rescan_btn_ = nullptr;
    QListWidget* peers_list_ = nullptr;
    QLabel* share_status_label_ = nullptr;

    // 屏幕拼接四方位按钮
    QPushButton* edge_top_btn_ = nullptr;
    QPushButton* edge_bottom_btn_ = nullptr;
    QPushButton* edge_left_btn_ = nullptr;
    QPushButton* edge_right_btn_ = nullptr;
    QLabel* self_stage_label_ = nullptr;

    // 偏好与安全配置
    QLineEdit* secret_edit_ = nullptr;
    QCheckBox* show_secret_check_ = nullptr;
    QCheckBox* edge_switch_check_ = nullptr;
    QSpinBox* dwell_spin_ = nullptr;
    QCheckBox* clip_sync_check_ = nullptr;
    QCheckBox* swap_ctrl_meta_check_ = nullptr;
    QCheckBox* invert_scroll_check_ = nullptr;
    QDoubleSpinBox* scroll_scale_spin_ = nullptr;
    QPushButton* save_cfg_btn_ = nullptr;
    QLabel* save_hint_label_ = nullptr;

    // 剪贴板同步流水
    QListWidget* clip_list_ = nullptr;
    QPushButton* test_clip_btn_ = nullptr;
};

}  // namespace mp::ui
