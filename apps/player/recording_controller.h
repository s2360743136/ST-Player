#pragma once

#include <QObject>
#include <QString>
#include <QTimer>

#include <memory>

#include "record_dialog.h"

class QAction;
class QMainWindow;

namespace mp {
class Recorder;
struct RecordStats;
}  // namespace mp

namespace mp::ui {

class GlobalHotkey;
class RecordingBar;
class TrayIcon;

// 录屏 / 录音的界面流程：设置对话框 → 开始 → 状态条 + 托盘图标 + 全局快捷键 → 停止 → 结果对话框。
// 主窗口只负责把这里的 QAction 放进菜单、按钮里。
class RecordingController : public QObject {
    Q_OBJECT

public:
    // window：对话框的父窗口，也是"开始后最小化"的对象；bar：窗口顶部的录制状态条；
    // tray：主窗口的托盘图标（录制中显示红点和时长），没有通知区域时为空
    RecordingController(QMainWindow* window, RecordingBar* bar, TrayIcon* tray);
    ~RecordingController() override;  // 还在录就停止并写完文件（不弹结果框）

    RecordingController(const RecordingController&) = delete;
    RecordingController& operator=(const RecordingController&) = delete;

    [[nodiscard]] QAction* record_screen_action() const noexcept { return record_screen_action_; }
    [[nodiscard]] QAction* record_audio_action() const noexcept { return record_audio_action_; }
    [[nodiscard]] QAction* stop_action() const noexcept { return stop_action_; }
    [[nodiscard]] bool recording() const noexcept { return recorder_ != nullptr; }

    void show_dialog(RecordDialog::Mode mode);
    // 停止并写完文件；show_result 为 true 时弹出"录制完成"对话框
    void stop(bool show_result = true);

signals:
    void recording_changed(bool recording);
    // 结果对话框里点了"播放"
    void play_requested(const QString& path);

private:
    void start(const RecordOptions& options, bool minimize);
    void update_status();
    void show_result(const QString& path, const RecordStats& stats, const QString& error);
    void restore_window();
    void update_actions();

    QMainWindow* window_;
    RecordingBar* bar_;
    TrayIcon* tray_;
    std::unique_ptr<Recorder> recorder_;
    QTimer status_timer_;
    GlobalHotkey* hotkey_ = nullptr;
    bool minimized_ = false;  // 开始录制时把窗口最小化了，结束后要恢复

    QAction* record_screen_action_ = nullptr;
    QAction* record_audio_action_ = nullptr;
    QAction* stop_action_ = nullptr;
};

}  // namespace mp::ui
