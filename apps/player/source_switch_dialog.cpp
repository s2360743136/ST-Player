#include "source_switch_dialog.h"

#include <QHBoxLayout>
#include <QLabel>
#include <QListWidget>
#include <QPushButton>
#include <QVBoxLayout>

#include <algorithm>

#include "core/cms_api.h"
#include "core/time_format.h"
#include "source_speed.h"
#include "theme.h"
#include "vault_ui.h"

namespace mp::ui {

namespace {

constexpr int kResultRole = Qt::UserRole;      // 列表项对应 results_ 的下标
constexpr int kVideoRole = Qt::UserRole + 1;   // 和这个源里第几部同名的片子
constexpr int kSearchPage = 1;                  // 每个源只看搜索结果的第一页：同名的一般就在最前面

QString qstr(const std::string& text) { return QString::fromStdString(text); }

// 一部片子的简介行：如"更新至第80集 · 2025 · 国产动漫"
QString video_summary(const CmsVideo& video) {
    QStringList parts;
    for (const QString& part : {video.remarks, video.year, video.type}) {
        if (!part.isEmpty()) {
            parts << part;
        }
    }
    return parts.join(QStringLiteral(" · "));
}

}  // namespace

SwitchTarget switch_target_of(const EpisodePlay& play) {
    const CmsEpisode* item = play.current();
    const auto line = static_cast<std::size_t>(std::max(play.line, 0));
    SwitchTarget target;
    target.name = play.video.name;
    target.episode_name = item != nullptr ? qstr(item->name) : QString();
    target.episode = play.episode;
    target.episode_count = line < play.video.lines.size() ? static_cast<int>(play.video.lines[line].episodes.size()) : 1;
    target.source_id = play.source.id;
    target.video_id = play.video.id;
    target.start = play.start;
    return target;
}

std::optional<EpisodePlay> switch_play(const VideoSource& source, const CmsVideo& video, const SwitchTarget& target,
                                       int preferred_line) {
    std::size_t line = default_cms_line(video.lines);
    if (preferred_line >= 0 && static_cast<std::size_t>(preferred_line) < video.lines.size()) {
        line = static_cast<std::size_t>(preferred_line);
    }
    if (line >= video.lines.size()) {
        return std::nullopt;
    }
    const std::optional<CmsEpisodeMatch> match = match_cms_episode(
        video.lines[line].episodes, target.episode_name.toStdString(), static_cast<std::size_t>(std::max(target.episode, 0)),
        static_cast<std::size_t>(std::max(target.episode_count, 1)));
    if (!match) {
        return std::nullopt;
    }
    return EpisodePlay{source, video, static_cast<int>(line), static_cast<int>(match->index),
                       match->exact ? target.start : 0.0};
}

SourceSwitchDialog::SourceSwitchDialog(CmsClient& client, const QList<VideoSource>& sources,
                                       const SwitchTarget& target, QWidget* parent)
    : QDialog(parent),
      client_(client),
      speed_(new SpeedProbe(this)),
      target_(target),
      key_(cms_title_key(target.name.toStdString())),
      history_(load_watch_history()) {
    setWindowTitle(target.episode_name.isEmpty() ? QStringLiteral("换源 - %1").arg(target.name)
                                                 : QStringLiteral("换源 - %1 %2").arg(target.name, target.episode_name));
    resize(560, 420);
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(18, 16, 18, 14);
    layout->setSpacing(10);

    // 说清楚会放哪一集、从哪放：看过的源接着那边的进度；没看过的按现在这一集对上，对上了从刚才的位置接着放
    QString how = target.episode_name.isEmpty() ? QString()
                                                : QStringLiteral("按「%1」对上集数，").arg(target.episode_name);
    how += target.start > 1.0 ? QStringLiteral("从 %1 接着放（集数对不上就从头放）").arg(qstr(format_duration(target.start)))
                              : QStringLiteral("从头放");
    layout->addWidget(make_hint(QStringLiteral("在 %1 个启用的视频源里找片名一样的「%2」。看过的源接着那个源上次看到的地方放；"
                                               "没看过的%3。后面的速度是试下一小段量出来的，越快越不容易卡，最快的排在最上面。")
                                    .arg(sources.size())
                                    .arg(target.name, how),
                                this));

    list_ = new QListWidget(this);
    list_->setSpacing(2);
    list_->setWordWrap(true);
    layout->addWidget(list_, 1);
    status_ = make_error(this);
    layout->addWidget(status_);

    auto* buttons = new QHBoxLayout;
    buttons->addStretch(1);
    switch_button_ = make_primary(QStringLiteral("换到这个源"), this);
    switch_button_->setEnabled(false);
    buttons->addWidget(switch_button_);
    auto* close = new QPushButton(QStringLiteral("关闭"), this);
    buttons->addWidget(close);
    layout->addLayout(buttons);
    connect(close, &QPushButton::clicked, this, &QDialog::reject);
    connect(switch_button_, &QPushButton::clicked, this, &SourceSwitchDialog::choose);
    connect(list_, &QListWidget::itemActivated, this, &SourceSwitchDialog::choose);
    // 用户自己点了某一项：之后测速结果回来时不再替他改选中
    connect(list_, &QListWidget::itemPressed, this, [this] { user_picked_ = true; });
    connect(list_, &QListWidget::currentItemChanged, this, [this](QListWidgetItem* item) {
        switch_button_->setEnabled(item != nullptr && item->flags().testFlag(Qt::ItemIsSelectable) && !busy_);
    });

    for (const VideoSource& source : sources) {
        results_ << SourceResult{source};
    }
    rebuild();
    for (int i = 0; i < results_.size(); ++i) {
        client_.search(results_[i].source, target_.name, kSearchPage, this,
                       [this, i](const std::expected<CmsPage, QString>& result) { on_result(i, result); });
    }
    if (results_.isEmpty()) {
        show_error(status_, QStringLiteral("没有启用的视频源"));
    }
}

void SourceSwitchDialog::on_result(int index, const std::expected<CmsPage, QString>& result) {
    SourceResult& entry = results_[index];
    if (!result) {
        entry.state = SourceResult::State::Failed;
        entry.error = result.error();
    } else {
        for (const CmsVideo& video : result->videos) {
            if (cms_title_key(video.name.toStdString()) == key_) {
                entry.videos << Found{video};
            }
        }
        entry.state = entry.videos.isEmpty() ? SourceResult::State::Missing : SourceResult::State::Found;
    }
    rebuild();
    for (int v = 0; v < entry.videos.size(); ++v) {
        measure(index, v);
    }
}

void SourceSwitchDialog::measure(int index, int v) {
    const CmsVideo& video = results_[index].videos[v].video;
    if (video.lines.empty()) {
        // 搜索结果里没带播放地址的接口：先取一次详情（之后点它就不用再取了）
        client_.detail(results_[index].source, video.id, this,
                       [this, index, v](const std::expected<CmsVideo, QString>& result) {
                           Found& found = results_[index].videos[v];
                           if (!result || result->lines.empty()) {
                               found.measured = true;
                               rebuild();
                               return;
                           }
                           found.video = *result;
                           measure(index, v);
                       });
        return;
    }
    const std::optional<EpisodePlay> play = play_for(results_[index].source, video);
    const CmsEpisode* episode = play ? play->current() : nullptr;
    if (episode == nullptr) {
        results_[index].videos[v].measured = true;
        rebuild();
        return;
    }
    // 测的是换过去真正要放的那一集
    speed_->probe(qstr(episode->url), this, [this, index, v](std::optional<double> seconds) {
        Found& found = results_[index].videos[v];
        found.measured = true;
        found.seconds = seconds;
        rebuild();
    });
}

void SourceSwitchDialog::rebuild() {
    // 记下选中的是哪个源的哪一部：重填以后还选它
    int selected_result = -1;
    int selected_video = -1;
    if (const QListWidgetItem* item = list_->currentItem(); item != nullptr) {
        selected_result = item->data(kResultRole).toInt();
        selected_video = item->data(kVideoRole).toInt();
    }
    list_->clear();
    const auto add_disabled = [this](const QString& text, int result) {
        auto* item = new QListWidgetItem(text, list_);
        item->setFlags(Qt::NoItemFlags);  // 不能选；全局样式表盖掉了禁用的颜色，字色自己设成灰的
        item->setForeground(theme::kTextSecondary);
        item->setData(kResultRole, result);
        item->setData(kVideoRole, -1);
    };
    // 找到了的按快慢排：测出速度的从快到慢，然后是还在测的，最后是测不了的；同样的按源的顺序
    struct Entry {
        int result;
        int video;
        int rank;       // 0 测出了速度，1 还在测，2 测不了
        double seconds;
    };
    QList<Entry> entries;
    for (int r = 0; r < results_.size(); ++r) {
        for (int v = 0; v < results_[r].videos.size(); ++v) {
            const Found& found = results_[r].videos[v];
            const int rank = found.seconds ? 0 : found.measured ? 2 : 1;
            entries << Entry{r, v, rank, found.seconds.value_or(0.0)};
        }
    }
    std::ranges::stable_sort(entries, [](const Entry& a, const Entry& b) {
        return a.rank != b.rank ? a.rank < b.rank : a.seconds < b.seconds;
    });
    QListWidgetItem* reselect = nullptr;
    QListWidgetItem* first_choice = nullptr;
    for (const Entry& entry : entries) {
        const SourceResult& result = results_[entry.result];
        const Found& found = result.videos[entry.video];
        const bool current = result.source.id == target_.source_id && found.video.id == target_.video_id;
        const QString speed = found.seconds ? speed_text(*found.seconds)
                                            : found.measured ? QStringLiteral("测速失败") : QStringLiteral("测速中…");
        QString name = current ? QStringLiteral("%1（正在看） · %2").arg(result.source.name, speed)
                               : QStringLiteral("%1 · %2").arg(result.source.name, speed);
        // 在这个源里看过：写上会接着放哪（换过去就接着这里）
        if (const WatchRecord* record = record_for(result.source.id, found.video.id); record != nullptr && !current) {
            name += watched_to_end(*record)
                        ? QStringLiteral(" · 上次看完了 %1").arg(record->episode_name)
                        : QStringLiteral(" · 上次看到 %1 %2").arg(record->episode_name, qstr(format_duration(record->position)));
        }
        const QString summary = video_summary(found.video);
        auto* item = new QListWidgetItem(summary.isEmpty() ? QStringLiteral("%1\n%2").arg(name, found.video.name)
                                                           : QStringLiteral("%1\n%2 · %3").arg(name, found.video.name, summary),
                                         list_);
        item->setData(kResultRole, entry.result);
        item->setData(kVideoRole, entry.video);
        if (current) {
            item->setFlags(Qt::NoItemFlags);  // 正在看的就是它：不能再选，灰着（速度照样显示，好和别的比）
            item->setForeground(theme::kTextSecondary);
            continue;
        }
        if (first_choice == nullptr) {
            first_choice = item;  // 排在最前面的能选的：最快的（还没测出来时是先回来的）
        }
        if (entry.result == selected_result && entry.video == selected_video) {
            reselect = item;
        }
    }
    // 第二轮：还在搜的、没有的、出错的
    for (int r = 0; r < results_.size(); ++r) {
        const SourceResult& entry = results_[r];
        switch (entry.state) {
            case SourceResult::State::Searching:
                add_disabled(QStringLiteral("%1：正在搜…").arg(entry.source.name), r);
                break;
            case SourceResult::State::Missing:
                add_disabled(QStringLiteral("%1：没有同名的").arg(entry.source.name), r);
                break;
            case SourceResult::State::Failed:
                add_disabled(QStringLiteral("%1：搜不了（%2）").arg(entry.source.name, entry.error), r);
                break;
            case SourceResult::State::Found:
                break;
        }
    }
    // 用户没自己点过：选中最快的，多数时候直接点「换到这个源」就行；点过了就保持他选的
    QListWidgetItem* select = user_picked_ && reselect != nullptr ? reselect : first_choice;
    if (select != nullptr) {
        list_->setCurrentItem(select);
    }
    switch_button_->setEnabled(list_->currentItem() != nullptr &&
                               list_->currentItem()->flags().testFlag(Qt::ItemIsSelectable) && !busy_);
    const bool searching = std::ranges::any_of(
        results_, [](const SourceResult& entry) { return entry.state == SourceResult::State::Searching; });
    if (!busy_ && !searching && first_choice == nullptr && !results_.isEmpty()) {
        show_error(status_, QStringLiteral("别的视频源里都没找到「%1」").arg(target_.name));
    }
}

void SourceSwitchDialog::choose() {
    const QListWidgetItem* item = list_->currentItem();
    if (busy_ || item == nullptr || !item->flags().testFlag(Qt::ItemIsSelectable)) {
        return;
    }
    const int r = item->data(kResultRole).toInt();
    const int v = item->data(kVideoRole).toInt();
    if (r < 0 || r >= results_.size() || v < 0 || v >= results_[r].videos.size()) {
        return;
    }
    const VideoSource source = results_[r].source;
    const CmsVideo video = results_[r].videos[v].video;
    if (!video.lines.empty()) {
        play_video(source, video);
        return;
    }
    // 搜索结果里没带播放地址的接口：单独取一次详情
    busy_ = true;
    switch_button_->setEnabled(false);
    show_error(status_, QStringLiteral("正在取「%1」的播放地址…").arg(source.name));
    client_.detail(source, video.id, this, [this, source](const std::expected<CmsVideo, QString>& result) {
        busy_ = false;
        switch_button_->setEnabled(list_->currentItem() != nullptr);
        if (!result) {
            show_error(status_, QStringLiteral("%1：%2").arg(source.name, result.error()));
            return;
        }
        play_video(source, *result);
    });
}

const WatchRecord* SourceSwitchDialog::record_for(const QString& source_id, const QString& video_id) const {
    const auto it = std::ranges::find_if(history_, [&](const WatchRecord& record) {
        return record.source_id == source_id && record.video_id == video_id;
    });
    return it == history_.end() ? nullptr : &*it;
}

std::optional<EpisodePlay> SourceSwitchDialog::play_for(const VideoSource& source, const CmsVideo& video) const {
    if (const WatchRecord* record = record_for(source.id, video.id)) {
        if (std::optional<EpisodePlay> play = resume_episode(source, video, *record)) {
            return play;  // 看过：接着那个源自己的进度
        }
    }
    return switch_play(source, video, target_);  // 没看过：按现在这一集对上
}

void SourceSwitchDialog::play_video(const VideoSource& source, const CmsVideo& video) {
    const std::optional<EpisodePlay> play = play_for(source, video);
    if (!play) {
        show_error(status_, QStringLiteral("「%1」在 %2 里没有能播放的地址").arg(video.name, source.name));
        return;
    }
    emit play_requested(*play);
    accept();
}

}  // namespace mp::ui
