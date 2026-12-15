#pragma once

#include <QImage>
#include <QObject>
#include <QRectF>
#include <QString>

#include <atomic>
#include <expected>
#include <functional>
#include <memory>
#include <thread>
#include <vector>

#include "app_settings.h"

namespace mp::ui {

// 识别出的一行（或合并后的一段）文字，box 是它在原图里的位置（像素）；没有位置信息时为空
struct TextLine {
    QString text;
    QRectF box;
    qreal line_height = 0.0;  // 每行的平均高度（像素）：译文盖回原图时按它定字号；0 表示不知道
};

// 一次识字的结果
struct OcrOutcome {
    std::vector<TextLine> lines;
    QString engine;  // 实际用的引擎，如"腾讯云文字识别"
    QString notice;  // 云端识字失败、改用 Windows 自带识别时的说明；正常时为空
};

// 识别文字：按设置用 Windows 自带的离线引擎，或者腾讯云、百度、大模型这些云端服务。
// 耗时的部分（本地识别、大图编码）放在工作线程里，云端请求在界面线程里异步发，结果都回到界面线程。
// 长截图这种又高又窄的图竖着切成几段分别识别再合起来（整张缩到引擎上限以内的话字太小认不出）；
// 返回的坐标都已换算回原图
class OcrService : public QObject {
    Q_OBJECT

public:
    using Result = std::expected<OcrOutcome, QString>;
    using Callback = std::function<void(const Result&)>;

    explicit OcrService(QObject* parent = nullptr);
    ~OcrService() override;  // 等所有识别线程结束

    OcrService(const OcrService&) = delete;
    OcrService& operator=(const OcrService&) = delete;

    // 用设置里选的引擎识别 image；云端失败时自动改用 Windows 自带识别（结果里带说明）。
    // context 被删掉（如结果窗口已经关了）后不再回调
    void recognize(const QImage& image, QObject* context, Callback callback);
    // 指定设置识别（设置对话框里"测试一下"用）。fallback 为 false 时云端失败直接报错，不改用本地识别
    void recognize(const QImage& image, const AppSettings& settings, bool fallback, QObject* context, Callback callback);

private:
    struct Job {
        std::thread thread;
        std::shared_ptr<std::atomic<bool>> done;  // 线程跑完时置位
    };
    void reap();  // 回收已经跑完的线程
    void run_windows(const QImage& image, const QString& language, const QString& notice, QObject* context,
                     Callback callback);
    void run_cloud(const QImage& image, const AppSettings& settings, bool fallback, QObject* context, Callback callback);

    std::vector<Job> jobs_;
};

// 把识别出的行整理成段落：折行的正文合并成一段（规则见 core/ocr_text.h 的 group_ocr_paragraphs），
// 每段的文字按中英文规则拼好，box 是这几行的外接矩形。没有位置信息的行（大模型识图）原样各成一段
[[nodiscard]] std::vector<TextLine> group_paragraphs(const std::vector<TextLine>& lines);

// 各行文字用换行连起来
[[nodiscard]] QString lines_text(const std::vector<TextLine>& lines);

}  // namespace mp::ui
