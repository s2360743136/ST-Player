#include "icons.h"

#include <QIconEngine>
#include <QPainter>
#include <QPainterPath>
#include <QPixmap>
#include <QPolygonF>
#include <QtMath>

#include <algorithm>
#include <cmath>
#include <optional>

#include "core/media_kind.h"
#include "core/url.h"
#include "theme.h"

namespace mp::ui {

namespace {

constexpr qreal kGrid = 24.0;         // 设计网格边长，下面的坐标都在 24x24 里
constexpr qreal kStrokeWidth = 1.8;   // 线条图标的笔宽

// 按当前状态取色的图标引擎：QIcon 在需要某个尺寸/状态时才调用它现画
class VectorIconEngine final : public QIconEngine {
public:
    VectorIconEngine(Icon icon, std::optional<QColor> fixed_color) : icon_(icon), fixed_color_(fixed_color) {}

    void paint(QPainter* painter, const QRect& rect, QIcon::Mode mode, QIcon::State state) override {
        paint_icon(*painter, icon_, rect, color_for(mode, state));
    }

    QPixmap pixmap(const QSize& size, QIcon::Mode mode, QIcon::State state) override {
        return scaledPixmap(size, mode, state, 1.0);
    }

    // 高 DPI 屏幕上 Qt 会传入缩放比例，按物理像素画才不会糊
    QPixmap scaledPixmap(const QSize& size, QIcon::Mode mode, QIcon::State state, qreal scale) override {
        QPixmap pixmap(size * scale);
        pixmap.setDevicePixelRatio(scale);
        pixmap.fill(Qt::transparent);
        QPainter painter(&pixmap);
        paint(&painter, QRect(QPoint(0, 0), size), mode, state);
        return pixmap;
    }

    QIconEngine* clone() const override { return new VectorIconEngine(*this); }

private:
    [[nodiscard]] QColor color_for(QIcon::Mode mode, QIcon::State state) const {
        if (fixed_color_) {
            return mode == QIcon::Disabled ? theme::kTextSecondary : *fixed_color_;
        }
        if (mode == QIcon::Disabled) {
            return theme::kTextDisabled;
        }
        if (state == QIcon::On) {
            return theme::kAccentHover;  // 选中的开关按钮（如循环播放）
        }
        return mode == QIcon::Active || mode == QIcon::Selected ? QColor(Qt::white) : theme::kText;
    }

    Icon icon_;
    std::optional<QColor> fixed_color_;
};

QPainterPath triangle(QPointF a, QPointF b, QPointF c) {
    QPainterPath path;
    path.moveTo(a);
    path.lineTo(b);
    path.lineTo(c);
    path.closeSubpath();
    return path;
}

// 顺时针的圆箭头（RotateRight；RotateLeft 是它的左右镜像）：圆心 (12,12)、半径 7，
// 圆弧从 3 点钟稍下方顺时针绕到 1 点钟方向，箭头画在终点、沿顺时针方向
void paint_rotate_arrow(QPainter& painter, const QColor& color, const QPen& pen) {
    constexpr qreal kRadius = 7.0;
    constexpr qreal kEndDegrees = 60.0;    // 终点：1 点钟方向（Qt 的角度从 3 点钟起、逆时针为正）
    constexpr qreal kSpanDegrees = 280.0;  // 顺时针走 280 度，在右侧留一个缺口
    const QRectF circle(12.0 - kRadius, 12.0 - kRadius, 2 * kRadius, 2 * kRadius);
    painter.setPen(pen);
    painter.setBrush(Qt::NoBrush);
    QPainterPath arc;
    arc.arcMoveTo(circle, kEndDegrees + kSpanDegrees);
    arc.arcTo(circle, kEndDegrees + kSpanDegrees, -kSpanDegrees);
    painter.drawPath(arc);

    // 箭头：终点处沿顺时针切线方向的小三角。屏幕坐标 y 向下，角度 θ 处的顺时针切线是 (sinθ, cosθ)
    const qreal theta = qDegreesToRadians(kEndDegrees);
    const QPointF end(12.0 + kRadius * std::cos(theta), 12.0 - kRadius * std::sin(theta));
    const QPointF dir(std::sin(theta), std::cos(theta));
    const QPointF normal(-dir.y(), dir.x());
    painter.setPen(QPen(color, 1.0, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    painter.setBrush(color);
    painter.drawPolygon(QPolygonF{end + dir * 2.6, end - dir * 1.6 + normal * 2.8, end - dir * 1.6 - normal * 2.8});
}

// 喇叭本体（音量图标共用）
QPainterPath speaker() {
    QPainterPath path;
    path.moveTo(3.5, 9.5);
    path.lineTo(7.5, 9.5);
    path.lineTo(12.0, 5.5);
    path.lineTo(12.0, 18.5);
    path.lineTo(7.5, 14.5);
    path.lineTo(3.5, 14.5);
    path.closeSubpath();
    return path;
}

}  // namespace

void paint_icon(QPainter& painter, Icon icon, const QRectF& rect, const QColor& color) {
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing);
    // 在 rect 中居中放一个正方形，坐标系换成 24x24 网格
    const qreal side = std::min(rect.width(), rect.height());
    painter.translate(rect.center().x() - side / 2, rect.center().y() - side / 2);
    painter.scale(side / kGrid, side / kGrid);

    const QPen stroke_pen(color, kStrokeWidth, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
    // 填充图形也描一圈细边，让尖角变圆润
    const QPen fill_pen(color, 1.2, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
    auto stroke = [&] {
        painter.setPen(stroke_pen);
        painter.setBrush(Qt::NoBrush);
    };
    auto fill = [&] {
        painter.setPen(fill_pen);
        painter.setBrush(color);
    };

    switch (icon) {
        case Icon::Play:
            fill();
            painter.drawPath(triangle({8.0, 5.2}, {19.0, 12.0}, {8.0, 18.8}));
            break;
        case Icon::Pause:
            painter.setPen(Qt::NoPen);
            painter.setBrush(color);
            painter.drawRoundedRect(QRectF(6.5, 5.0, 4.0, 14.0), 1.2, 1.2);
            painter.drawRoundedRect(QRectF(13.5, 5.0, 4.0, 14.0), 1.2, 1.2);
            break;
        case Icon::Stop:
            painter.setPen(Qt::NoPen);
            painter.setBrush(color);
            painter.drawRoundedRect(QRectF(6.5, 6.5, 11.0, 11.0), 2.0, 2.0);
            break;
        case Icon::SkipBack:
            fill();
            painter.drawPath(triangle({11.5, 6.5}, {11.5, 17.5}, {4.0, 12.0}));
            painter.drawPath(triangle({20.0, 6.5}, {20.0, 17.5}, {12.5, 12.0}));
            break;
        case Icon::SkipForward:
            fill();
            painter.drawPath(triangle({4.0, 6.5}, {4.0, 17.5}, {11.5, 12.0}));
            painter.drawPath(triangle({12.5, 6.5}, {12.5, 17.5}, {20.0, 12.0}));
            break;
        case Icon::OpenFile: {
            stroke();
            QPainterPath folder;
            folder.moveTo(3.5, 18.0);
            folder.lineTo(3.5, 6.5);
            folder.quadTo(3.5, 5.0, 5.0, 5.0);
            folder.lineTo(9.0, 5.0);
            folder.lineTo(11.0, 7.0);
            folder.lineTo(19.0, 7.0);
            folder.quadTo(20.5, 7.0, 20.5, 8.5);
            folder.lineTo(20.5, 18.0);
            folder.quadTo(20.5, 19.5, 19.0, 19.5);
            folder.lineTo(5.0, 19.5);
            folder.quadTo(3.5, 19.5, 3.5, 18.0);
            painter.drawPath(folder);
            painter.drawLine(QPointF(3.5, 10.0), QPointF(20.5, 10.0));
            break;
        }
        case Icon::OpenUrl:  // 地球：表示网络地址
            painter.setPen(QPen(color, 1.5, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            painter.setBrush(Qt::NoBrush);
            painter.drawEllipse(QPointF(12.0, 12.0), 8.5, 8.5);
            painter.drawEllipse(QPointF(12.0, 12.0), 3.6, 8.5);
            painter.drawLine(QPointF(3.5, 12.0), QPointF(20.5, 12.0));
            painter.drawLine(QPointF(4.8, 8.0), QPointF(19.2, 8.0));
            painter.drawLine(QPointF(4.8, 16.0), QPointF(19.2, 16.0));
            break;
        case Icon::VolumeHigh:
        case Icon::VolumeLow:
        case Icon::VolumeOff: {
            fill();
            painter.drawPath(speaker());
            stroke();
            if (icon == Icon::VolumeOff) {
                painter.drawLine(QPointF(15.5, 9.5), QPointF(20.5, 14.5));
                painter.drawLine(QPointF(20.5, 9.5), QPointF(15.5, 14.5));
                break;
            }
            // Qt 的角度单位是 1/16 度，0 度在 3 点钟方向
            constexpr int kStart = -50 * 16;
            constexpr int kSpan = 100 * 16;
            painter.drawArc(QRectF(8.0, 8.0, 8.0, 8.0), kStart, kSpan);
            if (icon == Icon::VolumeHigh) {
                painter.drawArc(QRectF(4.5, 4.5, 15.0, 15.0), kStart, kSpan);
            }
            break;
        }
        case Icon::Fullscreen: {
            painter.setPen(QPen(color, 2.0, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            painter.setBrush(Qt::NoBrush);
            const QPointF corners[4][3] = {{{4, 9}, {4, 4}, {9, 4}},
                                           {{15, 4}, {20, 4}, {20, 9}},
                                           {{20, 15}, {20, 20}, {15, 20}},
                                           {{9, 20}, {4, 20}, {4, 15}}};
            for (const auto& corner : corners) {
                painter.drawPolyline(corner, 3);
            }
            break;
        }
        case Icon::ExitFullscreen: {
            painter.setPen(QPen(color, 2.0, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            painter.setBrush(Qt::NoBrush);
            const QPointF corners[4][3] = {{{9, 4}, {9, 9}, {4, 9}},
                                           {{15, 4}, {15, 9}, {20, 9}},
                                           {{20, 15}, {15, 15}, {15, 20}},
                                           {{4, 15}, {9, 15}, {9, 20}}};
            for (const auto& corner : corners) {
                painter.drawPolyline(corner, 3);
            }
            break;
        }
        case Icon::Loop: {
            stroke();
            QPainterPath path;
            // 上半圈箭头向右
            path.moveTo(4.5, 12.5);
            path.lineTo(4.5, 11.0);
            path.quadTo(4.5, 7.5, 8.0, 7.5);
            path.lineTo(18.5, 7.5);
            path.moveTo(16.0, 5.0);
            path.lineTo(18.5, 7.5);
            path.lineTo(16.0, 10.0);
            // 下半圈箭头向左
            path.moveTo(19.5, 11.5);
            path.lineTo(19.5, 13.0);
            path.quadTo(19.5, 16.5, 16.0, 16.5);
            path.lineTo(5.5, 16.5);
            path.moveTo(8.0, 14.0);
            path.lineTo(5.5, 16.5);
            path.lineTo(8.0, 19.0);
            painter.drawPath(path);
            break;
        }
        case Icon::Info:
            painter.setPen(QPen(color, 1.6));
            painter.setBrush(Qt::NoBrush);
            painter.drawEllipse(QPointF(12.0, 12.0), 8.5, 8.5);
            painter.setPen(Qt::NoPen);
            painter.setBrush(color);
            painter.drawEllipse(QPointF(12.0, 8.0), 1.15, 1.15);
            painter.setPen(QPen(color, 2.0, Qt::SolidLine, Qt::RoundCap));
            painter.drawLine(QPointF(12.0, 11.0), QPointF(12.0, 16.5));
            break;
        case Icon::Music: {
            // 两个八分音符：符头 + 符干 + 横梁
            painter.setPen(Qt::NoPen);
            painter.setBrush(color);
            for (const QPointF head : {QPointF(8.0, 17.5), QPointF(17.5, 15.5)}) {
                painter.save();
                painter.translate(head);
                painter.rotate(-20);
                painter.drawEllipse(QPointF(0, 0), 3.0, 2.2);
                painter.restore();
            }
            QPainterPath beam;
            beam.moveTo(10.6, 6.0);
            beam.lineTo(20.1, 4.0);
            beam.lineTo(20.1, 6.8);
            beam.lineTo(10.6, 8.8);
            beam.closeSubpath();
            painter.drawPath(beam);
            painter.setPen(QPen(color, 1.8, Qt::SolidLine, Qt::FlatCap));
            painter.drawLine(QPointF(10.6, 17.0), QPointF(10.6, 6.0));
            painter.drawLine(QPointF(20.1, 15.0), QPointF(20.1, 4.0));
            break;
        }
        case Icon::PlayCircle:
            painter.setPen(QPen(color, 1.4));
            painter.setBrush(Qt::NoBrush);
            painter.drawEllipse(QPointF(12.0, 12.0), 10.0, 10.0);
            fill();
            painter.drawPath(triangle({10.0, 8.0}, {16.5, 12.0}, {10.0, 16.0}));
            break;
        case Icon::Record:
            painter.setPen(Qt::NoPen);
            painter.setBrush(color);
            painter.drawEllipse(QPointF(12.0, 12.0), 6.5, 6.5);
            break;
        case Icon::Screen: {
            // 显示器：屏幕外框 + 底座
            stroke();
            painter.drawRoundedRect(QRectF(3.0, 4.5, 18.0, 12.0), 1.5, 1.5);
            painter.drawLine(QPointF(12.0, 16.5), QPointF(12.0, 19.5));
            painter.drawLine(QPointF(8.0, 19.5), QPointF(16.0, 19.5));
            break;
        }
        case Icon::Microphone: {
            // 话筒头 + U 形支架 + 底杆
            stroke();
            painter.drawRoundedRect(QRectF(9.0, 3.5, 6.0, 10.5), 3.0, 3.0);
            QPainterPath holder;
            holder.moveTo(6.0, 11.0);
            holder.quadTo(6.0, 17.0, 12.0, 17.0);
            holder.quadTo(18.0, 17.0, 18.0, 11.0);
            painter.drawPath(holder);
            painter.drawLine(QPointF(12.0, 17.0), QPointF(12.0, 20.5));
            break;
        }
        case Icon::Scissors:
            // 两个指环 + 交叉的两片刀刃
            stroke();
            painter.drawEllipse(QPointF(6.5, 6.5), 2.8, 2.8);
            painter.drawEllipse(QPointF(6.5, 17.5), 2.8, 2.8);
            painter.drawLine(QPointF(20.0, 4.5), QPointF(8.6, 15.6));
            painter.drawLine(QPointF(14.3, 13.9), QPointF(20.0, 19.5));
            painter.drawLine(QPointF(8.6, 8.4), QPointF(11.9, 11.6));
            break;
        case Icon::Pin: {
            // 图钉：帽檐、钉身、喇叭口、钉尖
            stroke();
            QPainterPath pin;
            pin.moveTo(8.5, 3.5);
            pin.lineTo(15.5, 3.5);
            pin.moveTo(10.0, 3.5);
            pin.lineTo(10.0, 9.5);
            pin.lineTo(6.5, 14.0);
            pin.lineTo(17.5, 14.0);
            pin.lineTo(14.0, 9.5);
            pin.lineTo(14.0, 3.5);
            painter.drawPath(pin);
            painter.drawLine(QPointF(12.0, 14.0), QPointF(12.0, 20.5));
            break;
        }
        case Icon::ShapeRect:
            stroke();
            painter.drawRoundedRect(QRectF(4.0, 5.5, 16.0, 13.0), 1.5, 1.5);
            break;
        case Icon::ShapeEllipse:
            stroke();
            painter.drawEllipse(QPointF(12.0, 12.0), 8.5, 6.8);
            break;
        case Icon::Arrow:
            stroke();
            painter.drawLine(QPointF(5.0, 19.0), QPointF(18.5, 5.5));
            painter.drawLine(QPointF(10.5, 5.5), QPointF(18.5, 5.5));
            painter.drawLine(QPointF(18.5, 5.5), QPointF(18.5, 13.5));
            break;
        case Icon::Line:
            stroke();
            painter.drawLine(QPointF(5.0, 19.0), QPointF(19.0, 5.0));
            break;
        case Icon::Pen: {
            // 斜放的铅笔：笔杆 + 笔尖，中间一道箍
            stroke();
            QPainterPath pencil;
            pencil.moveTo(15.5, 4.5);
            pencil.lineTo(19.5, 8.5);
            pencil.lineTo(8.5, 19.5);
            pencil.lineTo(4.0, 20.0);
            pencil.lineTo(4.5, 15.5);
            pencil.closeSubpath();
            painter.drawPath(pencil);
            painter.drawLine(QPointF(13.0, 7.0), QPointF(17.0, 11.0));
            break;
        }
        case Icon::Marker: {
            // 斜放的荧光笔 + 底下一道半透明的高亮
            QColor glow = color;
            glow.setAlpha(120);
            painter.setPen(Qt::NoPen);
            painter.setBrush(glow);
            painter.drawRoundedRect(QRectF(3.5, 18.0, 17.0, 3.5), 1.0, 1.0);
            stroke();
            QPainterPath body;
            body.moveTo(14.5, 3.5);
            body.lineTo(19.0, 8.0);
            body.lineTo(11.0, 16.0);
            body.lineTo(6.5, 11.5);
            body.closeSubpath();
            painter.drawPath(body);
            painter.drawPolyline(QPolygonF{QPointF(6.5, 11.5), QPointF(5.0, 16.5), QPointF(11.0, 16.0)});
            break;
        }
        case Icon::Mosaic: {
            // 3x3 的棋盘格 + 外框
            painter.setPen(Qt::NoPen);
            painter.setBrush(color);
            constexpr qreal kCell = 5.0;
            for (int row = 0; row < 3; ++row) {
                for (int column = 0; column < 3; ++column) {
                    if ((row + column) % 2 == 0) {
                        painter.drawRect(QRectF(4.5 + column * kCell, 4.5 + row * kCell, kCell, kCell));
                    }
                }
            }
            stroke();
            painter.drawRoundedRect(QRectF(4.5, 4.5, 15.0, 15.0), 1.5, 1.5);
            break;
        }
        case Icon::Text:
            painter.setPen(QPen(color, 2.0, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            painter.drawLine(QPointF(6.0, 5.5), QPointF(18.0, 5.5));
            painter.drawLine(QPointF(12.0, 5.5), QPointF(12.0, 19.0));
            painter.drawLine(QPointF(9.5, 19.0), QPointF(14.5, 19.0));
            break;
        case Icon::Number: {
            // 圆圈里一个"1"
            stroke();
            painter.drawEllipse(QPointF(12.0, 12.0), 8.5, 8.5);
            painter.drawPolyline(QPolygonF{QPointF(10.2, 9.2), QPointF(12.6, 7.5), QPointF(12.6, 16.5)});
            painter.drawLine(QPointF(10.2, 16.5), QPointF(15.0, 16.5));
            break;
        }
        case Icon::Undo:
        case Icon::Redo: {
            // 回头的箭头：重做就是撤销左右镜像
            if (icon == Icon::Redo) {
                painter.translate(kGrid, 0.0);
                painter.scale(-1.0, 1.0);
            }
            stroke();
            QPainterPath path;
            path.moveTo(8.5, 13.5);
            path.lineTo(4.0, 9.0);
            path.lineTo(8.5, 4.5);
            path.moveTo(4.0, 9.0);
            path.lineTo(14.5, 9.0);
            path.cubicTo(17.8, 9.0, 20.0, 11.5, 20.0, 14.5);
            path.cubicTo(20.0, 17.5, 17.8, 20.0, 14.5, 20.0);
            path.lineTo(10.5, 20.0);
            painter.drawPath(path);
            break;
        }
        case Icon::Save: {
            // 软盘：切角的外壳、底部标签、顶部滑片
            stroke();
            QPainterPath disk;
            disk.moveTo(5.5, 4.0);
            disk.lineTo(16.0, 4.0);
            disk.lineTo(20.0, 8.0);
            disk.lineTo(20.0, 18.5);
            disk.quadTo(20.0, 20.0, 18.5, 20.0);
            disk.lineTo(5.5, 20.0);
            disk.quadTo(4.0, 20.0, 4.0, 18.5);
            disk.lineTo(4.0, 5.5);
            disk.quadTo(4.0, 4.0, 5.5, 4.0);
            painter.drawPath(disk);
            painter.drawRect(QRectF(8.0, 13.5, 8.0, 6.5));
            painter.drawPolyline(QPolygonF{QPointF(8.0, 4.0), QPointF(8.0, 8.5), QPointF(14.5, 8.5)});
            break;
        }
        case Icon::Copy: {
            // 前后两张纸
            stroke();
            painter.drawRoundedRect(QRectF(8.5, 8.5, 11.5, 11.5), 2.0, 2.0);
            QPainterPath back;
            back.moveTo(5.5, 15.5);
            back.quadTo(4.0, 15.5, 4.0, 14.0);
            back.lineTo(4.0, 5.5);
            back.quadTo(4.0, 4.0, 5.5, 4.0);
            back.lineTo(14.0, 4.0);
            back.quadTo(15.5, 4.0, 15.5, 5.5);
            painter.drawPath(back);
            break;
        }
        case Icon::Check:
            painter.setPen(QPen(color, 2.2, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            painter.setBrush(Qt::NoBrush);
            painter.drawPolyline(QPolygonF{QPointF(5.0, 12.5), QPointF(10.0, 17.5), QPointF(19.5, 7.0)});
            break;
        case Icon::Menu:
            // 三道横线
            stroke();
            painter.drawLine(QPointF(5.0, 7.0), QPointF(19.0, 7.0));
            painter.drawLine(QPointF(5.0, 12.0), QPointF(19.0, 12.0));
            painter.drawLine(QPointF(5.0, 17.0), QPointF(19.0, 17.0));
            break;
        case Icon::Close:
            stroke();
            painter.drawLine(QPointF(6.5, 6.5), QPointF(17.5, 17.5));
            painter.drawLine(QPointF(17.5, 6.5), QPointF(6.5, 17.5));
            break;
        case Icon::Ocr: {
            // 扫描框的四个角 + 框里三行字
            stroke();
            const QPointF corners[4][3] = {{{4.0, 8.5}, {4.0, 4.0}, {8.5, 4.0}},
                                           {{15.5, 4.0}, {20.0, 4.0}, {20.0, 8.5}},
                                           {{20.0, 15.5}, {20.0, 20.0}, {15.5, 20.0}},
                                           {{8.5, 20.0}, {4.0, 20.0}, {4.0, 15.5}}};
            for (const auto& corner : corners) {
                painter.drawPolyline(corner, 3);
            }
            painter.drawLine(QPointF(8.5, 9.0), QPointF(15.5, 9.0));
            painter.drawLine(QPointF(8.5, 12.0), QPointF(15.5, 12.0));
            painter.drawLine(QPointF(8.5, 15.0), QPointF(13.0, 15.0));
            break;
        }
        case Icon::Settings: {
            // 齿轮：8 个齿（齿顶半径 9、齿根半径 6.8）+ 中间的圆孔
            stroke();
            painter.drawEllipse(QPointF(12.0, 12.0), 3.0, 3.0);
            constexpr int kTeeth = 8;
            constexpr qreal kOuter = 9.0;
            constexpr qreal kInner = 6.8;
            auto polar = [](qreal radius, qreal degrees) {
                const qreal radians = qDegreesToRadians(degrees);
                return QPointF(12.0 + radius * std::cos(radians), 12.0 + radius * std::sin(radians));
            };
            QPolygonF gear;
            for (int i = 0; i < kTeeth; ++i) {
                const qreal center = i * 360.0 / kTeeth;
                // 每个齿：齿根 -> 齿顶左 -> 齿顶右 -> 齿根，齿顶比齿根窄一点，像梯形
                gear << polar(kInner, center - 17.0) << polar(kOuter, center - 9.0) << polar(kOuter, center + 9.0)
                     << polar(kInner, center + 17.0);
            }
            painter.drawPolygon(gear);
            break;
        }
        case Icon::Translate:
            // 左上一个"文"（点、横、两撇），右下一个"A"
            stroke();
            painter.drawLine(QPointF(8.0, 3.0), QPointF(8.0, 4.6));
            painter.drawLine(QPointF(4.0, 5.6), QPointF(12.0, 5.6));
            painter.drawLine(QPointF(5.6, 7.4), QPointF(10.6, 13.0));
            painter.drawLine(QPointF(10.4, 7.4), QPointF(5.4, 13.0));
            painter.drawPolyline(QPolygonF{QPointF(13.6, 21.0), QPointF(17.0, 12.0), QPointF(20.4, 21.0)});
            painter.drawLine(QPointF(14.8, 18.0), QPointF(19.2, 18.0));
            break;
        case Icon::LongCapture:
            // 竖长的一页 + 向下的箭头：截取需要往下滚动才能看全的内容
            stroke();
            painter.drawRoundedRect(QRectF(5.5, 3.0, 13.0, 18.0), 1.5, 1.5);
            painter.drawLine(QPointF(12.0, 7.0), QPointF(12.0, 16.0));
            painter.drawPolyline(QPolygonF{QPointF(9.0, 13.0), QPointF(12.0, 16.0), QPointF(15.0, 13.0)});
            break;
        case Icon::RecordRegion:
            // 选区框里一个实心圆点：录制这块区域
            stroke();
            painter.drawRoundedRect(QRectF(3.0, 5.5, 18.0, 13.0), 2.0, 2.0);
            painter.setPen(Qt::NoPen);
            painter.setBrush(color);
            painter.drawEllipse(QPointF(12.0, 12.0), 3.2, 3.2);
            break;
        case Icon::History:
            // 钟表：表盘 + 时针分针
            stroke();
            painter.drawEllipse(QPointF(12.0, 12.0), 8.5, 8.5);
            painter.drawPolyline(QPolygonF{QPointF(12.0, 7.0), QPointF(12.0, 12.0), QPointF(15.5, 14.0)});
            break;
        case Icon::Window:
            // 窗口：外框 + 标题栏分隔线
            stroke();
            painter.drawRoundedRect(QRectF(3.0, 4.5, 18.0, 15.0), 1.5, 1.5);
            painter.drawLine(QPointF(3.0, 8.5), QPointF(21.0, 8.5));
            break;
        case Icon::Previous:
        case Icon::Next: {
            painter.setPen(QPen(color, 2.2, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            painter.setBrush(Qt::NoBrush);
            const qreal tip = icon == Icon::Previous ? 8.5 : 15.5;
            const qreal tail = icon == Icon::Previous ? 15.0 : 9.0;
            painter.drawPolyline(QPolygonF{QPointF(tail, 5.5), QPointF(tip, 12.0), QPointF(tail, 18.5)});
            break;
        }
        case Icon::ZoomIn:
        case Icon::ZoomOut:
        case Icon::Search:
            // 放大镜：镜片 + 手柄，镜片里一个加号或减号（搜索的不带）
            stroke();
            painter.drawEllipse(QPointF(10.5, 10.5), 6.5, 6.5);
            painter.setPen(QPen(color, 2.4, Qt::SolidLine, Qt::RoundCap));
            painter.drawLine(QPointF(15.3, 15.3), QPointF(20.0, 20.0));
            if (icon == Icon::Search) {
                break;
            }
            painter.setPen(stroke_pen);
            painter.drawLine(QPointF(7.5, 10.5), QPointF(13.5, 10.5));
            if (icon == Icon::ZoomIn) {
                painter.drawLine(QPointF(10.5, 7.5), QPointF(10.5, 13.5));
            }
            break;
        case Icon::FitWindow:
            // 窗口框里套一个小框：图片缩放到正好放进窗口
            stroke();
            painter.drawRoundedRect(QRectF(3.0, 5.0, 18.0, 14.0), 1.5, 1.5);
            painter.drawRoundedRect(QRectF(7.5, 8.5, 9.0, 7.0), 1.0, 1.0);
            break;
        case Icon::ActualSize:
            // "1:1"：两个 1 中间一个冒号
            stroke();
            painter.drawPolyline(QPolygonF{QPointF(4.5, 8.5), QPointF(7.0, 6.5), QPointF(7.0, 17.5)});
            painter.drawPolyline(QPolygonF{QPointF(14.5, 8.5), QPointF(17.0, 6.5), QPointF(17.0, 17.5)});
            painter.setPen(Qt::NoPen);
            painter.setBrush(color);
            painter.drawEllipse(QPointF(11.0, 10.0), 1.2, 1.2);
            painter.drawEllipse(QPointF(11.0, 14.5), 1.2, 1.2);
            break;
        case Icon::RotateLeft:
        case Icon::RotateRight:
            if (icon == Icon::RotateLeft) {
                painter.translate(kGrid, 0.0);  // 左右镜像：顺时针变逆时针
                painter.scale(-1.0, 1.0);
            }
            paint_rotate_arrow(painter, color, stroke_pen);
            break;
        case Icon::Image:
            // 相框 + 左上角的太阳 + 两座山
            stroke();
            painter.drawRoundedRect(QRectF(3.0, 4.5, 18.0, 15.0), 1.5, 1.5);
            painter.drawPolyline(QPolygonF{QPointF(4.0, 17.5), QPointF(9.5, 11.5), QPointF(13.0, 15.0),
                                           QPointF(15.5, 12.5), QPointF(20.0, 17.0)});
            painter.setPen(Qt::NoPen);
            painter.setBrush(color);
            painter.drawEllipse(QPointF(8.0, 8.8), 1.6, 1.6);
            break;
        case Icon::Delete: {
            // 垃圾桶：桶盖、提手、上宽下窄的桶身、两道竖纹
            stroke();
            painter.drawLine(QPointF(4.5, 6.5), QPointF(19.5, 6.5));
            painter.drawPolyline(QPolygonF{QPointF(9.0, 6.5), QPointF(9.5, 4.0), QPointF(14.5, 4.0), QPointF(15.0, 6.5)});
            painter.drawPolyline(QPolygonF{QPointF(6.5, 6.5), QPointF(7.5, 20.0), QPointF(16.5, 20.0), QPointF(17.5, 6.5)});
            painter.drawLine(QPointF(10.0, 10.0), QPointF(10.0, 16.5));
            painter.drawLine(QPointF(14.0, 10.0), QPointF(14.0, 16.5));
            break;
        }
        case Icon::Lock: {
            // 挂锁：上面的锁梁 + 锁体 + 锁孔
            stroke();
            QPainterPath shackle;
            shackle.moveTo(8.0, 11.0);
            shackle.lineTo(8.0, 8.0);
            shackle.arcTo(QRectF(8.0, 4.0, 8.0, 8.0), 180.0, -180.0);
            shackle.lineTo(16.0, 11.0);
            painter.drawPath(shackle);
            painter.drawRoundedRect(QRectF(5.5, 11.0, 13.0, 9.5), 2.0, 2.0);
            painter.setPen(QPen(color, 2.0, Qt::SolidLine, Qt::RoundCap));
            painter.drawLine(QPointF(12.0, 14.5), QPointF(12.0, 17.0));
            break;
        }
        case Icon::Key:
            // 钥匙：圆环 + 钥匙杆 + 两个齿
            stroke();
            painter.drawEllipse(QPointF(7.5, 12.0), 3.8, 3.8);
            painter.drawLine(QPointF(11.3, 12.0), QPointF(20.5, 12.0));
            painter.drawLine(QPointF(16.5, 12.0), QPointF(16.5, 15.0));
            painter.drawLine(QPointF(19.5, 12.0), QPointF(19.5, 14.5));
            break;
        case Icon::Share:
            // 一个点连向另外两个点
            stroke();
            painter.drawLine(QPointF(7.0, 12.0), QPointF(17.0, 6.5));
            painter.drawLine(QPointF(7.0, 12.0), QPointF(17.0, 17.5));
            painter.setPen(Qt::NoPen);
            painter.setBrush(color);
            painter.drawEllipse(QPointF(17.0, 6.5), 2.6, 2.6);
            painter.drawEllipse(QPointF(6.5, 12.0), 2.6, 2.6);
            painter.drawEllipse(QPointF(17.0, 17.5), 2.6, 2.6);
            break;
        case Icon::Link:
            // 两节交错的链条，斜放
            stroke();
            painter.translate(12.0, 12.0);
            painter.rotate(-45.0);
            painter.drawRoundedRect(QRectF(-9.0, -3.2, 10.5, 6.4), 3.2, 3.2);
            painter.drawRoundedRect(QRectF(-1.5, -3.2, 10.5, 6.4), 3.2, 3.2);
            break;
        case Icon::User:
            // 头 + 肩膀
            stroke();
            painter.drawEllipse(QPointF(12.0, 8.0), 3.6, 3.6);
            painter.drawArc(QRectF(5.0, 14.0, 14.0, 12.0), 0, 180 * 16);
            break;
        case Icon::NextEpisode:
            // 视频网站通用的"下一集"：实心三角 + 右边一道竖线
            fill();
            painter.drawPath(triangle({6.0, 6.0}, {6.0, 18.0}, {15.0, 12.0}));
            painter.drawRoundedRect(QRectF(16.5, 6.0, 2.4, 12.0), 0.8, 0.8);
            break;
        case Icon::Episodes:
            // 选集面板的样子：两排各三个小方块
            stroke();
            for (int row = 0; row < 2; ++row) {
                for (int column = 0; column < 3; ++column) {
                    painter.drawRoundedRect(QRectF(3.5 + column * 6.0, 6.5 + row * 6.5, 4.6, 4.6), 1.0, 1.0);
                }
            }
            break;
        case Icon::SwitchSource: {
            // 换源：上面一道向右、下面一道向左的箭头（⇄），和"循环"的圆角箭头区分开
            stroke();
            QPainterPath path;
            path.moveTo(4.5, 8.5);
            path.lineTo(18.5, 8.5);
            path.moveTo(15.0, 5.0);
            path.lineTo(18.5, 8.5);
            path.lineTo(15.0, 12.0);
            path.moveTo(19.5, 15.5);
            path.lineTo(5.5, 15.5);
            path.moveTo(9.0, 12.0);
            path.lineTo(5.5, 15.5);
            path.lineTo(9.0, 19.0);
            painter.drawPath(path);
            break;
        }
        case Icon::MiniMode:
            // 画中画：外框 + 右下角小实心屏
            stroke();
            painter.drawRoundedRect(QRectF(3.0, 4.5, 18.0, 15.0), 2.0, 2.0);
            painter.setPen(Qt::NoPen);
            painter.setBrush(color);
            painter.drawRoundedRect(QRectF(11.5, 11.0, 7.2, 5.8), 1.2, 1.2);
            break;
        case Icon::ExitMiniMode: {
            // 退出小屏：外框 + 从右下小框指向左上的箭头
            stroke();
            painter.drawRoundedRect(QRectF(3.0, 4.5, 18.0, 15.0), 2.0, 2.0);
            painter.drawLine(QPointF(15.5, 14.5), QPointF(8.0, 8.5));
            painter.drawPolyline(QPolygonF{QPointF(12.2, 8.5), QPointF(8.0, 8.5), QPointF(8.0, 12.5)});
            break;
        }
        case Icon::EyeOff: {
            // 老板键：眼睛轮廓 + 斜杠
            stroke();
            QPainterPath eye;
            eye.moveTo(3.0, 12.0);
            eye.quadTo(12.0, 4.5, 21.0, 12.0);
            eye.quadTo(12.0, 19.5, 3.0, 12.0);
            painter.drawPath(eye);
            painter.drawEllipse(QPointF(12.0, 12.0), 2.4, 2.4);
            painter.drawLine(QPointF(4.5, 19.5), QPointF(19.5, 4.5));
            break;
        }
    }
    painter.restore();
}

QIcon make_icon(Icon icon) { return QIcon(new VectorIconEngine(icon, std::nullopt)); }

QIcon make_icon(Icon icon, const QColor& color) { return QIcon(new VectorIconEngine(icon, color)); }

Icon source_icon(const QString& source) {
    const std::string text = source.toStdString();
    if (is_network_url(text)) {
        return Icon::OpenUrl;
    }
    switch (media_kind_of(text)) {
        case MediaKind::Image:
            return Icon::Image;
        case MediaKind::Audio:
            return Icon::Music;
        case MediaKind::Encrypted:
            return Icon::Lock;
        default:
            return Icon::Play;
    }
}

}  // namespace mp::ui
