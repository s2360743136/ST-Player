#pragma once

#include <QStringList>
#include <QWidget>

class QLabel;
class QVBoxLayout;

namespace mp::ui {

// 没打开文件时显示的起始页：大图标 + 打开按钮 + 最近播放列表
class StartPage : public QWidget {
    Q_OBJECT

public:
    explicit StartPage(QWidget* parent = nullptr);

    // 最近播放的文件/URL，最新的在前；只显示前几个
    void set_recent(const QStringList& sources);

protected:
    void resizeEvent(QResizeEvent* event) override;

signals:
    void open_file_requested();
    void open_url_requested();
    void record_screen_requested();
    void record_audio_requested();
    void screenshot_requested();
    void source_requested(const QString& source);

private:
    // 窗口太矮（如顶部出现了录制状态条）时先藏起"最近播放"，免得和按钮挤在一起
    void update_recent_visibility();

    QWidget* recent_box_ = nullptr;
    QVBoxLayout* recent_list_ = nullptr;
    bool has_recent_ = false;
};

// 播放纯音频时代替画面显示：音符图标 + 标题 + 艺术家/格式
class AudioPage : public QWidget {
    Q_OBJECT

public:
    explicit AudioPage(QWidget* parent = nullptr);

    void set_media(const QString& title, const QString& subtitle);

private:
    QLabel* title_ = nullptr;
    QLabel* subtitle_ = nullptr;
};

}  // namespace mp::ui
