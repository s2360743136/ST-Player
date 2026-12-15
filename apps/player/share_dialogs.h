#pragma once

#include <QDialog>
#include <QString>

#include <optional>

#include "vault.h"

class QComboBox;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QPushButton;
class QTreeWidget;

namespace mp::ui {

// 分享一个自己加密的文件：选有效期、生成链接和提取码；下面列出这个文件以前的分享和领取的人，可以取消
class ShareDialog : public QDialog {
    Q_OBJECT

public:
    ShareDialog(Vault& vault, const QString& file_id, const QString& name, QWidget* parent = nullptr);

private:
    void create_share();
    void reload();
    void copy_selected_link();
    void cancel_selected();

    Vault& vault_;
    QString file_id_;
    QString name_;
    QComboBox* days_ = nullptr;
    QPushButton* create_ = nullptr;
    QWidget* result_box_ = nullptr;
    QPlainTextEdit* result_ = nullptr;
    QTreeWidget* shares_ = nullptr;
    QPushButton* copy_link_ = nullptr;
    QPushButton* cancel_share_ = nullptr;
    QLabel* error_ = nullptr;
};

// 领取别人的分享：粘贴链接（可以连同提取码一起），填提取码，领取。
// 领取成功后可以接着选择对方发来的加密文件打开
class ShareLinkDialog : public QDialog {
    Q_OBJECT

public:
    // intro：为什么弹出来（如打开别人的加密文件时），显示在最上面；为空不显示
    explicit ShareLinkDialog(Vault& vault, QWidget* parent = nullptr, const QString& intro = {});

    // 领取成功的分享；没领取为空
    [[nodiscard]] const std::optional<AcceptedShare>& accepted() const noexcept { return accepted_; }
    // 领取后点了"打开加密文件…"
    [[nodiscard]] bool open_file_requested() const noexcept { return open_file_requested_; }

private:
    void text_changed();
    void accept_share();

    Vault& vault_;
    QPlainTextEdit* text_ = nullptr;
    QLineEdit* code_ = nullptr;
    QPushButton* accept_ = nullptr;
    QPushButton* open_ = nullptr;
    QLabel* result_ = nullptr;
    QLabel* error_ = nullptr;
    std::optional<AcceptedShare> accepted_;
    bool open_file_requested_ = false;
};

}  // namespace mp::ui
