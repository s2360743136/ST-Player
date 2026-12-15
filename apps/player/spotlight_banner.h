#pragma once

#include <QList>
#include <QPixmap>
#include <QTimer>
#include <QWidget>

#include "video_sources.h"

namespace mp::ui {

// 影视首页最上面的横幅：轮流展示最新更新的前几部（"暖色影院"的样子；手机版那边是能横滑的卡片轮播）。
// 背景是同一张海报缩得很小再放大（等于很重的模糊）+ 从左到右由深到浅的渐变；左边清楚的海报，
// 右边「最新更新」小标签、片名、琥珀色的更新到哪 + 年份地区类型、三行简介、「▶ 立即观看」。
// 每 6 秒换一部，鼠标停在上面时不换；右下角的小圆点点了跳到那一部，点别的地方 = 打开这部（和双击海报一样）
class SpotlightBanner : public QWidget {
    Q_OBJECT

public:
    explicit SpotlightBanner(QWidget* parent = nullptr);

    // 换一批（首页重新加载时）；空的就藏起来
    void set_videos(const QList<CmsVideo>& videos);
    // 第 index 部的海报下好了（按 poster_size() 下的）
    void set_poster(int index, const QPixmap& pixmap);
    // 左上角那个小标签的字（默认「最新更新」；B 站视频源是「B 站热门」「播放最多」）
    void set_tag(const QString& tag);
    [[nodiscard]] static QSize poster_size();

    [[nodiscard]] QSize sizeHint() const override;
    [[nodiscard]] QSize minimumSizeHint() const override;

signals:
    void open_requested(int index);

protected:
    void paintEvent(QPaintEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void enterEvent(QEnterEvent* event) override;
    void leaveEvent(QEvent* event) override;

private:
    void show_index(int index);
    [[nodiscard]] QRectF dot_rect(int index) const;

    QList<CmsVideo> videos_;
    QList<QPixmap> posters_;
    QList<QPixmap> backdrops_;  // 模糊过的背景（海报到了才有）
    int current_ = 0;
    QString tag_ = QStringLiteral("最新更新");  // 见 set_tag
    QTimer timer_;
    bool hovered_ = false;
};

}  // namespace mp::ui
