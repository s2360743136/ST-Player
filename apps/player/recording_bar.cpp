#include "recording_bar.h"

#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>

#include "core/time_format.h"
#include "icons.h"
#include "theme.h"

namespace mp::ui {

namespace {
constexpr int kDotSize = 14;
constexpr int kBlinkIntervalMs = 600;  // 红点闪烁周期的一半
}  // namespace

QString format_bytes(qint64 bytes) {
    constexpr double kKilo = 1024.0;
    if (bytes < kKilo * kKilo) {
        return QStringLiteral("%1 KB").arg(bytes / kKilo, 0, 'f', 0);
    }
    if (bytes < kKilo * kKilo * kKilo) {
        return QStringLiteral("%1 MB").arg(bytes / (kKilo * kKilo), 0, 'f', 1);
    }
    return QStringLiteral("%1 GB").arg(bytes / (kKilo * kKilo * kKilo), 0, 'f', 2);
}

RecordingBar::RecordingBar(QWidget* parent) : QFrame(parent) {
    setObjectName(QStringLiteral("recordingBar"));
    const qreal dpr = devicePixelRatioF();
    QColor dim = theme::kRecord;
    dim.setAlpha(70);
    dot_on_ = make_icon(Icon::Record, theme::kRecord).pixmap(QSize(kDotSize, kDotSize), dpr);
    dot_off_ = make_icon(Icon::Record, dim).pixmap(QSize(kDotSize, kDotSize), dpr);

    dot_ = new QLabel(this);
    dot_->setPixmap(dot_on_);
    title_ = new QLabel(this);
    QFont bold = title_->font();
    bold.setBold(true);
    title_->setFont(bold);
    time_ = new QLabel(this);
    time_->setFont(bold);
    detail_ = new QLabel(this);
    detail_->setProperty("secondary", true);
    size_ = new QLabel(this);
    size_->setProperty("secondary", true);

    auto* stop = new QPushButton(make_icon(Icon::Stop, Qt::white), QStringLiteral("停止录制"), this);
    stop->setObjectName(QStringLiteral("stopRecordButton"));
    stop->setCursor(Qt::PointingHandCursor);
    stop->setFocusPolicy(Qt::NoFocus);
    stop->setToolTip(QStringLiteral("停止录制（Ctrl+Alt+R，在其它程序里也能按）"));
    connect(stop, &QPushButton::clicked, this, &RecordingBar::stop_requested);

    auto* layout = new QHBoxLayout(this);
    layout->setContentsMargins(14, 6, 10, 6);
    layout->setSpacing(10);
    layout->addWidget(dot_);
    layout->addWidget(title_);
    layout->addWidget(time_);
    layout->addSpacing(8);
    layout->addWidget(detail_);
    layout->addStretch(1);
    layout->addWidget(size_);
    layout->addSpacing(6);
    layout->addWidget(stop);

    blink_timer_.setInterval(kBlinkIntervalMs);
    connect(&blink_timer_, &QTimer::timeout, this, [this] {
        dot_lit_ = !dot_lit_;
        dot_->setPixmap(dot_lit_ ? dot_on_ : dot_off_);
    });
    hide();
}

void RecordingBar::start(const QString& title, const QString& detail) {
    title_->setText(title);
    detail_->setText(detail);
    update_stats(0.0, 0);
    dot_lit_ = true;
    dot_->setPixmap(dot_on_);
    blink_timer_.start();
    show();
}

void RecordingBar::update_stats(double seconds, qint64 bytes) {
    time_->setText(QString::fromStdString(format_duration(seconds)));
    size_->setText(format_bytes(bytes));
}

void RecordingBar::stop() {
    blink_timer_.stop();
    hide();
}

}  // namespace mp::ui
