#include "media/hls_ad_filter.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <deque>
#include <format>
#include <map>
#include <stdexcept>
#include <thread>
#include <vector>

#include "core/hls_ads.h"
#include "core/log.h"
#include "core/url.h"
#include "ffmpeg/av.h"
#include "media/segment_prefetcher.h"

namespace mp {

namespace {

using SteadyClock = std::chrono::steady_clock;

constexpr std::size_t kMaxPlaylistBytes = 8 * 1024 * 1024;  // 播放列表最大 8 MB（几千个分片也就几百 KB）
constexpr const char* kPlaylistTimeoutUs = "10000000";      // 下载播放列表：10 秒没数据就算失败（微秒）
constexpr std::chrono::milliseconds kPlaylistBudget{10000};  // 界面层下载器下载播放列表最多等 10 秒
// 读分片开头拿时间戳：只要前 4 KB（按 Range 请求，服务器只发这么多）。实测各家第一个时间戳都在第 576 字节
// （PAT、PMT 两个包之后）。CDN 按连接限速，几十个分片一起读时少读一点快很多；前面塞了大图片读不到的当正片
constexpr std::size_t kProbeBytes = 4 * 1024;
constexpr const char* kProbeTimeoutUs = "3000000";  // 单个分片 3 秒没数据就不等了，当正片
constexpr std::size_t kProbeThreads = 12;           // 同时读几个分片：如意资源一集有 69 个断点
// 读时间戳最多花这么久：到点还没读完的段落一律当正片，先播起来要紧（顶多漏掉几处广告）
constexpr auto kProbeBudget = std::chrono::seconds(5);
// 分片预下载：同时开 6 个连接（实测 4 个连接比 1 个快近 3 倍；有的 CDN 会让个别连接卡住，多开几个，
// 卡住的那个在重连时别的照常在下），从当前段起最多提前下 8 段
constexpr std::size_t kPrefetchConnections = 6;
constexpr std::size_t kPrefetchWindow = 8;
// 下完的分片在内存里最多留 64 MB（2～5 Mbps 的片子约 2～4 分钟）：拖进度条跳回附近或已缓存位置直接从内存拿，
// 又避免单集视频在内存里堆积几百 MB。关掉这一集即释放
constexpr std::size_t kPrefetchCacheBytes = 64ULL << 20;
constexpr std::size_t kCacheEntries = 16;  // 记住最近几集的结果：同一集再打开（换集回来、续播）不用再读一遍

// 界面层给的下载器从哪来（见 HlsAdFilter::set_http_factory），程序启动时设一次
HlsAdFilter::HttpBatchFactory& http_factory() {
    static HlsAdFilter::HttpBatchFactory factory;
    return factory;
}

// 下载被打断的条件：用户取消，或者过了截止时间
struct Interrupt {
    const std::atomic<bool>* cancel = nullptr;
    SteadyClock::time_point deadline = SteadyClock::time_point::max();
};

int interrupted(void* opaque) {
    const auto* state = static_cast<const Interrupt*>(opaque);
    if (state->cancel != nullptr && state->cancel->load(std::memory_order_relaxed)) {
        return 1;
    }
    return SteadyClock::now() > state->deadline ? 1 : 0;
}

// 用 FFmpeg 自己的 http 读一个地址的开头 max_bytes 字节（和播放走同一套网络栈：代理、TLS 都一样）。
// range 为真时按 Range 请求只要这么多（读分片开头用），服务器不认 Range 也没关系，读够了就断开
std::string fetch(const std::string& url, std::size_t max_bytes, const Interrupt& interrupt, const char* timeout_us,
                  bool range) {
    AVDictionary* options = nullptr;
    av_dict_set(&options, "rw_timeout", timeout_us, 0);
    av_dict_set(&options, "reconnect", "1", 0);
    if (range) {
        av_dict_set_int(&options, "end_offset", static_cast<std::int64_t>(max_bytes), 0);
    }
    const AVIOInterruptCB callback{&interrupted, const_cast<Interrupt*>(&interrupt)};
    AVIOContext* io = nullptr;
    const int ret = avio_open2(&io, url.c_str(), AVIO_FLAG_READ, &callback, &options);
    av_dict_free(&options);
    if (ret < 0) {
        throw std::runtime_error(std::format("取不到播放列表：{}", av::error_string(ret)));
    }
    std::string data;
    std::vector<unsigned char> buffer(64 * 1024);
    while (data.size() < max_bytes) {
        const int want = static_cast<int>(std::min(buffer.size(), max_bytes - data.size()));
        const int got = avio_read(io, buffer.data(), want);
        if (got <= 0) {
            break;  // 读完了（AVERROR_EOF）或者出错：有多少用多少
        }
        data.append(reinterpret_cast<const char*>(buffer.data()), static_cast<std::size_t>(got));
    }
    avio_closep(&io);
    return data;
}

// 读一个分片开头的时间戳；读不到（网络错、超时、不是 TS）返回空，当正片处理
std::optional<double> probe_pts(const std::string& url, const Interrupt& interrupt) {
    try {
        const std::string head = fetch(url, kProbeBytes, interrupt, kProbeTimeoutUs, true);
        return ts_first_pts(std::span(reinterpret_cast<const std::uint8_t*>(head.data()), head.size()));
    } catch (const std::exception&) {
        return std::nullopt;
    }
}

void probe_runs_ffmpeg(const HlsPlaylist& playlist, std::vector<HlsRun>& runs, const std::atomic<bool>* cancel);

// 下载整个播放列表：有界面层的下载器就用它（和后面读各段开头共用连接）；它没拿到再用 FFmpeg 的
// http 下一遍（FFmpeg 那边出错时能说出具体原因，如 403、404）
std::string fetch_playlist(const std::string& url, HttpBatch* http, const Interrupt& interrupt) {
    if (http != nullptr) {
        std::vector<std::string> got = http->fetch({url}, kMaxPlaylistBytes, kPlaylistBudget, interrupt.cancel);
        if (!got.empty() && !got.front().empty()) {
            return std::move(got.front());
        }
    }
    return fetch(url, kMaxPlaylistBytes, interrupt, kPlaylistTimeoutUs, false);
}

// 每个段落第一个分片的时间戳。界面层给了下载器（HTTP/2）就交给它一次读完；
// 否则 kProbeThreads 个线程一起读，谁空了谁接着拿下一个，慢的不挡快的。
// 到了 kProbeBudget 还没读完的就不读了（结果留空，当正片）
void probe_runs(const HlsPlaylist& playlist, std::vector<HlsRun>& runs, HttpBatch* http,
                const std::atomic<bool>* cancel) {
    if (http != nullptr) {
        std::vector<std::string> urls;
        for (const HlsRun& run : runs) {
            urls.push_back(playlist.segments[run.first].uri);
        }
        const std::vector<std::string> heads = http->fetch(
            urls, kProbeBytes, std::chrono::duration_cast<std::chrono::milliseconds>(kProbeBudget), cancel);
        for (std::size_t r = 0; r < runs.size() && r < heads.size(); ++r) {
            if (!heads[r].empty()) {
                runs[r].pts = ts_first_pts(std::span(reinterpret_cast<const std::uint8_t*>(heads[r].data()),
                                                     heads[r].size()));
            }
        }
    } else {
        probe_runs_ffmpeg(playlist, runs, cancel);
    }
    const std::size_t probed = std::ranges::count_if(runs, [](const HlsRun& run) { return run.pts.has_value(); });
    if (probed < runs.size()) {
        log_info("插播广告检查：{} 个段落里 {} 个没读到时间戳（超时或读不了），当正片处理", runs.size(),
                 runs.size() - probed);
    }
}

// 没有界面层的实现时：用 FFmpeg 的 http 多开几个线程一起读
void probe_runs_ffmpeg(const HlsPlaylist& playlist, std::vector<HlsRun>& runs, const std::atomic<bool>* cancel) {
    const Interrupt interrupt{cancel, SteadyClock::now() + kProbeBudget};
    std::atomic<std::size_t> next{0};
    auto worker = [&] {
        while (true) {
            const std::size_t r = next.fetch_add(1);
            if (r >= runs.size() || interrupted(const_cast<Interrupt*>(&interrupt)) != 0) {
                return;
            }
            const auto started = SteadyClock::now();
            runs[r].pts = probe_pts(playlist.segments[runs[r].first].uri, interrupt);
            log_debug("读段落 {} 的时间戳：{}，{} 毫秒", r, runs[r].pts ? std::format("{:.2f}", *runs[r].pts) : "没读到",
                      std::chrono::duration_cast<std::chrono::milliseconds>(SteadyClock::now() - started).count());
        }
    };
    std::vector<std::jthread> threads;
    for (std::size_t i = 0; i < std::min(kProbeThreads, runs.size()); ++i) {
        threads.emplace_back(worker);
    }
    threads.clear();  // 等全部做完（jthread 析构时 join）
}

// 最近处理过的几集：地址 → 生成好的播放列表和去掉了多少
struct CachedResult {
    std::string playlist;
    std::vector<std::string> segment_urls;
    int removed_count = 0;
    double removed_seconds = 0.0;
};
std::mutex g_cache_mutex;
std::map<std::string, CachedResult> g_cache;
std::deque<std::string> g_cache_order;  // 先进先出，超过 kCacheEntries 条就删最早的

std::optional<CachedResult> cached(const std::string& url) {
    const std::lock_guard lock(g_cache_mutex);
    const auto it = g_cache.find(url);
    return it == g_cache.end() ? std::nullopt : std::optional<CachedResult>(it->second);
}

void remember(const std::string& url, CachedResult result) {
    const std::lock_guard lock(g_cache_mutex);
    if (g_cache.insert_or_assign(url, std::move(result)).second) {
        g_cache_order.push_back(url);
    }
    while (g_cache_order.size() > kCacheEntries) {
        g_cache.erase(g_cache_order.front());
        g_cache_order.pop_front();
    }
}

}  // namespace

HlsAdFilter::HlsAdFilter(std::string url, std::shared_ptr<const std::atomic<bool>> cancel)
    : url_(std::move(url)), cancel_(std::move(cancel)) {}

void HlsAdFilter::set_http_factory(HttpBatchFactory factory) { http_factory() = std::move(factory); }

std::uint64_t HlsAdFilter::size() const {
    std::call_once(once_, [this] { prepare(); });
    return playlist_.size();
}

std::size_t HlsAdFilter::read_at(std::uint64_t offset, std::span<std::uint8_t> buffer) {
    std::call_once(once_, [this] { prepare(); });
    if (offset >= playlist_.size()) {
        return 0;
    }
    const std::size_t count = std::min<std::size_t>(buffer.size(), playlist_.size() - offset);
    std::memcpy(buffer.data(), playlist_.data() + offset, count);
    return count;
}

std::shared_ptr<SegmentPrefetcher> HlsAdFilter::prefetcher() const {
    // 只在 FFmpeg 读完播放列表之后才会来要（打开分片时），那时已经准备好了；没准备好时是空的
    return prefetcher_;
}

int HlsAdFilter::removed_count() const {
    const std::lock_guard lock(mutex_);
    return removed_count_;
}

double HlsAdFilter::removed_seconds() const {
    const std::lock_guard lock(mutex_);
    return removed_seconds_;
}

void HlsAdFilter::prepare() const {
    // 这一集最近处理过：直接用（换集回来、续播、打不开重试都不用再联网读一遍）
    if (const std::optional<CachedResult> hit = cached(url_)) {
        playlist_ = hit->playlist;
        if (hit->segment_urls.size() > 1) {
            prefetcher_ = std::make_shared<SegmentPrefetcher>(hit->segment_urls, kPrefetchConnections, kPrefetchWindow,
                                                              kPrefetchCacheBytes);
            prefetcher_->open(0);  // 先下起来：FFmpeg 读完列表马上就要第一段
        }
        const std::lock_guard lock(mutex_);
        removed_count_ = hit->removed_count;
        removed_seconds_ = hit->removed_seconds;
        return;
    }
    const Interrupt interrupt{cancel_.get()};
    // 这一次打开要发的请求（播放列表、各段开头）共用一个下载器：同一个 CDN 只握一次手
    const std::unique_ptr<HttpBatch> http = http_factory() ? http_factory()() : nullptr;
    const auto fetch_started = SteadyClock::now();
    std::string base = url_;
    std::string text = fetch_playlist(base, http.get(), interrupt);
    std::optional<HlsPlaylist> playlist = parse_hls_playlist(text, base);
    if (playlist && playlist->is_master && !playlist->variants.empty()) {
        // 主列表：挑码率最高的那一档（采集站一般只有一档）
        const auto best = std::ranges::max_element(playlist->variants, {}, &HlsVariant::bandwidth);
        base = best->uri;
        text = fetch_playlist(base, http.get(), interrupt);
        playlist = parse_hls_playlist(text, base);
    }
    if (!playlist || playlist->is_master) {
        throw std::runtime_error("返回的不是能播放的 m3u8 播放列表");
    }
    log_debug("下载播放列表用了 {} 毫秒",
              std::chrono::duration_cast<std::chrono::milliseconds>(SteadyClock::now() - fetch_started).count());
    // 拿到列表就开始下第一段（和下面读时间戳同时进行）。分片带字节范围的不预下载
    const bool byte_ranges = std::ranges::any_of(playlist->segments, [](const HlsSegment& segment) {
        return std::ranges::any_of(segment.tags,
                                   [](const std::string& tag) { return tag.starts_with("#EXT-X-BYTERANGE"); });
    });
    if (!byte_ranges && playlist->segments.size() > 1) {
        std::vector<std::string> all;
        for (const HlsSegment& segment : playlist->segments) {
            all.push_back(segment.uri);
        }
        prefetcher_ = std::make_shared<SegmentPrefetcher>(std::move(all), kPrefetchConnections, kPrefetchWindow,
                                                          kPrefetchCacheBytes);
        prefetcher_->open(0);
    }
    std::vector<HlsRun> runs = hls_runs(*playlist);
    std::vector<bool> ads(runs.size(), false);
    // 直播（没有结尾标记）、加密的分片（读不出时间戳）、没有断点的：不用判断，原样交出
    if (playlist->endlist && !playlist->encrypted && runs.size() >= 2) {
        const auto started = SteadyClock::now();
        probe_runs(*playlist, runs, http.get(), cancel_.get());
        if (cancel_ != nullptr && cancel_->load()) {
            throw std::runtime_error("已取消");
        }
        ads = hls_ad_runs(runs);
        log_info("插播广告检查：{} 个段落，用了 {} 毫秒", runs.size(),
                  std::chrono::duration_cast<std::chrono::milliseconds>(SteadyClock::now() - started).count());
    }
    CachedResult result;
    for (std::size_t r = 0; r < runs.size(); ++r) {
        if (ads[r]) {
            ++result.removed_count;
            result.removed_seconds += runs[r].duration;
        }
    }
    if (result.removed_count > 0) {
        log_info("去掉了 {} 处插播广告，共 {:.0f} 秒：{}", result.removed_count, result.removed_seconds,
                 redact_credentials(display_name(url_)));
    }
    result.playlist = build_hls_playlist(*playlist, runs, ads);
    // 预下载：广告段标成不下；记下去掉广告后要播的分片地址（下次同一集从缓存打开时用）
    if (prefetcher_) {
        std::vector<bool> skip(playlist->segments.size(), false);
        for (std::size_t r = 0; r < runs.size(); ++r) {
            for (std::size_t i = runs[r].first; i < runs[r].first + runs[r].count; ++i) {
                skip[i] = ads[r];
                if (!ads[r]) {
                    result.segment_urls.push_back(playlist->segments[i].uri);
                }
            }
        }
        prefetcher_->skip(skip);
    }
    playlist_ = result.playlist;
    {
        const std::lock_guard lock(mutex_);
        removed_count_ = result.removed_count;
        removed_seconds_ = result.removed_seconds;
    }
    remember(url_, std::move(result));
}

}  // namespace mp
