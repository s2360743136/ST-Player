#pragma once

#include <QColor>
#include <QRect>
#include <QWidget>

namespace mp::ui {

// 长截图、录 GIF 时套在选区外面的一圈框。
// 鼠标能直接点穿（不挡住下面的程序，滚轮也照样滚到下面的网页上），而且不会被截进画面。
class RegionFrame : public QWidget {
    Q_OBJECT

public:
    // physical：选区（物理像素）；框画在选区外面一圈，不压住选区里的内容
    RegionFrame(const QRect& physical, const QColor& color);

protected:
    void paintEvent(QPaintEvent* event) override;

private:
    QColor color_;
};

// 让窗口不出现在任何截屏、录屏里（Windows 10 2004 起支持；更老的系统上什么也不做）。
// 长截图的控制面板、录 GIF 的状态条就算摆在选区里也不会被拍进去
void exclude_from_capture(QWidget* window);

// 选区所在屏幕上，给一个 size 大小（逻辑像素）的面板找个不挡住选区的位置：
// 依次试右边、左边、下面、上面，都放不下就放在选区里面的右下角（面板本身不会被截进去）
[[nodiscard]] QPoint place_beside(const QRect& physical, QSize size);

}  // namespace mp::ui
