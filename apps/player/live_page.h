#pragma once

#include <QList>
#include <QSet>
#include <QString>
#include <QWidget>

#include "live_sources.h"

class QComboBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QPushButton;

namespace mp::ui {

class CmsClient;

// 频道卡片列表（直播页的频道墙、影视搜索结果上面那排"直播频道"共用）：一格一个频道，左边台标（没有台标画频道名的头两个字），
// 右边频道名和一行小字（几条线路 / 哪个分组）。horizontal 为 true 时一排横着滚
[[nodiscard]] QListWidget* make_channel_view(bool horizontal, QWidget* parent);
// 加一个频道卡片；index 存进列表项（Qt::UserRole），点了靠它找回是哪个频道。台标由 load_channel_logos 补上
void add_channel_item(QListWidget* view, const LiveChannel& channel, const QString& subtitle, int index);
// 给列表里露出来的那些卡片取台标（几百个频道不一次全取：滚动到哪取到哪）。requested 记着取过的，别重复取
void load_channel_logos(CmsClient& client, QListWidget* view, QSet<QString>& requested);

// 影视窗口的「直播」页：左上选直播源（一个直播列表），左边一列分组，右边这一组的频道墙；点一个频道交给播放窗口放。
// 上面的小搜索框按频道名在这个列表的全部分组里找
class LivePage : public QWidget {
    Q_OBJECT

public:
    explicit LivePage(CmsClient& client, QWidget* parent = nullptr);

    // 重新读设置里的直播源，变了才刷新（窗口切到前台时调：设置里可能刚加了）
    void reload_sources();
    // 选中正在放的那个频道（播放窗口点「频道」叫出影视窗口时）：切到它的直播源、分组，滚到它
    void show_playing(const LivePlay& play);
    [[nodiscard]] bool has_sources() const { return !sources_.isEmpty(); }

signals:
    void play_requested(const mp::ui::LivePlay& play);
    void manage_requested();  // 「添加直播源…」

private:
    // 取当前直播源的列表（force：「刷新」时不用缓存），回来后按记住的分组显示
    void load(bool force);
    void fill_groups();
    void fill_channels();
    [[nodiscard]] const LiveSource* current_source() const;

    CmsClient& client_;
    QList<LiveSource> sources_;  // 启用的直播源
    LiveGroups groups_;          // 当前直播源解析好的列表；还没取到为空
    QString groups_source_;      // groups_ 是哪个直播源的（编号）
    int group_ = 0;              // 选中的分组
    quint64 generation_ = 0;     // 每次重新取列表加一，晚到的旧结果直接丢掉
    QList<std::pair<int, int>> shown_;  // 频道墙上每一格是哪个分组的哪个频道（搜频道时跨分组）
    QSet<QString> logos_requested_;
    // 等列表到了要选中的频道（show_playing 时列表可能还没取到）
    int pending_group_ = -1;
    int pending_channel_ = -1;

    QComboBox* source_combo_ = nullptr;
    QLineEdit* filter_ = nullptr;
    QLabel* status_ = nullptr;
    QPushButton* refresh_ = nullptr;
    QWidget* empty_hint_ = nullptr;  // 还没有直播源
    QLabel* message_ = nullptr;      // 列表取不到时在中间说原因（分组、频道墙藏起来）
    bool auto_pick_ = false;         // 直播源是自动选的（用户还没自己选过）：取不到就自动换下一个
    QWidget* body_ = nullptr;
    QListWidget* group_list_ = nullptr;
    QListWidget* channels_ = nullptr;
};

}  // namespace mp::ui
