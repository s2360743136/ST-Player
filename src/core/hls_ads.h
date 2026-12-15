#pragma once

// HLS（m3u8）里插播广告的识别和去除，只做纯计算（下载在 media/hls_ad_filter.cpp）。
//
// 采集站的剧集常在正片中间插一段广告：前后各一个 #EXT-X-DISCONTINUITY，广告分片的时间戳从头（1 秒多）开始，
// 播完再跳回正片的时间线。播放器按时间戳算"当前位置"，放广告那十几秒里位置就变成了一两秒，
// 这时快进会从头开始跳。而且有的站每隔几段就打一个断点、时间戳却是连续的（不是广告），所以不能见断点就删。
//
// 做法：按断点把分片切成几"段落"，读每段落第一个分片开头的时间戳。接得上正片时间线的留下；
// 接不上、而且后面正片又接回原来时间线的，是插进来的广告，去掉。

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace mp {

// 把播放列表里的相对地址变成绝对地址（base 是播放列表自己的地址）。ref 本身带协议头就原样返回
[[nodiscard]] std::string resolve_url(std::string_view base, std::string_view ref);

struct HlsSegment {
    std::string uri;                // 绝对地址
    std::vector<std::string> tags;  // 这个分片前面的标签行（#EXTINF、#EXT-X-BYTERANGE…，不含断点标签）
    double duration = 0.0;          // #EXTINF 的时长（秒）
    bool discontinuity = false;     // 前面有 #EXT-X-DISCONTINUITY
};

struct HlsVariant {
    std::string uri;  // 绝对地址
    long long bandwidth = 0;
};

struct HlsPlaylist {
    bool is_master = false;            // 主播放列表：里面是各个清晰度（variants），不是分片
    std::vector<HlsVariant> variants;
    std::vector<std::string> header;   // 第一个分片之前的标签（#EXT-X-VERSION、#EXT-X-TARGETDURATION…），地址已转绝对
    std::vector<HlsSegment> segments;
    bool endlist = false;              // 有 #EXT-X-ENDLIST（点播）；没有的是直播，不处理
    bool encrypted = false;            // 有 #EXT-X-KEY（加密的分片读不出时间戳，不处理）
};

// 解析 m3u8 文本。base_url 用来把里面的相对地址转成绝对地址。不是 m3u8（没有 #EXTM3U）返回空
[[nodiscard]] std::optional<HlsPlaylist> parse_hls_playlist(std::string_view text, std::string_view base_url);

// 从 TS 分片开头的一段数据里读第一个时间戳（秒）。有的站在 TS 前面塞一个假图片头，会先找到同步字节再读。
// 读不到（不是 TS、数据太短）返回空
[[nodiscard]] std::optional<double> ts_first_pts(std::span<const std::uint8_t> data);

// 按断点切出来的一段落
struct HlsRun {
    std::size_t first = 0;          // 第一个分片的下标
    std::size_t count = 0;          // 分片数
    double duration = 0.0;          // 总时长（秒）
    std::optional<double> pts;      // 第一个分片的时间戳；没读到为空（当作正片）
};

// 按断点切段落
[[nodiscard]] std::vector<HlsRun> hls_runs(const HlsPlaylist& playlist);

// 哪些段落是插播的广告（和 runs 一一对应，true = 广告）。判断见文件开头的说明
[[nodiscard]] std::vector<bool> hls_ad_runs(const std::vector<HlsRun>& runs);

// 去掉广告段落后的播放列表文本：分片地址都是绝对地址；被去掉的广告前后的断点标签也一起去掉，
// 正片前后接上就是一条连续的时间线
[[nodiscard]] std::string build_hls_playlist(const HlsPlaylist& playlist, const std::vector<HlsRun>& runs,
                                             const std::vector<bool>& ads);

}  // namespace mp
