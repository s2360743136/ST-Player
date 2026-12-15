#include "history_window.h"

#include <QApplication>
#include <QClipboard>
#include <QDir>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QPainter>
#include <QPixmap>
#include <QPushButton>
#include <QVBoxLayout>

#include <algorithm>
#include <utility>

#include "app_settings.h"
#include "icons.h"
#include "image_io.h"

namespace mp::ui {

namespace {

constexpr int kThumbWidth = 180;   // 网格里每张缩略图的大小（逻辑像素）
constexpr int kThumbHeight = 120;
constexpr int kCellWidth = 204;    // 格子比缩略图大一圈，留出下面两行字的位置
constexpr int kCellHeight = 172;

}  // namespace

HistoryWindow::HistoryWindow(HistoryStore& store, QString save_folder, QWidget* parent)
    : QWidget(parent, Qt::Window), store_(store), save_folder_(std::move(save_folder)) {
    setAttribute(Qt::WA_DeleteOnClose);
    setWindowTitle(QStringLiteral("截图历史"));
    resize(900, 600);

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(12, 12, 12, 10);
    layout->setSpacing(8);

    list_ = new QListWidget(this);
    list_->setViewMode(QListView::IconMode);
    list_->setIconSize(QSize(kThumbWidth, kThumbHeight));
    list_->setGridSize(QSize(kCellWidth, kCellHeight));
    list_->setResizeMode(QListView::Adjust);
    list_->setMovement(QListView::Static);
    list_->setSelectionMode(QAbstractItemView::ExtendedSelection);
    list_->setWordWrap(true);
    list_->setContextMenuPolicy(Qt::CustomContextMenu);
    layout->addWidget(list_, 1);

    auto* bottom = new QHBoxLayout();
    summary_ = new QLabel(this);
    summary_->setProperty("secondary", true);
    bottom->addWidget(summary_, 1);
    auto* open_folder = new QPushButton(QStringLiteral("打开文件夹"), this);
    bottom->addWidget(open_folder);
    layout->addLayout(bottom);

    connect(list_, &QListWidget::itemActivated, this, [this] {
        if (const std::optional<HistoryEntry> entry = current()) {
            emit edit_requested(*entry);
        }
    });
    connect(list_, &QListWidget::customContextMenuRequested, this, &HistoryWindow::show_menu);
    connect(open_folder, &QPushButton::clicked, this, [] {
        QDir().mkpath(HistoryStore::folder());
        reveal_in_explorer(HistoryStore::folder());
    });
    connect(&store_, &HistoryStore::changed, this, &HistoryWindow::reload);
    reload();
}

void HistoryWindow::reload() {
    const QString selected = current() ? current()->id : QString();
    entries_ = store_.entries();
    list_->clear();
    for (std::size_t i = 0; i < entries_.size(); ++i) {
        const HistoryEntry& entry = entries_[i];
        QPixmap source(entry.thumb_path);
        if (source.isNull()) {
            source = QPixmap(entry.image_path);
        }
        // 缩略图统一画在同样大小的透明底板中间：长截图这种细长的图也和别的格子一样大，下面的文字才对得齐
        QPixmap thumb(kThumbWidth * 2, kThumbHeight * 2);
        thumb.fill(Qt::transparent);
        if (!source.isNull()) {
            const QPixmap scaled =
                source.scaled(thumb.size(), Qt::KeepAspectRatio, Qt::SmoothTransformation);
            QPainter painter(&thumb);
            painter.drawPixmap((thumb.width() - scaled.width()) / 2, (thumb.height() - scaled.height()) / 2, scaled);
        }
        // 第一行时间，第二行尺寸和类型（如"1920 × 1080 · 长截图"）
        const QString text = QStringLiteral("%1\n%2 × %3%4")
                                 .arg(entry.created.toString(QStringLiteral("MM-dd HH:mm:ss")))
                                 .arg(entry.size.width())
                                 .arg(entry.size.height())
                                 .arg(entry.kind == QStringLiteral("截图") ? QString()
                                                                          : QString(QStringLiteral(" · ") + entry.kind));
        auto* item = new QListWidgetItem(QIcon(thumb), text, list_);
        item->setData(Qt::UserRole, static_cast<qulonglong>(i));
        item->setToolTip(QStringLiteral("%1%2\n双击打开编辑")
                             .arg(entry.created.toString(QStringLiteral("yyyy-MM-dd HH:mm:ss")),
                                  entry.editable ? QStringLiteral("（标注还能修改）") : QString()));
        item->setTextAlignment(Qt::AlignHCenter | Qt::AlignTop);
        if (entry.id == selected) {
            list_->setCurrentItem(item);
        }
    }
    const AppSettings settings = AppSettings::load();
    summary_->setText(settings.history_enabled
                          ? QStringLiteral("共 %1 张，最多保留最近 %2 张（在设置里可以改）。删除的记录会放进回收站")
                                .arg(entries_.size())
                                .arg(settings.history_limit)
                          : QStringLiteral("共 %1 张。截图历史已经在设置里关掉了，新的截图不会再记录").arg(entries_.size()));
}

std::optional<HistoryEntry> HistoryWindow::current() const {
    const QListWidgetItem* item = list_->currentItem();
    if (item == nullptr) {
        return std::nullopt;
    }
    const auto index = static_cast<std::size_t>(item->data(Qt::UserRole).toULongLong());
    if (index >= entries_.size()) {
        return std::nullopt;
    }
    return entries_[index];
}

void HistoryWindow::copy_current() {
    if (const std::optional<HistoryEntry> entry = current()) {
        copy_image_to_clipboard(store_.load_image(*entry));
    }
}

void HistoryWindow::remove_selected() {
    const QList<QListWidgetItem*> items = list_->selectedItems();
    if (items.isEmpty()) {
        return;
    }
    std::vector<HistoryEntry> doomed;
    for (const QListWidgetItem* item : items) {
        const auto index = static_cast<std::size_t>(item->data(Qt::UserRole).toULongLong());
        if (index < entries_.size()) {
            doomed.push_back(entries_[index]);
        }
    }
    const QSignalBlocker blocker(&store_);  // 删完一起刷新，别每删一条刷一次
    bool ok = true;
    for (const HistoryEntry& entry : doomed) {
        ok = store_.remove(entry) && ok;
    }
    reload();
    if (!ok) {
        QMessageBox::warning(this, QStringLiteral("删除失败"), QStringLiteral("有些文件没能移到回收站（可能正被别的程序打开）"));
    }
}

void HistoryWindow::show_menu(const QPoint& pos) {
    QListWidgetItem* item = list_->itemAt(pos);
    if (item == nullptr) {
        return;
    }
    if (!item->isSelected()) {
        list_->setCurrentItem(item);
    }
    const std::optional<HistoryEntry> entry = current();
    if (!entry) {
        return;
    }
    QMenu menu(this);
    menu.addAction(make_icon(Icon::Pen), QStringLiteral("编辑…\tEnter"), this, [this, entry] { emit edit_requested(*entry); });
    menu.addAction(make_icon(Icon::Copy), QStringLiteral("复制\tCtrl+C"), this, &HistoryWindow::copy_current);
    menu.addAction(make_icon(Icon::Pin), QStringLiteral("贴到屏幕上"), this, [this, entry] { emit pin_requested(*entry); });
    menu.addSeparator();
    menu.addAction(make_icon(Icon::Ocr), QStringLiteral("识别文字"), this,
                   [this, entry] { emit ocr_requested(store_.load_image(*entry)); });
    menu.addAction(make_icon(Icon::Translate), QStringLiteral("翻译"), this,
                   [this, entry] { emit translate_requested(store_.load_image(*entry)); });
    menu.addSeparator();
    menu.addAction(make_icon(Icon::Save), QStringLiteral("另存为…"), this, [this, entry] {
        (void)save_image_as(store_.load_image(*entry), this, save_folder_);
    });
    menu.addAction(QStringLiteral("打开所在文件夹"), this, [entry] { reveal_in_explorer(entry->image_path); });
    menu.addSeparator();
    menu.addAction(make_icon(Icon::Close), QStringLiteral("删除（移到回收站）\tDelete"), this,
                   &HistoryWindow::remove_selected);
    menu.exec(list_->viewport()->mapToGlobal(pos));
}

void HistoryWindow::keyPressEvent(QKeyEvent* event) {
    if (event->matches(QKeySequence::Copy)) {
        copy_current();
    } else if (event->key() == Qt::Key_Delete) {
        remove_selected();
    } else if (event->key() == Qt::Key_Escape) {
        close();
    } else {
        QWidget::keyPressEvent(event);
    }
}

}  // namespace mp::ui
