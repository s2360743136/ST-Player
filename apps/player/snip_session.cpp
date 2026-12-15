#include "snip_session.h"

#include <QApplication>
#include <QClipboard>
#include <QDir>
#include <QFileInfo>
#include <QFontMetricsF>
#include <QKeyEvent>
#include <QLineF>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPainter>
#include <QSettings>
#include <QWheelEvent>
#include <QtMath>

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

#include "element_probe.h"
#include "icons.h"
#include "image_io.h"
#include "snip_overlay.h"
#include "theme.h"

namespace mp::ui {

namespace {

constexpr int kDimAlpha = 120;             // 选区以外压暗的程度（0~255），能看清下面是什么又能突出选区
constexpr qreal kGrip = 6.0;               // 选区把手的判定半径（逻辑像素）
constexpr qreal kHandleRadius = 4.0;       // 把手画出来的半径（逻辑像素）
constexpr qreal kDragThreshold = 3.0;      // 按下后移动超过 3 个逻辑像素才算框选，否则算单击选中窗口
constexpr int kMinSelection = 3;           // 框出来宽或高不到 3 像素：多半是手抖，当作单击
constexpr qreal kSnapDistance = 2.0;       // 拖选区的边到显示器边缘 2 个逻辑像素以内就吸附上去
constexpr int kMagnifierColumns = 21;      // 放大镜显示鼠标周围 21×15 个像素（奇数，鼠标正好在中心格）
constexpr int kMagnifierRows = 15;
constexpr qreal kMagnifierCell = 7.0;      // 每个像素放大成 7×7 个逻辑像素
constexpr int kMagnifierOffset = 20;       // 放大镜离鼠标的距离（逻辑像素）
constexpr qreal kChromeMargin = 12.0;      // 选区边框、把手伸出选区外的范围（逻辑像素），尺寸标签另算
constexpr int kBigStep = 10;               // Shift+方向键一次移动 10 像素
constexpr int kWheelNotch = 120;           // 鼠标滚轮一格
// 鼠标停稳 120 毫秒再去识别网页里的控件：移动过程中不查，查一次要跨进程问目标程序，可能要几十毫秒
constexpr int kProbeDelayMs = 120;

// 两个像素之间（含两端）的矩形。和"两点围成"的区别：从第 0 列拖到第 1919 列得到的是 1920 宽，
// 鼠标拖到屏幕最右边那一列也能把它选进来
QRect pixel_span(QPoint a, QPoint b) {
    return QRect(QPoint(std::min(a.x(), b.x()), std::min(a.y(), b.y())),
                 QPoint(std::max(a.x(), b.x()), std::max(a.y(), b.y())));  // QRect 的这个构造函数含右下角
}

QFont info_font() {
    QFont font = QApplication::font();
    font.setPixelSize(12);
    return font;
}

// 尺寸标签的文字：实际截出来的物理像素大小
QString size_text(const QRect& rect) { return QStringLiteral("%1 × %2").arg(rect.width()).arg(rect.height()); }

// 半透明黑底的小标签（选区尺寸）
void draw_bubble(QPainter& painter, const QRectF& box, const QString& text) {
    painter.setPen(Qt::NoPen);
    painter.setBrush(QColor(0, 0, 0, 200));
    painter.drawRoundedRect(box, 4, 4);
    painter.setPen(Qt::white);
    painter.drawText(box, Qt::AlignCenter, text);
}

}  // namespace

SnipSession::SnipSession(DesktopSnapshot snapshot, AppSettings settings, Mode mode, ElementProbe* probe,
                         QObject* parent)
    : QObject(parent),
      snapshot_(std::move(snapshot)),
      settings_(std::move(settings)),
      mode_(mode),
      probe_(probe),
      editor_(*this, this) {
    editor_.set_base_image(snapshot_.image, snapshot_.bounds.topLeft());
    connect(&editor_, &AnnotationEditor::changed, this, [this] {
        sync_toolbar();
        refresh();
    });
    probe_timer_.setSingleShot(true);
    probe_timer_.setInterval(kProbeDelayMs);
    connect(&probe_timer_, &QTimer::timeout, this, &SnipSession::request_element);
    if (probe_ && settings_.detect_elements) {
        connect(probe_, &ElementProbe::found, this, &SnipSession::element_found);
    }
}

SnipSession::~SnipSession() {
    // 其它遮罩、工具栏、文字输入框都是主遮罩的子对象，删主遮罩时一起删掉
    if (!overlays_.empty()) {
        delete overlays_.front();
    }
}

void SnipSession::start() {
    dimmed_ = snapshot_.image.copy();
    {
        QPainter painter(&dimmed_);
        painter.fillRect(dimmed_.rect(), QColor(0, 0, 0, kDimAlpha));
    }
    cursor_ = cursor_physical_pos();

    // 鼠标所在的显示器排第一个，作为主遮罩：键盘焦点给它，工具栏也先放在它上面
    std::vector<const MonitorShot*> ordered;
    for (const MonitorShot& monitor : snapshot_.monitors) {
        if (monitor.rect.contains(cursor_)) {
            ordered.insert(ordered.begin(), &monitor);
        } else {
            ordered.push_back(&monitor);
        }
    }
    SnipOverlay* main = nullptr;
    for (const MonitorShot* monitor : ordered) {
        auto* overlay = new SnipOverlay(*this, *monitor, main);
        if (main == nullptr) {
            main = overlay;
            // 应用程序级模态：播放器这时正开着别的模态对话框（如录制设置）的话，后打开的模态窗口优先，
            // 遮罩照样能接收鼠标键盘。其它屏幕的遮罩是主遮罩的子窗口，不会被它的模态挡住
            overlay->setWindowModality(Qt::ApplicationModal);
        }
        overlays_.push_back(overlay);
    }

    toolbar_ = new SnipToolbar(main);
    toolbar_->hide();
    if (mode_ == Mode::LongCapture || mode_ == Mode::RecordGif) {
        // 长截图、录 GIF 只需要确认区域：不要标注工具，"完成"按钮换成"开始"
        toolbar_->set_tools_visible(false);
        for (const auto action : {SnipToolbar::Action::Ocr, SnipToolbar::Action::Translate,
                                  SnipToolbar::Action::LongCapture, SnipToolbar::Action::RecordGif,
                                  SnipToolbar::Action::Pin, SnipToolbar::Action::Save}) {
            toolbar_->set_action_visible(action, false);
        }
        toolbar_->set_done(make_icon(mode_ == Mode::LongCapture ? Icon::LongCapture : Icon::RecordRegion, Qt::white),
                           mode_ == Mode::LongCapture ? QStringLiteral("开始长截图 (Enter)")
                                                      : QStringLiteral("开始录制 GIF (Enter)"));
    }
    connect(toolbar_, &SnipToolbar::tool_clicked, this,
            [this](SnipTool tool) { editor_.set_tool(tool == editor_.tool() ? SnipTool::None : tool); });
    connect(toolbar_, &SnipToolbar::color_chosen, &editor_, &AnnotationEditor::set_color);
    connect(toolbar_, &SnipToolbar::size_chosen, &editor_, &AnnotationEditor::set_size_index);
    connect(toolbar_, &SnipToolbar::action_triggered, this, [this](SnipToolbar::Action action) {
        switch (action) {
            case SnipToolbar::Action::Undo:
                editor_.undo();
                break;
            case SnipToolbar::Action::Redo:
                editor_.redo();
                break;
            case SnipToolbar::Action::Ocr:
                finish(Finish::Ocr);
                break;
            case SnipToolbar::Action::Translate:
                finish(Finish::Translate);
                break;
            case SnipToolbar::Action::LongCapture:
                finish(Finish::LongCapture);
                break;
            case SnipToolbar::Action::RecordGif:
                finish(Finish::RecordGif);
                break;
            case SnipToolbar::Action::Pin:
                finish(Finish::Pin);
                break;
            case SnipToolbar::Action::Save:
                finish(Finish::Save);
                break;
            case SnipToolbar::Action::Cancel:
                finish(Finish::Cancel);
                break;
            case SnipToolbar::Action::Copy:
                // "完成"按钮：普通截图是复制；长截图、录 GIF 模式下是"开始"
                finish(mode_ == Mode::LongCapture ? Finish::LongCapture
                                                  : (mode_ == Mode::RecordGif ? Finish::RecordGif : Finish::Copy));
                break;
        }
    });
    sync_toolbar();

    update_hover(cursor_);
    for (SnipOverlay* overlay : overlays_) {
        overlay->show();
    }
    main->raise();
    main->activateWindow();
    main->setFocus();
    // 第一次显示会整屏画一遍（含初始高亮的窗口和放大镜），记下来，鼠标一动就能把这些旧内容擦掉
    last_dynamic_ = dynamic_bounds();
    if (initial_selection_) {
        // 截取整个屏幕、截取当前窗口：直接选好，出工具栏
        select(*initial_selection_);
        if (!finished_) {
            refresh();
        }
    }
}

// ============================================================================
// AnnotationHost
// ============================================================================

QWidget* SnipSession::widget_at(QPointF canvas) const { return overlay_at(canvas.toPoint()); }

QPointF SnipSession::to_widget(const QWidget* widget, QPointF canvas) const {
    return static_cast<const SnipOverlay*>(widget)->to_local(canvas);
}

QPointF SnipSession::to_canvas(const QWidget* widget, QPointF local) const {
    const auto* overlay = static_cast<const SnipOverlay*>(widget);
    return QPointF(overlay->physical_rect().topLeft()) + local * overlay->scale();
}

qreal SnipSession::canvas_per_logical(const QWidget* widget) const {
    return widget != nullptr ? static_cast<const SnipOverlay*>(widget)->scale() : 1.0;
}

// ============================================================================
// 绘制
// ============================================================================

void SnipSession::paint(SnipOverlay& overlay, QPainter& painter) {
    const QRect monitor = overlay.physical_rect();
    const QPoint origin = snapshot_.bounds.topLeft();  // 截图画面左上角对应的物理坐标

    painter.save();
    // 换成物理像素坐标系：先抵消窗口的缩放比例，再平移到这块屏幕的位置。
    // 显式关闭插值，确保定格画面按 1:1 物理像素贴合屏幕，不会因 150% 等非整数缩放发糊
    painter.setRenderHint(QPainter::SmoothPixmapTransform, false);
    painter.scale(1.0 / overlay.scale(), 1.0 / overlay.scale());
    painter.translate(-QPointF(monitor.topLeft()));
    painter.drawImage(monitor.topLeft(), dimmed_, monitor.translated(-origin));
    const QRect bright = highlight_rect().intersected(monitor);
    if (!bright.isEmpty()) {
        painter.drawImage(bright.topLeft(), snapshot_.image, bright.translated(-origin));
    }
    if (phase_ == Phase::Selected) {
        painter.save();
        painter.setClipRect(selection_);  // 标注只在选区里可见，和最终截出来的图一致
        editor_.paint(painter);
        painter.restore();
        editor_.paint_decorations(painter, overlay.scale());
    }
    painter.restore();

    paint_chrome(overlay, painter);
}

void SnipSession::paint_chrome(SnipOverlay& overlay, QPainter& painter) const {
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setFont(info_font());
    const QRect highlight = highlight_rect();
    if (!highlight.isEmpty()) {
        const QRectF local = overlay.to_local(QRectF(highlight));
        painter.setPen(QPen(theme::kAccent, phase_ == Phase::Hover ? 2.0 : 1.5));
        painter.setBrush(Qt::NoBrush);
        painter.drawRect(local);

        // 八个把手：只在"调整选区"状态（没选标注工具）时显示
        if (phase_ == Phase::Selected && editor_.tool() == SnipTool::None) {
            const QPointF c = local.center();
            const QPointF handles[] = {local.topLeft(),          {c.x(), local.top()},    local.topRight(),
                                       {local.right(), c.y()},   local.bottomRight(),     {c.x(), local.bottom()},
                                       local.bottomLeft(),       {local.left(), c.y()}};
            painter.setPen(QPen(theme::kAccent, 1.5));
            painter.setBrush(Qt::white);
            for (const QPointF& handle : handles) {
                painter.drawEllipse(handle, kHandleRadius, kHandleRadius);
            }
        }

        // 尺寸标签只画在选区左上角所在的那块屏幕上，免得多屏时重复
        if (overlay.physical_rect().contains(highlight.topLeft())) {
            draw_bubble(painter, size_label_rect(overlay, highlight), size_text(highlight));
        }
    }

    if (magnifier_visible() && overlay.physical_rect().contains(cursor_)) {
        paint_magnifier(overlay, painter);
    }
}

bool SnipSession::magnifier_visible() const {
    if (!settings_.show_magnifier) {
        return false;
    }
    // 悬停、框选时一直显示；调整选区时只在拖边角（需要对准像素）时显示，整体移动时不挡视线
    return phase_ == Phase::Hover || phase_ == Phase::Creating ||
           (phase_ == Phase::Selected && pressed_ && drag_handle_ != snip::Handle::None &&
            drag_handle_ != snip::Handle::Move);
}

QRectF SnipSession::magnifier_rect(const SnipOverlay& overlay) const {
    const QFontMetricsF metrics(info_font());
    const QSizeF zoom(kMagnifierColumns * kMagnifierCell, kMagnifierRows * kMagnifierCell);
    const QSizeF box(zoom.width(), zoom.height() + metrics.height() * 3 + 16.0);  // 下面三行文字
    const QPointF cursor = overlay.to_local(QPointF(cursor_));
    const snip::Point position =
        snip::place_near_cursor({qRound(cursor.x()), qRound(cursor.y())},
                                {static_cast<int>(std::ceil(box.width())), static_cast<int>(std::ceil(box.height()))},
                                {0, 0, overlay.width(), overlay.height()}, kMagnifierOffset);
    return {QPointF(position.x, position.y), box};
}

void SnipSession::paint_magnifier(const SnipOverlay& overlay, QPainter& painter) const {
    const QRectF box = magnifier_rect(overlay);
    const QRectF zoom(box.topLeft(), QSizeF(kMagnifierColumns * kMagnifierCell, kMagnifierRows * kMagnifierCell));
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing, false);
    painter.setRenderHint(QPainter::SmoothPixmapTransform, false);  // 不插值：一个像素就是一个清清楚楚的方块
    painter.fillRect(zoom, Qt::black);  // 鼠标在桌面边缘时，超出桌面的格子显示黑色
    const QRect source(cursor_.x() - kMagnifierColumns / 2, cursor_.y() - kMagnifierRows / 2, kMagnifierColumns,
                       kMagnifierRows);
    const QRect valid = source.intersected(snapshot_.bounds);
    if (!valid.isEmpty()) {
        const QRectF target(zoom.left() + (valid.left() - source.left()) * kMagnifierCell,
                            zoom.top() + (valid.top() - source.top()) * kMagnifierCell,
                            valid.width() * kMagnifierCell, valid.height() * kMagnifierCell);
        painter.drawImage(target, snapshot_.image, valid.translated(-snapshot_.bounds.topLeft()));
    }
    // 十字准星：中心那一行、一列染上半透明主题色，中心格描白边
    QColor cross = theme::kAccent;
    cross.setAlpha(80);
    const qreal center_x = zoom.left() + (kMagnifierColumns / 2) * kMagnifierCell;
    const qreal center_y = zoom.top() + (kMagnifierRows / 2) * kMagnifierCell;
    painter.fillRect(QRectF(zoom.left(), center_y, zoom.width(), kMagnifierCell), cross);
    painter.fillRect(QRectF(center_x, zoom.top(), kMagnifierCell, zoom.height()), cross);
    painter.setBrush(Qt::NoBrush);
    painter.setPen(QPen(Qt::white, 1.0));
    painter.drawRect(QRectF(center_x, center_y, kMagnifierCell, kMagnifierCell));
    painter.setPen(QPen(theme::kBorder, 1.0));
    painter.drawRect(zoom);

    // 下面的信息：位置或尺寸、颜色、按键提示
    const QRectF info(zoom.left(), zoom.bottom(), zoom.width(), box.bottom() - zoom.bottom());
    painter.fillRect(info, QColor(24, 24, 27, 235));
    const QFontMetricsF metrics(painter.font());
    const qreal line = metrics.height();
    const QRectF text_area = info.adjusted(8.0, 6.0, -8.0, -6.0);
    const QString first = phase_ == Phase::Hover
                              ? QStringLiteral("坐标 %1, %2").arg(cursor_.x()).arg(cursor_.y())
                              : QStringLiteral("%1 × %2").arg(selection_.width()).arg(selection_.height());
    painter.setPen(Qt::white);
    painter.drawText(QRectF(text_area.left(), text_area.top(), text_area.width(), line), Qt::AlignVCenter, first);
    const QColor color = pixel_at(cursor_);
    const QRectF swatch(text_area.left(), text_area.top() + line + 3.0, line - 4.0, line - 4.0);
    painter.fillRect(swatch, color);
    painter.setPen(QPen(QColor(255, 255, 255, 120), 1.0));
    painter.drawRect(swatch);
    painter.setPen(Qt::white);
    painter.drawText(QRectF(swatch.right() + 6.0, text_area.top() + line, text_area.width(), line), Qt::AlignVCenter,
                     color_text(color));
    painter.setPen(theme::kTextSecondary);
    // 字体偏大（系统放大了文字）时宁可省略也不要超出放大镜
    const QString hint = metrics.elidedText(QStringLiteral("C 复制颜色 · Shift 切换"), Qt::ElideRight, text_area.width());
    painter.drawText(QRectF(text_area.left(), text_area.top() + line * 2, text_area.width(), line), Qt::AlignVCenter,
                     hint);
    painter.restore();
}

QRectF SnipSession::size_label_rect(const SnipOverlay& overlay, const QRect& highlight) const {
    const QFontMetricsF metrics(info_font());
    const QSizeF size(metrics.horizontalAdvance(size_text(highlight)) + 14.0, metrics.height() + 8.0);
    const QPointF top_left = overlay.to_local(QPointF(highlight.topLeft()));
    QPointF position = top_left + QPointF(0.0, -size.height() - 4.0);
    if (position.y() < 0.0) {
        position = top_left + QPointF(4.0, 4.0);  // 上面没地方（选区贴着屏幕顶边）就放进选区里
    }
    return {position, size};
}

QRect SnipSession::highlight_rect() const {
    if (phase_ == Phase::Hover) {
        return hovered_.value_or(QRect());
    }
    return selection_;
}

QRect SnipSession::dynamic_bounds() const {
    qreal max_scale = 1.0;
    for (const SnipOverlay* overlay : overlays_) {
        max_scale = std::max(max_scale, overlay->scale());
    }
    const int margin = qCeil(kChromeMargin * max_scale);
    QRect bounds;
    const QRect highlight = highlight_rect();
    if (!highlight.isEmpty()) {
        bounds = highlight.adjusted(-margin, -margin, margin, margin);
        // 尺寸标签可能比选区还宽（选区很小时），按它的实际位置算进去
        if (const SnipOverlay* overlay = overlay_at(highlight.topLeft());
            overlay != nullptr && overlay->physical_rect().contains(highlight.topLeft())) {
            const QRectF label = size_label_rect(*overlay, highlight);
            bounds = bounds.united(
                QRect(overlay->to_physical(label.topLeft()), overlay->to_physical(label.bottomRight())).adjusted(-2, -2, 2, 2));
        }
    }
    if (magnifier_visible()) {
        if (const SnipOverlay* overlay = overlay_at(cursor_)) {
            const QRectF local = magnifier_rect(*overlay);
            const QRect physical(overlay->to_physical(local.topLeft()), overlay->to_physical(local.bottomRight()));
            bounds = bounds.united(physical.adjusted(-2, -2, 2, 2));
        }
    }
    // 文字输入框可能伸出选区外（字打得多），它的虚线框也要擦干净
    if (const std::optional<QRectF> text = editor_.text_editor_rect()) {
        bounds = bounds.united(text->toAlignedRect().adjusted(-margin, -margin, margin, margin));
    }
    return bounds;
}

void SnipSession::refresh() {
    // 只重画"上次画过的会变区域"和"这次要画的会变区域"：4K 屏上整屏重画一次要十几毫秒，跟手感会变差
    const QRect now = dynamic_bounds();
    const QRect dirty = now.united(last_dynamic_);
    last_dynamic_ = now;
    for (SnipOverlay* overlay : overlays_) {
        overlay->refresh(dirty);
    }
}

SnipOverlay* SnipSession::overlay_at(QPoint physical) const {
    SnipOverlay* nearest = overlays_.empty() ? nullptr : overlays_.front();
    qint64 best = std::numeric_limits<qint64>::max();
    for (SnipOverlay* overlay : overlays_) {
        const QRect rect = overlay->physical_rect();
        if (rect.contains(physical)) {
            return overlay;
        }
        const qint64 dx = std::max({rect.left() - physical.x(), 0, physical.x() - rect.right()});
        const qint64 dy = std::max({rect.top() - physical.y(), 0, physical.y() - rect.bottom()});
        if (dx * dx + dy * dy < best) {
            best = dx * dx + dy * dy;
            nearest = overlay;
        }
    }
    return nearest;
}

QColor SnipSession::pixel_at(QPoint physical) const {
    const QPoint point = physical - snapshot_.bounds.topLeft();
    return snapshot_.image.rect().contains(point) ? snapshot_.image.pixelColor(point) : QColor(Qt::black);
}

QString SnipSession::color_text(const QColor& color) const {
    if (hex_color_) {
        return color.name(QColor::HexRgb).toUpper();
    }
    return QStringLiteral("%1, %2, %3").arg(color.red()).arg(color.green()).arg(color.blue());
}

int SnipSession::grip(const SnipOverlay& overlay) const { return qRound(kGrip * overlay.scale()); }

void SnipSession::sync_toolbar() {
    if (toolbar_ == nullptr) {
        return;
    }
    const QSize before = toolbar_->size();
    toolbar_->set_tool(editor_.tool());
    toolbar_->set_style(editor_.style_tool() != SnipTool::None, editor_.style_color(), editor_.style_size_index());
    toolbar_->set_history(editor_.can_undo(), editor_.can_redo());
    if (toolbar_->size() != before) {
        place_toolbar();  // 第二排出现或消失，高度变了，重新摆放
    }
}

void SnipSession::place_toolbar() {
    if (phase_ != Phase::Selected || pressed_ || selection_.isEmpty() || finishes_on_select()) {
        toolbar_->hide();
        return;
    }
    // 工具栏跟着选区右下角走：放在右下角所在的那块屏幕上
    SnipOverlay* target = overlay_at(QPoint(selection_.right(), selection_.bottom()));
    if (toolbar_->parentWidget() != target) {
        toolbar_->setParent(target);  // 换父窗口后控件会被隐藏，下面重新 show
    }
    toolbar_->adjustSize();
    const qreal scale = target->scale();
    const QSize size = toolbar_->size();
    const snip::Point position =
        snip::place_toolbar(to_snip(selection_),
                            {qCeil(size.width() * scale), qCeil(size.height() * scale)},
                            to_snip(target->physical_rect()), qRound(8 * scale));
    toolbar_->move(target->to_local(QPointF(position.x, position.y)).toPoint());
    toolbar_->show();
    toolbar_->raise();
}

void SnipSession::update_cursor(SnipOverlay& overlay, QPoint physical) {
    Qt::CursorShape shape = Qt::CrossCursor;
    if (phase_ == Phase::Selected) {
        // 停在标注上、标注的把手上：移动、缩放光标
        if (const std::optional<Qt::CursorShape> annotation = editor_.cursor_at(&overlay, QPointF(physical))) {
            overlay.setCursor(*annotation);
            return;
        }
        if (editor_.tool() == SnipTool::None) {
            switch (snip::hit_test(to_snip(selection_), to_snip(physical), grip(overlay))) {
                case snip::Handle::Left:
                case snip::Handle::Right:
                    shape = Qt::SizeHorCursor;
                    break;
                case snip::Handle::Top:
                case snip::Handle::Bottom:
                    shape = Qt::SizeVerCursor;
                    break;
                case snip::Handle::TopLeft:
                case snip::Handle::BottomRight:
                    shape = Qt::SizeFDiagCursor;
                    break;
                case snip::Handle::TopRight:
                case snip::Handle::BottomLeft:
                    shape = Qt::SizeBDiagCursor;
                    break;
                case snip::Handle::Move:
                    shape = Qt::SizeAllCursor;
                    break;
                case snip::Handle::None:
                    // 没有标注时在选区外按下会重新框选，用十字；有标注时外面点不了，用箭头
                    shape = editor_.empty() ? Qt::CrossCursor : Qt::ArrowCursor;
                    break;
            }
        } else if (!selection_.contains(physical)) {
            shape = Qt::ArrowCursor;
        } else if (editor_.tool() == SnipTool::Text) {
            shape = Qt::IBeamCursor;
        }
    }
    overlay.setCursor(shape);
}

// ============================================================================
// 鼠标、键盘
// ============================================================================

void SnipSession::mouse_press(SnipOverlay& overlay, QMouseEvent& event) {
    const QPoint point = overlay.to_physical(event.position());
    cursor_ = point;
    if (event.button() == Qt::RightButton) {
        editor_.commit_text();
        if (phase_ == Phase::Hover) {
            finish(Finish::Cancel);
        } else if (editor_.tool() != SnipTool::None || editor_.has_selection()) {
            // 先退出标注工具（或取消选中），再右键才放弃选区，免得一下子丢掉画好的标注
            editor_.set_tool(SnipTool::None);
        } else {
            reset_selection();
        }
        refresh();
        return;
    }
    if (event.button() != Qt::LeftButton) {
        return;
    }

    if (phase_ == Phase::Hover) {
        pressed_ = true;
        press_pos_ = point;
    } else if (phase_ == Phase::Selected) {
        // 先给标注：点中已有标注就是选中、拖动它；拿着工具时在选区里画新的
        if (editor_.press(&overlay, QPointF(point), QRectF(selection_))) {
            refresh();
            return;
        }
        if (editor_.tool() == SnipTool::None) {
            const snip::Handle handle = snip::hit_test(to_snip(selection_), to_snip(point), grip(overlay));
            if (handle != snip::Handle::None) {
                pressed_ = true;
                press_pos_ = point;
                drag_handle_ = handle;
                drag_start_ = selection_;
                toolbar_->hide();  // 拖动时工具栏碍事，松手后再出现在新位置
            } else if (editor_.empty()) {
                // 选区外按下：重新框选（单击则选中鼠标下的窗口）
                reset_selection();
                pressed_ = true;
                press_pos_ = point;
            }
        }
    }
    refresh();
}

void SnipSession::mouse_move(SnipOverlay& overlay, QMouseEvent& event) {
    const QPoint point = overlay.to_physical(event.position());
    cursor_ = point;
    switch (phase_) {
        case Phase::Hover:
            if (pressed_ && QLineF(point, press_pos_).length() >= kDragThreshold * overlay.scale()) {
                phase_ = Phase::Creating;
                probe_timer_.stop();
                selection_ = pixel_span(press_pos_, snip_clamp(point));
            } else if (!pressed_) {
                update_hover(point);
            }
            break;
        case Phase::Creating:
            selection_ = pixel_span(press_pos_, snip_clamp(point));
            break;
        case Phase::Selected:
            if (editor_.busy()) {
                editor_.move(QPointF(point), event.modifiers());
            } else if (pressed_ && drag_handle_ != snip::Handle::None) {
                const QRect moved = to_qrect(snip::drag_handle(to_snip(drag_start_), drag_handle_,
                                                               to_snip(point - press_pos_), to_snip(snapshot_.bounds)));
                selection_ = snap_edges(moved, drag_handle_);
            } else {
                update_cursor(overlay, point);
            }
            break;
    }
    refresh();
}

void SnipSession::mouse_release(SnipOverlay& overlay, QMouseEvent& event) {
    if (event.button() != Qt::LeftButton) {
        return;
    }
    cursor_ = overlay.to_physical(event.position());
    if (phase_ == Phase::Hover && pressed_) {
        // 没拖动，是单击：选中鼠标下识别出的窗口或控件（桌面空白处则是整块显示器）
        pressed_ = false;
        if (hovered_) {
            select(*hovered_);
        }
    } else if (phase_ == Phase::Creating) {
        pressed_ = false;
        if (selection_.width() < kMinSelection || selection_.height() < kMinSelection) {
            phase_ = Phase::Hover;
            update_hover(cursor_);
            if (hovered_) {
                select(*hovered_);
            }
        } else {
            select(selection_);
        }
    } else if (phase_ == Phase::Selected) {
        editor_.release();
        if (pressed_) {
            pressed_ = false;
            drag_handle_ = snip::Handle::None;
            place_toolbar();
        }
        update_cursor(overlay, cursor_);
    }
    if (!finished_) {
        refresh();
    }
}

void SnipSession::mouse_double_click(SnipOverlay& overlay, QMouseEvent& event) {
    if (event.button() != Qt::LeftButton) {
        return;
    }
    const QPoint point = overlay.to_physical(event.position());
    if (phase_ == Phase::Selected && editor_.double_click(&overlay, QPointF(point))) {
        return;  // 双击文字标注：重新编辑
    }
    // 没选工具时双击选区 = 完成。悬停时双击一个窗口也是这个效果：第一下选中，第二下完成
    if (phase_ == Phase::Selected && editor_.tool() == SnipTool::None && selection_.contains(point)) {
        finish(mode_ == Mode::LongCapture ? Finish::LongCapture
                                          : (mode_ == Mode::RecordGif ? Finish::RecordGif : Finish::Copy));
        return;
    }
    // 用标注工具时双击当作普通的按下（如序号工具快速点两下就是放两个序号）
    mouse_press(overlay, event);
}

void SnipSession::wheel(SnipOverlay& /*overlay*/, QWheelEvent& event) {
    // 选了标注工具（或选中了标注）时，滚轮切换粗细
    const int delta = event.angleDelta().y();
    if (phase_ != Phase::Selected || editor_.style_tool() == SnipTool::None || std::abs(delta) < kWheelNotch / 2) {
        return;
    }
    editor_.set_size_index(std::clamp(editor_.style_size_index() + (delta > 0 ? 1 : -1), 0, kToolSizeCount - 1));
}

void SnipSession::key_press(SnipOverlay& /*overlay*/, QKeyEvent& event) {
    const int key = event.key();
    const bool ctrl = event.modifiers().testFlag(Qt::ControlModifier);
    const bool shift = event.modifiers().testFlag(Qt::ShiftModifier);
    if (key == Qt::Key_Escape) {
        finish(Finish::Cancel);
        return;
    }
    if (phase_ == Phase::Selected && editor_.key_press(event)) {
        return;  // Delete 删除选中的标注
    }
    if (event.matches(QKeySequence::Undo)) {
        editor_.undo();
        return;
    }
    if (event.matches(QKeySequence::Redo) || (ctrl && key == Qt::Key_Y)) {
        editor_.redo();
        return;
    }
    int dx = 0;
    int dy = 0;
    switch (key) {
        case Qt::Key_Left:
            dx = -1;
            break;
        case Qt::Key_Right:
            dx = 1;
            break;
        case Qt::Key_Up:
            dy = -1;
            break;
        case Qt::Key_Down:
            dy = 1;
            break;
        default:
            break;
    }

    if (phase_ == Phase::Hover) {
        if (dx != 0 || dy != 0) {
            // 方向键逐像素挪动鼠标，配合放大镜精确对准
            set_cursor_physical_pos(cursor_ + QPoint(dx, dy));
            cursor_ = cursor_physical_pos();
            update_hover(cursor_);
            refresh();
        } else if (key == Qt::Key_C && !ctrl) {
            copy_color();
        } else if (key == Qt::Key_Shift) {
            hex_color_ = !hex_color_;
            refresh();
        }
        return;
    }
    if (phase_ != Phase::Selected) {
        return;
    }
    const bool normal = mode_ == Mode::Normal;
    if (key == Qt::Key_Return || key == Qt::Key_Enter) {
        finish(mode_ == Mode::LongCapture ? Finish::LongCapture
                                          : (mode_ == Mode::RecordGif ? Finish::RecordGif : Finish::Copy));
    } else if (normal && ctrl && key == Qt::Key_C) {
        finish(Finish::Copy);
    } else if (normal && ctrl && key == Qt::Key_S) {
        if (shift) {
            quick_save();
        } else {
            finish(Finish::Save);
        }
    } else if (normal && ctrl && key == Qt::Key_T) {
        finish(Finish::Pin);
    } else if (dx != 0 || dy != 0) {
        const int step = shift ? kBigStep : 1;
        if (ctrl) {
            resize_selection(dx * step, dy * step);
        } else {
            move_selection(dx * step, dy * step);
        }
    }
}

// ============================================================================
// 选区
// ============================================================================

QPoint SnipSession::snip_clamp(QPoint point) const {
    return to_qpoint(snip::clamp_point(to_snip(point), to_snip(snapshot_.bounds)));
}

void SnipSession::update_hover(QPoint physical) {
    hovered_.reset();
    if (settings_.detect_windows) {
        if (const auto window = snip::pick_window(snapshot_.windows, to_snip(physical))) {
            hovered_ = to_qrect(*window);
        }
    }
    if (!hovered_) {
        for (const MonitorShot& monitor : snapshot_.monitors) {
            if (monitor.rect.contains(physical)) {
                hovered_ = monitor.rect;
                break;
            }
        }
    }
    // 鼠标停稳后再问一下目标程序：网页、新式应用里的按钮、段落没有独立的窗口，要靠无障碍接口才认得出
    if (probe_ && settings_.detect_windows && settings_.detect_elements) {
        probe_timer_.start();
    }
}

void SnipSession::request_element() {
    if (!probe_ || phase_ != Phase::Hover || pressed_) {
        return;
    }
    const std::optional<std::size_t> index = snip::top_level_at(snapshot_.windows, to_snip(cursor_));
    if (!index) {
        return;
    }
    const snip::WindowRect& window = snapshot_.windows[*index];
    probe_window_ = to_qrect(window.rect);
    probe_->request(window.handle, cursor_, ++probe_ticket_);
}

void SnipSession::element_found(quint64 ticket, const QRect& rect) {
    // 只认最新的一次请求，而且鼠标还停在结果里面（结果回来前鼠标可能已经挪走了）
    if (ticket != probe_ticket_ || phase_ != Phase::Hover || pressed_) {
        return;
    }
    const QRect element = rect.intersected(probe_window_);
    if (element.isEmpty() || !element.contains(cursor_)) {
        return;
    }
    // 只在比现在识别出的窗口更具体（更小）时才换：无障碍接口有时只报出整个窗口
    if (hovered_ && qint64(element.width()) * element.height() >= qint64(hovered_->width()) * hovered_->height()) {
        return;
    }
    hovered_ = element;
    refresh();
}

void SnipSession::select(const QRect& rect) {
    selection_ = rect.intersected(snapshot_.bounds);
    phase_ = selection_.isEmpty() ? Phase::Hover : Phase::Selected;
    pressed_ = false;
    drag_handle_ = snip::Handle::None;
    probe_timer_.stop();
    if (phase_ == Phase::Selected && finishes_on_select()) {
        finish(mode_ == Mode::Ocr ? Finish::Ocr : Finish::Translate);
        return;
    }
    place_toolbar();
    if (SnipOverlay* overlay = overlay_at(cursor_)) {
        update_cursor(*overlay, cursor_);
    }
}

void SnipSession::reset_selection() {
    editor_.clear();
    editor_.set_tool(SnipTool::None);
    phase_ = Phase::Hover;
    selection_ = QRect();
    pressed_ = false;
    drag_handle_ = snip::Handle::None;
    toolbar_->hide();
    update_hover(cursor_);
    for (SnipOverlay* overlay : overlays_) {
        overlay->setCursor(Qt::CrossCursor);
    }
}

void SnipSession::move_selection(int dx, int dy) {
    selection_ = to_qrect(
        snip::drag_handle(to_snip(selection_), snip::Handle::Move, {dx, dy}, to_snip(snapshot_.bounds)));
    place_toolbar();
    refresh();
}

void SnipSession::resize_selection(int dx, int dy) {
    // Ctrl+方向键调整右下角：→ 变宽、← 变窄、↓ 变高、↑ 变矮；最小留 1 像素，不翻转
    const QRect resized = to_qrect(
        snip::drag_handle(to_snip(selection_), snip::Handle::BottomRight, {dx, dy}, to_snip(snapshot_.bounds)));
    if (resized.width() >= 1 && resized.height() >= 1 && resized.topLeft() == selection_.topLeft()) {
        selection_ = resized;
        place_toolbar();
        refresh();
    }
}

QRect SnipSession::snap_edges(QRect rect, snip::Handle handle) const {
    using snip::Handle;
    if (handle == Handle::Move || handle == Handle::None) {
        return rect;
    }
    // 鼠标到不了屏幕外面：拖到最后一列像素时，选区的边离屏幕边缘还差 1 像素，吸附一下就补上了。
    // 只吸附正在拖的边，另一条边保持不动。边用开区间表示（右边界 = x + 宽）
    const bool drag_left = handle == Handle::Left || handle == Handle::TopLeft || handle == Handle::BottomLeft;
    const bool drag_right = handle == Handle::Right || handle == Handle::TopRight || handle == Handle::BottomRight;
    const bool drag_top = handle == Handle::Top || handle == Handle::TopLeft || handle == Handle::TopRight;
    const bool drag_bottom = handle == Handle::Bottom || handle == Handle::BottomLeft || handle == Handle::BottomRight;
    int x0 = rect.left();
    int x1 = rect.left() + rect.width();
    int y0 = rect.top();
    int y1 = rect.top() + rect.height();
    // 拖过对边时选区会翻转，正在拖的边可能跑到了另一侧：和"固定不动的那条边"不相等的才是在拖的边
    int* moving_x = nullptr;
    if (drag_left || drag_right) {
        const int fixed = drag_left ? drag_start_.left() + drag_start_.width() : drag_start_.left();
        moving_x = x0 == fixed ? &x1 : &x0;
    }
    int* moving_y = nullptr;
    if (drag_top || drag_bottom) {
        const int fixed = drag_top ? drag_start_.top() + drag_start_.height() : drag_start_.top();
        moving_y = y0 == fixed ? &y1 : &y0;
    }
    for (const SnipOverlay* overlay : overlays_) {
        const QRect m = overlay->physical_rect();
        const int distance = qRound(kSnapDistance * overlay->scale());
        if (moving_x != nullptr) {
            for (const int target : {m.left(), m.left() + m.width()}) {
                if (std::abs(*moving_x - target) <= distance) {
                    *moving_x = target;
                }
            }
        }
        if (moving_y != nullptr) {
            for (const int target : {m.top(), m.top() + m.height()}) {
                if (std::abs(*moving_y - target) <= distance) {
                    *moving_y = target;
                }
            }
        }
    }
    return QRect(x0, y0, x1 - x0, y1 - y0).normalized();
}

// ============================================================================
// 结束
// ============================================================================

QImage SnipSession::render_selection() const {
    QImage image(selection_.size(), QImage::Format_ARGB32_Premultiplied);
    QPainter painter(&image);
    painter.drawImage(QPoint(0, 0), snapshot_.image, selection_.translated(-snapshot_.bounds.topLeft()));
    painter.translate(-QPointF(selection_.topLeft()));
    editor_.paint(painter);
    painter.end();
    // 截图没有透明区域，去掉 alpha：PNG 小一些，粘贴到某些软件里也不会出现黑底
    QImage output = image.convertToFormat(QImage::Format_RGB32);
    // 写入所在显示器的真实物理 DPI 元数据（保留 100% 物理像素，同时让 Word/PPT 等按实际屏幕视觉尺寸清晰排版）
    const SnipOverlay* overlay = overlay_at(selection_.center());
    const qreal dpr = overlay != nullptr ? std::max<qreal>(1.0, overlay->scale()) : 1.0;
    const int dpm = qRound(96.0 * dpr * 39.37007874015748);
    output.setDotsPerMeterX(dpm);
    output.setDotsPerMeterY(dpm);
    return output;
}

AnnotatedImage SnipSession::selection_document() const {
    AnnotatedImage document;
    document.base = snapshot_.image.copy(selection_.translated(-snapshot_.bounds.topLeft()));
    const SnipOverlay* overlay = overlay_at(selection_.center());
    const qreal dpr = overlay != nullptr ? std::max<qreal>(1.0, overlay->scale()) : 1.0;
    const int dpm = qRound(96.0 * dpr * 39.37007874015748);
    document.base.setDotsPerMeterX(dpm);
    document.base.setDotsPerMeterY(dpm);
    document.annotations = editor_.annotations();
    // 标注是桌面坐标，换成选区里的像素坐标：贴图、历史里的图都以选区左上角为原点
    translate_annotations(document.annotations, -QPointF(selection_.topLeft()));
    document.mosaic_block = editor_.mosaic_block();
    return document;
}

void SnipSession::finish(Finish action) {
    if (finished_) {
        return;
    }
    editor_.commit_text();
    if (editor_.busy()) {
        editor_.release();
    }
    if (action == Finish::Cancel) {
        close_with(action, {}, {});
        return;
    }
    if (phase_ != Phase::Selected || selection_.isEmpty()) {
        return;  // 还没选区域，复制、保存都无从谈起
    }
    if (action == Finish::LongCapture || action == Finish::RecordGif) {
        close_with(action, {}, {});  // 要截的是之后的实时画面，定格的这张用不上
        return;
    }
    const QImage image = render_selection();
    QString text;
    if (action == Finish::Save) {
        // 对话框挂在遮罩上（盖在最上面）；用户取消就回到截图界面接着改
        QSettings stored;
        const QString folder =
            stored.value(QStringLiteral("screenshot/lastSaveFolder"), settings_.effective_screenshot_folder()).toString();
        const std::optional<QString> path = save_image_as(image, overlay_at(selection_.center()), folder);
        if (!path) {
            return;
        }
        stored.setValue(QStringLiteral("screenshot/lastSaveFolder"), QFileInfo(*path).absolutePath());
        text = *path;
    }
    close_with(action, image, text);
}

void SnipSession::quick_save() {
    editor_.commit_text();
    if (phase_ != Phase::Selected || selection_.isEmpty()) {
        return;
    }
    const QImage image = render_selection();
    const QString folder = settings_.effective_screenshot_folder();
    QDir().mkpath(folder);
    const QString path = unique_file_path(folder, screenshot_base_name(), QStringLiteral("png"));
    const QString error = save_image(image, path);
    if (!error.isEmpty()) {
        QMessageBox::warning(overlay_at(selection_.center()), QStringLiteral("保存失败"),
                             QStringLiteral("%1\n\n%2").arg(error, path));
        return;
    }
    close_with(Finish::Save, image, path);
}

void SnipSession::copy_color() {
    const QString text = color_text(pixel_at(cursor_));
    QApplication::clipboard()->setText(text);
    close_with(Finish::ColorCopied, {}, text);
}

void SnipSession::close_with(Finish action, const QImage& image, const QString& text) {
    if (finished_) {
        return;
    }
    finished_ = true;
    probe_timer_.stop();
    for (SnipOverlay* overlay : overlays_) {
        overlay->hide();
    }
    const SnipResult result{image, image.isNull() ? AnnotatedImage{} : selection_document(), selection_, text};
    emit finished(action, result);
    deleteLater();  // 可能正处在遮罩窗口的事件处理里，延后再删
}

}  // namespace mp::ui
