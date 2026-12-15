#include "account_dialogs.h"

#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QDateTime>
#include <QDir>
#include <QFileDialog>
#include <QFontDatabase>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSettings>
#include <QStandardPaths>
#include <QTabWidget>
#include <QVBoxLayout>

#include "vault.h"
#include "vault_client.h"
#include "vault_ui.h"

namespace mp::ui {

namespace {

const QString kLastEmailKey = QStringLiteral("vault/lastEmail");  // 登录框里预先填上上次用的邮箱
constexpr int kResendSeconds = 60;  // 和服务器的限制一致：同一个邮箱 60 秒只发一封
constexpr int kMinPassword = 8;     // 和服务器一致
constexpr int kDialogWidth = 460;
constexpr int kKeyGroupsFirstLine = 6;  // 密钥 11 组分两行显示：6 + 5

bool looks_like_email(const QString& text) {
    static const QRegularExpression pattern(QStringLiteral(R"(^[^@\s]+@[^@\s]+\.[^@\s]+$)"));
    return pattern.match(text.trimmed()).hasMatch();
}

QLineEdit* make_password(QWidget* parent, const QString& placeholder) {
    auto* edit = new QLineEdit(parent);
    edit->setEchoMode(QLineEdit::Password);
    edit->setPlaceholderText(placeholder);
    return edit;
}

// 等宽字体：密钥里 0 和 O、1 和 I 一眼能分清（虽然输入时混了也认）
QFont key_font(int point_size) {
    QFont font = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    font.setPointSize(point_size);
    return font;
}

QHBoxLayout* right_aligned(std::initializer_list<QWidget*> widgets) {
    auto* row = new QHBoxLayout;
    row->addStretch(1);
    for (QWidget* widget : widgets) {
        row->addWidget(widget);
    }
    return row;
}

}  // namespace

// ============================================================================
// 登录 / 注册 / 找回密码
// ============================================================================

LoginDialog::LoginDialog(Vault& vault, QWidget* parent, Page page, const QString& reason)
    : QDialog(parent), vault_(vault) {
    setWindowTitle(QStringLiteral("登录 ST-Player 账号"));
    setMinimumWidth(kDialogWidth);
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(20, 18, 20, 16);
    layout->setSpacing(10);
    if (!reason.isEmpty()) {
        auto* label = new QLabel(reason, this);
        label->setWordWrap(true);
        layout->addWidget(label);
    }

    tabs_ = new QTabWidget(this);
    tabs_->addTab(build_login(), QStringLiteral("登录"));
    tabs_->addTab(build_code_page(register_, false), QStringLiteral("注册"));
    tabs_->addTab(build_code_page(reset_, true), QStringLiteral("找回密码"));
    tabs_->setCurrentIndex(static_cast<int>(page));
    layout->addWidget(tabs_);
    layout->addWidget(make_hint(QStringLiteral("账号用来管理加密文件的钥匙和分享。文件本身不会上传，服务器也解不开你的文件。"),
                                this));

    auto* cancel = new QPushButton(QStringLiteral("取消"), this);
    connect(cancel, &QPushButton::clicked, this, &QDialog::reject);
    layout->addLayout(right_aligned({cancel}));

    // 几页的邮箱互相带过去：在登录页填了邮箱再点"忘记密码"，不用重新输入
    const QString last = QSettings().value(kLastEmailKey).toString();
    for (QLineEdit* email : {login_email_, register_.email, reset_.email}) {
        email->setText(last);
    }
    connect(tabs_, &QTabWidget::currentChanged, this, [this](int index) {
        QLineEdit* emails[] = {login_email_, register_.email, reset_.email};
        QString known;
        for (QLineEdit* email : emails) {
            known = known.isEmpty() ? email->text().trimmed() : known;
        }
        if (emails[index]->text().trimmed().isEmpty()) {
            emails[index]->setText(known);
        }
    });
    (last.isEmpty() ? login_email_ : login_password_)->setFocus();
}

QWidget* LoginDialog::build_login() {
    auto* page = new QWidget(this);
    auto* form = new QFormLayout(page);
    form->setContentsMargins(16, 16, 16, 12);
    form->setSpacing(10);
    login_email_ = new QLineEdit(page);
    login_email_->setPlaceholderText(QStringLiteral("you@example.com"));
    login_password_ = make_password(page, QStringLiteral("密码"));
    form->addRow(QStringLiteral("邮箱"), login_email_);
    form->addRow(QStringLiteral("密码"), login_password_);
    login_error_ = make_error(page);
    form->addRow(login_error_);

    auto* forgot = new QPushButton(QStringLiteral("忘记密码？"), page);
    forgot->setProperty("flat", true);
    connect(forgot, &QPushButton::clicked, this, [this] { tabs_->setCurrentIndex(static_cast<int>(Page::Reset)); });
    login_button_ = make_primary(QStringLiteral("登录"), page);
    login_button_->setDefault(true);
    auto* row = new QHBoxLayout;
    row->addWidget(forgot);
    row->addStretch(1);
    row->addWidget(login_button_);
    form->addRow(row);

    connect(login_button_, &QPushButton::clicked, this, &LoginDialog::sign_in);
    connect(login_email_, &QLineEdit::returnPressed, login_password_, qOverload<>(&QWidget::setFocus));
    connect(login_password_, &QLineEdit::returnPressed, this, &LoginDialog::sign_in);
    return page;
}

QWidget* LoginDialog::build_code_page(CodeForm& form, bool reset) {
    auto* page = new QWidget(this);
    auto* layout = new QFormLayout(page);
    layout->setContentsMargins(16, 16, 16, 12);
    layout->setSpacing(10);

    form.email = new QLineEdit(page);
    form.email->setPlaceholderText(QStringLiteral("you@example.com"));
    form.send = new QPushButton(QStringLiteral("发送验证码"), page);
    auto* email_row = new QHBoxLayout;
    email_row->addWidget(form.email, 1);
    email_row->addWidget(form.send);
    layout->addRow(QStringLiteral("邮箱"), email_row);
    form.code = new QLineEdit(page);
    form.code->setPlaceholderText(QStringLiteral("邮件里的 6 位数字"));
    form.code->setMaxLength(6);
    layout->addRow(QStringLiteral("验证码"), form.code);
    form.password = make_password(page, QStringLiteral("至少 %1 位").arg(kMinPassword));
    form.confirm = make_password(page, QStringLiteral("再输一遍"));
    layout->addRow(reset ? QStringLiteral("新密码") : QStringLiteral("密码"), form.password);
    layout->addRow(QStringLiteral("确认密码"), form.confirm);
    form.info = make_hint({}, page);
    form.info->hide();
    layout->addRow(form.info);
    form.error = make_error(page);
    layout->addRow(form.error);
    form.submit = make_primary(reset ? QStringLiteral("重设密码并登录") : QStringLiteral("注册并登录"), page);
    layout->addRow(right_aligned({form.submit}));

    form.countdown.setInterval(1000);
    connect(&form.countdown, &QTimer::timeout, this, [&form] {
        if (--form.seconds_left <= 0) {
            form.countdown.stop();
            form.send->setEnabled(true);
            form.send->setText(QStringLiteral("重新发送"));
        } else {
            form.send->setText(QStringLiteral("重新发送（%1）").arg(form.seconds_left));
        }
    });
    connect(form.send, &QPushButton::clicked, this, [this, &form, reset] { send_code(form, reset); });
    connect(form.submit, &QPushButton::clicked, this, [this, &form, reset] { submit_code_form(form, reset); });
    connect(form.confirm, &QLineEdit::returnPressed, this, [this, &form, reset] { submit_code_form(form, reset); });
    return page;
}

void LoginDialog::send_code(CodeForm& form, bool reset) {
    const QString email = form.email->text().trimmed();
    if (!looks_like_email(email)) {
        show_error(form.error, QStringLiteral("请输入正确的邮箱"));
        return;
    }
    show_error(form.error, {});
    form.send->setEnabled(false);
    form.send->setText(QStringLiteral("正在发送…"));
    vault_.send_code(email, reset, this, [&form, email](const QString& error) {
        if (!error.isEmpty()) {
            form.send->setEnabled(true);
            form.send->setText(QStringLiteral("发送验证码"));
            show_error(form.error, error);
            return;
        }
        form.info->setText(
            QStringLiteral("验证码已发到 %1，10 分钟内有效。几分钟还没收到的话，看看垃圾邮件文件夹。").arg(email));
        form.info->show();
        form.seconds_left = kResendSeconds;
        form.send->setText(QStringLiteral("重新发送（%1）").arg(form.seconds_left));
        form.countdown.start();
        form.code->setFocus();
    });
}

void LoginDialog::submit_code_form(CodeForm& form, bool reset) {
    const QString email = form.email->text().trimmed();
    const QString code = form.code->text().trimmed();
    const QString password = form.password->text();
    QString problem;
    if (!looks_like_email(email)) {
        problem = QStringLiteral("请输入正确的邮箱");
    } else if (code.size() != 6) {
        problem = QStringLiteral("请输入邮件里的 6 位验证码（先点「发送验证码」）");
    } else if (password.size() < kMinPassword) {
        problem = QStringLiteral("密码至少 %1 位").arg(kMinPassword);
    } else if (password != form.confirm->text()) {
        problem = QStringLiteral("两次输入的密码不一样");
    }
    if (!problem.isEmpty()) {
        show_error(form.error, problem);
        return;
    }
    show_error(form.error, {});
    set_busy(true);
    auto done = [this, &form](const QString& error) {
        set_busy(false);
        if (!error.isEmpty()) {
            show_error(form.error, error);
            return;
        }
        finish();
    };
    if (reset) {
        vault_.reset_password(email, code, password, this, done);
    } else {
        vault_.sign_up(email, code, password, this, done);
    }
}

void LoginDialog::sign_in() {
    const QString email = login_email_->text().trimmed();
    if (!looks_like_email(email)) {
        show_error(login_error_, QStringLiteral("请输入正确的邮箱"));
        return;
    }
    if (login_password_->text().isEmpty()) {
        show_error(login_error_, QStringLiteral("请输入密码"));
        return;
    }
    show_error(login_error_, {});
    set_busy(true);
    vault_.sign_in(email, login_password_->text(), this, [this](const QString& error) {
        set_busy(false);
        if (!error.isEmpty()) {
            show_error(login_error_, error);
            login_password_->selectAll();
            login_password_->setFocus();
            return;
        }
        finish();
    });
}

void LoginDialog::set_busy(bool busy) {
    tabs_->setEnabled(!busy);
    // 光标只设在本对话框上：等服务器回应时用户关掉了对话框，也不会留下一个转圈的光标
    if (busy) {
        setCursor(Qt::BusyCursor);
    } else {
        unsetCursor();
    }
}

void LoginDialog::finish() {
    QSettings().setValue(kLastEmailKey, vault_.email());
    accept();
}

// ============================================================================
// 账号
// ============================================================================

AccountDialog::AccountDialog(Vault& vault, QWidget* parent) : QDialog(parent), vault_(vault) {
    setWindowTitle(QStringLiteral("ST-Player 账号"));
    setMinimumWidth(kDialogWidth);
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(20, 18, 20, 16);
    layout->setSpacing(12);

    auto* form = new QFormLayout;
    form->setSpacing(10);
    email_ = new QLabel(this);
    email_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    key_status_ = new QLabel(this);
    key_status_->setWordWrap(true);
    form->addRow(QStringLiteral("账号"), email_);
    form->addRow(QStringLiteral("密钥"), key_status_);
    // 服务器地址对用户没用，不显示；只有开发时用环境变量 ST_PLAYER_SERVER 连着测试服务的才显示，免得弄混连的是哪台
    if (!qEnvironmentVariableIsEmpty("ST_PLAYER_SERVER")) {
        auto* server = new QLabel(vault_server_url().toString(), this);
        server->setProperty("secondary", true);
        server->setTextInteractionFlags(Qt::TextSelectableByMouse);
        form->addRow(QStringLiteral("服务器"), server);
    }
    layout->addLayout(form);

    key_button_ = make_primary(QString(), this);
    connect(key_button_, &QPushButton::clicked, this, [this] {
        KeyDialog dialog(vault_, vault_.account_has_key() ? KeyDialog::Mode::Enter : KeyDialog::Mode::Generate, this);
        dialog.exec();
        update_status();
    });
    layout->addLayout(right_aligned({key_button_}));
    layout->addWidget(make_hint(QStringLiteral("密钥只在你自己的电脑上，服务器上没有；服务器只管「谁、什么时候能打开」。"
                                               "所以光凭服务器解不开你的文件，密钥丢了谁也帮不了你。"),
                                this));
    error_ = make_error(this);
    layout->addWidget(error_);

    auto* sign_out = new QPushButton(QStringLiteral("退出登录…"), this);
    connect(sign_out, &QPushButton::clicked, this, &AccountDialog::sign_out);
    auto* close = new QPushButton(QStringLiteral("关闭"), this);
    connect(close, &QPushButton::clicked, this, &QDialog::accept);
    auto* row = new QHBoxLayout;
    row->addWidget(sign_out);
    row->addStretch(1);
    row->addWidget(close);
    layout->addLayout(row);

    connect(&vault_, &Vault::account_changed, this, &AccountDialog::update_status);
    update_status();
    // 联网核对一下：密钥可能刚在别的电脑上设置过，登录也可能已经失效
    vault_.refresh(this, [this](const QString& error) {
        if (!error.isEmpty() && vault_.logged_in()) {
            show_error(error_, QStringLiteral("没连上服务器：%1").arg(error));
        }
    });
}

void AccountDialog::update_status() {
    if (!vault_.logged_in()) {
        // 退出了，或者服务器说登录已失效：这个窗口没什么可显示的了
        if (isVisible()) {
            accept();
        }
        return;
    }
    email_->setText(vault_.email());
    if (vault_.has_key()) {
        key_status_->setText(QStringLiteral("已保存在这台电脑上：可以加密文件、打开自己加密的文件"));
        key_button_->hide();
    } else if (vault_.account_has_key()) {
        key_status_->setText(QStringLiteral("这个账号生成过密钥，但这台电脑上还没有：输入当时保存的密钥就能用"));
        key_button_->setText(QStringLiteral("输入密钥…"));
        key_button_->show();
    } else {
        key_status_->setText(QStringLiteral("还没有生成：加密文件之前要先生成一把自己的密钥"));
        key_button_->setText(QStringLiteral("生成密钥…"));
        key_button_->show();
    }
}

void AccountDialog::sign_out() {
    QMessageBox box(QMessageBox::Question, QStringLiteral("退出登录"),
                    QStringLiteral("退出以后，打开加密文件、分享文件都要重新登录。"), QMessageBox::NoButton, this);
    auto* forget = new QCheckBox(QStringLiteral("同时删除这台电脑上保存的密钥和领取的分享\n"
                                                "（电脑要给别人用时勾上；以后再登录要重新输入密钥）"));
    box.setCheckBox(forget);
    QAbstractButton* yes = box.addButton(QStringLiteral("退出登录"), QMessageBox::AcceptRole);
    box.addButton(QStringLiteral("取消"), QMessageBox::RejectRole);
    box.exec();
    if (box.clickedButton() == yes) {
        vault_.sign_out(forget->isChecked());  // 会触发 account_changed，窗口随之关闭
    }
}

// ============================================================================
// 密钥
// ============================================================================

KeyDialog::KeyDialog(Vault& vault, Mode mode, QWidget* parent) : QDialog(parent), vault_(vault) {
    setMinimumWidth(kDialogWidth + 60);
    if (mode == Mode::Generate) {
        build_generate();
    } else {
        build_enter();
    }
}

void KeyDialog::build_generate() {
    setWindowTitle(QStringLiteral("生成你的密钥"));
    key_text_ = vault_.generate_key();
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(22, 20, 22, 16);
    layout->setSpacing(12);

    auto* intro = new QLabel(QStringLiteral("这把密钥用来加密你的文件，只保存在你的电脑上，服务器上没有。<br>"
                                            "下面这串字符<b>只显示这一次</b>：请马上抄在纸上，或者存到安全的地方（比如密码管理器）。"),
                             this);
    intro->setTextFormat(Qt::RichText);
    intro->setWordWrap(true);
    layout->addWidget(intro);

    // 11 组分两行显示，抄的时候不容易串行
    const QStringList groups = key_text_.split(QLatin1Char('-'));
    auto* key = new QLabel(groups.mid(0, kKeyGroupsFirstLine).join(QLatin1Char('-')) + QStringLiteral("-\n") +
                               groups.mid(kKeyGroupsFirstLine).join(QLatin1Char('-')),
                           this);
    key->setFont(key_font(15));
    key->setAlignment(Qt::AlignCenter);
    key->setTextInteractionFlags(Qt::TextSelectableByMouse);
    key->setStyleSheet(QStringLiteral(
        "QLabel { background: #111114; border: 1px solid #3f3f46; border-radius: 8px; padding: 14px 18px; color: white; }"));
    layout->addWidget(key);

    auto* copy = new QPushButton(QStringLiteral("复制"), this);
    copy->setToolTip(QStringLiteral("复制到剪贴板。关掉这个窗口时会清空剪贴板，但 Windows 的剪贴板历史（Win+V）里可能还留着"));
    connect(copy, &QPushButton::clicked, this, [this, copy] {
        QApplication::clipboard()->setText(key_text_);
        copy->setText(QStringLiteral("已复制"));
    });
    auto* save = new QPushButton(QStringLiteral("保存为文本文件…"), this);
    connect(save, &QPushButton::clicked, this, &KeyDialog::save_to_file);
    auto* tools = new QHBoxLayout;
    tools->addStretch(1);
    tools->addWidget(copy);
    tools->addWidget(save);
    tools->addStretch(1);
    layout->addLayout(tools);

    auto* warning = new QLabel(QStringLiteral("换电脑、重装系统以后，要输入它才能打开以前加密的文件。"
                                              "丢了就再也打不开，谁都帮不了你（包括 ST-Player 的服务器）。"),
                               this);
    warning->setProperty("error", true);
    warning->setWordWrap(true);
    layout->addWidget(warning);

    saved_ = new QCheckBox(QStringLiteral("我已经把密钥保存好了"), this);
    layout->addWidget(saved_);
    error_ = make_error(this);
    layout->addWidget(error_);

    auto* cancel = new QPushButton(QStringLiteral("取消"), this);
    connect(cancel, &QPushButton::clicked, this, &QDialog::reject);
    ok_ = make_primary(QStringLiteral("完成"), this);
    ok_->setEnabled(false);
    connect(saved_, &QCheckBox::toggled, ok_, &QWidget::setEnabled);
    connect(ok_, &QPushButton::clicked, this, &KeyDialog::confirm_generated);
    layout->addLayout(right_aligned({cancel, ok_}));

    // 关掉窗口时，剪贴板里还是这把密钥就清掉：别让它一直躺在剪贴板里被别的程序读到；
    // 自己存的那份文字也在原地覆盖掉（QString 没有清零的办法，用 fill 覆盖）
    connect(this, &QDialog::finished, this, [this] {
        QClipboard* clipboard = QApplication::clipboard();
        if (clipboard->text() == key_text_) {
            clipboard->clear();
        }
        key_text_.fill(QLatin1Char('0'));
        key_text_.clear();
    });
}

void KeyDialog::build_enter() {
    setWindowTitle(QStringLiteral("输入你的密钥"));
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(22, 20, 22, 16);
    layout->setSpacing(12);
    auto* intro = new QLabel(QStringLiteral("这个账号已经生成过密钥（可能是在别的电脑上）。输入当时保存的那串字符：\n"
                                            "55 个字母和数字，横线、空格加不加都行，不分大小写。"),
                             this);
    intro->setWordWrap(true);
    layout->addWidget(intro);
    input_ = new QLineEdit(this);
    input_->setFont(key_font(12));
    input_->setPlaceholderText(QStringLiteral("XXXXX-XXXXX-XXXXX-…"));
    layout->addWidget(input_);
    error_ = make_error(this);
    layout->addWidget(error_);
    layout->addWidget(make_hint(QStringLiteral("找不到密钥的话，用它加密过的文件就再也打不开了。"), this));

    auto* cancel = new QPushButton(QStringLiteral("取消"), this);
    connect(cancel, &QPushButton::clicked, this, &QDialog::reject);
    ok_ = make_primary(QStringLiteral("确定"), this);
    ok_->setDefault(true);
    connect(ok_, &QPushButton::clicked, this, &KeyDialog::confirm_entered);
    connect(input_, &QLineEdit::returnPressed, this, &KeyDialog::confirm_entered);
    layout->addLayout(right_aligned({cancel, ok_}));
    input_->setFocus();
}

void KeyDialog::save_to_file() {
    const QString folder = QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation);
    const QString path = QFileDialog::getSaveFileName(this, QStringLiteral("保存密钥"),
                                                      QDir(folder).filePath(QStringLiteral("ST-Player 密钥.txt")),
                                                      QStringLiteral("文本文件 (*.txt)"));
    if (path.isEmpty()) {
        return;
    }
    const QString text = QStringLiteral("ST-Player 密钥\r\n账号：%1\r\n生成时间：%2\r\n\r\n%3\r\n\r\n"
                                        "请妥善保存：丢了就再也打不开用它加密的文件。\r\n"
                                        "不要发给别人：别人拿到它、再登录你的账号，就能打开你的加密文件。\r\n")
                             .arg(vault_.email(), QDateTime::currentDateTime().toString(QStringLiteral("yyyy-MM-dd HH:mm")),
                                  key_text_);
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(text.toUtf8()) < 0 || !file.commit()) {
        show_error(error_, QStringLiteral("保存失败：%1").arg(file.errorString()));
        return;
    }
    show_error(error_, {});
    QMessageBox::information(this, QStringLiteral("已保存"),
                             QStringLiteral("密钥已保存到：\n%1\n\n建议再抄一份在纸上，或者存一份到 U 盘：电脑坏了这个文件也就没了。")
                                 .arg(QDir::toNativeSeparators(path)));
}

void KeyDialog::confirm_generated() {
    ok_->setEnabled(false);
    show_error(error_, {});
    vault_.commit_new_key(this, [this](const QString& error) {
        if (error.isEmpty()) {
            accept();
            return;
        }
        show_error(error_, error);
        ok_->setEnabled(saved_->isChecked());
    });
}

void KeyDialog::confirm_entered() {
    const QString error = vault_.enter_key(input_->text());
    if (error.isEmpty()) {
        accept();
    } else {
        show_error(error_, error);
    }
}

bool ensure_vault_ready(Vault& vault, QWidget* parent, bool need_key, const QString& reason) {
    if (!vault.logged_in()) {
        LoginDialog dialog(vault, parent, LoginDialog::Page::Login, reason);
        if (dialog.exec() != QDialog::Accepted || !vault.logged_in()) {
            return false;
        }
    }
    if (need_key && !vault.has_key()) {
        KeyDialog dialog(vault, vault.account_has_key() ? KeyDialog::Mode::Enter : KeyDialog::Mode::Generate, parent);
        if (dialog.exec() != QDialog::Accepted) {
            return false;
        }
    }
    return !need_key || vault.has_key();
}

}  // namespace mp::ui
