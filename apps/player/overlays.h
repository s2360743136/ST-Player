#pragma once

#include <QTimer>
#include <QWidget>

namespace mp::ui {

// 画面左上角的短暂提示（"音量 80%"、"快进 10 秒"），几秒后自动消失。
// 叠在视频上方，不拦截鼠标。
class OsdLabel : public QWidget {
    Q_OBJECT

public:
    explicit OsdLabel(QWidget* parent = nullptr);

    void show_message(const QString& text, int duration_ms = 1500);

    [[nodiscard]] QSize sizeHint() const override;

protected:
    void paintEvent(QPaintEvent* event) override;

private:
    QString text_;
    QTimer hide_timer_;
};

// 画面中央的"正在打开…" / "正在缓冲…"：转圈动画 + 标题 + 一行说明
class StatusOverlay : public QWidget {
    Q_OBJECT

public:
    explicit StatusOverlay(QWidget* parent = nullptr);

    void show_status(const QString& text, const QString& detail = {});
    void hide_status();
    // 标题下面用主色写的网速（"1.2 MB/s"）；空字符串就不写。藏起来时清掉
    void set_speed(const QString& speed);

    [[nodiscard]] QSize sizeHint() const override;

protected:
    void paintEvent(QPaintEvent* event) override;

private:
    QString text_;
    QString detail_;
    QString speed_;
    QTimer spin_timer_;
    int angle_ = 0;  // 转圈动画当前角度
};

// 小屏摸鱼模式收起底栏时贴最底边显示的 2px 极细进度线（鼠标穿透，不遮挡字幕）
class MiniProgressLine : public QWidget {
    Q_OBJECT

public:
    explicit MiniProgressLine(QWidget* parent = nullptr);

    void set_progress(double ratio);
    void set_buffered(double ratio);

protected:
    void paintEvent(QPaintEvent* event) override;

private:
    double progress_ = 0.0;
    double buffered_ = 0.0;
};

}  // namespace mp::ui
