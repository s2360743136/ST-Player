#pragma once

#include <QByteArray>
#include <QList>
#include <QNetworkAccessManager>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QStringList>
#include <QUrl>

#include <expected>
#include <span>
#include <utility>
#include <vector>

#include "app_settings.h"
#include "cloud_api.h"

class QNetworkReply;

namespace mp::ui {

// 目标语言：内部代码 + 给用户看的名字。第一项是"自动"
struct TranslateLanguage {
    const char* code;
    const char* name;
};
[[nodiscard]] std::span<const TranslateLanguage> translate_languages();

// 一次翻译请求要发的内容（不含网络连接）。单独拆出来，签名算法可以离线核对
using TranslateRequest = HttpRequest;

// 按服务商构造请求。texts 每段单独翻译（返回结果和它一一对应）；target 是内部语言代码（不能是 "auto"）；
// timestamp 是当前 UNIX 时间（秒，腾讯云签名用）；salt 是随机数（百度签名用）
[[nodiscard]] TranslateRequest build_translate_request(const TranslateSettings& settings, const QStringList& texts,
                                                       const QString& target, qint64 timestamp, const QString& salt);

// 解析应答：成功时返回 expected_count 条译文；失败时返回能直接给用户看的原因（如"SecretKey 不对"）
[[nodiscard]] std::expected<QStringList, QString> parse_translate_response(TranslateProvider provider, int http_status,
                                                                         const QByteArray& body,
                                                                         qsizetype expected_count);

// 翻译一组文字（每段单独翻译，结果一一对应）。网络请求是异步的，结果回到界面线程。
// 文字多的时候按服务商的限制拆成几批依次发送（如腾讯云一次不超过 6000 字符、百度标准版每秒只能请求一次），
// 单段特别长时在句子结尾处切开分别翻译，再拼回去。同一时间只有一个任务，新任务会取消旧的。
class Translator : public QObject {
    Q_OBJECT

public:
    explicit Translator(QObject* parent = nullptr);
    ~Translator() override;

    Translator(const Translator&) = delete;
    Translator& operator=(const Translator&) = delete;

    // target：内部语言代码，不能是 "auto"（调用方先用 auto_target_language 定下来）
    void translate(const TranslateSettings& settings, const QStringList& texts, const QString& target);
    void cancel();
    [[nodiscard]] bool busy() const noexcept { return busy_; }

signals:
    // 和 translate() 的 texts 一一对应；原文是空白的段落译文也是空的
    void finished(const QStringList& translations);
    void failed(const QString& message);

private:
    // 拆分后的一小段：属于原来的第 index 段
    struct Piece {
        qsizetype index = 0;
        QString text;
    };

    void send_next();
    // 一批的应答回来了：这批是 pieces_ 里从 first 开始的 count 块
    void on_reply(QNetworkReply* reply, qsizetype first, qsizetype count);
    void fail(const QString& message);
    // 推迟到事件循环里再报错：translate() 里发现的问题（如没设置服务）不能在调用方还没返回时就发信号
    void fail_later(const QString& message);

    QNetworkAccessManager network_;
    QPointer<QNetworkReply> reply_;
    TranslateSettings settings_;
    QString target_;
    std::vector<Piece> pieces_;
    std::vector<std::pair<qsizetype, qsizetype>> batches_;  // 每批是 pieces_ 里的 [起点, 个数]
    std::size_t next_batch_ = 0;
    QStringList results_;
    quint64 generation_ = 0;  // 每个任务加一：取消后迟到的定时器、应答直接丢弃
    bool busy_ = false;
};

}  // namespace mp::ui
