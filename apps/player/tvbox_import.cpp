#include "tvbox_import.h"

#include <QDialog>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QRegularExpression>
#include <QSettings>
#include <QVBoxLayout>

#include "core/bilibili.h"
#include "core/tvbox_config.h"
#include "vault_ui.h"

namespace mp::ui {

namespace {

const QString kLastUrlKey = QStringLiteral("tvboxImport/lastUrl");  // 上次导入的配置地址（再导一次时不用重新贴）
// 取配置用的 User-Agent：不少配置站看到 TVBox 用的 okhttp 才给配置，别的（浏览器、不认识的）给网页
const QByteArray kConfigUserAgent = "okhttp/3.15";

bool is_http(const QUrl& url) {
    return url.isValid() && !url.host().isEmpty() &&
           (url.scheme() == QLatin1String("http") || url.scheme() == QLatin1String("https"));
}

// 配置里的地址：绝对地址原样；./ ../ / 开头的按配置自己的地址补全；别的（csp_xxx 这种类名）不是地址，返回空
QUrl resolve(const QUrl& base, const QString& text) {
    const QString trimmed = text.trimmed();
    if (trimmed.startsWith(QLatin1String("./")) || trimmed.startsWith(QLatin1String("../")) ||
        trimmed.startsWith(QLatin1Char('/'))) {
        return base.resolved(QUrl(trimmed));
    }
    const QUrl url(trimmed);
    return is_http(url) ? url : QUrl();
}

// 各家配置的数字字段有的写成字符串（"type": "1"）
int json_int(const QJsonValue& value, int fallback) {
    if (value.isDouble()) {
        return value.toInt();
    }
    bool ok = false;
    const int number = value.toString().toInt(&ok);
    return ok ? number : fallback;
}

// 老写法的直播：proxy://do=live&type=txt&ext=<base64 的列表地址，或者直接是地址>
QUrl live_from_proxy(const QString& text, const QUrl& base) {
    const qsizetype at = text.indexOf(QLatin1String("ext="));
    if (!text.startsWith(QLatin1String("proxy://")) || at < 0) {
        return {};
    }
    QString ext = text.mid(at + 4);
    ext = ext.left(ext.indexOf(QLatin1Char('&')) >= 0 ? ext.indexOf(QLatin1Char('&')) : ext.size());
    ext = QUrl::fromPercentEncoding(ext.toUtf8());
    if (const QUrl direct = resolve(base, ext); is_http(direct)) {
        return direct;
    }
    const QByteArray decoded = QByteArray::fromBase64(ext.toLatin1(), QByteArray::Base64Encoding);
    const QByteArray decoded_url = decoded.isEmpty() ? QByteArray::fromBase64(ext.toLatin1(), QByteArray::Base64UrlEncoding) : decoded;
    return resolve(base, QString::fromUtf8(decoded_url));
}

QString name_or_host(const QString& name, const QUrl& url) {
    const QString trimmed = name.trimmed();
    return trimmed.isEmpty() ? url.host() : trimmed;
}

}  // namespace

std::expected<TvboxImport, QString> parse_tvbox_config(const QByteArray& raw, const QUrl& base) {
    const std::expected<std::string, std::string> text = unwrap_tvbox_config(std::string_view(raw.constData(), raw.size()));
    if (!text) {
        return std::unexpected(QString::fromStdString(text.error()));
    }
    QJsonParseError error{};
    const QJsonDocument document = QJsonDocument::fromJson(QByteArray::fromStdString(*text), &error);
    if (error.error != QJsonParseError::NoError || !document.isObject()) {
        return std::unexpected(QStringLiteral("配置的内容有错，读不懂（%1）").arg(error.errorString()));
    }
    const QJsonObject config = document.object();
    TvboxImport result;

    // 多仓：{"urls": [{"name", "url"}]} 或 {"storeHouse": [{"sourceName", "sourceUrl"}]}
    for (const char* key : {"urls", "storeHouse"}) {
        for (const QJsonValue& value : config.value(QLatin1String(key)).toArray()) {
            const QJsonObject item = value.toObject();
            const QString url = item.value(QLatin1String("url")).toString(item.value(QLatin1String("sourceUrl")).toString());
            const QString name = item.value(QLatin1String("name")).toString(item.value(QLatin1String("sourceName")).toString());
            if (!url.trimmed().isEmpty()) {
                result.depots << QStringLiteral("%1  %2").arg(name.trimmed(), url.trimmed());
            }
        }
    }

    // 站点：type 0（XML）、1（JSON）是苹果CMS 的采集接口，直接能用；type 3 是爬虫插件，用不了
    static const QRegularExpression kXmlPath(QStringLiteral("/at/xml/?"), QRegularExpression::CaseInsensitiveOption);
    for (const QJsonValue& value : config.value(QLatin1String("sites")).toArray()) {
        const QJsonObject site = value.toObject();
        const int type = json_int(site.value(QLatin1String("type")), -1);
        const QString api_text = site.value(QLatin1String("api")).toString().trimmed();
        if (type == 3 && api_text.startsWith(QLatin1String("csp_Bili"), Qt::CaseInsensitive)) {
            // B 站的爬虫插件（csp_Bili、csp_BiliGuard……）：ST-Player 自己会请求 B 站的公开接口，认成 B 站视频源。
            // ext 里是这个站点的分类清单地址（{"json": "https://…/xx.txt"}，也有直接写地址、写成 JSON 文字的），带过来
            QString list;
            const QJsonValue ext = site.value(QLatin1String("ext"));
            QJsonObject ext_object = ext.toObject();
            if (ext.isString()) {
                const QString ext_text = ext.toString().trimmed();
                if (ext_text.startsWith(QLatin1Char('{'))) {
                    ext_object = QJsonDocument::fromJson(ext_text.toUtf8()).object();
                } else {
                    list = ext_text;
                }
            }
            if (list.isEmpty()) {
                list = ext_object.value(QLatin1String("json")).toString();
            }
            const QUrl list_url = resolve(base, list);
            const QString url = QString::fromUtf8(kBiliSourcePrefix.data(), static_cast<qsizetype>(kBiliSourcePrefix.size())) +
                                (is_http(list_url) ? list_url.toString() : QString());
            const QString name = site.value(QLatin1String("name")).toString().trimmed();
            result.sources << VideoSource{new_source_id(), name.isEmpty() ? QStringLiteral("B 站") : name, url, true};
            ++result.bili_sites;
            continue;
        }
        QUrl api = resolve(base, api_text);
        if ((type != 0 && type != 1) || !is_http(api)) {
            ++result.plugin_sites;
            continue;
        }
        QString url = api.toString();
        if (type == 0) {
            // XML 写法的苹果CMS v10：去掉 /at/xml 就是 JSON。老的苹果CMS 8（/inc/api.php）只有 XML，用不了
            if (!url.contains(QLatin1String("/provide/vod"), Qt::CaseInsensitive)) {
                ++result.plugin_sites;
                continue;
            }
            url.replace(kXmlPath, QStringLiteral("/"));
        }
        result.sources << VideoSource{new_source_id(), name_or_host(site.value(QLatin1String("name")).toString(), api), url,
                                      true};
    }

    // 直播：新写法 {"name", "type": 0, "url"}；老写法 {"group", "channels": [{"name", "urls": ["proxy://…ext=…"]}]}
    for (const QJsonValue& value : config.value(QLatin1String("lives")).toArray()) {
        const QJsonObject live = value.toObject();
        if (live.contains(QLatin1String("url"))) {
            const QUrl url = resolve(base, live.value(QLatin1String("url")).toString());
            if (json_int(live.value(QLatin1String("type")), 0) == 0 && is_http(url)) {
                result.lives << LiveSource{new_source_id(), name_or_host(live.value(QLatin1String("name")).toString(), url),
                                           url.toString(), true};
            } else if (const QUrl proxied = live_from_proxy(live.value(QLatin1String("url")).toString(), base);
                       is_http(proxied)) {
                result.lives << LiveSource{new_source_id(), name_or_host(live.value(QLatin1String("name")).toString(), proxied),
                                           proxied.toString(), true};
            } else {
                ++result.plugin_lives;
            }
            continue;
        }
        for (const QJsonValue& channel_value : live.value(QLatin1String("channels")).toArray()) {
            const QJsonObject channel = channel_value.toObject();
            for (const QJsonValue& url_value : channel.value(QLatin1String("urls")).toArray()) {
                if (const QUrl url = live_from_proxy(url_value.toString(), base); is_http(url)) {
                    result.lives << LiveSource{new_source_id(), name_or_host(channel.value(QLatin1String("name")).toString(), url),
                                               url.toString(), true};
                } else {
                    ++result.plugin_lives;
                }
            }
        }
    }
    return result;
}

std::optional<TvboxImport> run_tvbox_import_dialog(QWidget* parent) {
    QDialog dialog(parent);
    dialog.setWindowTitle(QStringLiteral("从 TVBox 配置导入"));
    dialog.setMinimumWidth(560);
    auto* layout = new QVBoxLayout(&dialog);
    layout->setContentsMargins(20, 18, 20, 16);
    layout->setSpacing(10);
    layout->addWidget(make_hint(QStringLiteral("填 TVBox（影视仓、FongMi 等）的配置地址。里面苹果CMS 接口的站点加成视频源，"
                                               "B 站的站点加成 B 站视频源（连同它的分类），直播列表加成直播源；"
                                               "别的要在 TVBox 里运行的插件型站点（csp_ 开头）ST-Player 用不了，会跳过。"
                                               "已经有的地址也跳过。"),
                                &dialog));
    auto* url = new QLineEdit(QSettings().value(kLastUrlKey).toString(), &dialog);
    url->setPlaceholderText(QStringLiteral("http://…（配置地址）"));
    url->setClearButtonEnabled(true);
    layout->addWidget(url);
    auto* status = new QLabel(&dialog);
    status->setProperty("secondary", true);
    status->setWordWrap(true);
    status->hide();
    layout->addWidget(status);
    QLabel* error = make_error(&dialog);
    error->setTextInteractionFlags(Qt::TextSelectableByMouse);  // 多仓配置会列出几个地址，方便复制
    layout->addWidget(error);
    auto* cancel = new QPushButton(QStringLiteral("取消"), &dialog);
    auto* ok = make_primary(QStringLiteral("导入"), &dialog);
    ok->setDefault(true);
    auto* buttons = new QHBoxLayout;
    buttons->addStretch(1);
    buttons->addWidget(cancel);
    buttons->addWidget(ok);
    layout->addLayout(buttons);

    CmsClient client(&dialog);  // 取配置用（和视频源接口一样的直连 / 代理选路）
    std::optional<TvboxImport> imported;
    QObject::connect(cancel, &QPushButton::clicked, &dialog, &QDialog::reject);
    QObject::connect(ok, &QPushButton::clicked, &dialog, [&] {
        QString text = url->text().trimmed();
        if (text.isEmpty()) {
            show_error(error, QStringLiteral("先填配置地址"));
            return;
        }
        // TVBox 的写法「地址;pk;密钥」：后面那截是解密用的，ST-Player 不支持，先去掉试试（真加密了会报出来）
        text = text.section(QLatin1Char(';'), 0, 0);
        if (!text.contains(QLatin1String("://"))) {
            text.prepend(QLatin1String("http://"));  // 只写了域名
        }
        const QUrl target = QUrl::fromUserInput(text);
        show_error(error, QString());
        status->setText(QStringLiteral("正在取配置…"));
        status->show();
        ok->setEnabled(false);
        url->setEnabled(false);
        client.fetch_text(target, kConfigUserAgent, &dialog, [&, target, text](const std::expected<QByteArray, QString>& body) {
            ok->setEnabled(true);
            url->setEnabled(true);
            status->hide();
            if (!body) {
                show_error(error, QStringLiteral("取不到配置：%1").arg(body.error()));
                return;
            }
            std::expected<TvboxImport, QString> parsed = parse_tvbox_config(*body, target);
            if (!parsed) {
                show_error(error, parsed.error());
                return;
            }
            if (parsed->sources.isEmpty() && parsed->lives.isEmpty()) {
                if (!parsed->depots.isEmpty()) {
                    show_error(error, QStringLiteral("这是多仓配置（一个地址里列着 %1 份配置），自己没有站点。"
                                                     "复制下面其中一份的地址再导入：\n%2")
                                          .arg(parsed->depots.size())
                                          .arg(parsed->depots.mid(0, 10).join(QLatin1Char('\n'))));
                } else {
                    show_error(error, QStringLiteral("这份配置里没有 ST-Player 能用的：%1 个站点都是插件型（要在 TVBox 里运行的程序），"
                                                     "也没有能直接用的直播列表")
                                          .arg(parsed->plugin_sites));
                }
                return;
            }
            QSettings().setValue(kLastUrlKey, text);
            imported = std::move(*parsed);
            dialog.accept();
        });
    });
    if (dialog.exec() != QDialog::Accepted) {
        return std::nullopt;
    }
    return imported;
}

}  // namespace mp::ui
