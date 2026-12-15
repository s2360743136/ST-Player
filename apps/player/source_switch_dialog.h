#pragma once

#include <QDialog>
#include <QList>
#include <QString>

#include <expected>
#include <optional>
#include <string>

#include "video_sources.h"

class QLabel;
class QListWidget;
class QPushButton;

namespace mp::ui {

class SpeedProbe;

// 换源要找的那一集：片名、正在看（或者观看记录里）的那一集、原来是哪个源的哪一部
struct SwitchTarget {
    QString name;           // 片名，按 cms_title_key 比对（空格、标点、全角半角不算区别）
    QString episode_name;   // 如"第64集"：按集数对上别的源里的同一集
    int episode = 0;        // 在原来那条线路里的下标（集数对不上时按位置猜）
    int episode_count = 1;  // 原来那条线路一共几集（电影是 1：两边都只有一集就算对上）
    QString source_id;      // 原来的源和片子：列表里标"正在看"，不能再选它
    QString video_id;
    double start = 0.0;     // 换过去从第几秒放：集数对上了才用，对不上从头放
};

// 要播的这一集换源时要找的东西（从 play.start 秒接着放）
[[nodiscard]] SwitchTarget switch_target_of(const EpisodePlay& play);

// 另一个源里的这一部 → 要播的那一集：线路用 preferred_line（有效时，比如观看记录里那条），否则默认线路；
// 集数按 match_cms_episode 对上，对上了从 target.start 放，按位置猜的从头放（免得跳到别的集的中间）。
// 没有能播放的地址返回空
[[nodiscard]] std::optional<EpisodePlay> switch_play(const VideoSource& source, const CmsVideo& video,
                                                     const SwitchTarget& target, int preferred_line = -1);

// 换源：在启用的视频源里一起搜同名的片子（哪个源先回来先显示哪个），每个找到的都测一下速度（见 SpeedProbe），
// 按快慢排、默认选中最快的。选一个：在那个源里看过的就接着那个源自己的进度（集数、位置），没看过的按现在这一集对上集数，
// 交给主窗口播放。
// 这个源卡、打不开的时候换个源接着看。从观看历史的右键菜单、播放器的「换源」按钮、打不开时的提示框里打开
class SourceSwitchDialog : public QDialog {
    Q_OBJECT

public:
    // sources：要搜的源（启用的那些）
    SourceSwitchDialog(CmsClient& client, const QList<VideoSource>& sources, const SwitchTarget& target,
                       QWidget* parent = nullptr);

signals:
    void play_requested(const mp::ui::EpisodePlay& play);

private:
    // 一部找到的片子和它的测速结果
    struct Found {
        CmsVideo video;
        bool measured = false;          // 测完了（成功、失败都算）
        std::optional<double> seconds;  // 折算成 1 MB 要几秒；失败为空
    };
    // 一个源的搜索情况
    struct SourceResult {
        enum class State { Searching, Found, Missing, Failed };
        VideoSource source;
        State state = State::Searching;
        QList<Found> videos;  // 片名对上的（同一个源里可能有好几部同名的：不同年份、不同版本）
        QString error;
    };

    void on_result(int index, const std::expected<CmsPage, QString>& result);
    // 测第 index 个源里第 v 部的速度（搜索结果里没带播放地址的先取一次详情）
    void measure(int index, int v);
    // 按 results_ 重新填列表：找到的按快慢排在前面（没测完的、测不了的排后面），正在搜、没有的、出错的灰着排最后；
    // 用户还没自己点过就选中最快的，点过了就保持他选的
    void rebuild();
    // 用选中的那一部：搜索结果里没带播放地址的先取一次详情
    void choose();
    // 换到这一部要放的那一集：看过的接着它自己的进度，没看过的按 target_ 对上集数
    [[nodiscard]] std::optional<EpisodePlay> play_for(const VideoSource& source, const CmsVideo& video) const;
    // 这个源里这一部的观看记录，没看过为空
    [[nodiscard]] const WatchRecord* record_for(const QString& source_id, const QString& video_id) const;
    // 交给主窗口播放
    void play_video(const VideoSource& source, const CmsVideo& video);

    CmsClient& client_;
    SpeedProbe* speed_ = nullptr;
    SwitchTarget target_;
    std::string key_;  // 片名的比对键（见 cms_title_key）
    QList<SourceResult> results_;
    QList<WatchRecord> history_;  // 观看记录（打开窗口时读一次）：换到看过的源接着那边的进度
    bool busy_ = false;         // 正在取详情：别再点
    bool user_picked_ = false;  // 用户自己点过某一项：之后测速结果回来不再替他改选中

    QListWidget* list_ = nullptr;
    QLabel* status_ = nullptr;
    QPushButton* switch_button_ = nullptr;
};

}  // namespace mp::ui
