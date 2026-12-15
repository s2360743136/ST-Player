#include "app_icon.h"

#if defined(_WIN32)
#include <windows.h>
#endif

#include <QCoreApplication>
#include <QDir>
#include <QImage>
#include <QPainter>
#include <QPixmap>

#include <algorithm>

#include "icons.h"
#include "theme.h"

namespace mp::ui {

namespace {

#if defined(_WIN32)
constexpr int kIconResourceId = 1;  // player.rc.in 里的 "1 ICON"
// 和 scripts/make_icon.py 生成的尺寸一致；Qt 按控件大小和缩放比例从中挑最合适的
constexpr int kIconSizes[] = {16, 20, 24, 32, 40, 48, 64, 128, 256};
#endif
// 托盘图标最大也就 32 像素（200% 缩放的 16），加角标只做这些尺寸
constexpr int kBadgeSizes[] = {16, 20, 24, 32, 40, 48, 64};

#if defined(_WIN32)
QPixmap load_icon(int size) {
    // 尺寸正好存在时原样取出，否则系统从最接近的尺寸缩放
    const auto icon = static_cast<HICON>(LoadImageW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(kIconResourceId),
                                                    IMAGE_ICON, size, size, LR_DEFAULTCOLOR));
    if (icon == nullptr) {
        return {};
    }
    const QImage image = QImage::fromHICON(icon);
    DestroyIcon(icon);
    return QPixmap::fromImage(image);
}
#endif

}  // namespace

QIcon app_icon() {
    QIcon icon;
#if defined(_WIN32)
    for (const int size : kIconSizes) {
        const QPixmap pixmap = load_icon(size);
        if (!pixmap.isNull()) {
            icon.addPixmap(pixmap);
        }
    }
#elif defined(__APPLE__)
    // 优先从 .app/Contents/Resources/player.png 加载图标，回退至内置矢量图标
    const QString bundle_png =
        QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("../Resources/player.png"));
    const QPixmap base(bundle_png);
    if (!base.isNull()) {
        for (const int size : {16, 32, 64, 128, 256}) {
            icon.addPixmap(base.scaled(size, size, Qt::KeepAspectRatio, Qt::SmoothTransformation));
        }
    }
#endif
    return icon.isNull() ? make_icon(Icon::PlayCircle, theme::kAccent) : icon;
}

QIcon app_icon_with_badge(const QColor& color) {
    const QIcon base = app_icon();
    QIcon icon;
    for (const int size : kBadgeSizes) {
        QPixmap pixmap = base.pixmap(QSize(size, size), 1.0);  // 按物理像素取，不让 Qt 再乘缩放比例
        QPainter painter(&pixmap);
        painter.setRenderHint(QPainter::Antialiasing);
        // 圆点直径约为图标的 45%，贴右下角；白边让红点在蓝色图标和任何任务栏底色上都分得清
        const qreal radius = size * 0.225;
        const QPointF center(size - radius - size * 0.02, size - radius - size * 0.02);
        painter.setPen(QPen(Qt::white, std::max(1.0, size / 16.0)));
        painter.setBrush(color);
        painter.drawEllipse(center, radius, radius);
        painter.end();
        icon.addPixmap(pixmap);
    }
    return icon;
}

}  // namespace mp::ui
