#pragma once

#include <QByteArray>
#include <QNetworkAccessManager>
#include <QObject>
#include <QPoint>
#include <QString>

#include <expected>
#include <functional>
#include <utility>
#include <vector>

#include "app_settings.h"
#include "cloud_api.h"
#include "ocr_service.h"

namespace mp::ui {

// 发给云端识字的一段图（长截图会切成好几段）
struct OcrUpload {
    QByteArray png_base64;  // PNG 编码后再 Base64
    QPoint offset;          // 这段左上角在原图里的位置
    qreal scale = 1.0;      // 这段图相对原图放大了几倍：返回的坐标要除回去
    // 这段"负责"的纵向区间（原图坐标）：一行的中心落在这里才算这段的结果，相邻两段重叠的部分不会算两次
    int own_top = 0;
    int own_bottom = 0;
};

// 识出来的行（坐标是上传的那张图的像素坐标），或者能直接给用户看的失败原因
using OcrLines = std::expected<std::vector<TextLine>, QString>;

// ---- 各家的请求与应答（拆出来，签名和解析都能离线核对） ----

// 腾讯云文字识别：accurate 为 true 用高精度版 GeneralAccurateOCR，否则用通用版 GeneralBasicOCR。
// 密钥和地域用翻译设置里的腾讯云（同一个账号的密钥，开通了文字识别就能用）
[[nodiscard]] HttpRequest tencent_ocr_request(const TranslateSettings& tencent, bool accurate,
                                              const QByteArray& png_base64, qint64 timestamp);
[[nodiscard]] OcrLines parse_tencent_ocr(int http_status, const QByteArray& body);

// 百度智能云文字识别：先用 API Key、Secret Key 换访问令牌（access_token，30 天有效），
// 再调高精度含位置版（accurate）或标准含位置版（general）
[[nodiscard]] HttpRequest baidu_token_request(const QString& api_key, const QString& secret_key);
// 成功时返回令牌和有效期（秒）
[[nodiscard]] std::expected<std::pair<QString, qint64>, QString> parse_baidu_token(int http_status,
                                                                                const QByteArray& body);
[[nodiscard]] HttpRequest baidu_ocr_request(const QString& access_token, bool accurate, const QByteArray& png_base64);
// token_expired 不为空时，令牌失效（要换个新的再试）写回 true
[[nodiscard]] OcrLines parse_baidu_ocr(int http_status, const QByteArray& body, bool* token_expired);

// 大模型识图（OpenAI 兼容接口，要选能看图的模型）：要求按图里原来的行输出纯文本。结果没有位置信息
[[nodiscard]] HttpRequest llm_ocr_request(const OcrSettings& settings, const QByteArray& png_base64);
[[nodiscard]] OcrLines parse_llm_ocr(int http_status, const QByteArray& body);

// 一次云端识字：把切好的几段图依次发出去（按各家的频率限制间隔），结果合并好、坐标换算回原图，
// 通过回调交回，然后本对象自行销毁。在界面线程里使用
class CloudOcr : public QObject {
    Q_OBJECT

public:
    using Done = std::function<void(const OcrLines& result)>;

    CloudOcr(AppSettings settings, std::vector<OcrUpload> uploads, Done done, QObject* parent = nullptr);

    CloudOcr(const CloudOcr&) = delete;
    CloudOcr& operator=(const CloudOcr&) = delete;

    void start();

private:
    using Handler = std::function<void(int http_status, const QByteArray& body)>;

    void next();
    void send(const HttpRequest& request, int timeout_ms, Handler handler);
    // 这一段识别完了：坐标换算回原图，只收中心落在这段负责区间里的行，然后隔一会儿发下一段
    void collect(const std::vector<TextLine>& lines, int interval_ms);
    void finish(const OcrLines& result);

    QNetworkAccessManager network_;
    AppSettings settings_;
    std::vector<OcrUpload> uploads_;
    Done done_;
    std::size_t index_ = 0;
    std::vector<TextLine> lines_;
    bool token_retried_ = false;  // 百度的令牌失效后已经重新换过一次（再失效就报错，不无限重试）
    bool finished_ = false;
};

}  // namespace mp::ui
