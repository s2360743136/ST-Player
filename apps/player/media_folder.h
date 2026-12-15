#pragma once

#include <QDateTime>
#include <QString>
#include <QStringList>

namespace mp::ui {

// 同一个文件夹里能打开的文件（视频、音频、图片、加密文件），给"上一个 / 下一个"用。
// 排序和资源管理器按名称排的一样（StrCmpLogicalW："图2"在"图10"前面、不分大小写），
// 用户在文件夹里看到的顺序就是翻页的顺序。
class MediaFolder {
public:
    // current 的上一个（step = -1）/ 下一个（step = +1）。到头了、或 current 不是本地文件时返回空
    [[nodiscard]] QString neighbor(const QString& current, int step);
    // current 是文件夹里的第几个（从 1 开始）和总数，界面上显示"3 / 57"；不在列表里时 index 为 0
    struct Position {
        int index = 0;
        int count = 0;
    };
    [[nodiscard]] Position position(const QString& current);

private:
    // 文件夹的文件列表：同一个文件夹、修改时间没变（没有增删文件）就用上次的，免得每翻一张都把几千个文件重新排一遍
    const QStringList& files(const QString& folder);

    QString folder_;
    QDateTime modified_;
    QStringList files_;
};

}  // namespace mp::ui
