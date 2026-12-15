#include "region_selector.h"

#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QScreen>

#include <cmath>

#include "theme.h"

namespace mp::ui {

namespace {

constexpr int kMinSize = 16;  // 太小的区域没有意义，也防止误点一下就确认
const QColor kDim(0, 0, 0, 120);
// 选区里不能完全透明：分层窗口里 alpha 为 0 的像素会被点穿，在选区里拖动就失灵了
const QColor kHole(0, 0, 0, 1);

void draw_bubble(QPainter& painter, const QPoint& top_left, const QString& text) {
    const QFontMetrics metrics(painter.font());
    const QRect box(top_left, QSize(metrics.horizontalAdvance(text) + 16, metrics.height() + 8));
    painter.setPen(Qt::NoPen);
    painter.setBrush(QColor(0, 0, 0, 200));
    painter.drawRoundedRect(box, 4, 4);
    painter.setPen(Qt::white);
    painter.drawText(box, Qt::AlignCenter, text);
}

}  // namespace

RegionSelector::RegionSelector(QScreen* screen, QWidget* parent) : QWidget(parent), screen_(screen) {
    // 独立的顶层窗口（Qt::Tool）：无边框、置顶、不在任务栏出现、背景透明
    setWindowFlags(Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint | Qt::Tool);
    // 自己也设成模态：比已经打开的模态对话框更晚打开，输入优先给它
    setWindowModality(Qt::ApplicationModal);
    setAttribute(Qt::WA_TranslucentBackground);
    setAttribute(Qt::WA_DeleteOnClose, false);
    setCursor(Qt::CrossCursor);
    setMouseTracking(true);
    setGeometry(screen->geometry());
}

std::optional<QRect> RegionSelector::select(QScreen* screen, QWidget* parent) {
    RegionSelector selector(screen, parent);
    selector.show();
    selector.raise();
    selector.activateWindow();
    selector.setFocus();
    selector.loop_.exec();
    return selector.result_;
}

QRect RegionSelector::selection() const { return QRect(anchor_, current_).normalized(); }

void RegionSelector::finish(bool accepted) {
    if (accepted && has_selection_) {
        result_ = selection();
    }
    hide();
    loop_.quit();
}

void RegionSelector::paintEvent(QPaintEvent* /*event*/) {
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setCompositionMode(QPainter::CompositionMode_Source);
    painter.fillRect(rect(), kDim);

    const QString hint = QStringLiteral("拖动鼠标框选要录制的区域　Enter / 双击 确认　Esc 取消");
    if (has_selection_ || dragging_) {
        const QRect sel = selection();
        painter.fillRect(sel, kHole);  // 选区"挖空"，露出下面的真实画面
        painter.setCompositionMode(QPainter::CompositionMode_SourceOver);
        painter.setPen(QPen(theme::kAccent, 2));
        painter.setBrush(Qt::NoBrush);
        painter.drawRect(sel.adjusted(1, 1, -1, -1));

        // 实际录制尺寸按物理像素显示（高 DPI 屏幕上和逻辑尺寸不同）
        const qreal dpr = screen_->devicePixelRatio();
        // 和实际录制一致：宽高取偶数
        const QString size = QStringLiteral("%1 × %2")
                                 .arg(std::lround(sel.width() * dpr) & ~1L)
                                 .arg(std::lround(sel.height() * dpr) & ~1L);
        const QPoint label_pos = sel.top() > 34 ? sel.topLeft() + QPoint(0, -30) : sel.topLeft() + QPoint(6, 6);
        draw_bubble(painter, label_pos, size);
    } else {
        painter.setCompositionMode(QPainter::CompositionMode_SourceOver);
    }
    const QFontMetrics metrics(painter.font());
    draw_bubble(painter, QPoint((width() - metrics.horizontalAdvance(hint) - 16) / 2, 24), hint);
}

void RegionSelector::mousePressEvent(QMouseEvent* event) {
    if (event->button() == Qt::RightButton) {
        finish(false);
        return;
    }
    if (event->button() == Qt::LeftButton) {
        // 点在已有选区里：保留选区（双击的第一下也会走到这里，不能把选区清掉）
        if (has_selection_ && selection().contains(event->position().toPoint())) {
            return;
        }
        anchor_ = event->position().toPoint();
        current_ = anchor_;
        dragging_ = true;
        has_selection_ = false;
        update();
    }
}

void RegionSelector::mouseMoveEvent(QMouseEvent* event) {
    if (dragging_) {
        current_ = event->position().toPoint();
        update();
    }
}

void RegionSelector::mouseReleaseEvent(QMouseEvent* event) {
    if (event->button() != Qt::LeftButton || !dragging_) {
        return;
    }
    dragging_ = false;
    current_ = event->position().toPoint();
    const QRect sel = selection();
    has_selection_ = sel.width() >= kMinSize && sel.height() >= kMinSize;
    update();
}

void RegionSelector::mouseDoubleClickEvent(QMouseEvent* event) {
    if (event->button() == Qt::LeftButton && has_selection_ && selection().contains(event->position().toPoint())) {
        finish(true);
    }
}

void RegionSelector::keyPressEvent(QKeyEvent* event) {
    switch (event->key()) {
        case Qt::Key_Escape:
            finish(false);
            break;
        case Qt::Key_Return:
        case Qt::Key_Enter:
            finish(true);
            break;
        default:
            QWidget::keyPressEvent(event);
    }
}

}  // namespace mp::ui
