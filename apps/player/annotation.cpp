#include "annotation.h"

#include <QFontMetricsF>
#include <QGuiApplication>
#include <QJsonObject>
#include <QJsonValue>
#include <QLineF>
#include <QPainter>
#include <QPainterPath>
#include <QPainterPathStroker>
#include <QPolygonF>
#include <QStringList>

#include <algorithm>
#include <cmath>
#include <iterator>
#include <utility>

namespace mp::ui {

namespace {

constexpr int kMarkerAlpha = 110;  // 荧光笔的不透明度（0~255）：底下的字还看得清，颜色又足够醒目

// 画笔轨迹 -> 平滑曲线：以相邻采样点的中点为曲线端点、采样点本身为控制点，
// 鼠标采样出来的折线就变成圆滑的曲线，而且仍然贴着用户画的位置
QPainterPath smooth_path(const QList<QPointF>& points) {
    QPainterPath path;
    if (points.isEmpty()) {
        return path;
    }
    path.moveTo(points.front());
    if (points.size() == 1) {
        // 只点了一下：画一段极短的线，配合圆头笔就是一个圆点
        path.lineTo(points.front() + QPointF(0.01, 0.0));
        return path;
    }
    for (qsizetype i = 1; i + 1 < points.size(); ++i) {
        path.quadTo(points[i], (points[i] + points[i + 1]) / 2.0);
    }
    path.lineTo(points.back());
    return path;
}

QRectF two_point_rect(const Annotation& annotation) {
    return QRectF(annotation.points.front(), annotation.points.back()).normalized();
}

// 箭头大小随线宽变化（线宽 4 像素时箭头约 16 像素长），但最多占线长的一半，短箭头也能看出是箭头
qreal arrow_head_length(qreal width, qreal line_length) {
    return std::min(std::max(width * 4.0, 10.0), line_length * 0.5);
}

// 箭头的形状：杆子从起点画到 base，箭头是三角形 head。长度不到 1 像素时 valid 为 false
struct ArrowShape {
    bool valid = false;
    QPointF base;
    QPolygonF head;
};

ArrowShape arrow_shape(const Annotation& annotation) {
    const QPointF from = annotation.points.front();
    const QPointF to = annotation.points.back();
    const qreal length = QLineF(from, to).length();
    if (length < 1.0) {
        return {};
    }
    const QPointF direction = (to - from) / length;
    const QPointF normal(-direction.y(), direction.x());
    const qreal head_length = arrow_head_length(annotation.size, length);
    const qreal head_half_width = head_length * 0.42;
    const QPointF base = to - direction * head_length;
    return {true, base, QPolygonF{to, base + normal * head_half_width, base - normal * head_half_width}};
}

void paint_arrow(QPainter& painter, const Annotation& annotation) {
    const ArrowShape shape = arrow_shape(annotation);
    if (!shape.valid) {
        return;
    }
    // 杆子只画到箭头底边：圆头伸进三角形里被盖住，不会从箭头尖两侧露出来
    painter.setPen(QPen(annotation.color, annotation.size, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    painter.setBrush(Qt::NoBrush);
    painter.drawLine(annotation.points.front(), shape.base);
    painter.setPen(QPen(annotation.color, 1.0, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    painter.setBrush(annotation.color);
    painter.drawPolygon(shape.head);
}

void paint_number(QPainter& painter, const Annotation& annotation) {
    const QPointF center = annotation.points.front();
    const qreal radius = annotation.size;
    painter.setPen(QPen(QColor(255, 255, 255, 230), std::max(1.0, radius / 8.0)));
    painter.setBrush(annotation.color);
    painter.drawEllipse(center, radius, radius);

    QFont font = annotation_font(radius * (annotation.number < 10 ? 1.25 : 1.0));  // 两位数的字小一点才放得下
    font.setBold(true);
    painter.setFont(font);
    // 浅色圆点（白、黄）上用深色数字，否则看不清
    painter.setPen(annotation.color.lightnessF() > 0.7 ? QColor(24, 24, 27) : QColor(Qt::white));
    painter.drawText(QRectF(center.x() - radius, center.y() - radius, 2 * radius, 2 * radius), Qt::AlignCenter,
                     QString::number(annotation.number));
}

void paint_text(QPainter& painter, const Annotation& annotation) {
    const QFont font = annotation_font(annotation.size);
    const QFontMetricsF metrics(font);
    painter.setFont(font);
    painter.setPen(annotation.color);
    // 和编辑框（QPlainTextEdit，页边距设成 0）一样：第一行基线在 ascent 处，之后每行下移一个行距
    QPointF baseline = annotation.points.front() + QPointF(0.0, metrics.ascent());
    for (const QString& line : annotation.text.split(QLatin1Char('\n'))) {
        painter.drawText(baseline, line);
        baseline.ry() += metrics.lineSpacing();
    }
}

void paint_mosaic(QPainter& painter, const Annotation& annotation, const QImage& mosaic, QPointF mosaic_origin) {
    if (mosaic.isNull()) {
        return;
    }
    // 笔刷扫过的区域（轨迹按笔刷宽度描边后的外轮廓）作为裁剪区，在里面贴打好码的整张图
    QPainterPathStroker stroker;
    stroker.setWidth(annotation.size);
    stroker.setCapStyle(Qt::RoundCap);
    stroker.setJoinStyle(Qt::RoundJoin);
    painter.save();
    painter.setClipPath(stroker.createStroke(smooth_path(annotation.points)), Qt::IntersectClip);
    painter.drawImage(mosaic_origin, mosaic);
    painter.restore();
}

}  // namespace

qreal tool_size(SnipTool tool, int size_index) {
    const int index = std::clamp(size_index, 0, kToolSizeCount - 1);
    static constexpr qreal kStroke[kToolSizeCount] = {2, 4, 7};    // 矩形、椭圆、箭头、直线、画笔的线宽
    static constexpr qreal kMarker[kToolSizeCount] = {12, 18, 26};  // 荧光笔：大约盖住一行小字 / 正文 / 标题
    static constexpr qreal kMosaic[kToolSizeCount] = {14, 24, 40};  // 马赛克笔刷宽度
    static constexpr qreal kText[kToolSizeCount] = {14, 18, 26};    // 文字字号
    static constexpr qreal kNumber[kToolSizeCount] = {10, 13, 17};  // 序号圆点半径
    switch (tool) {
        case SnipTool::Marker:
            return kMarker[index];
        case SnipTool::Mosaic:
            return kMosaic[index];
        case SnipTool::Text:
            return kText[index];
        case SnipTool::Number:
            return kNumber[index];
        default:
            return kStroke[index];
    }
}

void paint_annotation(QPainter& painter, const Annotation& annotation, const QImage& mosaic, QPointF mosaic_origin) {
    if (annotation.points.isEmpty()) {
        return;
    }
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setRenderHint(QPainter::TextAntialiasing);
    const QPen stroke(annotation.color, annotation.size, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
    switch (annotation.tool) {
        case SnipTool::Rect:
            painter.setPen(QPen(annotation.color, annotation.size, Qt::SolidLine, Qt::SquareCap, Qt::MiterJoin));
            painter.setBrush(Qt::NoBrush);
            painter.drawRect(two_point_rect(annotation));
            break;
        case SnipTool::Ellipse:
            painter.setPen(stroke);
            painter.setBrush(Qt::NoBrush);
            painter.drawEllipse(two_point_rect(annotation));
            break;
        case SnipTool::Arrow:
            paint_arrow(painter, annotation);
            break;
        case SnipTool::Line:
            painter.setPen(stroke);
            painter.drawLine(annotation.points.front(), annotation.points.back());
            break;
        case SnipTool::Pen:
            painter.setPen(stroke);
            painter.setBrush(Qt::NoBrush);
            painter.drawPath(smooth_path(annotation.points));
            break;
        case SnipTool::Marker: {
            // 整条轨迹一次画完：自己和自己重叠的地方不会叠出更深的颜色
            QColor color = annotation.color;
            color.setAlpha(kMarkerAlpha);
            painter.setPen(QPen(color, annotation.size, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            painter.setBrush(Qt::NoBrush);
            painter.drawPath(smooth_path(annotation.points));
            break;
        }
        case SnipTool::Mosaic:
            paint_mosaic(painter, annotation, mosaic, mosaic_origin);
            break;
        case SnipTool::Text:
            paint_text(painter, annotation);
            break;
        case SnipTool::Number:
            paint_number(painter, annotation);
            break;
        case SnipTool::None:
            break;
    }
    painter.restore();
}

QRectF annotation_bounds(const Annotation& annotation) {
    if (annotation.points.isEmpty()) {
        return {};
    }
    QRectF bounds;
    qreal margin = annotation.size / 2.0;
    switch (annotation.tool) {
        case SnipTool::Text: {
            const QFontMetricsF metrics(annotation_font(annotation.size));
            const QStringList lines = annotation.text.split(QLatin1Char('\n'));
            qreal width = 0.0;
            for (const QString& line : lines) {
                width = std::max(width, metrics.horizontalAdvance(line));
            }
            bounds = QRectF(annotation.points.front(), QSizeF(width, metrics.lineSpacing() * lines.size()));
            margin = metrics.averageCharWidth();  // 斜体、字形外伸的余量
            break;
        }
        case SnipTool::Number:
            bounds = QRectF(annotation.points.front() - QPointF(annotation.size, annotation.size),
                            QSizeF(2 * annotation.size, 2 * annotation.size));
            margin = annotation.size / 4.0;  // 白边
            break;
        case SnipTool::Arrow:
            bounds = QPolygonF(annotation.points).boundingRect();
            margin = std::max(annotation.size * 4.0, 10.0);  // 箭头三角形比线宽宽得多
            break;
        default:
            bounds = QPolygonF(annotation.points).boundingRect();
            break;
    }
    margin += 3.0;  // 抗锯齿的半透明边缘
    return bounds.adjusted(-margin, -margin, margin, margin);
}

QFont annotation_font(qreal pixel_size) {
    QFont font = QGuiApplication::font();  // 系统界面字体（中文 Windows 上是微软雅黑）
    font.setPixelSize(std::max(1, qRound(pixel_size)));
    return font;
}

QImage pixelate(const QImage& image, int block) {
    if (image.isNull()) {
        return {};
    }
    block = std::max(2, block);
    // 先平滑缩小到 1/block（每块取平均色），再不插值地放大回来，就是一格一格的马赛克
    const int columns = (image.width() + block - 1) / block;
    const int rows = (image.height() + block - 1) / block;
    const QImage small = image.scaled(columns, rows, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
    return small.scaled(columns * block, rows * block, Qt::IgnoreAspectRatio, Qt::FastTransformation);
}

QPointF constrain_point(SnipTool tool, QPointF anchor, QPointF point) {
    if (tool == SnipTool::Rect || tool == SnipTool::Ellipse) {
        const QPointF delta = point - anchor;
        const qreal side = std::max(std::abs(delta.x()), std::abs(delta.y()));
        return anchor + QPointF(std::copysign(side, delta.x()), std::copysign(side, delta.y()));
    }
    if (tool == SnipTool::Line || tool == SnipTool::Arrow) {
        const QLineF line(anchor, point);
        const qreal angle = std::round(line.angle() / 45.0) * 45.0;
        return QLineF::fromPolar(line.length(), angle).translated(anchor).p2();
    }
    return point;
}

bool is_freehand(SnipTool tool) {
    return tool == SnipTool::Pen || tool == SnipTool::Marker || tool == SnipTool::Mosaic;
}

bool annotation_hit(const Annotation& annotation, QPointF point, qreal tolerance) {
    if (annotation.points.isEmpty()) {
        return false;
    }
    // 线条类：把笔画（加上两边各 tolerance 的余量）描成一圈轮廓，看点在不在里面。
    // 矩形、椭圆只认边框，点在框里面空白处不算，这样框里还能接着画别的
    QPainterPathStroker stroker;
    stroker.setWidth(annotation.size + 2.0 * tolerance);
    stroker.setCapStyle(Qt::RoundCap);
    stroker.setJoinStyle(Qt::RoundJoin);
    QPainterPath path;
    switch (annotation.tool) {
        case SnipTool::Rect:
            path.addRect(two_point_rect(annotation));
            return stroker.createStroke(path).contains(point);
        case SnipTool::Ellipse:
            path.addEllipse(two_point_rect(annotation));
            return stroker.createStroke(path).contains(point);
        case SnipTool::Line:
        case SnipTool::Arrow: {
            path.moveTo(annotation.points.front());
            path.lineTo(annotation.points.back());
            if (stroker.createStroke(path).contains(point)) {
                return true;
            }
            const ArrowShape shape = arrow_shape(annotation);
            return annotation.tool == SnipTool::Arrow && shape.valid &&
                   shape.head.containsPoint(point, Qt::OddEvenFill);
        }
        case SnipTool::Pen:
        case SnipTool::Marker:
        case SnipTool::Mosaic:
            return stroker.createStroke(smooth_path(annotation.points)).contains(point);
        case SnipTool::Text:
            return annotation_bounds(annotation).contains(point);
        case SnipTool::Number:
            return QLineF(annotation.points.front(), point).length() <= annotation.size + tolerance;
        case SnipTool::None:
            break;
    }
    return false;
}

QList<QPointF> annotation_handles(const Annotation& annotation) {
    if (annotation.points.size() < 2) {
        return {};
    }
    switch (annotation.tool) {
        case SnipTool::Rect:
        case SnipTool::Ellipse: {
            const QRectF r = two_point_rect(annotation);
            const QPointF c = r.center();
            return {r.topLeft(),     {c.x(), r.top()},    r.topRight(),   {r.right(), c.y()},
                    r.bottomRight(), {c.x(), r.bottom()}, r.bottomLeft(), {r.left(), c.y()}};
        }
        case SnipTool::Line:
        case SnipTool::Arrow:
            return {annotation.points.front(), annotation.points.back()};
        default:
            return {};
    }
}

Annotation drag_annotation_handle(const Annotation& original, int index, QPointF point, bool keep_shape) {
    Annotation result = original;
    if (original.points.size() < 2) {
        return result;
    }
    if (original.tool == SnipTool::Line || original.tool == SnipTool::Arrow) {
        // 拖端点：另一个端点不动
        if (index == 0) {
            result.points.front() = keep_shape ? constrain_point(original.tool, original.points.back(), point) : point;
        } else if (index == 1) {
            result.points.back() = keep_shape ? constrain_point(original.tool, original.points.front(), point) : point;
        }
        return result;
    }
    if (original.tool != SnipTool::Rect && original.tool != SnipTool::Ellipse) {
        return result;
    }
    // 把手编号见 annotation_handles：0 左上、1 上、2 右上、3 右、4 右下、5 下、6 左下、7 左
    const QRectF r = two_point_rect(original);
    qreal left = r.left();
    qreal top = r.top();
    qreal right = r.right();
    qreal bottom = r.bottom();
    const bool moves_left = index == 0 || index == 6 || index == 7;
    const bool moves_right = index == 2 || index == 3 || index == 4;
    const bool moves_top = index == 0 || index == 1 || index == 2;
    const bool moves_bottom = index == 4 || index == 5 || index == 6;
    if (moves_left) {
        left = point.x();
    }
    if (moves_right) {
        right = point.x();
    }
    if (moves_top) {
        top = point.y();
    }
    if (moves_bottom) {
        bottom = point.y();
    }
    const bool corner = index == 0 || index == 2 || index == 4 || index == 6;
    if (keep_shape && corner) {
        // 拖角时按住 Shift：以对角为锚点保持正方形
        const QPointF anchor(moves_left ? right : left, moves_top ? bottom : top);
        const QPointF moved = constrain_point(original.tool, anchor, QPointF(moves_left ? left : right,
                                                                                moves_top ? top : bottom));
        result.points = {anchor, moved};
        return result;
    }
    result.points = {QPointF(left, top), QPointF(right, bottom)};  // 拖过对边也没关系，画的时候会规整成正的矩形
    return result;
}

void translate_annotation(Annotation& annotation, QPointF delta) {
    for (QPointF& point : annotation.points) {
        point += delta;
    }
}

void translate_annotations(std::vector<Annotation>& annotations, QPointF delta) {
    for (Annotation& annotation : annotations) {
        translate_annotation(annotation, delta);
    }
}

// ============================================================================
// 可以再编辑的图
// ============================================================================

QImage AnnotatedImage::render() const {
    if (base.isNull()) {
        return {};
    }
    const bool alpha = base.hasAlphaChannel();
    QImage image = base.convertToFormat(QImage::Format_ARGB32_Premultiplied);
    if (!annotations.empty()) {
        // 马赛克从底图取色：只有真的用了马赛克才生成（大图要几十毫秒）
        const bool has_mosaic = std::any_of(annotations.begin(), annotations.end(),
                                            [](const Annotation& a) { return a.tool == SnipTool::Mosaic; });
        const QImage mosaic = has_mosaic ? pixelate(base, mosaic_block > 0 ? mosaic_block : kDefaultMosaicBlock) : QImage();
        QPainter painter(&image);
        for (const Annotation& annotation : annotations) {
            paint_annotation(painter, annotation, mosaic, QPointF(0.0, 0.0));
        }
    }
    return image.convertToFormat(alpha ? QImage::Format_ARGB32 : QImage::Format_RGB32);
}

namespace {

// 工具在 JSON 里的名字：用单词而不是枚举的数值，以后枚举顺序变了旧历史照样能读
struct ToolName {
    SnipTool tool;
    const char* name;
};
constexpr ToolName kToolNames[] = {
    {SnipTool::Rect, "rect"},     {SnipTool::Ellipse, "ellipse"}, {SnipTool::Arrow, "arrow"},
    {SnipTool::Line, "line"},     {SnipTool::Pen, "pen"},         {SnipTool::Marker, "marker"},
    {SnipTool::Mosaic, "mosaic"}, {SnipTool::Text, "text"},       {SnipTool::Number, "number"},
};

}  // namespace

QJsonArray annotations_to_json(const std::vector<Annotation>& annotations) {
    QJsonArray array;
    for (const Annotation& annotation : annotations) {
        const auto* name = std::find_if(std::begin(kToolNames), std::end(kToolNames),
                                        [&](const ToolName& entry) { return entry.tool == annotation.tool; });
        if (name == std::end(kToolNames)) {
            continue;
        }
        QJsonArray points;
        for (const QPointF& point : annotation.points) {
            points.append(QJsonArray{point.x(), point.y()});
        }
        QJsonObject object{
            {QStringLiteral("tool"), QString::fromLatin1(name->name)},
            {QStringLiteral("color"), annotation.color.name(QColor::HexArgb)},
            {QStringLiteral("size"), annotation.size},
            {QStringLiteral("sizeIndex"), annotation.size_index},
            {QStringLiteral("points"), points},
        };
        if (!annotation.text.isEmpty()) {
            object.insert(QStringLiteral("text"), annotation.text);
        }
        array.append(object);
    }
    return array;
}

std::vector<Annotation> annotations_from_json(const QJsonArray& array) {
    std::vector<Annotation> annotations;
    for (const QJsonValue& value : array) {
        const QJsonObject object = value.toObject();
        const QString tool = object.value(QStringLiteral("tool")).toString();
        const auto* name = std::find_if(std::begin(kToolNames), std::end(kToolNames),
                                        [&](const ToolName& entry) { return tool == QLatin1String(entry.name); });
        if (name == std::end(kToolNames)) {
            continue;
        }
        Annotation annotation;
        annotation.tool = name->tool;
        annotation.color = QColor(object.value(QStringLiteral("color")).toString());
        annotation.size = object.value(QStringLiteral("size")).toDouble();
        annotation.size_index = std::clamp(object.value(QStringLiteral("sizeIndex")).toInt(1), 0, kToolSizeCount - 1);
        annotation.text = object.value(QStringLiteral("text")).toString();
        for (const QJsonValue& point : object.value(QStringLiteral("points")).toArray()) {
            const QJsonArray xy = point.toArray();
            if (xy.size() == 2) {
                annotation.points.append(QPointF(xy.at(0).toDouble(), xy.at(1).toDouble()));
            }
        }
        // 缺了必需数据的条目跳过：两点工具要两个点，其余至少一个点，颜色、粗细要有效
        const bool two_point = annotation.tool == SnipTool::Rect || annotation.tool == SnipTool::Ellipse ||
                               annotation.tool == SnipTool::Arrow || annotation.tool == SnipTool::Line;
        if (!annotation.color.isValid() || annotation.size <= 0.0 || annotation.points.isEmpty() ||
            (two_point && annotation.points.size() != 2) ||
            (annotation.tool == SnipTool::Text && annotation.text.isEmpty())) {
            continue;
        }
        annotations.push_back(std::move(annotation));
    }
    // 序号按先后顺序重新编（JSON 里不存数字，和编辑器里的规则一致）
    int number = 0;
    for (Annotation& annotation : annotations) {
        if (annotation.tool == SnipTool::Number) {
            annotation.number = ++number;
        }
    }
    return annotations;
}

}  // namespace mp::ui
