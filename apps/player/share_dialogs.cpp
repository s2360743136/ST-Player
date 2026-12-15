#include "share_dialogs.h"

#include <QApplication>
#include <QClipboard>
#include <QComboBox>
#include <QDateTime>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QTreeWidget>
#include <QVBoxLayout>

#include "account_dialogs.h"
#include "crypto/encoding.h"
#include "vault_ui.h"

namespace mp::ui {

namespace {

constexpr int kMaxPasteLength = 4096;  // 剪贴板里超过这么长的文字不会是分享链接，不自动填
constexpr int kLinkRole = Qt::UserRole;        // 分享记录里每一行存的：完整链接
constexpr int kCodeRole = Qt::UserRole + 1;    // 提取码
constexpr int kIdRole = Qt::UserRole + 2;      // 分享编号
constexpr int kExpiresRole = Qt::UserRole + 3;  // 到期时间

bool parses_as_share(const QString& text) {
    return text.size() < kMaxPasteLength && crypto::parse_share_text(text.toStdString()).has_value();
}

QString share_state(const VaultShare& share) {
    if (share.cancelled) {
        return QStringLiteral("已取消");
    }
    if (share.expires_at > 0 && share.expires_at <= QDateTime::currentSecsSinceEpoch()) {
        return QStringLiteral("已过期");
    }
    return QStringLiteral("有效");
}

}  // namespace

// ============================================================================
// 分享一个文件
// ============================================================================

ShareDialog::ShareDialog(Vault& vault, const QString& file_id, const QString& name, QWidget* parent)
    : QDialog(parent), vault_(vault), file_id_(file_id), name_(name) {
    setWindowTitle(QStringLiteral("分享「%1」").arg(name));
    resize(640, 560);
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(20, 18, 20, 16);
    layout->setSpacing(10);

    layout->addWidget(make_hint(
        QStringLiteral("对方要用 ST-Player 看：先把加密文件（.stpenc）发给对方（微信、QQ、网盘、U 盘都行），"
                       "再把下面的链接和提取码发给他。对方领取时要登录他自己的 ST-Player 账号；"
                       "到期或者你取消分享以后，对方就打不开了。"),
        this));

    auto* create_row = new QHBoxLayout;
    create_row->addWidget(new QLabel(QStringLiteral("有效期"), this));
    days_ = new QComboBox(this);
    days_->addItem(QStringLiteral("1 天"), 1);
    days_->addItem(QStringLiteral("7 天"), 7);
    days_->addItem(QStringLiteral("30 天"), 30);
    days_->addItem(QStringLiteral("永久"), 0);
    days_->setCurrentIndex(1);
    create_row->addWidget(days_);
    create_row->addStretch(1);
    create_ = make_primary(QStringLiteral("创建分享链接"), this);
    connect(create_, &QPushButton::clicked, this, &ShareDialog::create_share);
    create_row->addWidget(create_);
    layout->addLayout(create_row);

    // 新建的分享：整段话（链接、提取码、有效期、怎么领取）可以直接复制发给对方
    result_box_ = new QWidget(this);
    auto* result_layout = new QVBoxLayout(result_box_);
    result_layout->setContentsMargins(0, 0, 0, 0);
    result_ = new QPlainTextEdit(result_box_);
    result_->setObjectName(QStringLiteral("ocrText"));  // 借用识字结果框的样式
    result_->setReadOnly(true);
    result_->setFixedHeight(120);
    result_layout->addWidget(result_);
    auto* copy = make_primary(QStringLiteral("复制，发给对方"), result_box_);
    connect(copy, &QPushButton::clicked, this, [this, copy] {
        QApplication::clipboard()->setText(result_->toPlainText());
        copy->setText(QStringLiteral("已复制"));
    });
    auto* copy_row = new QHBoxLayout;
    copy_row->addStretch(1);
    copy_row->addWidget(copy);
    result_layout->addLayout(copy_row);
    result_box_->hide();
    layout->addWidget(result_box_);

    layout->addWidget(new QLabel(QStringLiteral("分享记录"), this));
    shares_ = new QTreeWidget(this);
    shares_->setHeaderLabels({QStringLiteral("创建时间"), QStringLiteral("有效期"), QStringLiteral("领取的人"),
                              QStringLiteral("状态")});
    shares_->setRootIsDecorated(true);
    shares_->header()->setStretchLastSection(false);
    shares_->header()->setSectionResizeMode(2, QHeaderView::Stretch);
    layout->addWidget(shares_, 1);

    copy_link_ = new QPushButton(QStringLiteral("复制链接"), this);
    copy_link_->setToolTip(QStringLiteral("只有在这台电脑上创建的分享才记得链接（链接里的分享密钥服务器上没有）"));
    connect(copy_link_, &QPushButton::clicked, this, &ShareDialog::copy_selected_link);
    cancel_share_ = new QPushButton(QStringLiteral("取消分享…"), this);
    connect(cancel_share_, &QPushButton::clicked, this, &ShareDialog::cancel_selected);
    auto* refresh = new QPushButton(QStringLiteral("刷新"), this);
    connect(refresh, &QPushButton::clicked, this, &ShareDialog::reload);
    auto* close = new QPushButton(QStringLiteral("关闭"), this);
    connect(close, &QPushButton::clicked, this, &QDialog::accept);
    auto* buttons = new QHBoxLayout;
    buttons->addWidget(copy_link_);
    buttons->addWidget(cancel_share_);
    buttons->addWidget(refresh);
    buttons->addStretch(1);
    buttons->addWidget(close);
    error_ = make_error(this);
    layout->addWidget(error_);
    layout->addLayout(buttons);

    const auto update_buttons = [this] {
        const QTreeWidgetItem* item = shares_->currentItem();
        while (item != nullptr && item->parent() != nullptr) {
            item = item->parent();  // 选中的是领取人那一行时，按它所属的分享算
        }
        copy_link_->setEnabled(item != nullptr && !item->data(0, kLinkRole).toString().isEmpty());
        cancel_share_->setEnabled(item != nullptr && item->text(3) == QStringLiteral("有效"));
    };
    connect(shares_, &QTreeWidget::currentItemChanged, this, update_buttons);
    update_buttons();
    reload();
}

void ShareDialog::create_share() {
    create_->setEnabled(false);
    show_error(error_, {});
    vault_.create_share(file_id_, name_, days_->currentData().toInt(), this,
                        [this](const std::expected<NewShare, QString>& share) {
                            create_->setEnabled(true);
                            if (!share) {
                                show_error(error_, share.error());
                                return;
                            }
                            result_->setPlainText(share_message(name_, share->link, share->code, share->expires_at));
                            result_box_->show();
                            reload();
                        });
}

void ShareDialog::reload() {
    vault_.list_shares(file_id_, this, [this](const std::expected<QList<VaultShare>, QString>& shares) {
        if (!shares) {
            show_error(error_, shares.error());
            return;
        }
        shares_->clear();
        for (const VaultShare& share : *shares) {
            // 这一行只写人数，每个领取的人在下面单独一行（领取时间、打开次数）
            auto* item = new QTreeWidgetItem(shares_, {format_time(share.created_at), format_expiry(share.expires_at),
                                                       share.members.isEmpty()
                                                           ? QStringLiteral("还没人领取")
                                                           : QStringLiteral("%1 人领取").arg(share.members.size()),
                                                       share_state(share)});
            item->setData(0, kLinkRole, share.link);
            item->setData(0, kCodeRole, share.code);
            item->setData(0, kIdRole, share.id);
            item->setData(0, kExpiresRole, share.expires_at);
            for (const ShareMember& member : share.members) {
                new QTreeWidgetItem(item, {QString(), QString(),
                                           QStringLiteral("%1 · %2 领取 · 打开 %3 次")
                                               .arg(member.email, format_time(member.accepted_at))
                                               .arg(member.open_count),
                                           QString()});
            }
        }
        shares_->expandAll();
        for (int column = 0; column < shares_->columnCount(); ++column) {
            if (column != 2) {
                shares_->resizeColumnToContents(column);
            }
        }
        // 默认选中最新的一条，"复制链接""取消分享"直接能点
        if (shares_->topLevelItemCount() > 0) {
            shares_->setCurrentItem(shares_->topLevelItem(0));
        }
    });
}

void ShareDialog::copy_selected_link() {
    const QTreeWidgetItem* item = shares_->currentItem();
    while (item != nullptr && item->parent() != nullptr) {
        item = item->parent();
    }
    if (item == nullptr || item->data(0, kLinkRole).toString().isEmpty()) {
        return;
    }
    QApplication::clipboard()->setText(share_message(name_, item->data(0, kLinkRole).toString(),
                                                     item->data(0, kCodeRole).toString(),
                                                     item->data(0, kExpiresRole).toLongLong()));
    copy_link_->setText(QStringLiteral("已复制"));
}

void ShareDialog::cancel_selected() {
    const QTreeWidgetItem* item = shares_->currentItem();
    while (item != nullptr && item->parent() != nullptr) {
        item = item->parent();
    }
    if (item == nullptr) {
        return;
    }
    const QString share_id = item->data(0, kIdRole).toString();
    const auto answer = QMessageBox::question(
        this, QStringLiteral("取消分享"),
        QStringLiteral("取消以后，领取了这个分享的人马上就打不开了，链接也不能再领取。要取消吗？"));
    if (answer != QMessageBox::Yes) {
        return;
    }
    vault_.cancel_share(share_id, this, [this](const QString& error) {
        show_error(error_, error);
        reload();
    });
}

// ============================================================================
// 领取分享
// ============================================================================

ShareLinkDialog::ShareLinkDialog(Vault& vault, QWidget* parent, const QString& intro) : QDialog(parent), vault_(vault) {
    setWindowTitle(QStringLiteral("打开分享链接"));
    setMinimumWidth(520);
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(20, 18, 20, 16);
    layout->setSpacing(10);
    if (!intro.isEmpty()) {
        auto* label = new QLabel(intro, this);
        label->setWordWrap(true);
        layout->addWidget(label);
    }
    layout->addWidget(new QLabel(QStringLiteral("把对方发来的分享链接粘贴到这里（连同提取码整段粘贴也行）："), this));
    text_ = new QPlainTextEdit(this);
    text_->setObjectName(QStringLiteral("ocrText"));
    text_->setFixedHeight(96);
    text_->setPlaceholderText(QStringLiteral("https://…/s/…#…"));
    layout->addWidget(text_);

    auto* code_row = new QHBoxLayout;
    code_row->addWidget(new QLabel(QStringLiteral("提取码"), this));
    code_ = new QLineEdit(this);
    code_->setMaxLength(4);
    code_->setFixedWidth(90);
    code_row->addWidget(code_);
    code_row->addStretch(1);
    layout->addLayout(code_row);

    error_ = make_error(this);
    layout->addWidget(error_);
    result_ = new QLabel(this);
    result_->setWordWrap(true);
    result_->hide();
    layout->addWidget(result_);
    layout->addWidget(make_hint(QStringLiteral("领取要登录你自己的 ST-Player 账号。领取以后，双击对方发给你的加密文件就能看，"
                                               "每次打开都要联网；分享到期或被取消后就打不开了。"),
                                this));

    auto* close = new QPushButton(QStringLiteral("关闭"), this);
    connect(close, &QPushButton::clicked, this, [this] { accepted_ ? accept() : reject(); });
    accept_ = make_primary(QStringLiteral("领取"), this);
    accept_->setDefault(true);
    connect(accept_, &QPushButton::clicked, this, &ShareLinkDialog::accept_share);
    open_ = make_primary(QStringLiteral("打开加密文件…"), this);
    open_->hide();
    connect(open_, &QPushButton::clicked, this, [this] {
        open_file_requested_ = true;
        accept();
    });
    auto* buttons = new QHBoxLayout;
    buttons->addStretch(1);
    buttons->addWidget(close);
    buttons->addWidget(accept_);
    buttons->addWidget(open_);
    layout->addLayout(buttons);

    connect(text_, &QPlainTextEdit::textChanged, this, &ShareLinkDialog::text_changed);
    // 剪贴板里正好是分享链接（多半是刚从聊天窗口复制的）就自动填上
    const QString clipboard = QApplication::clipboard()->text().trimmed();
    if (parses_as_share(clipboard)) {
        text_->setPlainText(clipboard);
    }
    (code_->text().isEmpty() && !text_->toPlainText().isEmpty() ? static_cast<QWidget*>(code_)
                                                                 : static_cast<QWidget*>(text_))
        ->setFocus();
}

void ShareLinkDialog::text_changed() {
    // 粘贴的文字里带着提取码就顺手填上
    const auto link = crypto::parse_share_text(text_->toPlainText().toStdString());
    if (link && !link->code.empty() && code_->text().isEmpty()) {
        code_->setText(QString::fromStdString(link->code));
    }
}

void ShareLinkDialog::accept_share() {
    show_error(error_, {});
    if (!ensure_vault_ready(vault_, this, false, QStringLiteral("领取分享要先登录你自己的 ST-Player 账号（没有的话注册一个，要邮箱验证）。"))) {
        return;
    }
    accept_->setEnabled(false);
    vault_.accept_share(text_->toPlainText(), code_->text(), this,
                        [this](const std::expected<AcceptedShare, QString>& share) {
                            accept_->setEnabled(true);
                            if (!share) {
                                show_error(error_, share.error());
                                return;
                            }
                            accepted_ = *share;
                            result_->setText(QStringLiteral("已领取「%1」（来自 %2，%3）。\n"
                                                            "现在双击对方发给你的加密文件就能打开了。")
                                                 .arg(share->name.isEmpty() ? QStringLiteral("加密文件") : share->name,
                                                      share->owner_email, format_expiry(share->expires_at)));
                            result_->show();
                            accept_->hide();
                            open_->show();
                            open_->setDefault(true);
                            text_->setReadOnly(true);
                            code_->setReadOnly(true);
                        });
}

}  // namespace mp::ui
