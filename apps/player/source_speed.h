#pragma once

#include <QNetworkAccessManager>
#include <QObject>
#include <QString>

#include <functional>
#include <optional>

namespace mp::ui {

// 测一集的加载速度：观看历史挑最快的源、换源窗口给各个源排快慢用。
// m3u8 先取播放列表（主列表挑码率最高那档），再从中间挑一个分片下前 256 KB（开头常是插播广告，广告的 CDN 和正片不一样）；
// 直接的视频文件就下它自己的前 256 KB。结果是"折算成 1 MB 要几秒"：收到第一个字节之前的时间（取列表、连接、服务器反应）
// 加上按下载速度算的 1 MB 用时，越小越快。最多测 3 秒，到点没下完的按已经下了多少折算；一个字节都没拿到、出错的算失败（空）
class SpeedProbe : public QObject {
    Q_OBJECT

public:
    // seconds：折算成 1 MB 要几秒；失败为空
    using Callback = std::function<void(std::optional<double> seconds)>;

    explicit SpeedProbe(QObject* parent = nullptr);

    // 结果回到界面线程；context 先没了就不回调
    void probe(const QString& url, QObject* context, Callback callback);

private:
    QNetworkAccessManager network_;
};

// 测速结果给人看的写法："2.3 MB/s"、"640 KB/s"
[[nodiscard]] QString speed_text(double seconds);

}  // namespace mp::ui
