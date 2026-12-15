#pragma once

#include <QDialog>
#include <QList>
#include <QString>
#include <QStringList>

#include "vault_task.h"

class QCheckBox;
class QLabel;
class QListWidget;
class QListWidgetItem;
class QProgressBar;
class QPushButton;

namespace mp::ui {

class Vault;

// 加密文件：一次可以加密好几个，一个接一个做。每个文件先在服务器上登记（拿文件编号、包好钥匙），
// 再在后台线程里加密成旁边的 "原文件名.stpenc"。原文件默认不动，可以选加密完移到回收站
class EncryptDialog : public QDialog {
    Q_OBJECT

public:
    EncryptDialog(Vault& vault, const QStringList& files, QWidget* parent = nullptr);

signals:
    void file_encrypted(const QString& output);

protected:
    // 正在加密时关窗口：先问一声，确认了才中止
    void reject() override;

private:
    struct Item {
        QString input;
        QString output;
        QString file_id;  // 服务器上登记的编号；加密失败、取消时用它把登记作废
        QListWidgetItem* row = nullptr;
        bool done = false;
    };

    void add_files(const QStringList& files);
    void start();
    void next();
    void on_task_finished(bool canceled, const QString& error);
    void set_status(Item& item, const QString& status);
    void set_running(bool running);
    void abandon_current();  // 中止时：把服务器上已登记、但没加密完的那个文件作废

    Vault& vault_;
    QList<Item> items_;
    int current_ = -1;
    FileTask task_;
    QListWidget* list_ = nullptr;
    QCheckBox* recycle_ = nullptr;
    QProgressBar* progress_ = nullptr;
    QLabel* summary_ = nullptr;
    QPushButton* add_ = nullptr;
    QPushButton* start_ = nullptr;
    QPushButton* stop_ = nullptr;
    QPushButton* reveal_ = nullptr;
    QPushButton* close_ = nullptr;
    bool running_ = false;
    bool stop_requested_ = false;
    int succeeded_ = 0;
    int failed_ = 0;
    QString last_output_;
};

}  // namespace mp::ui
