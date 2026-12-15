#include "translator.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QRandomGenerator>
#include <QTimer>

#include <algorithm>
#include <iterator>

namespace mp::ui {

namespace {

constexpr TranslateLanguage kLanguages[] = {
    {"auto", "自动（中文译成英文，其它译成中文）"},
    {"zh", "简体中文"},
    {"zh-TW", "繁體中文"},
    {"en", "English"},
    {"ja", "日本語"},
    {"ko", "한국어"},
    {"fr", "Français"},
    {"de", "Deutsch"},
    {"es", "Español"},
    {"ru", "Русский"},
};

// 同一种语言各家的写法不一样，按内部代码查表
struct LanguageCodes {
    const char* code;  // 内部代码
    const char* tencent;
    const char* baidu;
    const char* microsoft;
    const char* deepl;
    const char* llm;   // 写进大模型提示词里的语言名
};
constexpr LanguageCodes kLanguageCodes[] = {
    {"zh", "zh", "zh", "zh-Hans", "ZH-HANS", "简体中文"},
    {"zh-TW", "zh-TW", "cht", "zh-Hant", "ZH-HANT", "繁体中文"},
    {"en", "en", "en", "en", "EN-US", "英语"},
    {"ja", "ja", "jp", "ja", "JA", "日语"},
    {"ko", "ko", "kor", "ko", "KO", "韩语"},
    {"fr", "fr", "fra", "fr", "FR", "法语"},
    {"de", "de", "de", "de", "DE", "德语"},
    {"es", "es", "spa", "es", "ES", "西班牙语"},
    {"ru", "ru", "ru", "ru", "RU", "俄语"},
};

const LanguageCodes& codes_for(const QString& target) {
    for (const LanguageCodes& codes : kLanguageCodes) {
        if (target == QLatin1String(codes.code)) {
            return codes;
        }
    }
    return kLanguageCodes[0];  // 认不出的代码按简体中文
}

// 各家接口的限制
struct Limits {
    qsizetype max_items;  // 一次最多几段
    qsizetype max_chars;  // 一次最多多少字符（单段超过它时在句子结尾处切开）
    int interval_ms;      // 两批之间至少隔多久
    int timeout_ms;       // 单次请求超时
};

Limits limits_for(TranslateProvider provider) {
    switch (provider) {
        case TranslateProvider::Tencent:
            return {200, 4000, 250, 20'000};  // 一次总长不超过 6000 字符，默认每秒 5 次
        case TranslateProvider::Baidu:
            return {100, 1800, 1100, 20'000};  // 建议一次不超过 6000 字节（汉字 3 字节），标准版每秒 1 次
        case TranslateProvider::Microsoft:
            return {100, 10'000, 0, 20'000};  // 一次最多 1000 段、5 万字符
        case TranslateProvider::DeepL:
            return {50, 20'000, 0, 30'000};  // 一次最多 50 段、请求体 128 KB
        case TranslateProvider::OpenAi:
            return {30, 2500, 0, 90'000};  // 大模型一次给太多容易漏段、错位；生成慢，超时放宽
        case TranslateProvider::None:
            break;
    }
    return {50, 4000, 0, 20'000};
}

// 腾讯云机器翻译（出错时提示开通哪个服务、子账号授予哪个权限）
constexpr TencentProduct kTencentTranslate{"机器翻译", "2026 年 10 月起已不再发放免费额度", "QcloudTMTFullAccess"};

QByteArray compact(const QJsonDocument& document) { return document.toJson(QJsonDocument::Compact); }

// 单段太长时在句子结尾（找不到就在空白处，再找不到就硬切）切成几块，每块不超过 limit 个字符
QStringList split_long_text(const QString& text, qsizetype limit) {
    static const QString kSentenceEnds = QStringLiteral("。！？；.!?;\n");
    QStringList pieces;
    QString rest = text;
    while (rest.size() > limit) {
        qsizetype cut = -1;
        for (qsizetype i = limit; i > limit / 2 && cut < 0; --i) {
            if (kSentenceEnds.contains(rest.at(i - 1))) {
                cut = i;
            }
        }
        for (qsizetype i = limit; i > limit / 2 && cut < 0; --i) {
            if (rest.at(i - 1).isSpace()) {
                cut = i;
            }
        }
        if (cut < 0) {
            cut = limit;
        }
        if (rest.at(cut - 1).isHighSurrogate()) {
            --cut;  // 别把一个表情、生僻字（两个 UTF-16 单元）切成两半
        }
        const QString piece = rest.left(cut).trimmed();
        if (!piece.isEmpty()) {
            pieces << piece;
        }
        rest = rest.mid(cut);
    }
    if (!rest.trimmed().isEmpty()) {
        pieces << rest.trimmed();
    }
    return pieces;
}

std::unexpected<QString> error(const QString& message) { return std::unexpected(message); }

// 应答里的字符串数组，个数要和发出去的段数一致
std::expected<QStringList, QString> string_list(const QJsonArray& array, qsizetype expected_count, const QString& who) {
    QStringList list;
    for (const QJsonValue& value : array) {
        list << value.toString();
    }
    if (list.size() != expected_count) {
        return error(QStringLiteral("%1返回的段落数对不上（发出 %2 段，收到 %3 段）").arg(who).arg(expected_count).arg(list.size()));
    }
    return list;
}

QString baidu_error(const QString& code, const QString& message) {
    struct Hint {
        const char* code;
        const char* text;
    };
    static constexpr Hint kHints[] = {
        {"52001", "百度翻译请求超时，请重试"},
        {"52002", "百度翻译系统出错，请重试"},
        {"52003", "APP ID 不对，或者还没有开通「通用文本翻译」"},
        {"54000", "缺少必要的参数"},
        {"54001", "密钥不对（签名校验没通过）"},
        {"54003", "请求太频繁（标准版每秒只能请求 1 次），稍等一会儿再试"},
        {"54004", "账户余额不足：本月的免费额度用完了"},
        {"54005", "长文本请求太频繁，稍等一会儿再试"},
        {"58000", "本机 IP 不在允许的列表里：到百度翻译开放平台的「开发者信息」里把 IP 限制清空"},
        {"58001", "不支持这个语言方向，换个目标语言试试"},
        {"58002", "服务已关闭：到百度翻译开放平台重新开启"},
        {"90107", "开发者认证还没通过或还没生效"},
    };
    for (const Hint& hint : kHints) {
        if (code == QLatin1String(hint.code)) {
            return QStringLiteral("%1\n百度翻译：%2（%3）").arg(QString::fromUtf8(hint.text), message, code);
        }
    }
    return QStringLiteral("百度翻译：%1（%2）").arg(message, code);
}

QString microsoft_error(int code, const QString& message) {
    QString hint;
    if (code == 401000) {
        hint = QStringLiteral("密钥不对，或者「区域」没填对（多服务资源、区域资源都要填区域，如 eastasia）");
    } else if (code == 403000 || code == 403001) {
        hint = QStringLiteral("免费额度用完了，或者订阅被停用了");
    } else if (code / 1000 == 429) {
        hint = QStringLiteral("请求太频繁，稍等一会儿再试");
    }
    const QString detail = QStringLiteral("微软翻译：%1（%2）").arg(message).arg(code);
    return hint.isEmpty() ? detail : hint + QLatin1Char('\n') + detail;
}

}  // namespace

std::span<const TranslateLanguage> translate_languages() { return kLanguages; }

// ============================================================================
// 构造请求
// ============================================================================

TranslateRequest build_translate_request(const TranslateSettings& settings, const QStringList& texts,
                                         const QString& target, qint64 timestamp, const QString& salt) {
    const LanguageCodes& codes = codes_for(target);
    TranslateRequest request;
    switch (settings.provider) {
        case TranslateProvider::Tencent: {
            // 腾讯云机器翻译的批量接口（文档：cloud.tencent.com/document/api/551/40566），签名见 tencent_request
            static constexpr TencentApi kApi{"tmt.tencentcloudapi.com", "tmt", "TextTranslateBatch", "2018-03-21"};
            const QJsonObject json{
                {QStringLiteral("Source"), QStringLiteral("auto")},
                {QStringLiteral("Target"), QString::fromLatin1(codes.tencent)},
                {QStringLiteral("ProjectId"), 0},
                {QStringLiteral("SourceTextList"), QJsonArray::fromStringList(texts)},
            };
            request = tencent_request(kApi, settings.tencent_region, compact(QJsonDocument(json)), settings.tencent_id,
                                      settings.tencent_key, timestamp);
            break;
        }
        case TranslateProvider::Baidu: {
            // 百度通用翻译（文档：fanyi-api.baidu.com/doc/21）：多段用换行连成一个 q，返回结果按行一一对应。
            // 签名 = MD5(appid + q + salt + 密钥)，q 用原文（不做网址编码）
            QStringList lines;
            for (QString text : texts) {
                lines << text.replace(QLatin1Char('\n'), QLatin1Char(' '));
            }
            const QByteArray q = lines.join(QLatin1Char('\n')).toUtf8();
            const QByteArray app_id = settings.baidu_app_id.trimmed().toUtf8();
            const QByteArray sign =
                QCryptographicHash::hash(app_id + q + salt.toUtf8() + settings.baidu_key.trimmed().toUtf8(),
                                         QCryptographicHash::Md5)
                    .toHex();
            request.url = QUrl(QStringLiteral("https://fanyi-api.baidu.com/api/trans/vip/translate"));
            // 表单编码：toPercentEncoding 会把 + & = 也编码掉，不会被服务端当成空格或分隔符
            request.body = "q=" + QUrl::toPercentEncoding(QString::fromUtf8(q)) + "&from=auto&to=" + codes.baidu +
                           "&appid=" + QUrl::toPercentEncoding(QString::fromUtf8(app_id)) +
                           "&salt=" + QUrl::toPercentEncoding(salt) + "&sign=" + sign;
            request.headers = {{"Content-Type", "application/x-www-form-urlencoded"}};
            break;
        }
        case TranslateProvider::Microsoft: {
            // 微软翻译 v3（文档：learn.microsoft.com/azure/ai-services/translator/reference/v3-0-translate）
            QJsonArray items;
            for (const QString& text : texts) {
                items.append(QJsonObject{{QStringLiteral("Text"), text}});
            }
            request.body = compact(QJsonDocument(items));
            request.url = QUrl(QStringLiteral("https://api.cognitive.microsofttranslator.com/translate?api-version=3.0&to=%1")
                                   .arg(QLatin1String(codes.microsoft)));
            request.headers = {{"Content-Type", "application/json; charset=UTF-8"},
                               {"Ocp-Apim-Subscription-Key", settings.microsoft_key.trimmed().toUtf8()}};
            if (!settings.microsoft_region.trimmed().isEmpty()) {
                request.headers.append({"Ocp-Apim-Subscription-Region", settings.microsoft_region.trimmed().toUtf8()});
            }
            break;
        }
        case TranslateProvider::DeepL: {
            // DeepL API v2（文档：developers.deepl.com/docs/api-reference/translate）。
            // 免费版的密钥以 ":fx" 结尾，要发到单独的地址
            const QString key = settings.deepl_key.trimmed();
            const QString host = key.endsWith(QLatin1String(":fx")) ? QStringLiteral("api-free.deepl.com")
                                                                    : QStringLiteral("api.deepl.com");
            request.url = QUrl(QStringLiteral("https://%1/v2/translate").arg(host));
            request.body = compact(QJsonDocument(QJsonObject{
                {QStringLiteral("text"), QJsonArray::fromStringList(texts)},
                {QStringLiteral("target_lang"), QString::fromLatin1(codes.deepl)},
            }));
            request.headers = {{"Content-Type", "application/json"}, {"Authorization", "DeepL-Auth-Key " + key.toUtf8()}};
            break;
        }
        case TranslateProvider::OpenAi: {
            // OpenAI 兼容的对话接口：DeepSeek、通义千问、智谱、Kimi、豆包（火山方舟）、硅基流动、Ollama 都支持。
            // 原文以 JSON 字符串数组发过去，要求按同样的顺序、同样的个数返回，这样译文才能和原文一一对上
            request.url = chat_completions_url(settings.llm_url);
            const QString language = QString::fromUtf8(codes.llm);
            const QString system =
                QStringLiteral("你是专业的翻译引擎。用户会给出一个 JSON 字符串数组，请把每一项都翻译成%1，"
                               "按原来的顺序输出一个同样长度的 JSON 字符串数组。只输出这个 JSON 数组，不要解释，"
                               "不要加 Markdown 代码块。已经是%1的项原样保留；代码、网址、数字保持原样。")
                    .arg(language);
            const QJsonArray messages{
                QJsonObject{{QStringLiteral("role"), QStringLiteral("system")}, {QStringLiteral("content"), system}},
                QJsonObject{{QStringLiteral("role"), QStringLiteral("user")},
                            {QStringLiteral("content"),
                             QString::fromUtf8(compact(QJsonDocument(QJsonArray::fromStringList(texts))))}},
            };
            request.body = compact(QJsonDocument(QJsonObject{
                {QStringLiteral("model"), settings.llm_model.trimmed()},
                {QStringLiteral("temperature"), 0},
                {QStringLiteral("stream"), false},
                {QStringLiteral("messages"), messages},
            }));
            request.headers = {{"Content-Type", "application/json"}};
            if (!settings.llm_key.trimmed().isEmpty()) {
                request.headers.append({"Authorization", "Bearer " + settings.llm_key.trimmed().toUtf8()});
            }
            break;
        }
        case TranslateProvider::None:
            break;
    }
    return request;
}

// ============================================================================
// 解析应答
// ============================================================================

std::expected<QStringList, QString> parse_translate_response(TranslateProvider provider, int http_status,
                                                             const QByteArray& body, qsizetype expected_count) {
    const QJsonDocument document = QJsonDocument::fromJson(body);
    const QString http = QStringLiteral("HTTP %1").arg(http_status);
    switch (provider) {
        case TranslateProvider::Tencent: {
            const QJsonObject response = document.object().value(QStringLiteral("Response")).toObject();
            if (response.isEmpty()) {
                return error(QStringLiteral("腾讯云返回的内容看不懂（%1）").arg(http));
            }
            const QJsonObject failure = response.value(QStringLiteral("Error")).toObject();
            if (!failure.isEmpty()) {
                return error(tencent_error_text(failure.value(QStringLiteral("Code")).toString(),
                                                failure.value(QStringLiteral("Message")).toString(), kTencentTranslate));
            }
            return string_list(response.value(QStringLiteral("TargetTextList")).toArray(), expected_count,
                               QStringLiteral("腾讯云"));
        }
        case TranslateProvider::Baidu: {
            const QJsonObject root = document.object();
            if (root.isEmpty()) {
                return error(QStringLiteral("百度翻译返回的内容看不懂（%1）").arg(http));
            }
            // error_code 有时是字符串、有时是数字；52000 表示成功
            const QString code = root.value(QStringLiteral("error_code")).toVariant().toString();
            if (!code.isEmpty() && code != QLatin1String("52000")) {
                return error(baidu_error(code, root.value(QStringLiteral("error_msg")).toString()));
            }
            QStringList list;
            for (const QJsonValue& item : root.value(QStringLiteral("trans_result")).toArray()) {
                list << item.toObject().value(QStringLiteral("dst")).toString();
            }
            if (list.size() != expected_count) {
                return error(QStringLiteral("百度翻译返回的段落数对不上（发出 %1 段，收到 %2 段）")
                                 .arg(expected_count)
                                 .arg(list.size()));
            }
            return list;
        }
        case TranslateProvider::Microsoft: {
            if (document.isObject()) {
                const QJsonObject failure = document.object().value(QStringLiteral("error")).toObject();
                return error(microsoft_error(failure.value(QStringLiteral("code")).toInt(http_status),
                                             failure.value(QStringLiteral("message")).toString(http)));
            }
            QStringList list;
            for (const QJsonValue& item : document.array()) {
                const QJsonArray translations = item.toObject().value(QStringLiteral("translations")).toArray();
                list << translations.at(0).toObject().value(QStringLiteral("text")).toString();
            }
            if (list.size() != expected_count) {
                return error(QStringLiteral("微软翻译返回的内容看不懂（%1）").arg(http));
            }
            return list;
        }
        case TranslateProvider::DeepL: {
            if (http_status == 403) {
                return error(QStringLiteral("DeepL 的密钥不对（免费版的密钥以 :fx 结尾）"));
            }
            if (http_status == 456) {
                return error(QStringLiteral("DeepL 本月的额度用完了"));
            }
            if (http_status == 429) {
                return error(QStringLiteral("请求太频繁，稍等一会儿再试"));
            }
            const QJsonObject root = document.object();
            if (http_status != 200) {
                return error(QStringLiteral("DeepL：%1").arg(root.value(QStringLiteral("message")).toString(http)));
            }
            QStringList list;
            for (const QJsonValue& item : root.value(QStringLiteral("translations")).toArray()) {
                list << item.toObject().value(QStringLiteral("text")).toString();
            }
            if (list.size() != expected_count) {
                return error(QStringLiteral("DeepL 返回的内容看不懂（%1）").arg(http));
            }
            return list;
        }
        case TranslateProvider::OpenAi: {
            const QJsonObject root = document.object();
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
            // 只取最外层的 [ … ]：有的模型还是会在前后加一句话
            const qsizetype open = content.indexOf(QLatin1Char('['));
            const qsizetype close = content.lastIndexOf(QLatin1Char(']'));
            if (open >= 0 && close > open) {
                const QJsonDocument array = QJsonDocument::fromJson(content.mid(open, close - open + 1).toUtf8());
                if (array.isArray() && array.array().size() == expected_count) {
                    return string_list(array.array(), expected_count, QStringLiteral("大模型"));
                }
            }
            if (expected_count == 1 && !content.isEmpty()) {
                return QStringList{content};  // 只有一段时，模型直接回了译文本身也能用
            }
            return error(QStringLiteral("大模型没有按要求返回同样多的段落（发出 %1 段），可以换个模型再试")
                             .arg(expected_count));
        }
        case TranslateProvider::None:
            break;
    }
    return error(QStringLiteral("还没有设置翻译服务"));
}

// ============================================================================
// Translator
// ============================================================================

Translator::Translator(QObject* parent) : QObject(parent) { use_system_proxy(); }

Translator::~Translator() { cancel(); }

void Translator::cancel() {
    ++generation_;
    busy_ = false;
    if (QNetworkReply* reply = reply_.data()) {
        reply_ = nullptr;
        reply->disconnect(this);
        reply->abort();
        reply->deleteLater();
    }
    pieces_.clear();
    batches_.clear();
    next_batch_ = 0;
}

void Translator::translate(const TranslateSettings& settings, const QStringList& texts, const QString& target) {
    cancel();
    busy_ = true;
    settings_ = settings;
    target_ = target;
    results_.clear();
    results_.resize(texts.size());
    if (!settings.ready()) {
        fail_later(QStringLiteral("还没有设置翻译服务，或者密钥没填全"));
        return;
    }

    const Limits limits = limits_for(settings.provider);
    for (qsizetype i = 0; i < texts.size(); ++i) {
        for (const QString& piece : split_long_text(texts.at(i).trimmed(), limits.max_chars)) {
            pieces_.push_back({i, piece});
        }
    }
    // 分批：段数、字数任一超过限制就另起一批
    qsizetype start = 0;
    qsizetype chars = 0;
    const auto total = static_cast<qsizetype>(pieces_.size());
    for (qsizetype k = 0; k < total; ++k) {
        const qsizetype length = pieces_[static_cast<std::size_t>(k)].text.size();
        if (k > start && (k - start >= limits.max_items || chars + length > limits.max_chars)) {
            batches_.emplace_back(start, k - start);
            start = k;
            chars = 0;
        }
        chars += length;
    }
    if (start < total) {
        batches_.emplace_back(start, total - start);
    }
    if (batches_.empty()) {
        // 全是空白：不用请求，直接给空结果
        const quint64 generation = generation_;
        QTimer::singleShot(0, this, [this, generation] {
            if (generation == generation_) {
                busy_ = false;
                emit finished(results_);
            }
        });
        return;
    }
    send_next();
}

void Translator::send_next() {
    const auto [first, count] = batches_[next_batch_];
    QStringList texts;
    for (qsizetype k = first; k < first + count; ++k) {
        texts << pieces_[static_cast<std::size_t>(k)].text;
    }
    const QString salt = QString::number(QRandomGenerator::global()->bounded(100000, 1000000));
    const TranslateRequest request =
        build_translate_request(settings_, texts, target_, QDateTime::currentSecsSinceEpoch(), salt);
    if (!tls_ready(request.url)) {
        fail(QStringLiteral("缺少安全连接组件（程序目录下的 tls 插件），请重新安装程序"));
        return;
    }
    QNetworkRequest network_request(request.url);
    for (const auto& [name, value] : request.headers) {
        network_request.setRawHeader(name, value);
    }
    network_request.setTransferTimeout(limits_for(settings_.provider).timeout_ms);
    QNetworkReply* reply = network_.post(network_request, request.body);
    reply_ = reply;
    const qsizetype batch_first = first;
    const qsizetype batch_count = count;
    connect(reply, &QNetworkReply::finished, this,
            [this, reply, batch_first, batch_count] { on_reply(reply, batch_first, batch_count); });
}

void Translator::on_reply(QNetworkReply* reply, qsizetype first, qsizetype count) {
    reply->deleteLater();
    if (reply != reply_.data()) {
        return;  // 已经取消，或者换成了新任务
    }
    reply_ = nullptr;
    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    if (status == 0) {
        fail(network_error_text(*reply));  // 连服务器都没连上：没有 HTTP 状态码
        return;
    }
    const std::expected<QStringList, QString> parsed =
        parse_translate_response(settings_.provider, status, reply->readAll(), count);
    if (!parsed) {
        fail(parsed.error());
        return;
    }
    // 同一段切成的几块按顺序拼回去：中文、日文直接相连，其它语言用空格隔开
    const bool cjk = target_ == QLatin1String("zh") || target_ == QLatin1String("zh-TW") || target_ == QLatin1String("ja");
    for (qsizetype k = 0; k < count; ++k) {
        const Piece& piece = pieces_[static_cast<std::size_t>(first + k)];
        QString& result = results_[piece.index];
        if (!result.isEmpty() && !cjk) {
            result += QLatin1Char(' ');
        }
        result += parsed->at(k).trimmed();
    }
    ++next_batch_;
    if (next_batch_ >= batches_.size()) {
        busy_ = false;
        emit finished(results_);
        return;
    }
    // 下一批：按服务商的频率限制隔一会儿再发
    const quint64 generation = generation_;
    QTimer::singleShot(limits_for(settings_.provider).interval_ms, this, [this, generation] {
        if (generation == generation_) {
            send_next();
        }
    });
}

void Translator::fail(const QString& message) {
    busy_ = false;
    emit failed(message);
}

void Translator::fail_later(const QString& message) {
    // 推迟到事件循环里再报：调用方刚调完 translate()，可能还没准备好处理结果
    const quint64 generation = generation_;
    QTimer::singleShot(0, this, [this, generation, message] {
        if (generation == generation_) {
            fail(message);
        }
    });
}

}  // namespace mp::ui
