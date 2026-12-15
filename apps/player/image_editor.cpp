#include "image_editor.h"

#include <QApplication>
#include <QClipboard>
#include <QCloseEvent>
#include <QCursor>
#include <QDir>
#include <QFileInfo>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPainter>
#include <QPushButton>
#include <QScreen>
#include <QScrollArea>
#include <QScrollBar>
#include <QSettings>
#include <QVBoxLayout>
#include <QWheelEvent>
#include <QtMath>

#include <algorithm>
#include <cmath>
#include <utility>

#include "icons.h"
#include "image_io.h"
#include "snip_toolbar.h"

namespace mp::ui {

namespace {

constexpr qreal kMinZoom = 0.05;
constexpr qreal kMaxZoom = 8.0;
constexpr qreal kZoomStep = 1.15;           // Ctrl+滚轮一格放大/缩小 15%
constexpr qreal kPixelatedZoom = 3.0;       // 放大到 300% 以上关闭插值，看清单个像素
constexpr qreal kScreenFraction = 0.92;     // 窗口最大占屏幕可用区域的 92%，常规截图尽量以 100% 原分辨率直接展示
constexpr int kLongImageRatio = 2;          // 高度超过宽度 2 倍算长图：只按宽度适配，竖着滚动看
constexpr int kChromeWidth = 32;            // 画布以外窗口要占的宽度（边距、滚动条），估算初始大小用
constexpr int kChromeHeight = 112;          // 工具栏、底部信息栏的高度，估算初始大小用

}  // namespace

// 画布：显示图片和标注，把鼠标交给标注编辑器。大小 = 图片大小 × 缩放 ÷ 屏幕缩放比例（逻辑像素）
class ImageEditorWindow::Canvas : public QWidget {
public:
    explicit Canvas(ImageEditorWindow& window) : window_(window) {
        setMouseTracking(true);
        setFocusPolicy(Qt::StrongFocus);
        setAttribute(Qt::WA_OpaquePaintEvent);  // 整块都被图片盖满，不用先擦背景
    }

    [[nodiscard]] QPointF to_canvas(QPointF local) const { return window_.to_canvas(this, local); }

    void update_cursor(QPointF local) {
        const AnnotationEditor& editor = window_.editor_;
        if (const std::optional<Qt::CursorShape> shape = editor.cursor_at(this, to_canvas(local))) {
            setCursor(*shape);
        } else if (editor.tool() == SnipTool::Text) {
            setCursor(Qt::IBeamCursor);
        } else {
            setCursor(editor.tool() == SnipTool::None ? Qt::ArrowCursor : Qt::CrossCursor);
        }
    }

protected:
    bool event(QEvent* event) override {
        if (event->type() == QEvent::DevicePixelRatioChange) {
            window_.update_canvas_size();  // 挪到缩放比例不同的屏幕上：保持"一个图片像素对一个物理像素"
        }
        return QWidget::event(event);
    }

    void paintEvent(QPaintEvent* event) override {
        QPainter painter(this);
        // 画布大小向上取整，右边、下边可能多出不到一个像素的缝：先铺底色（设了 WA_OpaquePaintEvent，不铺会花屏）
        painter.fillRect(event->rect(), palette().window());
        const qreal dpr = devicePixelRatioF();
        const qreal zoom = window_.zoom_;
        const qreal scale = zoom / dpr;  // 一个画布单位（图片像素）等于几个逻辑像素

        // 对齐到窗口的整数物理像素起点：防止 QScrollArea 居中在 150% DPI 下产生 0.5px 半像素偏移导致整张图发虚
        const QPointF win_origin = mapTo(window(), QPoint(0, 0));
        const QPointF phys_origin = win_origin * dpr;
        const QPointF snap_phys(std::round(phys_origin.x()) - phys_origin.x(),
                                std::round(phys_origin.y()) - phys_origin.y());

        // 只画露出来的那一块：长截图可能有上万像素高，整张缩放重画太慢。
        const QRectF exposed = QRectF(event->rect()).adjusted(-2.0, -2.0, 2.0, 2.0);
        const QRect source =
            QRectF(exposed.topLeft() / scale, exposed.bottomRight() / scale).toAlignedRect().intersected(window_.base_.rect());
        if (source.isEmpty()) {
            return;
        }

        painter.save();
        painter.scale(1.0 / dpr, 1.0 / dpr);
        painter.translate(snap_phys);

        if (qFuzzyCompare(zoom, 1.0)) {
            // 100% 时严格 1:1 物理像素点对点贴合，零插值损失
            painter.setRenderHint(QPainter::SmoothPixmapTransform, false);
            painter.drawImage(source.topLeft(), window_.base_, source);
        } else if (zoom < 1.0) {
            // 缩小时对可见切片采用高质量区域平均滤波（Qt::SmoothTransformation）并缓存，比软绘双线性锐利得多
            const QRect target(qFloor(source.left() * zoom), qFloor(source.top() * zoom),
                               qMax(1, qRound(source.width() * zoom)), qMax(1, qRound(source.height() * zoom)));
            if (cached_source_ != source || cached_target_size_ != target.size()) {
                cached_slice_ =
                    window_.base_.copy(source).scaled(target.size(), Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
                cached_source_ = source;
                cached_target_size_ = target.size();
            }
            painter.setRenderHint(QPainter::SmoothPixmapTransform, false);
            painter.drawImage(target.topLeft(), cached_slice_);
        } else {
            // 放大时：300% 以上切最近邻方便看清像素，其余平滑放大
            painter.setRenderHint(QPainter::SmoothPixmapTransform, zoom < kPixelatedZoom);
            const QRectF target(source.left() * zoom, source.top() * zoom, source.width() * zoom,
                                source.height() * zoom);
            painter.drawImage(target, window_.base_, QRectF(source));
        }

        // 在同一对齐后的物理像素坐标系中叠画矢量标注，与底图严丝合缝
        painter.scale(zoom, zoom);
        painter.setClipRect(QRectF(source));
        painter.setRenderHint(QPainter::Antialiasing);
        window_.editor_.paint(painter);
        window_.editor_.paint_decorations(painter, dpr / zoom);
        painter.restore();
    }

    void mousePressEvent(QMouseEvent* event) override {
        AnnotationEditor& editor = window_.editor_;
        if (event->button() == Qt::RightButton) {
            // 右键：先结束文字输入，再退出标注工具或取消选中（和截图时一样）
            editor.commit_text();
            if (editor.tool() != SnipTool::None) {
                editor.set_tool(SnipTool::None);
            } else {
                editor.deselect();
            }
            update_cursor(event->position());
            return;
        }
        if (event->button() != Qt::LeftButton) {
            return;
        }
        setFocus();
        editor.press(this, to_canvas(event->position()), QRectF(window_.base_.rect()));
        update_cursor(event->position());
    }

    void mouseMoveEvent(QMouseEvent* event) override {
        if (window_.editor_.busy()) {
            window_.editor_.move(to_canvas(event->position()), event->modifiers());
        } else {
            update_cursor(event->position());
        }
    }

    void mouseReleaseEvent(QMouseEvent* event) override {
        if (event->button() == Qt::LeftButton) {
            window_.editor_.release();
            update_cursor(event->position());
        }
    }

    void mouseDoubleClickEvent(QMouseEvent* event) override {
        if (event->button() != Qt::LeftButton) {
            return;
        }
        // 双击文字标注重新编辑；否则当作普通的按下（序号工具快速点两下就是放两个序号）
        if (!window_.editor_.double_click(this, to_canvas(event->position()))) {
            mousePressEvent(event);
        }
    }

    void wheelEvent(QWheelEvent* event) override {
        const int delta = event->angleDelta().y();
        if (event->modifiers().testFlag(Qt::ControlModifier) && delta != 0) {
            window_.set_zoom(delta > 0 ? window_.zoom_ * kZoomStep : window_.zoom_ / kZoomStep);
            event->accept();
            return;
        }
        event->ignore();  // 普通滚轮交给外面的滚动区域：长图上下翻
    }

private:
    ImageEditorWindow& window_;
    QImage cached_slice_;
    QRect cached_source_;
    QSize cached_target_size_;
};

ImageEditorWindow::ImageEditorWindow(AnnotatedImage document, const QString& title, QString save_folder,
                                     Purpose purpose, QWidget* parent)
    : QWidget(parent, Qt::Window),
      base_(std::move(document.base)),
      purpose_(purpose),
      save_folder_(std::move(save_folder)),
      original_(document.annotations),
      editor_(*this, this) {
    setAttribute(Qt::WA_DeleteOnClose);
    setWindowTitle(QStringLiteral("%1 - %2 × %3").arg(title).arg(base_.width()).arg(base_.height()));

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(8, 8, 8, 6);
    layout->setSpacing(6);

    toolbar_ = new SnipToolbar(this);
    // 编辑已有的图片：没有"长截图""录 GIF"（它们要框屏幕上的区域）
    toolbar_->set_action_visible(SnipToolbar::Action::LongCapture, false);
    toolbar_->set_action_visible(SnipToolbar::Action::RecordGif, false);
    if (purpose_ == Purpose::EditPin) {
        toolbar_->set_action_visible(SnipToolbar::Action::Pin, false);
        toolbar_->set_done(make_icon(Icon::Check, Qt::white), QStringLiteral("完成：把改好的图放回贴图 (Enter)"));
    } else {
        toolbar_->set_done(make_icon(Icon::Check, Qt::white), QStringLiteral("完成：复制到剪贴板并关闭 (Enter)\nCtrl+C 只复制不关闭"));
    }
    auto* toolbar_row = new QHBoxLayout();
    toolbar_row->addWidget(toolbar_, 0, Qt::AlignTop);
    toolbar_row->addStretch(1);
    layout->addLayout(toolbar_row);

    scroll_ = new QScrollArea(this);
    scroll_->setAlignment(Qt::AlignCenter);
    scroll_->setFrameShape(QFrame::NoFrame);
    scroll_->setWidgetResizable(false);
    canvas_ = new Canvas(*this);
    scroll_->setWidget(canvas_);
    layout->addWidget(scroll_, 1);

    info_ = new QLabel(this);
    info_->setProperty("secondary", true);
    layout->addWidget(info_);

    editor_.set_base_image(base_, QPointF(0.0, 0.0));
    editor_.set_annotations(std::move(document.annotations), document.mosaic_block);
    connect(&editor_, &AnnotationEditor::changed, this, [this] {
        canvas_->update();
        sync_toolbar();
    });
    connect(toolbar_, &SnipToolbar::tool_clicked, this,
            [this](SnipTool tool) { editor_.set_tool(tool == editor_.tool() ? SnipTool::None : tool); });
    connect(toolbar_, &SnipToolbar::color_chosen, &editor_, &AnnotationEditor::set_color);
    connect(toolbar_, &SnipToolbar::size_chosen, &editor_, &AnnotationEditor::set_size_index);
    connect(toolbar_, &SnipToolbar::action_triggered, this, [this](SnipToolbar::Action action) {
        editor_.commit_text();
        switch (action) {
            case SnipToolbar::Action::Undo:
                editor_.undo();
                break;
            case SnipToolbar::Action::Redo:
                editor_.redo();
                break;
            case SnipToolbar::Action::Ocr:
                emit ocr_requested(render());
                break;
            case SnipToolbar::Action::Translate:
                emit translate_requested(render());
                break;
            case SnipToolbar::Action::Pin:
                emit pin_requested(this->document());  // 构造函数的参数也叫 document，要写明是成员函数
                done_ = true;
                close();
                break;
            case SnipToolbar::Action::Save:
                save();
                break;
            case SnipToolbar::Action::Cancel:
                close();
                break;
            case SnipToolbar::Action::Copy:
                copy_and_close();
                break;
            case SnipToolbar::Action::LongCapture:
            case SnipToolbar::Action::RecordGif:
                break;
        }
    });
    sync_toolbar();

    // 初始大小：放得下就按 100% 显示，放不下缩小到能放下（长图只按宽度适配，竖着滚动）
    QScreen* screen = QGuiApplication::screenAt(QCursor::pos());
    if (screen == nullptr) {
        screen = QGuiApplication::primaryScreen();
    }
    setScreen(screen);
    const QRect available = screen->availableGeometry();
    const QSizeF max_view(available.width() * kScreenFraction - kChromeWidth,
                          available.height() * kScreenFraction - kChromeHeight);
    const qreal dpr = screen->devicePixelRatio();
    const QSizeF logical(base_.width() / dpr, base_.height() / dpr);
    qreal zoom = std::min(1.0, max_view.width() / std::max(1.0, logical.width()));
    if (base_.height() <= base_.width() * kLongImageRatio) {
        zoom = std::min(zoom, max_view.height() / std::max(1.0, logical.height()));
    }
    zoom_ = std::clamp(zoom, kMinZoom, kMaxZoom);
    canvas_->setFixedSize(qMax(1, qCeil(base_.width() * zoom_ / dpr)), qMax(1, qCeil(base_.height() * zoom_ / dpr)));
    const QSize wanted(std::max(toolbar_->sizeHint().width() + 16, canvas_->width() + kChromeWidth),
                       canvas_->height() + kChromeHeight);
    resize(std::min(wanted.width(), qRound(available.width() * kScreenFraction)),
           std::min(wanted.height(), qRound(available.height() * kScreenFraction)));
    move(available.center() - rect().center());
    update_info();
    canvas_->setFocus();
}

ImageEditorWindow::~ImageEditorWindow() {
    // 文字输入框是画布的子控件：先让编辑器放手，免得它在画布销毁后还去碰输入框
    editor_.commit_text();
}

AnnotatedImage ImageEditorWindow::document() const { return {base_, editor_.annotations(), editor_.mosaic_block()}; }

QImage ImageEditorWindow::render() const { return document().render(); }

bool ImageEditorWindow::modified() const {
    return editor_.annotations() != original_;
}

// ============================================================================
// AnnotationHost
// ============================================================================

QWidget* ImageEditorWindow::widget_at(QPointF /*canvas*/) const { return canvas_; }

QPointF ImageEditorWindow::to_widget(const QWidget* widget, QPointF canvas) const {
    return canvas / canvas_per_logical(widget);
}

QPointF ImageEditorWindow::to_canvas(const QWidget* widget, QPointF local) const {
    return local * canvas_per_logical(widget);
}

qreal ImageEditorWindow::canvas_per_logical(const QWidget* widget) const {
    // 100% 时一个图片像素 = 一个物理像素 = 1/dpr 个逻辑像素
    const qreal dpr = widget != nullptr ? widget->devicePixelRatioF() : devicePixelRatioF();
    return dpr / zoom_;
}

// ============================================================================
// 操作
// ============================================================================

void ImageEditorWindow::set_zoom(qreal zoom) {
    zoom = std::clamp(zoom, kMinZoom, kMaxZoom);
    if (qFuzzyCompare(zoom, zoom_) && canvas_->width() > 0) {
        return;
    }
    editor_.commit_text();  // 输入框按旧的缩放摆放，先定稿
    // 缩放前后保持视野中心对着图上的同一个点
    QWidget* viewport = scroll_->viewport();
    const QPointF center = to_canvas(canvas_, canvas_->mapFrom(viewport, viewport->rect().center()));
    zoom_ = zoom;
    update_canvas_size();
    const QPointF local = to_widget(canvas_, center);
    scroll_->horizontalScrollBar()->setValue(qRound(local.x() - viewport->width() / 2.0));
    scroll_->verticalScrollBar()->setValue(qRound(local.y() - viewport->height() / 2.0));
    canvas_->update();
    update_info();
}

void ImageEditorWindow::update_canvas_size() {
    const qreal dpr = canvas_->devicePixelRatioF();
    canvas_->setFixedSize(qMax(1, qCeil(base_.width() * zoom_ / dpr)), qMax(1, qCeil(base_.height() * zoom_ / dpr)));
    canvas_->update();
}

void ImageEditorWindow::sync_toolbar() {
    toolbar_->set_tool(editor_.tool());
    toolbar_->set_style(editor_.style_tool() != SnipTool::None, editor_.style_color(), editor_.style_size_index());
    toolbar_->set_history(editor_.can_undo(), editor_.can_redo());
}

void ImageEditorWindow::update_info() {
    info_->setText(QStringLiteral("%1 × %2 像素 · 缩放 %3%　　Ctrl+滚轮缩放，Ctrl+0 原始大小；右键退出标注工具")
                       .arg(base_.width())
                       .arg(base_.height())
                       .arg(qRound(zoom_ * 100)));
}

void ImageEditorWindow::copy_and_close() {
    editor_.commit_text();
    if (purpose_ == Purpose::EditPin) {
        emit applied(document());
    } else {
        const QImage image = render();
        copy_image_to_clipboard(image);
        emit copied(image, document());
    }
    done_ = true;
    close();
}

void ImageEditorWindow::save() {
    editor_.commit_text();
    QSettings stored;
    const QString folder = stored.value(QStringLiteral("screenshot/lastSaveFolder"), save_folder_).toString();
    if (const std::optional<QString> path = save_image_as(render(), this, folder)) {
        stored.setValue(QStringLiteral("screenshot/lastSaveFolder"), QFileInfo(*path).absolutePath());
        original_ = editor_.annotations();  // 已经存过了：关窗时不用再问
        info_->setText(QStringLiteral("已保存到 %1").arg(QDir::toNativeSeparators(*path)));
    }
}

void ImageEditorWindow::keyPressEvent(QKeyEvent* event) {
    const bool ctrl = event->modifiers().testFlag(Qt::ControlModifier);
    const int key = event->key();
    if (editor_.key_press(*event)) {
        return;  // Delete 删除选中的标注
    }
    if (event->matches(QKeySequence::Undo)) {
        editor_.undo();
    } else if (event->matches(QKeySequence::Redo) || (ctrl && key == Qt::Key_Y)) {
        editor_.redo();
    } else if (ctrl && key == Qt::Key_C) {
        editor_.commit_text();
        copy_image_to_clipboard(render());
        info_->setText(QStringLiteral("已复制到剪贴板"));
    } else if (ctrl && key == Qt::Key_S) {
        save();
    } else if (ctrl && key == Qt::Key_0) {
        set_zoom(1.0);
    } else if (ctrl && (key == Qt::Key_Plus || key == Qt::Key_Equal)) {
        set_zoom(zoom_ * kZoomStep);
    } else if (ctrl && key == Qt::Key_Minus) {
        set_zoom(zoom_ / kZoomStep);
    } else if (key == Qt::Key_Return || key == Qt::Key_Enter) {
        copy_and_close();
    } else if (key == Qt::Key_Escape) {
        // Esc：先退出标注工具，再按一次关窗
        if (editor_.tool() != SnipTool::None || editor_.has_selection()) {
            editor_.set_tool(SnipTool::None);
        } else {
            close();
        }
    } else {
        QWidget::keyPressEvent(event);
    }
}

void ImageEditorWindow::closeEvent(QCloseEvent* event) {
    editor_.commit_text();
    if (!done_ && modified()) {
        QMessageBox box(QMessageBox::Question, QStringLiteral("放弃修改？"),
                        purpose_ == Purpose::EditPin ? QStringLiteral("标注改过了，还没放回贴图。要放弃这些修改吗？")
                                                     : QStringLiteral("标注改过了，还没复制或保存。要放弃这些修改吗？"),
                        QMessageBox::NoButton, this);
        QPushButton* discard = box.addButton(QStringLiteral("放弃修改"), QMessageBox::DestructiveRole);
        QPushButton* keep = box.addButton(QStringLiteral("继续编辑"), QMessageBox::RejectRole);
        box.setDefaultButton(keep);
        box.exec();
        if (box.clickedButton() != discard) {
            event->ignore();
            return;
        }
    }
    QWidget::closeEvent(event);
}

}  // namespace mp::ui
