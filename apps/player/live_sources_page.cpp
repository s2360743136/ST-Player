#include "live_sources_page.h"

#include <QDialog>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QStyle>
#include <QTreeWidget>
#include <QUrl>
#include <QVBoxLayout>

#include <algorithm>
#include <optional>

#include "vault_ui.h"

namespace mp::ui {

namespace {

// 添加 / 修改一个直播源的小对话框。取消返回空
std::optional<LiveSource> edit_dialog(QWidget* parent, const QString& title, LiveSource source) {
    QDialog dialog(parent);
    dialog.setWindowTitle(title);
    dialog.setMinimumWidth(520);
    auto* layout = new QVBoxLayout(&dialog);
    layout->setContentsMargins(20, 18, 20, 16);
    layout->setSpacing(10);
    auto* form = new QFormLayout;
    auto* name = new QLineEdit(source.name, &dialog);
    name->setPlaceholderText(QStringLiteral("如：央视卫视"));
    auto* url = new QLineEdit(source.url, &dialog);
    url->setPlaceholderText(QStringLiteral("https://…/iptv.m3u"));
    form->addRow(QStringLiteral("名称"), name);
    form->addRow(QStringLiteral("列表地址"), url);
    layout->addLayout(form);
    layout->addWidget(make_hint(QStringLiteral("直播列表的地址：m3u（#EXTM3U 开头，IPTV 播放器通用的那种），"
                                               "或者 TVBox 用的 txt（「分组,#genre#」「频道名,地址」一行一个）。"),
                                &dialog));
    QLabel* error = make_error(&dialog);
    layout->addWidget(error);
    auto* cancel = new QPushButton(QStringLiteral("取消"), &dialog);
    auto* ok = make_primary(QStringLiteral("确定"), &dialog);
    ok->setDefault(true);
    auto* buttons = new QHBoxLayout;
    buttons->addStretch(1);
    buttons->addWidget(cancel);
    buttons->addWidget(ok);
    layout->addLayout(buttons);
    QObject::connect(cancel, &QPushButton::clicked, &dialog, &QDialog::reject);
    QObject::connect(ok, &QPushButton::clicked, &dialog, [&] {
        const QUrl parsed(url->text().trimmed());
        if (!parsed.isValid() || parsed.host().isEmpty() ||
            (parsed.scheme() != QLatin1String("http") && parsed.scheme() != QLatin1String("https"))) {
            show_error(error, QStringLiteral("列表地址要以 http:// 或 https:// 开头"));
            url->setFocus();
            return;
        }
        dialog.accept();
    });
    if (dialog.exec() != QDialog::Accepted) {
        return std::nullopt;
    }
    source.url = url->text().trimmed();
    source.name = name->text().trimmed();
    if (source.name.isEmpty()) {
        source.name = QUrl(source.url).host();
    }
    if (source.id.isEmpty()) {
        source.id = new_source_id();
    }
    return source;
}

}  // namespace

LiveSourcesPage::LiveSourcesPage(QWidget* parent) : QWidget(parent), sources_(load_live_sources()) {
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(16, 16, 16, 12);
    layout->setSpacing(10);
    layout->addWidget(make_hint(QStringLiteral("填直播列表的地址（m3u 或 txt），影视窗口切到「直播」就能按分组看频道、点了直接放。"
                                               "ST-Player 不带任何直播源，只添加你有权观看的内容。"),
                                this));
    list_ = new QTreeWidget(this);
    list_->setHeaderLabels({QStringLiteral("名称（勾上才显示）"), QStringLiteral("状态"), QStringLiteral("列表地址")});
    list_->setRootIsDecorated(false);
    list_->header()->setStretchLastSection(true);
    layout->addWidget(list_, 1);

    auto* add = new QPushButton(QStringLiteral("添加…"), this);
    auto* tvbox = new QPushButton(QStringLiteral("从 TVBox 导入…"), this);
    tvbox->setToolTip(QStringLiteral("填 TVBox 配置地址：直播列表加到这里，苹果CMS 站点加到「视频源」"));
    edit_ = new QPushButton(QStringLiteral("修改…"), this);
    remove_ = new QPushButton(QStringLiteral("删除"), this);
    test_ = new QPushButton(QStringLiteral("测试"), this);
    auto* buttons = new QHBoxLayout;
    buttons->addWidget(add);
    buttons->addWidget(tvbox);
    buttons->addWidget(edit_);
    buttons->addWidget(remove_);
    buttons->addStretch(1);
    buttons->addWidget(test_);
    layout->addLayout(buttons);
    result_ = new QLabel(this);
    result_->setWordWrap(true);
    result_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    layout->addWidget(result_);

    connect(add, &QPushButton::clicked, this, &LiveSourcesPage::add_source);
    connect(tvbox, &QPushButton::clicked, this, &LiveSourcesPage::tvbox_import_requested);
    connect(edit_, &QPushButton::clicked, this, &LiveSourcesPage::edit_source);
    connect(remove_, &QPushButton::clicked, this, &LiveSourcesPage::remove_source);
    connect(test_, &QPushButton::clicked, this, [this] {
        if (const int index = current_index(); index >= 0) {
            test_one(sources_[index].id);
        }
    });
    connect(list_, &QTreeWidget::itemDoubleClicked, this, &LiveSourcesPage::edit_source);
    connect(list_, &QTreeWidget::itemChanged, this, [this](QTreeWidgetItem* item, int column) {
        const int index = list_->indexOfTopLevelItem(item);
        if (column == 0 && index >= 0 && index < sources_.size()) {
            sources_[index].enabled = item->checkState(0) == Qt::Checked;
        }
    });
    connect(list_, &QTreeWidget::currentItemChanged, this, [this] {
        const bool selected = current_index() >= 0;
        edit_->setEnabled(selected);
        remove_->setEnabled(selected);
        test_->setEnabled(selected);
    });
    rebuild();
}

void LiveSourcesPage::rebuild() {
    const int keep = current_index();
    const QSignalBlocker blocker(list_);  // 重建时的勾选变化不算用户操作
    list_->clear();
    for (const LiveSource& source : sources_) {
        auto* item = new QTreeWidgetItem(list_, {source.name, status_.value(source.id), source.url});
        item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
        item->setCheckState(0, source.enabled ? Qt::Checked : Qt::Unchecked);
        item->setToolTip(2, source.url);
    }
    list_->resizeColumnToContents(0);
    list_->resizeColumnToContents(1);
    if (!sources_.isEmpty()) {
        list_->setCurrentItem(list_->topLevelItem(std::clamp(keep, 0, static_cast<int>(sources_.size()) - 1)));
    }
    const bool selected = current_index() >= 0;
    edit_->setEnabled(selected);
    remove_->setEnabled(selected);
    test_->setEnabled(selected);
}

int LiveSourcesPage::current_index() const {
    QTreeWidgetItem* item = list_->currentItem();
    return item == nullptr ? -1 : list_->indexOfTopLevelItem(item);
}

void LiveSourcesPage::add_source() {
    if (const auto source = edit_dialog(this, QStringLiteral("添加直播源"), LiveSource{})) {
        sources_ << *source;
        rebuild();
        list_->setCurrentItem(list_->topLevelItem(static_cast<int>(sources_.size()) - 1));
        test_one(source->id);  // 加完顺手测一下，填错了马上知道
    }
}

void LiveSourcesPage::edit_source() {
    const int index = current_index();
    if (index < 0) {
        return;
    }
    if (const auto source = edit_dialog(this, QStringLiteral("修改直播源"), sources_[index])) {
        sources_[index] = *source;
        rebuild();
    }
}

void LiveSourcesPage::remove_source() {
    const int index = current_index();
    if (index < 0) {
        return;
    }
    if (QMessageBox::question(this, QStringLiteral("删除直播源"), QStringLiteral("删掉「%1」？").arg(sources_[index].name)) ==
        QMessageBox::Yes) {
        status_.remove(sources_[index].id);
        sources_.removeAt(index);
        result_->clear();
        rebuild();
    }
}

std::pair<int, int> LiveSourcesPage::add_imported(const QList<LiveSource>& sources) {
    QList<LiveSource> added;
    int duplicates = 0;
    for (const LiveSource& source : sources) {
        const auto same = [&source](const LiveSource& other) { return same_source_url(other.url, source.url); };
        if (std::any_of(sources_.cbegin(), sources_.cend(), same) || std::any_of(added.cbegin(), added.cend(), same)) {
            ++duplicates;
            continue;
        }
        added << source;
    }
    sources_ << added;
    rebuild();
    for (const LiveSource& source : added) {
        test_one(source.id);  // 各家服务器不同，一起发出去
    }
    return {static_cast<int>(added.size()), duplicates};
}

void LiveSourcesPage::show_result(const QString& text, bool error) {
    result_->setProperty("error", error);
    // 动态属性变了要重新套一次样式表，颜色才会变
    result_->style()->unpolish(result_);
    result_->style()->polish(result_);
    result_->setText(text);
}

void LiveSourcesPage::test_one(const QString& id) {
    // 按编号找行：测试期间用户可能删了、加了别的，下标会变
    const auto row_of = [this](const QString& source_id) {
        for (int i = 0; i < sources_.size(); ++i) {
            if (sources_[i].id == source_id) {
                return i;
            }
        }
        return -1;
    };
    const auto set_status = [this, row_of](const QString& source_id, const QString& text) {
        status_[source_id] = text;
        if (QTreeWidgetItem* item = list_->topLevelItem(row_of(source_id))) {
            item->setText(1, text);
            list_->resizeColumnToContents(1);
        }
    };
    const int row = row_of(id);
    if (row < 0) {
        return;
    }
    const LiveSource source = sources_[row];
    set_status(id, QStringLiteral("测试中…"));
    fetch_live_list(client_, source, true, this, [this, source, row_of, set_status](const std::expected<LiveGroups, QString>& groups) {
        if (row_of(source.id) < 0) {
            return;  // 测的时候被删掉了
        }
        if (!groups) {
            set_status(source.id, QStringLiteral("用不了"));
            if (row_of(source.id) == current_index()) {
                show_result(QStringLiteral("「%1」用不了：%2").arg(source.name, groups.error()), true);
            }
            return;
        }
        int channels = 0;
        for (const LiveGroup& group : **groups) {
            channels += static_cast<int>(group.channels.size());
        }
        set_status(source.id, QStringLiteral("%1 个频道").arg(channels));
        if (row_of(source.id) == current_index()) {
            show_result(QStringLiteral("「%1」能用：%2 个分组、%3 个频道（频道本身能不能放要点开才知道，直播源常有失效的）")
                            .arg(source.name)
                            .arg((*groups)->size())
                            .arg(channels),
                        false);
        }
    });
}

}  // namespace mp::ui
