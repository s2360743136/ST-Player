#pragma once

#include <QElapsedTimer>
#include <QImage>
#include <QObject>
#include <QPointer>
#include <QRect>
#include <QTimer>

#include <condition_variable>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include "core/scroll_stitcher.h"

class QLabel;
class QPushButton;
class QWidget;

namespace mp::ui {

class RegionFrame;
class ScreenRegionGrabber;

// 长截图（滚动截图）：选区外面套一圈蓝色虚线框，用户在框里滚动鼠标滚轮往下翻，
// 每 33 毫秒抓一次选区并交给后台线程极速拼接（不卡主线程），自动算出滚了多少、把新露出来的部分接到下面。
// 也可以点"自动滚动"让它自适应速度往下翻。旁边的小面板显示拼接预览、当前尺寸和状态；点"完成"出结果，点"取消"放弃。
class ScrollCaptureController : public QObject {
    Q_OBJECT

public:
    // region：要长截图的区域（物理像素）
    explicit ScrollCaptureController(const QRect& region, QObject* parent = nullptr);
    ~ScrollCaptureController() override;

    ScrollCaptureController(const ScrollCaptureController&) = delete;
    ScrollCaptureController& operator=(const ScrollCaptureController&) = delete;

    void start();

signals:
    // 结束：image 是拼好的长图（物理像素），取消时为空图；随后本对象自行销毁
    void finished(const QImage& image, const QRect& region);

private:
    struct FrameUpdate {
        ScrollStitcher::Result result = ScrollStitcher::Result::NoChange;
        int width = 0;
        int height = 0;
        int last_shift = 0;
        bool upward = false;
        QImage preview;
    };

    void build_panel();
    void grab_tick();
    void worker_loop();
    void stop_worker(bool drain);
    void on_frame_processed(const FrameUpdate& update);
    void scroll_step();
    void set_auto_scroll(bool on);
    void finish(bool accept);
    void set_status(const QString& text, bool warning = false);
    [[nodiscard]] QImage make_preview_image(bool upward) const;
    [[nodiscard]] QImage result_image() const;

    QRect region_;
    qreal screen_dpr_ = 1.0;
    std::unique_ptr<ScreenRegionGrabber> grabber_;
    ScrollStitcher stitcher_;  // 仅工作线程与 worker join 后的主线程访问
    QTimer capture_timer_;
    QTimer scroll_timer_;
    QPointer<RegionFrame> frame_;
    QPointer<QWidget> panel_;
    QLabel* preview_ = nullptr;
    QLabel* size_label_ = nullptr;
    QLabel* status_ = nullptr;
    QPushButton* auto_button_ = nullptr;

    std::mutex queue_mutex_;
    std::condition_variable queue_cv_;
    std::deque<std::vector<std::uint32_t>> pending_frames_;
    bool stop_flag_ = false;
    bool drain_flag_ = false;
    std::thread worker_;

    int still_ticks_ = 0;          // 自动滚动时连续多少次没有新内容（多半是到底了）
    int auto_recover_tries_ = 0;   // 自动滚动遇到 Lost 时轻微回滚自愈的次数
    int auto_wheel_delta_ = 120;   // 根据页面滚幅自适应微调每次滚轮增量
    int stitched_steps_ = 0;       // 成功接上的滚动次数（让用户感知每次滚动都立刻响应）
    QElapsedTimer preview_clock_;  // 工作线程侧控制预览生成节流
    bool done_ = false;
};

}  // namespace mp::ui
