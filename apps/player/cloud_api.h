#pragma once

#include <QByteArray>
#include <QList>
#include <QString>
#include <QUrl>

#include <utility>

class QNetworkReply;

namespace mp::ui {

// 调各家云服务（翻译、识字）共用的东西：请求的表示、腾讯云签名、大模型接口地址、错误提示。

// 一次 HTTP 请求要发的内容（不含网络连接）。各家接口都先拼成它再发：签名、编码都能离线核对
struct HttpRequest {
    QUrl url;
    QList<std::pair<QByteArray, QByteArray>> headers;
    QByteArray body;
};

// 腾讯云的一个接口
struct TencentApi {
    const char* host;     // 如 "tmt.tencentcloudapi.com"
    const char* service;  // 签名用的服务名，如 "tmt"
    const char* action;   // 如 "TextTranslateBatch"
    const char* version;  // 如 "2018-03-21"
};

// 腾讯云 API 3.0 的 POST 请求（正文是 JSON），带 TC3-HMAC-SHA256 签名
// （文档：cloud.tencent.com/document/api/551/30636）。timestamp 是当前 UNIX 时间（秒），和服务器差 5 分钟以上会被拒
[[nodiscard]] HttpRequest tencent_request(const TencentApi& api, const QString& region, const QByteArray& body,
                                          const QString& secret_id, const QString& secret_key, qint64 timestamp);

// 腾讯云的产品：出错时提示去开通哪个服务、子账号要授予哪个权限
struct TencentProduct {
    const char* name;       // 如 "机器翻译"
    const char* free_hint;  // 免费额度的说明，如 "每月有免费调用次数"
    const char* policy;     // 子账号要授予的策略，如 "QcloudTMTFullAccess"
};

// 腾讯云的错误码转成人话（常见的给出怎么解决），后面附上原始的说明和错误码
[[nodiscard]] QString tencent_error_text(const QString& code, const QString& message, const TencentProduct& product);

// 大模型（OpenAI 兼容）对话接口的完整地址：用户填的可能是 https://api.deepseek.com、…/v1，
// 也可能已经是完整的 …/chat/completions；没写 http(s):// 时自动补上
[[nodiscard]] QUrl chat_completions_url(const QString& base);
// 大模型的回答里去掉思考过程（<think>…</think>）和 Markdown 代码块标记，只留正文
[[nodiscard]] QString clean_llm_output(QString content);
// 大模型接口的错误（401 Key 不对、402 余额不足……）转成人话
[[nodiscard]] QString llm_error_text(int http_status, const QString& message);

// 连不上服务器、超时、TLS 握手失败这类网络层错误转成人话
[[nodiscard]] QString network_error_text(const QNetworkReply& reply);

// 要发 https 请求时，程序目录下的 TLS 插件在不在（缺了就连不上任何 https 服务）
[[nodiscard]] bool tls_ready(const QUrl& url);

// 网络请求跟随系统代理设置（和浏览器一样）：DeepL、海外大模型常常要走代理。全程序只需设一次，重复调用无害
void use_system_proxy();

}  // namespace mp::ui
