#pragma once

#include <QImage>
#include <QWidget>

#include <optional>
#include <vector>

#include "history_store.h"

class QLabel;
class QListWidget;

namespace mp::ui {

// 截图历史窗口：缩略图网格，最新的在前。
// 双击（或回车）打开编辑；右键菜单里有复制、贴到屏幕、识别文字、翻译、另存为、打开所在文件夹、删除。
class HistoryWindow : public QWidget {
    Q_OBJECT

public:
    // save_folder：另存为对话框默认打开的文件夹
    HistoryWindow(HistoryStore& store, QString save_folder, QWidget* parent = nullptr);

    // 重新读取记录（新截了图、删了记录之后）
    void reload();

signals:
    void edit_requested(const mp::ui::HistoryEntry& entry);
    void pin_requested(const mp::ui::HistoryEntry& entry);
    void ocr_requested(const QImage& image);
    void translate_requested(const QImage& image);

protected:
    void keyPressEvent(QKeyEvent* event) override;

private:
    void show_menu(const QPoint& pos);
    void copy_current();
    void remove_selected();
    [[nodiscard]] std::optional<HistoryEntry> current() const;

    HistoryStore& store_;
    QString save_folder_;
    std::vector<HistoryEntry> entries_;
    QListWidget* list_ = nullptr;
    QLabel* summary_ = nullptr;
};

}  // namespace mp::ui
