#include "flat_slider.h"

#include <QLabel>
#include <QMouseEvent>
#include <QPainter>

#include <algorithm>
#include <cmath>

#include "theme.h"

namespace mp::ui {

namespace {
constexpr qreal kHandleRadius = 6.5;      // 悬停时出现的圆形手柄半径
constexpr qreal kTrackHeight = 4.0;       // 平时的轨道粗细
constexpr qreal kTrackHeightHover = 6.0;  // 悬停/拖动时的轨道粗细
constexpr int kWidgetHeight = 20;
constexpr int kTipGap = 6;                // 提示气泡和滑块之间的距离
}  // namespace

FlatSlider::FlatSlider(QWidget* parent) : QSlider(Qt::Horizontal, parent) {
    setFocusPolicy(Qt::NoFocus);  // 不抢键盘焦点，方向键留给快进快退
    setMouseTracking(true);       // 不按键移动也要收到事件（悬停提示）
    setCursor(Qt::PointingHandCursor);
}

void FlatSlider::set_hover_text(std::function<QString(int value)> formatter) { hover_text_ = std::move(formatter); }

QSize FlatSlider::sizeHint() const { return {160, kWidgetHeight}; }

QSize FlatSlider::minimumSizeHint() const { return {40, kWidgetHeight}; }

QRectF FlatSlider::track_rect() const {
    return {kHandleRadius, 0.0, std::max(1.0, width() - 2 * kHandleRadius), static_cast<qreal>(height())};
}

qreal FlatSlider::position_of(int value) const {
    const QRectF track = track_rect();
    const double range = static_cast<double>(maximum()) - minimum();
    const double ratio = range > 0 ? (static_cast<double>(value) - minimum()) / range : 0.0;
    return track.left() + std::clamp(ratio, 0.0, 1.0) * track.width();
}

int FlatSlider::value_at(qreal x) const {
    const QRectF track = track_rect();
    const double ratio = std::clamp((x - track.left()) / track.width(), 0.0, 1.0);
    const double range = static_cast<double>(maximum()) - minimum();
    return minimum() + static_cast<int>(std::lround(ratio * range));
}

void FlatSlider::set_buffered(int value) {
    if (value != buffered_) {
        buffered_ = value;
        update();
    }
}

void FlatSlider::paintEvent(QPaintEvent* /*event*/) {
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setPen(Qt::NoPen);

    const bool hot = isEnabled() && (hovered_ || dragging_);
    const qreal h = hot ? kTrackHeightHover : kTrackHeight;
    const QRectF full = track_rect();
    const QRectF track(full.left(), (height() - h) / 2.0, full.width(), h);
    const qreal radius = h / 2.0;

    // 轨道底色
    painter.setBrush(QColor(255, 255, 255, isEnabled() ? 46 : 22));
    painter.drawRoundedRect(track, radius, radius);

    // 缓存进度（网络视频）：从开头到缓存到的地方画亮一些，已播放的蓝色盖在它上面
    if (buffered_ > minimum() && isEnabled()) {
        const qreal end = position_of(buffered_);
        painter.setBrush(QColor(255, 255, 255, 90));
        painter.drawRoundedRect(QRectF(track.left(), track.top(), std::max(h, end - track.left()), h), radius, radius);
    }

    const qreal x = position_of(value());
    // 进度条悬停时，把"当前位置到鼠标处"那段提亮，提示点下去会跳到哪
    if (hot && !dragging_ && hover_text_ && hover_x_ > x) {
        const qreal end = std::clamp(hover_x_, track.left(), track.right());
        painter.setBrush(QColor(255, 255, 255, 40));
        painter.drawRoundedRect(QRectF(track.left(), track.top(), end - track.left(), h), radius, radius);
    }

    // 已播放 / 当前值部分
    painter.setBrush(isEnabled() ? theme::kAccent : theme::kTextDisabled);
    painter.drawRoundedRect(QRectF(track.left(), track.top(), std::max(h, x - track.left()), h), radius, radius);

    if (hot) {
        painter.setBrush(Qt::white);
        painter.drawEllipse(QPointF(x, height() / 2.0), kHandleRadius, kHandleRadius);
    }
}

void FlatSlider::show_hover_text(qreal x) {
    if (!hover_text_ || !isEnabled()) {
        hide_hover_text();
        return;
    }
    QWidget* host = window();
    if (tip_ == nullptr) {
        tip_ = new QLabel(host);
        tip_->setAttribute(Qt::WA_TransparentForMouseEvents);  // 不挡鼠标，否则又会触发"离开"
        tip_->setStyleSheet(QStringLiteral(
            "QLabel { background: rgba(0, 0, 0, 210); color: white; border-radius: 4px; padding: 3px 8px; }"));
    }
    tip_->setText(hover_text_(value_at(x)));
    tip_->adjustSize();
    // 气泡水平居中在鼠标处、贴着滑块上沿，且不超出窗口左右边界
    QPoint pos = mapTo(host, QPoint(static_cast<int>(x) - tip_->width() / 2, -tip_->height() - kTipGap));
    pos.setX(std::clamp(pos.x(), 0, std::max(0, host->width() - tip_->width())));
    tip_->move(pos);
    tip_->raise();
    tip_->show();
}

void FlatSlider::hide_hover_text() {
    if (tip_ != nullptr) {
        tip_->hide();
    }
}

void FlatSlider::mousePressEvent(QMouseEvent* event) {
    if (event->button() != Qt::LeftButton || !isEnabled()) {
        QSlider::mousePressEvent(event);
        return;
    }
    dragging_ = true;
    setValue(value_at(event->position().x()));
    update();
    event->accept();
}

void FlatSlider::mouseMoveEvent(QMouseEvent* event) {
    hover_x_ = event->position().x();
    if (dragging_) {
        setValue(value_at(hover_x_));
    }
    show_hover_text(hover_x_);
    update();
    event->accept();
}

void FlatSlider::mouseReleaseEvent(QMouseEvent* event) {
    if (!dragging_ || event->button() != Qt::LeftButton) {
        QSlider::mouseReleaseEvent(event);
        return;
    }
    dragging_ = false;
    setValue(value_at(event->position().x()));
    emit released(value());
    update();
    event->accept();
}

void FlatSlider::wheelEvent(QWheelEvent* event) {
    if (!wheel_enabled_) {
        event->ignore();  // 交给父控件处理
        return;
    }
    QSlider::wheelEvent(event);
}

void FlatSlider::enterEvent(QEnterEvent* event) {
    hovered_ = true;
    update();
    QSlider::enterEvent(event);
}

void FlatSlider::leaveEvent(QEvent* event) {
    hovered_ = false;
    hover_x_ = -1.0;
    hide_hover_text();
    update();
    QSlider::leaveEvent(event);
}

void FlatSlider::hideEvent(QHideEvent* event) {
    hovered_ = false;
    hover_x_ = -1.0;
    hide_hover_text();
    QSlider::hideEvent(event);
}

}  // namespace mp::ui
