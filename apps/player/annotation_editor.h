#pragma once

#include <QColor>
#include <QImage>
#include <QObject>
#include <QPlainTextEdit>
#include <QPointF>
#include <QPointer>
#include <QRectF>
#include <QWidget>

#include <map>
#include <optional>
#include <vector>

#include "annotation.h"

class QKeyEvent;
class QPainter;

namespace mp::ui {

// 标注编辑器的宿主。编辑器只认"画布坐标"，宿主负责它和具体控件之间的换算：
// - 截图遮罩：画布坐标 = 虚拟桌面物理像素，一块屏幕一个遮罩窗口，各有各的缩放比例
// - 图片编辑窗口：画布坐标 = 图片像素，窗口还能缩放
class AnnotationHost {
public:
    virtual ~AnnotationHost() = default;

    // 画布上这个点落在哪个控件上（文字输入框要放进这个控件里）
    [[nodiscard]] virtual QWidget* widget_at(QPointF canvas) const = 0;
    [[nodiscard]] virtual QPointF to_widget(const QWidget* widget, QPointF canvas) const = 0;
    [[nodiscard]] virtual QPointF to_canvas(const QWidget* widget, QPointF local) const = 0;
    // 这个控件上一个逻辑像素等于多少画布单位。标注粗细、把手大小、点选的容差都按它换算，
    // 保证在屏幕上看起来一样大。例：150% 的屏幕上是 1.5；图片缩小一半显示时是 2
    [[nodiscard]] virtual qreal canvas_per_logical(const QWidget* widget) const = 0;
};

// 一组标注的编辑：画新的、选中已有的（拖动、拖把手改大小、改颜色粗细、Delete 删除、双击改文字），
// 撤销重做，以及工具、颜色、粗细的记忆。截图遮罩和图片编辑窗口共用。
//
// 鼠标操作的约定（和 Snipaste、PixPin 一致）：
// - 没选工具时点在标注上就选中它；选了矩形、箭头这类形状工具时，点在已有形状上也是选中，点在空白处画新的
// - 拿着画笔、荧光笔、马赛克时一律是画，免得一笔压着上一笔被当成选中
class AnnotationEditor : public QObject {
    Q_OBJECT

public:
    explicit AnnotationEditor(AnnotationHost& host, QObject* parent = nullptr);
    ~AnnotationEditor() override;

    AnnotationEditor(const AnnotationEditor&) = delete;
    AnnotationEditor& operator=(const AnnotationEditor&) = delete;

    // 被标注的底图（马赛克从它取色），origin 是底图左上角的画布坐标
    void set_base_image(const QImage& image, QPointF origin);
    // 换上一整套标注（接着编辑贴图、历史里的图时用），撤销记录清空。
    // mosaic_block：已有马赛克的格子边长（画布单位），0 表示按 kDefaultMosaicBlock
    void set_annotations(std::vector<Annotation> annotations, int mosaic_block);
    // 马赛克格子边长（画布单位）：第一次用马赛克时按落笔处的缩放比例定下来，之后不变，
    // 贴图、历史里重画时用同一个值，打码的格子才和截图时一样大。还没用过马赛克时为 0
    [[nodiscard]] int mosaic_block() const noexcept { return mosaic_block_; }

    [[nodiscard]] SnipTool tool() const noexcept { return tool_; }
    void set_tool(SnipTool tool);
    // 工具栏该显示的样式：选中了标注就是那条标注的，否则是当前工具的
    [[nodiscard]] SnipTool style_tool() const;
    [[nodiscard]] QColor style_color() const;
    [[nodiscard]] int style_size_index() const;
    // 改颜色、粗细：作为之后画标注的样式记住；选中了标注或正在输入文字时同时改它们
    void set_color(const QColor& color);
    void set_size_index(int index);

    // ---- 鼠标键盘。返回 true 表示编辑器处理了，宿主不要再处理（如拿去调整选区） ----
    // area：允许画新标注的范围（截图时是选区，编辑图片时是整张图），画布坐标
    bool press(QWidget* widget, QPointF canvas, const QRectF& area);
    // 按住 Shift：矩形画成正方形、直线锁定 45°、画笔拉直线
    bool move(QPointF canvas, Qt::KeyboardModifiers modifiers);
    bool release();
    // 双击文字标注：重新编辑它
    bool double_click(QWidget* widget, QPointF canvas);
    // Delete / Backspace 删除选中的标注
    bool key_press(const QKeyEvent& event);
    // 鼠标停在标注上显示移动光标、停在把手上显示缩放光标；没有特别的光标时返回空，由宿主决定
    [[nodiscard]] std::optional<Qt::CursorShape> cursor_at(const QWidget* widget, QPointF canvas) const;

    [[nodiscard]] bool busy() const noexcept { return drag_ != Drag::None; }  // 正在画或正在拖标注
    [[nodiscard]] bool editing_text() const noexcept { return text_editor_ != nullptr; }
    [[nodiscard]] bool has_selection() const noexcept { return selected_.has_value(); }
    [[nodiscard]] bool empty() const noexcept { return annotations_.empty() && !drawing_ && !text_editor_; }
    [[nodiscard]] const std::vector<Annotation>& annotations() const noexcept { return annotations_; }

    // 结束文字输入（有内容就变成一条标注）
    void commit_text();
    void deselect();
    // 清空所有标注和撤销记录（截图时重新框选）
    void clear();

    [[nodiscard]] bool can_undo() const noexcept { return !undo_.empty(); }
    [[nodiscard]] bool can_redo() const noexcept { return !redo_.empty(); }
    void undo();
    void redo();

    // 画所有标注（含正在画的那一笔），painter 在画布坐标系里
    void paint(QPainter& painter) const;
    // 画选中标注的虚线框和把手、文字输入框的虚线框。scale = 画布单位 / 逻辑像素，让它们在屏幕上大小固定
    void paint_decorations(QPainter& painter, qreal scale) const;
    // 文字输入框在画布上的范围（宿主据此局部刷新）；没在输入时为空
    [[nodiscard]] std::optional<QRectF> text_editor_rect() const;

signals:
    // 标注、选中状态、撤销记录有变化：宿主重画，工具栏刷新撤销按钮和样式
    void changed();

protected:
    // 文字输入框里 Esc、Ctrl+Enter 结束输入
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    enum class Drag {
        None,
        Draw,    // 画新标注
        Move,    // 整体拖动选中的标注
        Handle,  // 拖选中标注的把手
    };

    [[nodiscard]] std::optional<std::size_t> hit(QPointF canvas, qreal tolerance) const;
    [[nodiscard]] int handle_at(QPointF canvas, qreal tolerance) const;
    [[nodiscard]] int size_index_of(SnipTool tool) const;
    [[nodiscard]] qreal scale_at(QPointF canvas) const;
    void select(std::size_t index);
    void push_history(std::vector<Annotation> before);
    void renumber();
    void ensure_mosaic(qreal scale);
    void start_text(QWidget* widget, QPointF canvas, std::optional<std::size_t> existing);
    void style_text_editor();
    void fit_text_editor();
    void discard_text_editor();
    void save_style() const;

    AnnotationHost& host_;
    QImage base_;
    QPointF base_origin_;
    QImage mosaic_;  // 底图打好马赛克的版本，第一次用马赛克时才生成（大图要几十毫秒）
    int mosaic_block_ = 0;  // 马赛克格子边长（画布单位），见 mosaic_block()

    SnipTool tool_ = SnipTool::None;
    QColor color_;
    std::map<SnipTool, int> size_indexes_;  // 每个工具各自记住粗细档位

    std::vector<Annotation> annotations_;
    // 撤销、重做：每次改动前把整份标注存一份。标注数量不多，存快照比记录每种操作的反操作简单可靠
    std::vector<std::vector<Annotation>> undo_;
    std::vector<std::vector<Annotation>> redo_;
    std::optional<std::size_t> selected_;

    Drag drag_ = Drag::None;
    std::optional<Annotation> drawing_;   // 正在画的那一笔
    QPointF drag_start_;                  // 开始拖时鼠标的画布坐标
    Annotation drag_original_;            // 开始拖时那条标注的样子
    int drag_handle_ = -1;                // 拖的是第几个把手
    std::vector<Annotation> drag_before_; // 开始拖之前的整份标注，松手后有变化才记进撤销

    // 输入框是宿主控件的子控件：宿主（截图遮罩）先销毁时它会跟着没掉，所以用 QPointer 防止悬空
    QPointer<QPlainTextEdit> text_editor_;
    QPointer<QWidget> text_widget_;            // 输入框所在的控件
    QPointF text_origin_;                      // 输入框左上角（画布坐标）
    qreal text_size_ = 0;                      // 字号（画布单位）
    int text_size_index_ = 1;
    std::optional<std::size_t> text_replaces_;  // 重新编辑已有文字时，原来那条在列表里的位置
    std::vector<Annotation> text_before_;       // 开始输入之前的整份标注，用于撤销
};

}  // namespace mp::ui
