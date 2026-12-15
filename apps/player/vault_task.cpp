#include "vault_task.h"

#include <chrono>
#include <exception>
#include <utility>

namespace mp::ui {

namespace {
// 进度最多每 100 毫秒报一次：加密时每 64 KB 回调一次，全报给界面会把事件队列塞满
constexpr auto kReportInterval = std::chrono::milliseconds(100);
}  // namespace

FileTask::FileTask(QObject* parent) : QObject(parent) {}

FileTask::~FileTask() {
    if (cancel_) {
        cancel_->store(true);
    }
    if (thread_.joinable()) {
        thread_.join();  // 已经投递但还没处理的进度、结果事件会随本对象一起被丢弃
    }
}

void FileTask::start(Work work) {
    if (thread_.joinable()) {
        thread_.join();  // 上一项已经报告结束，这里立即返回
    }
    cancel_ = std::make_shared<std::atomic<bool>>(false);
    running_ = true;
    thread_ = std::thread([this, work = std::move(work), cancel = cancel_] {
        auto last = std::chrono::steady_clock::now() - kReportInterval;
        const crypto::ProgressCallback report = [this, &last, &cancel](std::uint64_t done, std::uint64_t total) {
            const auto now = std::chrono::steady_clock::now();
            if (now - last >= kReportInterval || done == total) {
                last = now;
                QMetaObject::invokeMethod(
                    this,
                    [this, done, total] { emit progress(static_cast<qint64>(done), static_cast<qint64>(total)); },
                    Qt::QueuedConnection);
            }
            return !cancel->load();
        };
        bool canceled = false;
        QString error;
        try {
            canceled = work(report) == crypto::TransformResult::Canceled;
        } catch (const std::exception& e) {
            error = QString::fromUtf8(e.what());
        } catch (...) {
            error = QStringLiteral("未知错误");  // 异常不能逃出线程函数，否则整个程序直接终止
        }
        QMetaObject::invokeMethod(
            this,
            [this, canceled, error] {
                running_ = false;
                emit finished(canceled, error);
            },
            Qt::QueuedConnection);
    });
}

void FileTask::cancel() {
    if (cancel_) {
        cancel_->store(true);
    }
}

}  // namespace mp::ui
