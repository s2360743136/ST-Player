#pragma once

#include <QImage>
#include <QString>
#include <QWidget>

#include <vector>

#include "annotation.h"
#include "annotation_editor.h"

class QLabel;
class QScrollArea;

namespace mp::ui {

class SnipToolbar;

// 图片编辑窗口：在一张图上标注（和截图时同一套工具，画好的标注能再选中修改）、复制、保存、贴图、识别文字、翻译。
// 长截图的结果、贴图的"编辑标注"、截图历史里的图都在这里打开。
// 画布坐标就是图片像素；100% 时一个图片像素对应一个屏幕物理像素，和截图时看到的一样清楚。
class ImageEditorWindow : public QWidget, public AnnotationHost {
    Q_OBJECT

public:
    // 打开方式：普通编辑，还是改某张贴图（这时"完成"是把改好的图放回贴图上）
    enum class Purpose { Standalone, EditPin };

    ImageEditorWindow(AnnotatedImage document, const QString& title, QString save_folder, Purpose purpose,
                      QWidget* parent = nullptr);
    ~ImageEditorWindow() override;

    ImageEditorWindow(const ImageEditorWindow&) = delete;
    ImageEditorWindow& operator=(const ImageEditorWindow&) = delete;

    // 当前的底图 + 标注
    [[nodiscard]] AnnotatedImage document() const;

    // ---- AnnotationHost：画布坐标 = 图片像素 ----
    [[nodiscard]] QWidget* widget_at(QPointF canvas) const override;
    [[nodiscard]] QPointF to_widget(const QWidget* widget, QPointF canvas) const override;
    [[nodiscard]] QPointF to_canvas(const QWidget* widget, QPointF local) const override;
    [[nodiscard]] qreal canvas_per_logical(const QWidget* widget) const override;

signals:
    // EditPin：点了"完成"，把改好的图放回贴图
    void applied(const mp::ui::AnnotatedImage& document);
    void pin_requested(const mp::ui::AnnotatedImage& document);
    void ocr_requested(const QImage& image);
    void translate_requested(const QImage& image);
    // 点"完成"复制到了剪贴板、窗口随即关闭
    void copied(const QImage& image, const mp::ui::AnnotatedImage& document);

protected:
    void keyPressEvent(QKeyEvent* event) override;
    void closeEvent(QCloseEvent* event) override;

private:
    class Canvas;
    friend class Canvas;

    void set_zoom(qreal zoom);
    // 按当前缩放和屏幕缩放比例重新算画布大小
    void update_canvas_size();
    void sync_toolbar();
    void update_info();
    void copy_and_close();
    void save();
    [[nodiscard]] bool modified() const;
    [[nodiscard]] QImage render() const;

    QImage base_;
    Purpose purpose_;
    QString save_folder_;
    std::vector<Annotation> original_;  // 打开时（或上次保存时）的标注：关窗时据此判断有没有改过
    qreal zoom_ = 1.0;                  // 1.0 = 一个图片像素对应一个屏幕物理像素
    bool done_ = false;                 // 已经复制、贴出或放回贴图，关窗时不用再问

    AnnotationEditor editor_;
    SnipToolbar* toolbar_ = nullptr;
    QScrollArea* scroll_ = nullptr;
    Canvas* canvas_ = nullptr;
    QLabel* info_ = nullptr;
};

}  // namespace mp::ui
