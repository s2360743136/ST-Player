#pragma once

#include <QColor>
#include <QFrame>
#include <QIcon>
#include <QList>

#include <map>
#include <vector>

#include "annotation.h"

class QButtonGroup;
class QToolButton;

namespace mp::ui {

// 截图选好区域后出现在选区旁边的工具栏（贴图编辑、长截图结果的编辑窗口也用它）。
// 第一排：标注工具 | 撤销 重做 | 识别文字 翻译 长截图 录制GIF | 贴图 保存 | 取消 完成；
// 选了标注工具（或选中了一条标注）时多出第二排：粗细三档 + 颜色。
// 工具栏只管显示和发信号，状态由使用它的地方维护后再通过 set_* 同步回来。
class SnipToolbar : public QFrame {
    Q_OBJECT

public:
    enum class Action { Undo, Redo, Ocr, Translate, LongCapture, RecordGif, Pin, Save, Cancel, Copy };
    Q_ENUM(Action)

    explicit SnipToolbar(QWidget* parent = nullptr);

    // 下面几个只更新按钮状态，不发信号
    void set_tool(SnipTool tool);
    // 第二排是否显示，以及显示哪个颜色、哪档粗细被选中
    void set_style(bool visible, const QColor& color, int size_index);
    void set_history(bool can_undo, bool can_redo);

    // 按场景隐藏按钮：长截图、录 GIF 时只要"开始"，标注工具都不要；图片编辑窗口里没有录制
    void set_tools_visible(bool visible);
    void set_action_visible(Action action, bool visible);
    // "完成"按钮的图标和提示（默认是对勾"复制到剪贴板"，长截图时换成"开始长截图"）
    void set_done(const QIcon& icon, const QString& tip);

    // 调色板里的颜色（第一个是默认颜色）
    [[nodiscard]] static const QList<QColor>& palette();

signals:
    // 点了某个工具按钮。再点一次当前工具表示取消选择（回到调整选区）
    void tool_clicked(mp::ui::SnipTool tool);
    void color_chosen(const QColor& color);
    void size_chosen(int index);
    void action_triggered(mp::ui::SnipToolbar::Action action);

private:
    QToolButton* add_button(QLayout* layout, const QIcon& icon, const QString& tip);
    QWidget* add_separator(QLayout* layout);
    void update_separators();

    // 第一排的一组按钮和它后面的分隔线：整组都隐藏时分隔线也要跟着藏，免得出现两条挨着的线
    struct Group {
        QList<QToolButton*> buttons;
        QWidget* separator = nullptr;
    };

    std::map<SnipTool, QToolButton*> tool_buttons_;
    std::map<Action, QToolButton*> action_buttons_;
    std::vector<Group> groups_;
    QWidget* style_row_ = nullptr;  // 第二排：粗细 + 颜色
    QButtonGroup* size_group_ = nullptr;
    QButtonGroup* color_group_ = nullptr;
};

}  // namespace mp::ui
