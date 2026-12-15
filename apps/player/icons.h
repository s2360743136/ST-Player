#pragma once

#include <QColor>
#include <QIcon>
#include <QString>

class QPainter;
class QRectF;

namespace mp::ui {

// 界面用到的图标，全部用 QPainter 矢量绘制：任何缩放比例下都清晰，也不需要图片资源
enum class Icon {
    Play,
    Pause,
    Stop,
    SkipBack,
    SkipForward,
    OpenFile,
    OpenUrl,
    VolumeHigh,
    VolumeLow,
    VolumeOff,
    Fullscreen,
    ExitFullscreen,
    Loop,
    Info,
    Music,
    PlayCircle,
    Record,      // 实心圆点：录制
    Screen,      // 显示器：录屏
    Microphone,  // 麦克风：录音
    // ---- 截图、贴图、托盘菜单 ----
    Scissors,      // 剪刀：截图
    Pin,           // 图钉：贴图（把图片钉在屏幕最上层）
    ShapeRect,     // 标注：矩形
    ShapeEllipse,  // 标注：椭圆
    Arrow,         // 标注：箭头
    Line,          // 标注：直线
    Pen,           // 标注：画笔
    Marker,        // 标注：荧光笔
    Mosaic,        // 标注：马赛克
    Text,          // 标注：文字
    Number,        // 标注：序号
    Undo,
    Redo,
    Save,
    Copy,
    Check,         // 对勾：完成（复制到剪贴板）
    Close,         // 叉：取消、关闭
    Ocr,           // 扫描框里几行字：识别文字
    Settings,      // 齿轮：设置
    Translate,     // "文"和"A"：翻译
    LongCapture,   // 一页纸里一个向下的箭头：长截图（滚动截图）
    RecordRegion,  // 方框里一个圆点：录制选区（GIF）
    History,       // 钟表：截图历史
    Window,        // 带标题栏的窗口：截取当前窗口
    // ---- 看图 ----
    Previous,      // 向左的尖括号：上一个文件
    Next,          // 向右的尖括号：下一个文件
    ZoomIn,        // 放大镜里一个加号
    ZoomOut,       // 放大镜里一个减号
    FitWindow,     // 框里套一个小框：适应窗口
    ActualSize,    // "1:1"：原始大小
    RotateLeft,    // 逆时针的圆箭头
    RotateRight,   // 顺时针的圆箭头
    Image,         // 相框里的山和太阳：图片
    Delete,        // 垃圾桶：删除（移到回收站）
    // ---- 加密、账号、分享 ----
    Lock,          // 挂锁：加密
    Key,           // 钥匙：我的加密文件、密钥
    Share,         // 三个相连的点：分享
    Link,          // 两节链条：分享链接
    User,          // 头像：账号
    // ---- 视频源 ----
    NextEpisode,   // 三角加一道竖线（▶|）：下一集
    Episodes,      // 两排小方块：选集
    SwitchSource,  // 一上一下两道反向的箭头（⇄）：换源
    Search,        // 放大镜（不带加减号）：搜索框
    Menu,          // 三道横线（☰）：影视页右上角的菜单
    // ---- 小屏摸鱼与老板键 ----
    MiniMode,      // 大框里右下角一个小实心窗：进入小屏摸鱼
    ExitMiniMode,  // 从小窗展开回大窗：退出小屏摸鱼
    EyeOff,        // 带斜线的眼睛：老板键隐藏
};

// 在 rect 里画图标（按 24x24 的设计网格等比缩放）
void paint_icon(QPainter& painter, Icon icon, const QRectF& rect, const QColor& color);

// 控制栏用的图标：平时浅灰、悬停白色、禁用深灰；checkable 按钮选中时为主题色
[[nodiscard]] QIcon make_icon(Icon icon);
// 固定颜色的图标（如主题色按钮上的白色图标）
[[nodiscard]] QIcon make_icon(Icon icon, const QColor& color);

// 最近打开列表里一个条目的图标：网络地址、图片、音乐、加密文件各有各的，其余当视频
[[nodiscard]] Icon source_icon(const QString& source);

}  // namespace mp::ui
