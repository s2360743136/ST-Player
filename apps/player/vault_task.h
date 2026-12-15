#pragma once

#include <QObject>
#include <QString>

#include <atomic>
#include <functional>
#include <memory>
#include <thread>

#include "crypto/stpenc.h"

namespace mp::ui {

// 在后台线程里处理文件（加密、解密另存为）：几个 GB 的视频要好一会儿，不能卡住界面。
// 进度和结果回到界面线程。对象销毁时还没做完就取消并等它停下（加解密都是先写临时文件，不会留下半个文件）
class FileTask : public QObject {
    Q_OBJECT

public:
    // 实际干活的函数：在后台线程里调用，定期调 report 报进度，report 返回 false 时要尽快停下
    using Work = std::function<crypto::TransformResult(const crypto::ProgressCallback& report)>;

    explicit FileTask(QObject* parent = nullptr);
    ~FileTask() override;

    FileTask(const FileTask&) = delete;
    FileTask& operator=(const FileTask&) = delete;

    // 开始一项工作（上一项必须已经结束）
    void start(Work work);
    void cancel();
    [[nodiscard]] bool running() const noexcept { return running_; }

signals:
    void progress(qint64 done, qint64 total);
    // 结束：canceled 是用户取消的；error 非空表示失败（说明是中文）
    void finished(bool canceled, const QString& error);

private:
    std::thread thread_;
    std::shared_ptr<std::atomic<bool>> cancel_;
    bool running_ = false;
};

}  // namespace mp::ui
