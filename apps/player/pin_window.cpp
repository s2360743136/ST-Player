#include "pin_window.h"

#if defined(_WIN32)
#include <windows.h>
#elif defined(__APPLE__)
#include "mac_window_util.h"
#endif

#include <QApplication>
#include <QClipboard>
#include <QContextMenuEvent>
#include <QEnterEvent>
#include <QFontMetricsF>
#include <QKeyEvent>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QScreen>
#include <QWheelEvent>
#include <QtMath>

#include <algorithm>
#include <utility>

#include "icons.h"
#include "image_io.h"
#include "screen_snapshot.h"
#include "theme.h"

namespace mp::ui {

namespace {

constexpr int kShadow = 10;              // 四周留给阴影的边距（逻辑像素）
constexpr int kShadowAlpha = 7;          // 每圈阴影的不透明度，十圈叠起来贴着图片的地方约 20%
constexpr qreal kMinZoom = 0.1;
constexpr qreal kMaxZoom = 8.0;
constexpr qreal kZoomStep = 1.1;         // 滚轮一格放大/缩小 10%
constexpr qreal kMinOpacity = 0.2;       // 再透明就找不到它了
constexpr qreal kOpacityStep = 0.1;
constexpr int kHintMs = 1200;
constexpr int kSmoothDelayMs = 80;
constexpr qreal kPixelatedZoom = 3.0;
constexpr qreal kMaxInitialFraction = 0.9;  // 太大的图（如剪贴板里的照片）初始缩小到屏幕的 90% 以内

#if defined(_WIN32)
HWND native(const QWidget* widget) { return reinterpret_cast<HWND>(widget->winId()); }
#endif

}  // namespace

PinWindow::PinWindow(AnnotatedImage document, QPoint physical_pos, QString save_folder)
    // 无边框、置顶、不在任务栏里出现
    : QWidget(nullptr, Qt::Window | Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint | Qt::Tool |
                           Qt::NoDropShadowWindowHint),
      document_(std::move(document)),
      image_(document_.render()),
      save_folder_(std::move(save_folder)) {
    setAttribute(Qt::WA_TranslucentBackground);  // 阴影部分要透明
    setAttribute(Qt::WA_DeleteOnClose);
    setCursor(Qt::SizeAllCursor);
    setFocusPolicy(Qt::StrongFocus);
    setWindowTitle(QStringLiteral("贴图"));
    hint_timer_.setSingleShot(true);
    connect(&hint_timer_, &QTimer::timeout, this, [this] {
        hint_.clear();
        update();
    });
    smooth_timer_.setSingleShot(true);
    smooth_timer_.setInterval(kSmoothDelayMs);
    connect(&smooth_timer_, &QTimer::timeout, this, &PinWindow::rebuild_scaled);

    QScreen* screen = screen_at_physical(physical_pos);
    setScreen(screen);
    // 比屏幕还大的图先缩小，免得一贴上来就把整个屏幕盖住、连关闭的地方都找不到
    const QSize available = physical_geometry(screen).size() * kMaxInitialFraction;
    if (image_.width() > available.width() || image_.height() > available.height()) {
        zoom_ = std::max(kMinZoom, std::min(static_cast<qreal>(available.width()) / image_.width(),
                                            static_cast<qreal>(available.height()) / image_.height()));
    }
    apply_size();
    rebuild_scaled();  // 初始若为缩小图，直接同步生成高质量区域平均缩放缓存
    // 图片左上角对准 physical_pos，窗口还要往左上让出阴影的边距
    move((physical_to_logical(physical_pos, screen) - QPointF(kShadow, kShadow)).toPoint());
}

QRectF PinWindow::image_rect() const {
    const qreal dpr = devicePixelRatioF();
    const qreal phys_w = qMax(1, qRound(image_.width() * zoom_));
    const qreal phys_h = qMax(1, qRound(image_.height() * zoom_));
    return QRectF(kShadow, kShadow, phys_w / dpr, phys_h / dpr);
}

QRect PinWindow::physical_image_rect() const {
    const int shadow = qRound(kShadow * devicePixelRatioF());
    const int phys_w = qMax(1, qRound(image_.width() * zoom_));
    const int phys_h = qMax(1, qRound(image_.height() * zoom_));
#if defined(_WIN32)
    RECT rect{};
    GetWindowRect(native(this), &rect);
    return QRect(rect.left + shadow, rect.top + shadow, phys_w, phys_h);
#else
    QScreen* scr = screen();
    if (scr == nullptr) {
        scr = QGuiApplication::primaryScreen();
    }
    const QPoint phys_origin = scr != nullptr ? physical_geometry(scr).topLeft() : QPoint{};
    const QPoint log_origin = scr != nullptr ? scr->geometry().topLeft() : QPoint{};
    const qreal dpr = scr != nullptr ? scr->devicePixelRatio() : devicePixelRatioF();
    const QPoint win_phys = phys_origin + (QPointF(pos() - log_origin) * dpr).toPoint();
    return QRect(win_phys.x() + shadow, win_phys.y() + shadow, phys_w, phys_h);
#endif
}

void PinWindow::set_document(AnnotatedImage document) {
    document_ = std::move(document);
    image_ = document_.render();
    scaled_ = QImage();
    apply_size();  // 底图没变时大小也不变；左上角保持不动
    rebuild_scaled();
    update();
}

void PinWindow::apply_size() {
    const qreal dpr = devicePixelRatioF();
    const int phys_w = qMax(1, qRound(image_.width() * zoom_));
    const int phys_h = qMax(1, qRound(image_.height() * zoom_));
    // 向上取整留足物理像素空间，防止 150%/125%/175% 非整数缩放把右边/下边裁掉半像素
    resize(qMax(1, qCeil(phys_w / dpr)) + 2 * kShadow, qMax(1, qCeil(phys_h / dpr)) + 2 * kShadow);
}

void PinWindow::rebuild_scaled() {
    if (image_.isNull() || zoom_ >= 1.0 || qFuzzyCompare(zoom_, 1.0)) {
        scaled_ = QImage();
        return;
    }
    const QSize target(qMax(1, qRound(image_.width() * zoom_)), qMax(1, qRound(image_.height() * zoom_)));
    if (scaled_.size() == target) {
        return;
    }
    scaled_ = image_.scaled(target, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
    update();
}

void PinWindow::set_zoom(qreal zoom, std::optional<QPointF> anchor) {
    zoom = std::clamp(zoom, kMinZoom, kMaxZoom);
    const QRectF old_image = image_rect();
    const QPointF point = anchor.value_or(old_image.center());
    // 锚点在图片上的相对位置（0~1），缩放后让同一个相对位置仍然落在锚点下
    const QPointF ratio((point.x() - old_image.left()) / old_image.width(),
                        (point.y() - old_image.top()) / old_image.height());
    const QPointF global_anchor = mapToGlobal(point);
    zoom_ = zoom;
    const qreal dpr = devicePixelRatioF();
    const int phys_w = qMax(1, qRound(image_.width() * zoom_));
    const int phys_h = qMax(1, qRound(image_.height() * zoom_));
    const QSizeF image_size(phys_w / dpr, phys_h / dpr);
    const QPointF top_left = global_anchor - QPointF(kShadow, kShadow) -
                             QPointF(ratio.x() * image_size.width(), ratio.y() * image_size.height());
    setGeometry(QRect(top_left.toPoint(),
                      QSize(qMax(1, qCeil(image_size.width())) + 2 * kShadow,
                            qMax(1, qCeil(image_size.height())) + 2 * kShadow)));
    if (zoom_ < 1.0 && !qFuzzyCompare(zoom_, 1.0)) {
        smooth_timer_.start();
    } else {
        smooth_timer_.stop();
        scaled_ = QImage();
    }
    show_hint(QStringLiteral("%1%").arg(qRound(zoom_ * 100)));
}

void PinWindow::set_opacity(qreal opacity) {
    opacity_ = std::clamp(opacity, kMinOpacity, 1.0);
    setWindowOpacity(opacity_);
    show_hint(QStringLiteral("不透明度 %1%").arg(qRound(opacity_ * 100)));
}

void PinWindow::set_topmost(bool topmost) {
    topmost_ = topmost;
#if defined(_WIN32)
    // 直接改 Z 序属性：用 Qt 改窗口标志会重建窗口，贴图会闪一下
    SetWindowPos(native(this), topmost ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
#elif defined(__APPLE__)
    mac_set_window_topmost(*this, topmost);
#else
    setWindowFlag(Qt::WindowStaysOnTopHint, topmost);
    show();
#endif
    show_hint(topmost ? QStringLiteral("已置顶") : QStringLiteral("已取消置顶"));
}

void PinWindow::show_hint(const QString& text) {
    hint_ = text;
    hint_timer_.start(kHintMs);
    update();
}

void PinWindow::copy_image() {
    copy_image_to_clipboard(image_);
    show_hint(QStringLiteral("已复制"));
}

void PinWindow::save_to_file() {
    if (const std::optional<QString> path = save_image_as(image_, this, save_folder_)) {
        show_hint(QStringLiteral("已保存"));
    }
}

void PinWindow::paintEvent(QPaintEvent* /*event*/) {
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    const QRectF area = image_rect();

    // 柔和的阴影：由外向内一圈圈叠加很淡的黑色，越靠近图片越深
    painter.setPen(Qt::NoPen);
    painter.setBrush(QColor(0, 0, 0, kShadowAlpha));
    for (int i = kShadow; i >= 1; --i) {
        painter.drawRoundedRect(area.adjusted(-i, -i, i, i), i + 1.0, i + 1.0);
    }

    // 在物理像素坐标系下绘制：100% 时 1:1 逐像素贴合屏幕；缩小时优先用高质量区域平均预缩放图，
    // 彻底避免 150%/125%/175% 非整数高 DPI 下半像素挤压与双线性发糊
    const qreal dpr = devicePixelRatioF();
    const QPoint phys_origin(qRound(kShadow * dpr), qRound(kShadow * dpr));
    const QSize phys_size(qMax(1, qRound(image_.width() * zoom_)), qMax(1, qRound(image_.height() * zoom_)));
    painter.save();
    painter.scale(1.0 / dpr, 1.0 / dpr);
    if (qFuzzyCompare(zoom_, 1.0)) {
        painter.setRenderHint(QPainter::SmoothPixmapTransform, false);
        painter.drawImage(phys_origin, image_);
    } else if (zoom_ < 1.0 && !scaled_.isNull() && scaled_.size() == phys_size) {
        painter.setRenderHint(QPainter::SmoothPixmapTransform, false);
        painter.drawImage(phys_origin, scaled_);
    } else {
        painter.setRenderHint(QPainter::SmoothPixmapTransform, zoom_ < kPixelatedZoom);
        painter.drawImage(QRect(phys_origin, phys_size), image_);
    }
    painter.restore();

    // 边框：鼠标移上来或有焦点时用主题色，平时一圈淡灰，和背后的窗口分得开
    painter.setRenderHint(QPainter::Antialiasing, false);
    painter.setBrush(Qt::NoBrush);
    painter.setPen(QPen(hovered_ || hasFocus() ? theme::kAccent : QColor(140, 140, 150, 170), 1.0));
    painter.drawRect(area.adjusted(-1.0, -1.0, 0.0, 0.0));

    if (!hint_.isEmpty()) {
        painter.setRenderHint(QPainter::Antialiasing);
        QFont font = painter.font();
        font.setPixelSize(13);
        painter.setFont(font);
        const QFontMetricsF metrics(font);
        const QSizeF size(metrics.horizontalAdvance(hint_) + 20.0, metrics.height() + 10.0);
        const QRectF bubble(area.center().x() - size.width() / 2.0, area.bottom() - size.height() - 8.0,
                            size.width(), size.height());
        painter.setPen(Qt::NoPen);
        painter.setBrush(QColor(0, 0, 0, 190));
        painter.drawRoundedRect(bubble, 6.0, 6.0);
        painter.setPen(Qt::white);
        painter.drawText(bubble, Qt::AlignCenter, hint_);
    }
}

void PinWindow::mousePressEvent(QMouseEvent* event) {
    if (event->button() != Qt::LeftButton) {
        return;
    }
    dragging_ = true;
#if defined(_WIN32)
    drag_cursor_ = cursor_physical_pos();
    RECT rect{};
    GetWindowRect(native(this), &rect);
    drag_window_ = QPoint(rect.left, rect.top);
#else
    drag_cursor_ = QCursor::pos();
    drag_window_ = pos();
#endif
}

void PinWindow::mouseMoveEvent(QMouseEvent* /*event*/) {
    if (!dragging_) {
        return;
    }
#if defined(_WIN32)
    // 用物理坐标直接挪窗口；跨到缩放比例不同的屏幕上时系统会通知换比例，那时再由 apply_size 调整大小
    const QPoint target = drag_window_ + (cursor_physical_pos() - drag_cursor_);
    SetWindowPos(native(this), nullptr, target.x(), target.y(), 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
#else
    move(drag_window_ + (QCursor::pos() - drag_cursor_));
#endif
}

void PinWindow::mouseReleaseEvent(QMouseEvent* event) {
    if (event->button() == Qt::LeftButton) {
        dragging_ = false;
    }
}

void PinWindow::mouseDoubleClickEvent(QMouseEvent* event) {
    if (event->button() == Qt::LeftButton) {
        close();
    }
}

void PinWindow::wheelEvent(QWheelEvent* event) {
    const int delta = event->angleDelta().y();
    if (delta == 0) {
        return;
    }
    if (event->modifiers().testFlag(Qt::ControlModifier)) {
        set_opacity(opacity_ + (delta > 0 ? kOpacityStep : -kOpacityStep));
    } else {
        set_zoom(delta > 0 ? zoom_ * kZoomStep : zoom_ / kZoomStep, event->position());
    }
}

void PinWindow::keyPressEvent(QKeyEvent* event) {
    const bool ctrl = event->modifiers().testFlag(Qt::ControlModifier);
    switch (event->key()) {
        case Qt::Key_Escape:
            close();
            return;
        case Qt::Key_C:
            if (ctrl) {
                copy_image();
                return;
            }
            break;
        case Qt::Key_S:
            if (ctrl) {
                save_to_file();
                return;
            }
            break;
        case Qt::Key_0:
            if (ctrl) {
                set_zoom(1.0);
                return;
            }
            break;
        case Qt::Key_Plus:
        case Qt::Key_Equal:
            set_zoom(zoom_ * kZoomStep);
            return;
        case Qt::Key_Minus:
            set_zoom(zoom_ / kZoomStep);
            return;
        case Qt::Key_Space:
            emit edit_requested();
            return;
        default:
            break;
    }
    QWidget::keyPressEvent(event);
}

void PinWindow::contextMenuEvent(QContextMenuEvent* event) {
    QMenu menu(this);
    menu.addAction(make_icon(Icon::Copy), QStringLiteral("复制图片\tCtrl+C"), this, &PinWindow::copy_image);
    menu.addAction(make_icon(Icon::Save), QStringLiteral("另存为…\tCtrl+S"), this, &PinWindow::save_to_file);
    menu.addSeparator();
    menu.addAction(make_icon(Icon::Pen), QStringLiteral("编辑标注…\t空格"), this, &PinWindow::edit_requested);
    menu.addAction(make_icon(Icon::Ocr), QStringLiteral("识别文字"), this, [this] { emit ocr_requested(image_); });
    menu.addAction(make_icon(Icon::Translate), QStringLiteral("翻译"), this, [this] { emit translate_requested(image_); });
    menu.addSeparator();
    menu.addAction(QStringLiteral("原始大小（100%）\tCtrl+0"), this, [this] { set_zoom(1.0); });
    QMenu* opacity = menu.addMenu(QStringLiteral("不透明度"));
    for (const int percent : {100, 80, 60, 40}) {
        QAction* action = opacity->addAction(QStringLiteral("%1%").arg(percent), this,
                                             [this, percent] { set_opacity(percent / 100.0); });
        action->setCheckable(true);
        action->setChecked(qRound(opacity_ * 100) == percent);
    }
    QAction* topmost = menu.addAction(QStringLiteral("置顶"), this, [this](bool on) { set_topmost(on); });
    topmost->setCheckable(true);
    topmost->setChecked(topmost_);
    menu.addSeparator();
    menu.addAction(make_icon(Icon::Close), QStringLiteral("关闭\tEsc / 双击"), this, &QWidget::close);
    menu.addAction(QStringLiteral("关闭所有贴图"), this, &PinWindow::close_all_requested);
    menu.exec(event->globalPos());
}

void PinWindow::enterEvent(QEnterEvent* event) {
    hovered_ = true;
    update();
    QWidget::enterEvent(event);
}

void PinWindow::leaveEvent(QEvent* event) {
    hovered_ = false;
    update();
    QWidget::leaveEvent(event);
}

bool PinWindow::event(QEvent* event) {
    switch (event->type()) {
        case QEvent::DevicePixelRatioChange:
            // 挪到缩放比例不同的屏幕上了：保持图片的物理大小不变
            apply_size();
            break;
        case QEvent::WindowActivate:
        case QEvent::WindowDeactivate:
            update();  // 边框颜色跟着焦点变
            break;
        default:
            break;
    }
    return QWidget::event(event);
}

}  // namespace mp::ui
