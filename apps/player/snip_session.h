#pragma once

#include <QImage>
#include <QObject>
#include <QPoint>
#include <QPointer>
#include <QRect>
#include <QString>
#include <QTimer>

#include <optional>
#include <vector>

#include "annotation_editor.h"
#include "app_settings.h"
#include "core/snip_geometry.h"
#include "screen_snapshot.h"
#include "snip_toolbar.h"

class QKeyEvent;
class QMouseEvent;
class QPainter;
class QWheelEvent;

namespace mp::ui {

class ElementProbe;
class SnipOverlay;

// 一次截图的结果
struct SnipResult {
    QImage image;             // 选区画面 + 标注（物理像素）；取消、长截图、录 GIF、复制颜色时为空
    AnnotatedImage document;  // 同一张图"还能改"的版本：选区底图 + 标注（坐标已换成选区里的像素坐标）
    QRect rect;               // 选区在虚拟桌面上的位置（物理像素）
    QString text;             // 保存时是文件路径，复制颜色时是颜色值，其余为空
};

// 一次截图：从按下快捷键（画面定格）到复制、保存、贴图、识别文字、翻译或取消为止。
//
// 操作和 PixPin、Snipaste 一致：
//   1. 悬停：鼠标下的窗口、控件自动高亮（网页、新式应用里的按钮、段落也能认出来），单击直接选中；
//      按住拖动则自己框选。旁边的放大镜显示坐标和颜色，按 C 复制色值
//   2. 选好以后出现工具栏：拖边角调整选区、方向键微调，或者选工具在上面标注；画好的标注可以再选中修改
//   3. 完成：复制到剪贴板（Enter、双击）、保存、贴到屏幕上、识别文字、翻译、长截图、录 GIF；Esc 取消，右键重选
// 坐标一律是物理像素（虚拟桌面坐标）；每块显示器一个 SnipOverlay 负责显示和接收输入。
class SnipSession : public QObject, public AnnotationHost {
    Q_OBJECT

public:
    // 这次截图是干什么的。直接按"截图翻译"等快捷键时，选好区域就直接做对应的事，不出标注工具
    enum class Mode {
        Normal,       // 普通截图：出完整工具栏
        Ocr,          // 选好区域就识别文字
        Translate,    // 选好区域就翻译
        LongCapture,  // 选好区域后按"开始"进入长截图
        RecordGif,    // 选好区域后按"开始"录 GIF
    };
    enum class Finish { Cancel, Copy, Save, Pin, Ocr, Translate, LongCapture, RecordGif, ColorCopied };
    Q_ENUM(Finish)

    // probe：识别网页、新式应用里控件的后台工具，可以为空（不识别）
    SnipSession(DesktopSnapshot snapshot, AppSettings settings, Mode mode, ElementProbe* probe,
                QObject* parent = nullptr);
    ~SnipSession() override;

    SnipSession(const SnipSession&) = delete;
    SnipSession& operator=(const SnipSession&) = delete;

    // 一打开就选好这块区域（物理像素），直接进入标注：截取整个屏幕、截取当前窗口用。在 start() 之前调用
    void set_initial_selection(const QRect& rect) { initial_selection_ = rect; }

    // 建好各屏幕的遮罩窗口并显示（只调用一次）
    void start();

    // ---- 遮罩窗口转过来的绘制和输入 ----
    void paint(SnipOverlay& overlay, QPainter& painter);
    void mouse_press(SnipOverlay& overlay, QMouseEvent& event);
    void mouse_move(SnipOverlay& overlay, QMouseEvent& event);
    void mouse_release(SnipOverlay& overlay, QMouseEvent& event);
    void mouse_double_click(SnipOverlay& overlay, QMouseEvent& event);
    void wheel(SnipOverlay& overlay, QWheelEvent& event);
    void key_press(SnipOverlay& overlay, QKeyEvent& event);

    // ---- AnnotationHost：画布坐标就是物理像素 ----
    [[nodiscard]] QWidget* widget_at(QPointF canvas) const override;
    [[nodiscard]] QPointF to_widget(const QWidget* widget, QPointF canvas) const override;
    [[nodiscard]] QPointF to_canvas(const QWidget* widget, QPointF local) const override;
    [[nodiscard]] qreal canvas_per_logical(const QWidget* widget) const override;

signals:
    // 截图结束：遮罩已经隐藏，会话随后自行销毁。长截图、录 GIF 只给选区位置（它们要用之后的实时画面）
    void finished(mp::ui::SnipSession::Finish action, const mp::ui::SnipResult& result);

private:
    enum class Phase {
        Hover,     // 还没选区域：鼠标下的窗口自动高亮
        Creating,  // 按住鼠标正在框选
        Selected,  // 选区已定：调整选区或标注
    };

    // ---- 选区 ----
    void update_hover(QPoint physical);
    void select(const QRect& rect);
    void reset_selection();
    void move_selection(int dx, int dy);
    void resize_selection(int dx, int dy);
    // 拖选区边角时，把正在拖的边吸附到附近的显示器边缘
    [[nodiscard]] QRect snap_edges(QRect rect, snip::Handle handle) const;
    // 把点夹进虚拟桌面范围（鼠标在多屏错位留下的空隙里时会超出）
    [[nodiscard]] QPoint snip_clamp(QPoint point) const;

    // ---- 识别网页、新式应用里的控件（异步） ----
    void request_element();
    void element_found(quint64 ticket, const QRect& rect);

    // ---- 结束 ----
    void finish(Finish action);
    void quick_save();
    void copy_color();
    void close_with(Finish action, const QImage& image, const QString& text);
    [[nodiscard]] QImage render_selection() const;
    // 选区底图 + 换算到选区坐标的标注
    [[nodiscard]] AnnotatedImage selection_document() const;

    // ---- 显示 ----
    void sync_toolbar();
    void place_toolbar();
    void update_cursor(SnipOverlay& overlay, QPoint physical);
    void refresh();
    // 当前所有"会变"的东西（选区边框、把手、尺寸标签、放大镜、标注）占的范围，物理坐标
    [[nodiscard]] QRect dynamic_bounds() const;
    // 不压暗的区域：悬停时是识别出的窗口，之后是选区
    [[nodiscard]] QRect highlight_rect() const;
    // 尺寸标签在某块屏幕遮罩上的位置（本地逻辑坐标）：选区左上角上方，放不下就放进选区里
    [[nodiscard]] QRectF size_label_rect(const SnipOverlay& overlay, const QRect& highlight) const;
    [[nodiscard]] bool magnifier_visible() const;
    void paint_chrome(SnipOverlay& overlay, QPainter& painter) const;
    void paint_magnifier(const SnipOverlay& overlay, QPainter& painter) const;
    [[nodiscard]] QRectF magnifier_rect(const SnipOverlay& overlay) const;
    [[nodiscard]] SnipOverlay* overlay_at(QPoint physical) const;
    [[nodiscard]] QColor pixel_at(QPoint physical) const;
    [[nodiscard]] QString color_text(const QColor& color) const;
    [[nodiscard]] int grip(const SnipOverlay& overlay) const;
    // 选好区域就直接结束的模式（识别文字、翻译）
    [[nodiscard]] bool finishes_on_select() const noexcept { return mode_ == Mode::Ocr || mode_ == Mode::Translate; }

    DesktopSnapshot snapshot_;
    AppSettings settings_;
    Mode mode_;
    QPointer<ElementProbe> probe_;
    QImage dimmed_;  // 压暗的整张截图：选区以外显示它

    std::vector<SnipOverlay*> overlays_;  // [0] 是主遮罩（鼠标所在的屏幕），其余是它的子窗口
    SnipToolbar* toolbar_ = nullptr;
    AnnotationEditor editor_;

    Phase phase_ = Phase::Hover;
    QPoint cursor_;                 // 鼠标位置
    std::optional<QRect> hovered_;  // 悬停时识别出的窗口或控件；鼠标在桌面空白处时是整块显示器
    QRect selection_;
    bool pressed_ = false;  // 左键按着（框选、拖选区）
    QPoint press_pos_;
    snip::Handle drag_handle_ = snip::Handle::None;  // 正在拖的选区把手
    QRect drag_start_;                               // 开始拖时的选区

    QTimer probe_timer_;         // 鼠标停稳一小会儿再去识别控件，免得移动过程中每个像素都查一次
    quint64 probe_ticket_ = 0;   // 每次请求加一，过期的结果直接丢弃
    QRect probe_window_;         // 发出请求时鼠标下的顶层窗口：结果必须在它里面

    bool hex_color_ = true;  // 颜色值显示成 #RRGGBB 还是 R, G, B
    QRect last_dynamic_;     // 上次画过的"会变"的区域，下次刷新时要一起擦掉
    bool finished_ = false;
    std::optional<QRect> initial_selection_;  // 见 set_initial_selection
};

}  // namespace mp::ui
