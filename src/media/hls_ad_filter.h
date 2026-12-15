#pragma once

#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "core/byte_source.h"

namespace mp {

class SegmentPrefetcher;

// 一次打开里要发的那些请求（播放列表、各段开头）共用的下载器：界面层用 Qt 的网络库实现，
// 同一个 CDN 走一条 HTTP/2 连接，只握一次手。在播放器打开文件的工作线程里建、用、删
class HttpBatch {
public:
    virtual ~HttpBatch() = default;
    // 一批地址各读开头最多 max_bytes 字节，返回的和 urls 一一对应，读不到（出错、超时、状态码不对）的为空；
    // 最多花 budget，cancel 置位就尽快返回
    [[nodiscard]] virtual std::vector<std::string> fetch(const std::vector<std::string>& urls, std::size_t max_bytes,
                                                         std::chrono::milliseconds budget,
                                                         const std::atomic<bool>* cancel) = 0;
};

// 打开 m3u8 剧集时先去掉插播广告：交给播放器的是一份清理过的播放列表（分片还是原来的网络地址）。
// 第一次被读的时候（在播放器打开文件的工作线程里）才联网：下载播放列表（主列表就挑码率最高的那一档），
// 每个断点后的第一个分片只读开头 32 KB 拿时间戳（12 个一起读，最多花 5 秒，到点没读完的当正片），
// 判断见 core/hls_ads.h。最近处理过的 16 集记在内存里，同一集再打开不用再读。
// 不是点播列表、分片加密、没有断点、读不到时间戳……这些情况一律原样交出（地址转成绝对地址），不影响播放
class HlsAdFilter : public ByteSource {
public:
    // cancel：用户在"正在打开"时按了取消，下载尽快以失败返回
    explicit HlsAdFilter(std::string url, std::shared_ptr<const std::atomic<bool>> cancel = nullptr);

    // 下载播放列表、读各段开头用的下载器从哪来（每次打开建一个，见 HttpBatch）。程序启动时设一次；
    // 没设置时用 FFmpeg 自己的 http：一个请求一个连接，每次都要重新握手
    using HttpBatchFactory = std::function<std::unique_ptr<HttpBatch>()>;
    static void set_http_factory(HttpBatchFactory factory);

    [[nodiscard]] std::uint64_t size() const override;
    std::size_t read_at(std::uint64_t offset, std::span<std::uint8_t> buffer) override;
    [[nodiscard]] bool is_network() const override { return true; }

    // 去掉了几处广告、一共多少秒（打开以后界面拿来提示；没准备好时都是 0）
    [[nodiscard]] int removed_count() const;
    [[nodiscard]] double removed_seconds() const;
    // 分片预下载（见 segment_prefetcher.h）：拿到播放列表就建好、开始下第一段（和去广告检查同时进行），
    // 判断出的广告段标成不下。播放列表还没准备好、只有一段、分片带字节范围（#EXT-X-BYTERANGE，
    // 同一个地址切成好几段，没法按地址认）时为空
    [[nodiscard]] std::shared_ptr<SegmentPrefetcher> prefetcher() const;

private:
    // 联网下载、判断、生成播放列表；只做一次。下载播放列表本身失败时抛 std::runtime_error
    void prepare() const;

    std::string url_;
    std::shared_ptr<const std::atomic<bool>> cancel_;
    mutable std::once_flag once_;
    mutable std::string playlist_;     // 交给 FFmpeg 的播放列表文本
    mutable std::shared_ptr<SegmentPrefetcher> prefetcher_;  // 见 prefetcher()
    mutable int removed_count_ = 0;
    mutable double removed_seconds_ = 0.0;
    mutable std::mutex mutex_;         // 界面线程读 removed_*，工作线程写
};

}  // namespace mp
