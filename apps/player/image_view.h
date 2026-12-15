#pragma once

#include <QImage>
#include <QPointF>
#include <QTimer>
#include <QWidget>

#include <memory>

class QIODevice;
class QMovie;

namespace mp::ui {

// 看图区域：显示一张图片（或 GIF 动图），滚轮缩放、拖动查看、旋转。
// 缩放比例按"图片像素 : 屏幕物理像素"算：100% 就是一个图片像素占一个屏幕像素，高 DPI 屏上也不会被放大糊掉。
// 新打开的图默认"适应窗口"：大图缩小到正好放进窗口，小图按原始大小居中，不硬放大。
class ImageView : public QWidget {
    Q_OBJECT

public:
    explicit ImageView(QWidget* parent = nullptr);
    ~ImageView() override;

    ImageView(const ImageView&) = delete;
    ImageView& operator=(const ImageView&) = delete;

    // 显示一张静态图
    void set_image(const QImage& image);
    // 显示动图。device 里是动图数据（文件，或解密后放在内存里的数据），由这里接管直到换图。
    // 读不出动画（坏文件、其实只有一帧）时返回 false，调用方改用 set_image 显示静态图
    bool set_animation(std::unique_ptr<QIODevice> device);
    void clear();

    [[nodiscard]] bool has_image() const { return !rotated_.isNull(); }
    [[nodiscard]] bool animated() const { return movie_ != nullptr; }
    [[nodiscard]] QSize image_size() const { return source_.size(); }  // 原图尺寸，不受旋转影响
    // 当前显示的这一帧，已经按旋转转好（复制、标注用）
    [[nodiscard]] QImage displayed_image() const { return rotated_; }
    [[nodiscard]] double zoom() const { return zoom_; }

    void zoom_in();
    void zoom_out();
    void fit_to_window();
    void show_actual_size();
    void rotate(int quarter_turns);  // +1 顺时针转 90°，-1 逆时针

signals:
    // 缩放比例变了。by_user：用户滚轮、点按钮；false 是窗口大小变化时自动"适应窗口"（不用弹提示）
    void zoom_changed(double zoom, bool by_user);

protected:
    void paintEvent(QPaintEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;
    void wheelEvent(QWheelEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    // 看不见的时候（缩到托盘、切到别的页）暂停动图，别在后台白白解码
    void showEvent(QShowEvent* event) override;
    void hideEvent(QHideEvent* event) override;

private:
    // 换一帧（动图）或一张新图；new_image 为 true 时回到"适应窗口"
    void set_frame(const QImage& frame, bool new_image);
    void rebuild_rotated();
    [[nodiscard]] double fit_zoom() const;
    // anchor：缩放时保持不动的点（控件坐标，一般是鼠标位置）
    void set_zoom(double zoom, QPointF anchor, bool by_user);
    void clamp_center();
    [[nodiscard]] QSizeF displayed_size() const;  // 逻辑像素
    [[nodiscard]] QPointF image_origin() const;   // 图片左上角在控件里的位置（逻辑像素）
    [[nodiscard]] bool draggable() const;
    void update_cursor();

    QImage source_;    // 原图（动图是当前帧）
    QImage rotated_;   // 按旋转转好的整张图
    // 缩小显示时预先用高质量算法缩好的图：直接按比例画大图会有锯齿和摩尔纹。
    // 缩放停下来 150 毫秒后才生成，滚轮连续缩放时先用快速缩放顶着
    QImage scaled_;
    double scaled_zoom_ = 0.0;  // scaled_ 对应的缩放比例
    QTimer smooth_timer_;
    std::unique_ptr<QIODevice> movie_device_;
    std::unique_ptr<QMovie> movie_;
    bool awaiting_first_frame_ = false;  // 动图刚开始播、还没收到第一帧
    double zoom_ = 1.0;
    bool fit_ = true;    // 处于"适应窗口"：窗口大小变化时跟着重新适应
    int rotation_ = 0;   // 0~3：顺时针转了几个 90 度
    QPointF center_;     // 控件中心对着图片上的哪一点（旋转后的图片像素坐标）
    bool dragging_ = false;
    QPointF drag_start_;
    QPointF drag_center_;
};

}  // namespace mp::ui
