#pragma once

#include <QDateTime>
#include <QImage>
#include <QObject>
#include <QSize>
#include <QString>
#include <QThreadPool>

#include <vector>

#include "annotation.h"

namespace mp::ui {

// 截图历史里的一条
struct HistoryEntry {
    QString id;             // 文件名主干，按时间生成，如 "20261005-143012-123"
    QDateTime created;
    QSize size;             // 图片大小（像素）
    QString kind;           // "截图"、"长截图"
    bool editable = false;  // 存了底图和标注：打开后标注还能改
    QString image_path;     // 成品图（PNG）
    QString thumb_path;     // 缩略图
    QString base_path;      // 不含标注的底图（editable 时才有）
    QString meta_path;      // 说明文件（JSON）
};

// 截图历史：每次复制、保存、贴图、识字、翻译过的截图，以及长截图的结果，都在后台存一份。
// 存在 %LOCALAPPDATA%\mediaplayer\mediaplayer\history 里，每条是几个同名文件：
//   <id>.png（成品）、<id>.thumb.png（缩略图）、<id>.base.png（底图，有标注时才有）、<id>.json（时间、大小、标注）。
// 说明文件最后写，有它才算一条完整的记录，写到一半程序退出也不会出现残缺的条目。
// 存 PNG 比较慢（4K 全屏要几百毫秒），所以放在后台线程里一条条依次写，不卡界面
class HistoryStore : public QObject {
    Q_OBJECT

public:
    explicit HistoryStore(QObject* parent = nullptr);
    ~HistoryStore() override;  // 等后台写完

    HistoryStore(const HistoryStore&) = delete;
    HistoryStore& operator=(const HistoryStore&) = delete;

    [[nodiscard]] static QString folder();

    // 记一条。document 有标注时连底图和标注一起存（以后还能改）；写完后超出 limit 的最旧记录直接删掉
    void add(const QImage& image, const AnnotatedImage& document, const QString& kind, int limit);

    // 所有记录，最新的在前
    [[nodiscard]] std::vector<HistoryEntry> entries() const;
    [[nodiscard]] QImage load_image(const HistoryEntry& entry) const;
    // 底图 + 标注；没存标注的记录，底图就是成品图
    [[nodiscard]] AnnotatedImage load_document(const HistoryEntry& entry) const;

    // 删除一条（移到回收站，删错了还能找回来）
    bool remove(const HistoryEntry& entry);

signals:
    // 记录增加或删除了（历史窗口据此刷新）
    void changed();

private:
    QThreadPool pool_;
};

}  // namespace mp::ui
