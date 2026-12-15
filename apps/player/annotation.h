#pragma once

#include <QColor>
#include <QFont>
#include <QImage>
#include <QJsonArray>
#include <QList>
#include <QPointF>
#include <QRectF>
#include <QString>

#include <vector>

class QPainter;

namespace mp::ui {

// 截图标注工具
enum class SnipTool {
    None,     // 没选工具：拖动调整选区
    Rect,     // 矩形框
    Ellipse,  // 椭圆
    Arrow,    // 箭头
    Line,     // 直线
    Pen,      // 画笔（自由曲线）
    Marker,   // 荧光笔：半透明粗线，用来划重点
    Mosaic,   // 马赛克笔刷：涂过的地方打码
    Text,     // 文字
    Number,   // 序号：带数字的圆点，标步骤 ①②③
};

// 每个工具有大、中、小三档粗细，单位是逻辑像素（落笔时按所在屏幕的缩放比例换成物理像素）。
// 含义随工具不同：线宽 / 马赛克笔刷宽度 / 文字字号 / 序号圆点半径
[[nodiscard]] qreal tool_size(SnipTool tool, int size_index);
inline constexpr int kToolSizeCount = 3;

// 一笔标注。坐标用"画布坐标"：截图时是物理像素、虚拟桌面坐标（和截图画面同一个坐标系），
// 编辑贴图、长截图时是图片的像素坐标。所以和显示器缩放无关
struct Annotation {
    SnipTool tool = SnipTool::None;
    QColor color;
    qreal size = 0;         // 画布单位，含义见 tool_size
    QList<QPointF> points;  // 矩形/椭圆/箭头/直线：起点、终点；画笔/荧光笔/马赛克：轨迹；序号：圆心；文字：左上角
    QString text;           // 文字工具的内容，可以多行
    int number = 0;         // 序号工具显示的数字（画之前按先后顺序重新编号，撤销后数字依然连续）
    int size_index = 1;     // 画的时候选的粗细档位（0~2）：选中这条标注时工具栏要显示它

    friend bool operator==(const Annotation&, const Annotation&) = default;
};

// 画一笔标注（painter 在画布坐标系里）。
// mosaic 是整张底图打好马赛克的版本，mosaic_origin 是它左上角的画布坐标；只有马赛克工具用得到
void paint_annotation(QPainter& painter, const Annotation& annotation, const QImage& mosaic, QPointF mosaic_origin);

// 标注占的范围（含线宽、箭头、文字），用于局部刷新和选中时的虚线框
[[nodiscard]] QRectF annotation_bounds(const Annotation& annotation);

// ---- 修改已经画好的标注 ----

// 按住 Shift 时的约束：从 anchor 拖到 point，矩形、椭圆变成正方形 / 圆（取较长的一边），
// 直线、箭头的角度吸附到 45° 的整数倍；其它工具原样返回
[[nodiscard]] QPointF constrain_point(SnipTool tool, QPointF anchor, QPointF point);

// 自由画的笔迹（画笔、荧光笔、马赛克）。拿着这类工具时点在已有标注上是接着画，不是选中它，
// 否则涂马赛克时一笔压着上一笔就画不下去了
[[nodiscard]] bool is_freehand(SnipTool tool);

// 点中了没有：线条按笔画（至少 tolerance 宽）、文字按文字框、序号按圆点；tolerance 是画布单位
[[nodiscard]] bool annotation_hit(const Annotation& annotation, QPointF point, qreal tolerance);

// 选中后能拖的把手（画布坐标）：矩形、椭圆 8 个（四角 + 四边中点，顺序为左上、上、右上、右、右下、下、左下、左），
// 直线、箭头 2 个（起点、终点），其它标注没有把手（只能整体移动）
[[nodiscard]] QList<QPointF> annotation_handles(const Annotation& annotation);

// 把第 index 个把手拖到 point 后的样子。keep_shape：按住 Shift，矩形保持正方形、直线锁定 45° 角
[[nodiscard]] Annotation drag_annotation_handle(const Annotation& original, int index, QPointF point, bool keep_shape);

// 整体平移
void translate_annotation(Annotation& annotation, QPointF delta);

// 文字标注用的字体（像素字号）。编辑框和最终画出来的用同一个字体，所见即所得
[[nodiscard]] QFont annotation_font(qreal pixel_size);

// 把截图打成马赛克：每 block × block 个像素取平均色。返回的图和原图一样大，左上角对齐
[[nodiscard]] QImage pixelate(const QImage& image, int block);

// 没指定时马赛克格子的边长（图片像素）：100% 缩放的屏幕上截图时就是这么大
inline constexpr int kDefaultMosaicBlock = 10;

// 一张还能接着改标注的图：底图 + 标注（坐标是底图的像素坐标）。
// 贴图、截图历史、图片编辑窗口之间传的都是它：贴出去、存进历史以后，画好的箭头、文字照样能选中修改。
struct AnnotatedImage {
    QImage base;                          // 不含标注的底图
    std::vector<Annotation> annotations;  // 标注，坐标是底图像素
    int mosaic_block = 0;                 // 马赛克格子边长（底图像素）；0 表示用 kDefaultMosaicBlock

    [[nodiscard]] bool empty() const { return base.isNull(); }
    // 画上标注的成品图。底图没有透明度时是 Format_RGB32（PNG 小一些，贴到别的软件里也不会出现黑底）
    [[nodiscard]] QImage render() const;
};

// 标注和 JSON 互转（截图历史里存标注用）。读回来时跳过认不出的条目，旧版本、手工改坏的文件也不会出错
[[nodiscard]] QJsonArray annotations_to_json(const std::vector<Annotation>& annotations);
[[nodiscard]] std::vector<Annotation> annotations_from_json(const QJsonArray& array);

// 整体平移一组标注：截图时标注是桌面坐标，存成"选区里的图"之前要减去选区左上角
void translate_annotations(std::vector<Annotation>& annotations, QPointF delta);

}  // namespace mp::ui
