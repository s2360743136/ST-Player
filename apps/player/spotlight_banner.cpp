#include "spotlight_banner.h"

#include <QEnterEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QTextLayout>

#include <algorithm>

#include "icons.h"
#include "theme.h"

namespace mp::ui {

namespace {

constexpr int kHeight = 264;           // 横幅高度
constexpr int kPadding = 28;           // 海报离横幅边缘
constexpr int kPosterWidth = 140;      // 横幅里的海报（2:3）
constexpr int kPosterHeight = 208;
constexpr int kIntervalMs = 6000;      // 自动换下一部的间隔
constexpr qreal kRadius = 16.0;
constexpr int kTextMaxWidth = 640;     // 右边文字最宽（太宽了一行太长不好读）
constexpr int kButtonHeight = 38;

// 背景：把海报缩成很小的一张（先缩一半再缩到底，比一步缩过去平滑），画的时候再放大 → 很重的模糊，只剩大块颜色
QPixmap make_backdrop(const QPixmap& poster) {
    const QImage half = poster.toImage().scaled(64, 96, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
    return QPixmap::fromImage(half.scaled(24, 36, Qt::IgnoreAspectRatio, Qt::SmoothTransformation));
}

// 铺满 target、多出来的居中裁掉
void draw_cover(QPainter& painter, const QPixmap& pixmap, const QRectF& target) {
    const QSizeF pixels = pixmap.size();
    const qreal scale = std::max(target.width() / pixels.width(), target.height() / pixels.height());
    const QSizeF shown(target.width() / scale, target.height() / scale);
    painter.drawPixmap(target, pixmap,
                       QRectF((pixels.width() - shown.width()) / 2, (pixels.height() - shown.height()) / 2, shown.width(),
                              shown.height()));
}

// 把一段文字按宽度折成最多 max_lines 行，最后一行放不下的用省略号收尾
QStringList wrap_lines(const QString& text, const QFont& font, qreal width, int max_lines) {
    QStringList lines;
    QTextLayout layout(text, font);
    layout.beginLayout();
    while (lines.size() < max_lines) {
        QTextLine line = layout.createLine();
        if (!line.isValid()) {
            break;
        }
        line.setLineWidth(width);
        if (lines.size() == max_lines - 1) {
            lines << QFontMetrics(font).elidedText(text.mid(line.textStart()), Qt::ElideRight, static_cast<int>(width));
            break;
        }
        lines << text.mid(line.textStart(), line.textLength());
    }
    layout.endLayout();
    return lines;
}

QFont pixel_font(const QFont& base, int pixels, QFont::Weight weight) {
    QFont font = base;
    font.setPixelSize(pixels);
    font.setWeight(weight);
    return font;
}

}  // namespace

SpotlightBanner::SpotlightBanner(QWidget* parent) : QWidget(parent) {
    setFixedHeight(kHeight);
    setCursor(Qt::PointingHandCursor);
    setAttribute(Qt::WA_Hover);
    timer_.setInterval(kIntervalMs);
    connect(&timer_, &QTimer::timeout, this, [this] {
        if (!hovered_ && videos_.size() > 1) {
            show_index((current_ + 1) % static_cast<int>(videos_.size()));
        }
    });
    hide();
}

QSize SpotlightBanner::poster_size() { return {kPosterWidth, kPosterHeight}; }

QSize SpotlightBanner::sizeHint() const { return {900, kHeight}; }

QSize SpotlightBanner::minimumSizeHint() const { return {360, kHeight}; }

void SpotlightBanner::set_videos(const QList<CmsVideo>& videos) {
    videos_ = videos;
    posters_ = QList<QPixmap>(videos.size());
    backdrops_ = QList<QPixmap>(videos.size());
    current_ = 0;
    setVisible(!videos.isEmpty());
    if (videos.size() > 1) {
        timer_.start();
    } else {
        timer_.stop();
    }
    update();
}

void SpotlightBanner::set_tag(const QString& tag) {
    if (tag != tag_) {
        tag_ = tag;
        update();
    }
}

void SpotlightBanner::set_poster(int index, const QPixmap& pixmap) {
    if (index < 0 || index >= posters_.size() || pixmap.isNull()) {
        return;
    }
    posters_[index] = pixmap;
    backdrops_[index] = make_backdrop(pixmap);
    if (index == current_) {
        update();
    }
}

void SpotlightBanner::show_index(int index) {
    current_ = index;
    timer_.start();  // 手点的也重新计时：刚跳过去别马上又换走
    update();
}

QRectF SpotlightBanner::dot_rect(int index) const {
    // 右下角一排：当前那个是一道 18px 的短线，其余 6px 的圆点，间隔 6px
    const int count = static_cast<int>(videos_.size());
    const qreal total = 18 + (count - 1) * 6 + (count - 1) * 6;
    qreal x = width() - kPadding - total;
    for (int i = 0; i < index; ++i) {
        x += (i == current_ ? 18 : 6) + 6;
    }
    return {x, height() - 22.0, index == current_ ? 18.0 : 6.0, 6.0};
}

void SpotlightBanner::paintEvent(QPaintEvent* /*event*/) {
    if (videos_.isEmpty()) {
        return;
    }
    const CmsVideo& video = videos_[current_];
    QPainter painter(this);
    painter.setRenderHints(QPainter::Antialiasing | QPainter::SmoothPixmapTransform | QPainter::TextAntialiasing);
    const QRectF area = rect();
    QPainterPath shape;
    shape.addRoundedRect(area, kRadius, kRadius);
    painter.setClipPath(shape);

    // 背景：模糊的海报 + 左深右浅的渐变 + 底下再压暗一点
    painter.fillRect(area, theme::kSurface);
    if (!backdrops_[current_].isNull()) {
        draw_cover(painter, backdrops_[current_], area);
    }
    QLinearGradient across(area.topLeft(), area.topRight());
    across.setColorAt(0.0, QColor(17, 16, 15, 245));
    across.setColorAt(0.5, QColor(17, 16, 15, 205));
    across.setColorAt(1.0, QColor(17, 16, 15, 120));
    painter.fillRect(area, across);
    QLinearGradient down(area.topLeft(), area.bottomLeft());
    down.setColorAt(0.55, QColor(17, 16, 15, 0));
    down.setColorAt(1.0, QColor(17, 16, 15, 170));
    painter.fillRect(area, down);

    // 左边的海报
    const QRectF poster(kPadding, (height() - kPosterHeight) / 2.0, kPosterWidth, kPosterHeight);
    {
        painter.save();
        QPainterPath round;
        round.addRoundedRect(poster, 12, 12);
        painter.setClipPath(round);
        if (posters_[current_].isNull()) {
            painter.fillRect(poster, theme::kSurfaceRaised);
            const qreal icon = 44;
            paint_icon(painter, Icon::PlayCircle,
                       QRectF(poster.center().x() - icon / 2, poster.center().y() - icon / 2, icon, icon), theme::kTextDisabled);
        } else {
            draw_cover(painter, posters_[current_], poster);
        }
        painter.restore();
    }

    // 右边的字
    const qreal left = poster.right() + 32;
    const qreal width = std::min<qreal>(area.right() - kPadding - left, kTextMaxWidth);
    qreal y = poster.top() + 2;
    // 「最新更新」小标签：琥珀色描边
    const QFont tag_font = pixel_font(font(), 11, QFont::Bold);
    const QString& tag = tag_;
    const QRectF tag_rect(left, y, QFontMetrics(tag_font).horizontalAdvance(tag) + 14, 20);
    painter.setPen(QPen(theme::kAccent, 1));
    painter.setBrush(QColor(theme::kAccent.red(), theme::kAccent.green(), theme::kAccent.blue(), 30));
    painter.drawRoundedRect(tag_rect.adjusted(0.5, 0.5, -0.5, -0.5), 10, 10);
    painter.setFont(tag_font);
    painter.setPen(theme::kAccentHover);
    painter.drawText(tag_rect, Qt::AlignCenter, tag);
    y = tag_rect.bottom() + 10;

    const QFont title_font = pixel_font(font(), 28, QFont::Bold);
    const QFontMetrics title(title_font);
    painter.setFont(title_font);
    painter.setPen(theme::kText);
    painter.drawText(QRectF(left, y, width, title.height()), Qt::AlignLeft | Qt::AlignVCenter,
                     title.elidedText(video.name, Qt::ElideRight, static_cast<int>(width)));
    y += title.height() + 6;

    // 更新到哪（琥珀色）· 年份 · 地区 · 类型
    const QFont meta_font = pixel_font(font(), 13, QFont::Normal);
    const QFontMetrics meta(meta_font);
    painter.setFont(meta_font);
    qreal x = left;
    if (!video.remarks.isEmpty()) {
        QFont bold = meta_font;
        bold.setWeight(QFont::Bold);
        painter.setFont(bold);
        painter.setPen(theme::kAccentHover);
        painter.drawText(QPointF(x, y + meta.ascent()), video.remarks);
        x += QFontMetrics(bold).horizontalAdvance(video.remarks);
        painter.setFont(meta_font);
    }
    QStringList facts;
    for (const QString& fact : {video.year, video.area, video.type}) {
        if (!fact.isEmpty()) {
            facts << fact;
        }
    }
    if (!facts.isEmpty()) {
        const QString text = (video.remarks.isEmpty() ? QString() : QStringLiteral("  ·  ")) + facts.join(QStringLiteral("  ·  "));
        painter.setPen(theme::kTextSecondary);
        painter.drawText(QPointF(x, y + meta.ascent()), meta.elidedText(text, Qt::ElideRight, static_cast<int>(left + width - x)));
    }
    y += meta.height() + 12;

    // 简介：最多三行
    if (!video.content.isEmpty()) {
        const QFont body_font = pixel_font(font(), 13, QFont::Normal);
        const QFontMetrics body(body_font);
        painter.setFont(body_font);
        painter.setPen(QColor(222, 214, 204, 200));
        for (const QString& line : wrap_lines(video.content.simplified(), body_font, width, 3)) {
            painter.drawText(QPointF(left, y + body.ascent()), line);
            y += body.height() + 3;
        }
    }

    // 「▶ 立即观看」：渐变胶囊、深色字，压在海报底边那一行
    const QFont button_font = pixel_font(font(), 14, QFont::Bold);
    const QString label = QStringLiteral("立即观看");
    const QRectF button(left, poster.bottom() - kButtonHeight, QFontMetrics(button_font).horizontalAdvance(label) + 56,
                        kButtonHeight);
    QLinearGradient fill(button.topLeft(), button.topRight());
    fill.setColorAt(0, hovered_ ? theme::kAccentHover : theme::kAccent);
    fill.setColorAt(1, theme::kAccentEnd);
    painter.setPen(Qt::NoPen);
    painter.setBrush(fill);
    painter.drawRoundedRect(button, kButtonHeight / 2.0, kButtonHeight / 2.0);
    paint_icon(painter, Icon::Play, QRectF(button.left() + 16, button.center().y() - 8, 16, 16), theme::kOnAccent);
    painter.setFont(button_font);
    painter.setPen(theme::kOnAccent);
    painter.drawText(button.adjusted(36, 0, -16, 0), Qt::AlignLeft | Qt::AlignVCenter, label);

    // 右下角的小圆点
    if (videos_.size() > 1) {
        for (int i = 0; i < videos_.size(); ++i) {
            const QRectF dot = dot_rect(i);
            painter.setBrush(i == current_ ? theme::kAccent : QColor(255, 255, 255, 70));
            painter.drawRoundedRect(dot, 3, 3);
        }
    }
}

void SpotlightBanner::mousePressEvent(QMouseEvent* event) {
    if (event->button() != Qt::LeftButton || videos_.isEmpty()) {
        QWidget::mousePressEvent(event);
        return;
    }
    // 点在小圆点上（四周多算几像素，好点中）：跳到那一部；别的地方：打开现在这部
    for (int i = 0; i < videos_.size(); ++i) {
        if (dot_rect(i).adjusted(-4, -8, 4, 8).contains(event->position())) {
            show_index(i);
            return;
        }
    }
    emit open_requested(current_);
}

void SpotlightBanner::enterEvent(QEnterEvent* event) {
    hovered_ = true;
    update();
    QWidget::enterEvent(event);
}

void SpotlightBanner::leaveEvent(QEvent* event) {
    hovered_ = false;
    update();
    QWidget::leaveEvent(event);
}

}  // namespace mp::ui
