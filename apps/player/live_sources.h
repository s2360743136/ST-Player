#pragma once

#include <QList>
#include <QObject>
#include <QString>

#include <expected>
#include <functional>
#include <memory>
#include <vector>

#include "core/live_list.h"

namespace mp::ui {

class CmsClient;

// 一个直播源：直播列表（m3u 或 txt，一个地址里列着几十上百个频道）的地址。用户自己在「设置 → 直播源」里加，
// 或者从 TVBox 配置里导入（配置里的 lives）。程序里不带任何地址
struct LiveSource {
    QString id;    // 本机生成的编号（和视频源一样的写法）
    QString name;
    QString url;
    bool enabled = true;

    friend bool operator==(const LiveSource&, const LiveSource&) = default;
};

// 设置里的直播源列表（和视频源一样用 DPAPI 加密保存：地址里也可能带令牌）
[[nodiscard]] QList<LiveSource> load_live_sources();
// user_edit / updated 的意思和 save_video_sources 一样：同步时按修改时间判断哪边新
void save_live_sources(const QList<LiveSource>& sources, bool user_edit = true, qint64 updated = 0);
[[nodiscard]] qint64 live_sources_updated();

// 解析好的一个直播列表（分组 → 频道 → 线路）。播放窗口换台时和直播页共用同一份，不用复制上千个频道
using LiveGroups = std::shared_ptr<const std::vector<LiveGroup>>;

// 取直播列表并解析（和视频源接口一样按域名选直连还是走代理）。10 分钟内取过的直接给这次运行里缓存的；
// force 为 true 时一定重新取（「刷新」「测试」）。结果回到界面线程，context 没了就不回调
void fetch_live_list(CmsClient& client, const LiveSource& source, bool force, QObject* context,
                     std::function<void(const std::expected<LiveGroups, QString>&)> callback);

// 要播放的一个频道（影视窗口的直播页交给播放窗口）
struct LivePlay {
    LiveSource source;
    LiveGroups groups;
    int group = 0;
    int channel = 0;
    int line = 0;  // 第几条线路：打不开自动换下一条

    [[nodiscard]] const LiveChannel* current() const;
    [[nodiscard]] QString url() const;  // 这条线路的地址；下标不对时为空
    [[nodiscard]] QString name() const;  // 频道名
    [[nodiscard]] QString group_name() const;
    [[nodiscard]] int line_count() const;
    // 同一个分组里的上一个（-1）/ 下一个（+1）频道，到头了接着另一头（遥控器换台那样）；从第一条线路放
    [[nodiscard]] LivePlay neighbor(int step) const;
};

}  // namespace mp::ui
