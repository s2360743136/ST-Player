#pragma once

#include <QByteArray>
#include <QList>
#include <QObject>
#include <QString>
#include <QTimer>

#include <optional>

#include "live_sources.h"
#include "video_sources.h"

namespace mp::ui {

class Vault;

// 观看记录这一份数据：记录 + 删除标记（删除标记让别的电脑也删掉，不然合并时又被那边带回来）
struct HistoryState {
    QList<WatchRecord> records;
    QList<WatchRemoval> removals;

    friend bool operator==(const HistoryState&, const HistoryState&) = default;
};

// 合并两份观看记录：同一部片子留更新时间晚的那条；删除时间不早于记录更新时间的算删掉了（删了以后又看过的留着）。
// 结果按更新时间从新到旧排，截到继续观看的上限。两边谁先谁后，合并结果都一样
[[nodiscard]] HistoryState merge_history(const HistoryState& a, const HistoryState& b);

// 视频源列表这一份数据：整份比修改时间，新的那份为准（列表很少改，不值得逐条合并）
struct SourcesState {
    qint64 updated = 0;  // UNIX 秒
    QList<VideoSource> sources;
};

// 直播源列表：和视频源列表一样整份比修改时间
struct LivesState {
    qint64 updated = 0;  // UNIX 秒
    QList<LiveSource> sources;
};

// 同步时上传的内容（JSON），解析失败返回空
[[nodiscard]] QByteArray history_payload(const HistoryState& state);
[[nodiscard]] std::optional<HistoryState> parse_history_payload(const QByteArray& data);
[[nodiscard]] QByteArray sources_payload(const SourcesState& state);
[[nodiscard]] std::optional<SourcesState> parse_sources_payload(const QByteArray& data);
// {"updated": 秒, "lives": [{id, name, url, enabled}]}（安卓版同一种写法）
[[nodiscard]] QByteArray lives_payload(const LivesState& state);
[[nodiscard]] std::optional<LivesState> parse_lives_payload(const QByteArray& data);

// 视频源列表、直播源列表、观看记录跟着账号走（直播源要服务器认识 lives 这种数据，旧服务器上跳过、先只存本机）：登录、而且这台电脑上有密钥时，和钥匙服务器同步（内容用用户密钥加密后才上传）。
// 每次同步：先视频源列表（观看记录靠它的编号认是哪个源），再观看记录；都是拉下来 → 和本机的合并 → 有变化才写回去。
// 两台电脑同时写时服务器会让后到的那台重来（版本号对不上），重新拉、合并，谁的改动都不丢。
// 一个账号第一次在这台电脑上同步时，本机已有的视频源、观看记录并进账号里（同一个地址的源认作同一个）
class VideoSync : public QObject {
    Q_OBJECT

public:
    explicit VideoSync(Vault& vault, QObject* parent = nullptr);

    // 过 delay_ms 毫秒再同步；这段时间里再叫几次也只同步一次（看剧时每记一次进度都会叫，靠它攒成一次）
    void sync_later(int delay_ms);
    void sync_now();
    // 给界面看的状态，如"已同步 14:30"、"登录并输入密钥后，观看记录会跟着账号走"
    [[nodiscard]] const QString& status() const noexcept { return status_; }

signals:
    // 同步改了本机的视频源列表或观看记录：界面重新读一遍
    void synced();
    void status_changed();

private:
    void sync_sources(int attempt);
    void sync_lives(int attempt);  // 视频源之后、观看记录之前
    void sync_history(int attempt);
    void finish(const QString& error);
    // 版本号按账号分开记：换个账号登录，就是这个账号在这台电脑上的第一次同步
    [[nodiscard]] QString state_group() const;

    Vault& vault_;
    QTimer timer_;
    bool running_ = false;
    bool again_ = false;    // 同步的过程中又有人叫：这一轮做完再来一遍
    bool changed_ = false;  // 这一轮改了本机的数据
    QString status_;
};

}  // namespace mp::ui
