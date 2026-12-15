#include "pages.h"

#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QResizeEvent>
#include <QVBoxLayout>

#include "core/url.h"
#include "icons.h"
#include "theme.h"

namespace mp::ui {

namespace {

constexpr int kMaxRecentShown = 5;     // 起始页最多列出几个最近打开的文件
constexpr int kRecentTextWidth = 420;  // 最近打开条目的最大显示宽度，超出中间省略
constexpr int kHeroIconSize = 72;      // 起始页大图标
constexpr int kAudioIconSize = 96;     // 音频页音符图标

QLabel* icon_label(Icon icon, const QColor& color, int size, QWidget* parent) {
    auto* label = new QLabel(parent);
    label->setPixmap(make_icon(icon, color).pixmap(QSize(size, size), parent->devicePixelRatioF()));
    label->setAlignment(Qt::AlignCenter);
    return label;
}

QLabel* text_label(const QString& text, int pixel_size, bool secondary, QWidget* parent) {
    auto* label = new QLabel(text, parent);
    QFont font = label->font();
    font.setPixelSize(pixel_size);
    label->setFont(font);
    label->setAlignment(Qt::AlignCenter);
    label->setWordWrap(true);
    if (secondary) {
        label->setProperty("secondary", true);
    }
    return label;
}

}  // namespace

// ============================================================================
// StartPage
// ============================================================================

StartPage::StartPage(QWidget* parent) : QWidget(parent) {
    setMouseTracking(true);
    auto* layout = new QVBoxLayout(this);
    layout->setSpacing(10);
    layout->addStretch(3);

    layout->addWidget(icon_label(Icon::PlayCircle, theme::kAccent, kHeroIconSize, this));
    layout->addSpacing(6);
    layout->addWidget(text_label(QStringLiteral("把视频、音乐、图片拖到这里打开"), 20, false, this));
    auto* hint = text_label(QStringLiteral("支持 mp4、mkv、mp3、flac、jpg、png、gif 等本地文件，也能播放 http、HLS、RTMP、RTSP 网络地址"),
                            13, true, this);
    // 不加对齐参数：标签占满整行，自动换行才能正确算出高度（加了 AlignHCenter 会被截成一行）
    layout->addWidget(hint);
    layout->addSpacing(10);

    auto* buttons = new QHBoxLayout();
    buttons->setSpacing(12);
    buttons->addStretch();
    auto* open_file = new QPushButton(make_icon(Icon::OpenFile, Qt::white), QStringLiteral("打开文件"), this);
    open_file->setProperty("primary", true);
    auto* open_url = new QPushButton(make_icon(Icon::OpenUrl), QStringLiteral("打开 URL"), this);
    for (QPushButton* button : {open_file, open_url}) {
        button->setIconSize(QSize(18, 18));
        button->setMinimumWidth(132);
        button->setCursor(Qt::PointingHandCursor);
        button->setFocusPolicy(Qt::NoFocus);  // 不抢焦点，空格始终是"播放/暂停"
        buttons->addWidget(button);
    }
    buttons->addStretch();
    layout->addLayout(buttons);
    connect(open_file, &QPushButton::clicked, this, &StartPage::open_file_requested);
    connect(open_url, &QPushButton::clicked, this, &StartPage::open_url_requested);

    // 第二排：录制（做视频 / 做音频）和截图
    auto* record_row = new QHBoxLayout();
    record_row->setSpacing(12);
    record_row->addStretch();
    auto* record_screen = new QPushButton(make_icon(Icon::Screen), QStringLiteral("录制屏幕"), this);
    auto* record_audio = new QPushButton(make_icon(Icon::Microphone), QStringLiteral("录制声音"), this);
    auto* screenshot = new QPushButton(make_icon(Icon::Scissors), QStringLiteral("截图"), this);
    for (QPushButton* button : {record_screen, record_audio, screenshot}) {
        button->setIconSize(QSize(18, 18));
        button->setMinimumWidth(132);
        button->setCursor(Qt::PointingHandCursor);
        button->setFocusPolicy(Qt::NoFocus);
        record_row->addWidget(button);
    }
    record_row->addStretch();
    layout->addLayout(record_row);
    connect(record_screen, &QPushButton::clicked, this, &StartPage::record_screen_requested);
    connect(record_audio, &QPushButton::clicked, this, &StartPage::record_audio_requested);
    connect(screenshot, &QPushButton::clicked, this, &StartPage::screenshot_requested);

    // 最近打开
    recent_box_ = new QWidget(this);
    auto* recent_layout = new QVBoxLayout(recent_box_);
    recent_layout->setContentsMargins(0, 18, 0, 0);
    recent_layout->setSpacing(2);
    auto* recent_title = text_label(QStringLiteral("最近打开"), 12, true, recent_box_);
    recent_title->setAlignment(Qt::AlignLeft);
    recent_layout->addWidget(recent_title);
    recent_list_ = new QVBoxLayout();
    recent_list_->setSpacing(0);
    recent_layout->addLayout(recent_list_);
    recent_box_->setFixedWidth(kRecentTextWidth + 60);
    layout->addWidget(recent_box_, 0, Qt::AlignHCenter);

    layout->addStretch(4);
    set_recent({});
}

void StartPage::set_recent(const QStringList& sources) {
    // 清掉旧条目。可能正处在某个条目的点击回调里，所以用 deleteLater 而不是直接 delete
    while (QLayoutItem* item = recent_list_->takeAt(0)) {
        if (QWidget* widget = item->widget()) {
            widget->hide();
            widget->deleteLater();
        }
        delete item;
    }
    for (const QString& source : sources.mid(0, kMaxRecentShown)) {
        const QString name = QString::fromStdString(display_name(source.toStdString()));
        auto* item = new QPushButton(make_icon(source_icon(source)), QString(), recent_box_);
        item->setFlat(true);
        item->setIconSize(QSize(16, 16));
        item->setCursor(Qt::PointingHandCursor);
        item->setFocusPolicy(Qt::NoFocus);
        item->setText(item->fontMetrics().elidedText(name, Qt::ElideMiddle, kRecentTextWidth));
        item->setToolTip(source);
        connect(item, &QPushButton::clicked, this, [this, source] { emit source_requested(source); });
        recent_list_->addWidget(item);
    }
    has_recent_ = !sources.isEmpty();
    update_recent_visibility();
}

void StartPage::resizeEvent(QResizeEvent* event) {
    QWidget::resizeEvent(event);
    update_recent_visibility();
}

void StartPage::update_recent_visibility() {
    if (!has_recent_) {
        recent_box_->hide();
        return;
    }
    // 布局的最小高度：列表显示着就已经算在里面，藏着就加上它的高度
    int needed = layout()->minimumSize().height();
    if (recent_box_->isHidden()) {
        needed += recent_box_->sizeHint().height() + layout()->spacing();
    }
    recent_box_->setVisible(height() >= needed);
}

// ============================================================================
// AudioPage
// ============================================================================

AudioPage::AudioPage(QWidget* parent) : QWidget(parent) {
    setMouseTracking(true);
    auto* layout = new QVBoxLayout(this);
    layout->setSpacing(10);
    layout->addStretch();
    QColor note = theme::kAccent;
    note.setAlpha(220);
    layout->addWidget(icon_label(Icon::Music, note, kAudioIconSize, this));
    layout->addSpacing(8);
    title_ = text_label(QString(), 22, false, this);
    layout->addWidget(title_);
    subtitle_ = text_label(QString(), 13, true, this);
    layout->addWidget(subtitle_);
    layout->addStretch();
}

void AudioPage::set_media(const QString& title, const QString& subtitle) {
    title_->setText(title);
    subtitle_->setText(subtitle);
    subtitle_->setVisible(!subtitle.isEmpty());
}

}  // namespace mp::ui
