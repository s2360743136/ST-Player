#include "recording_controller.h"

#include <QAction>
#include <QDir>
#include <QFileInfo>
#include <QMainWindow>
#include <QMessageBox>
#include <QProcess>
#include <QPushButton>

#include <exception>

#include "core/log.h"
#include "core/time_format.h"
#include "global_hotkey.h"
#include "icons.h"
#include "image_io.h"
#include "recorder/recorder.h"
#include "recording_bar.h"
#include "tray_icon.h"

namespace mp::ui {

namespace {

constexpr int kStatusIntervalMs = 500;   // 状态条、托盘提示的刷新间隔

QString time_text(double seconds) { return QString::fromStdString(format_duration(seconds)); }

}  // namespace

RecordingController::RecordingController(QMainWindow* window, RecordingBar* bar, TrayIcon* tray)
    : QObject(window), window_(window), bar_(bar), tray_(tray) {
    record_screen_action_ = new QAction(make_icon(Icon::Screen), QStringLiteral("录制屏幕(&S)…"), this);
    record_screen_action_->setShortcut(QKeySequence(QStringLiteral("Ctrl+Shift+R")));
    connect(record_screen_action_, &QAction::triggered, this, [this] { show_dialog(RecordDialog::Mode::Screen); });

    record_audio_action_ = new QAction(make_icon(Icon::Microphone), QStringLiteral("录制声音(&A)…"), this);
    record_audio_action_->setShortcut(QKeySequence(QStringLiteral("Ctrl+Shift+A")));
    connect(record_audio_action_, &QAction::triggered, this, [this] { show_dialog(RecordDialog::Mode::Audio); });

    stop_action_ = new QAction(make_icon(Icon::Stop), QStringLiteral("停止录制(&T)"), this);
    // 录制中这个组合键注册成全局热键；菜单里显示出来方便记
    stop_action_->setShortcut(QKeySequence(QStringLiteral("Ctrl+Alt+R")));
    connect(stop_action_, &QAction::triggered, this, [this] { stop(true); });
    for (QAction* action : {record_screen_action_, record_audio_action_, stop_action_}) {
        window_->addAction(action);  // 窗口里按快捷键也有效
    }

    // 停止录制的全局快捷键只在录制中注册：平时不占着这个组合键，别的程序照样能用
    hotkey_ = new GlobalHotkey(this);
    hotkey_->set_enabled(false);
    hotkey_->set_shortcut(stop_action_->shortcut());
    connect(hotkey_, &GlobalHotkey::activated, this, [this] { stop(true); });

    status_timer_.setInterval(kStatusIntervalMs);
    connect(&status_timer_, &QTimer::timeout, this, &RecordingController::update_status);
    connect(bar_, &RecordingBar::stop_requested, this, [this] { stop(true); });
    update_actions();
}

RecordingController::~RecordingController() { stop(false); }

void RecordingController::show_dialog(RecordDialog::Mode mode) {
    if (recorder_) {
        return;
    }
    RecordDialog dialog(mode, window_);
    if (dialog.exec() == QDialog::Accepted) {
        start(dialog.options(), dialog.minimize_on_start());
    }
}

void RecordingController::start(const RecordOptions& options, bool minimize) {
    try {
        recorder_ = std::make_unique<Recorder>(options);
        recorder_->start();
    } catch (const std::exception& e) {
        recorder_.reset();
        QMessageBox::warning(window_, QStringLiteral("无法开始录制"), QString::fromStdString(e.what()));
        return;
    }

    // 状态条文字：画面尺寸、帧率 / 格式，声音来源
    QStringList parts;
    if (options.record_screen) {
        const RecordStats stats = recorder_->stats();
        parts << QStringLiteral("%1×%2").arg(stats.width).arg(stats.height)
              << QStringLiteral("%1 帧/秒").arg(options.fps);
    } else {
        parts << QString::fromLatin1(file_extension(options.audio_format)).toUpper();
    }
    QStringList sources;
    if (options.system_audio) {
        sources << QStringLiteral("系统声音");
    }
    if (options.microphone) {
        sources << QStringLiteral("麦克风");
    }
    parts << (sources.isEmpty() ? QStringLiteral("无声音") : sources.join(QStringLiteral(" + ")));
    bar_->start(options.record_screen ? QStringLiteral("正在录屏") : QStringLiteral("正在录音"),
                parts.join(QStringLiteral(" · ")));

    status_timer_.start();
    hotkey_->set_enabled(true);
    if (tray_ != nullptr) {
        tray_->set_recording(true);  // 托盘图标换成带红点的，不常驻时也在录制期间显示出来
    }
    update_actions();
    emit recording_changed(true);

    if (minimize) {
        minimized_ = true;
        window_->showMinimized();
        if (tray_ != nullptr) {
            tray_->show_message(QStringLiteral("开始录制"), QStringLiteral("按 Ctrl+Alt+R，或右键托盘图标停止录制"));
        }
    }
}

void RecordingController::stop(bool show_result_dialog) {
    if (!recorder_) {
        return;
    }
    status_timer_.stop();
    QString error;
    try {
        recorder_->stop();  // 等编码器把缓存写完，通常不到一秒
    } catch (const std::exception& e) {
        error = QString::fromStdString(e.what());
    }
    if (error.isEmpty()) {
        error = QString::fromStdString(recorder_->error());
    }
    const RecordStats stats = recorder_->stats();
    const QString path = QString::fromStdString(recorder_->options().output_path);
    recorder_.reset();

    bar_->stop();
    hotkey_->set_enabled(false);
    if (tray_ != nullptr) {
        tray_->set_recording(false);
    }
    update_actions();
    emit recording_changed(false);
    restore_window();
    if (show_result_dialog) {
        show_result(path, stats, error);
    }
}

void RecordingController::update_status() {
    if (!recorder_) {
        return;
    }
    const RecordStats stats = recorder_->stats();
    bar_->update_stats(stats.seconds, stats.bytes);
    if (tray_ != nullptr) {
        tray_->set_tooltip(QStringLiteral("正在录制 %1（Ctrl+Alt+R 停止）").arg(time_text(stats.seconds)));
    }
    if (!recorder_->error().empty()) {
        stop(true);  // 后台出错（如麦克风被拔掉）：停止并告诉用户原因
    }
}

void RecordingController::show_result(const QString& path, const RecordStats& stats, const QString& error) {
    const QFileInfo file(path);
    QString text;
    if (!error.isEmpty()) {
        text = QStringLiteral("录制过程中出错，已停止：\n%1\n\n").arg(error);
    }
    if (file.exists()) {
        text += QStringLiteral("已保存到：\n%1\n\n时长 %2，大小 %3")
                    .arg(QDir::toNativeSeparators(path), time_text(stats.seconds), format_bytes(file.size()));
        if (stats.dropped > 0 && stats.frames > 0) {
            text += QStringLiteral("\n有 %1 帧画面来不及处理被跳过，电脑较忙时可以试试降低帧率或画质").arg(stats.dropped);
        }
    }

    QMessageBox box(error.isEmpty() ? QMessageBox::Information : QMessageBox::Warning,
                    error.isEmpty() ? QStringLiteral("录制完成") : QStringLiteral("录制出错"), text,
                    QMessageBox::NoButton, window_);
    QPushButton* play = nullptr;
    QPushButton* folder = nullptr;
    if (file.exists()) {
        // primary 属性要在交给对话框之前设好，样式表才会生效
        play = new QPushButton(QStringLiteral("播放"), &box);
        play->setProperty("primary", true);
        box.addButton(play, QMessageBox::AcceptRole);
        folder = new QPushButton(QStringLiteral("打开所在文件夹"), &box);
        box.addButton(folder, QMessageBox::ActionRole);
        box.setDefaultButton(play);
    }
    box.addButton(QStringLiteral("关闭"), QMessageBox::RejectRole);
    box.exec();
    if (play != nullptr && box.clickedButton() == play) {
        emit play_requested(path);
    } else if (folder != nullptr && box.clickedButton() == folder) {
        reveal_in_explorer(path);
    }
}

void RecordingController::restore_window() {
    if (window_->isMinimized() || minimized_) {
        minimized_ = false;
        window_->showNormal();
    }
    window_->raise();
    window_->activateWindow();
}

void RecordingController::update_actions() {
    const bool active = recorder_ != nullptr;
    record_screen_action_->setEnabled(!active);
    record_audio_action_->setEnabled(!active);
    stop_action_->setEnabled(active);
}

}  // namespace mp::ui
