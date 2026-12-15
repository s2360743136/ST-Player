#include "gif_capture.h"

#include <QApplication>
#include <QClipboard>
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QMimeData>
#include <QMovie>
#include <QPushButton>
#include <QUrl>
#include <QVBoxLayout>

#include <algorithm>
#include <exception>
#include <utility>

#include "core/time_format.h"
#include "image_io.h"
#include "recorder/gif_recorder.h"
#include "recording_bar.h"
#include "region_frame.h"
#include "screen_snapshot.h"
#include "theme.h"

namespace mp::ui {

namespace {

constexpr int kStatusIntervalMs = 200;  // 状态条每 200 毫秒刷新一次时长和大小
constexpr int kMaxGifSeconds = 120;     // 最长录 2 分钟：GIF 再长就没法发也没法看了
constexpr int kPreviewWidth = 480;      // 结果窗口里预览动画的最大尺寸（逻辑像素）
constexpr int kPreviewHeight = 320;

QString time_text(double seconds) { return QString::fromStdString(format_duration(seconds)); }

}  // namespace

GifCaptureController::GifCaptureController(const QRect& region, QString path, int fps, bool cursor, QObject* parent)
    : QObject(parent), region_(region), path_(std::move(path)), fps_(fps), cursor_(cursor) {
    timer_.setInterval(kStatusIntervalMs);
    connect(&timer_, &QTimer::timeout, this, &GifCaptureController::tick);
}

GifCaptureController::~GifCaptureController() {
    if (recorder_) {
        recorder_->stop();  // 程序退出时还在录：把文件写完整
    }
    delete frame_.data();
    delete panel_.data();
}

QString GifCaptureController::start() {
    GifRecordOptions options;
    options.output_path = QDir::toNativeSeparators(path_).toStdString();
    options.left = region_.x();
    options.top = region_.y();
    options.width = region_.width();
    options.height = region_.height();
    options.fps = fps_;
    options.draw_cursor = cursor_;
    options.max_seconds = kMaxGifSeconds;
    try {
        recorder_ = std::make_unique<GifRecorder>(std::move(options));
    } catch (const std::exception& e) {
        return QString::fromStdString(e.what());
    }
    frame_ = new RegionFrame(region_, theme::kRecord);
    exclude_from_capture(frame_);
    frame_->show();
    build_panel();
    recorder_->start();
    timer_.start();
    tick();
    return {};
}

void GifCaptureController::build_panel() {
    auto* panel = new QFrame(nullptr, Qt::Window | Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint | Qt::Tool);
    panel->setObjectName(QStringLiteral("capturePanel"));
    panel->setAttribute(Qt::WA_ShowWithoutActivating);  // 不抢焦点：要录的程序还得照常操作
    auto* layout = new QHBoxLayout(panel);
    layout->setContentsMargins(12, 8, 10, 8);
    layout->setSpacing(10);
    auto* dot = new QLabel(QStringLiteral("●"), panel);
    dot->setStyleSheet(QStringLiteral("color: %1;").arg(theme::kRecord.name()));
    layout->addWidget(dot);
    status_ = new QLabel(panel);
    status_->setMinimumWidth(150);
    layout->addWidget(status_);
    auto* stop = new QPushButton(QStringLiteral("停止"), panel);
    stop->setObjectName(QStringLiteral("stopRecordButton"));  // 和录屏状态条的停止按钮同一个红色样式
    stop->setToolTip(QStringLiteral("停止录制（再按一次「录制 GIF」快捷键也行）"));
    connect(stop, &QPushButton::clicked, this, &GifCaptureController::stop);
    auto* cancel = new QPushButton(QStringLiteral("取消"), panel);
    cancel->setToolTip(QStringLiteral("不要了：停止并删掉这个 GIF"));
    connect(cancel, &QPushButton::clicked, this, &GifCaptureController::cancel);
    layout->addWidget(stop);
    layout->addWidget(cancel);

    panel->setScreen(screen_at_physical(region_.center()));
    panel->adjustSize();
    panel->move(place_beside(region_, panel->size()));
    exclude_from_capture(panel);  // 就算只能摆在选区里，也不会被录进去
    panel->show();
    panel_ = panel;
}

void GifCaptureController::tick() {
    if (!recorder_ || done_) {
        return;
    }
    const GifRecordStats stats = recorder_->stats();
    status_->setText(QStringLiteral("录制 GIF　%1　%2").arg(time_text(stats.seconds), format_bytes(stats.bytes)));
    if (!recorder_->running()) {
        finish(true);  // 到了时长上限，或者写文件出错，录制线程自己停了
    }
}

void GifCaptureController::stop() { finish(true); }

void GifCaptureController::cancel() { finish(false); }

void GifCaptureController::finish(bool keep) {
    if (done_ || !recorder_) {
        return;
    }
    done_ = true;
    timer_.stop();
    recorder_->stop();  // 等编码线程写完文件尾，通常几十毫秒
    const GifRecordStats stats = recorder_->stats();
    const QString error = QString::fromStdString(recorder_->error());
    recorder_.reset();
    if (frame_) {
        frame_->hide();
    }
    if (panel_) {
        panel_->hide();
    }
    if (keep) {
        emit finished(path_, stats.seconds, QFileInfo(path_).size(), stats.frames, error);
    } else {
        QFile::remove(path_);  // 刚录的、用户说不要了的文件
        emit finished(QString(), stats.seconds, 0, stats.frames, QString());
    }
    deleteLater();
}

// ============================================================================
// GifResultDialog
// ============================================================================

GifResultDialog::GifResultDialog(const QString& path, double seconds, int frames, const QString& error, QWidget* parent)
    : QDialog(parent) {
    setAttribute(Qt::WA_DeleteOnClose);
    setWindowTitle(error.isEmpty() ? QStringLiteral("GIF 录制完成") : QStringLiteral("GIF 录制出错"));
    setWindowFlag(Qt::WindowStaysOnTopHint);  // 播放器可能缩在托盘里，结果窗口自己置顶
    setWindowFlag(Qt::WindowContextHelpButtonHint, false);

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(18, 16, 18, 14);
    layout->setSpacing(10);

    const QFileInfo file(path);
    auto* preview = new QLabel(this);
    preview->setAlignment(Qt::AlignCenter);
    movie_ = new QMovie(path, QByteArray(), this);
    if (movie_->isValid()) {
        // 按比例缩小到预览框里（放大不要：小 GIF 放大了反而糊）
        movie_->jumpToFrame(0);
        QSize size = movie_->currentImage().size() / std::max(1.0, devicePixelRatioF());
        if (size.width() > kPreviewWidth || size.height() > kPreviewHeight) {
            size.scale(kPreviewWidth, kPreviewHeight, Qt::KeepAspectRatio);
        }
        // QLabel 按 1 倍像素比画动画帧：缩放尺寸直接给逻辑大小（高分屏上略软，预览够用）
        movie_->setScaledSize(size);
        preview->setFixedSize(size);
        preview->setMovie(movie_);
        movie_->start();
        layout->addWidget(preview, 0, Qt::AlignHCenter);
    }

    QString text;
    if (!error.isEmpty()) {
        text = QStringLiteral("录制过程中出错，已停止：%1\n").arg(error);
    }
    text += QStringLiteral("时长 %1 · %2 帧 · %3\n已保存到：%4")
                .arg(time_text(seconds))
                .arg(frames)
                .arg(format_bytes(file.size()), QDir::toNativeSeparators(path));
    auto* info = new QLabel(text, this);
    info->setWordWrap(true);
    info->setTextInteractionFlags(Qt::TextSelectableByMouse);
    layout->addWidget(info);

    auto* buttons = new QDialogButtonBox(this);
    auto* copy = new QPushButton(QStringLiteral("复制文件"), this);
    copy->setProperty("primary", true);  // 交给按钮栏之前设好，样式表才能匹配上
    copy->setToolTip(QStringLiteral("复制后可以直接粘贴到微信、QQ 聊天框或文件夹里"));
    auto* folder = new QPushButton(QStringLiteral("打开所在文件夹"), this);
    auto* play = new QPushButton(QStringLiteral("用播放器打开"), this);
    buttons->addButton(copy, QDialogButtonBox::ActionRole);
    buttons->addButton(folder, QDialogButtonBox::ActionRole);
    buttons->addButton(play, QDialogButtonBox::ActionRole);
    buttons->addButton(QStringLiteral("关闭"), QDialogButtonBox::RejectRole);
    copy->setDefault(true);
    connect(copy, &QPushButton::clicked, this, [path, copy] {
        // 以"文件"的形式放进剪贴板（和在资源管理器里按 Ctrl+C 一样），聊天软件粘贴时发的是动图本身
        auto* mime = new QMimeData();
        mime->setUrls({QUrl::fromLocalFile(path)});
        QApplication::clipboard()->setMimeData(mime);
        copy->setText(QStringLiteral("已复制"));
    });
    connect(folder, &QPushButton::clicked, this, [path] { reveal_in_explorer(path); });
    connect(play, &QPushButton::clicked, this, [this, path] {
        emit play_requested(path);
        accept();
    });
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    layout->addWidget(buttons);
}

}  // namespace mp::ui
