#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <vector>

namespace mp {

// 一个分片的下载内容：后台边下边往里放，FFmpeg 边读边等
class SegmentBuffer {
public:
    // read 的特殊返回值：被打断（停止播放、跳转时 FFmpeg 要求尽快返回）
    static constexpr int kInterrupted = -2;
    // 下载彻底失败（重试也不行）
    static constexpr int kFailed = -1;

    // 从 offset 开始读最多 out.size() 字节；还没下到就等。返回读到的字节数，0 表示这一段读完了，
    // 下载失败返回 kFailed，interrupted() 为真时返回 kInterrupted
    int read(std::uint64_t offset, std::span<std::uint8_t> out, const std::function<bool()>& interrupted);

private:
    friend class SegmentPrefetcher;

    std::mutex mutex_;
    std::condition_variable cv_;
    std::string data_;
    bool done_ = false;
    bool failed_ = false;
    std::atomic<bool> cancel_{false};  // 不需要了（跳走了、关掉了）：下载线程尽快放弃
};

// 剧集分片的预下载。采集站的 CDN 常给每个连接限速（实测单连接约 2 Mbps，比 2.3 Mbps 的码率还低，
// 4 个连接一起下能到 5.7 Mbps），而 FFmpeg 自己只用一个连接一段一段地下，所以播着播着就卡、缓存也攒不起来。
// 这里在 FFmpeg 要第 N 段时，就开几个连接把第 N 段和后面几段同时下进内存，它读到哪段直接从内存拿。
// 只管列表里的分片地址；密钥、别的地址照常由 FFmpeg 自己下。
// 下完的分片读过以后不马上丢，留在内存里当缓存（总共最多 cache_bytes）：拖进度条往回跳、
// 或者跳到进度条上已经缓存好的地方时（播放器跳转会清掉已经读出来的包，FFmpeg 要从那一段重新读），直接从内存拿，不用重下
class SegmentPrefetcher {
public:
    // urls：按播放顺序的分片地址。connections：同时开几个连接；window：从当前段起最多提前下几段（含当前段）；
    // cache_bytes：下完的分片最多在内存里留多少字节，超了先丢离当前位置最远的
    SegmentPrefetcher(std::vector<std::string> urls, std::size_t connections, std::size_t window,
                      std::size_t cache_bytes);
    ~SegmentPrefetcher();

    SegmentPrefetcher(const SegmentPrefetcher&) = delete;
    SegmentPrefetcher& operator=(const SegmentPrefetcher&) = delete;

    // url 是列表里的第几段；不是列表里的返回空
    [[nodiscard]] std::optional<std::size_t> index_of(std::string_view url) const;

    // FFmpeg 要打开第 index 段：返回这一段的内容（下完了的直接给缓存里的，可能还在下），同时把后面几段排上下载；
    // 窗口外还没下完的（跳走了用不上）停掉、丢掉，下完的留着当缓存
    std::shared_ptr<SegmentBuffer> open(std::size_t index);

    // 标出不用下的段（插播广告：FFmpeg 拿到的列表里没有它们，提前下了白占连接）。和地址列表一一对应
    void skip(const std::vector<bool>& skip);

private:
    // 按当前段和跳过标记重算窗口：窗口外没下完的停掉，窗口里缺的排上，缓存超了就丢最远的。调用时要拿着 mutex_
    void refill_locked();
    // 下完的分片总共超过 cache_bytes_ 时，从离当前段最远的开始丢（窗口里的不丢）。调用时要拿着 mutex_
    void evict_locked(const std::vector<std::size_t>& wanted);
    void worker();
    void download(const std::string& url, SegmentBuffer& buffer);

    std::vector<std::string> urls_;
    std::unordered_map<std::string, std::size_t> index_;
    std::size_t window_;
    std::size_t cache_bytes_;

    std::mutex mutex_;
    std::condition_variable cv_;
    std::map<std::size_t, std::shared_ptr<SegmentBuffer>> buffers_;  // 窗口里的分片，加上窗口外下完了留着的缓存
    std::deque<std::size_t> queue_;                                  // 等着下载的，按顺序
    std::size_t current_ = 0;                                        // FFmpeg 最近要的是第几段
    std::vector<bool> skip_;                                         // 不用下的段（见 skip）
    std::atomic<bool> stopping_{false};  // 在关：下载线程看到就退出
    std::vector<std::thread> threads_;
};

}  // namespace mp
