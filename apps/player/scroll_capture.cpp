#include "scroll_capture.h"

#if defined(_WIN32)
#include <windows.h>
#elif defined(__APPLE__)
#include "mac_window_util.h"
#endif

#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QMetaObject>
#include <QPixmap>
#include <QPushButton>
#include <QScreen>
#include <QStyle>
#include <QVBoxLayout>
#include <QtMath>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <span>

#include "region_frame.h"
#include "screen_snapshot.h"
#include "theme.h"

namespace mp::ui {

namespace {

constexpr int kCaptureIntervalMs = 33;     // ~30 FPS 高敏采样：滚轮快速滚动或平滑动画中也能抓住足够重叠
constexpr int kMaxPendingFrames = 4;       // 后台待拼队列上限：防止极端慢场景堆积延迟
constexpr int kScrollBaseIntervalMs = 115; // 自动滚动基础节拍，随页面实际滚幅自适应微调
constexpr int kScrollSlowIntervalMs = 175;
constexpr int kStillTicksAtEnd = 36;       // 自动滚动连续 ~1.2 秒无新内容判定已滚到底
constexpr int kMaxAutoRecoverTries = 3;    // 自动滚动偶发 Lost 时自动轻微回滚找回重叠的最多尝试次数
constexpr int kPanelWidth = 220;           // 控制面板宽度（逻辑像素）
constexpr int kPreviewWidth = 196;         // 预览图宽度（逻辑像素）
constexpr int kPreviewHeight = 300;        // 预览最多这么高：长图只显示框当前所在的那一段
constexpr int kPreviewIntervalMs = 140;    // 预览图在后台线程异步生成，每 140 毫秒最多刷一次
constexpr int kStatusLines = 3;            // 状态提示最多三行
constexpr double kInchesPerMeter = 39.37007874015748;  // 1 米 = 39.3701 英寸，用于设置 QImage 物理 DPI 元数据
constexpr int kWheelStep = 120;                        // 跨平台标准一格滚轮增量（对齐 Windows WHEEL_DELTA）

void inject_scroll_wheel(int delta) {
#if defined(_WIN32)
    INPUT input{};
    input.type = INPUT_MOUSE;
    input.mi.dwFlags = MOUSEEVENTF_WHEEL;
    input.mi.mouseData = static_cast<DWORD>(delta);
    SendInput(1, &input, sizeof(input));
#elif defined(__APPLE__)
    mac_inject_scroll_wheel(delta);
#else
    (void)delta;
#endif
}

}  // namespace

ScrollCaptureController::ScrollCaptureController(const QRect& region, QObject* parent)
    : QObject(parent),
      region_(region),
      grabber_(std::make_unique<ScreenRegionGrabber>(region)),
      stitcher_(region.width(), region.height()) {
    if (QScreen* screen = screen_at_physical(region_.center())) {
        screen_dpr_ = screen->devicePixelRatio();
    }
    capture_timer_.setInterval(kCaptureIntervalMs);
    connect(&capture_timer_, &QTimer::timeout, this, &ScrollCaptureController::grab_tick);
    scroll_timer_.setInterval(kScrollBaseIntervalMs);
    connect(&scroll_timer_, &QTimer::timeout, this, &ScrollCaptureController::scroll_step);
}

ScrollCaptureController::~ScrollCaptureController() {
    capture_timer_.stop();
    scroll_timer_.stop();
    stop_worker(false);
    delete frame_.data();
    delete panel_.data();
}

void ScrollCaptureController::start() {
    frame_ = new RegionFrame(region_, theme::kAccent);
    exclude_from_capture(frame_);
    frame_->show();
    build_panel();
    preview_clock_.start();
    worker_ = std::thread(&ScrollCaptureController::worker_loop, this);
    grab_tick();  // 立刻抓下第一帧
    capture_timer_.start();
}

void ScrollCaptureController::build_panel() {
    auto* panel = new QFrame(nullptr, Qt::Window | Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint | Qt::Tool);
    panel->setObjectName(QStringLiteral("capturePanel"));
    // 不抢焦点：焦点要留在被滚动的那个程序上
    panel->setAttribute(Qt::WA_ShowWithoutActivating);
    panel->setFixedWidth(kPanelWidth);
    auto* layout = new QVBoxLayout(panel);
    layout->setContentsMargins(12, 10, 12, 12);
    layout->setSpacing(8);
    auto* title = new QLabel(QStringLiteral("长截图"), panel);
    QFont bold = title->font();
    bold.setBold(true);
    title->setFont(bold);
    layout->addWidget(title);
    status_ = new QLabel(panel);
    status_->setWordWrap(true);
    status_->setProperty("secondary", true);
    status_->setAlignment(Qt::AlignLeft | Qt::AlignTop);
    // 提示最长三行：先把高度留够。面板是独立的小窗口，提示变长时不会自己长高，文字会挤到预览图上
    status_->setFixedHeight(status_->fontMetrics().lineSpacing() * kStatusLines + 2);
    layout->addWidget(status_);
    preview_ = new QLabel(panel);
    preview_->setFixedSize(kPreviewWidth, kPreviewHeight);
    preview_->setAlignment(Qt::AlignHCenter | Qt::AlignBottom);
    preview_->setObjectName(QStringLiteral("capturePreview"));
    layout->addWidget(preview_);
    size_label_ = new QLabel(panel);
    size_label_->setProperty("secondary", true);
    layout->addWidget(size_label_);

    auto_button_ = new QPushButton(QStringLiteral("自动滚动"), panel);
    auto_button_->setToolTip(QStringLiteral("把鼠标移到框中间，自适应速度往下滚，滚到底会自动停止"));
    connect(auto_button_, &QPushButton::clicked, this, [this] { set_auto_scroll(!scroll_timer_.isActive()); });
    layout->addWidget(auto_button_);
    auto* row = new QHBoxLayout();
    row->setSpacing(8);
    auto* done = new QPushButton(QStringLiteral("完成"), panel);
    done->setProperty("primary", true);
    connect(done, &QPushButton::clicked, this, [this] { finish(true); });
    auto* cancel = new QPushButton(QStringLiteral("取消"), panel);
    connect(cancel, &QPushButton::clicked, this, [this] { finish(false); });
    row->addWidget(done, 1);
    row->addWidget(cancel, 1);
    layout->addLayout(row);

    QScreen* screen = screen_at_physical(region_.center());
    panel->setScreen(screen);
    if (screen != nullptr) {
        screen_dpr_ = screen->devicePixelRatio();
    }
    panel->adjustSize();
    panel->move(place_beside(region_, panel->size()));
    exclude_from_capture(panel);  // 就算只能摆在选区里，也不会被拍进长图
    panel->show();
    panel_ = panel;
}

void ScrollCaptureController::grab_tick() {
    if (done_) {
        return;
    }
    {
        std::lock_guard lock(queue_mutex_);
        if (static_cast<int>(pending_frames_.size()) >= kMaxPendingFrames) {
            return;  // 后台还在拼前几帧，先不堆积，等下一拍再抓
        }
    }
    std::vector<std::uint32_t> frame;
    if (!grabber_->grab(frame)) {
        return;
    }
    {
        std::lock_guard lock(queue_mutex_);
        pending_frames_.push_back(std::move(frame));
    }
    queue_cv_.notify_one();
}

void ScrollCaptureController::worker_loop() {
    for (;;) {
        std::vector<std::uint32_t> frame;
        {
            std::unique_lock lock(queue_mutex_);
            queue_cv_.wait(lock, [this] { return stop_flag_ || !pending_frames_.empty(); });
            if (stop_flag_ && (!drain_flag_ || pending_frames_.empty())) {
                return;
            }
            if (pending_frames_.empty()) {
                continue;
            }
            frame = std::move(pending_frames_.front());
            pending_frames_.pop_front();
        }

        const ScrollStitcher::Result result =
            stitcher_.add_frame(std::span<const std::uint32_t>(frame.data(), frame.size()), region_.width());
        FrameUpdate update;
        update.result = result;
        update.width = stitcher_.width();
        update.height = stitcher_.height();
        update.last_shift = stitcher_.last_shift();
        update.upward = stitcher_.last_shift() < 0;

        const bool force_preview = (result == ScrollStitcher::Result::First || result == ScrollStitcher::Result::Full);
        if (force_preview ||
            (result == ScrollStitcher::Result::Appended && preview_clock_.elapsed() >= kPreviewIntervalMs)) {
            preview_clock_.restart();
            update.preview = make_preview_image(update.upward);
        }

        // 切回主线程更新预览、尺寸和状态（若已开始停止则不再入队 UI 更新）
        bool stopping = false;
        {
            std::lock_guard lock(queue_mutex_);
            stopping = stop_flag_;
        }
        if (!stopping) {
            QMetaObject::invokeMethod(
                this, [this, update = std::move(update)] { on_frame_processed(update); }, Qt::QueuedConnection);
        }
        if (result == ScrollStitcher::Result::Full) {
            // 已到达最大高度，不再继续消耗后续帧
            std::lock_guard lock(queue_mutex_);
            pending_frames_.clear();
        }
    }
}

void ScrollCaptureController::stop_worker(bool drain) {
    {
        std::lock_guard lock(queue_mutex_);
        stop_flag_ = true;
        drain_flag_ = drain;
        if (!drain) {
            pending_frames_.clear();
        }
    }
    queue_cv_.notify_all();
    if (worker_.joinable()) {
        worker_.join();
    }
}

QImage ScrollCaptureController::make_preview_image(bool upward) const {
    const int width = stitcher_.width();
    const int height = stitcher_.height();
    if (width <= 0 || height <= 0) {
        return {};
    }
    const qreal dpr = std::max<qreal>(1.0, screen_dpr_);
    const int rows = std::min(height, static_cast<int>(std::ceil(static_cast<qreal>(kPreviewHeight) * width /
                                                                  kPreviewWidth)));
    const int start = std::clamp(upward ? stitcher_.view_top() : stitcher_.view_top() + region_.height() - rows, 0,
                                 height - rows);
    const auto* data = reinterpret_cast<const uchar*>(stitcher_.pixels().data() +
                                                      static_cast<std::size_t>(start) * static_cast<std::size_t>(width));
    const QImage tail(data, width, rows, width * 4, QImage::Format_RGB32);
    QImage scaled = tail.scaledToWidth(qRound(kPreviewWidth * dpr), Qt::SmoothTransformation);
    scaled.setDevicePixelRatio(dpr);
    return scaled;
}

void ScrollCaptureController::on_frame_processed(const FrameUpdate& update) {
    if (done_) {
        return;
    }
    if (!update.preview.isNull() && preview_ != nullptr) {
        preview_->setAlignment(Qt::AlignHCenter | (update.upward ? Qt::AlignTop : Qt::AlignBottom));
        QPixmap pixmap = QPixmap::fromImage(update.preview);
        pixmap.setDevicePixelRatio(update.preview.devicePixelRatio());
        preview_->setPixmap(pixmap);
    }
    if (size_label_ != nullptr && update.width > 0 && update.height > 0) {
        size_label_->setText(stitched_steps_ > 0
                                 ? QStringLiteral("%1 × %2 像素 · 已拼接 %3 次")
                                       .arg(update.width)
                                       .arg(update.height)
                                       .arg(stitched_steps_)
                                 : QStringLiteral("%1 × %2 像素").arg(update.width).arg(update.height));
    }

    switch (update.result) {
        case ScrollStitcher::Result::First:
            set_status(QStringLiteral("在框里上下滚动鼠标滚轮：往下滚接在下面，往上滚接在上面"));
            break;
        case ScrollStitcher::Result::Appended: {
            still_ticks_ = 0;
            auto_recover_tries_ = 0;
            if (update.last_shift != 0) {
                ++stitched_steps_;
                if (size_label_ != nullptr) {
                    size_label_->setText(QStringLiteral("%1 × %2 像素 · 已拼接 %3 次")
                                             .arg(update.width)
                                             .arg(update.height)
                                             .arg(stitched_steps_));
                }
            }
            // 自适应自动滚动速度：如果一拍滚幅超过选区高度的 32%，降到半格并放缓节拍，避免滚过头丢失重叠
            if (scroll_timer_.isActive()) {
                const int moved = std::abs(update.last_shift);
                if (moved > region_.height() * 32 / 100) {
                    auto_wheel_delta_ = kWheelStep / 2;
                    scroll_timer_.setInterval(kScrollSlowIntervalMs);
                } else if (moved > 0 && moved < region_.height() / 8) {
                    auto_wheel_delta_ = kWheelStep;
                    scroll_timer_.setInterval(kScrollBaseIntervalMs);
                }
            }
            set_status(QStringLiteral("已接上，继续上下滚；都拍到了点\"完成\""));
            break;
        }
        case ScrollStitcher::Result::NoChange:
            if (scroll_timer_.isActive() && ++still_ticks_ >= kStillTicksAtEnd) {
                set_auto_scroll(false);
                set_status(QStringLiteral("好像已经滚到底了，点\"完成\""));
            }
            break;
        case ScrollStitcher::Result::Lost:
            if (scroll_timer_.isActive() && auto_recover_tries_ < kMaxAutoRecoverTries) {
                // 自动滚动偶发滚快一步：轻轻往回滚半格尝试自动接回，同时放慢后续滚动步幅
                ++auto_recover_tries_;
                auto_wheel_delta_ = kWheelStep / 2;
                scroll_timer_.setInterval(kScrollSlowIntervalMs);
                inject_scroll_wheel(kWheelStep / 2);
                set_status(QStringLiteral("正在微调回滚对齐…"), true);
            } else {
                set_status(QStringLiteral("这一下没接上：滚得太快、或者画面剧烈变化。往回滚一点即可继续"), true);
            }
            break;
        case ScrollStitcher::Result::Full:
            set_auto_scroll(false);
            capture_timer_.stop();
            set_status(QStringLiteral("已经很长了（到达上限），点\"完成\""), true);
            break;
    }
}

void ScrollCaptureController::scroll_step() {
    // 若鼠标被移出选区外，先不盲目发滚轮事件，避免误滚旁边窗口
    if (!region_.contains(cursor_physical_pos())) {
        set_cursor_physical_pos(region_.center());
    }
    inject_scroll_wheel(-auto_wheel_delta_);
}

void ScrollCaptureController::set_auto_scroll(bool on) {
    if (on) {
        set_cursor_physical_pos(region_.center());
        still_ticks_ = 0;
        auto_recover_tries_ = 0;
        auto_wheel_delta_ = kWheelStep;
        scroll_timer_.setInterval(kScrollBaseIntervalMs);
        scroll_timer_.start();
        auto_button_->setText(QStringLiteral("停止滚动"));
    } else {
        scroll_timer_.stop();
        auto_button_->setText(QStringLiteral("自动滚动"));
    }
}

void ScrollCaptureController::set_status(const QString& text, bool warning) {
    if (status_ == nullptr) {
        return;
    }
    status_->setText(text);
    if (status_->property("error").toBool() != warning) {
        status_->setProperty("error", warning);
        status_->setProperty("secondary", !warning);
        // 动态属性变了要重新套一次样式表，颜色才会变
        status_->style()->unpolish(status_);
        status_->style()->polish(status_);
    }
}

QImage ScrollCaptureController::result_image() const {
    QImage image(stitcher_.width(), stitcher_.height(), QImage::Format_RGB32);
    if (image.isNull()) {
        return {};
    }
    for (int y = 0; y < stitcher_.height(); ++y) {
        std::memcpy(image.scanLine(y),
                    stitcher_.pixels().data() + static_cast<std::size_t>(y) * static_cast<std::size_t>(stitcher_.width()),
                    static_cast<std::size_t>(stitcher_.width()) * 4);
    }
    // 写入与该屏幕一致的物理 DPI 元数据（保留 100% 物理像素，不缩放像素，只在文档排版时按实际视觉尺寸呈现）
    const int dpm = qRound(96.0 * std::max<qreal>(1.0, screen_dpr_) * kInchesPerMeter);
    image.setDotsPerMeterX(dpm);
    image.setDotsPerMeterY(dpm);
    return image;
}

void ScrollCaptureController::finish(bool accept) {
    if (done_) {
        return;
    }
    done_ = true;
    capture_timer_.stop();
    scroll_timer_.stop();
    if (accept) {
        // 点"完成"前最后再抓一帧并等后台线程拼完残余队列，不丢最后一下滚动
        std::vector<std::uint32_t> last_frame;
        if (grabber_->grab(last_frame)) {
            std::lock_guard lock(queue_mutex_);
            pending_frames_.push_back(std::move(last_frame));
        }
        stop_worker(true);
    } else {
        stop_worker(false);
    }
    const QImage image = accept ? result_image() : QImage();
    if (frame_) {
        frame_->hide();
    }
    if (panel_) {
        panel_->hide();
    }
    emit finished(image, region_);
    deleteLater();
}

}  // namespace mp::ui
