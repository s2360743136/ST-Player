#pragma once

#include <QDialog>
#include <QString>
#include <QTimer>

class QCheckBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QTabWidget;

namespace mp::ui {

class Vault;

// 登录 / 注册 / 找回密码。注册和找回密码要邮箱验证码（服务器用 Resend 发信）。成功后对话框自己关闭
class LoginDialog : public QDialog {
    Q_OBJECT

public:
    enum class Page { Login, Register, Reset };

    // reason：为什么要登录（如"打开加密文件要先登录"），显示在最上面；为空不显示
    explicit LoginDialog(Vault& vault, QWidget* parent = nullptr, Page page = Page::Login,
                         const QString& reason = {});

private:
    // 注册和找回密码两页长得一样：邮箱 + 发验证码、验证码、密码、确认密码
    struct CodeForm {
        QLineEdit* email = nullptr;
        QPushButton* send = nullptr;
        QLineEdit* code = nullptr;
        QLineEdit* password = nullptr;
        QLineEdit* confirm = nullptr;
        QPushButton* submit = nullptr;
        QLabel* info = nullptr;   // "验证码已发到 …"
        QLabel* error = nullptr;
        QTimer countdown;         // 60 秒内不能重发
        int seconds_left = 0;
    };

    QWidget* build_login();
    QWidget* build_code_page(CodeForm& form, bool reset);
    void send_code(CodeForm& form, bool reset);
    void submit_code_form(CodeForm& form, bool reset);
    void sign_in();
    void set_busy(bool busy);
    void finish();  // 登录成功：记下邮箱，关闭对话框

    Vault& vault_;
    QTabWidget* tabs_ = nullptr;
    QLineEdit* login_email_ = nullptr;
    QLineEdit* login_password_ = nullptr;
    QPushButton* login_button_ = nullptr;
    QLabel* login_error_ = nullptr;
    CodeForm register_;
    CodeForm reset_;
};

// 已登录时的账号窗口：账号、密钥状态，生成 / 输入密钥，退出登录
class AccountDialog : public QDialog {
    Q_OBJECT

public:
    explicit AccountDialog(Vault& vault, QWidget* parent = nullptr);

private:
    void update_status();
    void sign_out();

    Vault& vault_;
    QLabel* email_ = nullptr;
    QLabel* key_status_ = nullptr;
    QPushButton* key_button_ = nullptr;
    QLabel* error_ = nullptr;
};

// 用户密钥：生成新的（只显示这一次），或者输入已有的（换了电脑）
class KeyDialog : public QDialog {
    Q_OBJECT

public:
    enum class Mode { Generate, Enter };

    KeyDialog(Vault& vault, Mode mode, QWidget* parent = nullptr);

private:
    void build_generate();
    void build_enter();
    void save_to_file();
    void confirm_generated();
    void confirm_entered();

    Vault& vault_;
    QString key_text_;  // 生成模式：刚生成的密钥
    QLineEdit* input_ = nullptr;
    QCheckBox* saved_ = nullptr;
    QPushButton* ok_ = nullptr;
    QLabel* error_ = nullptr;
};

// 要用到账号（need_key 时还要密钥）的操作之前调：没登录就弹登录框，没密钥就弹密钥对话框。
// 都就绪了返回 true；用户中途取消返回 false
bool ensure_vault_ready(Vault& vault, QWidget* parent, bool need_key, const QString& reason = {});

}  // namespace mp::ui
