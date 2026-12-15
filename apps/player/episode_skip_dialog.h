#pragma once

#include <QDialog>
#include <QString>

#include "video_sources.h"

class QTimeEdit;

namespace mp::ui {

// 跳过片头片尾的设置（按剧，见 EpisodeSkip）：片头、片尾各一个"分:秒"的时间框，旁边「用当前位置」；
// 片头填"正片从哪开始"，片尾填"最后多长不看"。「清除」两个都清零（就是不跳，从头放到尾）
class EpisodeSkipDialog : public QDialog {
    Q_OBJECT

public:
    // position、duration：正在放的位置和这一集的总长（秒），「用当前位置」用；总长不知道时为 0
    EpisodeSkipDialog(const QString& video_name, const EpisodeSkip& current, double position, double duration,
                      QWidget* parent = nullptr);

    [[nodiscard]] EpisodeSkip skip() const;

private:
    QTimeEdit* intro_ = nullptr;
    QTimeEdit* outro_ = nullptr;
};

}  // namespace mp::ui
