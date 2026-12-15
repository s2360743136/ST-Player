#include "vault_window.h"

#include <QCheckBox>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QMessageBox>
#include <QPushButton>
#include <QShowEvent>
#include <QTabWidget>
#include <QTreeWidget>
#include <QVBoxLayout>

#include <filesystem>

#include "account_dialogs.h"
#include "crypto/stpenc.h"
#include "share_dialogs.h"
#include "theme.h"
#include "vault_ui.h"

namespace mp::ui {

namespace {

constexpr int kIndexRole = Qt::UserRole;  // 每一行存的：在 files_ / received_ 里的下标
const QString kEncryptedFilter = QStringLiteral("ST-Player 加密文件 (*.stpenc)");

QTreeWidget* make_view(const QStringList& headers, int stretch_column, QWidget* parent) {
    auto* view = new QTreeWidget(parent);
    view->setHeaderLabels(headers);
    view->setRootIsDecorated(false);
    view->setUniformRowHeights(true);
    view->setAlternatingRowColors(true);
    view->header()->setStretchLastSection(false);
    view->header()->setSectionResizeMode(stretch_column, QHeaderView::Stretch);
    return view;
}

void fit_columns(QTreeWidget* view, int stretch_column) {
    for (int column = 0; column < view->columnCount(); ++column) {
        if (column != stretch_column) {
            view->resizeColumnToContents(column);
        }
    }
}

std::filesystem::path fs_path(const QString& path) {
#if defined(_WIN32)
    return {path.toStdWString()};
#else
    return {path.toStdString()};
#endif
}

}  // namespace

VaultWindow::VaultWindow(Vault& vault, QWidget* parent) : QDialog(parent), vault_(vault) {
    setWindowTitle(QStringLiteral("我的加密文件"));
    setWindowFlag(Qt::WindowMaximizeButtonHint, true);
    resize(860, 540);
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(18, 16, 18, 14);
    layout->setSpacing(10);

    auto* header = new QHBoxLayout;
    account_ = new QLabel(this);
    header->addWidget(account_, 1);
    account_button_ = new QPushButton(this);
    connect(account_button_, &QPushButton::clicked, this, [this] {
        if (vault_.logged_in()) {
            AccountDialog dialog(vault_, this);
            dialog.exec();
        } else {
            LoginDialog dialog(vault_, this);
            dialog.exec();
        }
    });
    header->addWidget(account_button_);
    layout->addLayout(header);

    tabs_ = new QTabWidget(this);
    layout->addWidget(tabs_, 1);

    // ---- 我加密的 ----
    auto* mine = new QWidget(tabs_);
    auto* mine_layout = new QVBoxLayout(mine);
    mine_layout->setContentsMargins(10, 10, 10, 10);
    files_view_ = make_view({QStringLiteral("文件名"), QStringLiteral("大小"), QStringLiteral("加密时间"),
                             QStringLiteral("打开次数"), QStringLiteral("分享中"), QStringLiteral("状态")},
                            0, mine);
    mine_layout->addWidget(files_view_, 1);
    auto* encrypt = new QPushButton(QStringLiteral("加密文件…"), mine);
    connect(encrypt, &QPushButton::clicked, this, &VaultWindow::encrypt_requested);
    open_ = new QPushButton(QStringLiteral("打开"), mine);
    connect(open_, &QPushButton::clicked, this, &VaultWindow::open_selected_file);
    share_ = make_primary(QStringLiteral("分享…"), mine);
    connect(share_, &QPushButton::clicked, this, &VaultWindow::share_selected);
    revoke_ = new QPushButton(QStringLiteral("作废…"), mine);
    revoke_->setToolTip(QStringLiteral("作废以后谁都打不开这个文件了（包括你自己），分享也同时失效"));
    connect(revoke_, &QPushButton::clicked, this, &VaultWindow::revoke_selected);
    show_revoked_ = new QCheckBox(QStringLiteral("显示已作废的"), mine);
    connect(show_revoked_, &QCheckBox::toggled, this, &VaultWindow::fill_files);
    auto* refresh = new QPushButton(QStringLiteral("刷新"), mine);
    connect(refresh, &QPushButton::clicked, this, &VaultWindow::reload);
    auto* mine_buttons = new QHBoxLayout;
    for (QWidget* widget : std::initializer_list<QWidget*>{encrypt, open_, share_, revoke_}) {
        mine_buttons->addWidget(widget);
    }
    mine_buttons->addStretch(1);
    mine_buttons->addWidget(show_revoked_);
    mine_buttons->addWidget(refresh);
    mine_layout->addLayout(mine_buttons);
    tabs_->addTab(mine, QStringLiteral("我加密的"));
    connect(files_view_, &QTreeWidget::itemDoubleClicked, this, &VaultWindow::open_selected_file);
    const auto update_buttons = [this] {
        const VaultFile* file = selected_file();
        open_->setEnabled(file != nullptr && !file->revoked);
        share_->setEnabled(file != nullptr && !file->revoked);
        revoke_->setEnabled(file != nullptr && !file->revoked);
    };
    connect(files_view_, &QTreeWidget::itemSelectionChanged, this, update_buttons);

    // ---- 分享给我的 ----
    auto* others = new QWidget(tabs_);
    auto* others_layout = new QVBoxLayout(others);
    others_layout->setContentsMargins(10, 10, 10, 10);
    received_view_ = make_view({QStringLiteral("文件名"), QStringLiteral("分享人"), QStringLiteral("有效期"),
                                QStringLiteral("领取时间"), QStringLiteral("状态")},
                               0, others);
    others_layout->addWidget(received_view_, 1);
    auto* link = make_primary(QStringLiteral("打开分享链接…"), others);
    connect(link, &QPushButton::clicked, this, &VaultWindow::share_link_requested);
    auto* open_received = new QPushButton(QStringLiteral("打开…"), others);
    open_received->setToolTip(QStringLiteral("选择对方发给你的加密文件打开"));
    connect(open_received, &QPushButton::clicked, this, &VaultWindow::open_received);
    auto* refresh_received = new QPushButton(QStringLiteral("刷新"), others);
    connect(refresh_received, &QPushButton::clicked, this, &VaultWindow::reload);
    auto* others_buttons = new QHBoxLayout;
    others_buttons->addWidget(link);
    others_buttons->addWidget(open_received);
    others_buttons->addStretch(1);
    others_buttons->addWidget(refresh_received);
    others_layout->addLayout(others_buttons);
    tabs_->addTab(others, QStringLiteral("分享给我的"));
    connect(received_view_, &QTreeWidget::itemDoubleClicked, this, &VaultWindow::open_received);

    error_ = make_error(this);
    layout->addWidget(error_);
    auto* close = new QPushButton(QStringLiteral("关闭"), this);
    connect(close, &QPushButton::clicked, this, &QDialog::close);
    auto* bottom = new QHBoxLayout;
    bottom->addWidget(make_hint(QStringLiteral("文件只在你的电脑上，服务器只保存钥匙的一半和分享记录；"
                                               "每次打开都要联网，作废、分享到期后就打不开了。"),
                                this),
                      1);
    bottom->addWidget(close);
    layout->addLayout(bottom);

    connect(&vault_, &Vault::account_changed, this, [this] {
        if (isVisible()) {
            reload();
        }
    });
    update_buttons();
}

void VaultWindow::showEvent(QShowEvent* event) {
    QDialog::showEvent(event);
    if (!event->spontaneous()) {
        reload();  // 每次打开窗口都拉最新的（打开次数、领取的人随时在变）
    }
}

void VaultWindow::update_account() {
    if (!vault_.logged_in()) {
        account_->setText(QStringLiteral("还没有登录。登录以后才能加密文件、查看分享"));
        account_button_->setText(QStringLiteral("登录 / 注册…"));
        return;
    }
    QString text = QStringLiteral("已登录：%1").arg(vault_.email());
    if (!vault_.has_key()) {
        text += vault_.account_has_key() ? QStringLiteral("　·　这台电脑上还没有你的密钥")
                                         : QStringLiteral("　·　还没有生成密钥");
    }
    account_->setText(text);
    account_button_->setText(QStringLiteral("账号…"));
}

void VaultWindow::reload() {
    update_account();
    show_error(error_, {});
    if (!vault_.logged_in()) {
        files_.clear();
        received_.clear();
        fill_files();
        fill_received();
        return;
    }
    vault_.list_files(this, [this](const std::expected<QList<VaultFile>, QString>& result) {
        if (!result) {
            show_error(error_, result.error());
            return;
        }
        files_ = *result;
        fill_files();
    });
    vault_.list_received(this, [this](const std::expected<QList<ReceivedShare>, QString>& result) {
        if (!result) {
            show_error(error_, result.error());
            return;
        }
        received_ = *result;
        fill_received();
    });
}

void VaultWindow::fill_files() {
    files_view_->clear();
    for (int i = 0; i < files_.size(); ++i) {
        const VaultFile& file = files_[i];
        if (file.revoked && !show_revoked_->isChecked()) {
            continue;
        }
        auto* item = new QTreeWidgetItem(
            files_view_, {file.name, format_size(file.size), format_time(file.created_at),
                          QString::number(file.open_count),
                          file.active_shares > 0 ? QStringLiteral("%1 个").arg(file.active_shares) : QStringLiteral("—"),
                          file.revoked ? QStringLiteral("已作废") : QStringLiteral("正常")});
        item->setData(0, kIndexRole, i);
        item->setToolTip(0, file.local_path.isEmpty() ? QStringLiteral("这台电脑上没有记下它的位置")
                                                      : QDir::toNativeSeparators(file.local_path));
        if (file.revoked) {
            for (int column = 0; column < item->columnCount(); ++column) {
                item->setForeground(column, theme::kTextDisabled);
            }
        }
    }
    fit_columns(files_view_, 0);
}

void VaultWindow::fill_received() {
    received_view_->clear();
    for (int i = 0; i < received_.size(); ++i) {
        const ReceivedShare& share = received_[i];
        auto* item = new QTreeWidgetItem(
            received_view_,
            {share.name.isEmpty() ? QStringLiteral("（在别的电脑上领取的，这里看不到文件名）") : share.name,
             share.owner_email, format_expiry(share.expires_at), format_time(share.accepted_at),
             share.active ? QStringLiteral("可以打开") : QStringLiteral("已失效")});
        item->setData(0, kIndexRole, i);
        if (!share.active) {
            for (int column = 0; column < item->columnCount(); ++column) {
                item->setForeground(column, theme::kTextDisabled);
            }
        }
    }
    fit_columns(received_view_, 0);
}

const VaultFile* VaultWindow::selected_file() const {
    const QTreeWidgetItem* item = files_view_->currentItem();
    if (item == nullptr || !item->isSelected()) {
        return nullptr;
    }
    const int index = item->data(0, kIndexRole).toInt();
    return index >= 0 && index < files_.size() ? &files_[index] : nullptr;
}

QString VaultWindow::locate(const QString& file_id, const QString& name) {
    const QString path = QFileDialog::getOpenFileName(this, QStringLiteral("找到「%1」的加密文件").arg(name), {},
                                                      kEncryptedFilter);
    if (path.isEmpty()) {
        return {};
    }
    const auto header = crypto::read_stpenc_header(fs_path(path));
    if (!header) {
        QMessageBox::warning(this, QStringLiteral("打不开"), QString::fromStdString(header.error()));
        return {};
    }
    if (QString::fromStdString(header->file_id) != file_id) {
        QMessageBox::warning(this, QStringLiteral("不是这个文件"),
                             QStringLiteral("选的加密文件不是「%1」，是另一个加密文件。").arg(name));
        return {};
    }
    vault_.remember_path(file_id, path);
    return path;
}

void VaultWindow::open_selected_file() {
    const VaultFile* file = selected_file();
    if (file == nullptr || file->revoked) {
        return;
    }
    QString path = file->local_path;
    if (path.isEmpty() || !QFileInfo::exists(path)) {
        QMessageBox::information(this, QStringLiteral("找一下文件"),
                                 QStringLiteral("这台电脑上没找到「%1」的加密文件（可能被挪走了，或者是在别的电脑上加密的）。\n"
                                                "接下来请自己选一下它在哪里。")
                                     .arg(file->name));
        path = locate(file->id, file->name);
    }
    if (!path.isEmpty()) {
        emit open_requested(path);
    }
}

void VaultWindow::share_selected() {
    const VaultFile* file = selected_file();
    if (file == nullptr || file->revoked) {
        return;
    }
    if (!ensure_vault_ready(vault_, this, true, QStringLiteral("分享要用到你的密钥。"))) {
        return;
    }
    ShareDialog dialog(vault_, file->id, file->name, this);
    dialog.exec();
    reload();
}

void VaultWindow::revoke_selected() {
    const VaultFile* file = selected_file();
    if (file == nullptr || file->revoked) {
        return;
    }
    const QString id = file->id;
    QMessageBox box(QMessageBox::Warning, QStringLiteral("作废文件"),
                    QStringLiteral("作废以后，「%1」谁都打不开了 —— 包括你自己，所有分享链接也同时失效。\n\n"
                                   "这一步不能撤销。加密文件本身不会被删除，只是再也打不开，可以自己删掉。")
                        .arg(file->name),
                    QMessageBox::NoButton, this);
    QAbstractButton* yes = box.addButton(QStringLiteral("作废"), QMessageBox::DestructiveRole);
    QPushButton* cancel = box.addButton(QStringLiteral("取消"), QMessageBox::RejectRole);
    box.setDefaultButton(cancel);
    box.exec();
    if (box.clickedButton() != yes) {
        return;
    }
    vault_.revoke_file(id, this, [this](const QString& error) {
        show_error(error_, error);
        reload();
    });
}

void VaultWindow::open_received() {
    const QTreeWidgetItem* item = received_view_->currentItem();
    QString expected_id;
    if (item != nullptr && item->isSelected()) {
        const int index = item->data(0, kIndexRole).toInt();
        if (index >= 0 && index < received_.size()) {
            expected_id = received_[index].file_id;
        }
    }
    const QString path = QFileDialog::getOpenFileName(this, QStringLiteral("选择对方发给你的加密文件"), {}, kEncryptedFilter);
    if (path.isEmpty()) {
        return;
    }
    if (!expected_id.isEmpty()) {
        const auto header = crypto::read_stpenc_header(fs_path(path));
        if (header && QString::fromStdString(header->file_id) != expected_id) {
            QMessageBox::information(this, QStringLiteral("不是这个分享的文件"),
                                     QStringLiteral("选的加密文件和选中的那条分享不是同一个文件，仍然试着打开它。"));
        }
    }
    emit open_requested(path);
}

}  // namespace mp::ui
