#pragma once

#include <QSlider>

#include <functional>

class QLabel;

namespace mp::ui {

// 扁平风格的滑块，进度条和音量条共用：
// - 平时是一条细轨道，鼠标悬停时变粗并出现圆形手柄
// - 点到哪就跳到哪（QSlider 默认点一下只挪一页），可以拖动
// - 可选：悬停时显示提示文字（进度条用来显示鼠标处对应的时间）
class FlatSlider : public QSlider {
    Q_OBJECT

public:
    explicit FlatSlider(QWidget* parent = nullptr);

    // 悬停提示的文字生成函数，参数为鼠标处对应的值；不设置则不显示
    void set_hover_text(std::function<QString(int value)> formatter);
    // 是否响应滚轮。进度条关掉（滚轮留给音量），音量条打开
    void set_wheel_enabled(bool enabled) { wheel_enabled_ = enabled; }
    // 缓存到哪了（和 value 同一个单位）：在轨道上画一段比底色亮的，像视频网站的缓存进度。小于 0 表示不画
    void set_buffered(int value);

    [[nodiscard]] bool dragging() const noexcept { return dragging_; }

    [[nodiscard]] QSize sizeHint() const override;
    [[nodiscard]] QSize minimumSizeHint() const override;

signals:
    // 点击或拖动结束时发出（进度条在这时才真正跳转，拖动过程中只预览）
    void released(int value);

protected:
    void paintEvent(QPaintEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void wheelEvent(QWheelEvent* event) override;
    void enterEvent(QEnterEvent* event) override;
    void leaveEvent(QEvent* event) override;
    void hideEvent(QHideEvent* event) override;

private:
    [[nodiscard]] QRectF track_rect() const;  // 轨道区域，两端各留出半个手柄宽
    [[nodiscard]] int value_at(qreal x) const;
    [[nodiscard]] qreal position_of(int value) const;
    void show_hover_text(qreal x);
    void hide_hover_text();

    std::function<QString(int)> hover_text_;
    // 悬停提示气泡。不用 QToolTip：它在 Windows 上会被放到鼠标指针下方、正好盖住鼠标，
    // 滑块随即收到"离开"事件把它关掉，结果一直闪不出来。
    // 这里用主窗口的子控件，对鼠标透明，显示在滑块正上方。
    QLabel* tip_ = nullptr;
    bool wheel_enabled_ = true;
    int buffered_ = -1;  // 缓存到哪（同 value 的单位），-1 不画
    bool dragging_ = false;
    bool hovered_ = false;
    qreal hover_x_ = -1.0;  // 鼠标横坐标，不在控件上时为 -1
};

}  // namespace mp::ui
