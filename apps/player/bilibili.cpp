#include "bilibili.h"

#include <QDateTime>
#include <QEventLoop>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMetaObject>
#include <QMutex>
#include <QMutexLocker>
#include <QNetworkAccessManager>
#include <QNetworkProxy>
#include <QNetworkReply>
#include <QTimer>

#include <stdexcept>
#include <utility>

#include "cloud_api.h"
#include "core/bilibili.h"
#include "core/cms_api.h"
#include "core/log.h"
#include "core/time_format.h"

namespace mp::ui {

namespace bili {

namespace {

// 和网页一样的浏览器标识：B 站接口看到程序自己的 User-Agent（如 "ST-Player/0.2.16"）会拒绝搜索（HTTP 412）
constexpr const char* kBrowserUserAgent =
    "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/141.0.0.0 Safari/537.36";

QString qstr(const std::string& text) { return QString::fromStdString(text); }

// 访客标识：视频源窗口（界面线程）和播放器的工作线程都会读写
QMutex g_cookie_mutex;
QByteArray g_cookie;

// 整数字段：数字、数字字符串都认
qint64 json_int(const QJsonValue& value) {
    if (value.isDouble()) {
        return value.toInteger();
    }
    return value.toString().trimmed().toLongLong();
}

// 解析成 JSON 对象，接口的 code 不是 0 就返回原因
std::expected<QJsonObject, QString> api_root(const QByteArray& body) {
    QJsonParseError error{};
    const QJsonDocument document = QJsonDocument::fromJson(body, &error);
    if (error.error != QJsonParseError::NoError || !document.isObject()) {
        return std::unexpected(QStringLiteral("B 站返回的不是接口数据（可能被拦了），过一会儿再试"));
    }
    const QJsonObject root = document.object();
    const qint64 code = json_int(root.value(QLatin1String("code")));
    if (code == 0) {
        return root;
    }
    const QString message = root.value(QLatin1String("message")).toString();
    switch (code) {
        case -412:
            return std::unexpected(QStringLiteral("B 站拒绝了请求（访问太频繁），过一会儿再试"));
        case -404:
        case 62002:
        case 62004:
            return std::unexpected(QStringLiteral("这个视频不存在或者看不了了（可能被删掉、设成了不公开）"));
        case 62012:
            return std::unexpected(QStringLiteral("这个视频只有 UP 主自己能看"));
        case -10403:
            return std::unexpected(QStringLiteral("这个视频要大会员、或者限制了地区，不登录看不了"));
        default:
            return std::unexpected(message.isEmpty() ? QStringLiteral("B 站返回错误（%1）").arg(code)
                                                     : QStringLiteral("B 站返回：%1（%2）").arg(message).arg(code));
    }
}

// 发布时间（UNIX 秒）→ 年份；没有为空
QString year_of(qint64 pubdate) {
    return pubdate > 0 ? QDateTime::fromSecsSinceEpoch(pubdate).toString(QStringLiteral("yyyy")) : QString();
}

// 一部影片里 B 站共有的那几项：UP 主、发布年份、播放量、时长。
// 放进苹果CMS 的字段里（type / year / area / remarks），海报墙的角标、详情里那一行照常显示，不用另开字段
void fill_common(CmsVideo& video, const QString& author, qint64 pubdate, qint64 views, int seconds) {
    if (!author.isEmpty()) {
        video.type = QStringLiteral("UP主 %1").arg(author);
    }
    video.year = year_of(pubdate);
    if (views >= 0) {
        video.area = QStringLiteral("播放 %1").arg(qstr(format_bili_count(views)));
    }
    if (seconds > 0) {
        video.remarks = qstr(format_duration(seconds));
    }
}

CmsVideo new_video(const VideoSource& source, const QString& bvid, const QString& title, const QString& pic) {
    CmsVideo video;
    video.source_id = source.id;
    video.source_name = source.name;
    video.id = bvid;
    // 搜索结果的标题带关键词高亮（<em class="keyword">）和 &amp; 这类实体
    video.name = qstr(strip_html(title.toStdString())).simplified();
    video.pic = qstr(bili_cover_url(pic.toStdString()));
    return video;
}

}  // namespace

QNetworkRequest api_request(const QUrl& url, const QByteArray& cookie) {
    QNetworkRequest request(url);
    request.setHeader(QNetworkRequest::UserAgentHeader, QByteArray(kBrowserUserAgent));
    request.setRawHeader("Referer", QByteArray(kBiliReferer.data(), static_cast<qsizetype>(kBiliReferer.size())));
    request.setRawHeader("Accept", "application/json, text/plain, */*");
    if (!cookie.isEmpty()) {
        request.setRawHeader("Cookie", cookie);
    }
    request.setTransferTimeout(kApiTimeoutMs);
    // 接口数据每次都要最新的，不进海报用的磁盘缓存
    request.setAttribute(QNetworkRequest::CacheLoadControlAttribute, QNetworkRequest::AlwaysNetwork);
    request.setAttribute(QNetworkRequest::CacheSaveControlAttribute, false);
    return request;
}

QByteArray parse_visitor_cookie(const QByteArray& body) {
    const auto root = api_root(body);
    if (!root) {
        return {};
    }
    const QJsonObject data = root->value(QLatin1String("data")).toObject();
    const QString b3 = data.value(QLatin1String("b_3")).toString();
    const QString b4 = data.value(QLatin1String("b_4")).toString();
    if (b3.isEmpty()) {
        return {};
    }
    QByteArray cookie = "buvid3=" + QUrl::toPercentEncoding(b3);
    if (!b4.isEmpty()) {
        cookie += "; buvid4=" + QUrl::toPercentEncoding(b4);
    }
    return cookie;
}

QByteArray visitor_cookie() {
    const QMutexLocker lock(&g_cookie_mutex);
    return g_cookie;
}

void set_visitor_cookie(const QByteArray& cookie) {
    const QMutexLocker lock(&g_cookie_mutex);
    g_cookie = cookie;
}

QString http_error_text(int status) {
    if (status == 412) {
        return QStringLiteral("B 站拒绝了请求（访问太频繁），过一会儿再试");
    }
    return QStringLiteral("B 站返回 HTTP %1").arg(status);
}

std::expected<CmsPage, QString> parse_search(const QByteArray& body, const VideoSource& source, int page) {
    const auto root = api_root(body);
    if (!root) {
        return std::unexpected(root.error());
    }
    const QJsonObject data = root->value(QLatin1String("data")).toObject();
    CmsPage result;
    result.page = page;
    result.page_count = static_cast<int>(json_int(data.value(QLatin1String("numPages"))));
    for (const QJsonValue& value : data.value(QLatin1String("result")).toArray()) {
        const QJsonObject item = value.toObject();
        const QString bvid = item.value(QLatin1String("bvid")).toString();
        // 只要普通视频：搜索结果里偶尔混着课堂（付费课程）这类，没有 BV 号，播不了
        if (item.value(QLatin1String("type")).toString() != QLatin1String("video") || !is_bvid(bvid.toStdString())) {
            continue;
        }
        CmsVideo video = new_video(source, bvid, item.value(QLatin1String("title")).toString(),
                                   item.value(QLatin1String("pic")).toString());
        fill_common(video, item.value(QLatin1String("author")).toString(), json_int(item.value(QLatin1String("pubdate"))),
                    item.contains(QLatin1String("play")) ? json_int(item.value(QLatin1String("play"))) : -1,
                    parse_bili_duration(item.value(QLatin1String("duration")).toString().toStdString()).value_or(0));
        video.content = qstr(strip_html(item.value(QLatin1String("description")).toString().toStdString()));
        result.videos << video;
    }
    return result;
}

std::expected<CmsPage, QString> parse_popular(const QByteArray& body, const VideoSource& source, int page) {
    const auto root = api_root(body);
    if (!root) {
        return std::unexpected(root.error());
    }
    const QJsonObject data = root->value(QLatin1String("data")).toObject();
    CmsPage result;
    result.page = page;
    // 热门不说一共几页，只说还有没有下一页
    result.page_count = data.value(QLatin1String("no_more")).toBool() ? page : page + 1;
    for (const QJsonValue& value : data.value(QLatin1String("list")).toArray()) {
        const QJsonObject item = value.toObject();
        const QString bvid = item.value(QLatin1String("bvid")).toString();
        if (!is_bvid(bvid.toStdString())) {
            continue;
        }
        CmsVideo video = new_video(source, bvid, item.value(QLatin1String("title")).toString(),
                                   item.value(QLatin1String("pic")).toString());
        const QJsonObject stat = item.value(QLatin1String("stat")).toObject();
        fill_common(video, item.value(QLatin1String("owner")).toObject().value(QLatin1String("name")).toString(),
                    json_int(item.value(QLatin1String("pubdate"))),
                    stat.contains(QLatin1String("view")) ? json_int(stat.value(QLatin1String("view"))) : -1,
                    static_cast<int>(json_int(item.value(QLatin1String("duration")))));
        video.content = item.value(QLatin1String("desc")).toString().trimmed();
        result.videos << video;
    }
    return result;
}

std::expected<CmsVideo, QString> parse_view(const QByteArray& body, const VideoSource& source) {
    const auto root = api_root(body);
    if (!root) {
        return std::unexpected(root.error());
    }
    const QJsonObject data = root->value(QLatin1String("data")).toObject();
    const QString bvid = data.value(QLatin1String("bvid")).toString();
    if (!is_bvid(bvid.toStdString())) {
        return std::unexpected(QStringLiteral("B 站返回的视频详情不完整"));
    }
    CmsVideo video = new_video(source, bvid, data.value(QLatin1String("title")).toString(),
                               data.value(QLatin1String("pic")).toString());
    const QJsonObject stat = data.value(QLatin1String("stat")).toObject();
    fill_common(video, data.value(QLatin1String("owner")).toObject().value(QLatin1String("name")).toString(),
                json_int(data.value(QLatin1String("pubdate"))),
                stat.contains(QLatin1String("view")) ? json_int(stat.value(QLatin1String("view"))) : -1,
                static_cast<int>(json_int(data.value(QLatin1String("duration")))));
    video.content = data.value(QLatin1String("desc")).toString().trimmed();

    // 第一条线路：这个视频自己的分 P（只有一 P 的叫「正片」，和电影一样只显示片名）。点开的就是它，所以放第一条
    const QJsonArray pages = data.value(QLatin1String("pages")).toArray();
    CmsLine own{pages.size() > 1 ? "分P" : "本视频", {}};
    for (const QJsonValue& value : pages) {
        const QJsonObject page = value.toObject();
        const long long cid = json_int(page.value(QLatin1String("cid")));
        if (cid <= 0) {
            continue;
        }
        QString name = page.value(QLatin1String("part")).toString().trimmed();
        if (pages.size() == 1) {
            name = QStringLiteral("正片");
        } else if (name.isEmpty()) {
            name = QStringLiteral("P%1").arg(json_int(page.value(QLatin1String("page"))));
        }
        own.episodes.push_back({name.toStdString(), bili_episode_url({bvid.toStdString(), cid})});
    }
    if (!own.episodes.empty()) {
        video.lines.push_back(std::move(own));
    }
    // 在合集里的：再加一条「合集」，列着合集里的每个视频（每个视频取它的第一 P），能接着往下看
    const QJsonObject season = data.value(QLatin1String("ugc_season")).toObject();
    CmsLine collection{"合集", {}};
    for (const QJsonValue& section : season.value(QLatin1String("sections")).toArray()) {
        for (const QJsonValue& value : section.toObject().value(QLatin1String("episodes")).toArray()) {
            const QJsonObject episode = value.toObject();
            const std::string episode_bvid = episode.value(QLatin1String("bvid")).toString().toStdString();
            const long long cid = json_int(episode.value(QLatin1String("cid")));
            if (!is_bvid(episode_bvid) || cid <= 0) {
                continue;
            }
            const QString title = episode.value(QLatin1String("title")).toString().trimmed();
            collection.episodes.push_back({title.isEmpty() ? episode_bvid : title.toStdString(),
                                           bili_episode_url({episode_bvid, cid})});
        }
    }
    if (collection.episodes.size() > 1) {
        video.lines.push_back(std::move(collection));
    }
    if (video.lines.empty()) {
        return std::unexpected(QStringLiteral("这个视频没有能播放的分 P"));
    }
    return video;
}

std::expected<QString, QString> parse_play(const QByteArray& body) {
    const auto root = api_root(body);
    if (!root) {
        return std::unexpected(root.error());
    }
    const QJsonObject data = root->value(QLatin1String("data")).toObject();
    const QJsonArray durl = data.value(QLatin1String("durl")).toArray();
    const QString url = durl.isEmpty() ? QString() : durl.first().toObject().value(QLatin1String("url")).toString();
    if (!url.startsWith(QLatin1String("http"))) {
        return std::unexpected(QStringLiteral("B 站没给这个视频的播放地址（可能要登录才能看）"));
    }
    // 画质编号：16 是 360P、32 是 480P、64 是 720P、80 是 1080P。不登录一般给 720P，老视频只有 360P
    log_info("B 站给的画质编号 {}（时长 {} 秒）", json_int(data.value(QLatin1String("quality"))),
             json_int(data.value(QLatin1String("timelength"))) / 1000);
    return url;
}

std::expected<QList<CmsCategory>, QString> parse_classes(const QByteArray& body) {
    QJsonParseError error{};
    const QJsonDocument document = QJsonDocument::fromJson(body, &error);
    if (error.error != QJsonParseError::NoError || !document.isObject()) {
        return std::unexpected(QStringLiteral("分类清单的内容读不懂"));
    }
    QList<CmsCategory> categories;
    for (const QJsonValue& value : document.object().value(QLatin1String("class")).toArray()) {
        const QJsonObject item = value.toObject();
        const QString id = item.value(QLatin1String("type_id")).toString().trimmed();
        const QString name = item.value(QLatin1String("type_name")).toString().trimmed();
        if (id.isEmpty() || name.isEmpty() || is_bili_login_category(id.toStdString(), name.toStdString())) {
            continue;
        }
        categories << CmsCategory{id, {}, name};  // 只有一层：都是大类
    }
    if (categories.isEmpty()) {
        return std::unexpected(QStringLiteral("分类清单是空的"));
    }
    return categories;
}

QList<CmsCategory> default_categories() {
    QList<CmsCategory> categories;
    for (const BiliCategory& category : bili_default_categories()) {
        categories << CmsCategory{qstr(category.id), {}, qstr(category.name)};
    }
    return categories;
}

namespace {

struct BlockingReply {
    int status = 0;    // HTTP 状态；没收到回应为 0
    QByteArray body;
    QString error;     // 没收到回应时的原因
};

// 在调用线程里同步发一个 GET：临时跑一个事件循环等它回来，canceled 为真时中止（每 100 毫秒看一次）
BlockingReply blocking_get(QNetworkAccessManager& network, const QNetworkRequest& request,
                           const std::function<bool()>& canceled) {
    QEventLoop loop;
    QNetworkReply* reply = network.get(request);
    QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    QTimer poll;
    QObject::connect(&poll, &QTimer::timeout, &loop, [&] {
        if (canceled && canceled()) {
            reply->abort();
        }
    });
    poll.start(100);
    if (!reply->isFinished()) {
        loop.exec();
    }
    BlockingReply result;
    result.status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    result.body = reply->readAll();
    if (result.status == 0) {
        result.error = network_error_text(*reply);
    }
    delete reply;
    return result;
}

}  // namespace

std::string resolve_play_url(const std::string& episode_url, const std::function<bool()>& canceled) {
    const auto ref = parse_bili_episode_url(episode_url);
    if (!ref) {
        throw std::runtime_error("B 站视频的地址不对");
    }
    const auto check_canceled = [&canceled] {
        if (canceled && canceled()) {
            throw std::runtime_error("已取消");
        }
    };
    // 建在调用线程里：请求、回调都在这个线程。和视频源窗口一样先直连（B 站国内直连就通），连不上再走系统代理
    QNetworkAccessManager network;
    network.setProxy(QNetworkProxy::NoProxy);
    QByteArray cookie = visitor_cookie();
    if (cookie.isEmpty()) {
        const BlockingReply spi = blocking_get(network, api_request(QUrl(qstr(std::string(kBiliSpiUrl))), {}), canceled);
        if (spi.status == 200) {
            cookie = parse_visitor_cookie(spi.body);
            set_visitor_cookie(cookie);
        }
    }
    check_canceled();
    const QNetworkRequest request = api_request(QUrl(qstr(bili_play_url(*ref))), cookie);
    BlockingReply reply = blocking_get(network, request, canceled);
    if (reply.status == 0 && !(canceled && canceled())) {
        network.setProxy(QNetworkProxy::DefaultProxy);
        reply = blocking_get(network, request, canceled);
    }
    check_canceled();
    if (reply.status == 0) {
        throw std::runtime_error(QStringLiteral("连不上 B 站：%1").arg(reply.error).toStdString());
    }
    if (reply.status != 200) {
        if (reply.status == 412) {
            set_visitor_cookie({});  // 被拦了：下次换个新的访客标识
        }
        throw std::runtime_error(http_error_text(reply.status).toStdString());
    }
    const auto url = parse_play(reply.body);
    if (!url) {
        throw std::runtime_error(url.error().toStdString());
    }
    return url->toStdString();
}

}  // namespace bili

// ============================================================================
// CmsClient 里 B 站视频源的那部分（视频源窗口的请求，异步，结果回到界面线程）
// ============================================================================

void CmsClient::bili_get(const QString& url, QObject* context, std::function<void(QNetworkReply*)> done, bool cookie_tried) {
    const QByteArray cookie = bili::visitor_cookie();
    if (cookie.isEmpty() && !cookie_tried) {
        // 先领一个访客标识（网页第一次打开也是这样）；领不到也照样请求，只是连着搜几次可能被拒
        get(bili::api_request(QUrl(QString::fromStdString(std::string(kBiliSpiUrl))), {}), context,
            [this, url, context, done = std::move(done)](QNetworkReply* reply) mutable {
                if (reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() == 200) {
                    bili::set_visitor_cookie(bili::parse_visitor_cookie(reply->readAll()));
                }
                bili_get(url, context, std::move(done), true);
            });
        return;
    }
    get(bili::api_request(QUrl(url), cookie), context, [done = std::move(done)](QNetworkReply* reply) {
        if (reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() == 412) {
            bili::set_visitor_cookie({});  // 被拦了：下次换个新的访客标识
        }
        done(reply);
    });
}

void CmsClient::bili_page(const VideoSource& source, const QString& url, int page, bool popular, QObject* context,
                          PageCallback callback) {
    bili_get(url, context, [source, page, popular, callback = std::move(callback)](QNetworkReply* reply) {
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (status == 0) {
            callback(std::unexpected(network_error_text(*reply)));
            return;
        }
        if (status != 200) {
            callback(std::unexpected(bili::http_error_text(status)));
            return;
        }
        const QByteArray body = reply->readAll();
        callback(popular ? bili::parse_popular(body, source, page) : bili::parse_search(body, source, page));
    });
}

void CmsClient::bili_latest(const VideoSource& source, int page, QObject* context, PageCallback callback) {
    if (bili_class_list_url(source.url.toStdString()).empty()) {
        // 内置分类的：首页第一排是 B 站热门
        bili_page(source, QString::fromStdString(bili_popular_url(page)), page, true, context, std::move(callback));
        return;
    }
    // 从 TVBox 导入的（演唱会、少儿、小学课堂……）：热门和它不沾边，第一排放它第一个分类里播放最多的
    // （按最新发布排试过：多是刚传的伴奏、片段，播放量个位数，没什么可看的）
    categories(source, context,
               [this, source, page, context, callback = std::move(callback)](
                   const std::expected<QList<CmsCategory>, QString>& result) mutable {
                   if (!result || result->isEmpty()) {
                       bili_page(source, QString::fromStdString(bili_popular_url(page)), page, true, context,
                                 std::move(callback));
                       return;
                   }
                   bili_page(source,
                             QString::fromStdString(bili_search_url(result->first().id.toStdString(), page, "click")),
                             page, false, context, std::move(callback));
               });
}

void CmsClient::bili_categories(const VideoSource& source, QObject* context, CategoriesCallback callback) {
    const QString list_url = QString::fromStdString(bili_class_list_url(source.url.toStdString()));
    if (list_url.isEmpty()) {
        QMetaObject::invokeMethod(context, [callback = std::move(callback)] { callback(bili::default_categories()); },
                                  Qt::QueuedConnection);
        return;
    }
    fetch_text(QUrl(list_url), {}, context, [this, url = source.url, callback = std::move(callback)](
                                               const std::expected<QByteArray, QString>& body) {
        std::expected<QList<CmsCategory>, QString> parsed = std::unexpected(body ? QString() : body.error());
        if (body) {
            parsed = bili::parse_classes(*body);
        }
        if (!parsed) {
            // 分类清单取不到了（放清单的网盘地址失效之类）：退回内置分类，不至于什么都看不了
            log_warn("B 站视频源的分类清单取不到（{}），改用内置分类", parsed.error().toStdString());
            callback(bili::default_categories());
            return;
        }
        categories_.insert(url, *parsed);
        callback(*parsed);
    });
}

void CmsClient::bili_detail(const VideoSource& source, const QString& video_id, QObject* context, VideoCallback callback) {
    bili_get(QString::fromStdString(bili_view_url(video_id.toStdString())), context,
             [source, callback = std::move(callback)](QNetworkReply* reply) {
                 const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
                 if (status == 0) {
                     callback(std::unexpected(network_error_text(*reply)));
                     return;
                 }
                 if (status != 200) {
                     callback(std::unexpected(bili::http_error_text(status)));
                     return;
                 }
                 callback(bili::parse_view(reply->readAll(), source));
             });
}

}  // namespace mp::ui
