#include "video_sync.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSettings>

#include <algorithm>
#include <utility>

#include "vault.h"

namespace mp::ui {

namespace {

const QString kSourcesKind = QStringLiteral("sources");
const QString kHistoryKind = QStringLiteral("history");
const QString kLivesKind = QStringLiteral("lives");
const QString kLivesRevKey = QStringLiteral("livesRev");    // 上次同步时服务器上直播源列表的版本号
const QString kLivesBaseKey = QStringLiteral("livesBase");  // 上次同步时直播源列表的修改时间
const QString kSourcesRevKey = QStringLiteral("sourcesRev");    // 上次同步时服务器上视频源列表的版本号
const QString kSourcesBaseKey = QStringLiteral("sourcesBase");  // 上次同步时视频源列表的修改时间：本机比它新就是本机改过
const QString kHistoryRevKey = QStringLiteral("historyRev");
constexpr int kMaxAttempts = 3;            // 版本号冲突（另一台电脑同时在写）时最多重来几次
constexpr int kMaxRemovals = 200;          // 和本机保存的删除标记上限一致

// 一部片子的标识：哪个源的哪个编号
QString watch_key(const QString& source_id, const QString& video_id) {
    return source_id + QLatin1Char('\x1f') + video_id;
}

// 本机已有的源换成账号里同一地址的那个源的编号（第一次同步时用），观看记录、删除标记跟着改
void remap_history_sources(const QHash<QString, QString>& remap) {
    if (remap.isEmpty()) {
        return;
    }
    QList<WatchRecord> records = load_watch_history();
    for (WatchRecord& record : records) {
        record.source_id = remap.value(record.source_id, record.source_id);
    }
    save_watch_history(records);
    QList<WatchRemoval> removals = load_watch_removals();
    for (WatchRemoval& removal : removals) {
        removal.source_id = remap.value(removal.source_id, removal.source_id);
    }
    save_watch_removals(removals);
}

}  // namespace

// ============================================================================
// 合并、打包（不联网）
// ============================================================================

HistoryState merge_history(const HistoryState& a, const HistoryState& b) {
    QHash<QString, WatchRemoval> removals;
    for (const QList<WatchRemoval>* list : {&a.removals, &b.removals}) {
        for (const WatchRemoval& removal : *list) {
            const QString key = watch_key(removal.source_id, removal.video_id);
            if (!removals.contains(key) || removals[key].at < removal.at) {
                removals[key] = removal;
            }
        }
    }
    QHash<QString, WatchRecord> records;
    for (const QList<WatchRecord>* list : {&a.records, &b.records}) {
        for (const WatchRecord& record : *list) {
            const QString key = watch_key(record.source_id, record.video_id);
            if (!records.contains(key) || records[key].updated < record.updated) {
                records[key] = record;
            }
        }
    }
    HistoryState merged;
    for (const WatchRecord& record : std::as_const(records)) {
        const auto removal = removals.constFind(watch_key(record.source_id, record.video_id));
        if (removal == removals.cend() || removal->at < record.updated) {
            merged.records << record;
        }
    }
    merged.removals = removals.values();
    // 排序要完全确定（同一时间的按编号排），两边算出来的结果才一样，没变化时就不用再写一遍
    std::ranges::sort(merged.records, [](const WatchRecord& x, const WatchRecord& y) {
        return std::tie(y.updated, x.source_id, x.video_id) < std::tie(x.updated, y.source_id, y.video_id);
    });
    std::ranges::sort(merged.removals, [](const WatchRemoval& x, const WatchRemoval& y) {
        return std::tie(y.at, x.source_id, x.video_id) < std::tie(x.at, y.source_id, y.video_id);
    });
    merged.records = merged.records.mid(0, kMaxWatchHistory);
    merged.removals = merged.removals.mid(0, kMaxRemovals);
    return merged;
}

QByteArray history_payload(const HistoryState& state) {
    QJsonArray records;
    for (const WatchRecord& record : state.records) {
        records.append(watch_to_json(record));
    }
    QJsonArray removals;
    for (const WatchRemoval& removal : state.removals) {
        removals.append(QJsonObject{{QStringLiteral("source"), removal.source_id},
                                    {QStringLiteral("video"), removal.video_id},
                                    {QStringLiteral("at"), removal.at}});
    }
    return QJsonDocument(QJsonObject{{QStringLiteral("records"), records}, {QStringLiteral("removed"), removals}})
        .toJson(QJsonDocument::Compact);
}

std::optional<HistoryState> parse_history_payload(const QByteArray& data) {
    const QJsonDocument document = QJsonDocument::fromJson(data);
    if (!document.isObject()) {
        return std::nullopt;
    }
    HistoryState state;
    for (const QJsonValue& value : document.object().value(QLatin1String("records")).toArray()) {
        const WatchRecord record = watch_from_json(value.toObject());
        if (!record.source_id.isEmpty() && !record.video_id.isEmpty()) {
            state.records << record;
        }
    }
    for (const QJsonValue& value : document.object().value(QLatin1String("removed")).toArray()) {
        const QJsonObject item = value.toObject();
        WatchRemoval removal{item.value(QLatin1String("source")).toString(),
                             item.value(QLatin1String("video")).toString(),
                             item.value(QLatin1String("at")).toInteger()};
        if (!removal.source_id.isEmpty() && !removal.video_id.isEmpty()) {
            state.removals << removal;
        }
    }
    return state;
}

QByteArray sources_payload(const SourcesState& state) {
    QJsonArray sources;
    for (const VideoSource& source : state.sources) {
        sources.append(QJsonObject{{QStringLiteral("id"), source.id},
                                   {QStringLiteral("name"), source.name},
                                   {QStringLiteral("url"), source.url},
                                   {QStringLiteral("enabled"), source.enabled}});
    }
    return QJsonDocument(QJsonObject{{QStringLiteral("updated"), state.updated}, {QStringLiteral("sources"), sources}})
        .toJson(QJsonDocument::Compact);
}

std::optional<SourcesState> parse_sources_payload(const QByteArray& data) {
    const QJsonDocument document = QJsonDocument::fromJson(data);
    if (!document.isObject()) {
        return std::nullopt;
    }
    SourcesState state;
    state.updated = document.object().value(QLatin1String("updated")).toInteger();
    for (const QJsonValue& value : document.object().value(QLatin1String("sources")).toArray()) {
        const QJsonObject item = value.toObject();
        VideoSource source{item.value(QLatin1String("id")).toString(), item.value(QLatin1String("name")).toString(),
                           item.value(QLatin1String("url")).toString(),
                           item.value(QLatin1String("enabled")).toBool(true)};
        if (!source.id.isEmpty() && !source.url.isEmpty()) {
            state.sources << source;
        }
    }
    return state;
}

QByteArray lives_payload(const LivesState& state) {
    QJsonArray lives;
    for (const LiveSource& source : state.sources) {
        lives.append(QJsonObject{{QStringLiteral("id"), source.id},
                                 {QStringLiteral("name"), source.name},
                                 {QStringLiteral("url"), source.url},
                                 {QStringLiteral("enabled"), source.enabled}});
    }
    return QJsonDocument(QJsonObject{{QStringLiteral("updated"), state.updated}, {QStringLiteral("lives"), lives}})
        .toJson(QJsonDocument::Compact);
}

std::optional<LivesState> parse_lives_payload(const QByteArray& data) {
    const QJsonDocument document = QJsonDocument::fromJson(data);
    if (!document.isObject()) {
        return std::nullopt;
    }
    LivesState state;
    state.updated = document.object().value(QLatin1String("updated")).toInteger();
    for (const QJsonValue& value : document.object().value(QLatin1String("lives")).toArray()) {
        const QJsonObject item = value.toObject();
        LiveSource source{item.value(QLatin1String("id")).toString(), item.value(QLatin1String("name")).toString(),
                          item.value(QLatin1String("url")).toString(), item.value(QLatin1String("enabled")).toBool(true)};
        if (!source.id.isEmpty() && !source.url.isEmpty()) {
            state.sources << source;
        }
    }
    return state;
}

// ============================================================================
// 同步
// ============================================================================

VideoSync::VideoSync(Vault& vault, QObject* parent) : QObject(parent), vault_(vault) {
    timer_.setSingleShot(true);
    connect(&timer_, &QTimer::timeout, this, &VideoSync::sync_now);
}

void VideoSync::sync_later(int delay_ms) {
    // 已经约好的时间更早就不往后推：一直在看剧（不停地叫）也不会永远不同步
    if (!timer_.isActive() || timer_.remainingTime() > delay_ms) {
        timer_.start(delay_ms);
    }
}

QString VideoSync::state_group() const {
    // 邮箱不直接当设置里的键（有 @ 和 .）：取个哈希
    return QStringLiteral("videoSync/") +
           QString::fromLatin1(
               QCryptographicHash::hash(vault_.email().toLower().toUtf8(), QCryptographicHash::Sha256).toHex().left(16));
}

void VideoSync::sync_now() {
    timer_.stop();
    if (!vault_.can_sync()) {
        const QString status = vault_.logged_in()
                                   ? QStringLiteral("这台电脑上还没输入密钥：视频源和观看记录先只存在本机")
                                   : QStringLiteral("登录账号（并输入密钥）后，视频源和观看记录会跟着账号走");
        if (status != status_) {
            status_ = status;
            emit status_changed();
        }
        return;
    }
    if (running_) {
        again_ = true;
        return;
    }
    running_ = true;
    again_ = false;
    changed_ = false;
    sync_sources(1);
}

void VideoSync::sync_sources(int attempt) {
    vault_.sync_pull(kSourcesKind, this, [this, attempt](const std::expected<Vault::SyncBlob, QString>& pulled) {
        if (!pulled) {
            finish(pulled.error());
            return;
        }
        QSettings settings;
        settings.beginGroup(state_group());
        const bool first = !settings.contains(kSourcesRevKey);  // 这个账号第一次在这台电脑上同步
        const qint64 known_rev = settings.value(kSourcesRevKey, 0).toLongLong();
        const qint64 base = settings.value(kSourcesBaseKey, 0).toLongLong();
        settings.endGroup();

        const SourcesState remote = pulled->data.isEmpty() ? SourcesState{}
                                                           : parse_sources_payload(pulled->data).value_or(SourcesState{});
        const SourcesState local{video_sources_updated(), load_video_sources()};
        const qint64 now = QDateTime::currentSecsSinceEpoch();
        SourcesState result = local;  // 同步后两边都应该是的样子
        bool take = false;            // 要写回本机
        bool push = false;            // 要写到服务器
        if (pulled->rev == 0) {
            // 账号里还没有：本机的传上去（本机也没有就什么都不做）
            push = !local.sources.isEmpty();
            result.updated = local.updated > 0 ? local.updated : now;
        } else if (first) {
            // 账号里有、这台电脑第一次同步：两边并起来。同一个地址的源用账号里的编号，本机的观看记录跟着换过去
            result = {now, remote.sources};
            QHash<QString, QString> remap;
            for (const VideoSource& mine : local.sources) {
                const auto same = std::ranges::find_if(result.sources, [&mine](const VideoSource& theirs) {
                    return same_source_url(theirs.url, mine.url);
                });
                if (same == result.sources.end()) {
                    result.sources << mine;
                } else if (same->id != mine.id) {
                    remap.insert(mine.id, same->id);
                }
            }
            remap_history_sources(remap);
            take = result.sources != local.sources;
            push = result.sources != remote.sources;
            if (!push) {
                result.updated = remote.updated;  // 和账号里的一模一样：用它的修改时间，下次才不会误以为本机改过
            }
        } else {
            const bool local_changed = local.updated > base;
            const bool remote_changed = pulled->rev != known_rev;
            if (remote_changed && (!local_changed || remote.updated > local.updated)) {
                result = remote;  // 别的电脑改过（两边都改了就看谁改得晚）
                take = true;
            } else if (local_changed) {
                push = true;
            }
        }
        if (take) {
            save_video_sources(result.sources, false, result.updated);
            changed_ = true;
        }
        auto remember = [this, updated = result.updated](qint64 rev) {
            QSettings state;
            state.beginGroup(state_group());
            state.setValue(kSourcesRevKey, rev);
            state.setValue(kSourcesBaseKey, std::max(updated, video_sources_updated()));
        };
        if (!push) {
            remember(pulled->rev);
            sync_lives(1);
            return;
        }
        vault_.sync_push(kSourcesKind, pulled->rev, sources_payload(result), this,
                         [this, attempt, remember](const std::expected<qint64, QString>& pushed) {
                             if (!pushed) {
                                 if (pushed.error() == Vault::kSyncConflict && attempt < kMaxAttempts) {
                                     sync_sources(attempt + 1);  // 别的电脑刚写过：重新拉下来再合并
                                 } else {
                                     finish(pushed.error());
                                 }
                                 return;
                             }
                             remember(*pushed);
                             sync_lives(1);
                         });
    });
}

// 直播源列表：和视频源列表一样整份比修改时间，第一次同步时两边按地址并起来（直播没有观看记录，不用换编号）
void VideoSync::sync_lives(int attempt) {
    vault_.sync_pull(kLivesKind, this, [this, attempt](const std::expected<Vault::SyncBlob, QString>& pulled) {
        if (!pulled) {
            if (pulled.error() == Vault::kSyncUnsupported) {
                sync_history(1);  // 服务器还没升级、不认识直播源：先只存在本机，观看记录照常同步
                return;
            }
            finish(pulled.error());
            return;
        }
        QSettings settings;
        settings.beginGroup(state_group());
        const bool first = !settings.contains(kLivesRevKey);
        const qint64 known_rev = settings.value(kLivesRevKey, 0).toLongLong();
        const qint64 base = settings.value(kLivesBaseKey, 0).toLongLong();
        settings.endGroup();

        const LivesState remote = pulled->data.isEmpty() ? LivesState{}
                                                         : parse_lives_payload(pulled->data).value_or(LivesState{});
        const LivesState local{live_sources_updated(), load_live_sources()};
        const qint64 now = QDateTime::currentSecsSinceEpoch();
        LivesState result = local;
        bool take = false;
        bool push = false;
        if (pulled->rev == 0) {
            push = !local.sources.isEmpty();
            result.updated = local.updated > 0 ? local.updated : now;
        } else if (first) {
            result = {now, remote.sources};
            for (const LiveSource& mine : local.sources) {
                const bool known = std::ranges::any_of(
                    result.sources, [&mine](const LiveSource& theirs) { return same_source_url(theirs.url, mine.url); });
                if (!known) {
                    result.sources << mine;
                }
            }
            take = result.sources != local.sources;
            push = result.sources != remote.sources;
            if (!push) {
                result.updated = remote.updated;
            }
        } else {
            const bool local_changed = local.updated > base;
            const bool remote_changed = pulled->rev != known_rev;
            if (remote_changed && (!local_changed || remote.updated > local.updated)) {
                result = remote;
                take = true;
            } else if (local_changed) {
                push = true;
            }
        }
        if (take) {
            save_live_sources(result.sources, false, result.updated);
            changed_ = true;
        }
        auto remember = [this, updated = result.updated](qint64 rev) {
            QSettings state;
            state.beginGroup(state_group());
            state.setValue(kLivesRevKey, rev);
            state.setValue(kLivesBaseKey, std::max(updated, live_sources_updated()));
        };
        if (!push) {
            remember(pulled->rev);
            sync_history(1);
            return;
        }
        vault_.sync_push(kLivesKind, pulled->rev, lives_payload(result), this,
                         [this, attempt, remember](const std::expected<qint64, QString>& pushed) {
                             if (!pushed) {
                                 if (pushed.error() == Vault::kSyncConflict && attempt < kMaxAttempts) {
                                     sync_lives(attempt + 1);
                                 } else {
                                     finish(pushed.error());
                                 }
                                 return;
                             }
                             remember(*pushed);
                             sync_history(1);
                         });
    });
}

void VideoSync::sync_history(int attempt) {
    vault_.sync_pull(kHistoryKind, this, [this, attempt](const std::expected<Vault::SyncBlob, QString>& pulled) {
        if (!pulled) {
            finish(pulled.error());
            return;
        }
        const HistoryState remote = pulled->data.isEmpty() ? HistoryState{}
                                                           : parse_history_payload(pulled->data).value_or(HistoryState{});
        const HistoryState local{load_watch_history(), load_watch_removals()};
        const HistoryState merged = merge_history(local, remote);
        if (merged.records != local.records) {
            save_watch_history(merged.records);
            changed_ = true;
        }
        if (merged.removals != local.removals) {
            save_watch_removals(merged.removals);
        }
        const bool empty = merged.records.isEmpty() && merged.removals.isEmpty();
        if (merged == remote || (pulled->rev == 0 && empty)) {
            QSettings state;
            state.beginGroup(state_group());
            state.setValue(kHistoryRevKey, pulled->rev);
            finish({});
            return;
        }
        vault_.sync_push(kHistoryKind, pulled->rev, history_payload(merged), this,
                         [this, attempt](const std::expected<qint64, QString>& pushed) {
                             if (!pushed) {
                                 if (pushed.error() == Vault::kSyncConflict && attempt < kMaxAttempts) {
                                     sync_history(attempt + 1);
                                 } else {
                                     finish(pushed.error());
                                 }
                                 return;
                             }
                             QSettings state;
                             state.beginGroup(state_group());
                             state.setValue(kHistoryRevKey, *pushed);
                             finish({});
                         });
    });
}

void VideoSync::finish(const QString& error) {
    running_ = false;
    status_ = error.isEmpty()
                  ? QStringLiteral("已和账号 %1 同步（%2）")
                        .arg(vault_.email(), QDateTime::currentDateTime().toString(QStringLiteral("HH:mm")))
                  : QStringLiteral("同步没成功：%1").arg(error);
    emit status_changed();
    if (changed_) {
        emit synced();
    }
    if (again_) {
        sync_later(1000);
    }
}

}  // namespace mp::ui
