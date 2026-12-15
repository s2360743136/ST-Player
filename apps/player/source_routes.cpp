#include "source_routes.h"

#include <QDateTime>
#include <QNetworkProxyFactory>
#include <QSettings>
#include <QStringList>
#include <QTcpSocket>
#include <QUrl>
#include <QVariantMap>

namespace mp::ui {

namespace {

const QString kProxiedHostsKey = QStringLiteral("videoSources/proxiedHosts");  // 要走代理的域名 → 时间
const QString kFallbackProxyKey = QStringLiteral("videoSources/fallbackProxy");
constexpr qint64 kRememberSeconds = 7 * 24 * 3600;  // 走代理的记 7 天：过了再先试直连
constexpr int kPortCheckMs = 150;                   // 看本机端口开没开：本机连接要么马上通，要么就是没开
// 自动找代理时试的本机端口：Clash Verge、Clash、v2rayN 的默认 HTTP（混合）端口
constexpr quint16 kCommonProxyPorts[] = {7897, 7890, 10809};

// "主机:端口"、"http://主机:端口" → HTTP 代理；"socks5://主机:端口" → SOCKS5 代理（v2rayN 的 socks 端口、ssh -D）。
// 写法不对为空
std::optional<QNetworkProxy> parse_proxy(const QString& text) {
    QString value = text.trimmed();
    QNetworkProxy::ProxyType type = QNetworkProxy::HttpProxy;
    if (value.contains(QLatin1String("://"))) {
        if (value.startsWith(QLatin1String("socks"), Qt::CaseInsensitive)) {
            type = QNetworkProxy::Socks5Proxy;
        }
        value = value.section(QLatin1String("://"), 1);
    }
    const int colon = value.lastIndexOf(QLatin1Char(':'));
    bool ok = false;
    const int port = colon > 0 ? value.mid(colon + 1).toInt(&ok) : 0;
    if (!ok || port <= 0 || port > 65535) {
        return std::nullopt;
    }
    return QNetworkProxy(type, value.left(colon), static_cast<quint16>(port));
}

bool port_open(const QString& host, quint16 port) {
    QTcpSocket socket;
    socket.connectToHost(host, port);
    const bool open = socket.waitForConnected(kPortCheckMs);
    socket.abort();
    return open;
}

}  // namespace

SourceRoutes& SourceRoutes::instance() {
    static SourceRoutes routes;
    return routes;
}

void SourceRoutes::load() {
    if (loaded_) {
        return;
    }
    loaded_ = true;
    const QVariantMap stored = QSettings().value(kProxiedHostsKey).toMap();
    for (auto it = stored.cbegin(); it != stored.cend(); ++it) {
        proxied_.insert(it.key(), it.value().toLongLong());
    }
}

void SourceRoutes::save() const {
    QVariantMap stored;
    for (auto it = proxied_.cbegin(); it != proxied_.cend(); ++it) {
        stored.insert(it.key(), it.value());
    }
    QSettings().setValue(kProxiedHostsKey, stored);
}

bool SourceRoutes::via_proxy(const QString& host) {
    load();
    const auto it = proxied_.constFind(host);
    if (it == proxied_.cend() || QDateTime::currentSecsSinceEpoch() - *it > kRememberSeconds) {
        return false;  // 没记过、或者记得太久了：先试直连
    }
    return proxy().has_value();
}

void SourceRoutes::succeeded(const QString& host, bool via_proxy) {
    load();
    if (via_proxy) {
        proxied_.insert(host, QDateTime::currentSecsSinceEpoch());
        save();
    } else if (proxied_.remove(host)) {
        save();  // 直连又通了：以后直连
    }
}

bool SourceRoutes::switch_after_failure(const QString& host, bool via_proxy) {
    load();
    if (via_proxy) {
        // 走代理也不通：代理可能关了，改回直连再试一次，下次重新找代理
        proxied_.remove(host);
        save();
        reset_proxy();
        return true;
    }
    if (!proxy()) {
        return false;  // 没有代理可换
    }
    proxied_.insert(host, QDateTime::currentSecsSinceEpoch());  // 先记上：同一个域名后面的请求直接走代理
    save();
    return true;
}

std::optional<QNetworkProxy> SourceRoutes::proxy() {
    if (proxy_checked_) {
        return proxy_;
    }
    proxy_checked_ = true;
    proxy_.reset();
    const QString setting = fallback_proxy_setting().trimmed();
    if (setting.compare(QLatin1String("off"), Qt::CaseInsensitive) == 0) {
        return proxy_;  // 用户关掉了：只直连
    }
    if (!setting.isEmpty()) {
        proxy_ = parse_proxy(setting);  // 用户指定的，照用（不检查端口：开着代理软件时它自然是通的）
        return proxy_;
    }
    // 系统代理开着就用它
    for (const QNetworkProxy& system :
         QNetworkProxyFactory::systemProxyForQuery(QNetworkProxyQuery(QUrl(QStringLiteral("https://www.example.com"))))) {
        if (system.type() != QNetworkProxy::NoProxy && system.type() != QNetworkProxy::DefaultProxy) {
            proxy_ = system;
            return proxy_;
        }
    }
    QList<QNetworkProxy> candidates;
#if defined(Q_OS_WIN)
    // 系统代理关着（开着 TUN 时就是这样），但 Windows 里还记着代理地址：如 "127.0.0.1:7897"，或 "http=…;https=…"
    const QString server = QSettings(QStringLiteral("HKEY_CURRENT_USER\\Software\\Microsoft\\Windows\\CurrentVersion\\Internet Settings"),
                                     QSettings::NativeFormat)
                               .value(QStringLiteral("ProxyServer"))
                               .toString();
    for (QString part : server.split(QLatin1Char(';'), Qt::SkipEmptyParts)) {
        if (part.contains(QLatin1Char('='))) {
            part = part.section(QLatin1Char('='), 1);
        }
        if (const std::optional<QNetworkProxy> parsed = parse_proxy(part)) {
            candidates << *parsed;
        }
    }
#endif
    for (const quint16 port : kCommonProxyPorts) {
        candidates << QNetworkProxy(QNetworkProxy::HttpProxy, QStringLiteral("127.0.0.1"), port);
    }
    for (const QNetworkProxy& candidate : candidates) {
        if (port_open(candidate.hostName(), candidate.port())) {
            proxy_ = candidate;
            break;
        }
    }
    return proxy_;
}

void SourceRoutes::forget(const QString& host) {
    load();
    if (proxied_.remove(host)) {
        save();
    }
}

void SourceRoutes::reset_proxy() {
    proxy_checked_ = false;
    proxy_.reset();
}

QString fallback_proxy_setting() { return QSettings().value(kFallbackProxyKey).toString(); }

void save_fallback_proxy_setting(const QString& value) {
    QSettings().setValue(kFallbackProxyKey, value.trimmed());
    SourceRoutes::instance().reset_proxy();
}

QString describe_fallback_proxy() {
    if (fallback_proxy_setting().trimmed().compare(QLatin1String("off"), Qt::CaseInsensitive) == 0) {
        return QStringLiteral("不用代理");
    }
    const std::optional<QNetworkProxy> proxy = SourceRoutes::instance().proxy();
    return proxy ? QStringLiteral("%1:%2").arg(proxy->hostName()).arg(proxy->port()) : QStringLiteral("没找到");
}

}  // namespace mp::ui
