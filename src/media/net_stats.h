#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>

namespace mp {

// 整个进程从网上收到的视频数据字节数（只增不减）：分片预下载（SegmentPrefetcher）、直接打开的网络视频
// （CachedHttpIo）读到数据时加上。界面隔一会儿取一次、和上次相减算出网速，缓冲时显示在转圈下面。
// 没经过这两条路的（FFmpeg 自己连的直播流等）不记，界面那边一个字节都没记到就不显示速度
inline std::atomic<std::uint64_t> g_received_bytes{0};

inline void count_received(std::size_t bytes) { g_received_bytes.fetch_add(bytes, std::memory_order_relaxed); }

[[nodiscard]] inline std::uint64_t received_bytes() { return g_received_bytes.load(std::memory_order_relaxed); }

}  // namespace mp
