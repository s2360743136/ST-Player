#include "image_view.h"

#include <QIODevice>
#include <QMouseEvent>
#include <QMovie>
#include <QPainter>
#include <QResizeEvent>
#include <QTransform>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>

#include "theme.h"

namespace mp::ui {

namespace {

constexpr double kZoomStep = 1.25;     // 按钮、滚轮一格的缩放倍数
constexpr double kMaxZoom = 32.0;      // 最大 3200%：看清单个像素
constexpr double kMinZoomFloor = 0.1;  // 最小缩到 10%（"适应窗口"比这还小时以它为准）
constexpr int kWheelNotch = 120;       // 普通鼠标滚轮一格的增量；触摸板的小增量按比例算
constexpr int kSmoothDelayMs = 150;
// 放大到 300% 以上改用最近邻插值：看得清一个个像素，平滑插值反而糊成一片
constexpr double kPixelatedZoom = 3.0;

}  // namespace

ImageView::ImageView(QWidget* parent) : QWidget(parent) {
    setMouseTracking(true);                 // 主窗口全屏时靠鼠标移动唤出控制栏
    setAttribute(Qt::WA_OpaquePaintEvent);  // 每次都整块重画，省掉 Qt 先填一遍背景
    smooth_timer_.setSingleShot(true);
    smooth_timer_.setInterval(kSmoothDelayMs);
    connect(&smooth_timer_, &QTimer::timeout, this, [this] {
        // 只在缩小显示时预先缩好；放大时直接画原图（Qt 只算看得见的那部分），不该生成一张巨图
        if (rotated_.isNull() || zoom_ >= 1.0 || animated()) {
            scaled_ = QImage();
            return;
        }
        const QSize target(std::max(1, static_cast<int>(std::lround(rotated_.width() * zoom_))),
                           std::max(1, static_cast<int>(std::lround(rotated_.height() * zoom_))));
        scaled_ = rotated_.scaled(target, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
        scaled_.setDevicePixelRatio(devicePixelRatioF());  // 按逻辑像素画时正好一个图片像素对一个屏幕像素
        scaled_zoom_ = zoom_;
        update();
    });
}

ImageView::~ImageView() = default;

void ImageView::set_image(const QImage& image) {
    if (movie_) {
        movie_->stop();
    }
    movie_.reset();  // 先删动画再删它读的数据
    movie_device_.reset();
    set_frame(image, true);
}

bool ImageView::set_animation(std::unique_ptr<QIODevice> device) {
    auto movie = std::make_unique<QMovie>(device.get());
    // frameCount() 为 0 表示格式不知道总帧数（照样能播）；只有 1 帧就当静态图显示
    if (!movie->isValid() || movie->frameCount() == 1) {
        return false;
    }
    if (movie_) {
        movie_->stop();
    }
    movie_.reset();
    movie_device_ = std::move(device);
    movie_ = std::move(movie);
    // 收到的第一帧当新图（适应窗口），之后的帧保持当前缩放和位置。
    // 不能先 jumpToFrame(0) 取第一帧再 start()：start() 会接着读"下一帧"，第一帧就一闪而过了
    awaiting_first_frame_ = true;
    connect(movie_.get(), &QMovie::frameChanged, this, [this](int) {
        const bool first = awaiting_first_frame_;
        awaiting_first_frame_ = false;
        set_frame(movie_->currentImage(), first);
    });
    movie_->start();  // 同步读出第一帧并发出 frameChanged
    if (awaiting_first_frame_) {
        // 第一帧都读不出来（文件坏了）：交给调用方按静态图再试
        movie_.reset();
        movie_device_.reset();
        return false;
    }
    return true;
}

void ImageView::clear() {
    if (movie_) {
        movie_->stop();
    }
    movie_.reset();
    movie_device_.reset();
    source_ = QImage();
    rotated_ = QImage();
    scaled_ = QImage();
    smooth_timer_.stop();
    dragging_ = false;
    rotation_ = 0;
    update_cursor();
    update();
}

void ImageView::set_frame(const QImage& frame, bool new_image) {
    // 转成预乘透明度的格式再画：QPainter 画这种格式最快；已经是这种格式时不会复制
    source_ = frame.convertToFormat(QImage::Format_ARGB32_Premultiplied);
    if (new_image) {
        rotation_ = 0;  // 换了一张图就从不旋转开始
    }
    rebuild_rotated();
    if (new_image) {
        fit_ = true;
        zoom_ = fit_zoom();
        center_ = QPointF(rotated_.width() / 2.0, rotated_.height() / 2.0);
        emit zoom_changed(zoom_, false);
    } else {
        clamp_center();  // 动图的下一帧：尺寸一般不变，保持当前缩放和位置
    }
    scaled_ = QImage();
    if (!animated()) {
        smooth_timer_.start();
    }
    update_cursor();
    update();
}

void ImageView::rebuild_rotated() {
    if (source_.isNull() || rotation_ == 0) {
        rotated_ = source_;  // 不旋转时共用同一份像素，不复制
        return;
    }
    QTransform transform;
    transform.rotate(90.0 * rotation_);
    rotated_ = source_.transformed(transform);  // 90 度的整数倍，像素原样搬，没有插值损失
}

double ImageView::fit_zoom() const {
    if (rotated_.isNull() || width() <= 0 || height() <= 0) {
        return 1.0;
    }
    const qreal dpr = devicePixelRatioF();
    const double zx = width() * dpr / rotated_.width();
    const double zy = height() * dpr / rotated_.height();
    return std::min({zx, zy, 1.0});  // 小图不放大
}

void ImageView::set_zoom(double zoom, QPointF anchor, bool by_user) {
    if (rotated_.isNull()) {
        return;
    }
    zoom = std::clamp(zoom, std::min(fit_zoom(), kMinZoomFloor), kMaxZoom);
    const qreal dpr = devicePixelRatioF();
    const QPointF widget_center(width() / 2.0, height() / 2.0);
    // 缩放前锚点下是图片上的哪一点，缩放后还让这一点留在锚点下：鼠标指着哪里就放大哪里
    const QPointF under = center_ + (anchor - widget_center) * dpr / zoom_;
    zoom_ = zoom;
    center_ = under - (anchor - widget_center) * dpr / zoom_;
    fit_ = false;
    clamp_center();
    smooth_timer_.start();
    update_cursor();
    update();
    emit zoom_changed(zoom_, by_user);
}

void ImageView::zoom_in() { set_zoom(zoom_ * kZoomStep, QPointF(width() / 2.0, height() / 2.0), true); }

void ImageView::zoom_out() { set_zoom(zoom_ / kZoomStep, QPointF(width() / 2.0, height() / 2.0), true); }

void ImageView::show_actual_size() { set_zoom(1.0, QPointF(width() / 2.0, height() / 2.0), true); }

void ImageView::fit_to_window() {
    if (rotated_.isNull()) {
        return;
    }
    fit_ = true;
    zoom_ = fit_zoom();
    center_ = QPointF(rotated_.width() / 2.0, rotated_.height() / 2.0);
    smooth_timer_.start();
    update_cursor();
    update();
    emit zoom_changed(zoom_, true);
}

void ImageView::rotate(int quarter_turns) {
    if (source_.isNull()) {
        return;
    }
    rotation_ = ((rotation_ + quarter_turns) % 4 + 4) % 4;
    rebuild_rotated();
    // 转过以后宽高互换，原来的观察点没有意义了：回到图片中心；"适应窗口"时按新宽高重新适应
    center_ = QPointF(rotated_.width() / 2.0, rotated_.height() / 2.0);
    if (fit_) {
        zoom_ = fit_zoom();
    }
    clamp_center();
    scaled_ = QImage();
    smooth_timer_.start();
    update_cursor();
    update();
    emit zoom_changed(zoom_, false);
}

void ImageView::clamp_center() {
    if (rotated_.isNull()) {
        return;
    }
    const qreal dpr = devicePixelRatioF();
    const auto clamp_axis = [this, dpr](double center, double image_extent, double view_logical) {
        const double shown = image_extent * zoom_;  // 设备像素
        const double view = view_logical * dpr;
        if (shown <= view) {
            return image_extent / 2.0;  // 比窗口小：居中，不能拖
        }
        const double half = view / zoom_ / 2.0;  // 窗口的一半能装下多少图片像素
        return std::clamp(center, half, image_extent - half);
    };
    center_.setX(clamp_axis(center_.x(), rotated_.width(), width()));
    center_.setY(clamp_axis(center_.y(), rotated_.height(), height()));
}

QSizeF ImageView::displayed_size() const {
    const qreal dpr = devicePixelRatioF();
    return QSizeF(rotated_.width() * zoom_ / dpr, rotated_.height() * zoom_ / dpr);
}

QPointF ImageView::image_origin() const {
    const qreal dpr = devicePixelRatioF();
    const QPointF origin = QPointF(width() / 2.0, height() / 2.0) - center_ * zoom_ / dpr;
    // 对齐到屏幕像素：100% 时落在半个像素上会被重新采样，整张图都发虚
    return QPointF(std::round(origin.x() * dpr) / dpr, std::round(origin.y() * dpr) / dpr);
}

bool ImageView::draggable() const {
    if (rotated_.isNull()) {
        return false;
    }
    const QSizeF shown = displayed_size();
    return shown.width() > width() + 0.5 || shown.height() > height() + 0.5;
}

void ImageView::update_cursor() {
    if (dragging_) {
        setCursor(Qt::ClosedHandCursor);
    } else if (draggable()) {
        setCursor(Qt::OpenHandCursor);
    } else {
        unsetCursor();
    }
}

void ImageView::paintEvent(QPaintEvent* /*event*/) {
    QPainter painter(this);
    painter.fillRect(rect(), theme::kWindow);
    if (rotated_.isNull()) {
        return;
    }
    const QPointF origin = image_origin();
    if (!scaled_.isNull() && scaled_zoom_ == zoom_) {
        painter.drawImage(origin, scaled_);
        return;
    }
    painter.setRenderHint(QPainter::SmoothPixmapTransform, zoom_ < kPixelatedZoom);
    painter.drawImage(QRectF(origin, displayed_size()), rotated_);
}

void ImageView::resizeEvent(QResizeEvent* event) {
    QWidget::resizeEvent(event);
    if (rotated_.isNull()) {
        return;
    }
    if (fit_) {
        const double fitted = fit_zoom();
        if (fitted != zoom_) {
            zoom_ = fitted;
            scaled_ = QImage();
            emit zoom_changed(zoom_, false);
        }
        center_ = QPointF(rotated_.width() / 2.0, rotated_.height() / 2.0);
    }
    clamp_center();
    smooth_timer_.start();
    update_cursor();
}

void ImageView::wheelEvent(QWheelEvent* event) {
    const int delta = event->angleDelta().y();
    if (rotated_.isNull() || delta == 0) {
        event->ignore();
        return;
    }
    // 一格放大 25%；触摸板一次滚动的增量很小，按比例缩放，手感是连续的
    set_zoom(zoom_ * std::pow(kZoomStep, static_cast<double>(delta) / kWheelNotch), event->position(), true);
    event->accept();
}

void ImageView::mousePressEvent(QMouseEvent* event) {
    if (event->button() == Qt::LeftButton && draggable()) {
        dragging_ = true;
        drag_start_ = event->position();
        drag_center_ = center_;
        update_cursor();
        event->accept();
        return;
    }
    QWidget::mousePressEvent(event);
}

void ImageView::mouseMoveEvent(QMouseEvent* event) {
    if (dragging_) {
        center_ = drag_center_ - (event->position() - drag_start_) * devicePixelRatioF() / zoom_;
        clamp_center();
        update();
        event->accept();
        return;
    }
    QWidget::mouseMoveEvent(event);
}

void ImageView::showEvent(QShowEvent* event) {
    QWidget::showEvent(event);
    if (movie_ && movie_->state() == QMovie::Paused) {
        movie_->setPaused(false);
    }
}

void ImageView::hideEvent(QHideEvent* event) {
    QWidget::hideEvent(event);
    if (movie_ && movie_->state() == QMovie::Running) {
        movie_->setPaused(true);
    }
}

void ImageView::mouseReleaseEvent(QMouseEvent* event) {
    if (dragging_ && event->button() == Qt::LeftButton) {
        dragging_ = false;
        update_cursor();
        event->accept();
        return;
    }
    QWidget::mouseReleaseEvent(event);
}

}  // namespace mp::ui
