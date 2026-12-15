#pragma once

#include <QHash>
#include <QList>
#include <QWidget>

#include <utility>

#include "video_sources.h"

class QLabel;
class QPushButton;
class QTreeWidget;

namespace mp::ui {

// 「设置 → 视频源」：添加、修改、删除、启用视频源（苹果CMS 接口地址），可以当场测试连不连得上。
// 程序里不带任何视频源，全靠用户自己填。改动在设置对话框点"确定"时才保存（通过 sources() 交给它）
class SourcesPage : public QWidget {
    Q_OBJECT

public:
    explicit SourcesPage(QWidget* parent = nullptr);

    [[nodiscard]] QList<VideoSource> sources() const { return sources_; }
    // 加一批（TVBox 导入的）：已经有的地址跳过，加上的挨个测一遍。返回 {加了几个, 跳过几个}
    std::pair<int, int> add_imported(const QList<VideoSource>& sources);

signals:
    void tvbox_import_requested();  // 点了「从 TVBox 导入…」（设置对话框负责：站点加到这里，直播列表加到「直播源」页）

private:
    void rebuild();
    void add_source();
    // 一次贴进一批地址（每行一个、或者别的项目导出的 JSON），去掉重复的加进来，然后挨个测一遍
    void add_batch();
    // 「添加 B 站」：加一个用内置分类的 B 站视频源（地址 "bilibili:"）；已经有了就选中它
    void add_bilibili();
    // 把现在列表里的视频源存成文件（JSON 或每行「名称 地址」的文本），换电脑、备份时用「批量添加」导回来
    void export_sources();
    // 在列表下面显示一行结果（error 为 true 时用出错的颜色）
    void show_result(const QString& text, bool error);
    void edit_source();
    void remove_source();
    void test_source();
    // 测一个源（按编号找，测的过程中列表重建了也不怕），结果写进「状态」列
    void test_one(const QString& id);
    [[nodiscard]] int current_index() const;

    CmsClient client_;  // 测试连接用
    QList<VideoSource> sources_;
    QHash<QString, QString> status_;  // 编号 → 上次测试的结果（只在这次打开设置时有，不保存）
    QTreeWidget* list_ = nullptr;
    QPushButton* export_ = nullptr;  // 列表空的时候不能点
    QPushButton* edit_ = nullptr;
    QPushButton* remove_ = nullptr;
    QPushButton* test_ = nullptr;
    QLabel* result_ = nullptr;
};

}  // namespace mp::ui
