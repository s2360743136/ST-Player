#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <mutex>
#include <optional>

#include "ffmpeg/av.h"

namespace mp {

// 队列里的一项。packet 为空表示"流结束"，解码器收到后要把内部缓存的帧全部吐出来。
struct PacketItem {
    av::PacketPtr packet;
    int serial = 0;
};

// 解封装线程 -> 解码线程的数据包队列。
// 不设容量上限（由读线程按包数/字节数自己节流），否则音视频交错不均时
// 一路满了会卡住读线程，另一路饿死，最后整个播放卡死。
//
// serial 机制（同 ffplay）：每次 seek 调 flush()，serial 加一。
// 解码器发现包的 serial 变了就清空解码器内部状态；下游看到旧 serial 的帧直接丢弃。
class PacketQueue {
public:
    PacketQueue() = default;
    PacketQueue(const PacketQueue&) = delete;
    PacketQueue& operator=(const PacketQueue&) = delete;

    // packet 可以为空（见 PacketItem 说明）。abort 之后放入的包直接丢弃。
    void put(av::PacketPtr packet);

    // 阻塞取包，abort 后返回 nullopt
    std::optional<PacketItem> get();

    // 丢弃所有缓存的包并让 serial 加一，返回新的 serial
    int flush();

    // 唤醒并终止所有等待中的 get()
    void abort();

    // 当前 serial，可在任意线程（包括音频回调）无锁读取
    [[nodiscard]] int serial() const noexcept { return serial_.load(std::memory_order_acquire); }

    [[nodiscard]] std::size_t count() const;
    [[nodiscard]] std::int64_t bytes() const;

private:
    mutable std::mutex mutex_;
    std::condition_variable cv_;
    std::deque<PacketItem> items_;
    std::int64_t bytes_ = 0;
    std::atomic<int> serial_{0};
    bool aborted_ = false;
};

}  // namespace mp
