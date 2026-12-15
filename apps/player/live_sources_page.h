#pragma once

#include <QHash>
#include <QList>
#include <QWidget>

#include <utility>

#include "live_sources.h"
#include "video_sources.h"

class QLabel;
class QPushButton;
class QTreeWidget;

namespace mp::ui {

// 「设置 → 直播源」：添加、修改、删除、启用直播列表（m3u / txt 地址），可以当场测试有几个频道；
// 也能从 TVBox 配置导入（导入时配置里的苹果CMS 站点一起加进「视频源」页，见 SettingsDialog::import_tvbox）。
// 改动在设置对话框点"确定"时才保存（通过 sources() 交给它）
class LiveSourcesPage : public QWidget {
    Q_OBJECT

public:
    explicit LiveSourcesPage(QWidget* parent = nullptr);

    [[nodiscard]] QList<LiveSource> sources() const { return sources_; }
    // 加一批（TVBox 导入的）：已经有的地址跳过，加上的挨个测一遍。返回 {加了几个, 跳过几个}
    std::pair<int, int> add_imported(const QList<LiveSource>& sources);

signals:
    void tvbox_import_requested();  // 点了「从 TVBox 导入…」

private:
    void rebuild();
    void add_source();
    void edit_source();
    void remove_source();
    void test_one(const QString& id);
    void show_result(const QString& text, bool error);
    [[nodiscard]] int current_index() const;

    CmsClient client_;  // 取列表测试用
    QList<LiveSource> sources_;
    QHash<QString, QString> status_;  // 编号 → 上次测试的结果（只在这次打开设置时有）
    QTreeWidget* list_ = nullptr;
    QPushButton* edit_ = nullptr;
    QPushButton* remove_ = nullptr;
    QPushButton* test_ = nullptr;
    QLabel* result_ = nullptr;
};

}  // namespace mp::ui
