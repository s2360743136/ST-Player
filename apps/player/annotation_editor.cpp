#include "annotation_editor.h"

#include <QFontMetricsF>
#include <QKeyEvent>
#include <QLineF>
#include <QPainter>
#include <QPlainTextEdit>
#include <QSettings>
#include <QStringList>
#include <QTextDocument>
#include <QtMath>

#include <algorithm>
#include <utility>

#include "theme.h"

namespace mp::ui {

namespace {

constexpr qreal kHitTolerance = 5.0;   // 点选标注的容差（逻辑像素）：细线也不用点得特别准
constexpr qreal kHandleRadius = 4.0;   // 把手画出来的半径（逻辑像素）
constexpr qreal kMosaicBlock = 10.0;   // 马赛克格子边长（逻辑像素）
constexpr qreal kMinShape = 2.0;       // 矩形、直线等拖出来不到 2 个画布单位：只是点了一下，不留下看不见的标注
const QColor kDefaultColor(239, 68, 68);  // 默认红色，和工具栏调色板第一个一致

// 颜色、各工具粗细存在设置里，下次截图、编辑贴图都接着用
const QString kColorKey = QStringLiteral("screenshot/color");
QString size_key(SnipTool tool) { return QStringLiteral("screenshot/size/%1").arg(static_cast<int>(tool)); }

bool is_two_point(SnipTool tool) {
    return tool == SnipTool::Rect || tool == SnipTool::Ellipse || tool == SnipTool::Arrow || tool == SnipTool::Line;
}

// 只点了一下没拖动的矩形、直线：太小了看不见，不留下来（否则撤销时还要多按一次）
bool too_small(const Annotation& annotation) {
    if (!is_two_point(annotation.tool)) {
        return false;
    }
    const QPointF delta = annotation.points.back() - annotation.points.front();
    if (annotation.tool == SnipTool::Rect || annotation.tool == SnipTool::Ellipse) {
        return std::abs(delta.x()) < kMinShape || std::abs(delta.y()) < kMinShape;
    }
    return QLineF(annotation.points.front(), annotation.points.back()).length() < kMinShape;
}

}  // namespace

AnnotationEditor::AnnotationEditor(AnnotationHost& host, QObject* parent) : QObject(parent), host_(host) {
    const QSettings stored;
    color_ = QColor(stored.value(kColorKey).toString());
    if (!color_.isValid()) {
        color_ = kDefaultColor;
    }
    for (int tool = static_cast<int>(SnipTool::Rect); tool <= static_cast<int>(SnipTool::Number); ++tool) {
        const auto key = static_cast<SnipTool>(tool);
        size_indexes_[key] = std::clamp(stored.value(size_key(key), 1).toInt(), 0, kToolSizeCount - 1);
    }
}

AnnotationEditor::~AnnotationEditor() { discard_text_editor(); }

void AnnotationEditor::set_base_image(const QImage& image, QPointF origin) {
    base_ = image;
    base_origin_ = origin;
    mosaic_ = QImage();
}

void AnnotationEditor::set_annotations(std::vector<Annotation> annotations, int mosaic_block) {
    discard_text_editor();
    annotations_ = std::move(annotations);
    undo_.clear();
    redo_.clear();
    selected_.reset();
    drawing_.reset();
    drag_ = Drag::None;
    mosaic_block_ = mosaic_block;
    mosaic_ = QImage();
    // 已经有马赛克的话马上生成打码图，否则这些马赛克画不出来
    if (std::any_of(annotations_.begin(), annotations_.end(),
                    [](const Annotation& a) { return a.tool == SnipTool::Mosaic; })) {
        ensure_mosaic(1.0);
    }
    renumber();
    emit changed();
}

// ============================================================================
// 工具和样式
// ============================================================================

void AnnotationEditor::set_tool(SnipTool tool) {
    commit_text();
    tool_ = tool;
    selected_.reset();
    emit changed();
}

SnipTool AnnotationEditor::style_tool() const {
    if (selected_) {
        return annotations_[*selected_].tool;
    }
    return editing_text() ? SnipTool::Text : tool_;
}

QColor AnnotationEditor::style_color() const { return selected_ ? annotations_[*selected_].color : color_; }

int AnnotationEditor::style_size_index() const {
    if (selected_) {
        return annotations_[*selected_].size_index;
    }
    return editing_text() ? text_size_index_ : size_index_of(tool_);
}

int AnnotationEditor::size_index_of(SnipTool tool) const {
    const auto it = size_indexes_.find(tool);
    return it != size_indexes_.end() ? it->second : 1;
}

qreal AnnotationEditor::scale_at(QPointF canvas) const { return host_.canvas_per_logical(host_.widget_at(canvas)); }

void AnnotationEditor::set_color(const QColor& color) {
    color_ = color;
    save_style();
    if (selected_) {
        std::vector<Annotation> before = annotations_;
        annotations_[*selected_].color = color;
        if (annotations_ != before) {
            push_history(std::move(before));
        }
    }
    style_text_editor();
    emit changed();
}

void AnnotationEditor::set_size_index(int index) {
    const SnipTool tool = style_tool();
    if (tool == SnipTool::None) {
        return;
    }
    index = std::clamp(index, 0, kToolSizeCount - 1);
    size_indexes_[tool] = index;
    save_style();
    if (selected_) {
        std::vector<Annotation> before = annotations_;
        Annotation& annotation = annotations_[*selected_];
        annotation.size_index = index;
        // 换算成画布单位要用标注所在位置的缩放比例（多屏混合缩放时各处不同）
        annotation.size = tool_size(annotation.tool, index) * scale_at(annotation.points.front());
        if (annotations_ != before) {
            push_history(std::move(before));
        }
    }
    if (editing_text()) {
        text_size_index_ = index;
        text_size_ = tool_size(SnipTool::Text, index) * host_.canvas_per_logical(text_widget_);
        style_text_editor();
    }
    emit changed();
}

void AnnotationEditor::save_style() const {
    QSettings stored;
    stored.setValue(kColorKey, color_.name());
    for (const auto& [tool, index] : size_indexes_) {
        stored.setValue(size_key(tool), index);
    }
}

// ============================================================================
// 鼠标键盘
// ============================================================================

std::optional<std::size_t> AnnotationEditor::hit(QPointF canvas, qreal tolerance) const {
    // 从最上面（最后画的）往下找
    for (std::size_t i = annotations_.size(); i-- > 0;) {
        const Annotation& annotation = annotations_[i];
        // 拿着画笔类工具时一律接着画；拿着形状工具时笔迹不参与点选（见类注释）
        if (tool_ != SnipTool::None && (is_freehand(tool_) || is_freehand(annotation.tool))) {
            continue;
        }
        if (annotation_hit(annotation, canvas, tolerance)) {
            return i;
        }
    }
    return std::nullopt;
}

int AnnotationEditor::handle_at(QPointF canvas, qreal tolerance) const {
    if (!selected_) {
        return -1;
    }
    const QList<QPointF> handles = annotation_handles(annotations_[*selected_]);
    for (int i = 0; i < handles.size(); ++i) {
        if (QLineF(handles[i], canvas).length() <= tolerance) {
            return i;
        }
    }
    return -1;
}

void AnnotationEditor::select(std::size_t index) { selected_ = index; }

bool AnnotationEditor::press(QWidget* widget, QPointF canvas, const QRectF& area) {
    commit_text();  // 点到输入框外面：先把正在输入的文字定下来（点在输入框里的事件直接给了输入框，到不了这里）
    const qreal scale = host_.canvas_per_logical(widget);
    const int handle = handle_at(canvas, (kHitTolerance + kHandleRadius) * scale);
    if (handle >= 0) {
        drag_ = Drag::Handle;
        drag_handle_ = handle;
        drag_start_ = canvas;
        drag_original_ = annotations_[*selected_];
        drag_before_ = annotations_;
        return true;
    }
    if (const std::optional<std::size_t> index = hit(canvas, kHitTolerance * scale)) {
        select(*index);
        drag_ = Drag::Move;
        drag_start_ = canvas;
        drag_original_ = annotations_[*index];
        drag_before_ = annotations_;
        emit changed();
        return true;
    }
    const bool had_selection = selected_.has_value();
    selected_.reset();
    if (tool_ != SnipTool::None && area.contains(canvas)) {
        if (tool_ == SnipTool::Text) {
            start_text(widget, canvas, std::nullopt);
            return true;
        }
        if (tool_ == SnipTool::Mosaic) {
            ensure_mosaic(scale);
        }
        Annotation annotation;
        annotation.tool = tool_;
        annotation.color = color_;
        annotation.size_index = size_index_of(tool_);
        // 粗细按落笔处的缩放比例换成画布单位：150% 的屏幕上画出来和界面上看到的一样粗
        annotation.size = tool_size(tool_, annotation.size_index) * scale;
        annotation.points = {canvas};
        if (is_two_point(tool_)) {
            annotation.points.append(canvas);
        }
        drawing_ = std::move(annotation);
        drag_ = Drag::Draw;
        drag_start_ = canvas;
        renumber();
        emit changed();
        return true;
    }
    if (had_selection) {
        emit changed();
    }
    return false;
}

bool AnnotationEditor::move(QPointF canvas, Qt::KeyboardModifiers modifiers) {
    const bool shift = modifiers.testFlag(Qt::ShiftModifier);
    switch (drag_) {
        case Drag::None:
            return false;
        case Drag::Draw: {
            Annotation& annotation = *drawing_;
            if (is_two_point(annotation.tool)) {
                annotation.points.back() = shift ? constrain_point(annotation.tool, drag_start_, canvas) : canvas;
            } else if (is_freehand(annotation.tool)) {
                if (shift) {
                    annotation.points = {drag_start_, canvas};  // 按住 Shift：从起点拉一条直线
                } else if (QLineF(annotation.points.back(), canvas).length() >= 1.0) {
                    annotation.points.append(canvas);
                }
            } else if (annotation.tool == SnipTool::Number) {
                annotation.points.front() = canvas;  // 按住拖动可以调整序号的位置
            }
            break;
        }
        case Drag::Move: {
            Annotation moved = drag_original_;
            translate_annotation(moved, canvas - drag_start_);
            annotations_[*selected_] = std::move(moved);
            break;
        }
        case Drag::Handle:
            annotations_[*selected_] = drag_annotation_handle(drag_original_, drag_handle_, canvas, shift);
            break;
    }
    emit changed();
    return true;
}

bool AnnotationEditor::release() {
    switch (drag_) {
        case Drag::None:
            return false;
        case Drag::Draw: {
            Annotation annotation = std::move(*drawing_);
            drawing_.reset();
            if (!too_small(annotation)) {
                std::vector<Annotation> before = annotations_;
                annotations_.push_back(std::move(annotation));
                push_history(std::move(before));
            }
            break;
        }
        case Drag::Move:
        case Drag::Handle:
            // 只是点了一下选中、没有真的拖动时不记进撤销
            if (annotations_ != drag_before_) {
                push_history(std::move(drag_before_));
            }
            drag_before_.clear();
            break;
    }
    drag_ = Drag::None;
    renumber();
    emit changed();
    return true;
}

bool AnnotationEditor::double_click(QWidget* widget, QPointF canvas) {
    const qreal tolerance = kHitTolerance * host_.canvas_per_logical(widget);
    for (std::size_t i = annotations_.size(); i-- > 0;) {
        if (annotations_[i].tool == SnipTool::Text && annotation_hit(annotations_[i], canvas, tolerance)) {
            start_text(widget, canvas, i);
            return true;
        }
    }
    return false;
}

bool AnnotationEditor::key_press(const QKeyEvent& event) {
    if ((event.key() == Qt::Key_Delete || event.key() == Qt::Key_Backspace) && selected_ && !busy()) {
        std::vector<Annotation> before = annotations_;
        annotations_.erase(annotations_.begin() + static_cast<std::ptrdiff_t>(*selected_));
        selected_.reset();
        push_history(std::move(before));
        renumber();
        emit changed();
        return true;
    }
    return false;
}

std::optional<Qt::CursorShape> AnnotationEditor::cursor_at(const QWidget* widget, QPointF canvas) const {
    if (drag_ != Drag::None) {
        return std::nullopt;
    }
    const qreal scale = host_.canvas_per_logical(widget);
    const int handle = handle_at(canvas, (kHitTolerance + kHandleRadius) * scale);
    if (handle >= 0) {
        const SnipTool tool = annotations_[*selected_].tool;
        if (tool == SnipTool::Line || tool == SnipTool::Arrow) {
            return Qt::SizeAllCursor;
        }
        // 把手编号：0 左上、1 上、2 右上、3 右、4 右下、5 下、6 左下、7 左
        static constexpr Qt::CursorShape kShapes[] = {Qt::SizeFDiagCursor, Qt::SizeVerCursor, Qt::SizeBDiagCursor,
                                                      Qt::SizeHorCursor,   Qt::SizeFDiagCursor, Qt::SizeVerCursor,
                                                      Qt::SizeBDiagCursor, Qt::SizeHorCursor};
        return kShapes[handle];
    }
    if (hit(canvas, kHitTolerance * scale)) {
        return Qt::SizeAllCursor;
    }
    return std::nullopt;
}

// ============================================================================
// 选中、撤销
// ============================================================================

void AnnotationEditor::deselect() {
    if (selected_) {
        selected_.reset();
        emit changed();
    }
}

void AnnotationEditor::clear() {
    discard_text_editor();
    annotations_.clear();
    undo_.clear();
    redo_.clear();
    selected_.reset();
    drawing_.reset();
    drag_ = Drag::None;
    emit changed();
}

void AnnotationEditor::push_history(std::vector<Annotation> before) {
    undo_.push_back(std::move(before));
    redo_.clear();
}

void AnnotationEditor::undo() {
    if (busy()) {
        return;
    }
    commit_text();
    if (undo_.empty()) {
        return;
    }
    redo_.push_back(std::move(annotations_));
    annotations_ = std::move(undo_.back());
    undo_.pop_back();
    selected_.reset();
    renumber();
    emit changed();
}

void AnnotationEditor::redo() {
    if (busy()) {
        return;
    }
    commit_text();
    if (redo_.empty()) {
        return;
    }
    undo_.push_back(std::move(annotations_));
    annotations_ = std::move(redo_.back());
    redo_.pop_back();
    selected_.reset();
    renumber();
    emit changed();
}

void AnnotationEditor::renumber() {
    // 序号按先后顺序重新编：删掉、撤销中间的序号后，后面的数字自动往前补
    int number = 0;
    for (Annotation& annotation : annotations_) {
        if (annotation.tool == SnipTool::Number) {
            annotation.number = ++number;
        }
    }
    if (drawing_ && drawing_->tool == SnipTool::Number) {
        drawing_->number = number + 1;
    }
}

void AnnotationEditor::ensure_mosaic(qreal scale) {
    if (mosaic_.isNull() && !base_.isNull()) {
        if (mosaic_block_ <= 0) {
            // 第一次用：按落笔处的缩放比例定格子大小（150% 的屏幕上格子是 15 个物理像素，看起来和 100% 时一样大）
            mosaic_block_ = std::max(2, qRound(kMosaicBlock * scale));
        }
        mosaic_ = pixelate(base_, mosaic_block_);
    }
}

// ============================================================================
// 绘制
// ============================================================================

void AnnotationEditor::paint(QPainter& painter) const {
    for (const Annotation& annotation : annotations_) {
        paint_annotation(painter, annotation, mosaic_, base_origin_);
    }
    if (drawing_) {
        paint_annotation(painter, *drawing_, mosaic_, base_origin_);
    }
}

void AnnotationEditor::paint_decorations(QPainter& painter, qreal scale) const {
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setBrush(Qt::NoBrush);
    if (selected_) {
        const Annotation& annotation = annotations_[*selected_];
        painter.setPen(QPen(theme::kAccentHover, scale, Qt::DashLine));
        painter.drawRect(annotation_bounds(annotation));
        painter.setPen(QPen(theme::kAccent, 1.5 * scale));
        painter.setBrush(Qt::white);
        for (const QPointF& handle : annotation_handles(annotation)) {
            painter.drawEllipse(handle, kHandleRadius * scale, kHandleRadius * scale);
        }
    }
    if (const std::optional<QRectF> rect = text_editor_rect()) {
        // 正在输入的文字外面套一个虚线框，提示"这里在编辑"
        painter.setBrush(Qt::NoBrush);
        painter.setPen(QPen(theme::kAccentHover, scale, Qt::DashLine));
        painter.drawRect(rect->adjusted(-3.0 * scale, -3.0 * scale, 3.0 * scale, 3.0 * scale));
    }
    painter.restore();
}

std::optional<QRectF> AnnotationEditor::text_editor_rect() const {
    if (!text_editor_ || !text_widget_) {
        return std::nullopt;
    }
    const QRect geometry = text_editor_->geometry();
    return QRectF(host_.to_canvas(text_widget_, QPointF(geometry.topLeft())),
                  host_.to_canvas(text_widget_, QPointF(geometry.topLeft() + QPoint(geometry.width(), geometry.height()))));
}

// ============================================================================
// 文字输入
// ============================================================================

void AnnotationEditor::start_text(QWidget* widget, QPointF canvas, std::optional<std::size_t> existing) {
    commit_text();
    if (widget == nullptr) {
        return;
    }
    text_before_ = annotations_;
    text_replaces_ = existing;
    text_widget_ = widget;
    QString initial;
    if (existing) {
        // 重新编辑已有文字：先从列表里拿掉（免得和输入框重影），定稿时放回原来的位置
        const Annotation original = annotations_[*existing];
        annotations_.erase(annotations_.begin() + static_cast<std::ptrdiff_t>(*existing));
        canvas = original.points.front();
        initial = original.text;
        text_size_ = original.size;
        text_size_index_ = original.size_index;
        color_ = original.color;
    } else {
        text_size_index_ = size_index_of(SnipTool::Text);
        text_size_ = tool_size(SnipTool::Text, text_size_index_) * host_.canvas_per_logical(widget);
    }
    selected_.reset();

    // 直接用真正的输入框：中文输入法、选中、复制粘贴、撤销都现成可用
    auto* editor = new QPlainTextEdit(widget);
    editor->setFrameShape(QFrame::NoFrame);
    editor->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    editor->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    editor->setLineWrapMode(QPlainTextEdit::NoWrap);
    editor->document()->setDocumentMargin(0);  // 文字从输入框左上角开始，和最终画出来的位置一致
    editor->viewport()->setAutoFillBackground(false);
    editor->move(host_.to_widget(widget, canvas).toPoint());
    // 新建时按取整后的位置算，避免定稿时文字挪半个像素；改已有文字时保持它原来的位置
    text_origin_ = existing ? canvas : host_.to_canvas(widget, QPointF(editor->pos()));
    text_editor_ = editor;
    style_text_editor();
    editor->setPlainText(initial);
    editor->moveCursor(QTextCursor::End);
    connect(editor, &QPlainTextEdit::textChanged, this, &AnnotationEditor::fit_text_editor);
    editor->installEventFilter(this);
    editor->show();
    editor->setFocus();
    emit changed();
}

void AnnotationEditor::style_text_editor() {
    if (!text_editor_ || !text_widget_) {
        return;
    }
    // 输入框里用逻辑像素字号，乘上缩放比例正好等于定稿后的画布字号
    text_editor_->setFont(annotation_font(text_size_ / host_.canvas_per_logical(text_widget_)));
    text_editor_->setStyleSheet(QStringLiteral("QPlainTextEdit { background: transparent; border: none; color: %1;"
                                               " selection-background-color: %2; }")
                                    .arg(color_.name(), theme::accent_rgba(110)));
    fit_text_editor();
}

void AnnotationEditor::fit_text_editor() {
    if (!text_editor_) {
        return;
    }
    const QFontMetricsF metrics(text_editor_->font());
    const QStringList lines = text_editor_->toPlainText().split(QLatin1Char('\n'));
    qreal width = 0.0;
    for (const QString& line : lines) {
        width = std::max(width, metrics.horizontalAdvance(line));
    }
    // 多留两个字宽给光标和下一个字，免得每打一个字输入框都要先横向滚动一下
    text_editor_->setFixedSize(qCeil(width + metrics.averageCharWidth() * 2.0),
                               qCeil(metrics.lineSpacing() * lines.size() + 2.0));
    emit changed();
}

void AnnotationEditor::commit_text() {
    if (!text_editor_) {
        return;
    }
    QString text = text_editor_->toPlainText();
    while (text.endsWith(QLatin1Char('\n'))) {
        text.chop(1);
    }
    if (!text.trimmed().isEmpty()) {
        Annotation annotation;
        annotation.tool = SnipTool::Text;
        annotation.color = color_;
        annotation.size = text_size_;
        annotation.size_index = text_size_index_;
        annotation.points = {text_origin_};
        annotation.text = text;
        const std::size_t at = text_replaces_ ? std::min(*text_replaces_, annotations_.size()) : annotations_.size();
        annotations_.insert(annotations_.begin() + static_cast<std::ptrdiff_t>(at), std::move(annotation));
    }
    // 改已有文字时内容、颜色都没变：不算一次改动；把文字删光了：相当于删除这条标注，能撤销回来
    if (annotations_ != text_before_) {
        push_history(std::move(text_before_));
    }
    text_before_.clear();
    text_replaces_.reset();
    discard_text_editor();
    renumber();
    emit changed();
}

void AnnotationEditor::discard_text_editor() {
    if (QPlainTextEdit* editor = text_editor_.data()) {
        editor->removeEventFilter(this);
        editor->hide();
        editor->deleteLater();  // 可能正处在它自己的按键事件里，不能直接删
    }
    text_editor_ = nullptr;
    if (QWidget* widget = text_widget_.data()) {
        widget->setFocus();  // 焦点还给宿主，Enter、Esc 等快捷键才能继续用
    }
    text_widget_ = nullptr;
}

bool AnnotationEditor::eventFilter(QObject* watched, QEvent* event) {
    if (watched == text_editor_ && event->type() == QEvent::KeyPress) {
        const auto* key = static_cast<QKeyEvent*>(event);
        const bool enter = key->key() == Qt::Key_Return || key->key() == Qt::Key_Enter;
        // 输入框里回车是换行，Ctrl+Enter 或 Esc 结束输入（Esc 不会顺带退出截图）
        if (key->key() == Qt::Key_Escape || (enter && key->modifiers().testFlag(Qt::ControlModifier))) {
            commit_text();
            return true;
        }
    }
    return QObject::eventFilter(watched, event);
}

}  // namespace mp::ui
