#include "video_sources.h"

#include <QDateTime>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QTimer>
#include <QDir>
#include <QImage>
#include <QPainter>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkDiskCache>
#include <QNetworkProxy>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QRegularExpression>
#include <QSettings>
#include <QStandardPaths>
#include <QUrl>
#include <QUuid>

#include <algorithm>
#include <optional>
#include <utility>

#include "app_settings.h"
#include "core/log.h"
#include "source_routes.h"
#include "image_io.h"
#include "cloud_api.h"
#include "core/bilibili.h"
#include "core/log.h"
#include "core/url.h"
#include "mediaplayer/version.h"

namespace mp::ui {

namespace {

const QString kSourcesKey = QStringLiteral("videoSources/list");     // 视频源列表（DPAPI 加密的 JSON）
const QString kHistoryKey = QStringLiteral("videoSources/history");  // 观看记录（JSON）
const QString kSourcesUpdatedKey = QStringLiteral("videoSources/updated");  // 视频源列表上次改动的时间
const QString kRemovalsKey = QStringLiteral("videoSources/removed");        // 从继续观看里删掉的记录（JSON）
constexpr int kMaxWatchRemovals = 200;  // 删除记录只留最近这么多条：再早的，别的电脑早就同步过了
constexpr int kApiTimeoutMs = 15000;     // 接口 15 秒没回应就当连不上
constexpr int kPosterTimeoutMs = 20000;
constexpr qint64 kPosterDiskCacheBytes = 200LL * 1024 * 1024;  // 海报的磁盘缓存最多 200 MB，满了自动删最旧的
constexpr int kPosterMemoryCount = 150;  // 内存里最多留这么多张缩好的海报（磁盘缓存保留，减少常驻内存）
constexpr int kSuggestLimit = 50;        // 搜索联想要几条（茅台实测最多给 50 条，不能翻页）

QString from_std(const std::string& text) { return QString::fromStdString(text); }

// 接口关掉了关键词搜索、网站的搜索联想也用不了时给用户看的话（CmsClient::search 靠它认出要不要改用搜索联想）
const QString& search_forbidden_text() {
    static const QString text = QStringLiteral("这个源不让搜索关键词，只能按分类看"
                                               "（在设置 → 视频源里取消勾选，搜索时就不找它了）");
    return text;
}

// 各家接口的字段类型不统一：编号、年份有的给数字、有的给字符串
QString json_text(const QJsonObject& object, const char* key) {
    const QJsonValue value = object.value(QLatin1String(key));
    if (value.isString()) {
        return value.toString().trimmed();
    }
    if (value.isDouble()) {
        return QString::number(value.toVariant().toLongLong());
    }
    return {};
}

// 换路重试的那次请求上记着第一次的出错原因（见 CmsClient::get、api_error_text）
constexpr const char* kFirstErrorProperty = "mpFirstError";

// 视频源接口没收到回应时给人看的原因。连上就被对方断开（RemoteHostClosedError）的，实测是这个接口国内直连被拦了
// （如意主域名 cj.rycjapi.com、1080、优质、iKun 的搜索接口都这样，走代理就通；它们的视频 CDN 反而只认国内 IP）
QString api_error_text(const QNetworkReply& reply) {
    // 换了条路重试、也没通：说第一次（直连）的原因，备用代理不通的原因不重要
    if (const QVariant first = reply.property(kFirstErrorProperty); first.isValid()) {
        return first.toString();
    }
    if (reply.error() == QNetworkReply::RemoteHostClosedError) {
        return QStringLiteral("连接被断开：这个接口国内直连可能被拦了，开着代理软件的话让它给这个接口的域名走代理");
    }
    return network_error_text(reply);
}

// 横图放进竖的框：整张按宽度缩进去、上下居中；背景是同一张图铺满、模糊（先缩到很小再放大）、压暗
QPixmap letterbox_poster(const QImage& image, const QSize& size) {
    constexpr int kBlurDivisor = 16;  // 背景先缩到 1/16 再放大：糊成一片，只剩颜色
    constexpr int kDarken = 150;      // 背景上盖一层半透明黑（0～255）：前景的图更突出
    QPixmap pixmap(size);
    pixmap.fill(Qt::black);
    QPainter painter(&pixmap);
    painter.setRenderHint(QPainter::SmoothPixmapTransform);
    const QImage cover = image.scaled(size, Qt::KeepAspectRatioByExpanding, Qt::FastTransformation);
    const QImage tiny = cover.scaled(std::max(1, cover.width() / kBlurDivisor), std::max(1, cover.height() / kBlurDivisor),
                                     Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
    const QImage blurred = tiny.scaled(cover.size(), Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
    painter.drawImage((size.width() - blurred.width()) / 2, (size.height() - blurred.height()) / 2, blurred);
    painter.fillRect(pixmap.rect(), QColor(0, 0, 0, kDarken));
    const QImage front = image.scaled(size, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    painter.drawImage((size.width() - front.width()) / 2, (size.height() - front.height()) / 2, front);
    painter.end();
    return pixmap;
}

QNetworkRequest api_request(const QUrl& url, int timeout_ms) {
    QNetworkRequest request(url);
    request.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("ST-Player/%1").arg(QLatin1String(kVersion)));
    request.setRawHeader("Accept", "application/json");
    request.setTransferTimeout(timeout_ms);
    return request;
}

}  // namespace

QJsonObject watch_to_json(const WatchRecord& record) {
    return {{QStringLiteral("source"), record.source_id},     {QStringLiteral("video"), record.video_id},
            {QStringLiteral("name"), record.name},            {QStringLiteral("pic"), record.pic},
            {QStringLiteral("line"), record.line},            {QStringLiteral("episode"), record.episode},
            {QStringLiteral("episodeName"), record.episode_name}, {QStringLiteral("position"), record.position},
            {QStringLiteral("duration"), record.duration},    {QStringLiteral("updated"), record.updated}};
}

WatchRecord watch_from_json(const QJsonObject& item) {
    WatchRecord record;
    record.source_id = item.value(QLatin1String("source")).toString();
    record.video_id = item.value(QLatin1String("video")).toString();
    record.name = item.value(QLatin1String("name")).toString();
    record.pic = item.value(QLatin1String("pic")).toString();
    record.line = item.value(QLatin1String("line")).toInt();
    record.episode = item.value(QLatin1String("episode")).toInt();
    record.episode_name = item.value(QLatin1String("episodeName")).toString();
    record.position = item.value(QLatin1String("position")).toDouble();
    record.duration = item.value(QLatin1String("duration")).toDouble();
    record.updated = item.value(QLatin1String("updated")).toInteger();
    return record;
}

void save_watch_history(const QList<WatchRecord>& records) {
    QJsonArray array;
    for (const WatchRecord& record : records) {
        array.append(watch_to_json(record));
    }
    QSettings().setValue(kHistoryKey, QString::fromUtf8(QJsonDocument(array).toJson(QJsonDocument::Compact)));
}

// ============================================================================
// 视频源列表、观看记录
// ============================================================================

QList<VideoSource> load_video_sources() {
    const QSettings settings;
    const QJsonArray array = QJsonDocument::fromJson(read_protected(settings, kSourcesKey).toUtf8()).array();
    QList<VideoSource> sources;
    for (const QJsonValue& value : array) {
        const QJsonObject item = value.toObject();
        VideoSource source;
        source.id = item.value(QLatin1String("id")).toString();
        source.name = item.value(QLatin1String("name")).toString();
        source.url = item.value(QLatin1String("url")).toString();
        source.enabled = item.value(QLatin1String("enabled")).toBool(true);
        if (!source.id.isEmpty() && !source.url.isEmpty()) {
            sources << source;
        }
    }
    return sources;
}

void save_video_sources(const QList<VideoSource>& sources, bool user_edit, qint64 updated) {
    if (user_edit) {
        // 设置对话框每次点"确定"都会来存一遍：没改就不动修改时间，免得同步时把别的电脑上新改的盖掉
        if (sources == load_video_sources()) {
            return;
        }
        updated = QDateTime::currentSecsSinceEpoch();
    }
    QSettings().setValue(kSourcesUpdatedKey, updated);
    QJsonArray array;
    for (const VideoSource& source : sources) {
        array.append(QJsonObject{{QStringLiteral("id"), source.id},
                                 {QStringLiteral("name"), source.name},
                                 {QStringLiteral("url"), source.url},
                                 {QStringLiteral("enabled"), source.enabled}});
    }
    QSettings settings;
    write_protected(settings, kSourcesKey,
                    array.isEmpty() ? QString()
                                    : QString::fromUtf8(QJsonDocument(array).toJson(QJsonDocument::Compact)));
}

QString new_source_id() { return QUuid::createUuid().toString(QUuid::Id128).left(12); }

qint64 video_sources_updated() { return QSettings().value(kSourcesUpdatedKey, 0).toLongLong(); }

namespace {

// 只收 http(s)、带域名的地址
bool is_http_url(const QString& text) {
    const QUrl url(text);
    return url.isValid() && !url.host().isEmpty() &&
           (url.scheme() == QLatin1String("http") || url.scheme() == QLatin1String("https"));
}

// 认出一个视频源；没名字用域名（B 站视频源叫「B 站」）。地址不是 http(s)、也不是 B 站视频源（bilibili:…）返回空
std::optional<VideoSource> make_parsed_source(QString name, const QString& url, bool enabled) {
    name = name.trimmed();
    if (is_bili_source(url.toStdString())) {
        return VideoSource{new_source_id(), name.isEmpty() ? QStringLiteral("B 站") : name, url.trimmed(), enabled};
    }
    if (!is_http_url(url)) {
        return std::nullopt;
    }
    return VideoSource{new_source_id(), name.isEmpty() ? QUrl(url).host() : name, url, enabled};
}

// JSON 里的一条：{name, url | api | baseUrl, isEnabled | enabled | active}
std::optional<VideoSource> source_from_json(const QJsonObject& item) {
    QString url;
    for (const char* key : {"url", "api", "baseUrl"}) {
        if (const QJsonValue value = item.value(QLatin1String(key)); value.isString()) {
            url = value.toString().trimmed();
            break;
        }
    }
    bool enabled = true;
    for (const char* key : {"isEnabled", "enabled", "active"}) {
        if (const QJsonValue value = item.value(QLatin1String(key)); value.isBool()) {
            enabled = value.toBool();
            break;
        }
    }
    return make_parsed_source(item.value(QLatin1String("name")).toString(), url, enabled);
}

// 一行文字：找到 http(s):// 开头的那段当地址，前面的当名字（去掉分隔符）。
// 代码里抄来的 { name: "…", api: "…" } 这种，名字取 name 引号里的，地址去掉末尾的引号
std::optional<VideoSource> source_from_line(const QString& line) {
    static const QRegularExpression kUrl(QStringLiteral(R"(https?://[^\s"'`,，<>]+)"),
                                         QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression kQuotedName(QStringLiteral(R"(\bname\s*:\s*["']([^"']+)["'])"));
    // B 站视频源（导出的文件里是「B 站 bilibili:」「演唱会 bilibili:https://…」）：整段 bilibili:… 是地址，
    // 不能只拿后面那个 https 当苹果CMS 接口
    static const QRegularExpression kBili(QStringLiteral(R"(\bbilibili:(?!//)[^\s"'`,，<>]*)"),
                                          QRegularExpression::CaseInsensitiveOption);
    if (const QRegularExpressionMatch bili = kBili.match(line); bili.hasMatch()) {
        QString name = line.left(bili.capturedStart());
        static const QRegularExpression kBiliSeparators(QStringLiteral(R"(^[\s,，|:：=\-]+|[\s,，|:：=\-]+$)"));
        name.remove(kBiliSeparators);
        return make_parsed_source(name, bili.captured(0), true);
    }
    const QRegularExpressionMatch url = kUrl.match(line);
    if (!url.hasMatch()) {
        return std::nullopt;
    }
    QString name;
    if (const QRegularExpressionMatch quoted = kQuotedName.match(line); quoted.hasMatch()) {
        name = quoted.captured(1);
    } else {
        // 「名称 地址」「名称,地址」「名称|地址」「名称：地址」：去掉名字两头的分隔符
        name = line.left(url.capturedStart());
        static const QRegularExpression kSeparators(QStringLiteral(R"(^[\s,，|:：=\-]+|[\s,，|:：=\-]+$)"));
        name.remove(kSeparators);
    }
    return make_parsed_source(name, url.captured(0), true);
}

}  // namespace

ParsedSources parse_source_list(const QString& text) {
    ParsedSources result;
    const QString trimmed = text.trimmed();
    // 先当 JSON 认；不是合法 JSON（比如从代码里抄来的、不带引号的 key）就退回按行认
    if (trimmed.startsWith(QLatin1Char('[')) || trimmed.startsWith(QLatin1Char('{'))) {
        QJsonParseError error{};
        const QJsonDocument document = QJsonDocument::fromJson(trimmed.toUtf8(), &error);
        if (error.error == QJsonParseError::NoError) {
            QJsonArray items;
            if (document.isArray()) {
                items = document.array();
            } else {
                const QJsonObject object = document.object();
                bool found = false;
                for (const char* key : {"sites", "videoSources", "sources"}) {
                    if (const QJsonValue value = object.value(QLatin1String(key)); value.isArray()) {
                        items = value.toArray();
                        found = true;
                        break;
                    }
                }
                if (!found) {
                    items.append(object);  // 单独一条 {name, url}
                }
            }
            for (const QJsonValue& value : items) {
                if (const auto source = source_from_json(value.toObject())) {
                    result.sources << *source;
                } else {
                    ++result.skipped;
                }
            }
            return result;
        }
    }
    for (const QString& raw : text.split(QLatin1Char('\n'))) {
        const QString line = raw.trimmed();
        // 空行、注释、单独的括号（从代码里整段抄来时的 [ ] { } 那几行）不算认不出
        if (line.isEmpty() || line.startsWith(QLatin1Char('#')) || line.startsWith(QLatin1String("//")) ||
            line.size() <= 3) {
            continue;
        }
        if (const auto source = source_from_line(line)) {
            result.sources << *source;
        } else {
            ++result.skipped;
        }
    }
    return result;
}

QByteArray format_source_list(const QList<VideoSource>& sources, bool json) {
    if (json) {
        // 和 parse_source_list 认的 JSON 一样（name、url、enabled），导回来连勾选状态都在
        QJsonArray array;
        for (const VideoSource& source : sources) {
            array.append(QJsonObject{{QStringLiteral("name"), source.name},
                                     {QStringLiteral("url"), source.url},
                                     {QStringLiteral("enabled"), source.enabled}});
        }
        return QJsonDocument(array).toJson(QJsonDocument::Indented);
    }
    QString text = QStringLiteral("# ST-Player 视频源：每行「名称 地址」，可以用「批量添加」导回来\n");
    for (const VideoSource& source : sources) {
        text += QStringLiteral("%1 %2\n").arg(source.name, source.url);
    }
    return text.toUtf8();
}

namespace {

constexpr int kHttpBatchStallMs = 3000;  // 下载器里单个请求多久没新数据就算卡住，重发
constexpr int kHttpBatchAttempts = 3;    // 单个请求最多发几次

// 一次打开共用一个 QNetworkAccessManager：它按主机留着连接，后面的请求不用再握手
class QtHttpBatch : public HttpBatch {
public:
    QtHttpBatch() { use_system_proxy(); }  // 和别的请求一样跟随系统代理（重复调用无害）

    std::vector<std::string> fetch(const std::vector<std::string>& urls, std::size_t bytes,
                                   std::chrono::milliseconds budget, const std::atomic<bool>* cancel) override;

private:
    QNetworkAccessManager network_;  // 建在调用线程里：请求、回调都在这个线程
};

std::vector<std::string> QtHttpBatch::fetch(const std::vector<std::string>& urls, std::size_t bytes,
                                            std::chrono::milliseconds budget, const std::atomic<bool>* cancel) {
    std::vector<std::string> heads(urls.size());
    if (urls.empty()) {
        return heads;
    }
    QElapsedTimer timer;
    timer.start();
    QNetworkAccessManager& network = network_;
    QEventLoop loop;
    std::vector<QNetworkReply*> replies(urls.size(), nullptr);
    std::vector<bool> finished(urls.size(), false);
    std::vector<int> attempts(urls.size(), 0);
    std::size_t pending = urls.size();
    int http2 = 0;
    const QByteArray range = "bytes=0-" + QByteArray::number(static_cast<qint64>(bytes) - 1);
    std::function<void(std::size_t)> start = [&](std::size_t i) {
        ++attempts[i];
        heads[i].clear();
        // 单个请求 kStallMs 没新数据就算卡住（Qt 的传输超时就是"多久没数据"）：有的 CDN 会让一部分连接卡死，
        // 重发一次往往马上就好，不能一等就是整个时限
        QNetworkRequest request = api_request(QUrl(QString::fromStdString(urls[i])), kHttpBatchStallMs);
        request.setRawHeader("Accept", "*/*");
        request.setRawHeader("Range", range);  // 服务器只发开头这么多；不认 Range 的读够了就断开
        request.setAttribute(QNetworkRequest::Http2AllowedAttribute, true);
        QNetworkReply* reply = network.get(request);
        replies[i] = reply;
        // 边到边收，收够了就断开（不认 Range 的服务器会把整段发过来）
        QObject::connect(reply, &QNetworkReply::readyRead, &loop, [&, i, reply] {
            if (finished[i] || replies[i] != reply) {
                return;
            }
            heads[i] += reply->read(static_cast<qint64>(bytes - std::min(bytes, heads[i].size()))).toStdString();
            if (heads[i].size() >= bytes) {
                reply->abort();
            }
        });
        QObject::connect(reply, &QNetworkReply::finished, &loop, [&, i, reply] {
            if (finished[i] || replies[i] != reply) {
                return;
            }
            if (heads[i].size() < bytes) {
                heads[i] += reply->read(static_cast<qint64>(bytes - heads[i].size())).toStdString();
            }
            const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            const bool ok = (status == 200 || status == 206) && !heads[i].empty();
            if (!ok) {
                log_debug("下载失败（第 {} 次，HTTP {}，{}）：{}", attempts[i], status,
                          reply->errorString().toStdString(), redact_credentials(display_name(urls[i])));
                // 超时、断线这类再试一次（时间还够、没取消的话）；服务器明确拒绝（4xx）的不试了
                const bool retry = attempts[i] < kHttpBatchAttempts && (status == 0 || status >= 500) &&
                                   timer.elapsed() + kHttpBatchStallMs < budget.count() &&
                                   !(cancel != nullptr && cancel->load(std::memory_order_relaxed));
                if (retry) {
                    reply->disconnect();
                    reply->deleteLater();
                    start(i);
                    return;
                }
                heads[i].clear();
            }
            finished[i] = true;
            http2 += reply->attribute(QNetworkRequest::Http2WasUsedAttribute).toBool() ? 1 : 0;
            if (--pending == 0) {
                loop.quit();
            }
        });
    };
    for (std::size_t i = 0; i < urls.size(); ++i) {
        start(i);
    }
    // 到点不等了；用户取消了也不等
    QTimer deadline;
    deadline.setSingleShot(true);
    QObject::connect(&deadline, &QTimer::timeout, &loop, &QEventLoop::quit);
    deadline.start(budget);
    QTimer poll;
    QObject::connect(&poll, &QTimer::timeout, &loop, [&] {
        if (cancel != nullptr && cancel->load(std::memory_order_relaxed)) {
            loop.quit();
        }
    });
    poll.start(100);
    if (pending > 0) {
        loop.exec();
    }
    for (std::size_t i = 0; i < replies.size(); ++i) {
        replies[i]->disconnect();
        if (!finished[i]) {
            heads[i].clear();  // 没读完的不算（开头不全，可能读不到时间戳）
            replies[i]->abort();
        }
        delete replies[i];
    }
    log_debug("下载 {} 个地址（每个最多 {} 字节）：{} 个拿到，用了 {} 毫秒，{} 个走的 HTTP/2", urls.size(), bytes,
              std::ranges::count_if(heads, [](const std::string& head) { return !head.empty(); }), timer.elapsed(),
              http2);
    return heads;
}

}  // namespace

std::unique_ptr<HttpBatch> make_http_batch() { return std::make_unique<QtHttpBatch>(); }

bool same_source_url(const QString& a, const QString& b) {
    const auto normalize = [](QString url) {
        url = url.trimmed().toLower();
        while (url.endsWith(QLatin1Char('/'))) {
            url.chop(1);
        }
        return url;
    };
    return normalize(a) == normalize(b);
}

QList<WatchRecord> load_watch_history() {
    const QJsonArray array = QJsonDocument::fromJson(QSettings().value(kHistoryKey).toString().toUtf8()).array();
    QList<WatchRecord> records;
    for (const QJsonValue& value : array) {
        const WatchRecord record = watch_from_json(value.toObject());
        if (!record.source_id.isEmpty() && !record.video_id.isEmpty()) {
            records << record;
        }
    }
    return records;
}

void record_watch(const WatchRecord& record) {
    QList<WatchRecord> records = load_watch_history();
    records.removeIf([&record](const WatchRecord& old) {
        return old.source_id == record.source_id && old.video_id == record.video_id;
    });
    WatchRecord latest = record;
    if (latest.updated == 0) {
        latest.updated = QDateTime::currentSecsSinceEpoch();
    }
    records.prepend(latest);
    while (records.size() > kMaxWatchHistory) {
        records.removeLast();
    }
    save_watch_history(records);
}

// 离结尾不到 1 分钟（短片按总长的 10%）就当这一集看完了：片尾字幕一般不看
constexpr double kFinishedNearEnd = 60.0;
constexpr double kFinishedFraction = 0.1;

bool watched_to_end(const WatchRecord& record) {
    return record.duration > 0 &&
           record.position >= record.duration - std::min(kFinishedNearEnd, record.duration * kFinishedFraction);
}

EpisodePlay resume_play(const VideoSource& source, const CmsVideo& video, const WatchRecord& record) {
    EpisodePlay play{source, video, record.line, record.episode, 0.0};
    if (!watched_to_end(record)) {
        play.start = record.position;
        return play;
    }
    EpisodePlay next = play;
    ++next.episode;
    return next.current() != nullptr ? next : play;
}

std::optional<EpisodePlay> resume_episode(const VideoSource& source, const CmsVideo& video, const WatchRecord& record) {
    EpisodePlay play = resume_play(source, video, record);
    if (play.current() == nullptr) {
        play.line = static_cast<int>(default_cms_line(video.lines));
        if (static_cast<std::size_t>(play.line) < video.lines.size()) {
            const auto& line = video.lines[static_cast<std::size_t>(play.line)];
            const int count = static_cast<int>(line.episodes.size());
            play.episode = std::clamp(record.episode, 0, std::max(count - 1, 0));
        }
        if (play.episode != record.episode) {
            play.start = 0.0;
        }
    }
    if (play.current() == nullptr) {
        return std::nullopt;
    }
    return play;
}

namespace {

// 跳过片头片尾存在设置的这一项里：片名的比对键 → "片头秒数,片尾秒数"
const QString kEpisodeSkipKey = QStringLiteral("videoSources/episodeSkip");

// 按剧分的键：片名的比对键（"丹道至尊""丹道 至尊"是同一部）；片名全是标点（几乎没有）时用原名
QString episode_skip_key(const QString& video_name) {
    const QString key = QString::fromStdString(cms_title_key(video_name.toStdString()));
    return key.isEmpty() ? video_name : key;
}

}  // namespace

EpisodeSkip load_episode_skip(const QString& video_name) {
    const QString value = QSettings().value(kEpisodeSkipKey).toMap().value(episode_skip_key(video_name)).toString();
    const QStringList parts = value.split(QLatin1Char(','));
    EpisodeSkip skip;
    if (parts.size() == 2) {
        skip.intro = std::max(parts[0].toDouble(), 0.0);
        skip.outro = std::max(parts[1].toDouble(), 0.0);
    }
    return skip;
}

void save_episode_skip(const QString& video_name, const EpisodeSkip& skip) {
    QSettings settings;
    QVariantMap all = settings.value(kEpisodeSkipKey).toMap();
    if (skip.empty()) {
        all.remove(episode_skip_key(video_name));
    } else {
        all.insert(episode_skip_key(video_name), QStringLiteral("%1,%2").arg(skip.intro).arg(skip.outro));
    }
    settings.setValue(kEpisodeSkipKey, all);
}

void remove_watch(const QString& source_id, const QString& video_id) {
    QList<WatchRecord> records = load_watch_history();
    records.removeIf([&](const WatchRecord& old) { return old.source_id == source_id && old.video_id == video_id; });
    save_watch_history(records);
    // 记下删过：同步时别的电脑上的那份才不会把它带回来
    QList<WatchRemoval> removals = load_watch_removals();
    removals.removeIf([&](const WatchRemoval& old) { return old.source_id == source_id && old.video_id == video_id; });
    removals.prepend({source_id, video_id, QDateTime::currentSecsSinceEpoch()});
    save_watch_removals(removals);
}

QList<WatchRemoval> load_watch_removals() {
    const QJsonArray array = QJsonDocument::fromJson(QSettings().value(kRemovalsKey).toString().toUtf8()).array();
    QList<WatchRemoval> removals;
    for (const QJsonValue& value : array) {
        const QJsonObject item = value.toObject();
        WatchRemoval removal{item.value(QLatin1String("source")).toString(),
                             item.value(QLatin1String("video")).toString(),
                             item.value(QLatin1String("at")).toInteger()};
        if (!removal.source_id.isEmpty() && !removal.video_id.isEmpty()) {
            removals << removal;
        }
    }
    return removals;
}

void save_watch_removals(const QList<WatchRemoval>& removals) {
    QJsonArray array;
    for (const WatchRemoval& removal : removals.mid(0, kMaxWatchRemovals)) {
        array.append(QJsonObject{{QStringLiteral("source"), removal.source_id},
                                 {QStringLiteral("video"), removal.video_id},
                                 {QStringLiteral("at"), removal.at}});
    }
    QSettings().setValue(kRemovalsKey, QString::fromUtf8(QJsonDocument(array).toJson(QJsonDocument::Compact)));
}

const CmsEpisode* EpisodePlay::current() const {
    if (line < 0 || static_cast<std::size_t>(line) >= video.lines.size()) {
        return nullptr;
    }
    const std::vector<CmsEpisode>& episodes = video.lines[static_cast<std::size_t>(line)].episodes;
    return episode >= 0 && static_cast<std::size_t>(episode) < episodes.size()
               ? &episodes[static_cast<std::size_t>(episode)]
               : nullptr;
}

QString EpisodePlay::title() const {
    const CmsEpisode* item = current();
    if (item == nullptr || video.lines[static_cast<std::size_t>(line)].episodes.size() <= 1) {
        return video.name;  // 电影只有一集：只显示片名
    }
    return QStringLiteral("%1 %2").arg(video.name, from_std(item->name));
}

// ============================================================================
// 接口
// ============================================================================

std::expected<CmsPage, QString> parse_cms_page(const QByteArray& body, const VideoSource& source) {
    QJsonParseError error{};
    const QJsonDocument document = QJsonDocument::fromJson(body, &error);
    if (error.error != QJsonParseError::NoError || !document.isObject()) {
        return std::unexpected(QStringLiteral("返回的不是视频源接口的数据：检查一下地址填对没有（接口要返回 JSON）"));
    }
    const QJsonObject root = document.object();
    const QJsonValue list = root.value(QLatin1String("list"));
    if (!list.isArray()) {
        const QString message = root.value(QLatin1String("msg")).toString();
        // 苹果CMS 后台关掉了接口搜索：回 {"code":1002,"msg":"Current API forbids keyword search."}（如茅台资源），
        // 只能按分类浏览。换成中文，顺便告诉用户怎么让它别再参与搜索
        if (message.contains(QLatin1String("forbids keyword search"), Qt::CaseInsensitive)) {
            return std::unexpected(search_forbidden_text());
        }
        // code 为 1 是成功，只是这一页没有片子（如要的页码超过了最后一页，如意回 {"code":1,"msg":"数据列表",
        // "list":null}）：当空页，别把"数据列表"当成错误给用户看
        if (root.value(QLatin1String("code")).toVariant().toInt() == 1) {
            return CmsPage{{}, root.value(QLatin1String("page")).toVariant().toInt(),
                           root.value(QLatin1String("pagecount")).toVariant().toInt()};
        }
        return std::unexpected(message.isEmpty() ? QStringLiteral("返回的数据里没有影片列表")
                                                 : QStringLiteral("接口返回：%1").arg(message));
    }
    CmsPage page;
    page.page = root.value(QLatin1String("page")).toVariant().toInt();
    page.page_count = root.value(QLatin1String("pagecount")).toVariant().toInt();
    for (const QJsonValue& value : list.toArray()) {
        const QJsonObject item = value.toObject();
        CmsVideo video;
        video.source_id = source.id;
        video.source_name = source.name;
        video.id = json_text(item, "vod_id");
        video.name = json_text(item, "vod_name");
        if (video.id.isEmpty() || video.name.isEmpty()) {
            continue;
        }
        video.pic = json_text(item, "vod_pic");
        video.remarks = json_text(item, "vod_remarks");
        video.type = json_text(item, "type_name");
        video.year = json_text(item, "vod_year");
        video.area = json_text(item, "vod_area");
        video.director = json_text(item, "vod_director");
        video.actor = json_text(item, "vod_actor");
        video.content = from_std(strip_html(json_text(item, "vod_content").toStdString()));
        video.time = json_text(item, "vod_time");
        video.lines = parse_cms_play_urls(json_text(item, "vod_play_from").toStdString(),
                                          json_text(item, "vod_play_url").toStdString());
        page.videos << video;
    }
    return page;
}

std::expected<QList<CmsCategory>, QString> parse_cms_categories(const QByteArray& body) {
    QJsonParseError error{};
    const QJsonDocument document = QJsonDocument::fromJson(body, &error);
    if (error.error != QJsonParseError::NoError || !document.isObject()) {
        return std::unexpected(QStringLiteral("返回的不是视频源接口的数据"));
    }
    const QJsonValue classes = document.object().value(QLatin1String("class"));
    if (!classes.isArray()) {
        return std::unexpected(QStringLiteral("这个视频源没有提供分类"));
    }
    QList<CmsCategory> categories;
    for (const QJsonValue& value : classes.toArray()) {
        const QJsonObject item = value.toObject();
        CmsCategory category{json_text(item, "type_id"), json_text(item, "type_pid"), json_text(item, "type_name")};
        if (category.parent_id == QLatin1String("0")) {
            category.parent_id.clear();  // 大类的上级编号写成 0
        }
        if (!category.id.isEmpty() && !category.name.isEmpty()) {
            categories << category;
        }
    }
    return categories;
}

CmsClient::CmsClient(QObject* parent) : QObject(parent), posters_(kPosterMemoryCount) {
    // 直连的那个明确不走代理（不跟系统代理）；走代理的那个每次发请求前设成 SourceRoutes 找到的代理
    network_.setProxy(QNetworkProxy::NoProxy);
    // 海报走磁盘缓存：下次打开窗口直接从本机读，不用每次都下载（接口数据不缓存，每次都要最新的）。
    // 两个各用各的目录（同一个目录给两个缓存对象同时写会乱）
    for (const auto& [manager, folder] : {std::pair{&network_, QStringLiteral("posters")},
                                          std::pair{&proxied_, QStringLiteral("posters-proxy")}}) {
        auto* cache = new QNetworkDiskCache();
        cache->setCacheDirectory(QDir(QStandardPaths::writableLocation(QStandardPaths::CacheLocation)).filePath(folder));
        cache->setMaximumCacheSize(kPosterDiskCacheBytes);
        manager->setCache(cache);  // 交给它管理
    }
}

CmsClient::~CmsClient() {
    // 关程序时还有请求没回来：先断开回调再中止，免得回调用到已经没了的界面
    for (QNetworkAccessManager* manager : {&network_, &proxied_}) {
        for (QNetworkReply* reply : manager->findChildren<QNetworkReply*>()) {
            reply->disconnect();
            reply->abort();
        }
    }
}

void CmsClient::get(const QNetworkRequest& request, QObject* context, std::function<void(QNetworkReply*)> done,
                    bool retried, const QString& first_error) {
    SourceRoutes& routes = SourceRoutes::instance();
    const QString host = request.url().host();
    const bool via_proxy = routes.via_proxy(host);
    if (via_proxy) {
        proxied_.setProxy(*routes.proxy());
    }
    QNetworkReply* reply = (via_proxy ? proxied_ : network_).get(request);
    if (!first_error.isEmpty()) {
        reply->setProperty(kFirstErrorProperty, first_error);  // 这次也不通时报直连那次的原因
    }
    connect(reply, &QNetworkReply::finished, reply, &QObject::deleteLater);
    connect(reply, &QNetworkReply::finished, context,
            [this, reply, request, context, done = std::move(done), retried, host, via_proxy]() mutable {
                const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
                // 没收到回应，或者 403（有的站按出口 IP 拒绝）：这条路不通
                const bool unreachable = status == 0 || status == 403;
                if (unreachable && !retried && SourceRoutes::instance().switch_after_failure(host, via_proxy)) {
                    log_info("视频源接口 {} {}不通（{}），改走{}再试", host.toStdString(), via_proxy ? "走代理" : "直连",
                             status == 0 ? reply->errorString().toStdString() : "HTTP 403", via_proxy ? "直连" : "代理");
                    // 两条路都不通时说直连那次的原因（"可能被拦了"比"连不上代理"有用）：这次是直连就把原因带给重试
                    const QString direct_error =
                        via_proxy ? QString()
                                  : status == 0 ? api_error_text(*reply) : QStringLiteral("接口返回 HTTP %1").arg(status);
                    get(request, context, std::move(done), true, direct_error);
                    return;
                }
                if (!unreachable) {
                    SourceRoutes::instance().succeeded(host, via_proxy);
                } else if (retried) {
                    SourceRoutes::instance().forget(host);  // 两条路都不通：下次照旧先直连
                }
                done(reply);
            });
}

void CmsClient::fetch_page(const VideoSource& source, const QString& url, QObject* context, PageCallback callback) {
    QNetworkRequest request = api_request(QUrl(url), kApiTimeoutMs);
    request.setAttribute(QNetworkRequest::CacheLoadControlAttribute, QNetworkRequest::AlwaysNetwork);
    request.setAttribute(QNetworkRequest::CacheSaveControlAttribute, false);
    get(request, context, [source, callback = std::move(callback)](QNetworkReply* reply) {
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (status == 0) {
            callback(std::unexpected(api_error_text(*reply)));
            return;
        }
        if (status != 200) {
            callback(std::unexpected(QStringLiteral("接口返回 HTTP %1").arg(status)));
            return;
        }
        callback(parse_cms_page(reply->readAll(), source));
    });
}

void CmsClient::search(const VideoSource& source, const QString& keyword, int page, QObject* context,
                       PageCallback callback) {
    if (is_bili_source(source.url.toStdString())) {
        bili_page(source, QString::fromStdString(bili_search_url(keyword.toStdString(), page)), page, false, context,
                  std::move(callback));
        return;
    }
    if (search_forbidden_.contains(source.url)) {
        search_by_suggest(source, keyword, page, context, std::move(callback));  // 已经知道它不让搜：省掉一来一回
        return;
    }
    fetch_page(source,
               QString::fromStdString(cms_request_url(source.url.toStdString(), CmsAction::Search,
                                                      keyword.toStdString(), page)),
               context,
               [this, source, keyword, page, context,
                callback = std::move(callback)](const std::expected<CmsPage, QString>& result) mutable {
                   if (result || result.error() != search_forbidden_text()) {
                       callback(result);
                       return;
                   }
                   // 接口关掉了关键词搜索（如茅台资源）：改用网站自带的搜索联想，记下来下次直接走这条路
                   search_forbidden_.insert(source.url);
                   search_by_suggest(source, keyword, page, context, std::move(callback));
               });
}

void CmsClient::search_by_suggest(const VideoSource& source, const QString& keyword, int page, QObject* context,
                                  PageCallback callback) {
    const std::string url = cms_suggest_url(source.url.toStdString(), keyword.toStdString(), kSuggestLimit);
    if (url.empty()) {
        callback(std::unexpected(search_forbidden_text()));
        return;
    }
    QNetworkRequest request = api_request(QUrl(QString::fromStdString(url)), kApiTimeoutMs);
    request.setAttribute(QNetworkRequest::CacheLoadControlAttribute, QNetworkRequest::AlwaysNetwork);
    request.setAttribute(QNetworkRequest::CacheSaveControlAttribute, false);
    get(request, context, [this, source, page, context, callback = std::move(callback)](QNetworkReply* reply) mutable {
                // 回的是 {"code":1,"list":[{"id":44792,"name":"天网",…},…]}；拿不到（网站关了、不是苹果CMS）就照旧报不让搜索
                const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
                const QJsonDocument document = QJsonDocument::fromJson(reply->readAll());
                const QJsonValue list = document.object().value(QLatin1String("list"));
                if (status != 200 || !list.isArray()) {
                    callback(std::unexpected(search_forbidden_text()));
                    return;
                }
                QStringList ids;
                for (const QJsonValue& value : list.toArray()) {
                    if (const QString id = json_text(value.toObject(), "id"); !id.isEmpty()) {
                        ids << id;
                    }
                }
                if (ids.isEmpty()) {
                    callback(CmsPage{{}, 1, 1});  // 搜索联想正常，就是没有这个名字的片子
                    return;
                }
                // 按编号取详情：接口一页 20 部，翻页照常用 pg
                fetch_page(source,
                           QString::fromStdString(cms_request_url(source.url.toStdString(), CmsAction::Detail,
                                                                  ids.join(QLatin1Char(',')).toStdString(), page)),
                           context, std::move(callback));
            });
}

void CmsClient::latest(const VideoSource& source, int page, QObject* context, PageCallback callback) {
    if (is_bili_source(source.url.toStdString())) {
        bili_latest(source, page, context, std::move(callback));
        return;
    }
    fetch_page(source, QString::fromStdString(cms_request_url(source.url.toStdString(), CmsAction::List, {}, page)),
               context, std::move(callback));
}

void CmsClient::category(const VideoSource& source, const QString& type_id, int page, QObject* context,
                         PageCallback callback) {
    if (is_bili_source(source.url.toStdString())) {
        // B 站的分类编号就是搜索关键词
        bili_page(source, QString::fromStdString(bili_search_url(type_id.toStdString(), page)), page, false, context,
                  std::move(callback));
        return;
    }
    fetch_page(source,
               QString::fromStdString(cms_request_url(source.url.toStdString(), CmsAction::Category,
                                                      type_id.toStdString(), page)),
               context, std::move(callback));
}

void CmsClient::categories(const VideoSource& source, QObject* context, CategoriesCallback callback) {
    if (const auto cached = categories_.constFind(source.url); cached != categories_.cend()) {
        // 也走一次事件循环再回调：和联网取的一样是"之后"才回来，调用方不用分两种情况
        QMetaObject::invokeMethod(context, [callback = std::move(callback), list = *cached] { callback(list); },
                                  Qt::QueuedConnection);
        return;
    }
    if (is_bili_source(source.url.toStdString())) {
        bili_categories(source, context, std::move(callback));
        return;
    }
    QNetworkRequest request =
        api_request(QUrl(QString::fromStdString(cms_request_url(source.url.toStdString(), CmsAction::Classes))),
                    kApiTimeoutMs);
    request.setAttribute(QNetworkRequest::CacheLoadControlAttribute, QNetworkRequest::AlwaysNetwork);
    request.setAttribute(QNetworkRequest::CacheSaveControlAttribute, false);
    get(request, context, [this, url = source.url, callback = std::move(callback)](QNetworkReply* reply) {
                const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
                if (status == 0) {
                    callback(std::unexpected(api_error_text(*reply)));
                    return;
                }
                if (status != 200) {
                    callback(std::unexpected(QStringLiteral("接口返回 HTTP %1").arg(status)));
                    return;
                }
                const auto parsed = parse_cms_categories(reply->readAll());
                if (parsed) {
                    categories_.insert(url, *parsed);  // 只缓存成功的：失败的下次再试
                }
                callback(parsed);
            });
}

void CmsClient::detail(const VideoSource& source, const QString& video_id, QObject* context, VideoCallback callback) {
    if (is_bili_source(source.url.toStdString())) {
        bili_detail(source, video_id, context, std::move(callback));
        return;
    }
    fetch_page(source,
               QString::fromStdString(
                   cms_request_url(source.url.toStdString(), CmsAction::Detail, video_id.toStdString())),
               context, [video_id, callback = std::move(callback)](const std::expected<CmsPage, QString>& page) {
                   if (!page) {
                       callback(std::unexpected(page.error()));
                       return;
                   }
                   for (const CmsVideo& video : page->videos) {
                       if (video.id == video_id) {
                           callback(video);
                           return;
                       }
                   }
                   callback(std::unexpected(QStringLiteral("视频源上没找到这部影片（可能已经删掉了）")));
               });
}

void CmsClient::fetch_text(const QUrl& url, const QByteArray& user_agent, QObject* context,
                           std::function<void(const std::expected<QByteArray, QString>&)> callback) {
    if (!url.isValid() || url.host().isEmpty() ||
        (url.scheme() != QLatin1String("http") && url.scheme() != QLatin1String("https"))) {
        QMetaObject::invokeMethod(
            context, [callback = std::move(callback)] { callback(std::unexpected(QStringLiteral("地址要以 http:// 或 https:// 开头"))); },
            Qt::QueuedConnection);
        return;
    }
    QNetworkRequest request = api_request(url, kApiTimeoutMs);
    request.setRawHeader("Accept", "*/*");
    if (!user_agent.isEmpty()) {
        request.setHeader(QNetworkRequest::UserAgentHeader, user_agent);
    }
    request.setAttribute(QNetworkRequest::CacheLoadControlAttribute, QNetworkRequest::AlwaysNetwork);
    request.setAttribute(QNetworkRequest::CacheSaveControlAttribute, false);
    get(request, context, [callback = std::move(callback)](QNetworkReply* reply) {
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (status == 0) {
            callback(std::unexpected(api_error_text(*reply)));
            return;
        }
        if (status < 200 || status >= 300) {
            callback(std::unexpected(QStringLiteral("服务器返回 HTTP %1").arg(status)));
            return;
        }
        callback(reply->readAll());
    });
}

void CmsClient::poster(const QString& url, const QSize& size, QObject* context,
                       std::function<void(const QPixmap&)> callback, bool fit) {
    const QUrl target(url);
    if (url.isEmpty() || !target.isValid() ||
        (target.scheme() != QLatin1String("http") && target.scheme() != QLatin1String("https"))) {
        return;
    }
    const QString key = QStringLiteral("%1|%2x%3%4").arg(url).arg(size.width()).arg(size.height()).arg(fit ? QLatin1String("f") : QLatin1String());
    if (const QPixmap* cached = posters_.object(key)) {
        QMetaObject::invokeMethod(
            context, [callback = std::move(callback), pixmap = *cached] { callback(pixmap); }, Qt::QueuedConnection);
        return;
    }
    QNetworkRequest request = api_request(target, kPosterTimeoutMs);
    request.setRawHeader("Accept", "image/*");
    request.setAttribute(QNetworkRequest::CacheLoadControlAttribute, QNetworkRequest::PreferCache);
    get(request, context, [this, key, size, fit, callback = std::move(callback)](QNetworkReply* reply) {
        if (reply->error() != QNetworkReply::NoError) {
            return;
        }
        // 不能用 QImage::loadFromData：程序只带了 gif、ico 两个 Qt 图片插件，海报大多是 jpg、webp，
        // 交给 load_image_data（Qt 不认的格式走 Windows 自带的 WIC 解码，和看图页一样）
        const QImage image = load_image_data(reply->readAll());
        if (image.isNull()) {
            return;
        }
        if (fit) {
            // 台标：整张缩进去、居中，四周透明
            const QImage scaled = image.scaled(size, Qt::KeepAspectRatio, Qt::SmoothTransformation);
            QPixmap pixmap(size);
            pixmap.fill(Qt::transparent);
            QPainter painter(&pixmap);
            painter.drawImage((size.width() - scaled.width()) / 2, (size.height() - scaled.height()) / 2, scaled);
            painter.end();
            posters_.insert(key, new QPixmap(pixmap));
            callback(pixmap);
            return;
        }
        if (image.width() * 10 > image.height() * 12 && size.height() > size.width()) {
            // 横图放进竖的海报框（B 站的封面都是 16:10）：裁成竖的只剩中间三分之一，封面上的字都切没了。
            // 改成整张缩进去、上下居中，空出来的地方垫一层放大、模糊、压暗的同一张图
            const QPixmap pixmap = letterbox_poster(image, size);
            posters_.insert(key, new QPixmap(pixmap));
            callback(pixmap);
            return;
        }
        // 铺满再居中裁掉多出来的：海报墙上每张一样大
        const QImage scaled = image.scaled(size, Qt::KeepAspectRatioByExpanding, Qt::SmoothTransformation);
        const QPixmap pixmap = QPixmap::fromImage(scaled.copy((scaled.width() - size.width()) / 2,
                                                              (scaled.height() - size.height()) / 2, size.width(),
                                                              size.height()));
        posters_.insert(key, new QPixmap(pixmap));
        callback(pixmap);
    });
}

}  // namespace mp::ui
