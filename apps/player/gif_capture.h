#pragma once

#include <QDialog>
#include <QObject>
#include <QPointer>
#include <QRect>
#include <QString>
#include <QTimer>

#include <memory>

class QLabel;
class QMovie;

namespace mp {
class GifRecorder;
}

namespace mp::ui {

class RegionFrame;

// 录制 GIF 的界面流程：选区外面套一圈红色虚线框，旁边一个小状态条（录了多久、多大，"停止""取消"按钮），
// 两者都不会被录进画面。停止后弹出结果窗口。
class GifCaptureController : public QObject {
    Q_OBJECT

public:
    // region：录制区域（物理像素）；path：保存到哪；fps、cursor：帧率、是否录鼠标指针
    GifCaptureController(const QRect& region, QString path, int fps, bool cursor, QObject* parent = nullptr);
    ~GifCaptureController() override;  // 还在录就停止（文件照样写完整）

    GifCaptureController(const GifCaptureController&) = delete;
    GifCaptureController& operator=(const GifCaptureController&) = delete;

    // 开始录制。失败（如建不了文件）返回原因，成功返回空字符串
    [[nodiscard]] QString start();
    // 停止并出结果
    void stop();
    // 停止并删掉录了一半的文件
    void cancel();

signals:
    // 录完了：path 是 GIF 文件（取消时为空），error 是录制中途出的错（没出错为空）。之后本对象自行销毁
    void finished(const QString& path, double seconds, qint64 bytes, int frames, const QString& error);

private:
    void build_panel();
    void tick();
    void finish(bool keep);

    QRect region_;
    QString path_;
    int fps_;
    bool cursor_;
    std::unique_ptr<GifRecorder> recorder_;
    QTimer timer_;
    QPointer<RegionFrame> frame_;
    QPointer<QWidget> panel_;
    QLabel* status_ = nullptr;
    bool done_ = false;
};

// GIF 录制完成的窗口：动画预览、时长和大小，以及"复制文件""打开所在文件夹""用播放器打开"
class GifResultDialog : public QDialog {
    Q_OBJECT

public:
    GifResultDialog(const QString& path, double seconds, int frames, const QString& error, QWidget* parent = nullptr);

signals:
    void play_requested(const QString& path);

private:
    QMovie* movie_ = nullptr;
};

}  // namespace mp::ui
