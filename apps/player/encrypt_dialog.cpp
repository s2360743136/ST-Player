#include "encrypt_dialog.h"

#include <QCheckBox>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QListWidget>
#include <QMessageBox>
#include <QProgressBar>
#include <QPushButton>
#include <QScopeGuard>
#include <QVBoxLayout>

#include <algorithm>
#include <filesystem>

#include "account_dialogs.h"
#include "core/media_kind.h"
#include "image_io.h"
#include "vault.h"
#include "vault_ui.h"

namespace mp::ui {

namespace {

// 加密结果放在原文件旁边："旅行.mp4" → "旅行.mp4.stpenc"，重名时加 " (2)"
QString output_for(const QString& input) {
    const QString suffix = QStringLiteral(".") + QString::fromLatin1(kEncryptedExtension.data(),
                                                                    static_cast<qsizetype>(kEncryptedExtension.size()));
    QString candidate = input + suffix;
    for (int i = 2; QFileInfo::exists(candidate) || QFileInfo::exists(candidate + QStringLiteral(".part")); ++i) {
        candidate = QStringLiteral("%1 (%2)%3").arg(input).arg(i).arg(suffix);
    }
    return candidate;
}

std::filesystem::path fs_path(const QString& path) {
#if defined(_WIN32)
    return {path.toStdWString()};
#else
    return {path.toStdString()};
#endif
}

}  // namespace

EncryptDialog::EncryptDialog(Vault& vault, const QStringList& files, QWidget* parent)
    : QDialog(parent), vault_(vault) {
    setWindowTitle(QStringLiteral("加密文件"));
    resize(600, 460);
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(20, 18, 20, 16);
    layout->setSpacing(10);
    layout->addWidget(make_hint(QStringLiteral("加密后的文件（.stpenc）只能用 ST-Player 打开，每次打开都要联网验证。"
                                               "文件在这台电脑上加密，内容不会上传；原文件不会被改动。"),
                                this));

    list_ = new QListWidget(this);
    layout->addWidget(list_, 1);
    recycle_ = new QCheckBox(QStringLiteral("加密完成后把原文件移到回收站"), this);
    recycle_->setToolTip(QStringLiteral("只有加密成功的才会移走；在回收站里还能还原"));
    layout->addWidget(recycle_);
    progress_ = new QProgressBar(this);
    progress_->setRange(0, 1000);
    progress_->setTextVisible(false);
    progress_->hide();
    layout->addWidget(progress_);
    summary_ = new QLabel(this);
    summary_->setWordWrap(true);
    summary_->hide();
    layout->addWidget(summary_);

    add_ = new QPushButton(QStringLiteral("添加文件…"), this);
    connect(add_, &QPushButton::clicked, this, [this] {
        const QStringList chosen = QFileDialog::getOpenFileNames(this, QStringLiteral("选择要加密的文件"));
        add_files(chosen);
    });
    reveal_ = new QPushButton(QStringLiteral("在文件夹中显示"), this);
    reveal_->hide();
    connect(reveal_, &QPushButton::clicked, this, [this] { reveal_in_explorer(last_output_); });
    start_ = make_primary(QStringLiteral("开始加密"), this);
    connect(start_, &QPushButton::clicked, this, &EncryptDialog::start);
    stop_ = new QPushButton(QStringLiteral("中止"), this);
    stop_->hide();
    connect(stop_, &QPushButton::clicked, this, [this] {
        stop_requested_ = true;
        task_.cancel();
        stop_->setEnabled(false);
    });
    close_ = new QPushButton(QStringLiteral("关闭"), this);
    connect(close_, &QPushButton::clicked, this, &QDialog::reject);
    auto* buttons = new QHBoxLayout;
    buttons->addWidget(add_);
    buttons->addWidget(reveal_);
    buttons->addStretch(1);
    buttons->addWidget(close_);
    buttons->addWidget(stop_);
    buttons->addWidget(start_);
    layout->addLayout(buttons);

    connect(&task_, &FileTask::progress, this, [this](qint64 done, qint64 total) {
        if (current_ < 0) {
            return;
        }
        const int permille = total > 0 ? static_cast<int>(done * 1000 / total) : 1000;
        progress_->setValue(permille);
        set_status(items_[current_], QStringLiteral("加密中 %1%").arg(permille / 10));
    });
    connect(&task_, &FileTask::finished, this, &EncryptDialog::on_task_finished);

    add_files(files);
}

void EncryptDialog::add_files(const QStringList& files) {
    for (const QString& file : files) {
        const QString path = QDir::toNativeSeparators(QFileInfo(file).absoluteFilePath());
        const bool known = std::ranges::any_of(items_, [&path](const Item& item) { return item.input == path; });
        if (path.isEmpty() || known) {
            continue;
        }
        Item item;
        item.input = path;
        item.row = new QListWidgetItem(list_);
        items_ << item;
        if (media_kind_of(path.toStdString()) == MediaKind::Encrypted) {
            items_.last().done = true;
            set_status(items_.last(), QStringLiteral("已经是加密文件，跳过"));
        } else {
            set_status(items_.last(), QStringLiteral("等待加密"));
        }
    }
    start_->setEnabled(std::ranges::any_of(items_, [](const Item& item) { return !item.done; }));
}

void EncryptDialog::set_status(Item& item, const QString& status) {
    item.row->setText(QStringLiteral("%1    —  %2").arg(QFileInfo(item.input).fileName(), status));
    item.row->setToolTip(item.input);
}

void EncryptDialog::set_running(bool running) {
    running_ = running;
    add_->setEnabled(!running);
    start_->setVisible(!running);
    stop_->setVisible(running);
    stop_->setEnabled(running);
    recycle_->setEnabled(!running);
    progress_->setVisible(running);
}

void EncryptDialog::start() {
    if (!ensure_vault_ready(vault_, this, true, QStringLiteral("加密文件要先登录 ST-Player 账号，并生成自己的密钥。"))) {
        return;
    }
    stop_requested_ = false;
    succeeded_ = 0;
    failed_ = 0;
    summary_->hide();
    set_running(true);
    next();
}

void EncryptDialog::next() {
    current_ = -1;
    for (int i = 0; i < items_.size(); ++i) {
        if (!items_[i].done) {
            current_ = i;
            break;
        }
    }
    if (current_ < 0 || stop_requested_) {
        set_running(false);
        current_ = -1;
        QString text = QStringLiteral("加密完成 %1 个").arg(succeeded_);
        if (failed_ > 0) {
            text += QStringLiteral("，失败 %1 个（原因见上面的列表）").arg(failed_);
        }
        if (stop_requested_) {
            text = QStringLiteral("已中止。") + text;
        }
        summary_->setText(text);
        summary_->show();
        reveal_->setVisible(!last_output_.isEmpty());
        start_->setEnabled(std::ranges::any_of(items_, [](const Item& item) { return !item.done; }));
        return;
    }

    Item& item = items_[current_];
    const QFileInfo info(item.input);
    if (!info.isFile()) {
        item.done = true;
        ++failed_;
        set_status(item, QStringLiteral("失败：文件不存在"));
        next();
        return;
    }
    progress_->setValue(0);
    set_status(item, QStringLiteral("正在向服务器登记…"));
    vault_.register_file(info.fileName(), info.size(), this,
                         [this, info](const std::expected<NewVaultFile, QString>& registered) {
                             Item& current = items_[current_];
                             if (!registered) {
                                 current.done = true;
                                 ++failed_;
                                 set_status(current, QStringLiteral("失败：%1").arg(registered.error()));
                                 next();
                                 return;
                             }
                             current.file_id = registered->file_id;
                             if (stop_requested_) {
                                 abandon_current();
                                 set_status(current, QStringLiteral("已中止"));
                                 next();
                                 return;
                             }
                             current.output = output_for(current.input);
                             // 元数据：原文件名、修改时间。打开时按文件名的扩展名决定是看图还是播放
                             const QJsonObject meta{{QStringLiteral("name"), info.fileName()},
                                                    {QStringLiteral("mtime"), info.lastModified().toSecsSinceEpoch()},
                                                    {QStringLiteral("size"), info.size()}};
                             const QByteArray meta_json = QJsonDocument(meta).toJson(QJsonDocument::Compact);
                             crypto::EncryptOptions options;
                             options.file_key = registered->file_key;
                             options.file_id = current.file_id.toStdString();
                             options.owner_wrapped_key = registered->owner_wrapped_key;
                             options.meta.assign(meta_json.begin(), meta_json.end());
                             set_status(current, QStringLiteral("加密中 0%"));
                             task_.start([input = fs_path(current.input), output = fs_path(current.output),
                                          options](const crypto::ProgressCallback& report) mutable {
                                 // 加密完（或者出错、取消）就把这份文件钥匙抹掉：它已经包好存在文件头和服务器上了
                                 const auto guard = qScopeGuard([&options] { crypto::wipe(options.file_key); });
                                 return crypto::encrypt_file(input, output, options, report);
                             });
                         });
}

void EncryptDialog::on_task_finished(bool canceled, const QString& error) {
    if (current_ < 0) {
        return;
    }
    Item& item = items_[current_];
    item.done = true;
    if (canceled || !error.isEmpty()) {
        abandon_current();
        if (canceled) {
            set_status(item, QStringLiteral("已中止"));
        } else {
            ++failed_;
            set_status(item, QStringLiteral("失败：%1").arg(error));
        }
        next();
        return;
    }

    ++succeeded_;
    last_output_ = item.output;
    vault_.remember_path(item.file_id, item.output);
    QString status = QStringLiteral("完成 → %1").arg(QFileInfo(item.output).fileName());
    if (recycle_->isChecked()) {
        const QString problem = move_to_recycle_bin(item.input);
        status += problem.isEmpty() ? QStringLiteral("，原文件已移到回收站")
                                    : QStringLiteral("（原文件没移走：%1）").arg(problem);
    }
    set_status(item, status);
    emit file_encrypted(item.output);
    next();
}

void EncryptDialog::abandon_current() {
    if (current_ < 0 || items_[current_].file_id.isEmpty()) {
        return;
    }
    // 登记了但没加密成：作废这条登记（结果挂在 vault 上，对话框关了也会发出去）
    vault_.revoke_file(items_[current_].file_id, &vault_, [](const QString&) {});
    items_[current_].file_id.clear();
}

void EncryptDialog::reject() {
    if (running_) {
        const auto answer = QMessageBox::question(this, QStringLiteral("正在加密"),
                                                  QStringLiteral("还没加密完，要中止吗？\n已经加密好的文件会保留，正在加密的这个不会留下半个文件。"));
        if (answer != QMessageBox::Yes) {
            return;
        }
        stop_requested_ = true;
        task_.cancel();
        abandon_current();
    }
    QDialog::reject();
}

}  // namespace mp::ui
