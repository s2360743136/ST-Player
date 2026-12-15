#include "lan_bridge_controller.h"

#include "lanbridge_ffi.h"
#include "remote_screen_window.h"
#include "screen_share_engine.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QMetaObject>
#include <QSettings>

namespace mp::ui {

namespace {

constexpr auto kSettingEnabled = "lanBridge/enabled";

QString take_ffi_string(char* raw) {
    if (raw == nullptr) {
        return {};
    }
    QString out = QString::fromUtf8(raw);
    lb_free_string(raw);
    return out;
}

std::vector<LanBridgeInterface> parse_interfaces_array(const QJsonArray& arr) {
    std::vector<LanBridgeInterface> out;
    out.reserve(static_cast<size_t>(arr.size()));
    for (const QJsonValue& v : arr) {
        const QJsonObject o = v.toObject();
        LanBridgeInterface item;
        item.id = o.value(QStringLiteral("id")).toString();
        item.name = o.value(QStringLiteral("name")).toString();
        item.ip = o.value(QStringLiteral("ip")).toString();
        item.prefix_len = o.value(QStringLiteral("prefix_len")).toInt(24);
        item.broadcast = o.value(QStringLiteral("broadcast")).toString();
        item.is_virtual = o.value(QStringLiteral("is_virtual")).toBool(false);
        if (!item.id.isEmpty() && !item.ip.isEmpty()) {
            out.push_back(std::move(item));
        }
    }
    return out;
}

LanBridgeStatus parse_snapshot(const QString& status_json,
                               const QString& fallback_cfg_json,
                               const QString& fallback_ifaces_json,
                               bool running) {
    LanBridgeStatus st;
    st.running = running;

    if (!running) {
        const auto doc = QJsonDocument::fromJson(fallback_cfg_json.toUtf8());
        if (doc.isObject()) {
            st.config = doc.object();
            st.device_name = st.config.value(QStringLiteral("device_name")).toString();
            st.tcp_port = st.config.value(QStringLiteral("tcp_port")).toInt(24881);
        }
        const auto idoc = QJsonDocument::fromJson(fallback_ifaces_json.toUtf8());
        if (idoc.isArray()) {
            st.lan_interfaces = parse_interfaces_array(idoc.array());
            for (const auto& iface : st.lan_interfaces) {
                st.local_ips.append(iface.ip);
            }
        }
        return st;
    }

    const auto doc = QJsonDocument::fromJson(status_json.toUtf8());
    if (!doc.isObject()) {
        return st;
    }
    const QJsonObject obj = doc.object();
    st.device_name = obj.value(QStringLiteral("device_name")).toString();
    st.tcp_port = obj.value(QStringLiteral("tcp_port")).toInt(24881);
    st.connected = obj.value(QStringLiteral("connected")).toBool(false);
    st.mode = obj.value(QStringLiteral("mode")).toString(QStringLiteral("local"));
    st.connected_addr = obj.value(QStringLiteral("connected_addr")).toString();
    st.last_error = obj.value(QStringLiteral("last_error")).toString();
    const QJsonValue rtt_val = obj.value(QStringLiteral("rtt_ms"));
    st.rtt_ms = rtt_val.isNull() || rtt_val.isUndefined() ? -1 : rtt_val.toInt(-1);

    for (const QJsonValue& v : obj.value(QStringLiteral("local_ips")).toArray()) {
        st.local_ips.append(v.toString());
    }
    st.lan_interfaces = parse_interfaces_array(obj.value(QStringLiteral("lan_interfaces")).toArray());
    const QJsonObject scr = obj.value(QStringLiteral("screen")).toObject();
    st.screen_width = scr.value(QStringLiteral("width")).toInt(0);
    st.screen_height = scr.value(QStringLiteral("height")).toInt(0);

    const QJsonObject perm = obj.value(QStringLiteral("permissions")).toObject();
    if (!perm.isEmpty()) {
        st.accessibility_granted = perm.value(QStringLiteral("accessibility_granted")).toBool(true);
        st.screen_recording_granted = perm.value(QStringLiteral("screen_recording_granted")).toBool(true);
        st.permission_hint = perm.value(QStringLiteral("hint")).toString();
    }

    const QJsonObject peer = obj.value(QStringLiteral("connected_peer")).toObject();
    if (!peer.isEmpty()) {
        st.peer_name = peer.value(QStringLiteral("name")).toString();
        st.peer_os = peer.value(QStringLiteral("os")).toString();
    }

    for (const QJsonValue& v : obj.value(QStringLiteral("discovered_peers")).toArray()) {
        const QJsonObject p = v.toObject();
        LanBridgePeer item;
        item.node_id = p.value(QStringLiteral("node_id")).toString();
        item.name = p.value(QStringLiteral("name")).toString();
        item.os = p.value(QStringLiteral("os")).toString();
        item.ip = p.value(QStringLiteral("ip")).toString();
        item.tcp_port = p.value(QStringLiteral("tcp_port")).toInt(24881);
        item.screen_width = p.value(QStringLiteral("screen_width")).toInt(0);
        item.screen_height = p.value(QStringLiteral("screen_height")).toInt(0);
        item.last_seen_secs_ago = p.value(QStringLiteral("last_seen_secs_ago")).toInt(0);
        item.via_interface = p.value(QStringLiteral("via_interface")).toString();
        st.discovered_peers.push_back(std::move(item));
    }

    for (const QJsonValue& v : obj.value(QStringLiteral("clipboard_logs")).toArray()) {
        const QJsonObject c = v.toObject();
        LanBridgeClipLog item;
        item.time_str = c.value(QStringLiteral("time_str")).toString();
        item.direction = c.value(QStringLiteral("direction")).toString();
        item.kind = c.value(QStringLiteral("kind")).toString();
        item.summary = c.value(QStringLiteral("summary")).toString();
        item.size_bytes = c.value(QStringLiteral("size_bytes")).toInt(0);
        st.clipboard_logs.push_back(std::move(item));
    }

    st.config = obj.value(QStringLiteral("config")).toObject();
    return st;
}

}  // namespace

LanBridgeController::LanBridgeController(bool auto_start_if_enabled, QObject* parent)
    : QObject(parent), sender_(std::make_unique<ScreenShareSender>()) {
    QSettings settings;
    enabled_ = settings.value(QString::fromLatin1(kSettingEnabled), true).toBool();

    sender_->set_error_callback([this](QString err) {
        QMetaObject::invokeMethod(
            this,
            [this, err = std::move(err)] {
                screen_share_error_ = err;
                poll_status();
            },
            Qt::QueuedConnection);
    });

    poll_timer_.setInterval(1000);
    connect(&poll_timer_, &QTimer::timeout, this, &LanBridgeController::poll_status);

    cmd_timer_.setInterval(50);
    connect(&cmd_timer_, &QTimer::timeout, this, &LanBridgeController::poll_screen_commands);

    if (auto_start_if_enabled && enabled_) {
        if (lb_start() == 0) {
            poll_timer_.start();
            cmd_timer_.start();
        }
    }
    poll_status();
}

LanBridgeController::~LanBridgeController() { stop(); }

void LanBridgeController::set_enabled(bool enable) {
    enabled_ = enable;
    QSettings settings;
    settings.setValue(QString::fromLatin1(kSettingEnabled), enabled_);

    if (enabled_) {
        if (lb_is_running() == 0) {
            lb_start();
        }
        if (!poll_timer_.isActive()) {
            poll_timer_.start();
        }
        if (!cmd_timer_.isActive()) {
            cmd_timer_.start();
        }
    } else {
        stop_remote_screen();
        if (sender_) {
            sender_->stop();
        }
        poll_timer_.stop();
        cmd_timer_.stop();
        lb_stop();
    }
    poll_status();
}

void LanBridgeController::stop() {
    poll_timer_.stop();
    cmd_timer_.stop();
    stop_remote_screen();
    if (sender_) {
        sender_->stop();
    }
    if (lb_is_running() != 0) {
        lb_stop();
    }
    status_.running = false;
    status_.connected = false;
    status_.sharing_local_screen = false;
    status_.mode = QStringLiteral("local");
}

bool LanBridgeController::connect_to(const QString& addr, bool save_auto_connect) {
    if (lb_is_running() == 0) {
        set_enabled(true);
    }
    const QByteArray utf8 = addr.trimmed().toUtf8();
    const bool ok = lb_connect(utf8.constData(), save_auto_connect ? 1 : 0) == 0;
    QTimer::singleShot(350, this, &LanBridgeController::poll_status);
    return ok;
}

void LanBridgeController::disconnect_peer() {
    stop_remote_screen();
    if (sender_) {
        sender_->stop();
    }
    lb_disconnect();
    QTimer::singleShot(150, this, &LanBridgeController::poll_status);
}

void LanBridgeController::toggle_remote() {
    lb_toggle_remote();
    QTimer::singleShot(100, this, &LanBridgeController::poll_status);
}

void LanBridgeController::force_local() {
    lb_force_local();
    QTimer::singleShot(100, this, &LanBridgeController::poll_status);
}

bool LanBridgeController::update_config(const QJsonObject& cfg) {
    const QByteArray json = QJsonDocument(cfg).toJson(QJsonDocument::Compact);
    const bool ok = lb_update_config_json(json.constData()) == 0;
    poll_status();
    return ok;
}

void LanBridgeController::rescan_discovery() {
    lb_rescan_discovery();
    poll_status();
    QTimer::singleShot(260, this, &LanBridgeController::poll_status);
    QTimer::singleShot(900, this, &LanBridgeController::poll_status);
}

void LanBridgeController::send_test_clipboard(const QString& text) {
    const QByteArray utf8 = text.toUtf8();
    lb_send_test_clipboard(utf8.constData());
    QTimer::singleShot(250, this, &LanBridgeController::poll_status);
}

void LanBridgeController::refresh_now() { poll_status(); }

void LanBridgeController::open_remote_screen(QWidget* parent) {
    if (!remote_window_) {
        remote_window_ = new RemoteScreenWindow(this, parent);
        remote_window_->setAttribute(Qt::WA_DeleteOnClose);
    }
    remote_window_->start_watching();
}

void LanBridgeController::stop_remote_screen() {
    if (remote_window_) {
        remote_window_->stop_watching();
        remote_window_->close();
    }
}

QString LanBridgeController::tray_summary() const {
    if (!status_.running) {
        return QStringLiteral("局域网互通（已关闭）…");
    }
    if (status_.connected && !status_.peer_name.isEmpty()) {
        const QString share_tag = status_.sharing_local_screen ? QStringLiteral(" · 共享中") : QString();
        if (status_.rtt_ms >= 0) {
            return QStringLiteral("局域网互通 · 已连 %1 (%2 ms)%3…")
                .arg(status_.peer_name)
                .arg(status_.rtt_ms)
                .arg(share_tag);
        }
        return QStringLiteral("局域网互通 · 已连 %1%2…").arg(status_.peer_name, share_tag);
    }
    return QStringLiteral("局域网互通 · 等待连接…");
}

void LanBridgeController::poll_status() {
    const bool running = lb_is_running() != 0;
    const QString status_json = running ? take_ffi_string(lb_get_status_json()) : QString{};
    const QString fallback_cfg = running ? QString{} : take_ffi_string(lb_load_config_json());
    const QString fallback_ifaces = running ? QString{} : take_ffi_string(lb_list_interfaces_json());
    status_ = parse_snapshot(status_json, fallback_cfg, fallback_ifaces, running);
    if (!status_.connected && sender_ && sender_->active()) {
        sender_->stop();
    }
    status_.sharing_local_screen = sender_ && sender_->active();
    status_.screen_share_error = screen_share_error_;
    emit status_changed(status_);
}

void LanBridgeController::poll_screen_commands() {
    if (lb_is_running() == 0 || !sender_) {
        return;
    }
    while (char* raw = lb_poll_screen_cmd_json()) {
        const QString cmd_str = take_ffi_string(raw);
        if (cmd_str == QLatin1String("\"Stop\"")) {
            sender_->stop();
            screen_share_error_.clear();
            poll_status();
            continue;
        }
        if (cmd_str == QLatin1String("\"RequestKeyFrame\"")) {
            sender_->request_keyframe();
            continue;
        }
        const QJsonDocument doc = QJsonDocument::fromJson(cmd_str.toUtf8());
        if (doc.isObject() && doc.object().contains(QStringLiteral("Start"))) {
            const QJsonObject p = doc.object().value(QStringLiteral("Start")).toObject();
            const int fps = p.value(QStringLiteral("fps")).toInt(30);
            const int max_width = p.value(QStringLiteral("max_width")).toInt(1920);
            const int bitrate_kbps = p.value(QStringLiteral("bitrate_kbps")).toInt(6500);
            screen_share_error_.clear();
            sender_->start(fps, max_width, bitrate_kbps);
            poll_status();
        }
    }
}

}  // namespace mp::ui
