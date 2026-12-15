#include "library_window.h"

#include <QComboBox>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QDateTime>
#include <QElapsedTimer>
#include <QHash>
#include <QMenu>
#include <QMessageBox>
#include <QPainter>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QScreen>
#include <QScrollArea>
#include <QScrollBar>
#include <QSettings>
#include <QCloseEvent>
#include <QShowEvent>
#include <QTabBar>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>
#include <tuple>

#include "core/bilibili.h"
#include "core/log.h"
#include "core/time_format.h"
#include "icons.h"
#include "live_page.h"
#include "poster_delegate.h"
#include "source_speed.h"
#include "source_switch_dialog.h"
#include "spotlight_banner.h"
#include "theme.h"
#include "vault_ui.h"

namespace mp::ui {

namespace {

// 海报墙：海报按 2:3 的比例，下面留两行字
constexpr QSize kPosterSize(150, 222);
constexpr QSize kPosterGrid(174, 282);
// 继续观看那一排小一号
// 选集：一格一集
constexpr QSize kEpisodeGrid(118, 38);
constexpr QSize kDetailPoster(200, 296);
constexpr int kItemDataRole = Qt::UserRole;       // 列表项对应的下标
constexpr int kItemPicRole = Qt::UserRole + 1;    // 列表项的海报地址：海报晚到时核对还是不是同一项
const QString kPrimarySourceKey = QStringLiteral("videoSources/primary");  // 上次逛的主源（编号）
const QString kGeometryKey = QStringLiteral("videoSources/windowGeometry");  // 影视窗口上次的位置和大小
const QString kModeKey = QStringLiteral("videoSources/libraryMode");        // 上次看的是影视（vod）还是直播（live）
// 首页"最新更新"那一排点"更多"时逛的特殊分类：主源的最新更新整页
const QString kLatestType = QStringLiteral("*latest*");
// 观看历史一行的小海报
constexpr QSize kHistoryListPoster(72, 106);
// 首页一排：比海报墙小一号，横着滚
constexpr QSize kRowPoster(132, 195);
constexpr QSize kRowGrid(152, 255);
constexpr int kSpotlightCount = 6;     // 首页横幅轮流放最新更新的前几部
constexpr int kPillHeight = 36;        // 顶栏的视频源、搜索框做成这么高的胶囊
constexpr int kHomeTopRows = 6;        // 首页最多列几个大类
constexpr int kHomeSubPerRow = 3;      // 每排并几个小类的第一页（太多首页要发几十个请求）
constexpr int kHomeRowItems = 24;      // 每排最多放几部
// 观看历史挑最快的源最多比这么久（取详情 + 每个源最多测 3 秒）：到点就用已经比出来的
constexpr int kCompareBudgetMs = 4500;

// 有的源把"演员""新闻资讯""电影解说"也当分类，里面不是能看的片子（或者是图文），不放进分类栏和首页
bool is_video_category(const QString& name) {
    for (const char* word : {"演员", "明星", "资讯", "新闻", "解说", "公告"}) {
        if (name.contains(QString::fromUtf8(word))) {
            return false;
        }
    }
    return true;
}

// 分类标签，标签多了左右有箭头翻。大类：一排胶囊，选中的是琥珀到橙的渐变底、深色粗字；
// 小类：一排文字，选中的琥珀色、下面一道琥珀色的线（"暖色影院"的样子，见 theme.h）
QTabBar* make_category_tabs(bool small, QWidget* parent) {
    auto* tabs = new QTabBar(parent);
    tabs->setDrawBase(false);
    tabs->setExpanding(false);
    tabs->setUsesScrollButtons(true);
    tabs->setElideMode(Qt::ElideNone);
    tabs->setCursor(Qt::PointingHandCursor);
    if (small) {
        tabs->setStyleSheet(
            QStringLiteral("QTabBar::tab { background: transparent; border: none; border-bottom: 2px solid transparent;"
                           " padding: 4px 10px; margin-right: 6px; color: %1; font-size: 13px; }"
                           "QTabBar::tab:hover { color: %2; }"
                           "QTabBar::tab:selected { color: %3; border-bottom: 2px solid %4; font-weight: bold; }")
                .arg(theme::kTextSecondary.name(), theme::kText.name(), theme::kAccentHover.name(), theme::kAccent.name()));
    } else {
        tabs->setStyleSheet(
            QStringLiteral("QTabBar::tab { background: transparent; border: none; border-radius: 14px;"
                           " padding: 6px 16px; margin-right: 6px; color: %1; font-size: 14px; }"
                           "QTabBar::tab:hover:!selected { color: %2; background: rgba(255, 255, 255, 14); }"
                           "QTabBar::tab:selected { color: %3; background: %4; font-weight: bold; }")
                .arg(theme::kTextSecondary.name(), theme::kText.name(), theme::kOnAccent.name(), theme::accent_gradient()));
    }
    return tabs;
}

QString qstr(const std::string& text) { return QString::fromStdString(text); }

// 还没下载好（或者没有）海报时的占位图：深色底上一个播放图标（详情窗口用；海报墙上的由 PosterDelegate 画）
QPixmap make_placeholder(const QSize& size) {
    QPixmap pixmap(size);
    pixmap.fill(Qt::transparent);
    QPainter painter(&pixmap);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setPen(Qt::NoPen);
    painter.setBrush(theme::kSurfaceRaised);
    painter.drawRoundedRect(QRectF(0, 0, size.width(), size.height()), 10, 10);
    const qreal icon = std::min(size.width(), size.height()) * 0.32;
    paint_icon(painter, Icon::PlayCircle,
               QRectF((size.width() - icon) / 2, (size.height() - icon) / 2, icon, icon), theme::kTextDisabled);
    return pixmap;
}

QListWidget* make_poster_view(const QSize& icon, const QSize& grid, bool horizontal, QWidget* parent) {
    auto* view = new QListWidget(parent);
    view->setObjectName(QStringLiteral("posterWall"));  // 全局样式里：透明底、没有边框
    // 海报自己画（圆角、左上角标签、悬停的播放圆钮），见 poster_delegate.h
    view->setItemDelegate(new PosterDelegate(icon, grid, view));
    view->setMouseTracking(true);
    view->viewport()->setAttribute(Qt::WA_Hover);
    view->viewport()->setCursor(Qt::PointingHandCursor);
    view->setViewMode(QListView::IconMode);
    view->setIconSize(icon);
    view->setGridSize(grid);
    view->setMovement(QListView::Static);
    view->setResizeMode(QListView::Adjust);
    view->setUniformItemSizes(true);
    view->setWordWrap(true);
    view->setTextElideMode(Qt::ElideRight);
    view->setSelectionMode(QAbstractItemView::SingleSelection);
    if (horizontal) {
        // 继续观看：一排横着放，左右滚动
        view->setFlow(QListView::LeftToRight);
        view->setWrapping(false);
        view->setFixedHeight(grid.height() + 14);  // 下面留出细滚动条
        view->setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);
        view->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    }
    return view;
}

QString position_text(const WatchRecord& record) {
    if (watched_to_end(record)) {
        return QStringLiteral("看完了");
    }
    return QStringLiteral("看到 %1").arg(qstr(format_duration(record.position)));
}

// 一条观看记录看到哪了：比几个源里哪个看得最远用。先比集数（集名里的数字，"第71集"→71；没有数字就按第几个），
// 再比那一集看完了没有，最后比看到第几秒
std::tuple<long long, int, double> progress_key(const WatchRecord& record) {
    const std::optional<long long> number = cms_episode_number(record.episode_name.toStdString());
    return {number ? *number : record.episode + 1, watched_to_end(record) ? 1 : 0, record.position};
}

// 照一条观看记录换源时要找的那一集。记录里没存那条线路一共几集：集名里没有集数的（"正片""HD中字"）当电影，
// 有集数的当连续剧（几集都行，只要不是 1）。看完了的从头放
SwitchTarget switch_target(const WatchRecord& record) {
    const bool numbered = cms_episode_number(record.episode_name.toStdString()).has_value();
    return SwitchTarget{record.name,
                        record.episode_name,
                        record.episode,
                        numbered ? std::max(record.episode + 1, 2) : 1,
                        record.source_id,
                        record.video_id,
                        watched_to_end(record) ? 0.0 : record.position};
}

}  // namespace

// ============================================================================
// 视频源窗口
// ============================================================================

LibraryWindow::LibraryWindow(CmsClient& client, QWidget* parent)
    : QWidget(parent), client_(client), speed_(new SpeedProbe(this)) {
    // 单独的窗口（和播放窗口分开，边看边选）：上次的位置大小，第一次打开 1280×860
    if (!restoreGeometry(QSettings().value(kGeometryKey).toByteArray())) {
        resize(1280, 860);
    }
    // 兜底修正：旧版长状态文案可能曾把窗口撑宽超屏并写入设置，还原时超出屏幕可用范围则自动收回
    if (!isMaximized()) {
        if (QScreen* scr = screen() != nullptr ? screen() : QGuiApplication::primaryScreen()) {
            const QRect avail = scr->availableGeometry();
            if (width() > avail.width() || height() > avail.height()) {
                const int w = std::min(width(), std::min(1280, avail.width()));
                const int h = std::min(height(), std::min(860, avail.height()));
                resize(w, h);
                move(avail.center() - QPoint(w / 2, h / 2));
            }
        }
    }

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(18, 16, 18, 14);
    layout->setSpacing(10);

    auto* top = new QHBoxLayout;
    top->setSpacing(10);
    // 左上角「影视 | 直播」：选中的是亮字、下面一道琥珀色的线，另一个灰字
    const QString mode_style =
        QStringLiteral("QPushButton { background: transparent; border: none; border-bottom: 3px solid transparent;"
                       " border-radius: 0; padding: 2px 4px 4px 4px; min-height: 0; color: %1; font-size: 20px; font-weight: bold; }"
                       "QPushButton:hover:!checked { color: %2; }"
                       "QPushButton:checked { color: %2; border-bottom: 3px solid %3; }")
            .arg(theme::kTextSecondary.name(), theme::kText.name(), theme::kAccent.name());
    vod_tab_ = new QPushButton(QStringLiteral("影视"), this);
    live_tab_ = new QPushButton(QStringLiteral("直播"), this);
    for (QPushButton* tab : {vod_tab_, live_tab_}) {
        tab->setCheckable(true);
        tab->setCursor(Qt::PointingHandCursor);
        tab->setStyleSheet(mode_style);
        top->addWidget(tab);
    }
    vod_tab_->setToolTip(QStringLiteral("视频源里的电影、剧集"));
    live_tab_->setToolTip(QStringLiteral("直播源里的电视频道、直播间"));
    connect(vod_tab_, &QPushButton::clicked, this, [this] { set_live_mode(false); });
    connect(live_tab_, &QPushButton::clicked, this, [this] { set_live_mode(true); });
    top->addSpacing(8);
    source_combo_ = new QComboBox(this);
    source_combo_->setObjectName(QStringLiteral("sourceCombo"));
    source_combo_->setMinimumWidth(140);
    source_combo_->setFixedHeight(kPillHeight);  // 和搜索框一样高的胶囊（样式表里的圆角是这个高度的一半）
    source_combo_->setToolTip(QStringLiteral("按分类逛的是这个视频源（主源）；搜索会搜全部启用的视频源"));
    top->addWidget(source_combo_);
    search_ = new QLineEdit(this);
    search_->setObjectName(QStringLiteral("searchBox"));
    search_->setPlaceholderText(QStringLiteral("搜片名，在全部视频源里找（回车）；清空再回车回到分类"));
    search_->setClearButtonEnabled(true);
    search_->setFixedHeight(kPillHeight);
    // 左边的放大镜：点它和回车一样开始搜
    QAction* search_action = search_->addAction(make_icon(Icon::Search, theme::kTextSecondary), QLineEdit::LeadingPosition);
    search_action->setToolTip(QStringLiteral("搜索"));
    top->addWidget(search_, 1);
    live_spacer_ = new QWidget(this);
    live_spacer_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    live_spacer_->hide();
    top->addWidget(live_spacer_, 1);
    // 观看历史单独一页：点一下进去，再点一下（或点任何分类标签）回来
    history_button_ = new QPushButton(make_icon(Icon::History, theme::kText), QStringLiteral("观看历史"), this);
    history_button_->setCheckable(true);
    history_button_->setProperty("pill", true);
    top->addWidget(history_button_);
    connect(history_button_, &QPushButton::clicked, this, [this](bool checked) {
        if (checked) {
            reload_history();
            show_page(Page::History);
        } else {
            browse(browse_type_, browse_title_);  // 回到刚才逛的地方
        }
    });
    manage_button_ = new QPushButton(make_icon(Icon::Settings, theme::kText), QStringLiteral("管理视频源"), this);
    manage_button_->setProperty("pill", true);
    top->addWidget(manage_button_);
    // 「☰」：主窗口那排菜单（打开文件、截图、录屏、加密、设置、帮助……）都在里面
    more_button_ = new QPushButton(make_icon(Icon::Menu, theme::kText), QString(), this);
    more_button_->setProperty("pill", true);
    more_button_->setFixedWidth(42);
    more_button_->setToolTip(QStringLiteral("菜单：打开文件、截图、录屏、加密、设置……"));
    more_button_->hide();
    top->addWidget(more_button_);
    layout->addLayout(top);
    connect(search_, &QLineEdit::returnPressed, this, &LibraryWindow::start_search);
    connect(search_action, &QAction::triggered, this, &LibraryWindow::start_search);
    connect(source_combo_, &QComboBox::activated, this, [this] {
        QSettings().setValue(kPrimarySourceKey, source_combo_->currentData());  // 下次打开还是它
        load_categories();
    });
    connect(manage_button_, &QPushButton::clicked, this, [this] {
        if (live_mode_) {
            emit manage_lives_requested();
        } else {
            emit manage_sources_requested();
        }
    });

    // 影视那一块：分类标签、首页、海报墙、观看历史（切到直播时整块藏起来）
    vod_page_ = new QWidget(this);
    auto* vod_layout = new QVBoxLayout(vod_page_);
    vod_layout->setContentsMargins(0, 0, 0, 0);
    vod_layout->setSpacing(10);

    // 分类：大类一排、小类一排（账号同步的状态在最下面一行，不和分类抢地方）
    top_tabs_ = make_category_tabs(false, this);
    vod_layout->addWidget(top_tabs_);
    sub_tabs_ = make_category_tabs(true, this);
    sub_tabs_->hide();
    vod_layout->addWidget(sub_tabs_);
    // 用 tabBarClicked 而不是 currentChanged：再点一下当前的标签也要回到它（比如搜索完想回到这个分类）
    connect(top_tabs_, &QTabBar::tabBarClicked, this, [this](int index) {
        if (index >= 0) {
            select_top_category(index);
        }
    });
    connect(sub_tabs_, &QTabBar::tabBarClicked, this, [this](int index) {
        if (index >= 0 && index < sub_categories_.size()) {
            browse(sub_categories_[index].id, sub_categories_[index].name);
        }
    });

    // 还没配置视频源
    empty_hint_ = new QWidget(this);
    auto* empty_layout = new QVBoxLayout(empty_hint_);
    empty_layout->addStretch(1);
    auto* empty_text = new QLabel(QStringLiteral("还没有添加视频源。\n在「设置 → 视频源」里填上你自己的视频服务器地址（苹果CMS 接口），"
                                                 "就能在这里搜索、播放。"),
                                  empty_hint_);
    empty_text->setAlignment(Qt::AlignCenter);
    empty_text->setWordWrap(true);
    empty_layout->addWidget(empty_text);
    auto* add_source = make_primary(QStringLiteral("添加视频源…"), empty_hint_);
    connect(add_source, &QPushButton::clicked, this, &LibraryWindow::manage_sources_requested);
    auto* add_row = new QHBoxLayout;
    add_row->addStretch(1);
    add_row->addWidget(add_source);
    add_row->addStretch(1);
    empty_layout->addLayout(add_row);
    empty_layout->addStretch(2);
    vod_layout->addWidget(empty_hint_, 1);

    content_ = new QWidget(this);
    auto* content_layout = new QVBoxLayout(content_);
    content_layout->setContentsMargins(0, 0, 0, 0);
    content_layout->setSpacing(8);

    // 首页：一排一排（build_home 往 home_rows_layout_ 里放）
    home_ = new QScrollArea(content_);
    home_->setWidgetResizable(true);
    home_->setFrameShape(QFrame::NoFrame);
    home_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    auto* home_page = new QWidget(home_);
    auto* home_layout = new QVBoxLayout(home_page);
    home_layout->setContentsMargins(0, 4, 8, 0);
    home_layout->setSpacing(10);
    banner_ = new SpotlightBanner(home_page);
    home_layout->addWidget(banner_);
    connect(banner_, &SpotlightBanner::open_requested, this, [this](int index) {
        if (!home_rows_.isEmpty() && index >= 0 && index < home_rows_.first().videos.size()) {
            open_video(home_rows_.first().videos[index]);  // 横幅放的是第一排（最新更新）的前几部
        }
    });
    home_rows_layout_ = new QVBoxLayout;
    home_rows_layout_->setSpacing(6);
    home_layout->addLayout(home_rows_layout_);
    home_layout->addStretch(1);
    home_->setWidget(home_page);
    content_layout->addWidget(home_, 1);

    // 观看历史页：一行一部（小海报 + 片名、看到第几集几分、来自哪个源、什么时候看的），双击接着看，右键换源、删除。
    // 同一部片子在几个源里看过的归成一行，显示最近看的那个源，别的源列在后面
    history_page_ = new QWidget(content_);
    auto* history_layout = new QVBoxLayout(history_page_);
    history_layout->setContentsMargins(0, 0, 0, 0);
    history_layout->setSpacing(8);
    auto* history_head = new QHBoxLayout;
    auto* history_title = new QLabel(QStringLiteral("观看历史"), history_page_);
    history_title->setProperty("section", true);
    history_head->addWidget(history_title);
    history_status_ = new QLabel(history_page_);
    history_status_->setProperty("secondary", true);
    history_status_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    history_status_->setMinimumWidth(0);
    history_head->addWidget(history_status_, 1);
    auto* clear = new QPushButton(QStringLiteral("清空历史…"), history_page_);
    connect(clear, &QPushButton::clicked, this, &LibraryWindow::clear_history);
    history_head->addWidget(clear);
    history_layout->addLayout(history_head);
    history_view_ = new QListWidget(history_page_);
    history_view_->setObjectName(QStringLiteral("posterWall"));
    history_view_->setItemDelegate(new HistoryDelegate(kHistoryListPoster, history_view_));
    history_view_->setMouseTracking(true);
    history_view_->viewport()->setAttribute(Qt::WA_Hover);
    history_view_->setIconSize(kHistoryListPoster);
    history_view_->setSpacing(2);
    history_view_->setUniformItemSizes(true);
    history_view_->setContextMenuPolicy(Qt::CustomContextMenu);
    history_layout->addWidget(history_view_, 1);
    content_layout->addWidget(history_page_, 1);
    connect(history_view_, &QListWidget::itemActivated, this, [this](QListWidgetItem* item) {
        const int index = item->data(kItemDataRole).toInt();
        if (index >= 0 && index < history_groups_.size()) {
            resume(history_[history_groups_[index].first()]);  // 几个源都看过的：接着看得最远的那个源（排在组里第一个）
        }
    });
    connect(history_view_, &QListWidget::customContextMenuRequested, this, &LibraryWindow::show_history_menu);

    // 海报墙：分类、"最新更新"整页、搜索结果
    grid_ = new QWidget(content_);
    auto* grid_layout = new QVBoxLayout(grid_);
    grid_layout->setContentsMargins(0, 0, 0, 0);
    grid_layout->setSpacing(8);
    auto* heading_row = new QHBoxLayout;
    heading_ = new QLabel(grid_);
    heading_->setProperty("section", true);
    heading_->setMaximumWidth(420);
    heading_row->addWidget(heading_);
    status_ = new QLabel(grid_);
    status_->setProperty("secondary", true);
    // 单行状态栏禁止用文字长度撑宽整个顶层窗口（多源报错时详细列表放到悬停提示里）
    status_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    status_->setMinimumWidth(0);
    heading_row->addWidget(status_, 1);
    grid_layout->addLayout(heading_row);
    // 搜索时：频道名对得上的直播频道列一排在海报墙上面（单击就放），见 search_live
    live_hits_box_ = new QWidget(grid_);
    auto* hits_layout = new QVBoxLayout(live_hits_box_);
    hits_layout->setContentsMargins(0, 0, 0, 0);
    hits_layout->setSpacing(4);
    live_hits_title_ = new QLabel(live_hits_box_);
    live_hits_title_->setProperty("secondary", true);
    hits_layout->addWidget(live_hits_title_);
    live_hits_ = make_channel_view(true, live_hits_box_);
    hits_layout->addWidget(live_hits_);
    live_hits_box_->hide();
    grid_layout->addWidget(live_hits_box_);
    connect(live_hits_, &QListWidget::itemClicked, this, [this](QListWidgetItem* item) {
        const int index = item->data(Qt::UserRole).toInt();
        if (index >= 0 && index < live_hit_plays_.size()) {
            emit live_requested(live_hit_plays_[index]);
        }
    });
    connect(live_hits_->horizontalScrollBar(), &QScrollBar::valueChanged, this,
            [this] { load_channel_logos(client_, live_hits_, live_hit_logos_); });
    results_ = make_poster_view(kPosterSize, kPosterGrid, false, grid_);
    grid_layout->addWidget(results_, 1);
    content_layout->addWidget(grid_, 1);
    connect(results_, &QListWidget::itemActivated, this, [this](QListWidgetItem* item) {
        const int index = item->data(kItemDataRole).toInt();
        if (index >= 0 && index < videos_.size()) {
            open_video(videos_[index]);
        }
    });

    auto* paging = new QHBoxLayout;
    // 左下角：账号同步的状态（没登录时带"去登录"链接）；双击打开的提示放在海报墙的悬停提示里
    sync_label_ = new QLabel(content_);
    sync_label_->setProperty("secondary", true);
    sync_label_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    sync_label_->setMinimumWidth(0);
    sync_label_->setTextFormat(Qt::RichText);
    connect(sync_label_, &QLabel::linkActivated, this, &LibraryWindow::account_requested);
    paging->addWidget(sync_label_, 1);
    results_->setToolTip(QStringLiteral("双击打开；内容来自你自己配置的视频源"));
    prev_page_ = new QPushButton(QStringLiteral("上一页"), content_);
    page_label_ = new QLabel(content_);
    next_page_ = new QPushButton(QStringLiteral("下一页"), content_);
    paging->addWidget(prev_page_);
    paging->addWidget(page_label_);
    paging->addWidget(next_page_);
    // 翻页按钮只在海报墙那一页有用：首页时跟着藏起来（同步状态那一行留着）
    for (QWidget* widget : std::initializer_list<QWidget*>{prev_page_, page_label_, next_page_}) {
        widget->setProperty("gridOnly", true);
    }
    content_layout->addLayout(paging);
    connect(prev_page_, &QPushButton::clicked, this, [this] { load_page(page_ - 1); });
    connect(next_page_, &QPushButton::clicked, this, [this] { load_page(page_ + 1); });
    prev_page_->setEnabled(false);
    next_page_->setEnabled(false);
    vod_layout->addWidget(content_, 1);
    layout->addWidget(vod_page_, 1);

    // 直播那一块
    live_page_ = new LivePage(client_, this);
    live_page_->hide();
    layout->addWidget(live_page_, 1);
    connect(live_page_, &LivePage::play_requested, this, &LibraryWindow::live_requested);
    connect(live_page_, &LivePage::manage_requested, this, &LibraryWindow::manage_lives_requested);

    reload_sources();
    reload_history();
    // 上次看的是直播就还是直播；没配视频源、只有直播源的也直接到直播
    const bool no_vod = source_combo_->count() == 0;
    set_live_mode(QSettings().value(kModeKey).toString() == QLatin1String("live") || (no_vod && live_page_->has_sources()));
}

void LibraryWindow::set_live_mode(bool live) {
    live_mode_ = live;
    vod_tab_->setChecked(!live);
    live_tab_->setChecked(live);
    vod_page_->setVisible(!live);
    live_page_->setVisible(live);
    // 顶栏的主源、搜索框、观看历史只属于影视；直播的选源、搜频道在直播页自己那一行
    for (QWidget* widget : std::initializer_list<QWidget*>{source_combo_, search_, history_button_}) {
        widget->setVisible(!live);
    }
    live_spacer_->setVisible(live);
    manage_button_->setText(live ? QStringLiteral("管理直播源") : QStringLiteral("管理视频源"));
    QSettings().setValue(kModeKey, live ? QStringLiteral("live") : QStringLiteral("vod"));
    if (live) {
        live_page_->reload_sources();
    }
}

void LibraryWindow::show_live(const LivePlay& play) {
    set_live_mode(true);
    live_page_->show_playing(play);
}

void LibraryWindow::search_live(const QString& keyword) {
    constexpr int kMaxHits = 40;
    const quint64 generation = ++live_search_generation_;
    live_hit_plays_.clear();
    live_hits_->clear();
    live_hit_logos_.clear();
    live_hits_box_->hide();
    const QString key = QString::fromStdString(cms_title_key(keyword.toStdString()));
    if (key.isEmpty()) {
        return;
    }
    for (const LiveSource& source : load_live_sources()) {
        if (!source.enabled) {
            continue;
        }
        // 几个直播源各自回来，回来一个并进去一个
        fetch_live_list(client_, source, false, this, [this, generation, source, key](const std::expected<LiveGroups, QString>& result) {
            if (generation != live_search_generation_ || !result) {
                return;
            }
            const LiveGroups& groups = *result;
            for (int g = 0; g < static_cast<int>(groups->size()) && live_hit_plays_.size() < kMaxHits; ++g) {
                const LiveGroup& group = (*groups)[static_cast<std::size_t>(g)];
                for (int c = 0; c < static_cast<int>(group.channels.size()) && live_hit_plays_.size() < kMaxHits; ++c) {
                    const LiveChannel& channel = group.channels[static_cast<std::size_t>(c)];
                    if (!QString::fromStdString(cms_title_key(channel.name)).contains(key)) {
                        continue;
                    }
                    add_channel_item(live_hits_, channel, QStringLiteral("%1 · %2").arg(source.name, qstr(group.name)),
                                     static_cast<int>(live_hit_plays_.size()));
                    live_hit_plays_ << LivePlay{source, groups, g, c, 0};
                }
            }
            if (!live_hit_plays_.isEmpty()) {
                live_hits_title_->setText(QStringLiteral("直播频道（%1）").arg(live_hit_plays_.size()));
                live_hits_box_->show();
                QMetaObject::invokeMethod(
                    this, [this] { load_channel_logos(client_, live_hits_, live_hit_logos_); }, Qt::QueuedConnection);
            }
        });
    }
}

void LibraryWindow::showEvent(QShowEvent* event) {
    QWidget::showEvent(event);
    if (event->spontaneous()) {
        return;
    }
    // 从播放切回影视页：设置里可能改了视频源，刚看的进度要进观看历史，别的电脑上可能刚看过（同步一下）
    reload_sources();
    reload_history();
    emit refresh_requested();
    if (primary_source() == nullptr || shown_page_ == Page::History) {
        return;
    }
    // 第一次打开（或者换主源后还没加载过）：首页就加载各排，在海报墙那一页就加载第 1 页
    if (browse_type_.isEmpty() && keyword_.isEmpty()) {
        if (!home_loaded_) {
            load_home();
        }
    } else if (videos_.isEmpty() && pending_ == 0) {
        load_page(1);
    }
}

void LibraryWindow::closeEvent(QCloseEvent* event) {
    QSettings().setValue(kGeometryKey, saveGeometry());
    QWidget::closeEvent(event);
    hide();
    emit closed();
}

void LibraryWindow::changeEvent(QEvent* event) {
    QWidget::changeEvent(event);
    if (event->type() == QEvent::ActivationChange && isActiveWindow()) {
        // 切回这个窗口：设置里可能改了视频源，播放器可能记了新的观看进度；别的电脑上可能刚看过（同步一下）
        reload_sources();
        reload_history();
        emit refresh_requested();
    }
}

void LibraryWindow::reload_sources() {
    live_page_->reload_sources();  // 直播源也可能在设置里改了（没变时它自己不动）
    const QList<VideoSource> sources = load_video_sources();
    if (sources == sources_ && source_combo_->count() > 0) {
        return;  // 没变
    }
    sources_ = sources;
    QString current = source_combo_->currentData().toString();
    if (current.isEmpty()) {
        current = QSettings().value(kPrimarySourceKey).toString();  // 刚打开窗口：上次逛的那个
    }
    source_combo_->clear();
    for (const VideoSource& source : sources_) {
        if (source.enabled) {
            source_combo_->addItem(source.name, source.id);
        }
    }
    const int index = source_combo_->findData(current);
    source_combo_->setCurrentIndex(index >= 0 ? index : 0);
    const bool any = source_combo_->count() > 0;
    empty_hint_->setVisible(!any);
    content_->setVisible(any);
    search_->setEnabled(any);
    source_combo_->setEnabled(any);

    // 视频源变了（刚加了第一个、删了一个……）：还没回来的结果作废，按新的列表重新加载
    ++generation_;
    pending_ = 0;
    videos_.clear();
    results_->clear();
    status_->clear();
    prev_page_->setEnabled(false);
    next_page_->setEnabled(false);
    page_label_->clear();
    load_categories();  // 主源可能换了（删掉了原来那个）：分类重新取，回到首页
    reload_history();   // 删掉了的视频源，它的观看记录不再显示
}

void LibraryWindow::set_sync_status(const QString& text) {
    // 没登录、没输入密钥时给个链接，点了打开账号对话框
    const bool need_account = text.startsWith(QStringLiteral("登录")) || text.contains(QStringLiteral("还没输入密钥"));
    sync_label_->setText(need_account ? QStringLiteral("%1 <a href=\"account\">去登录</a>").arg(text.toHtmlEscaped())
                                      : text.toHtmlEscaped());
    sync_label_->setToolTip(text);
}

const VideoSource* LibraryWindow::primary_source() const { return find_source(source_combo_->currentData().toString()); }

QString LibraryWindow::latest_title() const {
    const VideoSource* source = primary_source();
    if (source == nullptr || !is_bili_source(source->url.toStdString())) {
        return QStringLiteral("最新更新");
    }
    return bili_class_list_url(source->url.toStdString()).empty() ? QStringLiteral("B 站热门") : QStringLiteral("播放最多");
}

void LibraryWindow::load_categories() {
    const quint64 generation = ++categories_generation_;
    categories_.clear();
    top_categories_.clear();
    sub_categories_.clear();
    while (top_tabs_->count() > 0) {
        top_tabs_->removeTab(0);
    }
    top_tabs_->addTab(QStringLiteral("首页"));
    sub_tabs_->hide();
    keyword_.clear();
    search_->clear();
    build_home();  // 分类回来之前先只有"最新更新"一排（源不给分类时首页就是这一排）
    browse({}, latest_title());
    const VideoSource* source = primary_source();
    if (source == nullptr) {
        return;
    }
    client_.categories(*source, this, [this, generation](const std::expected<QList<CmsCategory>, QString>& result) {
        if (generation != categories_generation_ || !result) {
            return;  // 换了主源；或者这个源没给分类，那就只有首页
        }
        for (const CmsCategory& category : *result) {
            if (is_video_category(category.name)) {
                categories_ << category;
            }
        }
        for (const CmsCategory& category : categories_) {
            if (category.parent_id.isEmpty()) {
                top_categories_ << category;
                top_tabs_->addTab(category.name);
            }
        }
        // 分类到了：首页按大类重排一遍
        build_home();
        if (browse_type_.isEmpty() && keyword_.isEmpty() && isVisible()) {
            load_home();
        }
    });
}

QList<CmsCategory> LibraryWindow::children_of(const QString& parent_id) const {
    QList<CmsCategory> children;
    for (const CmsCategory& category : categories_) {
        if (category.parent_id == parent_id) {
            children << category;
        }
    }
    return children;
}

void LibraryWindow::show_page(Page page) {
    shown_page_ = page;
    home_->setVisible(page == Page::Home);
    grid_->setVisible(page == Page::Grid);
    history_page_->setVisible(page == Page::History);
    history_button_->setChecked(page == Page::History);
    // 翻页按钮只在海报墙那一页有用（同步状态那一行留着）
    for (QWidget* widget : std::initializer_list<QWidget*>{prev_page_, page_label_, next_page_}) {
        widget->setVisible(page == Page::Grid);
    }
}

void LibraryWindow::clear_history() {
    if (history_.isEmpty()) {
        return;
    }
    const auto answer = QMessageBox::question(
        this, QStringLiteral("清空观看历史"),
        QStringLiteral("清空全部 %1 条观看历史？登录了账号的话，别的电脑上的也会一起清掉。").arg(history_.size()));
    if (answer != QMessageBox::Yes) {
        return;
    }
    // 逐条删：每条都留下删除标记，同步时别的电脑上的那份才不会把它们带回来
    for (const WatchRecord& record : load_watch_history()) {
        remove_watch(record.source_id, record.video_id);
    }
    reload_history();
}

void LibraryWindow::build_home() {
    ++home_generation_;  // 旧的请求作废
    home_loaded_ = false;
    for (const HomeRow& row : home_rows_) {
        // 每排是"标题行 + 海报列表"包在一个小容器里，整个删掉
        delete row.view->parentWidget();
    }
    home_rows_.clear();
    QList<HomeRow> rows;
    rows << HomeRow{latest_title(), 0, {}, nullptr, {}, 0};
    banner_->set_tag(latest_title());
    for (int i = 0; i < top_categories_.size() && rows.size() <= kHomeTopRows; ++i) {
        const CmsCategory& top = top_categories_[i];
        QStringList ids;
        for (const CmsCategory& child : children_of(top.id).mid(0, kHomeSubPerRow)) {
            ids << child.id;
        }
        if (ids.isEmpty()) {
            ids << top.id;  // 没有小类的大类（如"短剧"）：片子直接挂在它上面
        }
        rows << HomeRow{top.name, i + 1, ids, nullptr, {}, 0};
    }
    for (int r = 0; r < rows.size(); ++r) {
        HomeRow& row = rows[r];
        auto* box = new QWidget;
        auto* box_layout = new QVBoxLayout(box);
        box_layout->setContentsMargins(0, 6, 0, 0);
        box_layout->setSpacing(4);
        auto* title_row = new QHBoxLayout;
        auto* title = new QLabel(row.title, box);
        title->setProperty("section", true);
        title_row->addWidget(title);
        title_row->addStretch(1);
        auto* more = new QPushButton(QStringLiteral("更多  ›"), box);
        more->setStyleSheet(QStringLiteral("QPushButton { color: %1; } QPushButton:hover { color: %2; }")
                                .arg(theme::kTextSecondary.name(), theme::kAccentHover.name()));
        more->setFlat(true);
        more->setCursor(Qt::PointingHandCursor);
        const int top_index = row.top_index;
        connect(more, &QPushButton::clicked, this, [this, top_index] {
            if (top_index == 0) {
                browse(kLatestType, latest_title());  // "最新更新"的整页（能翻页）
            } else {
                select_top_category(top_index);
            }
        });
        title_row->addWidget(more);
        box_layout->addLayout(title_row);
        row.view = make_poster_view(kRowPoster, kRowGrid, true, box);
        connect(row.view, &QListWidget::itemActivated, this, [this, r](QListWidgetItem* item) {
            const int index = item->data(kItemDataRole).toInt();
            if (r < home_rows_.size() && index >= 0 && index < home_rows_[r].videos.size()) {
                open_video(home_rows_[r].videos[index]);
            }
        });
        box_layout->addWidget(row.view);
        home_rows_layout_->addWidget(box);
    }
    home_rows_ = rows;
}

void LibraryWindow::load_home() {
    const VideoSource* source = primary_source();
    if (source == nullptr) {
        return;
    }
    home_loaded_ = true;
    const quint64 generation = ++home_generation_;
    banner_->set_videos({});
    for (int r = 0; r < home_rows_.size(); ++r) {
        HomeRow& row = home_rows_[r];
        row.videos.clear();
        row.view->clear();
        row.pending = row.type_ids.isEmpty() ? 1 : static_cast<int>(row.type_ids.size());
        auto handler = [this, r, generation](const std::expected<CmsPage, QString>& result) {
            if (generation != home_generation_ || r >= home_rows_.size()) {
                return;  // 换了主源、重排了首页
            }
            HomeRow& target = home_rows_[r];
            --target.pending;
            if (result) {
                target.videos << result->videos;
            }
            if (target.pending > 0) {
                return;
            }
            // 几个小类的第一页并在一起：按更新时间从新到旧，同一部只留一次
            std::ranges::stable_sort(target.videos, [](const CmsVideo& a, const CmsVideo& b) { return a.time > b.time; });
            QStringList seen;
            QList<CmsVideo> unique;
            for (const CmsVideo& video : target.videos) {
                if (!seen.contains(video.id) && unique.size() < kHomeRowItems) {
                    seen << video.id;
                    unique << video;
                }
            }
            target.videos = unique;
            for (int i = 0; i < target.videos.size(); ++i) {
                const CmsVideo& video = target.videos[i];
                add_poster_item(target.view, video.name, video.remarks, {}, video.pic, i);
            }
            if (r == 0) {
                // 第一排（最新更新）的前几部放到横幅里轮流展示；横幅里的海报大一号，单独要一份（网络缓存里有，不会再下一遍）
                const QList<CmsVideo> featured = target.videos.mid(0, kSpotlightCount);
                banner_->set_videos(featured);
                for (int i = 0; i < featured.size(); ++i) {
                    client_.poster(featured[i].pic, SpotlightBanner::poster_size(), this,
                                   [this, i, generation](const QPixmap& pixmap) {
                                       if (generation == home_generation_) {
                                           banner_->set_poster(i, pixmap);
                                       }
                                   });
                }
            }
            // 这一排什么都没拿到（源出错、分类是空的）：整排藏起来，不留一块空地
            target.view->parentWidget()->setVisible(!target.videos.isEmpty());
        };
        if (row.type_ids.isEmpty()) {
            client_.latest(*source, 1, this, handler);
        } else {
            for (const QString& id : row.type_ids) {
                client_.category(*source, id, 1, this, handler);
            }
        }
    }
}

void LibraryWindow::select_top_category(int index) {
    top_tabs_->setCurrentIndex(index);
    sub_categories_.clear();
    while (sub_tabs_->count() > 0) {
        sub_tabs_->removeTab(0);
    }
    if (index <= 0 || index > top_categories_.size()) {
        sub_tabs_->hide();
        browse({}, latest_title());
        return;
    }
    const CmsCategory& top = top_categories_[index - 1];
    for (const CmsCategory& category : categories_) {
        if (category.parent_id == top.id) {
            sub_categories_ << category;
            sub_tabs_->addTab(category.name);
        }
    }
    sub_tabs_->setVisible(!sub_categories_.isEmpty());
    if (sub_categories_.isEmpty()) {
        browse(top.id, top.name);  // 没有小类的大类（如"短剧"）：片子直接挂在它上面
    } else {
        // 片子都挂在小类上，按大类查是空的：默认选中第一个小类
        sub_tabs_->setCurrentIndex(0);
        browse(sub_categories_.first().id, sub_categories_.first().name);
    }
}

void LibraryWindow::browse(const QString& type_id, const QString& title) {
    browse_type_ = type_id;
    browse_title_ = title;
    keyword_.clear();
    search_->clear();
    ++live_search_generation_;  // 不搜了：直播频道那排收起来，还没回来的结果作废
    live_hits_box_->hide();
    const bool home = type_id.isEmpty();
    show_page(home ? Page::Home : Page::Grid);
    if (home) {
        top_tabs_->setCurrentIndex(0);
        sub_tabs_->hide();
    }
    if (!isVisible() || primary_source() == nullptr) {
        return;  // 窗口还没打开：等 showEvent 再加载
    }
    if (home) {
        if (!home_loaded_) {
            load_home();
        }
    } else {
        load_page(1);
    }
}

void LibraryWindow::reload_history() {
    QList<WatchRecord> records;
    for (const WatchRecord& record : load_watch_history()) {
        if (find_source(record.source_id) != nullptr) {
            records << record;  // 视频源删掉了的记录不显示
        }
    }
    // 同一部片子在几个源里看过：按片名归成一组（片名比对见 cms_title_key）。records 本来就是最近看的在前，
    // 组的先后按最近看的算；组里看得最远（集数最大）的那个源挪到第一个：这一行显示它，双击接着看它
    QList<QList<int>> groups;
    QHash<QString, int> group_of;
    for (int i = 0; i < records.size(); ++i) {
        QString key = qstr(cms_title_key(records[i].name.toStdString()));
        if (key.isEmpty()) {
            key = records[i].source_id + QLatin1Char('/') + records[i].video_id;  // 片名全是标点（几乎没有）：不归组
        }
        if (const auto it = group_of.constFind(key); it != group_of.cend()) {
            groups[*it] << i;
        } else {
            group_of.insert(key, static_cast<int>(groups.size()));
            groups << QList<int>{i};
        }
    }
    for (QList<int>& group : groups) {
        // 看得最远的挪到第一个（一样远的留最近看的那个），别的还是最近看的在前
        const auto furthest = std::ranges::max_element(group, [&records](int a, int b) {
            return progress_key(records[a]) < progress_key(records[b]);
        });
        std::rotate(group.begin(), furthest, std::next(furthest));
    }
    history_status_->setText(records.isEmpty()
                                 ? QStringLiteral("还没有看过视频源里的片子")
                                 : QStringLiteral("共 %1 部 · 双击接着看（几个源都看过的接着看得最远的那个），右键换源、挑最快的源、删除")
                                       .arg(groups.size()));
    if (records == history_ && history_view_->count() == groups.size()) {
        return;  // 没变就不重建：每次切回来都会来问一次，重建会把滚动位置弄丢
    }
    history_ = records;
    history_groups_ = groups;
    history_view_->clear();
    for (int g = 0; g < history_groups_.size(); ++g) {
        const QList<int>& group = history_groups_[g];
        const WatchRecord& record = history_[group.first()];
        const VideoSource* source = find_source(record.source_id);
        QString progress = position_text(record);
        if (!watched_to_end(record) && record.duration > 0) {
            progress += QStringLiteral(" / %1").arg(qstr(format_duration(record.duration)));
        }
        const QString when = QDateTime::fromSecsSinceEpoch(record.updated).toString(QStringLiteral("MM-dd HH:mm"));
        QString origin = QStringLiteral("%1 · %2").arg(source != nullptr ? source->name : QString(), when);
        // 别的源里也看过：列在后面（如"也在 如意资源（第71集）看过"），右键能直接换过去接着看那边的进度
        QStringList others;
        for (qsizetype k = 1; k < group.size(); ++k) {
            const WatchRecord& other = history_[group[k]];
            const VideoSource* other_source = find_source(other.source_id);
            const QString name = other_source != nullptr ? other_source->name : QString();
            others << (other.episode_name.isEmpty() ? name : QStringLiteral("%1（%2）").arg(name, other.episode_name));
        }
        if (!others.isEmpty()) {
            origin += QStringLiteral(" · 也在 %1 看过").arg(others.join(QStringLiteral("、")));
        }
        const QString line = record.episode_name.isEmpty() ? progress : QStringLiteral("%1 · %2").arg(record.episode_name, progress);
        QListWidgetItem* item = add_poster_item(history_view_, record.name, {}, line, record.pic, g);
        item->setData(kPosterDetailRole, origin);
        item->setData(kPosterProgressRole,
                      watched_to_end(record) ? 1.0 : (record.duration > 0 ? record.position / record.duration : 0.0));
        item->setToolTip(QStringLiteral("%1\n%2\n%3").arg(record.name, line, origin));
    }
}

QList<VideoSource> LibraryWindow::selected_sources() const {
    QList<VideoSource> selected;
    if (keyword_.isEmpty()) {
        if (const VideoSource* primary = primary_source()) {
            selected << *primary;  // 逛分类：只看主源
        }
        return selected;
    }
    for (const VideoSource& source : sources_) {
        if (source.enabled) {
            selected << source;  // 搜索：全部启用的源一起搜
        }
    }
    return selected;
}

const VideoSource* LibraryWindow::find_source(const QString& id) const {
    const auto it = std::ranges::find_if(sources_, [&id](const VideoSource& source) { return source.id == id; });
    return it == sources_.end() ? nullptr : &*it;
}

QListWidgetItem* LibraryWindow::add_poster_item(QListWidget* view, const QString& title, const QString& badge,
                                                const QString& subtitle, const QString& pic, int index) {
    // 还没下好时图标是空的：PosterDelegate 会画占位（深一层的底 + 淡淡的播放图标）
    auto* item = new QListWidgetItem(title, view);
    item->setData(kItemDataRole, index);
    item->setData(kItemPicRole, pic);
    item->setData(kPosterTitleRole, title);
    item->setData(kPosterBadgeRole, badge);
    item->setData(kPosterSubtitleRole, subtitle);
    QStringList tip{title};
    for (const QString& part : {badge, subtitle}) {
        if (!part.isEmpty()) {
            tip << part;
        }
    }
    item->setToolTip(tip.join(QLatin1Char('\n')));
    if (!pic.isEmpty()) {
        // 海报下载要一会儿：回来时这一行可能已经换成别的片子了（翻页、重新搜索），核对一下地址
        const QPointer<QListWidget> guard(view);
        const int row = view->row(item);
        client_.poster(pic, view->iconSize(), this, [guard, row, pic](const QPixmap& pixmap) {
            if (!guard) {
                return;
            }
            QListWidgetItem* target = guard->item(row);
            if (target != nullptr && target->data(kItemPicRole).toString() == pic) {
                target->setIcon(QIcon(pixmap));
            }
        });
    }
    return item;
}

void LibraryWindow::set_more_menu(QMenu* menu) {
    more_button_->setMenu(menu);
    more_button_->setVisible(menu != nullptr);
}

void LibraryWindow::start_search() {
    keyword_ = search_->text().trimmed();
    if (keyword_.isEmpty()) {
        browse(browse_type_, browse_title_);  // 清空了搜索框：回到刚才逛的分类
        return;
    }
    show_page(Page::Grid);  // 搜索结果用海报墙那一页
    load_page(1);
    search_live(keyword_);  // 直播频道名对得上的也列一排（混合搜索）
}

void LibraryWindow::load_page(int page) {
    const QList<VideoSource> sources = selected_sources();
    if (sources.isEmpty() || page < 1) {
        return;
    }
    const quint64 generation = ++generation_;
    page_ = page;
    page_count_ = 0;
    pending_ = static_cast<int>(sources.size());
    errors_.clear();
    videos_.clear();
    results_->clear();
    if (keyword_.isEmpty()) {
        heading_->setText(browse_title_);
        heading_->setToolTip({});
    } else {
        const QString full_heading = QStringLiteral("“%1”的搜索结果").arg(keyword_);
        const QString shown_kw = keyword_.size() > 24 ? keyword_.left(24) + QStringLiteral("…") : keyword_;
        heading_->setText(QStringLiteral("“%1”的搜索结果").arg(shown_kw));
        heading_->setToolTip(keyword_.size() > 24 ? full_heading : QString());
    }
    status_->setText(QStringLiteral("正在向 %1 个视频源请求…").arg(sources.size()));
    status_->setToolTip({});
    prev_page_->setEnabled(false);
    next_page_->setEnabled(false);
    page_label_->setText(QStringLiteral("第 %1 页").arg(page));
    for (const VideoSource& source : sources) {
        auto handler = [this, source, generation](const std::expected<CmsPage, QString>& result) {
            on_page(source, generation, result);
        };
        if (keyword_.isEmpty() && !browse_type_.isEmpty() && browse_type_ != kLatestType) {
            client_.category(source, browse_type_, page, this, handler);
        } else if (keyword_.isEmpty()) {
            client_.latest(source, page, this, handler);
        } else {
            client_.search(source, keyword_, page, this, handler);
        }
    }
}

void LibraryWindow::on_page(const VideoSource& source, quint64 generation,
                            const std::expected<CmsPage, QString>& result) {
    if (generation != generation_) {
        return;  // 已经换了一轮搜索，这是旧的结果
    }
    --pending_;
    const bool several = selected_sources().size() > 1;
    if (!result) {
        errors_ << QStringLiteral("%1：%2").arg(source.name, result.error());
    } else {
        page_count_ = std::max(page_count_, result->page_count);
        for (const CmsVideo& video : result->videos) {
            videos_ << video;
            QStringList facts;
            for (const QString& fact : {video.year, video.type}) {
                if (!fact.isEmpty()) {
                    facts << fact;
                }
            }
            const QString subtitle = several ? video.source_name : facts.join(QStringLiteral(" · "));
            add_poster_item(results_, video.name, video.remarks, subtitle, video.pic, static_cast<int>(videos_.size()) - 1);
        }
    }
    if (pending_ > 0) {
        status_->setText(QStringLiteral("已有 %1 部，还有 %2 个视频源没回来…").arg(videos_.size()).arg(pending_));
        return;
    }
    finish_loading();
}

void LibraryWindow::finish_loading() {
    QString text;
    if (videos_.isEmpty()) {
        text = keyword_.isEmpty() ? QStringLiteral("这里还没有内容") : QStringLiteral("没搜到“%1”").arg(keyword_);
    } else {
        text = QStringLiteral("共 %1 部").arg(videos_.size());
    }
    if (!errors_.isEmpty()) {
        // 不把所有出错源的详细原因整串摊到标题行里，只写汇总并把逐条明细放进悬停提示，避免刷屏与撑宽窗口
        text += QStringLiteral(" · %1 个视频源出错（鼠标悬停查看详情）").arg(errors_.size());
        status_->setToolTip(errors_.join(QLatin1Char('\n')));
    } else {
        status_->setToolTip({});
    }
    status_->setText(text);
    page_label_->setText(page_count_ > 0 ? QStringLiteral("第 %1 / %2 页").arg(page_).arg(page_count_)
                                         : QStringLiteral("第 %1 页").arg(page_));
    prev_page_->setEnabled(page_ > 1);
    // 不知道总页数时，这一页有结果就允许往后翻
    next_page_->setEnabled(page_count_ > 0 ? page_ < page_count_ : !videos_.isEmpty());
}

void LibraryWindow::open_video(const CmsVideo& video) {
    const VideoSource* source = find_source(video.source_id);
    if (source == nullptr) {
        return;
    }
    const auto last = std::ranges::find_if(history_, [&video](const WatchRecord& record) {
        return record.source_id == video.source_id && record.video_id == video.id;
    });
    VideoDetailDialog dialog(client_, *source, video, last == history_.end() ? nullptr : &*last, this);
    connect(&dialog, &VideoDetailDialog::play_requested, this, &LibraryWindow::play_requested);
    dialog.exec();
}

void LibraryWindow::resume(const WatchRecord& record) {
    const VideoSource* source = find_source(record.source_id);
    if (source == nullptr) {
        QMessageBox::information(this, QStringLiteral("继续观看"), QStringLiteral("这条记录的视频源已经删掉了"));
        return;
    }
    // 观看记录里只存了编号：先取一次详情拿到最新的播放地址（片源可能更新过）
    // 从观看历史页点的，提示写在那一页上（海报墙那一页这时藏着）
    QLabel* status = shown_page_ == Page::History ? history_status_ : status_;
    status->setText(QStringLiteral("正在打开「%1」…").arg(record.name));
    client_.detail(*source, record.video_id, this,
                   [this, status, found = *source, record](const std::expected<CmsVideo, QString>& result) {
                       status->clear();
                       if (!result) {
                           QMessageBox::warning(this, QStringLiteral("继续观看"),
                                                QStringLiteral("「%1」打不开：%2").arg(record.name, result.error()));
                           return;
                       }
                       const std::optional<EpisodePlay> play = resume_episode(found, *result, record);
                       if (!play) {
                           QMessageBox::warning(this, QStringLiteral("继续观看"),
                                                QStringLiteral("「%1」现在没有能播放的地址").arg(record.name));
                           return;
                       }
                       emit play_requested(*play);
                   });
}

// 一次挑最快的源：每个源一个候选（和 records 一一对应）
struct LibraryWindow::FastestRun {
    quint64 generation = 0;
    QElapsedTimer clock;                      // 从点下去算起（调试日志看时间花在哪）
    QList<WatchRecord> records;               // 最近看的在前
    QList<VideoSource> sources;               // 各自的视频源（先拷下来：比的时候设置里的列表可能刷新）
    // 各个源按自己的观看记录接着看的那一集（换到哪个源就接着那个源自己的进度）。取不到详情、没有能播放的地址为空
    QList<std::optional<EpisodePlay>> plays;
    QList<std::optional<double>> seconds;     // 测速结果：折算成 1 MB 要几秒；失败为空
    int pending = 0;                          // 还没测完的
    bool finished = false;
};

void LibraryWindow::resume_fastest(const QList<WatchRecord>& group) {
    auto run = std::make_shared<FastestRun>();
    for (const WatchRecord& record : group) {
        if (const VideoSource* source = find_source(record.source_id)) {
            run->records << record;
            run->sources << *source;
        }
    }
    if (run->records.size() <= 1) {
        if (!run->records.isEmpty()) {
            resume(run->records.first());  // 只在一个源里看过：直接接着看
        }
        return;
    }
    run->generation = ++resume_generation_;  // 上一次还没比完的作废
    run->clock.start();
    run->plays.resize(run->records.size());
    run->seconds.resize(run->records.size());
    run->pending = static_cast<int>(run->records.size());
    history_status_->setText(QStringLiteral("正在比较 %1 个源哪个快…").arg(run->records.size()));
    // 最多比 kCompareBudgetMs：慢的、连不上的源不等它，到点就用已经比出来的
    QTimer::singleShot(kCompareBudgetMs, this, [this, run] { finish_fastest(run); });
    // 几个源的详情一起取，哪个回来就马上测它要放的那一集（有的源接口慢，取一次详情就要两三秒，不互相等）
    for (int i = 0; i < run->records.size(); ++i) {
        client_.detail(run->sources[i], run->records[i].video_id, this,
                       [this, run, i](const std::expected<CmsVideo, QString>& result) {
                           if (run->generation != resume_generation_) {
                               return;
                           }
                           log_debug("挑最快的源：{} 的详情 {} 毫秒回来{}", run->sources[i].name.toStdString(),
                                     run->clock.elapsed(), result ? "" : "（出错）");
                           if (result) {
                               run->plays[i] = resume_episode(run->sources[i], *result, run->records[i]);
                           }
                           probe_candidate(run, i);
                       });
    }
}

void LibraryWindow::probe_candidate(const std::shared_ptr<FastestRun>& run, int index) {
    const CmsEpisode* episode = run->plays[index] ? run->plays[index]->current() : nullptr;
    const auto done = [this, run] {
        if (--run->pending == 0) {
            finish_fastest(run);
        }
    };
    if (episode == nullptr) {
        done();  // 这个源打不开：不用测
        return;
    }
    speed_->probe(qstr(episode->url), this, [this, run, index, done](std::optional<double> seconds) {
        if (run->generation != resume_generation_) {
            return;
        }
        run->seconds[index] = seconds;
        done();
    });
}

void LibraryWindow::finish_fastest(const std::shared_ptr<FastestRun>& run) {
    if (run->finished || run->generation != resume_generation_) {
        return;
    }
    run->finished = true;
    // 测出速度的里面挑最快的；都没测出来就用能打开的（最近看的那个优先）
    int best = -1;
    for (int i = 0; i < run->plays.size(); ++i) {
        if (run->plays[i] && run->seconds[i] && (best < 0 || !run->seconds[best] || *run->seconds[i] < *run->seconds[best])) {
            best = i;
        }
    }
    if (best < 0) {
        for (int i = 0; i < run->plays.size() && best < 0; ++i) {
            if (run->plays[i]) {
                best = i;
            }
        }
    }
    QStringList report;
    for (int i = 0; i < run->records.size(); ++i) {
        report << QStringLiteral("%1 %2").arg(run->sources[i].name,
                                              run->seconds[i] ? speed_text(*run->seconds[i])
                                              : run->plays[i] ? QStringLiteral("测速失败")
                                                              : QStringLiteral("打不开"));
    }
    log_info("观看历史挑最快的源：{} → {}", report.join(QStringLiteral("，")).toStdString(),
             best >= 0 ? run->sources[best].name.toStdString() : std::string("都打不开"));
    history_status_->clear();
    if (best < 0) {
        QMessageBox::warning(this, QStringLiteral("继续观看"),
                             QStringLiteral("「%1」在 %2 个源里都打不开，可以右键「换源」在别的视频源里找找")
                                 .arg(run->records.first().name)
                                 .arg(run->records.size()));
        return;
    }
    emit play_requested(*run->plays[best]);  // 挑中哪个源就接着那个源自己的进度
}

void LibraryWindow::switch_source(const WatchRecord& record) {
    QList<VideoSource> enabled;
    for (const VideoSource& source : sources_) {
        if (source.enabled) {
            enabled << source;
        }
    }
    SourceSwitchDialog dialog(client_, enabled, switch_target(record), this);
    connect(&dialog, &SourceSwitchDialog::play_requested, this, &LibraryWindow::play_requested);
    dialog.exec();
}

void LibraryWindow::show_history_menu(const QPoint& pos) {
    QListWidgetItem* item = history_view_->itemAt(pos);
    if (item == nullptr) {
        return;
    }
    const int index = item->data(kItemDataRole).toInt();
    if (index < 0 || index >= history_groups_.size()) {
        return;
    }
    // 先把这一组的记录拷出来：菜单开着时账号同步可能刷新了观看历史（history_ 会变）
    QList<WatchRecord> group;
    for (const int i : history_groups_[index]) {
        group << history_[i];
    }
    const auto source_name = [this](const WatchRecord& record) {
        const VideoSource* source = find_source(record.source_id);
        return source != nullptr ? source->name : QString();
    };
    const auto progress = [](const WatchRecord& record) {
        return record.episode_name.isEmpty() ? position_text(record)
                                             : QStringLiteral("%1 · %2").arg(record.episode_name, position_text(record));
    };
    QMenu menu(this);
    // 几个源都看过的：默认（双击）挑最快的；也可以点名用哪个源接着看那边的进度
    // 默认（双击）：接着看得最远的那个源；几个源都看过的还能比一下哪个快、或者点名用哪个源
    QAction* resume_action = menu.addAction(
        group.size() > 1 ? QStringLiteral("接着看（看得最远的 %1 · %2）").arg(source_name(group.first()), progress(group.first()))
                         : QStringLiteral("接着看（%1 · %2）").arg(source_name(group.first()), progress(group.first())));
    menu.setDefaultAction(resume_action);
    QAction* fastest_action =
        group.size() > 1
            ? menu.addAction(QStringLiteral("比一下 %1 个源哪个快，用最快的接着看（接着它自己的进度）").arg(group.size()))
            : nullptr;
    QList<QAction*> source_actions;  // 和 group 一一对应；只有一个源时为空
    if (group.size() > 1) {
        for (const WatchRecord& record : group) {
            source_actions << menu.addAction(
                QStringLiteral("用 %1 接着看（%2）").arg(source_name(record), progress(record)));
        }
    }
    QAction* find = menu.addAction(QStringLiteral("换源：在全部视频源里找同名的…"));
    menu.addSeparator();
    QAction* remove = menu.addAction(group.size() > 1
                                         ? QStringLiteral("从观看历史里删掉（%1 个源的记录）").arg(group.size())
                                         : QStringLiteral("从观看历史里删掉"));
    QAction* chosen = menu.exec(history_view_->viewport()->mapToGlobal(pos));
    if (chosen == nullptr) {
        return;
    }
    if (chosen == resume_action) {
        resume(group.first());
    } else if (fastest_action != nullptr && chosen == fastest_action) {
        resume_fastest(group);
    } else if (chosen == find) {
        switch_source(group.first());
    } else if (chosen == remove) {
        for (const WatchRecord& record : group) {
            remove_watch(record.source_id, record.video_id);
        }
        reload_history();
    } else if (const qsizetype k = source_actions.indexOf(chosen); k >= 0) {
        resume(group[k]);
    }
}

// ============================================================================
// 影片详情
// ============================================================================

VideoDetailDialog::VideoDetailDialog(CmsClient& client, const VideoSource& source, const CmsVideo& video,
                                     const WatchRecord* last, QWidget* parent)
    : QDialog(parent), client_(client), source_(source), video_(video) {
    if (last != nullptr) {
        has_last_ = true;
        last_ = *last;
    }
    setWindowTitle(video.name);
    resize(860, 640);
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(20, 18, 20, 16);
    layout->setSpacing(12);

    auto* top = new QHBoxLayout;
    top->setSpacing(18);
    poster_ = new QLabel(this);
    poster_->setFixedSize(kDetailPoster);
    poster_->setPixmap(make_placeholder(kDetailPoster));
    top->addWidget(poster_, 0, Qt::AlignTop);
    auto* info = new QVBoxLayout;
    info->setSpacing(8);
    title_ = new QLabel(this);
    title_->setStyleSheet(QStringLiteral("font-size: 20px; font-weight: bold;"));
    title_->setWordWrap(true);
    info->addWidget(title_);
    meta_ = new QLabel(this);
    meta_->setProperty("secondary", true);
    meta_->setWordWrap(true);
    info->addWidget(meta_);
    people_ = new QLabel(this);
    people_->setWordWrap(true);
    people_->setTextFormat(Qt::PlainText);  // 内容来自视频源，按纯文字显示
    info->addWidget(people_);
    content_ = new QPlainTextEdit(this);
    content_->setObjectName(QStringLiteral("ocrText"));
    content_->setReadOnly(true);
    info->addWidget(content_, 1);
    resume_ = make_primary(QString(), this);
    resume_->hide();
    auto* resume_row = new QHBoxLayout;
    resume_row->addWidget(resume_);
    resume_row->addStretch(1);
    info->addLayout(resume_row);
    top->addLayout(info, 1);
    layout->addLayout(top);

    auto* line_row = new QHBoxLayout;
    line_row->addWidget(new QLabel(QStringLiteral("选集"), this));
    line_row->addStretch(1);
    line_row->addWidget(new QLabel(QStringLiteral("线路"), this));
    lines_ = new QComboBox(this);
    line_row->addWidget(lines_);
    layout->addLayout(line_row);
    episodes_ = new QListWidget(this);
    episodes_->setViewMode(QListView::IconMode);
    episodes_->setGridSize(kEpisodeGrid);
    episodes_->setMovement(QListView::Static);
    episodes_->setResizeMode(QListView::Adjust);
    episodes_->setUniformItemSizes(true);
    episodes_->setMinimumHeight(140);
    // 一格一集做成按钮的样子（全局样式里的列表项是透明底，一排"第01集"看着像普通文字）。
    // 控件自己的样式表会整个盖过全局的同名规则，所以选中、悬停也要在这里重写
    episodes_->setStyleSheet(
        QStringLiteral("QListWidget::item { background: %1; border: 1px solid %2; border-radius: 6px; margin: 3px; }"
                       "QListWidget::item:hover:!selected { background: %2; }"
                       "QListWidget::item:selected {"
                       " background: %4; border-color: %3; color: white; }")
            .arg(theme::kSurfaceRaised.name(), theme::kBorder.name(), theme::kAccent.name(), theme::accent_rgba(70)));
    layout->addWidget(episodes_, 1);
    status_ = make_error(this);
    layout->addWidget(status_);

    auto* close = new QPushButton(QStringLiteral("关闭"), this);
    connect(close, &QPushButton::clicked, this, &QDialog::reject);
    auto* bottom = new QHBoxLayout;
    bottom->addWidget(make_hint(QStringLiteral("点一集就开始播放"), this), 1);
    bottom->addWidget(close);
    layout->addLayout(bottom);

    connect(episodes_, &QListWidget::itemClicked, this,
            [this](QListWidgetItem* item) { play(lines_->currentIndex(), episodes_->row(item), 0.0); });
    connect(lines_, &QComboBox::currentIndexChanged, this, &VideoDetailDialog::fill_episodes);
    connect(resume_, &QPushButton::clicked, this, [this] {
        const EpisodePlay next = resume_play(source_, video_, last_);
        play(next.line, next.episode, next.start);
    });

    client_.poster(video_.pic, kDetailPoster, this, [this](const QPixmap& pixmap) { poster_->setPixmap(pixmap); });
    show_video();
    if (video_.lines.empty()) {
        // 列表里没带播放地址的接口：单独取一次详情
        show_error(status_, QStringLiteral("正在获取播放地址…"));
        client_.detail(source_, video_.id, this, [this](const std::expected<CmsVideo, QString>& result) {
            if (!result) {
                show_error(status_, result.error());
                return;
            }
            show_error(status_, {});
            video_ = *result;
            show_video();
        });
    }
}

void VideoDetailDialog::show_video() {
    title_->setText(video_.name);
    QStringList meta;
    for (const QString& part : {video_.type, video_.year, video_.area, video_.remarks}) {
        if (!part.isEmpty()) {
            meta << part;
        }
    }
    meta << QStringLiteral("来自 %1").arg(source_.name);
    meta_->setText(meta.join(QStringLiteral("  ·  ")));
    QStringList people;
    if (!video_.director.isEmpty()) {
        people << QStringLiteral("导演：%1").arg(video_.director);
    }
    if (!video_.actor.isEmpty()) {
        people << QStringLiteral("主演：%1").arg(video_.actor.left(200));
    }
    people_->setText(people.join(QLatin1Char('\n')));
    people_->setVisible(!people.isEmpty());
    content_->setPlainText(video_.content.isEmpty() ? QStringLiteral("（没有简介）") : video_.content);

    const QSignalBlocker blocker(lines_);
    lines_->clear();
    for (const CmsLine& line : video_.lines) {
        lines_->addItem(QStringLiteral("%1（%2 集）").arg(qstr(line.name)).arg(line.episodes.size()));
    }
    const bool last_line_ok =
        has_last_ && last_.line >= 0 && static_cast<std::size_t>(last_.line) < video_.lines.size();
    lines_->setCurrentIndex(last_line_ok ? last_.line : static_cast<int>(default_cms_line(video_.lines)));
    lines_->setEnabled(video_.lines.size() > 1);
    fill_episodes();

    if (has_last_ && last_line_ok) {
        const EpisodePlay next = resume_play(source_, video_, last_);
        if (const CmsEpisode* item = next.current(); item != nullptr) {
            resume_->setText(next.episode != last_.episode
                                 ? QStringLiteral("接着看下一集：%1").arg(qstr(item->name))
                                 : QStringLiteral("继续播放：%1 · %2").arg(last_.episode_name, position_text(last_)));
            resume_->show();
        }
    }
    if (video_.lines.empty()) {
        show_error(status_, QStringLiteral("这部影片没有能播放的地址"));
    }
}

void VideoDetailDialog::fill_episodes() {
    episodes_->clear();
    const int line = lines_->currentIndex();
    if (line < 0 || static_cast<std::size_t>(line) >= video_.lines.size()) {
        return;
    }
    const std::vector<CmsEpisode>& episodes = video_.lines[static_cast<std::size_t>(line)].episodes;
    for (std::size_t i = 0; i < episodes.size(); ++i) {
        auto* item = new QListWidgetItem(qstr(episodes[i].name), episodes_);
        item->setTextAlignment(Qt::AlignCenter);
        item->setSizeHint(kEpisodeGrid - QSize(8, 6));
        // 上次看到的、正在放的那一集标出来
        const bool last = has_last_ && last_.line == line && static_cast<std::size_t>(last_.episode) == i;
        const bool playing = playing_line_ == line && static_cast<std::size_t>(playing_episode_) == i;
        if (last || playing) {
            QFont font = item->font();
            font.setBold(true);
            item->setFont(font);
            item->setForeground(theme::kAccentHover);
        }
    }
}

void VideoDetailDialog::mark_playing(int line, int episode) {
    playing_line_ = line;
    playing_episode_ = episode;
    if (line < 0 || line >= lines_->count()) {
        return;
    }
    {
        const QSignalBlocker blocker(lines_);  // 下面统一填一次选集
        lines_->setCurrentIndex(line);
    }
    fill_episodes();
    if (QListWidgetItem* item = episodes_->item(episode); item != nullptr) {
        episodes_->setCurrentItem(item);
        episodes_->scrollToItem(item);
    }
}

void VideoDetailDialog::play(int line, int episode, double start) {
    EpisodePlay request{source_, video_, line, episode, start};
    if (request.current() == nullptr) {
        return;
    }
    emit play_requested(request);
    accept();
}

}  // namespace mp::ui
