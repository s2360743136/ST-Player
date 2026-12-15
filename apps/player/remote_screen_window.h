#pragma once

#include <QElapsedTimer>
#include <QImage>
#include <QRectF>
#include <QWidget>

#include <atomic>
#include <cstdint>
#include <thread>

class QCheckBox;
class QComboBox;
class QLabel;
class QPushButton;

namespace mp::ui {

class LanBridgeController;
struct LanBridgeStatus;

// 局域网共享屏幕与远程控屏窗口：
// - 顶部紧凑工具栏：显示对端分辨率/实时 FPS/码率/编码格式、画质档位切换、控屏开关、刷新关键帧、全屏、断开。
// - 画面区域：后台低延迟线程解码对端 H.264/MJPEG 画面等比渲染；开启控屏时，
//   窗口内的鼠标移动/点击/拖拽/滚轮与键盘按键全部映射为跨平台逻辑事件直达对端（支持 Win ↔ Mac 互控）。
class RemoteScreenWindow : public QWidget {
    Q_OBJECT

public:
    explicit RemoteScreenWindow(LanBridgeController* controller, QWidget* parent = nullptr);
    ~RemoteScreenWindow() override;

    // 弹出并开始向对端请求共享屏幕流
    void start_watching();
    void stop_watching();

protected:
    void closeEvent(QCloseEvent* event) override;
    bool event(QEvent* event) override;

private slots:
    void on_frame_decoded(const QImage& image, int width, int height, const QString& codec, int frame_bytes);
    void on_bridge_status(const mp::ui::LanBridgeStatus& status);
    void on_quality_changed(int index);
    void toggle_fullscreen_mode();

private:
    class CanvasWidget;

    void request_current_profile();
    void start_decode_thread();
    void stop_decode_thread();
    void decode_loop();
    void update_stats_label();

    LanBridgeController* controller_ = nullptr;
    CanvasWidget* canvas_ = nullptr;

    // 顶部控制栏控件
    QLabel* info_label_ = nullptr;
    QComboBox* quality_combo_ = nullptr;
    QCheckBox* control_check_ = nullptr;
    QPushButton* keyframe_btn_ = nullptr;
    QPushButton* fullscreen_btn_ = nullptr;
    QPushButton* stop_btn_ = nullptr;

    // 后台收流与解码线程
    std::atomic<bool> watching_{false};
    std::atomic<bool> stop_thread_{false};
    std::thread decode_thread_;

    // 统计信息
    QString peer_name_;
    QString last_codec_;
    int frame_w_ = 0;
    int frame_h_ = 0;
    int fps_frames_ = 0;
    std::int64_t fps_bytes_ = 0;
    double measured_fps_ = 0.0;
    double measured_mbps_ = 0.0;
    QElapsedTimer stats_timer_;
};

}  // namespace mp::ui
