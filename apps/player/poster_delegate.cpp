#include "poster_delegate.h"

#include <QIcon>
#include <QPainter>
#include <QPainterPath>

#include <algorithm>

#include "icons.h"
#include "theme.h"

namespace mp::ui {

namespace {

constexpr qreal kPosterRadius = 10.0;
constexpr int kPosterTop = 4;       // 海报离格子顶上留一点：悬停时的描边不被裁掉
constexpr int kTextGap = 8;         // 海报和片名之间
constexpr qreal kPlayButton = 46.0; // 悬停时海报中间那个播放圆钮的直径
constexpr int kBadgeHeight = 20;
constexpr int kProgressHeight = 4;  // 观看历史海报底下的进度条

// 把海报铺满 target（多出来的居中裁掉）；还没有海报时画占位：深一层的底 + 淡淡的播放图标
void draw_cover(QPainter* painter, const QPixmap& pixmap, const QRectF& target) {
    if (pixmap.isNull()) {
        painter->fillRect(target, theme::kSurfaceRaised);
        const qreal icon = std::min(target.width(), target.height()) * 0.3;
        paint_icon(*painter, Icon::PlayCircle,
                   QRectF(target.center().x() - icon / 2, target.center().y() - icon / 2, icon, icon), theme::kTextDisabled);
        return;
    }
    // 按像素算：从原图中间取一块和 target 一样比例的，画满 target
    const QSizeF pixels = pixmap.size();
    const qreal scale = std::max(target.width() / pixels.width(), target.height() / pixels.height());
    const QSizeF shown(target.width() / scale, target.height() / scale);
    const QRectF source((pixels.width() - shown.width()) / 2, (pixels.height() - shown.height()) / 2, shown.width(),
                        shown.height());
    painter->drawPixmap(target, pixmap, source);
}

QPixmap item_pixmap(const QModelIndex& index, const QSize& size) {
    return index.data(Qt::DecorationRole).value<QIcon>().pixmap(size);
}

QFont scaled_font(const QFont& base, qreal delta, QFont::Weight weight) {
    QFont font = base;
    if (font.pointSizeF() > 0) {
        font.setPointSizeF(font.pointSizeF() + delta);
    } else {
        font.setPixelSize(std::max(9, font.pixelSize() + static_cast<int>(delta * 4 / 3)));
    }
    font.setWeight(weight);
    return font;
}

}  // namespace

// ============================================================================
// PosterDelegate
// ============================================================================

PosterDelegate::PosterDelegate(QSize poster, QSize cell, QObject* parent)
    : QStyledItemDelegate(parent), poster_(poster), cell_(cell) {}

QSize PosterDelegate::sizeHint(const QStyleOptionViewItem& /*option*/, const QModelIndex& /*index*/) const {
    return cell_;
}

void PosterDelegate::paint(QPainter* painter, const QStyleOptionViewItem& option, const QModelIndex& index) const {
    painter->save();
    painter->setRenderHints(QPainter::Antialiasing | QPainter::SmoothPixmapTransform | QPainter::TextAntialiasing);
    const bool hovered = option.state.testFlag(QStyle::State_MouseOver);
    const bool selected = option.state.testFlag(QStyle::State_Selected);
    const QRectF poster(option.rect.left() + (option.rect.width() - poster_.width()) / 2.0, option.rect.top() + kPosterTop,
                        poster_.width(), poster_.height());

    // 海报：圆角裁剪
    QPainterPath shape;
    shape.addRoundedRect(poster, kPosterRadius, kPosterRadius);
    painter->setClipPath(shape);
    draw_cover(painter, item_pixmap(index, poster_), poster);
    if (hovered) {
        // 压暗一点 + 中间一个琥珀色的播放圆钮（双击、回车都能打开）
        painter->fillRect(poster, QColor(0, 0, 0, 80));
        const QRectF button(poster.center().x() - kPlayButton / 2, poster.center().y() - kPlayButton / 2, kPlayButton,
                            kPlayButton);
        QLinearGradient fill(button.topLeft(), button.topRight());
        fill.setColorAt(0, theme::kAccent);
        fill.setColorAt(1, theme::kAccentEnd);
        painter->setPen(Qt::NoPen);
        painter->setBrush(fill);
        painter->drawEllipse(button);
        const qreal icon = kPlayButton * 0.46;
        paint_icon(*painter, Icon::Play,
                   QRectF(button.center().x() - icon / 2 + 1.5, button.center().y() - icon / 2, icon, icon), theme::kOnAccent);
    }
    // 左上角的小标签：深色半透明底、琥珀色字（"更新至第12集""HD"）
    const QString badge = index.data(kPosterBadgeRole).toString();
    if (!badge.isEmpty()) {
        const QFont badge_font = scaled_font(option.font, -1.0, QFont::Bold);
        const QFontMetrics metrics(badge_font);
        const QString text = metrics.elidedText(badge, Qt::ElideRight, static_cast<int>(poster.width()) - 28);
        const QRectF chip(poster.left() + 8, poster.top() + 8, metrics.horizontalAdvance(text) + 12, kBadgeHeight);
        painter->setPen(Qt::NoPen);
        painter->setBrush(QColor(17, 16, 15, 215));
        painter->drawRoundedRect(chip, 6, 6);
        painter->setFont(badge_font);
        painter->setPen(theme::kAccentHover);
        painter->drawText(chip, Qt::AlignCenter, text);
    }
    painter->setClipping(false);
    if (hovered || selected) {
        painter->setBrush(Qt::NoBrush);
        painter->setPen(QPen(theme::kAccent, 2));
        painter->drawRoundedRect(poster.adjusted(1, 1, -1, -1), kPosterRadius - 1, kPosterRadius - 1);
    }

    // 下面：片名一行、小字一行，靠左
    const QFont title_font = scaled_font(option.font, 0.5, QFont::Medium);
    const QFontMetrics title_metrics(title_font);
    QRectF line(poster.left() + 2, poster.bottom() + kTextGap, poster.width() - 4, title_metrics.height());
    painter->setFont(title_font);
    painter->setPen(hovered ? theme::kAccentHover : theme::kText);
    painter->drawText(line, Qt::AlignLeft | Qt::AlignVCenter,
                      title_metrics.elidedText(index.data(kPosterTitleRole).toString(), Qt::ElideRight,
                                               static_cast<int>(line.width())));
    const QString subtitle = index.data(kPosterSubtitleRole).toString();
    if (!subtitle.isEmpty()) {
        const QFont small_font = scaled_font(option.font, -0.5, QFont::Normal);
        const QFontMetrics small(small_font);
        line = QRectF(line.left(), line.bottom() + 2, line.width(), small.height());
        painter->setFont(small_font);
        painter->setPen(theme::kTextSecondary);
        painter->drawText(line, Qt::AlignLeft | Qt::AlignVCenter,
                          small.elidedText(subtitle, Qt::ElideRight, static_cast<int>(line.width())));
    }
    painter->restore();
}

// ============================================================================
// HistoryDelegate
// ============================================================================

HistoryDelegate::HistoryDelegate(QSize poster, QObject* parent) : QStyledItemDelegate(parent), poster_(poster) {}

QSize HistoryDelegate::sizeHint(const QStyleOptionViewItem& option, const QModelIndex& /*index*/) const {
    return {std::max(option.rect.width(), 320), poster_.height() + 20};
}

void HistoryDelegate::paint(QPainter* painter, const QStyleOptionViewItem& option, const QModelIndex& index) const {
    painter->save();
    painter->setRenderHints(QPainter::Antialiasing | QPainter::SmoothPixmapTransform | QPainter::TextAntialiasing);
    const QRectF row = QRectF(option.rect).adjusted(2, 3, -2, -3);
    if (option.state.testFlag(QStyle::State_Selected)) {
        painter->setPen(Qt::NoPen);
        painter->setBrush(QColor(theme::kAccent.red(), theme::kAccent.green(), theme::kAccent.blue(), 46));
        painter->drawRoundedRect(row, 12, 12);
    } else if (option.state.testFlag(QStyle::State_MouseOver)) {
        painter->setPen(Qt::NoPen);
        painter->setBrush(QColor(255, 255, 255, 12));
        painter->drawRoundedRect(row, 12, 12);
    }

    // 小海报 + 底下的进度条
    const QRectF poster(row.left() + 10, row.top() + (row.height() - poster_.height()) / 2.0, poster_.width(),
                        poster_.height());
    QPainterPath shape;
    shape.addRoundedRect(poster, 8, 8);
    painter->setClipPath(shape);
    draw_cover(painter, item_pixmap(index, poster_), poster);
    const double progress = index.data(kPosterProgressRole).toDouble();
    if (progress > 0) {
        const QRectF track(poster.left(), poster.bottom() - kProgressHeight, poster.width(), kProgressHeight);
        painter->fillRect(track, QColor(0, 0, 0, 150));
        QLinearGradient fill(track.topLeft(), track.topRight());
        fill.setColorAt(0, theme::kAccent);
        fill.setColorAt(1, theme::kAccentEnd);
        painter->fillRect(QRectF(track.left(), track.top(), track.width() * std::min(progress, 1.0), track.height()), fill);
    }
    painter->setClipping(false);

    // 右边三行字：片名（大）、第几集看到几分（灰）、来自哪个源和什么时候看的（更淡）
    const qreal left = poster.right() + 18;
    const qreal width = row.right() - 16 - left;
    const QFont title_font = scaled_font(option.font, 2.5, QFont::Bold);
    const QFont body_font = scaled_font(option.font, 0.5, QFont::Normal);
    const QFont small_font = scaled_font(option.font, -0.5, QFont::Normal);
    const QFontMetrics title(title_font);
    const QFontMetrics body(body_font);
    const QFontMetrics small(small_font);
    const qreal total = title.height() + 8 + body.height() + 6 + small.height();
    qreal y = row.top() + (row.height() - total) / 2.0;
    painter->setFont(title_font);
    painter->setPen(theme::kText);
    painter->drawText(QRectF(left, y, width, title.height()), Qt::AlignLeft | Qt::AlignVCenter,
                      title.elidedText(index.data(kPosterTitleRole).toString(), Qt::ElideRight, static_cast<int>(width)));
    y += title.height() + 8;
    painter->setFont(body_font);
    painter->setPen(theme::kTextSecondary);
    painter->drawText(QRectF(left, y, width, body.height()), Qt::AlignLeft | Qt::AlignVCenter,
                      body.elidedText(index.data(kPosterSubtitleRole).toString(), Qt::ElideRight, static_cast<int>(width)));
    y += body.height() + 6;
    painter->setFont(small_font);
    painter->setPen(theme::kTextDisabled.lighter(135));
    painter->drawText(QRectF(left, y, width, small.height()), Qt::AlignLeft | Qt::AlignVCenter,
                      small.elidedText(index.data(kPosterDetailRole).toString(), Qt::ElideRight, static_cast<int>(width)));
    painter->restore();
}

}  // namespace mp::ui
