#include "sources_page.h"

#include <QDate>
#include <QDialog>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSaveFile>
#include <QStandardPaths>
#include <QStyle>
#include <QTreeWidget>
#include <QUrl>
#include <QVBoxLayout>

#include <algorithm>
#include <optional>

#include "core/bilibili.h"
#include "vault_ui.h"

namespace mp::ui {

namespace {

// 地址里的参数可能是访问令牌：列表里只显示到路径，参数用"…"代替（截图、给别人看设置时不会露出来）
QString display_url(const QString& text) {
    if (is_bili_source(text.toStdString())) {
        // B 站视频源的地址（"bilibili:…"）不好懂：说人话
        const QString list = QString::fromStdString(bili_class_list_url(text.toStdString()));
        return list.isEmpty() ? QStringLiteral("B 站（内置分类）") : QStringLiteral("B 站（分类清单：%1）").arg(list);
    }
    const QUrl url(text);
    if (!url.isValid() || !url.hasQuery()) {
        return text;
    }
    return url.toString(QUrl::RemoveQuery) + QStringLiteral("?…");
}

// 添加 / 修改一个视频源的小对话框。取消返回空
std::optional<VideoSource> edit_dialog(QWidget* parent, const QString& title, VideoSource source) {
    QDialog dialog(parent);
    dialog.setWindowTitle(title);
    dialog.setMinimumWidth(520);
    auto* layout = new QVBoxLayout(&dialog);
    layout->setContentsMargins(20, 18, 20, 16);
    layout->setSpacing(10);
    auto* form = new QFormLayout;
    auto* name = new QLineEdit(source.name, &dialog);
    name->setPlaceholderText(QStringLiteral("如：家里的服务器"));
    auto* url = new QLineEdit(source.url, &dialog);
    url->setPlaceholderText(QStringLiteral("https://你的服务器/api.php/provide/vod/"));
    form->addRow(QStringLiteral("名称"), name);
    form->addRow(QStringLiteral("接口地址"), url);
    layout->addLayout(form);
    layout->addWidget(make_hint(QStringLiteral("苹果CMS（v10）的接口地址，一般以 /api.php/provide/vod/ 结尾，只写到域名也行。"
                                               "地址要带访问令牌的，直接写在地址里（如 …/vod/?token=xxx），会加密保存。"),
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
        // B 站视频源的地址是 "bilibili:"（后面可以跟分类清单的地址），也收
        const bool bili = is_bili_source(url->text().toStdString());
        if (!bili && (!parsed.isValid() || parsed.host().isEmpty() ||
                      (parsed.scheme() != QLatin1String("http") && parsed.scheme() != QLatin1String("https")))) {
            show_error(error, QStringLiteral("接口地址要以 http:// 或 https:// 开头（B 站视频源用「添加 B 站」加）"));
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
        // 没起名字就用服务器的域名（B 站的叫「B 站」）
        source.name = is_bili_source(source.url.toStdString()) ? QStringLiteral("B 站") : QUrl(source.url).host();
    }
    if (source.id.isEmpty()) {
        source.id = new_source_id();
    }
    return source;
}

// 批量添加的对话框：贴一段文字，或者从文件读进来。取消返回空
std::optional<QString> batch_dialog(QWidget* parent) {
    QDialog dialog(parent);
    dialog.setWindowTitle(QStringLiteral("批量添加视频源"));
    dialog.resize(640, 460);
    auto* layout = new QVBoxLayout(&dialog);
    layout->setContentsMargins(20, 18, 20, 16);
    layout->setSpacing(10);
    layout->addWidget(make_hint(QStringLiteral("每行一个：「名称 地址」「名称,地址」，或者只写地址（名字取域名）；# 开头的行不算。<br>"
                                               "也可以直接贴别的项目导出的 JSON（OuonnkiTV、LibreTV 的视频源列表，"
                                               "冬瓜TV 的 db.json，TVBox 配置里的 sites）。已经有的地址会跳过。"),
                                &dialog));
    auto* text = new QPlainTextEdit(&dialog);
    text->setPlaceholderText(QStringLiteral("家里的服务器 https://media.example.com/api.php/provide/vod/\n"
                                            "https://another.example.com"));
    text->setLineWrapMode(QPlainTextEdit::NoWrap);
    layout->addWidget(text, 1);
    QLabel* error = make_error(&dialog);
    layout->addWidget(error);
    auto* open_file = new QPushButton(QStringLiteral("从文件读取…"), &dialog);
    auto* cancel = new QPushButton(QStringLiteral("取消"), &dialog);
    auto* ok = make_primary(QStringLiteral("添加"), &dialog);
    auto* buttons = new QHBoxLayout;
    buttons->addWidget(open_file);
    buttons->addStretch(1);
    buttons->addWidget(cancel);
    buttons->addWidget(ok);
    layout->addLayout(buttons);
    QObject::connect(open_file, &QPushButton::clicked, &dialog, [&] {
        const QString path = QFileDialog::getOpenFileName(&dialog, QStringLiteral("选择视频源列表"), QString(),
                                                          QStringLiteral("视频源列表 (*.json *.txt);;所有文件 (*)"));
        if (path.isEmpty()) {
            return;
        }
        QFile file(path);
        if (!file.open(QIODevice::ReadOnly)) {
            show_error(error, QStringLiteral("读不了这个文件：%1").arg(file.errorString()));
            return;
        }
        text->setPlainText(QString::fromUtf8(file.readAll()));  // 读进来先给用户看一眼，点"添加"才算
        show_error(error, QString());
    });
    QObject::connect(cancel, &QPushButton::clicked, &dialog, &QDialog::reject);
    QObject::connect(ok, &QPushButton::clicked, &dialog, [&] {
        if (text->toPlainText().trimmed().isEmpty()) {
            show_error(error, QStringLiteral("先贴上地址，或者从文件读取"));
            return;
        }
        dialog.accept();
    });
    if (dialog.exec() != QDialog::Accepted) {
        return std::nullopt;
    }
    return text->toPlainText();
}

}  // namespace

SourcesPage::SourcesPage(QWidget* parent) : QWidget(parent), sources_(load_video_sources()) {
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(16, 16, 16, 12);
    layout->setSpacing(10);
    layout->addWidget(make_hint(QStringLiteral("填你自己的视频服务器（苹果CMS 接口）。ST-Player 不带任何视频源，"
                                               "只添加你有权观看的内容。添加以后，菜单「文件 → 视频源」里就能搜索、播放。"),
                                this));
    list_ = new QTreeWidget(this);
    // 状态列放中间：地址是最后一列、占满剩下的宽度
    list_->setHeaderLabels({QStringLiteral("名称（勾上才搜索）"), QStringLiteral("状态"), QStringLiteral("接口地址")});
    list_->setRootIsDecorated(false);
    list_->header()->setStretchLastSection(true);
    layout->addWidget(list_, 1);

    auto* add = new QPushButton(QStringLiteral("添加…"), this);
    auto* batch = new QPushButton(QStringLiteral("批量添加…"), this);
    auto* bili = new QPushButton(QStringLiteral("添加 B 站"), this);
    bili->setToolTip(QStringLiteral("B 站上公开的视频：纪录片、演唱会、动漫、美食……（每个分类其实是一个搜索关键词），"
                                    "搜索时也一起搜 B 站。不用登录，画质一般是 720P"));
    auto* tvbox = new QPushButton(QStringLiteral("从 TVBox 导入…"), this);
    tvbox->setToolTip(QStringLiteral("填 TVBox 配置地址：苹果CMS 站点、B 站站点加到这里，直播列表加到「直播源」"
                                     "（别的插件型站点用不了，会跳过）"));
    export_ = new QPushButton(QStringLiteral("导出…"), this);
    edit_ = new QPushButton(QStringLiteral("修改…"), this);
    remove_ = new QPushButton(QStringLiteral("删除"), this);
    test_ = new QPushButton(QStringLiteral("测试连接"), this);
    auto* buttons = new QHBoxLayout;
    buttons->addWidget(add);
    buttons->addWidget(batch);
    buttons->addWidget(bili);
    buttons->addWidget(tvbox);
    buttons->addWidget(export_);
    buttons->addWidget(edit_);
    buttons->addWidget(remove_);
    buttons->addStretch(1);
    buttons->addWidget(test_);
    layout->addLayout(buttons);
    result_ = new QLabel(this);
    result_->setWordWrap(true);
    result_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    layout->addWidget(result_);

    connect(add, &QPushButton::clicked, this, &SourcesPage::add_source);
    connect(batch, &QPushButton::clicked, this, &SourcesPage::add_batch);
    connect(bili, &QPushButton::clicked, this, &SourcesPage::add_bilibili);
    connect(tvbox, &QPushButton::clicked, this, &SourcesPage::tvbox_import_requested);
    connect(export_, &QPushButton::clicked, this, &SourcesPage::export_sources);
    connect(edit_, &QPushButton::clicked, this, &SourcesPage::edit_source);
    connect(remove_, &QPushButton::clicked, this, &SourcesPage::remove_source);
    connect(test_, &QPushButton::clicked, this, &SourcesPage::test_source);
    connect(list_, &QTreeWidget::itemDoubleClicked, this, &SourcesPage::edit_source);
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

void SourcesPage::rebuild() {
    const int keep = current_index();
    const QSignalBlocker blocker(list_);  // 重建时的勾选变化不算用户操作
    list_->clear();
    for (const VideoSource& source : sources_) {
        auto* item = new QTreeWidgetItem(list_, {source.name, status_.value(source.id), display_url(source.url)});
        item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
        item->setCheckState(0, source.enabled ? Qt::Checked : Qt::Unchecked);
        item->setToolTip(2, display_url(source.url));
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
    export_->setEnabled(!sources_.isEmpty());
}

int SourcesPage::current_index() const {
    QTreeWidgetItem* item = list_->currentItem();
    return item == nullptr ? -1 : list_->indexOfTopLevelItem(item);
}

void SourcesPage::add_source() {
    if (const auto source = edit_dialog(this, QStringLiteral("添加视频源"), VideoSource{})) {
        sources_ << *source;
        rebuild();
        list_->setCurrentItem(list_->topLevelItem(static_cast<int>(sources_.size()) - 1));
        test_source();  // 加完顺手测一下，填错了马上知道
    }
}

void SourcesPage::add_bilibili() {
    const QString url = QString::fromUtf8(kBiliSourcePrefix.data(), static_cast<qsizetype>(kBiliSourcePrefix.size()));
    for (int i = 0; i < sources_.size(); ++i) {
        if (same_source_url(sources_[i].url, url)) {
            list_->setCurrentItem(list_->topLevelItem(i));
            show_result(QStringLiteral("已经有「%1」了（就是 B 站视频源）").arg(sources_[i].name), false);
            return;
        }
    }
    sources_ << VideoSource{new_source_id(), QStringLiteral("B 站"), url, true};
    rebuild();
    list_->setCurrentItem(list_->topLevelItem(static_cast<int>(sources_.size()) - 1));
    test_source();  // 顺手测一下：连不上 B 站马上知道
}

void SourcesPage::edit_source() {
    const int index = current_index();
    if (index < 0) {
        return;
    }
    if (const auto source = edit_dialog(this, QStringLiteral("修改视频源"), sources_[index])) {
        sources_[index] = *source;
        rebuild();
    }
}

void SourcesPage::remove_source() {
    const int index = current_index();
    if (index < 0) {
        return;
    }
    const auto answer = QMessageBox::question(this, QStringLiteral("删除视频源"),
                                              QStringLiteral("删掉「%1」？它的观看记录也不再显示。").arg(sources_[index].name));
    if (answer == QMessageBox::Yes) {
        status_.remove(sources_[index].id);
        sources_.removeAt(index);
        result_->clear();
        rebuild();
    }
}

void SourcesPage::add_batch() {
    const std::optional<QString> text = batch_dialog(this);
    if (!text) {
        return;
    }
    const ParsedSources parsed = parse_source_list(*text);
    // 已经有的地址、这一批里重复的地址都跳过（名字不同也算重复：同一个接口加两遍搜出来的结果是一样的）
    QList<VideoSource> added;
    int duplicates = 0;
    for (const VideoSource& source : parsed.sources) {
        const auto same = [&source](const VideoSource& other) { return same_source_url(other.url, source.url); };
        if (std::any_of(sources_.cbegin(), sources_.cend(), same) || std::any_of(added.cbegin(), added.cend(), same)) {
            ++duplicates;
            continue;
        }
        added << source;
    }
    sources_ << added;
    rebuild();
    QStringList parts{QStringLiteral("添加了 %1 个").arg(added.size())};
    if (duplicates > 0) {
        parts << QStringLiteral("%1 个已经有了，跳过").arg(duplicates);
    }
    if (parsed.skipped > 0) {
        parts << QStringLiteral("%1 行认不出地址").arg(parsed.skipped);
    }
    result_->setProperty("error", added.isEmpty());
    result_->style()->unpolish(result_);
    result_->style()->polish(result_);
    result_->setText(parts.join(QStringLiteral("，")) +
                     (added.isEmpty() ? QString() : QStringLiteral("。正在挨个测试，结果看「状态」一列；连不上的可以取消勾选或删掉")));
    if (!added.isEmpty()) {
        list_->setCurrentItem(list_->topLevelItem(static_cast<int>(sources_.size() - added.size())));
    }
    for (const VideoSource& source : added) {
        test_one(source.id);  // 一起发出去：各家服务器不同，不会互相排队
    }
}

std::pair<int, int> SourcesPage::add_imported(const QList<VideoSource>& sources) {
    QList<VideoSource> added;
    int duplicates = 0;
    for (const VideoSource& source : sources) {
        const auto same = [&source](const VideoSource& other) { return same_source_url(other.url, source.url); };
        if (std::any_of(sources_.cbegin(), sources_.cend(), same) || std::any_of(added.cbegin(), added.cend(), same)) {
            ++duplicates;
            continue;
        }
        added << source;
    }
    sources_ << added;
    rebuild();
    for (const VideoSource& source : added) {
        test_one(source.id);  // 一起发出去：各家服务器不同，不会互相排队
    }
    return {static_cast<int>(added.size()), duplicates};
}

void SourcesPage::export_sources() {
    // 两种格式都能用「批量添加」导回来：JSON 带着勾选状态，文本好读、也能贴给别的播放器
    const QString json_filter = QStringLiteral("JSON，导回来连勾选状态都在 (*.json)");
    const QString text_filter = QStringLiteral("文本，每行「名称 地址」 (*.txt)");
    const QString folder = QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation);
    const QString name = QStringLiteral("ST-Player 视频源 %1.json").arg(QDate::currentDate().toString(QStringLiteral("yyyyMMdd")));
    QString filter = json_filter;
    const QString path = QFileDialog::getSaveFileName(this, QStringLiteral("导出视频源"), QDir(folder).filePath(name),
                                                      json_filter + QStringLiteral(";;") + text_filter, &filter);
    if (path.isEmpty()) {
        return;
    }
    // 按扩展名定格式（选了文本那一项，系统的保存框会自动改成 .txt）
    const bool json = !path.endsWith(QLatin1String(".txt"), Qt::CaseInsensitive);
    const QByteArray content = format_source_list(sources_, json);
    QSaveFile file(path);  // 写完才替换：中途出错不会把原来的文件弄坏
    if (!file.open(QIODevice::WriteOnly) || file.write(content) != content.size() || !file.commit()) {
        show_result(QStringLiteral("导出失败：%1").arg(file.errorString()), true);
        return;
    }
    QString text = QStringLiteral("导出了 %1 个视频源：%2").arg(sources_.size()).arg(QDir::toNativeSeparators(path));
    const bool has_token = std::any_of(sources_.cbegin(), sources_.cend(),
                                       [](const VideoSource& source) { return QUrl(source.url).hasQuery(); });
    if (has_token) {
        // 列表里把地址参数显示成"…"，导出的文件却是原样的：提醒一句
        text += QStringLiteral("。文件里的地址是明文，带访问令牌的别随便发给别人");
    }
    show_result(text, false);
}

void SourcesPage::show_result(const QString& text, bool error) {
    result_->setProperty("error", error);
    // 动态属性变了要重新套一次样式表，颜色才会变
    result_->style()->unpolish(result_);
    result_->style()->polish(result_);
    result_->setText(text);
}

void SourcesPage::test_source() {
    const int index = current_index();
    if (index < 0) {
        return;
    }
    test_one(sources_[index].id);
}

void SourcesPage::test_one(const QString& id) {
    // 按编号找行：测试期间用户可能删了、加了别的源，下标会变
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
    const VideoSource source = sources_[row];
    set_status(id, QStringLiteral("测试中…"));
    if (row == current_index()) {
        result_->setProperty("error", false);
        result_->setText(QStringLiteral("正在连接「%1」…").arg(source.name));
    }
    client_.latest(source, 1, this, [this, source, row_of, set_status](const std::expected<CmsPage, QString>& page) {
        if (row_of(source.id) < 0) {
            return;  // 测的时候被删掉了
        }
        set_status(source.id, page ? QStringLiteral("能用") : QStringLiteral("连不上"));
        if (row_of(source.id) != current_index()) {
            return;  // 下面的详细结果只给选中的那一个
        }
        // 样式表按属性匹配：改了属性要重新套一次样式，红字才会变回来
        result_->setProperty("error", !page.has_value());
        result_->style()->unpolish(result_);
        result_->style()->polish(result_);
        if (!page) {
            result_->setText(QStringLiteral("「%1」连不上：%2").arg(source.name, page.error()));
            return;
        }
        QString text = QStringLiteral("「%1」能用：最新一页有 %2 部").arg(source.name).arg(page->videos.size());
        if (page->page_count > 0) {
            text += QStringLiteral("，一共 %1 页").arg(page->page_count);
        }
        result_->setText(text);
    });
}

}  // namespace mp::ui
