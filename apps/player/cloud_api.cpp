#include "cloud_api.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QMessageAuthenticationCode>
#include <QNetworkProxyFactory>
#include <QNetworkReply>
#include <QSslSocket>
#include <QTimeZone>

namespace mp::ui {

namespace {

QByteArray sha256_hex(const QByteArray& data) { return QCryptographicHash::hash(data, QCryptographicHash::Sha256).toHex(); }

QByteArray hmac_sha256(const QByteArray& key, const QByteArray& message) {
    return QMessageAuthenticationCode::hash(message, key, QCryptographicHash::Sha256);
}

}  // namespace

HttpRequest tencent_request(const TencentApi& api, const QString& region, const QByteArray& body,
                            const QString& secret_id, const QString& secret_key, qint64 timestamp) {
    // 只签 content-type 和 host 两个头；Host 头由 Qt 按地址自动加上（就是 api.host）
    static constexpr char kContentType[] = "application/json; charset=utf-8";
    // 签名里的日期是 UTC 日期，和时间戳必须对得上，否则报签名过期
    const QByteArray date =
        QDateTime::fromSecsSinceEpoch(timestamp, QTimeZone::utc()).toString(QStringLiteral("yyyy-MM-dd")).toLatin1();
    const QByteArray stamp = QByteArray::number(timestamp);
    const QByteArray canonical = QByteArray("POST\n/\n\ncontent-type:") + kContentType + "\nhost:" + api.host +
                                 "\n\ncontent-type;host\n" + sha256_hex(body);
    const QByteArray scope = date + '/' + api.service + "/tc3_request";
    const QByteArray string_to_sign = "TC3-HMAC-SHA256\n" + stamp + '\n' + scope + '\n' + sha256_hex(canonical);
    const QByteArray secret_date = hmac_sha256("TC3" + secret_key.trimmed().toUtf8(), date);
    const QByteArray secret_service = hmac_sha256(secret_date, api.service);
    const QByteArray secret_signing = hmac_sha256(secret_service, "tc3_request");
    const QByteArray signature = hmac_sha256(secret_signing, string_to_sign).toHex();

    HttpRequest request;
    request.url = QUrl(QStringLiteral("https://%1/").arg(QLatin1String(api.host)));
    request.body = body;
    request.headers = {
        {"Authorization", "TC3-HMAC-SHA256 Credential=" + secret_id.trimmed().toUtf8() + '/' + scope +
                              ", SignedHeaders=content-type;host, Signature=" + signature},
        {"Content-Type", kContentType},
        {"X-TC-Action", api.action},
        {"X-TC-Timestamp", stamp},
        {"X-TC-Version", api.version},
        {"X-TC-Region", (region.trimmed().isEmpty() ? QStringLiteral("ap-guangzhou") : region.trimmed()).toUtf8()},
        {"X-TC-Language", "zh-CN"},  // 出错时返回中文说明
    };
    return request;
}

QString tencent_error_text(const QString& code, const QString& message, const TencentProduct& product) {
    const QString name = QString::fromUtf8(product.name);
    QString hint;
    if (code == QLatin1String("AuthFailure.SecretIdNotFound")) {
        hint = QStringLiteral("SecretId 不存在：检查是不是填错了、密钥有没有被删除");
    } else if (code == QLatin1String("AuthFailure.SignatureFailure")) {
        hint = QStringLiteral("SecretKey 不对（签名校验没通过）");
    } else if (code == QLatin1String("AuthFailure.SignatureExpire")) {
        hint = QStringLiteral("电脑的时间不准（和标准时间差了 5 分钟以上），校准系统时间后再试");
    } else if (code == QLatin1String("FailedOperation.UserNotRegistered") ||
               code == QLatin1String("FailedOperation.UnOpenError") ||
               code == QLatin1String("UnauthorizedOperation.ActionNotFound")) {
        hint = QStringLiteral("还没开通%1：在腾讯云控制台搜索「%1」，点开通（%2）").arg(name, QString::fromUtf8(product.free_hint));
    } else if (code.startsWith(QLatin1String("AuthFailure.Unauthorized")) ||
               code.startsWith(QLatin1String("UnauthorizedOperation"))) {
        hint = QStringLiteral("这个密钥没有调用%1的权限（子账号要授予 %2 策略）").arg(name, QString::fromLatin1(product.policy));
    } else if (code == QLatin1String("FailedOperation.NoFreeAmount") ||
               code == QLatin1String("ResourceUnavailable.ResourcePackageRunOut") ||
               code.startsWith(QLatin1String("ResourcesSoldOut"))) {
        hint = QStringLiteral("免费额度用完了");
    } else if (code == QLatin1String("FailedOperation.ServiceIsolate") ||
               code == QLatin1String("ResourceUnavailable.InArrears")) {
        hint = QStringLiteral("账号欠费，服务被暂停了");
    } else if (code.startsWith(QLatin1String("LimitExceeded")) || code == QLatin1String("RequestLimitExceeded")) {
        hint = QStringLiteral("请求太频繁，稍等一会儿再试");
    } else if (code.startsWith(QLatin1String("UnsupportedOperation"))) {
        hint = QStringLiteral("不支持这个请求（翻译时多半是语言方向不支持，换个目标语言试试）");
    }
    const QString detail = QStringLiteral("腾讯云：%1（%2）").arg(message, code);
    return hint.isEmpty() ? detail : hint + QLatin1Char('\n') + detail;
}

QUrl chat_completions_url(const QString& base) {
    QString endpoint = base.trimmed();
    while (endpoint.endsWith(QLatin1Char('/'))) {
        endpoint.chop(1);
    }
    if (!endpoint.endsWith(QLatin1String("/chat/completions"))) {
        endpoint += QStringLiteral("/chat/completions");
    }
    return QUrl::fromUserInput(endpoint);
}

QString clean_llm_output(QString content) {
    const qsizetype think_end = content.indexOf(QLatin1String("</think>"));
    if (think_end >= 0) {
        content = content.mid(think_end + 8);
    }
    content = content.trimmed();
    if (content.startsWith(QLatin1String("```"))) {
        const qsizetype first_line = content.indexOf(QLatin1Char('\n'));
        content = first_line >= 0 ? content.mid(first_line + 1) : QString();
        if (content.endsWith(QLatin1String("```"))) {
            content.chop(3);
        }
    }
    return content.trimmed();
}

QString llm_error_text(int http_status, const QString& message) {
    QString hint;
    switch (http_status) {
        case 401:
            hint = QStringLiteral("API Key 不对");
            break;
        case 402:
            hint = QStringLiteral("账户余额不足");
            break;
        case 404:
            hint = QStringLiteral("接口地址或模型名不对");
            break;
        case 429:
            hint = QStringLiteral("请求太频繁，或者额度用完了");
            break;
        default:
            break;
    }
    const QString detail = message.isEmpty() ? QStringLiteral("HTTP %1").arg(http_status) : message;
    return hint.isEmpty() ? QStringLiteral("大模型：%1").arg(detail) : QStringLiteral("%1\n大模型：%2").arg(hint, detail);
}

QString network_error_text(const QNetworkReply& reply) {
    switch (reply.error()) {
        case QNetworkReply::OperationCanceledError:
        case QNetworkReply::TimeoutError:
            return QStringLiteral("连接超时：网络不通，或者服务器一直没有响应");
        case QNetworkReply::HostNotFoundError:
            return QStringLiteral("找不到服务器：检查网络连接和代理设置");
        case QNetworkReply::ConnectionRefusedError:
            return QStringLiteral("服务器拒绝连接（用本地 Ollama 的话要先把它启动起来）");
        case QNetworkReply::SslHandshakeFailedError:
            return QStringLiteral("安全连接失败（TLS 握手出错），可能被代理或防火墙拦截了");
        case QNetworkReply::ProxyConnectionRefusedError:
        case QNetworkReply::ProxyNotFoundError:
        case QNetworkReply::ProxyTimeoutError:
            return QStringLiteral("连不上代理服务器：检查系统代理设置");
        default:
            return QStringLiteral("网络错误：%1").arg(reply.errorString());
    }
}

bool tls_ready(const QUrl& url) { return url.scheme() != QLatin1String("https") || QSslSocket::supportsSsl(); }

void use_system_proxy() {
    static const bool configured = [] {
        QNetworkProxyFactory::setUseSystemConfiguration(true);
        return true;
    }();
    Q_UNUSED(configured);
}

}  // namespace mp::ui
