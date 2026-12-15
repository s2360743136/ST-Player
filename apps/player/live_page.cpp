#include "live_page.h"

#include <QAction>
#include <QComboBox>
#include <QHBoxLayout>
#include <QIcon>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QScrollBar>
#include <QSettings>
#include <QStyledItemDelegate>
#include <QVBoxLayout>

#include <algorithm>

#include "core/cms_api.h"
#include "core/log.h"
#include "icons.h"
#include "theme.h"
#include "video_sources.h"
#include "vault_ui.h"

namespace mp::ui {

namespace {

constexpr QSize kChannelCell(232, 72);  // 频道墙一格
constexpr QSize kLogoSize(64, 40);      // 台标画多大（宽窄不一的台标整张缩进去）
constexpr int kPillHeight = 36;         // 和影视页顶栏一样高的胶囊
constexpr int kMaxFilterHits = 500;     // 搜频道最多列这么多
constexpr int kChannelNameRole = Qt::UserRole + 20;
constexpr int kChannelSubtitleRole = Qt::UserRole + 21;
constexpr int kChannelLogoRole = Qt::UserRole + 22;
const QString kCurrentSourceKey = QStringLiteral("liveSources/current");  // 上次看的直播源（编号）
const QString kLastGroupKey = QStringLiteral("liveSources/lastGroup");    // 上次看的分组（名字：列表更新后下标会变）

QString qstr(const std::string& text) { return QString::fromStdString(text); }

// 比频道名用的键：去掉空白和标点、全角转半角、英文小写（"CCTV-5" 和 "cctv5" 一样），见 cms_title_key
QString channel_key(const QString& name) { return qstr(cms_title_key(name.toStdString())); }

// text 开头放得进 width 像素的最长一截（不加省略号：台标位置就这么点地方，"CCTV1""湖南卫视"多半整个放得下）
QString fitting_prefix(const QString& text, const QFontMetrics& metrics, int width) {
    QString prefix;
    for (const QChar ch : text) {
        if (metrics.horizontalAdvance(prefix + ch) > width) {
            break;
        }
        prefix += ch;
    }
    return prefix.isEmpty() ? text.left(1) : prefix;
}

// 频道卡片：圆角深底，左边台标（没有台标时一块渐变底上写频道名头两个字），右边频道名、一行小字。
// 悬停、选中时描一圈琥珀色的边（"暖色影院"的样子，见 theme.h）
class ChannelDelegate : public QStyledItemDelegate {
public:
    using QStyledItemDelegate::QStyledItemDelegate;

    [[nodiscard]] QSize sizeHint(const QStyleOptionViewItem& /*option*/, const QModelIndex& /*index*/) const override {
        return kChannelCell;
    }

    void paint(QPainter* painter, const QStyleOptionViewItem& option, const QModelIndex& index) const override {
        painter->save();
        painter->setRenderHints(QPainter::Antialiasing | QPainter::SmoothPixmapTransform | QPainter::TextAntialiasing);
        const bool hovered = option.state.testFlag(QStyle::State_MouseOver);
        const bool selected = option.state.testFlag(QStyle::State_Selected);
        const QRectF card = QRectF(option.rect).adjusted(4, 4, -4, -4);
        painter->setPen(hovered || selected ? QPen(theme::kAccent, 1.5) : QPen(theme::kBorder, 1));
        painter->setBrush(hovered ? theme::kSurfaceRaised.lighter(118) : theme::kSurfaceRaised);
        painter->drawRoundedRect(card, 10, 10);

        const QString name = index.data(kChannelNameRole).toString();
        const QRectF logo(card.left() + 10, card.center().y() - kLogoSize.height() / 2.0, kLogoSize.width(), kLogoSize.height());
        const QPixmap pixmap = index.data(Qt::DecorationRole).value<QIcon>().pixmap(kLogoSize);
        if (!pixmap.isNull()) {
            painter->drawPixmap(logo, pixmap, QRectF(pixmap.rect()));
        } else {
            QLinearGradient fill(logo.topLeft(), logo.bottomRight());
            QColor start = theme::kAccent;
            QColor end = theme::kAccentEnd;
            start.setAlpha(70);
            end.setAlpha(70);
            fill.setColorAt(0, start);
            fill.setColorAt(1, end);
            painter->setPen(Qt::NoPen);
            painter->setBrush(fill);
            painter->drawRoundedRect(logo, 8, 8);
            // 没有台标：小字写频道名的开头（放得下几个字写几个）。只写头两个字的话 CCTV1～CCTV17 全是"CC"，分不出来
            QFont initials = option.font;
            initials.setBold(true);
            if (initials.pointSizeF() > 0) {
                initials.setPointSizeF(initials.pointSizeF() - 1.0);
            }
            const QFontMetrics metrics(initials);
            painter->setFont(initials);
            painter->setPen(theme::kAccentHover);
            painter->drawText(logo, Qt::AlignCenter, fitting_prefix(name, metrics, static_cast<int>(logo.width()) - 8));
        }

        const qreal left = logo.right() + 12;
        const qreal width = card.right() - 10 - left;
        QFont title = option.font;
        title.setWeight(QFont::Medium);
        const QFontMetrics title_metrics(title);
        const QString subtitle = index.data(kChannelSubtitleRole).toString();
        const QFont small = option.font;
        const QFontMetrics small_metrics(small);
        const qreal block = title_metrics.height() + (subtitle.isEmpty() ? 0 : small_metrics.height() + 2);
        QRectF line(left, card.center().y() - block / 2, width, title_metrics.height());
        painter->setFont(title);
        painter->setPen(hovered ? theme::kAccentHover : theme::kText);
        painter->drawText(line, Qt::AlignLeft | Qt::AlignVCenter,
                          title_metrics.elidedText(name, Qt::ElideRight, static_cast<int>(width)));
        if (!subtitle.isEmpty()) {
            line = QRectF(left, line.bottom() + 2, width, small_metrics.height());
            painter->setFont(small);
            painter->setPen(theme::kTextSecondary);
            painter->drawText(line, Qt::AlignLeft | Qt::AlignVCenter,
                              small_metrics.elidedText(subtitle, Qt::ElideRight, static_cast<int>(width)));
        }
        painter->restore();
    }
};

// 频道卡片下面那行小字：几条线路（只有一条就不写）
QString lines_text(const LiveChannel& channel) {
    return channel.urls.size() > 1 ? QStringLiteral("%1 条线路").arg(channel.urls.size()) : QString();
}

}  // namespace

QListWidget* make_channel_view(bool horizontal, QWidget* parent) {
    auto* view = new QListWidget(parent);
    view->setObjectName(QStringLiteral("posterWall"));  // 全局样式里：透明底、没有边框
    view->setItemDelegate(new ChannelDelegate(view));
    view->setMouseTracking(true);
    view->viewport()->setAttribute(Qt::WA_Hover);
    view->viewport()->setCursor(Qt::PointingHandCursor);
    view->setViewMode(QListView::IconMode);
    view->setIconSize(kLogoSize);
    view->setGridSize(kChannelCell);
    view->setMovement(QListView::Static);
    view->setResizeMode(QListView::Adjust);
    view->setUniformItemSizes(true);
    view->setSelectionMode(QAbstractItemView::SingleSelection);
    if (horizontal) {
        view->setFlow(QListView::LeftToRight);
        view->setWrapping(false);
        view->setFixedHeight(kChannelCell.height() + 14);  // 下面留出细滚动条
        view->setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);
        view->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    }
    return view;
}

void add_channel_item(QListWidget* view, const LiveChannel& channel, const QString& subtitle, int index) {
    auto* item = new QListWidgetItem(view);
    item->setData(Qt::UserRole, index);
    item->setData(kChannelNameRole, qstr(channel.name));
    item->setData(kChannelSubtitleRole, subtitle);
    item->setData(kChannelLogoRole, qstr(channel.logo));
    item->setToolTip(subtitle.isEmpty() ? qstr(channel.name) : QStringLiteral("%1 · %2").arg(qstr(channel.name), subtitle));
}

void load_channel_logos(CmsClient& client, QListWidget* view, QSet<QString>& requested) {
    if (view->count() == 0) {
        return;
    }
    // 刚填进去的格子要等列表排版（下一轮事件里才排）才有位置：还没排就现在排，不然一个都不算"露在外面"
    if (!view->visualItemRect(view->item(0)).isValid()) {
        view->doItemsLayout();
    }
    const QRect visible = view->viewport()->rect();
    for (int i = 0; i < view->count(); ++i) {
        QListWidgetItem* item = view->item(i);
        const QString url = item->data(kChannelLogoRole).toString();
        if (url.isEmpty() || requested.contains(url) || !view->visualItemRect(item).intersects(visible)) {
            continue;
        }
        requested.insert(url);
        // 好几个频道可能共用一个台标：到了以后同一个地址的都换上
        client.poster(
            url, kLogoSize, view,
            [view, url](const QPixmap& pixmap) {
                for (int k = 0; k < view->count(); ++k) {
                    if (view->item(k)->data(kChannelLogoRole).toString() == url) {
                        view->item(k)->setIcon(QIcon(pixmap));
                    }
                }
            },
            true);
    }
}

LivePage::LivePage(CmsClient& client, QWidget* parent) : QWidget(parent), client_(client) {
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(10);

    auto* top = new QHBoxLayout;
    top->setSpacing(10);
    source_combo_ = new QComboBox(this);
    source_combo_->setObjectName(QStringLiteral("sourceCombo"));
    source_combo_->setMinimumWidth(160);
    source_combo_->setFixedHeight(kPillHeight);
    source_combo_->setToolTip(QStringLiteral("直播源：一个直播列表（在「设置 → 直播源」里添加）"));
    top->addWidget(source_combo_);
    filter_ = new QLineEdit(this);
    filter_->setObjectName(QStringLiteral("searchBox"));
    filter_->setPlaceholderText(QStringLiteral("搜频道（在这个列表的全部分组里找）"));
    filter_->setClearButtonEnabled(true);
    filter_->setFixedHeight(kPillHeight);
    filter_->setMaximumWidth(360);
    filter_->addAction(make_icon(Icon::Search, theme::kTextSecondary), QLineEdit::LeadingPosition);
    top->addWidget(filter_, 1);
    status_ = new QLabel(this);
    status_->setProperty("secondary", true);
    status_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    status_->setMinimumWidth(0);
    top->addWidget(status_, 1);
    refresh_ = new QPushButton(QStringLiteral("刷新"), this);
    refresh_->setProperty("pill", true);
    refresh_->setToolTip(QStringLiteral("重新取这个直播列表（列表 10 分钟内不会自己重新取）"));
    top->addWidget(refresh_);
    layout->addLayout(top);

    // 还没有直播源
    empty_hint_ = new QWidget(this);
    auto* empty_layout = new QVBoxLayout(empty_hint_);
    empty_layout->addStretch(1);
    auto* empty_text = new QLabel(QStringLiteral("还没有添加直播源。\n在「设置 → 直播源」里填直播列表的地址（m3u 或 txt），"
                                                 "或者从 TVBox 配置导入，就能在这里按分组看频道。"),
                                  empty_hint_);
    empty_text->setAlignment(Qt::AlignCenter);
    empty_text->setWordWrap(true);
    empty_layout->addWidget(empty_text);
    auto* add = make_primary(QStringLiteral("添加直播源…"), empty_hint_);
    connect(add, &QPushButton::clicked, this, &LivePage::manage_requested);
    auto* add_row = new QHBoxLayout;
    add_row->addStretch(1);
    add_row->addWidget(add);
    add_row->addStretch(1);
    empty_layout->addLayout(add_row);
    empty_layout->addStretch(2);
    layout->addWidget(empty_hint_, 1);

    // 左边分组、右边频道墙
    body_ = new QWidget(this);
    auto* body_layout = new QHBoxLayout(body_);
    body_layout->setContentsMargins(0, 0, 0, 0);
    body_layout->setSpacing(12);
    group_list_ = new QListWidget(body_);
    group_list_->setObjectName(QStringLiteral("liveGroups"));
    group_list_->setFixedWidth(200);
    group_list_->setCursor(Qt::PointingHandCursor);
    group_list_->setStyleSheet(
        QStringLiteral("QListWidget#liveGroups { background: transparent; border: none; outline: none; }"
                       "QListWidget#liveGroups::item { padding: 8px 12px; margin: 1px 0; border-radius: 8px; color: %1; }"
                       "QListWidget#liveGroups::item:hover:!selected { background: rgba(255, 255, 255, 14); color: %2; }"
                       "QListWidget#liveGroups::item:selected { background: %3; color: %4; }")
            .arg(theme::kTextSecondary.name(), theme::kText.name(), theme::accent_gradient(), theme::kOnAccent.name()));
    body_layout->addWidget(group_list_);
    channels_ = make_channel_view(false, body_);
    body_layout->addWidget(channels_, 1);
    layout->addWidget(body_, 1);
    message_ = new QLabel(this);
    message_->setAlignment(Qt::AlignCenter);
    message_->setWordWrap(true);
    message_->setProperty("secondary", true);
    message_->hide();
    layout->addWidget(message_, 1);

    connect(source_combo_, &QComboBox::activated, this, [this] {
        auto_pick_ = false;  // 用户自己选的：取不到就停在这里说原因，不自动换
        QSettings().setValue(kCurrentSourceKey, source_combo_->currentData());
        filter_->clear();
        group_ = 0;
        load(false);
    });
    connect(group_list_, &QListWidget::currentRowChanged, this, [this](int row) {
        if (row < 0 || !groups_ || row >= static_cast<int>(groups_->size())) {
            return;
        }
        group_ = row;
        QSettings().setValue(kLastGroupKey, qstr((*groups_)[static_cast<std::size_t>(row)].name));
        if (!filter_->text().isEmpty()) {
            filter_->clear();  // 点了分组：不再搜，回到这一组（clear 会触发 fill_channels）
        } else {
            fill_channels();
        }
    });
    connect(filter_, &QLineEdit::textChanged, this, &LivePage::fill_channels);
    connect(refresh_, &QPushButton::clicked, this, [this] { load(true); });
    // 单击就放（像换台）；回车也行。双击会先来一次单击：播放窗口那边同一个频道正在放就不重开
    const auto play = [this](QListWidgetItem* item) {
        const int index = item->data(Qt::UserRole).toInt();
        const LiveSource* source = current_source();
        if (source == nullptr || !groups_ || index < 0 || index >= shown_.size() || source->id != groups_source_) {
            return;
        }
        emit play_requested(LivePlay{*source, groups_, shown_[index].first, shown_[index].second, 0});
    };
    connect(channels_, &QListWidget::itemClicked, this, play);
    connect(channels_, &QListWidget::itemActivated, this, play);
    connect(channels_->verticalScrollBar(), &QScrollBar::valueChanged, this,
            [this] { load_channel_logos(client_, channels_, logos_requested_); });

    reload_sources();
}

const LiveSource* LivePage::current_source() const {
    const QString id = source_combo_->currentData().toString();
    for (const LiveSource& source : sources_) {
        if (source.id == id) {
            return &source;
        }
    }
    return nullptr;
}

void LivePage::reload_sources() {
    QList<LiveSource> enabled;
    for (const LiveSource& source : load_live_sources()) {
        if (source.enabled) {
            enabled << source;
        }
    }
    if (enabled == sources_ && source_combo_->count() == sources_.size()) {
        return;  // 没变
    }
    sources_ = enabled;
    QString current = source_combo_->currentData().toString();
    if (current.isEmpty()) {
        current = QSettings().value(kCurrentSourceKey).toString();  // 刚打开：上次看的那个
    }
    source_combo_->clear();
    for (const LiveSource& source : sources_) {
        source_combo_->addItem(source.name, source.id);
    }
    const int index = source_combo_->findData(current);
    source_combo_->setCurrentIndex(index >= 0 ? index : 0);
    auto_pick_ = index < 0;  // 没有上次看的（或者它被删了）：自动选的，取不到就往下换
    const bool any = !sources_.isEmpty();
    empty_hint_->setVisible(!any);
    message_->hide();
    body_->setVisible(any);
    for (QWidget* widget : std::initializer_list<QWidget*>{source_combo_, filter_, status_, refresh_}) {
        widget->setVisible(any);
    }
    if (!any) {
        groups_.reset();
        groups_source_.clear();
        group_list_->clear();
        channels_->clear();
        return;
    }
    const LiveSource* source = current_source();
    if (source != nullptr && (source->id != groups_source_ || !groups_)) {
        load(false);
    }
}

void LivePage::load(bool force) {
    const LiveSource* source = current_source();
    if (source == nullptr) {
        return;
    }
    const quint64 generation = ++generation_;
    const QString id = source->id;
    status_->setText(QStringLiteral("正在取列表…"));
    refresh_->setEnabled(false);
    fetch_live_list(client_, *source, force, this, [this, generation, id](const std::expected<LiveGroups, QString>& result) {
        if (generation != generation_) {
            return;  // 又换了别的直播源
        }
        refresh_->setEnabled(true);
        if (!result) {
            groups_.reset();
            groups_source_.clear();
            group_list_->clear();
            channels_->clear();
            shown_.clear();
            const int index = source_combo_->currentIndex();
            if (auto_pick_ && index + 1 < source_combo_->count()) {
                // 自动选的那个取不到（直播列表常有失效的）：换下一个试试
                log_info("直播列表「{}」取不到（{}），换下一个", source_combo_->currentText().toStdString(), result.error().toStdString());
                source_combo_->setCurrentIndex(index + 1);
                load(false);
                return;
            }
            status_->setText(QStringLiteral("取不到列表：%1").arg(result.error()));
            status_->setToolTip(result.error());
            body_->hide();
            message_->setText(QStringLiteral("「%1」这个直播列表现在取不到（%2）。\n\n直播列表常有失效的：左上角换一个直播源，"
                                             "或者过一会儿点「刷新」再试；在「管理直播源」里可以删掉它、换个地址。")
                                  .arg(source_combo_->currentText(), result.error()));
            message_->show();
            return;
        }
        if (auto_pick_) {
            QSettings().setValue(kCurrentSourceKey, id);  // 自动换到的能用：下次直接从它开始
            auto_pick_ = false;
        }
        message_->hide();
        body_->show();
        groups_ = *result;
        groups_source_ = id;
        int channels = 0;
        for (const LiveGroup& group : *groups_) {
            channels += static_cast<int>(group.channels.size());
        }
        status_->setText(QStringLiteral("%1 个分组 · %2 个频道").arg(groups_->size()).arg(channels));
        status_->setToolTip(QString());
        fill_groups();
    });
}

void LivePage::fill_groups() {
    {
        const QSignalBlocker blocker(group_list_);
        group_list_->clear();
        for (const LiveGroup& group : *groups_) {
            auto* item = new QListWidgetItem(QStringLiteral("%1  ·  %2").arg(qstr(group.name)).arg(group.channels.size()), group_list_);
            item->setToolTip(qstr(group.name));
        }
        if (pending_group_ >= 0) {
            group_ = pending_group_;  // show_playing 要选中的
            pending_group_ = -1;
        } else {
            // 上次看的分组（按名字找：列表更新后下标可能变了）；没有就第一个
            const QString last = QSettings().value(kLastGroupKey).toString();
            group_ = 0;
            for (int i = 0; i < static_cast<int>(groups_->size()); ++i) {
                if (qstr((*groups_)[static_cast<std::size_t>(i)].name) == last) {
                    group_ = i;
                    break;
                }
            }
        }
        group_ = std::clamp(group_, 0, static_cast<int>(groups_->size()) - 1);
        group_list_->setCurrentRow(group_);
    }
    fill_channels();
}

void LivePage::fill_channels() {
    channels_->clear();
    shown_.clear();
    logos_requested_.clear();
    if (!groups_ || groups_->empty()) {
        return;
    }
    const QString keyword = channel_key(filter_->text());
    if (keyword.isEmpty()) {
        const LiveGroup& group = (*groups_)[static_cast<std::size_t>(std::clamp(group_, 0, static_cast<int>(groups_->size()) - 1))];
        for (int i = 0; i < static_cast<int>(group.channels.size()); ++i) {
            add_channel_item(channels_, group.channels[static_cast<std::size_t>(i)], lines_text(group.channels[static_cast<std::size_t>(i)]),
                             static_cast<int>(shown_.size()));
            shown_ << std::pair{group_, i};
        }
    } else {
        // 搜频道：全部分组里频道名含这个词的，小字写它在哪个分组
        for (int g = 0; g < static_cast<int>(groups_->size()) && shown_.size() < kMaxFilterHits; ++g) {
            const LiveGroup& group = (*groups_)[static_cast<std::size_t>(g)];
            for (int i = 0; i < static_cast<int>(group.channels.size()) && shown_.size() < kMaxFilterHits; ++i) {
                const LiveChannel& channel = group.channels[static_cast<std::size_t>(i)];
                if (channel_key(qstr(channel.name)).contains(keyword)) {
                    add_channel_item(channels_, channel, qstr(group.name), static_cast<int>(shown_.size()));
                    shown_ << std::pair{g, i};
                }
            }
        }
    }
    // show_playing 要选中的那个频道：选中、滚过去
    if (pending_channel_ >= 0) {
        for (int i = 0; i < shown_.size(); ++i) {
            if (shown_[i] == std::pair{group_, pending_channel_}) {
                channels_->setCurrentRow(i);
                channels_->scrollToItem(channels_->item(i), QAbstractItemView::PositionAtCenter);
                break;
            }
        }
        pending_channel_ = -1;
    }
    // 频道墙排好版以后才知道哪些露在外面：等这一轮事件处理完再取台标
    QMetaObject::invokeMethod(this, [this] { load_channel_logos(client_, channels_, logos_requested_); }, Qt::QueuedConnection);
}

void LivePage::show_playing(const LivePlay& play) {
    const int index = source_combo_->findData(play.source.id);
    if (index < 0) {
        return;  // 这个直播源在设置里关掉、删掉了
    }
    const bool same_source = index == source_combo_->currentIndex() && groups_source_ == play.source.id && groups_;
    auto_pick_ = false;
    source_combo_->setCurrentIndex(index);
    pending_group_ = play.group;
    pending_channel_ = play.channel;
    {
        const QSignalBlocker blocker(filter_);
        filter_->clear();
    }
    if (same_source) {
        fill_groups();
    } else {
        load(false);
    }
}

}  // namespace mp::ui
