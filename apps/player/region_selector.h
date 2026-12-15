#pragma once

#include <QEventLoop>
#include <QRect>
#include <QWidget>

#include <optional>

class QScreen;

namespace mp::ui {

// 框选录制区域：在指定屏幕上铺一层半透明遮罩，用户拖出一个矩形。
// Enter 或双击确认，Esc 或右键取消；松开鼠标后还可以重新拖。
class RegionSelector : public QWidget {
    Q_OBJECT

public:
    // 阻塞直到用户确认或取消。返回选中的区域（逻辑坐标，相对屏幕左上角），取消返回空。
    // parent 传当前的模态对话框：遮罩必须挂在它下面，否则会被模态对话框拦截所有输入
    static std::optional<QRect> select(QScreen* screen, QWidget* parent);

protected:
    void paintEvent(QPaintEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void mouseDoubleClickEvent(QMouseEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;

private:
    RegionSelector(QScreen* screen, QWidget* parent);

    [[nodiscard]] QRect selection() const;
    void finish(bool accepted);

    QScreen* screen_;
    QPoint anchor_;          // 按下鼠标的位置
    QPoint current_;         // 当前鼠标位置
    bool dragging_ = false;
    bool has_selection_ = false;
    QEventLoop loop_;
    std::optional<QRect> result_;
};

}  // namespace mp::ui
