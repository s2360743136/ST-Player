#pragma once

#include <QImage>
#include <QPoint>
#include <QString>
#include <QTimer>
#include <QWidget>

#include <optional>

#include "annotation.h"

namespace mp::ui {

// 贴图：把一张图片"钉"在屏幕最上层，对照着做事很方便（PixPin、Snipaste 的同名功能）。
// - 左键拖动移动；滚轮缩放（以鼠标为中心）；Ctrl+滚轮调透明度
// - 双击或 Esc 关闭；Ctrl+C 复制；Ctrl+S 另存为；空格或右键菜单"编辑标注"接着改标注；
//   右键菜单里还有识别文字、翻译、原始大小、置顶、关闭全部
// 图片按物理像素显示：缩放 100% 时和截图时屏幕上看到的一样大、一样清楚，挪到别的缩放比例的屏幕上也不变。
// 贴图记着底图和标注（不是画死的一张图），所以截图时画的箭头、文字贴出来以后还能改
class PinWindow : public QWidget {
    Q_OBJECT

public:
    // document：要贴的图（物理像素）和上面的标注；physical_pos：图片左上角放在哪（物理像素，虚拟桌面坐标）；
    // save_folder：另存为对话框默认打开的文件夹
    PinWindow(AnnotatedImage document, QPoint physical_pos, QString save_folder);

    // 画好标注的成品图
    [[nodiscard]] const QImage& image() const noexcept { return image_; }
    [[nodiscard]] const AnnotatedImage& document() const noexcept { return document_; }
    // 换上改好的图（编辑标注完成后），位置、缩放、透明度不变
    void set_document(AnnotatedImage document);
    // 图片部分（不含阴影边距）在屏幕上的位置，物理像素。识别文字、翻译的结果窗口摆在它旁边
    [[nodiscard]] QRect physical_image_rect() const;

signals:
    // 右键菜单里点了"关闭所有贴图"
    void close_all_requested();
    // 要接着改标注（空格、右键菜单"编辑标注"）
    void edit_requested();
    void ocr_requested(const QImage& image);
    void translate_requested(const QImage& image);

protected:
    void paintEvent(QPaintEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void mouseDoubleClickEvent(QMouseEvent* event) override;
    void wheelEvent(QWheelEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;
    void contextMenuEvent(QContextMenuEvent* event) override;
    void enterEvent(QEnterEvent* event) override;
    void leaveEvent(QEvent* event) override;
    bool event(QEvent* event) override;

private:
    // 按当前缩放重新算窗口大小（左上角不动）：图片的物理大小 × 缩放 ÷ 屏幕缩放比例 + 四周的阴影边距。
    // 挪到缩放比例不同的屏幕上时也调用它，保证图片在屏幕上的实际大小不变
    void apply_size();
    void rebuild_scaled();
    // 缩放到 zoom（1.0 = 100%）。anchor 是缩放中心（窗口内的逻辑坐标），缩放前后它下面是图片的同一个点；
    // 不传则以图片中心为准
    void set_zoom(qreal zoom, std::optional<QPointF> anchor = std::nullopt);
    void set_opacity(qreal opacity);
    void set_topmost(bool topmost);
    void show_hint(const QString& text);
    void copy_image();
    void save_to_file();
    [[nodiscard]] QRectF image_rect() const;  // 图片在窗口里的位置（逻辑坐标）

    AnnotatedImage document_;
    QImage image_;   // document_ 画出来的成品，显示、复制、保存都用它
    QImage scaled_;  // 缩小时的高质量区域平均预缩放缓存（物理像素 1:1 绘制，避免双线性发糊）
    QTimer smooth_timer_;
    QString save_folder_;
    qreal zoom_ = 1.0;
    qreal opacity_ = 1.0;
    bool topmost_ = true;
    // 拖动用物理坐标算：跨越缩放比例不同的两块屏幕时，Qt 的逻辑坐标在屏幕交界处不连续，会跳一下
    bool dragging_ = false;
    QPoint drag_cursor_;  // 按下时的鼠标位置（物理像素）
    QPoint drag_window_;  // 按下时窗口左上角（物理像素）
    bool hovered_ = false;
    QString hint_;        // 缩放比例、透明度等短暂提示
    QTimer hint_timer_;
};

}  // namespace mp::ui
