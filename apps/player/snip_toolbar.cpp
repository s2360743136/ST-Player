#include "snip_toolbar.h"

#include <QButtonGroup>
#include <QHBoxLayout>
#include <QPainter>
#include <QPixmap>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>
#include <utility>

#include "icons.h"
#include "theme.h"

namespace mp::ui {

namespace {

constexpr int kButtonSize = 32;
constexpr int kIconSize = 20;
constexpr qreal kSwatchScale = 2.0;  // 色块、圆点图标按 2 倍分辨率画，200% 缩放的屏幕上也不糊

struct ToolInfo {
    SnipTool tool;
    Icon icon;
    const char* tip;
};

constexpr ToolInfo kTools[] = {
    {SnipTool::Rect, Icon::ShapeRect, "矩形（按住 Shift 画正方形）"},
    {SnipTool::Ellipse, Icon::ShapeEllipse, "椭圆（按住 Shift 画圆）"},
    {SnipTool::Arrow, Icon::Arrow, "箭头（按住 Shift 锁定 45° 角）"},
    {SnipTool::Line, Icon::Line, "直线（按住 Shift 锁定 45° 角）"},
    {SnipTool::Pen, Icon::Pen, "画笔（按住 Shift 画直线）"},
    {SnipTool::Marker, Icon::Marker, "荧光笔（按住 Shift 画直线）"},
    {SnipTool::Mosaic, Icon::Mosaic, "马赛克：涂抹要打码的地方"},
    {SnipTool::Text, Icon::Text, "文字：点一下开始输入，Ctrl+Enter 或点别处完成；双击已有文字可以修改"},
    {SnipTool::Number, Icon::Number, "序号：依次标出 1、2、3…"},
};

constexpr const char* kColorNames[] = {"红色", "橙色", "黄色", "绿色", "蓝色", "紫色", "黑色", "白色"};
constexpr const char* kSizeNames[] = {"细", "中", "粗"};

QPixmap blank_pixmap() {
    QPixmap pixmap(QSize(kIconSize, kIconSize) * kSwatchScale);
    pixmap.setDevicePixelRatio(kSwatchScale);
    pixmap.fill(Qt::transparent);
    return pixmap;
}

// 颜色按钮的图标：带一圈淡白边的圆角色块（黑色在深色工具栏上也看得出来）
QIcon color_icon(const QColor& color) {
    QPixmap pixmap = blank_pixmap();
    QPainter painter(&pixmap);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setPen(QPen(QColor(255, 255, 255, 90), 1.0));
    painter.setBrush(color);
    painter.drawRoundedRect(QRectF(3.5, 3.5, 13.0, 13.0), 3.0, 3.0);
    painter.end();
    return QIcon(pixmap);
}

// 粗细按钮的图标：半径 2、4、6 的圆点
QIcon size_icon(int index) {
    QPixmap pixmap = blank_pixmap();
    QPainter painter(&pixmap);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setPen(Qt::NoPen);
    painter.setBrush(theme::kText);
    const qreal radius = 2.0 + index * 2.0;
    painter.drawEllipse(QPointF(kIconSize / 2.0, kIconSize / 2.0), radius, radius);
    painter.end();
    return QIcon(pixmap);
}

}  // namespace

const QList<QColor>& SnipToolbar::palette() {
    // 和 kColorNames 一一对应；红色最醒目，作为默认颜色
    static const QList<QColor> colors = {QColor(239, 68, 68),  QColor(249, 115, 22), QColor(250, 204, 21),
                                         QColor(34, 197, 94),  QColor(59, 130, 246), QColor(168, 85, 247),
                                         QColor(24, 24, 27),   QColor(255, 255, 255)};
    return colors;
}

SnipToolbar::SnipToolbar(QWidget* parent) : QFrame(parent) {
    setObjectName(QStringLiteral("snipToolbar"));
    setFocusPolicy(Qt::NoFocus);  // 不抢键盘焦点，快捷键始终由遮罩窗口处理
    setCursor(Qt::ArrowCursor);   // 遮罩上是十字光标，到工具栏上换回箭头

    auto* outer = new QVBoxLayout(this);
    outer->setContentsMargins(6, 6, 6, 6);
    outer->setSpacing(4);
    auto* row = new QHBoxLayout();
    row->setSpacing(2);

    // 按钮分成几组，组与组之间有分隔线；整组都隐藏时分隔线也要跟着藏（见 update_separators）
    Group tools;
    for (const ToolInfo& info : kTools) {
        QToolButton* button = add_button(row, make_icon(info.icon), QString::fromUtf8(info.tip));
        button->setCheckable(true);
        // 按钮被点时会自己切换选中状态；处理完会调 set_tool 把所有按钮统一刷新成正确的状态
        connect(button, &QToolButton::clicked, this, [this, tool = info.tool] { emit tool_clicked(tool); });
        tool_buttons_[info.tool] = button;
        tools.buttons << button;
    }
    tools.separator = add_separator(row);
    groups_.push_back(tools);

    struct ActionInfo {
        Action action;
        Icon icon;
        const char* tip;
    };
    const QList<QList<ActionInfo>> action_groups = {
        {{Action::Undo, Icon::Undo, "撤销 (Ctrl+Z)"}, {Action::Redo, Icon::Redo, "重做 (Ctrl+Y)"}},
        {{Action::Ocr, Icon::Ocr, "识别文字（Windows 自带的离线识别）"},
         {Action::Translate, Icon::Translate, "翻译：识别文字后翻译，可以把译文贴回图上"},
         {Action::LongCapture, Icon::LongCapture, "长截图：滚动页面自动拼接"},
         {Action::RecordGif, Icon::RecordRegion, "录制 GIF：录下这块区域"}},
        {{Action::Pin, Icon::Pin, "贴图：钉在屏幕最上层 (Ctrl+T)"},
         {Action::Save, Icon::Save, "保存 (Ctrl+S)\nCtrl+Shift+S：不弹对话框，直接存到截图文件夹"}},
        {{Action::Cancel, Icon::Close, "取消 (Esc)"},
         {Action::Copy, Icon::Check, "完成：复制到剪贴板 (Enter / Ctrl+C / 双击选区)"}},
    };
    for (qsizetype g = 0; g < action_groups.size(); ++g) {
        Group group;
        for (const ActionInfo& info : action_groups[g]) {
            const QIcon icon = info.action == Action::Copy ? make_icon(info.icon, Qt::white) : make_icon(info.icon);
            QToolButton* button = add_button(row, icon, QString::fromUtf8(info.tip));
            connect(button, &QToolButton::clicked, this,
                    [this, action = info.action] { emit action_triggered(action); });
            action_buttons_[info.action] = button;
            group.buttons << button;
        }
        if (g + 1 < action_groups.size()) {
            group.separator = add_separator(row);
        }
        groups_.push_back(group);
    }
    action_buttons_[Action::Copy]->setObjectName(QStringLiteral("snipDone"));
    outer->addLayout(row);

    // 第二排：粗细 + 颜色
    style_row_ = new QWidget(this);
    auto* style = new QHBoxLayout(style_row_);
    style->setContentsMargins(0, 0, 0, 0);
    style->setSpacing(2);
    size_group_ = new QButtonGroup(this);
    for (int i = 0; i < kToolSizeCount; ++i) {
        QToolButton* button = add_button(style, size_icon(i), QString::fromUtf8(kSizeNames[i]));
        button->setCheckable(true);
        size_group_->addButton(button, i);
    }
    connect(size_group_, &QButtonGroup::idClicked, this, &SnipToolbar::size_chosen);
    add_separator(style);
    color_group_ = new QButtonGroup(this);
    for (int i = 0; i < palette().size(); ++i) {
        QToolButton* button = add_button(style, color_icon(palette().at(i)), QString::fromUtf8(kColorNames[i]));
        button->setCheckable(true);
        button->setProperty("swatch", true);  // 样式表里色块按钮的选中样式和工具按钮不同
        color_group_->addButton(button, i);
    }
    connect(color_group_, &QButtonGroup::idClicked, this, [this](int id) { emit color_chosen(palette().at(id)); });
    style->addStretch(1);
    outer->addWidget(style_row_);
    style_row_->hide();
    set_history(false, false);
}

QToolButton* SnipToolbar::add_button(QLayout* layout, const QIcon& icon, const QString& tip) {
    auto* button = new QToolButton(this);
    button->setIcon(icon);
    button->setIconSize(QSize(kIconSize, kIconSize));
    button->setFixedSize(kButtonSize, kButtonSize);
    button->setToolTip(tip);
    button->setFocusPolicy(Qt::NoFocus);
    button->setAutoRaise(true);
    layout->addWidget(button);
    return button;
}

QWidget* SnipToolbar::add_separator(QLayout* layout) {
    auto* line = new QFrame(this);
    line->setObjectName(QStringLiteral("snipSeparator"));
    line->setFixedSize(1, kIconSize);
    layout->addWidget(line);
    return line;
}

void SnipToolbar::update_separators() {
    auto group_visible = [](const Group& group) {
        return std::any_of(group.buttons.begin(), group.buttons.end(),
                           [](const QToolButton* button) { return !button->isHidden(); });
    };
    for (std::size_t i = 0; i < groups_.size(); ++i) {
        if (groups_[i].separator == nullptr) {
            continue;
        }
        bool later = false;
        for (std::size_t j = i + 1; j < groups_.size(); ++j) {
            later = later || group_visible(groups_[j]);
        }
        // 分隔线只出现在"前后都有按钮"的地方
        groups_[i].separator->setVisible(group_visible(groups_[i]) && later);
    }
    adjustSize();
}

void SnipToolbar::set_tool(SnipTool tool) {
    for (const auto& [button_tool, button] : tool_buttons_) {
        button->setChecked(button_tool == tool);
    }
}

void SnipToolbar::set_style(bool visible, const QColor& color, int size_index) {
    if (const qsizetype index = palette().indexOf(color); index >= 0) {
        color_group_->button(static_cast<int>(index))->setChecked(true);
    } else {
        // 不在调色板里的颜色（以后若支持自定义颜色）：一个也不勾
        color_group_->setExclusive(false);
        for (QAbstractButton* button : color_group_->buttons()) {
            button->setChecked(false);
        }
        color_group_->setExclusive(true);
    }
    if (QAbstractButton* button = size_group_->button(size_index)) {
        button->setChecked(true);
    }
    if (style_row_->isHidden() == visible) {
        style_row_->setVisible(visible);
        adjustSize();  // 第二排出现/消失后工具栏高度变了，使用方据此重新摆放位置
    }
}

void SnipToolbar::set_history(bool can_undo, bool can_redo) {
    action_buttons_[Action::Undo]->setEnabled(can_undo);
    action_buttons_[Action::Redo]->setEnabled(can_redo);
}

void SnipToolbar::set_tools_visible(bool visible) {
    for (const auto& [tool, button] : tool_buttons_) {
        button->setVisible(visible);
    }
    for (const Action action : {Action::Undo, Action::Redo}) {
        action_buttons_[action]->setVisible(visible);
    }
    update_separators();
}

void SnipToolbar::set_action_visible(Action action, bool visible) {
    action_buttons_[action]->setVisible(visible);
    update_separators();
}

void SnipToolbar::set_done(const QIcon& icon, const QString& tip) {
    action_buttons_[Action::Copy]->setIcon(icon);
    action_buttons_[Action::Copy]->setToolTip(tip);
}

}  // namespace mp::ui
