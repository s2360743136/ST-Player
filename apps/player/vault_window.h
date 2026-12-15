#pragma once

#include <QDialog>
#include <QList>
#include <QString>

#include "vault.h"

class QCheckBox;
class QLabel;
class QPushButton;
class QTabWidget;
class QTreeWidget;

namespace mp::ui {

// "我的加密文件"：自己加密过的文件（打开次数、分享、作废）和别人分享给我的。
// 不是模态的，开着它也能接着用播放器
class VaultWindow : public QDialog {
    Q_OBJECT

public:
    explicit VaultWindow(Vault& vault, QWidget* parent = nullptr);

    // 重新从服务器拉列表（加密完新文件后主窗口会调）
    void reload();

signals:
    void open_requested(const QString& path);  // 要在播放器里打开这个加密文件
    void encrypt_requested();                  // 点了"加密文件…"
    void share_link_requested();               // 点了"打开分享链接…"

protected:
    void showEvent(QShowEvent* event) override;

private:
    void update_account();
    void fill_files();
    void fill_received();
    void open_selected_file();
    void share_selected();
    void revoke_selected();
    void open_received();
    [[nodiscard]] const VaultFile* selected_file() const;
    // 在这台电脑上找不到加密文件时让用户自己选，并核对选的是不是同一个文件
    QString locate(const QString& file_id, const QString& name);

    Vault& vault_;
    QLabel* account_ = nullptr;
    QPushButton* account_button_ = nullptr;
    QTabWidget* tabs_ = nullptr;
    QTreeWidget* files_view_ = nullptr;
    QTreeWidget* received_view_ = nullptr;
    QCheckBox* show_revoked_ = nullptr;
    QPushButton* open_ = nullptr;
    QPushButton* share_ = nullptr;
    QPushButton* revoke_ = nullptr;
    QLabel* error_ = nullptr;
    QList<VaultFile> files_;
    QList<ReceivedShare> received_;
};

}  // namespace mp::ui
