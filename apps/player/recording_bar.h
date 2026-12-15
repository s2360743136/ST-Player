#pragma once

#include <QFrame>
#include <QPixmap>
#include <QTimer>

class QLabel;

namespace mp::ui {

// 录制中显示在窗口顶部的红色状态条：闪烁的红点、已录时长、文件大小、停止按钮
class RecordingBar : public QFrame {
    Q_OBJECT

public:
    explicit RecordingBar(QWidget* parent = nullptr);

    // title 如"正在录屏"，detail 如"2560×1440 · 30 帧/秒 · 系统声音"
    void start(const QString& title, const QString& detail);
    void update_stats(double seconds, qint64 bytes);
    void stop();

signals:
    void stop_requested();

private:
    QLabel* dot_ = nullptr;
    QLabel* title_ = nullptr;
    QLabel* time_ = nullptr;
    QLabel* detail_ = nullptr;
    QLabel* size_ = nullptr;
    QTimer blink_timer_;
    bool dot_lit_ = true;
    QPixmap dot_on_;
    QPixmap dot_off_;
};

// 字节数 -> "12.3 MB" 这样的文字
[[nodiscard]] QString format_bytes(qint64 bytes);

}  // namespace mp::ui
