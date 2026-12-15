#include "cloud_ocr.h"

#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPolygonF>
#include <QTimer>

#include <algorithm>
#include <utility>

namespace mp::ui {

namespace {

// 腾讯云文字识别（出错时提示开通哪个服务、子账号授予哪个权限）
constexpr TencentProduct kTencentOcr{"文字识别", "每月有免费调用次数", "QcloudOCRFullAccess"};

constexpr int kCloudTimeoutMs = 30'000;   // 腾讯云、百度单次请求超时：传几 MB 的图，慢网也够
constexpr int kLlmTimeoutMs = 120'000;    // 大模型看图慢，长图一段要几十秒
constexpr int kTencentIntervalMs = 100;   // 腾讯云文字识别默认每秒 10 次
constexpr int kBaiduIntervalMs = 600;     // 百度免费额度每秒 2 次

std::unexpected<QString> error(const QString& message) { return std::unexpected(message); }

QByteArray compact(const QJsonObject& object) { return QJsonDocument(object).toJson(QJsonDocument::Compact); }

// 百度的访问令牌：30 天有效，换一次能用很久，程序运行期间缓存在内存里（只在界面线程用）
struct BaiduToken {
    QString api_key;  // 令牌是哪个应用的（换了 API Key 要重新换）
    QString token;
    QDateTime expires;
};
BaiduToken& baidu_token_cache() {
    static BaiduToken cache;
    return cache;
}

QString baidu_ocr_error(int code, const QString& message) {
    QString hint;
    switch (code) {
        case 6:
            hint = QStringLiteral("这个应用没有文字识别的权限：到百度智能云控制台的「文字识别 → 应用列表」里，给应用勾上要用的接口");
            break;
        case 4:
        case 17:
        case 19:
            hint = QStringLiteral("调用次数超限了（免费额度用完，或者今天的次数用完了）");
            break;
        case 18:
            hint = QStringLiteral("请求太频繁，稍等一会儿再试");
            break;
        case 14:
        case 110:
        case 111:
            hint = QStringLiteral("访问令牌无效：检查 API Key、Secret Key 是不是同一个应用的");
            break;
        case 216201:
        case 216202:
            hint = QStringLiteral("图片格式或大小不符合要求（最长边不超过 8192 像素）");
            break;
        default:
            break;
    }
    const QString detail = QStringLiteral("百度文字识别：%1（%2）").arg(message).arg(code);
    return hint.isEmpty() ? detail : hint + QLatin1Char('\n') + detail;
}

}  // namespace

// ============================================================================
// 腾讯云
// ============================================================================

HttpRequest tencent_ocr_request(const TranslateSettings& tencent, bool accurate, const QByteArray& png_base64,
                                qint64 timestamp) {
    // 文档：cloud.tencent.com/document/product/866/34937（高精度版）、866/33526（通用版）
    static constexpr TencentApi kAccurate{"ocr.tencentcloudapi.com", "ocr", "GeneralAccurateOCR", "2018-11-19"};
    static constexpr TencentApi kBasic{"ocr.tencentcloudapi.com", "ocr", "GeneralBasicOCR", "2018-11-19"};
    QJsonObject json{{QStringLiteral("ImageBase64"), QString::fromLatin1(png_base64)}};
    if (!accurate) {
        json.insert(QStringLiteral("LanguageType"), QStringLiteral("auto"));  // 通用版自动识别语种（日文、韩文也行）
    }
    return tencent_request(accurate ? kAccurate : kBasic, tencent.tencent_region, compact(json), tencent.tencent_id,
                           tencent.tencent_key, timestamp);
}

OcrLines parse_tencent_ocr(int http_status, const QByteArray& body) {
    const QJsonObject response = QJsonDocument::fromJson(body).object().value(QStringLiteral("Response")).toObject();
    if (response.isEmpty()) {
        return error(QStringLiteral("腾讯云返回的内容看不懂（HTTP %1）").arg(http_status));
    }
    const QJsonObject failure = response.value(QStringLiteral("Error")).toObject();
    if (!failure.isEmpty()) {
        const QString code = failure.value(QStringLiteral("Code")).toString();
        if (code == QLatin1String("FailedOperation.ImageNoText")) {
            return std::vector<TextLine>();  // 图里没有字：不算出错
        }
        return error(tencent_error_text(code, failure.value(QStringLiteral("Message")).toString(), kTencentOcr));
    }
    std::vector<TextLine> lines;
    for (const QJsonValue& value : response.value(QStringLiteral("TextDetections")).toArray()) {
        const QJsonObject item = value.toObject();
        const QString text = item.value(QStringLiteral("DetectedText")).toString().trimmed();
        if (text.isEmpty()) {
            continue;
        }
        // 外接矩形优先用 ItemPolygon（X、Y、宽、高）；没有时用四个角点算
        const QJsonObject box = item.value(QStringLiteral("ItemPolygon")).toObject();
        QRectF rect(box.value(QStringLiteral("X")).toDouble(), box.value(QStringLiteral("Y")).toDouble(),
                    box.value(QStringLiteral("Width")).toDouble(), box.value(QStringLiteral("Height")).toDouble());
        if (rect.isEmpty()) {
            QPolygonF corners;
            for (const QJsonValue& point : item.value(QStringLiteral("Polygon")).toArray()) {
                corners << QPointF(point.toObject().value(QStringLiteral("X")).toDouble(),
                                   point.toObject().value(QStringLiteral("Y")).toDouble());
            }
            rect = corners.boundingRect();
        }
        lines.push_back({text, rect, rect.height()});
    }
    return lines;
}

// ============================================================================
// 百度
// ============================================================================

HttpRequest baidu_token_request(const QString& api_key, const QString& secret_key) {
    // 文档：ai.baidu.com/ai-doc/REFERENCE/Ck3dwjhhu。参数按文档放在网址里（走 HTTPS，不会明文传输）
    HttpRequest request;
    request.url = QUrl(QStringLiteral("https://aip.baidubce.com/oauth/2.0/token?grant_type=client_credentials"
                                      "&client_id=%1&client_secret=%2")
                           .arg(QString::fromLatin1(QUrl::toPercentEncoding(api_key.trimmed())),
                                QString::fromLatin1(QUrl::toPercentEncoding(secret_key.trimmed()))));
    request.headers = {{"Content-Type", "application/json"}, {"Accept", "application/json"}};
    return request;
}

std::expected<std::pair<QString, qint64>, QString> parse_baidu_token(int http_status, const QByteArray& body) {
    const QJsonObject root = QJsonDocument::fromJson(body).object();
    const QString token = root.value(QStringLiteral("access_token")).toString();
    if (!token.isEmpty()) {
        return std::pair<QString, qint64>{token, root.value(QStringLiteral("expires_in")).toVariant().toLongLong()};
    }
    const QString code = root.value(QStringLiteral("error")).toString();
    const QString description = root.value(QStringLiteral("error_description")).toString();
    QString hint;
    if (description.contains(QLatin1String("unknown client id"))) {
        hint = QStringLiteral("API Key 不对");
    } else if (description.contains(QLatin1String("Client authentication failed"))) {
        hint = QStringLiteral("Secret Key 不对");
    }
    const QString detail = code.isEmpty() ? QStringLiteral("百度智能云：HTTP %1").arg(http_status)
                                          : QStringLiteral("百度智能云：%1（%2）").arg(description, code);
    return error(hint.isEmpty() ? detail : hint + QLatin1Char('\n') + detail);
}

HttpRequest baidu_ocr_request(const QString& access_token, bool accurate, const QByteArray& png_base64) {
    // 文档：cloud.baidu.com/doc/OCR/s/1k3h7y3db（高精度含位置版）、/s/vk3h7y58v（标准含位置版）
    HttpRequest request;
    request.url = QUrl(QStringLiteral("https://aip.baidubce.com/rest/2.0/ocr/v1/%1?access_token=%2")
                           .arg(accurate ? QStringLiteral("accurate") : QStringLiteral("general"),
                                QString::fromLatin1(QUrl::toPercentEncoding(access_token))));
    // 表单编码：Base64 里的 + / = 都要转义，否则服务端会把 + 当成空格
    request.body = "image=" + QUrl::toPercentEncoding(QString::fromLatin1(png_base64));
    request.headers = {{"Content-Type", "application/x-www-form-urlencoded"}, {"Accept", "application/json"}};
    return request;
}

OcrLines parse_baidu_ocr(int http_status, const QByteArray& body, bool* token_expired) {
    const QJsonObject root = QJsonDocument::fromJson(body).object();
    if (root.isEmpty()) {
        return error(QStringLiteral("百度文字识别返回的内容看不懂（HTTP %1）").arg(http_status));
    }
    if (root.contains(QStringLiteral("error_code"))) {
        const int code = root.value(QStringLiteral("error_code")).toVariant().toInt();
        if (token_expired != nullptr) {
            *token_expired = code == 110 || code == 111;
        }
        return error(baidu_ocr_error(code, root.value(QStringLiteral("error_msg")).toString()));
    }
    std::vector<TextLine> lines;
    for (const QJsonValue& value : root.value(QStringLiteral("words_result")).toArray()) {
        const QJsonObject item = value.toObject();
        const QString text = item.value(QStringLiteral("words")).toString().trimmed();
        if (text.isEmpty()) {
            continue;
        }
        const QJsonObject location = item.value(QStringLiteral("location")).toObject();
        const QRectF rect(location.value(QStringLiteral("left")).toDouble(), location.value(QStringLiteral("top")).toDouble(),
                          location.value(QStringLiteral("width")).toDouble(),
                          location.value(QStringLiteral("height")).toDouble());
        lines.push_back({text, rect, rect.height()});
    }
    return lines;
}

// ============================================================================
// 大模型
// ============================================================================

HttpRequest llm_ocr_request(const OcrSettings& settings, const QByteArray& png_base64) {
    HttpRequest request;
    request.url = chat_completions_url(settings.llm_url);
    // 图片放进消息里：标准写法是 data URL；智谱的接口按它的文档传纯 Base64（不带 data: 前缀）
    const bool zhipu = request.url.host().endsWith(QLatin1String("bigmodel.cn"));
    const QString image = zhipu ? QString::fromLatin1(png_base64)
                                : QStringLiteral("data:image/png;base64,") + QString::fromLatin1(png_base64);
    const QJsonArray content{
        QJsonObject{{QStringLiteral("type"), QStringLiteral("image_url")},
                    {QStringLiteral("image_url"), QJsonObject{{QStringLiteral("url"), image}}}},
        QJsonObject{{QStringLiteral("type"), QStringLiteral("text")},
                    {QStringLiteral("text"),
                     QStringLiteral("识别图片里的全部文字，按图中原来的行逐行输出纯文本。不要翻译、不要解释、不要加 Markdown；"
                                    "看不清的字按上下文给出最可能的写法；图里没有字就什么也不输出。")}},
    };
    const QJsonArray messages{
        QJsonObject{{QStringLiteral("role"), QStringLiteral("system")},
                    {QStringLiteral("content"), QStringLiteral("你是准确的文字识别（OCR）引擎。")}},
        QJsonObject{{QStringLiteral("role"), QStringLiteral("user")}, {QStringLiteral("content"), content}},
    };
    request.body = compact(QJsonObject{
        {QStringLiteral("model"), settings.llm_model.trimmed()},
        {QStringLiteral("temperature"), 0},
        {QStringLiteral("stream"), false},
        {QStringLiteral("messages"), messages},
    });
    request.headers = {{"Content-Type", "application/json"}};
    if (!settings.llm_key.trimmed().isEmpty()) {
        request.headers.append({"Authorization", "Bearer " + settings.llm_key.trimmed().toUtf8()});
    }
    return request;
}

OcrLines parse_llm_ocr(int http_status, const QByteArray& body) {
    const QJsonObject root = QJsonDocument::fromJson(body).object();
    const QJsonObject failure = root.value(QStringLiteral("error")).toObject();
    if (http_status != 200 || !failure.isEmpty()) {
        return error(llm_error_text(http_status, failure.value(QStringLiteral("message")).toString()));
    }
    const QString content = clean_llm_output(root.value(QStringLiteral("choices"))
                                                 .toArray()
                                                 .at(0)
                                                 .toObject()
                                                 .value(QStringLiteral("message"))
                                                 .toObject()
                                                 .value(QStringLiteral("content"))
                                                 .toString());
    std::vector<TextLine> lines;
    for (const QString& line : content.split(QLatin1Char('\n'))) {
        if (!line.trimmed().isEmpty()) {
            lines.push_back({line.trimmed(), QRectF(), 0.0});  // 大模型不给位置
        }
    }
    return lines;
}

// ============================================================================
// CloudOcr
// ============================================================================

CloudOcr::CloudOcr(AppSettings settings, std::vector<OcrUpload> uploads, Done done, QObject* parent)
    : QObject(parent), settings_(std::move(settings)), uploads_(std::move(uploads)), done_(std::move(done)) {
    use_system_proxy();
}

void CloudOcr::start() {
    // 推迟到事件循环里开始：调用方刚 new 完，结果不能在它返回之前就回调
    QTimer::singleShot(0, this, &CloudOcr::next);
}

void CloudOcr::next() {
    if (finished_) {
        return;
    }
    if (index_ >= uploads_.size()) {
        finish(lines_);
        return;
    }
    const OcrUpload& upload = uploads_[index_];
    switch (settings_.ocr.provider) {
        case OcrProvider::Tencent:
            send(tencent_ocr_request(settings_.translate, settings_.ocr.tencent_accurate, upload.png_base64,
                                     QDateTime::currentSecsSinceEpoch()),
                 kCloudTimeoutMs, [this](int status, const QByteArray& body) {
                     const OcrLines parsed = parse_tencent_ocr(status, body);
                     if (!parsed) {
                         finish(parsed);
                         return;
                     }
                     collect(*parsed, kTencentIntervalMs);
                 });
            return;
        case OcrProvider::Baidu: {
            BaiduToken& cache = baidu_token_cache();
            const QString api_key = settings_.ocr.baidu_api_key.trimmed();
            if (cache.api_key != api_key || cache.token.isEmpty() || cache.expires <= QDateTime::currentDateTimeUtc()) {
                // 先换访问令牌，换到了再回来识别这一段
                send(baidu_token_request(api_key, settings_.ocr.baidu_secret_key), kCloudTimeoutMs,
                     [this, api_key](int status, const QByteArray& body) {
                         const auto token = parse_baidu_token(status, body);
                         if (!token) {
                             finish(error(token.error()));
                             return;
                         }
                         // 提前一天当作过期，免得正好卡在失效的边上
                         constexpr qint64 kMarginSeconds = 24 * 3600;
                         baidu_token_cache() = {api_key, token->first,
                                                QDateTime::currentDateTimeUtc().addSecs(
                                                    std::max<qint64>(60, token->second - kMarginSeconds))};
                         next();
                     });
                return;
            }
            send(baidu_ocr_request(cache.token, settings_.ocr.baidu_accurate, upload.png_base64), kCloudTimeoutMs,
                 [this](int status, const QByteArray& body) {
                     bool expired = false;
                     const OcrLines parsed = parse_baidu_ocr(status, body, &expired);
                     if (expired && !token_retried_) {
                         token_retried_ = true;  // 令牌在别处失效了（如重置了密钥）：换个新的再试一次
                         baidu_token_cache().token.clear();
                         next();
                         return;
                     }
                     if (!parsed) {
                         finish(parsed);
                         return;
                     }
                     collect(*parsed, kBaiduIntervalMs);
                 });
            return;
        }
        case OcrProvider::OpenAi:
            send(llm_ocr_request(settings_.ocr, upload.png_base64), kLlmTimeoutMs,
                 [this](int status, const QByteArray& body) {
                     const OcrLines parsed = parse_llm_ocr(status, body);
                     if (!parsed) {
                         finish(parsed);
                         return;
                     }
                     collect(*parsed, 0);
                 });
            return;
        case OcrProvider::Windows:
            break;
    }
    finish(error(QStringLiteral("没有选云端识字服务")));
}

void CloudOcr::send(const HttpRequest& request, int timeout_ms, Handler handler) {
    if (!tls_ready(request.url)) {
        finish(error(QStringLiteral("缺少安全连接组件（程序目录下的 tls 插件），请重新安装程序")));
        return;
    }
    QNetworkRequest network_request(request.url);
    for (const auto& [name, value] : request.headers) {
        network_request.setRawHeader(name, value);
    }
    network_request.setTransferTimeout(timeout_ms);
    QNetworkReply* reply = network_.post(network_request, request.body);
    connect(reply, &QNetworkReply::finished, this, [this, reply, handler = std::move(handler)] {
        reply->deleteLater();
        if (finished_) {
            return;
        }
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (status == 0) {
            finish(error(network_error_text(*reply)));  // 连服务器都没连上：没有 HTTP 状态码
            return;
        }
        handler(status, reply->readAll());
    });
}

void CloudOcr::collect(const std::vector<TextLine>& lines, int interval_ms) {
    const OcrUpload& upload = uploads_[index_];
    for (TextLine line : lines) {
        if (!line.box.isEmpty()) {
            // 上传的图可能放大过、是从原图哪里切下来的：换算回原图坐标
            line.box = QRectF(line.box.topLeft() / upload.scale + QPointF(upload.offset),
                              line.box.size() / upload.scale);
            line.line_height /= upload.scale;
            const qreal center = line.box.center().y();
            if (center < upload.own_top || center >= upload.own_bottom) {
                continue;  // 这行在和相邻段重叠的地方，归另一段
            }
        }
        lines_.push_back(std::move(line));
    }
    ++index_;
    QTimer::singleShot(index_ < uploads_.size() ? interval_ms : 0, this, &CloudOcr::next);
}

void CloudOcr::finish(const OcrLines& result) {
    if (finished_) {
        return;
    }
    finished_ = true;
    if (done_) {
        done_(result);
    }
    deleteLater();
}

}  // namespace mp::ui
