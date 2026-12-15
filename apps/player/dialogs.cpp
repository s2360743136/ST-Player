#include "dialogs.h"

#include <QApplication>
#include <QClipboard>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFileInfo>
#include <QFormLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QStyle>
#include <QVBoxLayout>

#include <cmath>
#include <utility>
#include <vector>

#include "core/time_format.h"
#include "core/url.h"
#include "player/playback_session.h"

namespace mp::ui {

namespace {

constexpr int kUrlDialogWidth = 600;
constexpr int kMaxUrlLength = 4096;  // 剪贴板里超过这个长度的文字肯定不是地址，不自动填
// 识别文字结果窗口：默认大小能放下十来行字，最小也要能看清几行
constexpr int kOcrDialogWidth = 520;
constexpr int kOcrDialogHeight = 360;
constexpr int kOcrDialogMinWidth = 380;
constexpr int kOcrDialogMinHeight = 220;

QString from_std(const std::string& text) { return QString::fromStdString(text); }

}  // namespace

// ============================================================================
// UrlDialog
// ============================================================================

UrlDialog::UrlDialog(const QStringList& history, QWidget* parent) : QDialog(parent) {
    setWindowTitle(QStringLiteral("打开 URL"));
    setMinimumWidth(kUrlDialogWidth);

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(20, 18, 20, 16);
    layout->setSpacing(8);
    layout->addWidget(new QLabel(QStringLiteral("媒体地址："), this));

    combo_ = new QComboBox(this);
    combo_->setEditable(true);
    combo_->setInsertPolicy(QComboBox::NoInsert);
    combo_->addItems(history);
    combo_->lineEdit()->setPlaceholderText(QStringLiteral("例如 https://example.com/video.mp4 或 …/index.m3u8"));
    combo_->lineEdit()->setClearButtonEnabled(true);
    // 焦点实际在下拉框本身（输入框的 focusProxy 是它），按键由它直接转给输入框，所以过滤器装在下拉框上
    combo_->installEventFilter(this);
    layout->addWidget(combo_);

    // 剪贴板里正好是一个地址时自动填入，省得再粘贴；否则留空等用户输入
    const QString clipboard = QApplication::clipboard()->text().trimmed();
    const bool clipboard_is_url = !clipboard.isEmpty() && clipboard.size() < kMaxUrlLength &&
                                  !clipboard.contains(QLatin1Char('\n')) && has_url_scheme(clipboard.toStdString());
    combo_->setEditText(clipboard_is_url ? clipboard : QString());
    combo_->lineEdit()->selectAll();

    auto* hint = new QLabel(QStringLiteral("支持 http / https 直链（mp4、mkv、mp3 等）、HLS（.m3u8）、RTMP、RTSP。\n"
                                           "视频网站的网页地址（播放页链接）不是媒体地址，不能直接播放。"),
                            this);
    hint->setProperty("secondary", true);
    hint->setWordWrap(true);
    layout->addWidget(hint);

    error_ = new QLabel(this);
    error_->setProperty("error", true);
    error_->hide();
    layout->addWidget(error_);

    layout->addSpacing(6);
    auto* buttons = new QDialogButtonBox(this);
    // 先设好 primary 属性再交给按钮栏：样式表按属性匹配，按钮被套过样式后再改属性不会生效
    auto* play = new QPushButton(QStringLiteral("播放"), this);
    play->setProperty("primary", true);
    play->setDefault(true);
    buttons->addButton(play, QDialogButtonBox::AcceptRole);
    buttons->addButton(QStringLiteral("取消"), QDialogButtonBox::RejectRole);
    connect(buttons, &QDialogButtonBox::accepted, this, &UrlDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &UrlDialog::reject);
    layout->addWidget(buttons);

    combo_->setFocus();
}

QString UrlDialog::url() const { return combo_->currentText().trimmed(); }

bool UrlDialog::eventFilter(QObject* watched, QEvent* event) {
    // 下拉列表展开时按键发给列表，不会走到这里，所以不影响在历史记录里选择
    if (watched == combo_ && event->type() == QEvent::KeyPress) {
        const int key = static_cast<QKeyEvent*>(event)->key();
        if (key == Qt::Key_Return || key == Qt::Key_Enter) {
            accept();
            return true;
        }
        if (key == Qt::Key_Escape) {
            reject();
            return true;
        }
    }
    return QDialog::eventFilter(watched, event);
}

void UrlDialog::accept() {
    const QString text = url();
    QString problem;
    if (text.isEmpty()) {
        problem = QStringLiteral("请输入地址");
    } else if (!has_url_scheme(text.toStdString()) && !QFileInfo::exists(text)) {
        // 顺带允许粘贴本地文件路径
        problem = QStringLiteral("不是有效的地址：需要以 http://、https://、rtmp://、rtsp:// 等开头");
    }
    if (!problem.isEmpty()) {
        error_->setText(problem);
        error_->show();
        combo_->setFocus();
        return;
    }
    QDialog::accept();
}

// ============================================================================
// MediaInfoDialog
// ============================================================================

MediaInfoDialog::MediaInfoDialog(const MediaInfo& info, QWidget* parent) : QDialog(parent) {
    setWindowTitle(QStringLiteral("媒体信息"));
    setMinimumWidth(480);

    // 先收集成 (名称, 值) 列表，界面和"复制"共用
    std::vector<std::pair<QString, QString>> rows;
    auto add = [&rows](const QString& name, const QString& value) {
        if (!value.isEmpty()) {
            rows.emplace_back(name, value);
        }
    };
    add(QStringLiteral("来源"), from_std(redact_credentials(info.source)));
    add(QStringLiteral("标题"), from_std(info.title));
    add(QStringLiteral("艺术家"), from_std(info.artist));
    add(QStringLiteral("专辑"), from_std(info.album));
    add(QStringLiteral("格式"), from_std(info.format));
    add(QStringLiteral("时长"), info.live ? QStringLiteral("直播") : from_std(format_duration(info.duration)));
    if (info.bit_rate > 0) {
        add(QStringLiteral("总码率"), QStringLiteral("%1 kbps").arg(info.bit_rate / 1000));
    }
    if (!info.video_codec.empty()) {
        QString video = QStringLiteral("%1 · %2×%3").arg(from_std(info.video_codec)).arg(info.width).arg(info.height);
        if (info.cover_art) {
            video += QStringLiteral(" · 专辑封面");
        } else if (info.frame_rate > 0) {
            video += QStringLiteral(" · %1 fps").arg(info.frame_rate, 0, 'f', std::abs(info.frame_rate - std::round(info.frame_rate)) < 0.01 ? 0 : 2);
        }
        add(QStringLiteral("视频"), video);
    }
    if (!info.audio_codec.empty()) {
        add(QStringLiteral("音频"),
            QStringLiteral("%1 · %2 Hz · %3 声道").arg(from_std(info.audio_codec)).arg(info.sample_rate).arg(info.channels));
    }

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(20, 18, 20, 16);
    auto* form = new QFormLayout();
    form->setHorizontalSpacing(18);
    form->setVerticalSpacing(8);
    QString plain;
    for (const auto& [name, value] : rows) {
        auto* key = new QLabel(name, this);
        key->setProperty("secondary", true);
        auto* field = new QLabel(value, this);
        field->setTextInteractionFlags(Qt::TextSelectableByMouse);
        field->setWordWrap(true);
        form->addRow(key, field);
        plain += name + QStringLiteral("：") + value + QLatin1Char('\n');
    }
    layout->addLayout(form);
    layout->addSpacing(10);

    auto* buttons = new QDialogButtonBox(this);
    QPushButton* copy = buttons->addButton(QStringLiteral("复制信息"), QDialogButtonBox::ActionRole);
    QPushButton* close = buttons->addButton(QStringLiteral("关闭"), QDialogButtonBox::RejectRole);
    close->setDefault(true);
    connect(copy, &QPushButton::clicked, this, [plain, copy] {
        QApplication::clipboard()->setText(plain);
        copy->setText(QStringLiteral("已复制"));
    });
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    layout->addWidget(buttons);
}

// ============================================================================
// TextResultDialog
// ============================================================================

TextResultDialog::TextResultDialog(QWidget* parent) : QDialog(parent) {
    setWindowTitle(QStringLiteral("识别文字"));
    // 播放器可能缩在托盘里、没有可见的父窗口，结果窗口自己置顶，免得被别的窗口挡住找不到
    setWindowFlag(Qt::WindowStaysOnTopHint);
    setMinimumSize(kOcrDialogMinWidth, kOcrDialogMinHeight);
    resize(kOcrDialogWidth, kOcrDialogHeight);

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(16, 14, 16, 14);
    layout->setSpacing(8);
    status_ = new QLabel(QStringLiteral("正在识别文字…"), this);
    status_->setProperty("secondary", true);
    status_->setWordWrap(true);
    layout->addWidget(status_);
    edit_ = new QPlainTextEdit(this);
    edit_->setObjectName(QStringLiteral("ocrText"));  // 样式表按名字单独设样式，不影响截图里的文字输入框
    edit_->setReadOnly(true);
    layout->addWidget(edit_, 1);

    auto* buttons = new QDialogButtonBox(this);
    copy_ = new QPushButton(QStringLiteral("复制全部"), this);
    copy_->setProperty("primary", true);  // 交给按钮栏之前设好，样式表才能匹配上
    copy_->setEnabled(false);
    translate_ = new QPushButton(QStringLiteral("翻译"), this);
    translate_->setToolTip(QStringLiteral("把窗口里的文字翻译成别的语言（每行单独翻译）"));
    translate_->setEnabled(false);
    buttons->addButton(translate_, QDialogButtonBox::ActionRole);
    buttons->addButton(copy_, QDialogButtonBox::ActionRole);
    buttons->addButton(QStringLiteral("关闭"), QDialogButtonBox::RejectRole);
    connect(copy_, &QPushButton::clicked, this, [this] {
        QApplication::clipboard()->setText(edit_->toPlainText());
        copy_->setText(QStringLiteral("已复制"));
    });
    connect(translate_, &QPushButton::clicked, this, [this] { emit translate_requested(edit_->toPlainText()); });
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    layout->addWidget(buttons);
}

void TextResultDialog::set_text(const QString& text, const QString& engine, const QString& notice) {
    edit_->setPlainText(text);
    edit_->setReadOnly(false);
    copy_->setEnabled(!text.isEmpty());
    translate_->setEnabled(!text.isEmpty());
    copy_->setText(QStringLiteral("复制全部"));
    QString status = text.isEmpty()
                         ? QStringLiteral("没有识别到文字。图里的字太小或太模糊时，可以把截图区域框得紧一点再试")
                         : QStringLiteral("识别出 %1 行，可以直接修改后复制").arg(text.count(QLatin1Char('\n')) + 1);
    if (!engine.isEmpty()) {
        status += QStringLiteral("（%1）").arg(engine);
    }
    if (!notice.isEmpty()) {
        // 云端识字没成功、改用了本地识别：原因放在最前面，用醒目的颜色
        status = notice + QLatin1Char('\n') + status;
        status_->setProperty("error", true);
        status_->style()->unpolish(status_);
        status_->style()->polish(status_);
    }
    status_->setText(status);
    if (!text.isEmpty()) {
        copy_->setDefault(true);
        copy_->setFocus();
    }
}

void TextResultDialog::set_error(const QString& message) {
    status_->setText(message);
    status_->setProperty("error", true);
    // 动态属性变了要重新套一次样式表，错误提示才会变成红色
    status_->style()->unpolish(status_);
    status_->style()->polish(status_);
}

}  // namespace mp::ui
