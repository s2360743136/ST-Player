#include "overlays.h"

#include <QFontMetrics>
#include <QPainter>

#include <algorithm>

#include "theme.h"

namespace mp::ui {

namespace {

constexpr int kOsdMargin = 16;         // 提示框离画面边缘的距离
constexpr int kOsdPaddingX = 14;
constexpr int kOsdPaddingY = 8;
constexpr int kStatusWidthMin = 220;
constexpr int kStatusWidthMax = 520;
constexpr int kSpinnerRadius = 14;
constexpr int kSpinIntervalMs = 16;    // 约 60fps
constexpr int kSpinStepDegrees = 8;
const QColor kBubble(0, 0, 0, 170);    // 半透明黑底，任何画面上都看得清

QFont osd_font(const QFont& base) {
    QFont font = base;
    font.setPixelSize(15);
    font.setWeight(QFont::Medium);
    return font;
}

}  // namespace

// ============================================================================
// OsdLabel
// ============================================================================

OsdLabel::OsdLabel(QWidget* parent) : QWidget(parent) {
    setAttribute(Qt::WA_TransparentForMouseEvents);  // 鼠标穿透到下面的视频
    setAttribute(Qt::WA_NoSystemBackground);
    setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Maximum);
    hide_timer_.setSingleShot(true);
    connect(&hide_timer_, &QTimer::timeout, this, &QWidget::hide);
    hide();
}

void OsdLabel::show_message(const QString& text, int duration_ms) {
    text_ = text;
    updateGeometry();  // 文字变长变短时让布局重新算尺寸
    show();
    raise();
    update();
    hide_timer_.start(duration_ms);
}

QSize OsdLabel::sizeHint() const {
    const QFontMetrics metrics(osd_font(font()));
    int width = metrics.horizontalAdvance(text_) + 2 * kOsdPaddingX + kOsdMargin;
    // 小屏摸鱼窗口很窄：提示框宽度不超过父画面区，避免长提示把小屏撑大
    if (const QWidget* parent = parentWidget(); parent != nullptr && parent->width() > 0) {
        width = std::min(width, std::max(80, parent->width() - kOsdMargin));
    }
    return {width, metrics.height() + 2 * kOsdPaddingY + kOsdMargin};
}

void OsdLabel::paintEvent(QPaintEvent* /*event*/) {
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    const QRectF bubble(kOsdMargin, kOsdMargin, width() - kOsdMargin, height() - kOsdMargin);
    painter.setPen(Qt::NoPen);
    painter.setBrush(kBubble);
    painter.drawRoundedRect(bubble, 8, 8);
    painter.setPen(Qt::white);
    const QFont f = osd_font(font());
    painter.setFont(f);
    const int avail = std::max(10, static_cast<int>(bubble.width()) - 2 * kOsdPaddingX);
    const QString shown = QFontMetrics(f).elidedText(text_, Qt::ElideRight, avail);
    painter.drawText(bubble, Qt::AlignCenter, shown);
}

// ============================================================================
// StatusOverlay
// ============================================================================

StatusOverlay::StatusOverlay(QWidget* parent) : QWidget(parent) {
    setAttribute(Qt::WA_TransparentForMouseEvents);
    setAttribute(Qt::WA_NoSystemBackground);
    spin_timer_.setInterval(kSpinIntervalMs);
    connect(&spin_timer_, &QTimer::timeout, this, [this] {
        angle_ = (angle_ + kSpinStepDegrees) % 360;
        update();
    });
    hide();
}

void StatusOverlay::show_status(const QString& text, const QString& detail) {
    text_ = text;
    detail_ = detail;
    updateGeometry();
    show();
    raise();
    spin_timer_.start();
    update();
}

void StatusOverlay::hide_status() {
    spin_timer_.stop();
    speed_.clear();
    hide();
}

void StatusOverlay::set_speed(const QString& speed) {
    if (speed == speed_) {
        return;
    }
    speed_ = speed;
    updateGeometry();
    update();
}

QSize StatusOverlay::sizeHint() const {
    const QFontMetrics title(osd_font(font()));
    const QFontMetrics small(font());
    const int text_width = std::max(title.horizontalAdvance(text_), small.horizontalAdvance(detail_));
    // 太长的说明（如很长的 URL）会在绘制时中间省略，这里限制最大宽度；小屏窗口很窄时也跟着收窄，不撑大窗口
    int max_width = kStatusWidthMax;
    int min_width = kStatusWidthMin;
    if (const QWidget* parent = parentWidget(); parent != nullptr && parent->width() > 0) {
        max_width = std::min(max_width, std::max(120, parent->width() - 16));
        min_width = std::min(min_width, max_width);
    }
    const int width = std::clamp(text_width + 48, min_width, max_width);
    const int height = 24 + 2 * kSpinnerRadius + 16 + title.height() + (speed_.isEmpty() ? 0 : small.height() + 6) +
                       (detail_.isEmpty() ? 0 : small.height() + 4) + 20;
    return {width, height};
}

void StatusOverlay::paintEvent(QPaintEvent* /*event*/) {
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setPen(Qt::NoPen);
    painter.setBrush(kBubble);
    painter.drawRoundedRect(QRectF(rect()), 12, 12);

    // 转圈：灰色底环 + 主题色的四分之一圆弧
    const QPointF center(width() / 2.0, 24.0 + kSpinnerRadius);
    const QRectF ring(center.x() - kSpinnerRadius, center.y() - kSpinnerRadius, 2.0 * kSpinnerRadius,
                      2.0 * kSpinnerRadius);
    painter.setBrush(Qt::NoBrush);
    painter.setPen(QPen(QColor(255, 255, 255, 40), 3));
    painter.drawEllipse(ring);
    painter.setPen(QPen(theme::kAccentHover, 3, Qt::SolidLine, Qt::RoundCap));
    painter.drawArc(ring, -angle_ * 16, 100 * 16);

    // 文字
    const QFont title_font = osd_font(font());
    const QFontMetrics title(title_font);
    qreal y = center.y() + kSpinnerRadius + 16;
    painter.setFont(title_font);
    painter.setPen(Qt::white);
    painter.drawText(QRectF(0, y, width(), title.height()), Qt::AlignCenter, text_);
    y += title.height();
    if (!speed_.isEmpty()) {
        // 网速：主色、加粗，比说明显眼
        QFont speed_font = font();
        speed_font.setBold(true);
        speed_font.setPointSizeF(speed_font.pointSizeF() + 1.5);
        painter.setFont(speed_font);
        painter.setPen(theme::kAccentHover);
        y += 6;
        painter.drawText(QRectF(0, y, width(), QFontMetrics(speed_font).height()), Qt::AlignCenter, speed_);
        y += QFontMetrics(speed_font).height();
    }
    if (!detail_.isEmpty()) {
        y += 4;
        painter.setFont(font());
        painter.setPen(theme::kTextSecondary);
        const QFontMetrics small(font());
        const QString elided = small.elidedText(detail_, Qt::ElideMiddle, width() - 24);
        painter.drawText(QRectF(0, y, width(), small.height()), Qt::AlignCenter, elided);
    }
}

// ============================================================================
// MiniProgressLine
// ============================================================================

MiniProgressLine::MiniProgressLine(QWidget* parent) : QWidget(parent) {
    setAttribute(Qt::WA_TransparentForMouseEvents);  // 鼠标完全穿透，不挡拖动、双击与底部缩放
    setAttribute(Qt::WA_NoSystemBackground);
    setFixedHeight(2);
    hide();
}

void MiniProgressLine::set_progress(double ratio) {
    const double clamped = std::clamp(ratio, 0.0, 1.0);
    if (std::abs(clamped - progress_) > 1e-4) {
        progress_ = clamped;
        update();
    }
}

void MiniProgressLine::set_buffered(double ratio) {
    const double clamped = std::clamp(ratio, 0.0, 1.0);
    if (std::abs(clamped - buffered_) > 1e-4) {
        buffered_ = clamped;
        update();
    }
}

void MiniProgressLine::paintEvent(QPaintEvent* /*event*/) {
    QPainter painter(this);
    painter.setPen(Qt::NoPen);
    const qreal w = static_cast<qreal>(width());
    const qreal h = static_cast<qreal>(height());
    // 极淡底轨，不遮字幕也能看清总长
    painter.fillRect(QRectF(0.0, 0.0, w, h), QColor(255, 255, 255, 36));
    if (buffered_ > 0.0) {
        painter.fillRect(QRectF(0.0, 0.0, w * buffered_, h), QColor(255, 255, 255, 82));
    }
    if (progress_ > 0.0) {
        QColor played = theme::kAccent;
        played.setAlpha(215);
        painter.fillRect(QRectF(0.0, 0.0, w * progress_, h), played);
    }
}

}  // namespace mp::ui
