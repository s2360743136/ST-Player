#include "media/segment_prefetcher.h"

#include <algorithm>
#include <chrono>
#include <cstring>

#include "core/log.h"
#include "core/url.h"
#include "ffmpeg/av.h"
#include "media/net_stats.h"

namespace mp {

namespace {

// 3 秒没新数据就断开重连、从断开的地方接着下：有的 CDN 会让一部分连接卡死（实测单连接卡了 4 分钟不动），
// 而重新连上往往马上就快了。等太久的话播放就会追上缓存
constexpr const char* kTimeoutUs = "3000000";
constexpr int kMaxAttempts = 10;  // 一段最多连 10 次（每次都从断开的地方接着下，重连很便宜）
constexpr auto kWaitSlice = std::chrono::milliseconds(50);  // 等数据时每隔 50 毫秒看一眼要不要放弃

// 下载线程的中断条件：这一段不要了，或者整个预下载在关
struct DownloadInterrupt {
    const std::atomic<bool>* cancel;
    const std::atomic<bool>* stopping;
};

int download_interrupted(void* opaque) {
    const auto* state = static_cast<const DownloadInterrupt*>(opaque);
    return state->cancel->load(std::memory_order_relaxed) || state->stopping->load(std::memory_order_relaxed) ? 1 : 0;
}

}  // namespace

// ============================================================================
// 一段的内容
// ============================================================================

int SegmentBuffer::read(std::uint64_t offset, std::span<std::uint8_t> out, const std::function<bool()>& interrupted) {
    std::unique_lock lock(mutex_);
    while (true) {
        if (offset < data_.size()) {
            const std::size_t count = std::min<std::size_t>(out.size(), data_.size() - offset);
            std::memcpy(out.data(), data_.data() + offset, count);
            return static_cast<int>(count);
        }
        if (done_) {
            return 0;
        }
        // 下载失败了；或者这一段被挪出了窗口、下载停了（还在读它的人不能一直干等）
        if (failed_ || cancel_) {
            return kFailed;
        }
        if (interrupted && interrupted()) {
            return kInterrupted;
        }
        cv_.wait_for(lock, kWaitSlice);
    }
}

// ============================================================================
// 预下载
// ============================================================================

SegmentPrefetcher::SegmentPrefetcher(std::vector<std::string> urls, std::size_t connections, std::size_t window,
                                     std::size_t cache_bytes)
    : urls_(std::move(urls)), window_(std::max<std::size_t>(window, 1)), cache_bytes_(cache_bytes) {
    for (std::size_t i = 0; i < urls_.size(); ++i) {
        index_.emplace(urls_[i], i);  // 同一个地址出现多次（极少见）时认第一次
    }
    for (std::size_t i = 0; i < std::max<std::size_t>(connections, 1); ++i) {
        threads_.emplace_back([this] { worker(); });
    }
    log_debug("分片预下载：{} 段，{} 个连接，最多提前 {} 段，下完的最多留 {} MB", urls_.size(), threads_.size(), window_,
              cache_bytes_ >> 20);
}

SegmentPrefetcher::~SegmentPrefetcher() {
    {
        const std::lock_guard lock(mutex_);
        stopping_ = true;
        for (auto& [index, buffer] : buffers_) {
            buffer->cancel_ = true;
        }
    }
    cv_.notify_all();
    for (std::thread& thread : threads_) {
        thread.join();
    }
}

std::optional<std::size_t> SegmentPrefetcher::index_of(std::string_view url) const {
    const auto it = index_.find(std::string(url));
    return it == index_.end() ? std::nullopt : std::optional<std::size_t>(it->second);
}

std::shared_ptr<SegmentBuffer> SegmentPrefetcher::open(std::size_t index) {
    std::shared_ptr<SegmentBuffer> result;
    {
        const std::lock_guard lock(mutex_);
        current_ = index;
        // 这一段下载失败过（FFmpeg 重试时会再来要）：丢掉，下面重新排一份
        const char* state = "要下载";
        if (const auto it = buffers_.find(index); it != buffers_.end()) {
            const std::shared_ptr<SegmentBuffer> old = it->second;  // 先拿住：解锁前不能让它析构
            bool failed = false;
            {
                const std::lock_guard buffer_lock(old->mutex_);
                failed = old->failed_;
                state = old->done_ ? "已在内存里" : "正在下";
            }
            if (failed) {
                buffers_.erase(it);
                state = "上次下载失败，重下";
            }
        }
        log_debug("FFmpeg 要第 {} 段（{}）", index, state);
        refill_locked();
        result = buffers_.at(index);
    }
    cv_.notify_all();
    return result;
}

void SegmentPrefetcher::skip(const std::vector<bool>& skip) {
    {
        const std::lock_guard lock(mutex_);
        skip_ = skip;
        skip_.resize(urls_.size(), false);
        refill_locked();  // 已经在下的广告段停掉，窗口往后补上正片
    }
    cv_.notify_all();
}

void SegmentPrefetcher::refill_locked() {
    // 窗口：当前这一段（FFmpeg 要了就得给，哪怕被标成跳过）+ 往后不跳过的，凑够 window_ 段
    std::vector<std::size_t> wanted;
    for (std::size_t i = current_; i < urls_.size() && wanted.size() < window_; ++i) {
        if (i == current_ || i >= skip_.size() || !skip_[i]) {
            wanted.push_back(i);
        }
    }
    // 窗口外的：下完了的留着当缓存（跳回来直接从内存拿），广告段除外；还没下完的（排着队、下到一半）停下来丢掉，
    // 把连接让给窗口里的（正在读的那一段由读的人自己拿着，不受影响）
    for (auto it = buffers_.begin(); it != buffers_.end();) {
        if (std::ranges::binary_search(wanted, it->first)) {
            ++it;
            continue;
        }
        bool done = false;
        {
            const std::lock_guard buffer_lock(it->second->mutex_);
            done = it->second->done_;
        }
        const bool is_ad = it->first < skip_.size() && skip_[it->first];
        if (done && !is_ad) {
            ++it;
            continue;
        }
        it->second->cancel_ = true;
        it->second->cv_.notify_all();
        it = buffers_.erase(it);
    }
    std::erase_if(queue_, [&](std::size_t i) { return !buffers_.contains(i); });
    // 窗口里还没排上的按顺序排上；当前这一段排最前面
    for (const std::size_t i : wanted) {
        if (!buffers_.contains(i)) {
            buffers_.emplace(i, std::make_shared<SegmentBuffer>());
            if (i == current_) {
                queue_.push_front(i);
            } else {
                queue_.push_back(i);
            }
        }
    }
    evict_locked(wanted);
}

void SegmentPrefetcher::evict_locked(const std::vector<std::size_t>& wanted) {
    struct Cached {
        std::size_t distance;  // 离当前段多远（往前往后都算）
        std::size_t index;
        std::size_t bytes;
    };
    std::size_t total = 0;
    std::vector<Cached> candidates;
    for (const auto& [index, buffer] : buffers_) {
        std::size_t bytes = 0;
        bool done = false;
        {
            const std::lock_guard buffer_lock(buffer->mutex_);
            bytes = buffer->data_.size();
            done = buffer->done_;
        }
        total += bytes;
        if (done && !std::ranges::binary_search(wanted, index)) {
            candidates.push_back({index > current_ ? index - current_ : current_ - index, index, bytes});
        }
    }
    if (total <= cache_bytes_) {
        return;
    }
    // 先丢最远的：往回拖、往前拖多半都是附近一小段
    std::ranges::sort(candidates, [](const Cached& a, const Cached& b) { return a.distance > b.distance; });
    for (const Cached& cached : candidates) {
        if (total <= cache_bytes_) {
            break;
        }
        buffers_.erase(cached.index);  // 下完了的，正在读它的人自己拿着 shared_ptr，不受影响
        total -= cached.bytes;
    }
}

void SegmentPrefetcher::worker() {
    while (true) {
        std::shared_ptr<SegmentBuffer> buffer;
        std::string url;
        {
            std::unique_lock lock(mutex_);
            cv_.wait(lock, [this] { return stopping_ || !queue_.empty(); });
            if (stopping_) {
                return;
            }
            const std::size_t index = queue_.front();
            queue_.pop_front();
            const auto it = buffers_.find(index);
            if (it == buffers_.end()) {
                continue;  // 排队时已经被挪出窗口了
            }
            buffer = it->second;
            url = urls_[index];
        }
        const auto started = std::chrono::steady_clock::now();
        download(url, *buffer);
        log_debug("分片 {} 下载结束：{} 字节，{} 毫秒{}", url.substr(url.rfind('/') + 1), buffer->data_.size(),
                  std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started).count(),
                  buffer->cancel_ ? "（中途不要了）" : "");
    }
}

void SegmentPrefetcher::download(const std::string& url, SegmentBuffer& buffer) {
    const DownloadInterrupt interrupt{&buffer.cancel_, &stopping_};
    std::vector<unsigned char> chunk(64 * 1024);
    for (int attempt = 1; attempt <= kMaxAttempts; ++attempt) {
        std::uint64_t have = 0;
        {
            const std::lock_guard lock(buffer.mutex_);
            have = buffer.data_.size();
        }
        AVDictionary* options = nullptr;
        av_dict_set(&options, "rw_timeout", kTimeoutUs, 0);
        av_dict_set(&options, "reconnect", "1", 0);
        if (have > 0) {
            av_dict_set_int(&options, "offset", static_cast<std::int64_t>(have), 0);  // 断了从断开的地方接着下
        }
        const AVIOInterruptCB callback{&download_interrupted, const_cast<DownloadInterrupt*>(&interrupt)};
        AVIOContext* io = nullptr;
        int ret = avio_open2(&io, url.c_str(), AVIO_FLAG_READ, &callback, &options);
        av_dict_free(&options);
        if (ret >= 0) {
            while (true) {
                ret = avio_read(io, chunk.data(), static_cast<int>(chunk.size()));
                if (ret <= 0) {
                    break;
                }
                count_received(static_cast<std::size_t>(ret));  // 网速统计（见 net_stats.h）
                const std::lock_guard lock(buffer.mutex_);
                buffer.data_.append(reinterpret_cast<const char*>(chunk.data()), static_cast<std::size_t>(ret));
                buffer.cv_.notify_all();
            }
            avio_closep(&io);
        }
        if (ret == AVERROR_EOF) {
            const std::lock_guard lock(buffer.mutex_);
            buffer.done_ = true;
            buffer.cv_.notify_all();
            return;
        }
        if (buffer.cancel_ || stopping_) {
            return;  // 不要了：读的人那边也不会再等它
        }
        log_debug("分片下载第 {} 次失败（{}）：{}", attempt, av::error_string(ret), redact_credentials(display_name(url)));
    }
    const std::lock_guard lock(buffer.mutex_);
    buffer.failed_ = true;
    buffer.cv_.notify_all();
}

}  // namespace mp
