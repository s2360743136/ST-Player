#pragma once

#include <QSize>
#include <QStyledItemDelegate>

namespace mp::ui {

// 海报列表项上放的数据（QListWidgetItem::setData）：海报本身放在图标（DecorationRole）里
inline constexpr int kPosterTitleRole = Qt::UserRole + 10;     // 片名
inline constexpr int kPosterBadgeRole = Qt::UserRole + 11;     // 海报左上角的小标签（"更新至第12集""HD"）
inline constexpr int kPosterSubtitleRole = Qt::UserRole + 12;  // 片名下面一行小字（来自哪个源、年份类型）
inline constexpr int kPosterDetailRole = Qt::UserRole + 13;    // 观看历史一行的第三行（来自哪个源、什么时候看的）
inline constexpr int kPosterProgressRole = Qt::UserRole + 14;  // 观看历史：看到百分之几（0～1），海报底下一道进度条

// 海报墙、首页每排里的一张海报：圆角海报，左上角深底琥珀字的小标签，下面一行片名、一行小字。
// 鼠标移上去：海报压暗一点、中间一个琥珀色的播放圆钮、海报描一圈琥珀色的边（"暖色影院"的样子，见 theme.h）
class PosterDelegate : public QStyledItemDelegate {
public:
    // poster：海报画多大（和列表的 iconSize 一样）；cell：一格多大（和列表的 gridSize 一样）
    PosterDelegate(QSize poster, QSize cell, QObject* parent);

    void paint(QPainter* painter, const QStyleOptionViewItem& option, const QModelIndex& index) const override;
    [[nodiscard]] QSize sizeHint(const QStyleOptionViewItem& option, const QModelIndex& index) const override;

private:
    QSize poster_;
    QSize cell_;
};

// 观看历史的一行：左边小海报（底下一道看到哪的进度条），右边片名（大字）、第几集看到几分（灰字）、
// 来自哪个源和什么时候看的（更淡的字）。悬停、选中时整行垫一层底
class HistoryDelegate : public QStyledItemDelegate {
public:
    HistoryDelegate(QSize poster, QObject* parent);

    void paint(QPainter* painter, const QStyleOptionViewItem& option, const QModelIndex& index) const override;
    [[nodiscard]] QSize sizeHint(const QStyleOptionViewItem& option, const QModelIndex& index) const override;

private:
    QSize poster_;
};

}  // namespace mp::ui
