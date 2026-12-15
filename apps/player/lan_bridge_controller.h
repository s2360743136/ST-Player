#pragma once

#include <QJsonObject>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QStringList>
#include <QTimer>

#include <memory>
#include <vector>

class QWidget;

namespace mp::ui {

class RemoteScreenWindow;
class ScreenShareSender;

// 本机可用于局域网设备搜索的 IPv4 网卡
struct LanBridgeInterface {
    QString id;
    QString name;
    QString ip;
    int prefix_len = 24;
    QString broadcast;
    bool is_virtual = false;
};

// 局域网自动发现的相邻节点
struct LanBridgePeer {
    QString node_id;
    QString name;
    QString os;
    QString ip;
    int tcp_port = 24881;
    int screen_width = 0;
    int screen_height = 0;
    int last_seen_secs_ago = 0;
    QString via_interface;
};

// 剪贴板双向同步流水条目
struct LanBridgeClipLog {
    QString time_str;
    QString direction;  // "send" | "recv"
    QString kind;       // "text" | "image"
    QString summary;
    int size_bytes = 0;
};

// 实时运行态快照（由内嵌 lanbridge_ffi 静态库返回并解析）
struct LanBridgeStatus {
    bool running = false;
    bool connected = false;
    bool sharing_local_screen = false;
    bool accessibility_granted = true;
    bool screen_recording_granted = true;
    QString permission_hint;
    QString device_name;
    QStringList local_ips;
    std::vector<LanBridgeInterface> lan_interfaces;
    int tcp_port = 24881;
    int screen_width = 0;
    int screen_height = 0;
    QString mode = QStringLiteral("local");  // "local" | "controlling_remote" | "controlled_by_remote"
    QString peer_name;
    QString peer_os;
    QString connected_addr;
    int rtt_ms = -1;
    QString last_error;
    QString screen_share_error;
    std::vector<LanBridgePeer> discovered_peers;
    std::vector<LanBridgeClipLog> clipboard_logs;
    QJsonObject config;  // 原始配置对象，方便增量修改写回而不丢未知字段
};

// 局域网跨屏键鼠、剪贴板与共享屏幕互通控制器：
// 在 ST-Player 进程内直接托管 Rust lanbridge_ffi 静态库生命周期，不拉起任何外部进程。
// 关闭主窗口缩到托盘时继续在后台运行；真正退出 ST-Player 时自动释放键鼠钩子、停止推流并断开连接。
class LanBridgeController : public QObject {
    Q_OBJECT

public:
    explicit LanBridgeController(bool auto_start_if_enabled, QObject* parent = nullptr);
    ~LanBridgeController() override;

    LanBridgeController(const LanBridgeController&) = delete;
    LanBridgeController& operator=(const LanBridgeController&) = delete;

    [[nodiscard]] bool enabled() const noexcept { return enabled_; }
    [[nodiscard]] bool running() const noexcept { return status_.running; }
    [[nodiscard]] bool sharing_local_screen() const noexcept { return status_.sharing_local_screen; }
    [[nodiscard]] const LanBridgeStatus& status() const noexcept { return status_; }

    // 启用或停用后台互通引擎，并持久化到 QSettings（下次随 ST-Player 启动自动恢复）
    void set_enabled(bool enable);
    void stop();

    bool connect_to(const QString& addr, bool save_auto_connect);
    void disconnect_peer();
    void toggle_remote();
    void force_local();
    bool update_config(const QJsonObject& cfg);
    void rescan_discovery();
    void send_test_clipboard(const QString& text = {});
    void refresh_now();

    // 打开/关闭「查看对方屏幕（远程控屏）」独立窗口
    void open_remote_screen(QWidget* parent = nullptr);
    void stop_remote_screen();

    // 供托盘菜单与悬停提示展示的精简状态文本
    [[nodiscard]] QString tray_summary() const;

signals:
    void status_changed(const mp::ui::LanBridgeStatus& status);

private:
    void poll_status();
    void poll_screen_commands();

    bool enabled_ = true;
    LanBridgeStatus status_;
    QString screen_share_error_;
    QTimer poll_timer_;
    QTimer cmd_timer_;
    std::unique_ptr<ScreenShareSender> sender_;
    QPointer<RemoteScreenWindow> remote_window_;
};

}  // namespace mp::ui
