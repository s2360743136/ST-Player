#pragma once

#include <QDialog>
#include <QList>
#include <QPixmap>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QWidget>

#include <expected>
#include <memory>

#include "live_sources.h"
#include "video_sources.h"

class QComboBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QMenu;
class QListWidgetItem;
class QPlainTextEdit;
class QPushButton;
class QScrollArea;
class QTabBar;
class QVBoxLayout;

namespace mp::ui {

class LivePage;
class SpeedProbe;
class SpotlightBanner;

// 影视窗口：左上角「影视 | 直播」两块。
// 影视：像视频网站那样按分类逛一个"主源"（大类一排标签、小类一排标签，海报墙翻页），搜索则在所有启用的视频源里一起搜
// （频道名对得上的直播频道也列一排在结果上面）；观看历史是单独的一页（右上角「观看历史」）。点开一部看详情、选集，交给主窗口播放。
// 直播：直播源（直播列表）里的分组和频道，点了交给主窗口播放（见 LivePage）
class LibraryWindow : public QWidget {
    Q_OBJECT

public:
    explicit LibraryWindow(CmsClient& client, QWidget* parent = nullptr);

    // 重新读设置里的视频源 / 观看记录，变了才刷新界面。窗口每次被切到前台时自己会调（设置、播放器那边可能改过）
    void reload_sources();
    void reload_history();
    // 账号同步的状态（右上角一行小字）
    void set_sync_status(const QString& text);
    // 右上角「☰」点开的菜单（主窗口的那排菜单：文件、播放……；逛的时候主窗口的菜单栏藏起来了）
    void set_more_menu(QMenu* menu);
    // 切到「直播」、选中正在放的频道（播放窗口点「频道」时）
    void show_live(const LivePlay& play);

signals:
    void play_requested(const mp::ui::EpisodePlay& play);
    void live_requested(const mp::ui::LivePlay& play);  // 点了一个直播频道
    void manage_sources_requested();  // 点了"管理视频源…"
    void manage_lives_requested();    // 直播那一块点了"管理直播源…"
    void refresh_requested();         // 窗口切到前台：顺便和账号同步一下
    void account_requested();         // 点了同步状态里的"登录账号"
    void closed();                    // 影视窗口被关掉了（主窗口决定：还在看剧就只是收起来，都关了就进托盘或退出）

protected:
    void showEvent(QShowEvent* event) override;
    void changeEvent(QEvent* event) override;
    void closeEvent(QCloseEvent* event) override;

private:
    // 左上角「影视 | 直播」切换：藏起另一块（顶栏的主源、搜索框、观看历史只属于影视），记住下次打开是哪块
    void set_live_mode(bool live);
    // 搜索时顺便在启用的直播源里按频道名找（列表 10 分钟内取过的直接用），对得上的列一排在海报墙上面
    void search_live(const QString& keyword);
    void start_search();  // 用搜索框里的词从第 1 页开始；搜索框空着就回到当前分类
    void load_page(int page);
    // 主源换了：取它的分类，重建分类标签，回到首页
    void load_categories();
    // 点了大类标签：index 0 是首页（最新更新 + 继续观看），其余是大类，有小类时列出小类并选中第一个
    void select_top_category(int index);
    // 正在逛的分类（小类编号；首页为空，kLatestType 是"最新更新"整页）变了：清空搜索，首页显示各排，其余从第 1 页加载
    void browse(const QString& type_id, const QString& title);
    // 三页里显示哪一页：首页（各排）、海报墙（分类、搜索结果）、观看历史
    enum class Page { Home, Grid, History };
    void show_page(Page page);
    void clear_history();
    // 首页：继续观看 + 最新更新一排 + 每个大类一排（大类下前几个小类的第一页并在一起、按更新时间排）
    void build_home();
    void load_home();
    [[nodiscard]] QList<CmsCategory> children_of(const QString& parent_id) const;
    [[nodiscard]] const VideoSource* primary_source() const;
    // 首页第一排（和它的整页、横幅上的小标签）叫什么：苹果CMS 是「最新更新」；
    // B 站视频源是「B 站热门」（内置分类的）或「播放最多」（从 TVBox 导入的，第一个分类里播放最多的）
    [[nodiscard]] QString latest_title() const;
    void on_page(const VideoSource& source, quint64 generation, const std::expected<CmsPage, QString>& result);
    void finish_loading();
    void open_video(const CmsVideo& video);
    void resume(const WatchRecord& record);
    // 观看历史右键「比一下哪个源快」：几个源各取一次详情、测一下各自接着看的那一集的速度（见 SpeedProbe），
    // 挑最快的那个源、接着它自己的进度放；只有一个源的直接接着看。（双击是接着看得最远的那个源，不测速）
    void resume_fastest(const QList<WatchRecord>& group);
    struct FastestRun;  // 一次挑最快的源（见 library_window.cpp）
    void probe_candidate(const std::shared_ptr<FastestRun>& run, int index);
    void finish_fastest(const std::shared_ptr<FastestRun>& run);
    // 换源：在全部启用的视频源里找和这条记录同名的片子，对上集数接着放（见 SourceSwitchDialog）
    void switch_source(const WatchRecord& record);
    void show_history_menu(const QPoint& pos);
    // 这一轮要请求的源：搜索时是全部启用的源，逛分类时只有主源
    [[nodiscard]] QList<VideoSource> selected_sources() const;
    [[nodiscard]] const VideoSource* find_source(const QString& id) const;
    // 海报墙上的一项：先放占位图，海报下载好再换上。index 是它在 videos_ / history_ 里的下标，存进列表项。
    // title、badge、subtitle 是片名、海报左上角的小标签、片名下面的小字（由 PosterDelegate 画，见 poster_delegate.h）
    QListWidgetItem* add_poster_item(QListWidget* view, const QString& title, const QString& badge, const QString& subtitle,
                                     const QString& pic, int index);

    CmsClient& client_;
    QList<VideoSource> sources_;
    QList<CmsVideo> videos_;       // 当前这一页的结果，列表项里存下标
    // 首页的一排
    struct HomeRow {
        QString title;          // 如"连续剧"
        int top_index = 0;      // 点"更多"切到的大类标签（0 = 最新更新整页）
        QStringList type_ids;   // 要请求的分类；空 = 最新更新
        QListWidget* view = nullptr;
        QList<CmsVideo> videos;
        int pending = 0;
    };
    QList<HomeRow> home_rows_;
    bool home_loaded_ = false;      // 首页这一轮已经发过请求（换主源、分类到了会重置）
    quint64 home_generation_ = 0;   // 首页每次重新加载加一，晚到的旧结果直接丢掉
    QList<WatchRecord> history_;   // 观看记录（一个源的一部片子一条），最近看的在前
    // 观看历史页一行一组：同一部片子在几个源里看过的归在一起（按片名，见 cms_title_key）。
    // 每组是 history_ 里的下标：看得最远（集数最大）的在第一个，其余最近看的在前；列表项里存组的下标
    QList<QList<int>> history_groups_;
    SpeedProbe* speed_ = nullptr;     // 测各个源的速度（观看历史挑最快的源）
    quint64 resume_generation_ = 0;   // 每点一次观看历史加一：上一次还没比完的结果直接丢掉

    QPushButton* vod_tab_ = nullptr;     // 左上角「影视」
    QPushButton* live_tab_ = nullptr;    // 左上角「直播」
    bool live_mode_ = false;             // 现在显示的是直播那一块
    QWidget* vod_page_ = nullptr;        // 影视那一块（分类标签、首页、海报墙、观看历史）
    LivePage* live_page_ = nullptr;      // 直播那一块
    QWidget* live_spacer_ = nullptr;     // 直播时顶栏中间撑开的空白（影视时由搜索框撑开）
    QPushButton* manage_button_ = nullptr;  // 「管理视频源」/「管理直播源」
    // 搜索结果上面那排直播频道
    QWidget* live_hits_box_ = nullptr;
    QLabel* live_hits_title_ = nullptr;
    QListWidget* live_hits_ = nullptr;
    QList<LivePlay> live_hit_plays_;     // 和 live_hits_ 的格子一一对应
    QSet<QString> live_hit_logos_;       // 已经在取的台标
    quint64 live_search_generation_ = 0;  // 每次搜索加一，晚到的旧结果直接丢掉
    QLineEdit* search_ = nullptr;
    QComboBox* source_combo_ = nullptr;  // 主源：按分类逛的是它
    QLabel* sync_label_ = nullptr;
    QTabBar* top_tabs_ = nullptr;        // 首页 + 大类
    QTabBar* sub_tabs_ = nullptr;        // 选中大类的小类（没有小类时藏起来）
    QList<CmsCategory> categories_;      // 主源的分类
    QList<CmsCategory> top_categories_;  // 大类，和 top_tabs_ 第 1 个以后的标签一一对应
    QList<CmsCategory> sub_categories_;  // 当前大类的小类，和 sub_tabs_ 一一对应
    QString browse_type_;                // 正在逛的分类编号；空表示首页（最新更新）
    QString browse_title_;               // 它的名字（标题行显示）
    quint64 categories_generation_ = 0;  // 换主源时加一，晚到的旧分类列表直接丢掉
    QWidget* empty_hint_ = nullptr;   // 还没配置视频源时的提示
    QWidget* content_ = nullptr;
    QScrollArea* home_ = nullptr;          // 首页（竖着滚动，里面一排一排横着滚）
    SpotlightBanner* banner_ = nullptr;    // 首页最上面的横幅（最新更新的前几部轮流放）
    QVBoxLayout* home_rows_layout_ = nullptr;  // 首页里各排的位置（继续观看在它上面）
    QWidget* grid_ = nullptr;              // 海报墙那一页：标题行 + 海报墙 + 翻页
    QWidget* history_page_ = nullptr;      // 观看历史那一页
    QListWidget* history_view_ = nullptr;  // 观看历史：一行一部，最近看的在上面
    QLabel* history_status_ = nullptr;     // 观看历史页的状态（正在打开、没有记录……）
    QPushButton* history_button_ = nullptr;  // 右上角「观看历史」
    QPushButton* more_button_ = nullptr;     // 最右边「☰」：主窗口的菜单（set_more_menu 之前藏着）
    Page shown_page_ = Page::Home;  // 现在显示的是哪一页
    QLabel* heading_ = nullptr;
    QLabel* status_ = nullptr;
    QListWidget* results_ = nullptr;
    QPushButton* prev_page_ = nullptr;
    QPushButton* next_page_ = nullptr;
    QLabel* page_label_ = nullptr;

    QString keyword_;           // 当前的搜索词；空表示"最新更新"
    int page_ = 1;
    int page_count_ = 0;        // 各个源里最大的总页数（下一页要不要能点）
    int pending_ = 0;           // 还没回来的请求数
    quint64 generation_ = 0;    // 每次重新加载加一，晚到的旧结果直接丢掉
    QStringList errors_;        // 这一轮出错的源和原因
};

// 一部影片的详情：海报、简介、线路和选集。点一集就交给主窗口播放并关掉自己
class VideoDetailDialog : public QDialog {
    Q_OBJECT

public:
    // last：上次看到哪（继续观看那条记录），没有为空
    VideoDetailDialog(CmsClient& client, const VideoSource& source, const CmsVideo& video, const WatchRecord* last,
                      QWidget* parent = nullptr);

    // 从播放器里点"选集"打开时：切到正在放的线路，标出、选中正在放的那一集
    void mark_playing(int line, int episode);

signals:
    void play_requested(const mp::ui::EpisodePlay& play);

private:
    void show_video();
    void fill_episodes();
    void play(int line, int episode, double start);

    CmsClient& client_;
    VideoSource source_;
    CmsVideo video_;
    bool has_last_ = false;
    WatchRecord last_;
    int playing_line_ = -1;     // 播放器正在放的线路和集（mark_playing），没有为 -1
    int playing_episode_ = -1;

    QLabel* poster_ = nullptr;
    QLabel* title_ = nullptr;
    QLabel* meta_ = nullptr;
    QLabel* people_ = nullptr;
    QPlainTextEdit* content_ = nullptr;
    QComboBox* lines_ = nullptr;
    QListWidget* episodes_ = nullptr;
    QPushButton* resume_ = nullptr;
    QLabel* status_ = nullptr;
};

}  // namespace mp::ui
