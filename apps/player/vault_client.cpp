#include "vault_client.h"

#include <QElapsedTimer>
#include <QJsonDocument>
#include <QNetworkReply>
#include <QNetworkRequest>

#include <memory>
#include <utility>

#include "cloud_api.h"
#include "core/log.h"
#include "mediaplayer/version.h"
#include "build_config.h"

namespace mp::ui {

namespace {

// 服务器在国内机房、前面经 Cloudflare 转一道，正常一两秒就回；20 秒还没动静就当网络不通
constexpr int kTimeoutMs = 20000;
// 先试的直连地址 8 秒没动静就换主地址：直连不通多半是连都连不上（端口被封、证书过期），不用等满 20 秒
constexpr int kDirectTimeoutMs = 8000;
// 改走主地址以后，过这么久再从直连试起
constexpr qint64 kRetryDirectAfterMs = 10 * 60 * 1000;

// 这次运行里先试 vault_server_urls() 的第几个（上一次连上的那个），和它是什么时候定下来的。只在界面线程里用
int g_preferred = 0;
QElapsedTimer g_preferred_since;

// 去掉首尾空白和末尾的 /
QString trimmed_url(QString url) {
    url = url.trimmed();
    while (url.endsWith(QLatin1Char('/'))) {
        url.chop(1);
    }
    return url;
}

QString network_text(const QNetworkReply& reply) {
    if (reply.error() == QNetworkReply::ConnectionRefusedError) {
        return QStringLiteral("服务器拒绝连接，可能正在维护，请稍后再试");
    }
    return network_error_text(reply);
}

VaultResult parse_reply(QNetworkReply& reply) {
    const int status = reply.attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    if (status == 0) {
        return std::unexpected(VaultError{0, QStringLiteral("network"), network_text(reply)});
    }
    const QJsonDocument document = QJsonDocument::fromJson(reply.readAll());
    const QJsonObject object = document.object();
    if (status == 200 && document.isObject()) {
        return object;
    }
    if (object.contains(QLatin1String("error"))) {
        return std::unexpected(VaultError{status, object.value(QLatin1String("error")).toString(),
                                          object.value(QLatin1String("message")).toString()});
    }
    // 不是我们服务器的回应：Cloudflare 的 5xx 错误页、公司代理拦下来的网页之类
    return std::unexpected(VaultError{status, QStringLiteral("http"),
                                      QStringLiteral("服务器暂时连不上（HTTP %1），请稍后再试").arg(status)});
}

}  // namespace

QUrl vault_server_url() {
    QString url = trimmed_url(qEnvironmentVariable("ST_PLAYER_SERVER"));
    if (url.isEmpty()) {
        url = trimmed_url(QString::fromUtf8(kVaultServerUrl));  // 编译时指定的（CMake 的 MP_VAULT_SERVER_URL）
    }
    return QUrl(url);
}

QList<QUrl> vault_server_urls() {
    const QUrl primary = vault_server_url();
    if (primary.isEmpty()) {
        return {};  // 没配主地址：加密、账号功能整个用不了（直连地址只是条更快的路，不单独用）
    }
    // 直连地址：开发时可以用环境变量 ST_PLAYER_DIRECT_SERVER 换掉（比如填一个连不上的地址，看会不会退回主地址）；
    // 设了 ST_PLAYER_SERVER（连本机的测试服务）又没设它时不用直连，免得去碰线上的服务
    QString direct = trimmed_url(qEnvironmentVariable("ST_PLAYER_DIRECT_SERVER"));
    if (direct.isEmpty() && qEnvironmentVariableIsEmpty("ST_PLAYER_SERVER")) {
        direct = trimmed_url(QString::fromUtf8(kVaultDirectUrl));
    }
    QList<QUrl> urls;
    if (!direct.isEmpty() && QUrl(direct) != primary) {
        urls << QUrl(direct);
    }
    urls << primary;
    return urls;
}

void remember_vault_server(int index) {
    if (index != g_preferred) {
        g_preferred = index;
        g_preferred_since.start();
    }
}

int first_vault_server(qsizetype count) {
    if (g_preferred != 0 && g_preferred_since.isValid() && g_preferred_since.elapsed() > kRetryDirectAfterMs) {
        g_preferred = 0;  // 走主地址有一阵了：再试试直连
    }
    return g_preferred >= 0 && g_preferred < count ? g_preferred : 0;
}

VaultClient::VaultClient(QObject* parent) : QObject(parent) {
    use_system_proxy();  // 和浏览器一样走系统代理：公司网络、开着代理软件时也能连上
}

VaultClient::~VaultClient() {
    // 退出程序时还有请求没回来：先断开回调再中止，免得回调在析构途中被调用、用到已经没了的对象
    for (QNetworkReply* reply : network_.findChildren<QNetworkReply*>()) {
        reply->disconnect();
        reply->abort();
    }
}

void VaultClient::call(const QByteArray& method, const QString& path, const QJsonObject& body, QObject* context,
                       VaultCallback callback) {
    const QList<QUrl> bases = vault_server_urls();
    if (bases.isEmpty()) {
        // 自己编译时把 MP_VAULT_SERVER_URL 留空了：加密功能用不了，说清楚原因（结果照样异步回来）
        QMetaObject::invokeMethod(
            context,
            [callback = std::move(callback)] {
                callback(std::unexpected(VaultError{0, QStringLiteral("no_server"),
                                                    QStringLiteral("这个版本的 ST-Player 没有配置钥匙服务器，加密功能用不了。"
                                                                   "自己编译的话，配置时用 MP_VAULT_SERVER_URL 指定（见 server/README.md）")}));
            },
            Qt::QueuedConnection);
        return;
    }
    if (!tls_ready(bases.back())) {
        // 结果统一异步回来：调用方不用担心回调在 call() 返回之前就执行
        QMetaObject::invokeMethod(
            context,
            [callback = std::move(callback)] {
                callback(std::unexpected(VaultError{0, QStringLiteral("tls"),
                                                    QStringLiteral("程序目录里缺少 TLS 插件（tls 文件夹），连不上服务器。"
                                                                   "请重新安装 ST-Player")}));
            },
            Qt::QueuedConnection);
        return;
    }

    send(method, path, body, context, std::move(callback), bases, first_vault_server(bases.size()), 1);
}

void VaultClient::send(const QByteArray& method, const QString& path, const QJsonObject& body, QObject* context,
                       VaultCallback callback, const QList<QUrl>& bases, int index, int attempt) {
    QUrl url = bases[index];
    url.setPath(url.path() + QStringLiteral("/api/v1") + path);
    QNetworkRequest request(url);
    request.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    request.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("ST-Player/%1").arg(QLatin1String(kVersion)));
    if (!token_.isEmpty()) {
        request.setRawHeader("Authorization", "Bearer " + token_.toUtf8());
    }
    // 不走 HTTP/2：Qt 的 HTTP/2 碰上 401（没登录、令牌过期，正常的回应）时会把同一个请求结束两次，
    // 回调被叫两次、调试版还会在 Qt 里断言失败（同一个连接上第三个 401 必出）。这些请求不多，HTTP/1.1 一样复用连接
    request.setAttribute(QNetworkRequest::Http2AllowedAttribute, false);
    const bool last = attempt >= bases.size();  // 地址都试过一遍了：这次就是最后一次
    request.setTransferTimeout(last ? kTimeoutMs : kDirectTimeoutMs);
    const bool has_body = method != "GET" && method != "DELETE";
    QNetworkReply* reply =
        network_.sendCustomRequest(request, method, has_body ? QJsonDocument(body).toJson(QJsonDocument::Compact) : QByteArray());
    // 回调挂在 context 上：它先没了，回调就不会被调用；回应对象则无论如何都要释放。
    // 本对象析构时会先断开还没回来的请求，所以这里用 this 不会用到已经没了的对象。
    // 万一 finished 来了两次（上面关了 HTTP/2 就不会了），只处理第一次：handled 记着处理过没有
    connect(reply, &QNetworkReply::finished, reply, &QObject::deleteLater, Qt::SingleShotConnection);
    auto handled = std::make_shared<bool>(false);
    connect(reply, &QNetworkReply::finished, context,
            [this, reply, method, path, body, context, callback = std::move(callback), bases, index, attempt, last,
             handled]() mutable {
                if (*handled) {
                    return;
                }
                *handled = true;
                const VaultResult result = parse_reply(*reply);
                // 没收到钥匙服务器自己的回应（网络不通、超时、证书不对，或者回来的是别人的网页）：换下一个地址再试。
                // 请求可能已经到了服务器只是回应丢了：登录、同步重发一次没有坏处（同步按版本号写，重复的会被认出来）
                const bool unreachable =
                    !result && (result.error().status == 0 || result.error().code == QLatin1String("http"));
                if (unreachable && !last) {
                    const int next = (index + 1) % static_cast<int>(bases.size());
                    log_info("钥匙服务器 {} 连不上（{}），改走 {}", bases[index].host().toStdString(),
                             result.error().message.toStdString(), bases[next].host().toStdString());
                    send(method, path, body, context, std::move(callback), bases, next, attempt + 1);
                    return;
                }
                if (!unreachable) {
                    remember_vault_server(index);
                }
                callback(result);
            },
            Qt::SingleShotConnection);
}

}  // namespace mp::ui
