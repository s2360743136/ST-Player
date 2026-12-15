#include "episode_skip_dialog.h"

#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QTime>
#include <QTimeEdit>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

#include "vault_ui.h"

namespace mp::ui {

namespace {

constexpr int kMaxSkipSeconds = 59 * 60 + 59;  // 时间框是"分:秒"，最多 59:59（片头片尾不会更长）

// 秒数 ↔ 时间框（只用分、秒）
QTime to_time(double seconds) {
    return QTime(0, 0).addSecs(std::clamp(static_cast<int>(std::lround(seconds)), 0, kMaxSkipSeconds));
}
double to_seconds(const QTime& time) { return QTime(0, 0).secsTo(time); }

QTimeEdit* make_time_edit(double seconds, QWidget* parent) {
    auto* edit = new QTimeEdit(to_time(seconds), parent);
    edit->setDisplayFormat(QStringLiteral("mm:ss"));
    edit->setMaximumTime(to_time(kMaxSkipSeconds));
    return edit;
}

}  // namespace

EpisodeSkipDialog::EpisodeSkipDialog(const QString& video_name, const EpisodeSkip& current, double position,
                                     double duration, QWidget* parent)
    : QDialog(parent) {
    setWindowTitle(QStringLiteral("跳过片头片尾 - %1").arg(video_name));
    setMinimumWidth(560);  // 右边的说明一行放得下
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(18, 16, 18, 14);
    layout->setSpacing(12);
    layout->addWidget(make_hint(QStringLiteral("「%1」所有视频源、所有集都按这里跳，只存在这台电脑上。"
                                               "填 00:00 就是不跳：从头放、放到最后。")
                                    .arg(video_name),
                                this));

    auto* grid = new QGridLayout;
    grid->setHorizontalSpacing(10);
    grid->setVerticalSpacing(8);
    intro_ = make_time_edit(current.intro, this);
    outro_ = make_time_edit(current.outro, this);
    auto* intro_here = new QPushButton(QStringLiteral("用当前位置"), this);
    auto* outro_here = new QPushButton(QStringLiteral("用当前位置"), this);
    intro_here->setToolTip(QStringLiteral("片头放到这里结束：以后每集从这里开始放"));
    outro_here->setToolTip(QStringLiteral("片尾从这里开始：以后每集放到这里就接着放下一集"));
    outro_here->setEnabled(duration > 0.0);  // 不知道总长就算不出"最后还剩多少"
    grid->addWidget(new QLabel(QStringLiteral("片头"), this), 0, 0);
    grid->addWidget(intro_, 0, 1);
    grid->addWidget(intro_here, 0, 2);
    grid->addWidget(make_hint(QStringLiteral("每集从这里开始放（从中间接着看的不跳）"), this), 0, 3);
    grid->addWidget(new QLabel(QStringLiteral("片尾"), this), 1, 0);
    grid->addWidget(outro_, 1, 1);
    grid->addWidget(outro_here, 1, 2);
    grid->addWidget(make_hint(QStringLiteral("离结尾还剩这么多时放下一集（最后一集照常放完）"), this), 1, 3);
    grid->setColumnStretch(3, 1);
    layout->addLayout(grid);
    connect(intro_here, &QPushButton::clicked, this, [this, position] { intro_->setTime(to_time(position)); });
    connect(outro_here, &QPushButton::clicked, this,
            [this, position, duration] { outro_->setTime(to_time(std::max(duration - position, 0.0))); });

    auto* buttons = new QHBoxLayout;
    auto* clear = new QPushButton(QStringLiteral("清除"), this);
    clear->setToolTip(QStringLiteral("片头片尾都不跳"));
    connect(clear, &QPushButton::clicked, this, [this] {
        intro_->setTime(QTime(0, 0));
        outro_->setTime(QTime(0, 0));
    });
    buttons->addWidget(clear);
    buttons->addStretch(1);
    auto* save = make_primary(QStringLiteral("保存"), this);
    auto* cancel = new QPushButton(QStringLiteral("取消"), this);
    connect(save, &QPushButton::clicked, this, &QDialog::accept);
    connect(cancel, &QPushButton::clicked, this, &QDialog::reject);
    buttons->addWidget(save);
    buttons->addWidget(cancel);
    layout->addLayout(buttons);
}

EpisodeSkip EpisodeSkipDialog::skip() const { return EpisodeSkip{to_seconds(intro_->time()), to_seconds(outro_->time())}; }

}  // namespace mp::ui
