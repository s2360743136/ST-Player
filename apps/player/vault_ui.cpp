#include "vault_ui.h"

#include <QDateTime>
#include <QLabel>
#include <QLocale>
#include <QPushButton>

namespace mp::ui {

QString format_time(qint64 unix_seconds) {
    if (unix_seconds <= 0) {
        return QStringLiteral("—");
    }
    return QDateTime::fromSecsSinceEpoch(unix_seconds).toString(QStringLiteral("yyyy-MM-dd HH:mm"));
}

QString format_expiry(qint64 expires_at) {
    return expires_at <= 0 ? QStringLiteral("永久有效") : QStringLiteral("%1 到期").arg(format_time(expires_at));
}

QString format_size(qint64 bytes) {
    return QLocale().formattedDataSize(bytes, 1, QLocale::DataSizeTraditionalFormat);
}

QString share_message(const QString& name, const QString& link, const QString& code, qint64 expires_at) {
    // "提取码：" 这个写法领取时能自动认出来（crypto::parse_share_text），对方整段粘贴就行
    return QStringLiteral("我用 ST-Player 分享了「%1」给你\n"
                          "链接：%2\n"
                          "提取码：%3\n"
                          "有效期：%4\n"
                          "先把我发的加密文件（.stpenc）存到电脑上，再在 ST-Player 里点「加密 → 打开分享链接」，"
                          "把这段话整个粘贴进去领取，之后双击加密文件就能看。")
        .arg(name, link, code, format_expiry(expires_at));
}

QLabel* make_hint(const QString& text, QWidget* parent) {
    auto* label = new QLabel(text, parent);
    label->setProperty("secondary", true);
    label->setWordWrap(true);
    return label;
}

QLabel* make_error(QWidget* parent) {
    auto* label = new QLabel(parent);
    label->setProperty("error", true);
    label->setWordWrap(true);
    label->setTextInteractionFlags(Qt::TextSelectableByMouse);  // 错误说明可以选中复制，方便发给别人问
    label->hide();
    return label;
}

void show_error(QLabel* label, const QString& text) {
    label->setText(text);
    label->setVisible(!text.isEmpty());
}

QPushButton* make_primary(const QString& text, QWidget* parent) {
    auto* button = new QPushButton(text, parent);
    button->setProperty("primary", true);
    return button;
}

}  // namespace mp::ui
