#include "live_sources.h"

#include <QDateTime>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPointer>
#include <QSettings>
#include <QUrl>

#include "app_settings.h"
#include "video_sources.h"

namespace mp::ui {

namespace {

const QString kLivesKey = QStringLiteral("liveSources/list");           // 直播源列表（DPAPI 加密的 JSON）
const QString kLivesUpdatedKey = QStringLiteral("liveSources/updated");  // 直播源列表上次改动的时间
constexpr qint64 kListCacheSeconds = 10 * 60;  // 直播列表 10 分钟内取过的不再取（换台、来回切页面时不用每次等）

QString qstr(const std::string& text) { return QString::fromStdString(text); }

// 这次运行里取过的直播列表：地址 → 解析结果和取到的时间。只在界面线程里用
struct CachedList {
    LiveGroups groups;
    qint64 fetched = 0;
};
QHash<QString, CachedList>& list_cache() {
    static QHash<QString, CachedList> cache;
    return cache;
}

}  // namespace

QList<LiveSource> load_live_sources() {
    const QSettings settings;
    const QJsonArray array = QJsonDocument::fromJson(read_protected(settings, kLivesKey).toUtf8()).array();
    QList<LiveSource> sources;
    for (const QJsonValue& value : array) {
        const QJsonObject item = value.toObject();
        LiveSource source{item.value(QLatin1String("id")).toString(), item.value(QLatin1String("name")).toString(),
                          item.value(QLatin1String("url")).toString(), item.value(QLatin1String("enabled")).toBool(true)};
        if (!source.id.isEmpty() && !source.url.isEmpty()) {
            sources << source;
        }
    }
    return sources;
}

void save_live_sources(const QList<LiveSource>& sources, bool user_edit, qint64 updated) {
    if (user_edit) {
        // 设置每次点"确定"都会来存一遍：没改就不动修改时间，免得同步时把别的电脑上新改的盖掉
        if (sources == load_live_sources()) {
            return;
        }
        updated = QDateTime::currentSecsSinceEpoch();
    }
    QSettings settings;
    settings.setValue(kLivesUpdatedKey, updated);
    QJsonArray array;
    for (const LiveSource& source : sources) {
        array.append(QJsonObject{{QStringLiteral("id"), source.id},
                                 {QStringLiteral("name"), source.name},
                                 {QStringLiteral("url"), source.url},
                                 {QStringLiteral("enabled"), source.enabled}});
    }
    write_protected(settings, kLivesKey,
                    array.isEmpty() ? QString() : QString::fromUtf8(QJsonDocument(array).toJson(QJsonDocument::Compact)));
}

qint64 live_sources_updated() { return QSettings().value(kLivesUpdatedKey, 0).toLongLong(); }

void fetch_live_list(CmsClient& client, const LiveSource& source, bool force, QObject* context,
                     std::function<void(const std::expected<LiveGroups, QString>&)> callback) {
    const qint64 now = QDateTime::currentSecsSinceEpoch();
    if (const auto cached = list_cache().constFind(source.url);
        !force && cached != list_cache().cend() && now - cached->fetched < kListCacheSeconds) {
        QMetaObject::invokeMethod(
            context, [callback = std::move(callback), groups = cached->groups] { callback(groups); }, Qt::QueuedConnection);
        return;
    }
    const QString url = source.url;
    client.fetch_text(QUrl(url), {}, context, [url, callback = std::move(callback)](const std::expected<QByteArray, QString>& body) {
        if (!body) {
            callback(std::unexpected(body.error()));
            return;
        }
        auto groups = std::make_shared<const std::vector<LiveGroup>>(parse_live_list(std::string_view(body->constData(), body->size())));
        if (groups->empty()) {
            // 多半是网页（地址失效、被拦）或者别的格式
            callback(std::unexpected(QStringLiteral("列表里没有认得出的频道（不是 m3u 或 txt 直播列表，可能地址失效了）")));
            return;
        }
        list_cache().insert(url, CachedList{groups, QDateTime::currentSecsSinceEpoch()});
        callback(LiveGroups(groups));
    });
}

const LiveChannel* LivePlay::current() const {
    if (!groups || group < 0 || group >= static_cast<int>(groups->size())) {
        return nullptr;
    }
    const std::vector<LiveChannel>& channels = (*groups)[static_cast<std::size_t>(group)].channels;
    if (channel < 0 || channel >= static_cast<int>(channels.size())) {
        return nullptr;
    }
    return &channels[static_cast<std::size_t>(channel)];
}

QString LivePlay::url() const {
    const LiveChannel* item = current();
    if (item == nullptr || line < 0 || line >= static_cast<int>(item->urls.size())) {
        return {};
    }
    return qstr(item->urls[static_cast<std::size_t>(line)]);
}

QString LivePlay::name() const {
    const LiveChannel* item = current();
    return item != nullptr ? qstr(item->name) : QString();
}

QString LivePlay::group_name() const {
    return current() != nullptr ? qstr((*groups)[static_cast<std::size_t>(group)].name) : QString();
}

int LivePlay::line_count() const {
    const LiveChannel* item = current();
    return item != nullptr ? static_cast<int>(item->urls.size()) : 0;
}

LivePlay LivePlay::neighbor(int step) const {
    LivePlay next = *this;
    next.line = 0;
    if (current() == nullptr) {
        return next;
    }
    const int count = static_cast<int>((*groups)[static_cast<std::size_t>(group)].channels.size());
    next.channel = ((channel + step) % count + count) % count;
    return next;
}

}  // namespace mp::ui
