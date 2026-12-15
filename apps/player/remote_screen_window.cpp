#include "remote_screen_window.h"

#include "app_icon.h"
#include "lan_bridge_controller.h"
#include "lanbridge_ffi.h"
#include "screen_share_engine.h"

#include <QCheckBox>
#include <QCloseEvent>
#include <QComboBox>
#include <QEvent>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QMetaObject>
#include <QMouseEvent>
#include <QPainter>
#include <QPushButton>
#include <QVBoxLayout>
#include <QWheelEvent>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <string>

namespace mp::ui {

namespace {

struct QualityProfile {
    const char* label;
    int fps;
    int max_width;
    int bitrate_kbps;
};

constexpr QualityProfile kProfiles[] = {
    {"流畅 720p · 25fps", 25, 1280, 3000},
    {"高清 1080p · 30fps", 30, 1920, 6500},
    {"超清原画 · 30fps", 30, 3840, 14000},
};

// Qt 按键 -> LanBridge 协议 LogicalKey u16 枚举值（见 third_party/lanbridge/crates/lanbridge-proto/src/keymap.rs）
std::uint16_t qt_key_to_logical(const QKeyEvent* ev) {
    const int k = ev->key();
    if (k >= Qt::Key_A && k <= Qt::Key_Z) {
        return static_cast<std::uint16_t>(1 + (k - Qt::Key_A));
    }
    if (k >= Qt::Key_0 && k <= Qt::Key_9) {
        if (ev->modifiers().testFlag(Qt::KeypadModifier)) {
            return static_cast<std::uint16_t>(140 + (k - Qt::Key_0));
        }
        return static_cast<std::uint16_t>(30 + (k - Qt::Key_0));
    }
    if (k >= Qt::Key_F1 && k <= Qt::Key_F12) {
        return static_cast<std::uint16_t>(50 + (k - Qt::Key_F1));
    }
    switch (k) {
        case Qt::Key_Escape: return 70;
        case Qt::Key_Tab:
        case Qt::Key_Backtab: return 71;
        case Qt::Key_CapsLock: return 72;
        case Qt::Key_Space: return 73;
        case Qt::Key_Return: return 74;
        case Qt::Key_Enter: return 155;
        case Qt::Key_Backspace: return 75;
        case Qt::Key_Delete: return 76;
        case Qt::Key_Insert: return 77;
        case Qt::Key_Home: return 78;
        case Qt::Key_End: return 79;
        case Qt::Key_PageUp: return 80;
        case Qt::Key_PageDown: return 81;
        case Qt::Key_Up: return 90;
        case Qt::Key_Down: return 91;
        case Qt::Key_Left: return 92;
        case Qt::Key_Right: return 93;
        case Qt::Key_Minus:
        case Qt::Key_Underscore: return 100;
        case Qt::Key_Equal:
        case Qt::Key_Plus: return 101;
        case Qt::Key_BracketLeft:
        case Qt::Key_BraceLeft: return 102;
        case Qt::Key_BracketRight:
        case Qt::Key_BraceRight: return 103;
        case Qt::Key_Backslash:
        case Qt::Key_Bar: return 104;
        case Qt::Key_Semicolon:
        case Qt::Key_Colon: return 105;
        case Qt::Key_Apostrophe:
        case Qt::Key_QuoteDbl: return 106;
        case Qt::Key_QuoteLeft:
        case Qt::Key_AsciiTilde: return 107;
        case Qt::Key_Comma:
        case Qt::Key_Less: return 108;
        case Qt::Key_Period:
        case Qt::Key_Greater: return 109;
        case Qt::Key_Slash:
        case Qt::Key_Question: return 110;
        // Shift 产出的数字键符号也映射回主键盘物理数字键（Shift 本身已按独立按键同步）
        case Qt::Key_ParenRight: return 30;
        case Qt::Key_Exclam: return 31;
        case Qt::Key_At: return 32;
        case Qt::Key_NumberSign: return 33;
        case Qt::Key_Dollar: return 34;
        case Qt::Key_Percent: return 35;
        case Qt::Key_AsciiCircum: return 36;
        case Qt::Key_Ampersand: return 37;
        case Qt::Key_Asterisk: return 38;
        case Qt::Key_ParenLeft: return 39;
        // 修饰键：注意 Qt 在 macOS 上把物理 Command 映为 Key_Control，物理 Control 映为 Key_Meta，需还原物理键
        case Qt::Key_Control:
#if defined(__APPLE__)
            return 126;  // MetaLeft (Command)
#else
            return 120;  // ControlLeft
#endif
        case Qt::Key_Meta:
#if defined(__APPLE__)
            return 120;  // ControlLeft
#else
            return 126;  // MetaLeft (Win)
#endif
        case Qt::Key_Shift: return 122;
        case Qt::Key_Alt: return 124;
        case Qt::Key_NumLock: return 156;
        case Qt::Key_Print: return 170;
        case Qt::Key_ScrollLock: return 171;
        case Qt::Key_Pause: return 172;
        case Qt::Key_Menu: return 173;
        case Qt::Key_VolumeUp: return 174;
        case Qt::Key_VolumeDown: return 175;
        case Qt::Key_VolumeMute: return 176;
        default: return 0;
    }
}

int qt_button_to_lb(Qt::MouseButton btn) {
    switch (btn) {
        case Qt::LeftButton: return 1;
        case Qt::RightButton: return 2;
        case Qt::MiddleButton: return 3;
        case Qt::BackButton: return 4;
        case Qt::ForwardButton: return 5;
        default: return 0;
    }
}

}  // namespace

// ============================================================================
// 远程屏幕画布控件：等比渲染 + 绝对坐标键鼠注入
// ============================================================================
class RemoteScreenWindow::CanvasWidget : public QWidget {
public:
    explicit CanvasWidget(QWidget* parent = nullptr) : QWidget(parent) {
        setAttribute(Qt::WA_OpaquePaintEvent);
        setMouseTracking(true);
        setFocusPolicy(Qt::StrongFocus);
        move_throttle_.start();
    }

    void set_frame(const QImage& img) {
        frame_ = img;
        update();
    }

    void set_placeholder(const QString& text) {
        placeholder_ = text;
        update();
    }

    void set_control_enabled(bool enabled) {
        if (control_enabled_ && !enabled) {
            lb_viewer_release_all();
        }
        control_enabled_ = enabled;
    }

protected:
    void paintEvent(QPaintEvent* /*event*/) override {
        QPainter painter(this);
        painter.fillRect(rect(), QColor(14, 16, 22));

        if (frame_.isNull()) {
            video_rect_ = QRectF();
            painter.setPen(QColor(210, 218, 232));
            QFont f = painter.font();
            f.setPointSize(12);
            painter.setFont(f);
            painter.drawText(rect(), Qt::AlignCenter, placeholder_);
            return;
        }

        const QSizeF area = size();
        const QSizeF img_sz = frame_.size();
        const qreal scale = std::min(area.width() / img_sz.width(), area.height() / img_sz.height());
        const QSizeF draw_sz = img_sz * scale;
        video_rect_ = QRectF((area.width() - draw_sz.width()) * 0.5, (area.height() - draw_sz.height()) * 0.5,
                             draw_sz.width(), draw_sz.height());
        painter.setRenderHint(QPainter::SmoothPixmapTransform, true);
        painter.drawImage(video_rect_, frame_);
    }

    bool event(QEvent* ev) override {
        // 拦截 Tab/Backtab，防止焦点在控件间跳转而是直接发给远端机器
        if (control_enabled_ && (ev->type() == QEvent::KeyPress || ev->type() == QEvent::KeyRelease)) {
            auto* key_ev = static_cast<QKeyEvent*>(ev);
            if (key_ev->key() == Qt::Key_Tab || key_ev->key() == Qt::Key_Backtab) {
                const std::uint16_t code = qt_key_to_logical(key_ev);
                if (code != 0) {
                    lb_viewer_key(code, ev->type() == QEvent::KeyPress ? 1 : 0);
                }
                ev->accept();
                return true;
            }
        }
        return QWidget::event(ev);
    }

    void mouseMoveEvent(QMouseEvent* ev) override {
        if (!control_enabled_ || video_rect_.isEmpty()) {
            return;
        }
        // 高频移动节流到 ~120Hz，保持丝滑且不积压 TCP 缓冲
        if (move_throttle_.elapsed() < 8) {
            return;
        }
        move_throttle_.restart();
        send_abs_pos(ev->position());
    }

    void mousePressEvent(QMouseEvent* ev) override {
        setFocus(Qt::MouseFocusReason);
        if (!control_enabled_ || video_rect_.isEmpty()) {
            return;
        }
        send_abs_pos(ev->position());
        const int btn = qt_button_to_lb(ev->button());
        if (btn != 0) {
            lb_viewer_mouse_button(btn, 1);
        }
    }

    void mouseReleaseEvent(QMouseEvent* ev) override {
        if (!control_enabled_ || video_rect_.isEmpty()) {
            return;
        }
        send_abs_pos(ev->position());
        const int btn = qt_button_to_lb(ev->button());
        if (btn != 0) {
            lb_viewer_mouse_button(btn, 0);
        }
    }

    void wheelEvent(QWheelEvent* ev) override {
        if (!control_enabled_ || video_rect_.isEmpty()) {
            return;
        }
        const QPoint angle = ev->angleDelta();
        if (!angle.isNull()) {
            lb_viewer_mouse_wheel(angle.x(), angle.y());
        }
    }

    void keyPressEvent(QKeyEvent* ev) override {
        if (!control_enabled_) {
            QWidget::keyPressEvent(ev);
            return;
        }
        const std::uint16_t code = qt_key_to_logical(ev);
        if (code != 0) {
            lb_viewer_key(code, 1);
            ev->accept();
            return;
        }
        QWidget::keyPressEvent(ev);
    }

    void keyReleaseEvent(QKeyEvent* ev) override {
        if (!control_enabled_) {
            QWidget::keyReleaseEvent(ev);
            return;
        }
        const std::uint16_t code = qt_key_to_logical(ev);
        if (code != 0) {
            lb_viewer_key(code, 0);
            ev->accept();
            return;
        }
        QWidget::keyReleaseEvent(ev);
    }

    void focusOutEvent(QFocusEvent* ev) override {
        if (control_enabled_) {
            lb_viewer_release_all();
        }
        QWidget::focusOutEvent(ev);
    }

private:
    void send_abs_pos(const QPointF& pos) {
        if (video_rect_.width() <= 1.0 || video_rect_.height() <= 1.0) {
            return;
        }
        const float rx = std::clamp(static_cast<float>((pos.x() - video_rect_.left()) / video_rect_.width()), 0.0f, 1.0f);
        const float ry = std::clamp(static_cast<float>((pos.y() - video_rect_.top()) / video_rect_.height()), 0.0f, 1.0f);
        lb_viewer_mouse_move_abs(rx, ry);
    }

    QImage frame_;
    QRectF video_rect_;
    QString placeholder_ = QStringLiteral("正在向对端请求共享屏幕画面…");
    bool control_enabled_ = true;
    QElapsedTimer move_throttle_;
};

// ============================================================================
// RemoteScreenWindow 实现
// ============================================================================

RemoteScreenWindow::RemoteScreenWindow(LanBridgeController* controller, QWidget* parent)
    : QWidget(parent, Qt::Window), controller_(controller) {
    setWindowTitle(QStringLiteral("局域网共享屏幕与远程控屏 - ST-Player"));
    setWindowIcon(app_icon());
    resize(1120, 680);
    setMinimumSize(640, 400);

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);

    // 顶部控制栏
    auto* bar = new QWidget(this);
    bar->setStyleSheet(QStringLiteral("background: #171a22; border-bottom: 1px solid rgba(255,255,255,24);"));
    auto* bar_lay = new QHBoxLayout(bar);
    bar_lay->setContentsMargins(12, 6, 12, 6);
    bar_lay->setSpacing(10);

    info_label_ = new QLabel(QStringLiteral("等待连接对端画面…"), bar);
    bar_lay->addWidget(info_label_, 1);

    quality_combo_ = new QComboBox(bar);
    for (const QualityProfile& p : kProfiles) {
        quality_combo_->addItem(QString::fromUtf8(p.label));
    }
    quality_combo_->setCurrentIndex(1);  // 默认高清 1080p 30fps
    connect(quality_combo_, &QComboBox::currentIndexChanged, this, &RemoteScreenWindow::on_quality_changed);
    bar_lay->addWidget(quality_combo_);

    control_check_ = new QCheckBox(QStringLiteral("允许键鼠控屏"), bar);
    control_check_->setChecked(true);
    bar_lay->addWidget(control_check_);

    keyframe_btn_ = new QPushButton(QStringLiteral("刷新画面"), bar);
    connect(keyframe_btn_, &QPushButton::clicked, this, [] { lb_request_screen_keyframe(); });
    bar_lay->addWidget(keyframe_btn_);

    fullscreen_btn_ = new QPushButton(QStringLiteral("全屏"), bar);
    connect(fullscreen_btn_, &QPushButton::clicked, this, &RemoteScreenWindow::toggle_fullscreen_mode);
    bar_lay->addWidget(fullscreen_btn_);

    stop_btn_ = new QPushButton(QStringLiteral("停止观看"), bar);
    connect(stop_btn_, &QPushButton::clicked, this, &QWidget::close);
    bar_lay->addWidget(stop_btn_);

    root->addWidget(bar);

    canvas_ = new CanvasWidget(this);
    connect(control_check_, &QCheckBox::toggled, canvas_, &CanvasWidget::set_control_enabled);
    root->addWidget(canvas_, 1);

    if (controller_ != nullptr) {
        connect(controller_, &LanBridgeController::status_changed, this, &RemoteScreenWindow::on_bridge_status);
        on_bridge_status(controller_->status());
    }
}

RemoteScreenWindow::~RemoteScreenWindow() { stop_watching(); }

void RemoteScreenWindow::start_watching() {
    if (controller_ != nullptr && !controller_->status().connected) {
        canvas_->set_placeholder(QStringLiteral("尚未连接到对端设备，请先在「局域网互通」中完成连接"));
    } else {
        canvas_->set_placeholder(QStringLiteral("正在向对端请求共享屏幕画面（如对端为 Mac 请确认已授「屏幕录制」权限）…"));
    }
    show();
    raise();
    activateWindow();
    canvas_->setFocus();

    if (!watching_.exchange(true)) {
        stats_timer_.restart();
        fps_frames_ = 0;
        fps_bytes_ = 0;
        start_decode_thread();
    }
    request_current_profile();
}

void RemoteScreenWindow::stop_watching() {
    if (watching_.exchange(false)) {
        lb_viewer_release_all();
        lb_request_screen_stop();
    }
    stop_decode_thread();
}

void RemoteScreenWindow::closeEvent(QCloseEvent* event) {
    stop_watching();
    QWidget::closeEvent(event);
}

bool RemoteScreenWindow::event(QEvent* ev) {
    if (ev->type() == QEvent::WindowDeactivate) {
        lb_viewer_release_all();
    }
    return QWidget::event(ev);
}

void RemoteScreenWindow::request_current_profile() {
    const int idx = std::clamp(quality_combo_->currentIndex(), 0, static_cast<int>(std::size(kProfiles)) - 1);
    const QualityProfile& p = kProfiles[idx];
    lb_request_screen_start(p.fps, p.max_width, p.bitrate_kbps);
}

void RemoteScreenWindow::on_quality_changed(int /*index*/) {
    if (watching_.load()) {
        request_current_profile();
    }
}

void RemoteScreenWindow::toggle_fullscreen_mode() {
    if (isFullScreen()) {
        showNormal();
        fullscreen_btn_->setText(QStringLiteral("全屏"));
    } else {
        showFullScreen();
        fullscreen_btn_->setText(QStringLiteral("退出全屏"));
    }
    canvas_->setFocus();
}

void RemoteScreenWindow::on_bridge_status(const LanBridgeStatus& status) {
    peer_name_ = status.peer_name;
    if (!status.connected && watching_.load()) {
        canvas_->set_frame(QImage());
        canvas_->set_placeholder(QStringLiteral("与对端的连接已断开，等待自动重连…"));
        info_label_->setText(QStringLiteral("对端未连接"));
    } else {
        update_stats_label();
    }
}

void RemoteScreenWindow::on_frame_decoded(const QImage& image, int width, int height, const QString& codec,
                                          int frame_bytes) {
    frame_w_ = width;
    frame_h_ = height;
    last_codec_ = codec.toUpper();
    ++fps_frames_;
    fps_bytes_ += frame_bytes;
    if (stats_timer_.elapsed() >= 1000) {
        const double sec = std::max(0.001, static_cast<double>(stats_timer_.elapsed()) / 1000.0);
        measured_fps_ = fps_frames_ / sec;
        measured_mbps_ = (static_cast<double>(fps_bytes_) * 8.0) / (sec * 1'000'000.0);
        fps_frames_ = 0;
        fps_bytes_ = 0;
        stats_timer_.restart();
        update_stats_label();
    } else if (info_label_->text().startsWith(QStringLiteral("等待"))) {
        update_stats_label();
    }
    canvas_->set_frame(image);
}

void RemoteScreenWindow::update_stats_label() {
    const QString name = peer_name_.isEmpty() ? QStringLiteral("对端屏幕") : peer_name_;
    if (frame_w_ > 0 && frame_h_ > 0) {
        info_label_->setText(QStringLiteral("%1 · %2×%3 · %4 fps · %5 · %6 Mbps")
                                 .arg(name)
                                 .arg(frame_w_)
                                 .arg(frame_h_)
                                 .arg(measured_fps_, 0, 'f', 1)
                                 .arg(last_codec_.isEmpty() ? QStringLiteral("H264") : last_codec_)
                                 .arg(measured_mbps_, 0, 'f', 2));
        setWindowTitle(QStringLiteral("共享屏幕：%1 (%2×%3) - ST-Player").arg(name).arg(frame_w_).arg(frame_h_));
    } else {
        info_label_->setText(QStringLiteral("%1 · 等待首帧画面…").arg(name));
    }
}

void RemoteScreenWindow::start_decode_thread() {
    stop_decode_thread();
    stop_thread_.store(false, std::memory_order_release);
    decode_thread_ = std::thread(&RemoteScreenWindow::decode_loop, this);
}

void RemoteScreenWindow::stop_decode_thread() {
    stop_thread_.store(true, std::memory_order_release);
    if (decode_thread_.joinable()) {
        decode_thread_.join();
    }
}

void RemoteScreenWindow::decode_loop() {
    ScreenShareDecoder decoder;
    auto last_kf_req = std::chrono::steady_clock::now() - std::chrono::seconds(2);
    int consecutive_fail = 0;

    while (!stop_thread_.load(std::memory_order_acquire)) {
        int w = 0;
        int h = 0;
        char codec_buf[32] = {};
        int is_kf = 0;
        std::uint64_t ts = 0;
        std::uint8_t* raw = nullptr;
        std::uint32_t len = 0;

        if (lb_poll_screen_frame(&w, &h, codec_buf, static_cast<int>(sizeof(codec_buf)), &is_kf, &ts, &raw, &len) ==
            1) {
            QImage decoded;
            const std::string codec_str(codec_buf);
            const bool ok = decoder.decode(codec_str, raw, len, decoded);
            const int bytes_copy = static_cast<int>(len);
            lb_free_bytes(raw, len);

            if (ok && !decoded.isNull()) {
                consecutive_fail = 0;
                const QString codec_q = QString::fromStdString(codec_str);
                QMetaObject::invokeMethod(
                    this,
                    [this, decoded, w, h, codec_q, bytes_copy] {
                        on_frame_decoded(decoded, w, h, codec_q, bytes_copy);
                    },
                    Qt::QueuedConnection);
            } else {
                ++consecutive_fail;
                const auto now = std::chrono::steady_clock::now();
                if (consecutive_fail >= 2 &&
                    std::chrono::duration_cast<std::chrono::milliseconds>(now - last_kf_req).count() >= 1000) {
                    lb_request_screen_keyframe();
                    last_kf_req = now;
                }
            }
        } else {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
    }
}

}  // namespace mp::ui
