#include "media/demuxer.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <format>
#include <iterator>
#include <limits>
#include <map>
#include <new>
#include <stdexcept>
#include <string_view>
#include <vector>

#include "core/byte_source.h"
#include "core/log.h"
#include "core/time_format.h"
#include "core/url.h"
#include "media/hls_ad_filter.h"
#include "media/net_stats.h"
#include "media/segment_prefetcher.h"
#include "mediaplayer/version.h"

namespace mp {

namespace {

// 网络读写超时：服务器 15 秒没有任何数据就报错，而不是永远卡住（单位微秒）
constexpr const char* kNetworkTimeoutUs = "15000000";
// HTTP 断线自动重连的最长等待间隔（秒）
constexpr const char* kReconnectDelayMaxSeconds = "5";
// HLS 的分片下载失败时重试几次（FFmpeg 默认 0 次：直接跳过这一段，画面会突然往后跳）
constexpr const char* kSegmentRetries = "3";


// 网络输入的打开选项。不认识的选项 FFmpeg 会原样留在字典里，不会报错，
// 所以 http 专用的重连选项对 rtmp/rtsp 等协议没有副作用。
void set_network_options(AVDictionary** options) {
    av_dict_set(options, "rw_timeout", kNetworkTimeoutUs, 0);
    av_dict_set(options, "reconnect", "1", 0);
    av_dict_set(options, "reconnect_streamed", "1", 0);
    // 不设 reconnect_on_network_error：它会让"首次连接失败"也反复重试，地址填错要等几十秒才报错
    av_dict_set(options, "reconnect_delay_max", kReconnectDelayMaxSeconds, 0);
    av_dict_set(options, "user_agent", std::format("{}/{}", kProjectName, kVersion).c_str(), 0);
    av_dict_set(options, "seg_max_retry", kSegmentRetries, 0);  // HLS 解复用器自己的选项，别的格式用不上
}

// 把打开失败的错误码翻译成用户看得懂的话（FFmpeg 的原文是英文，网络错误在 Windows 上还常常只有错误号）
std::string open_error_text(int err, bool network) {
    switch (err) {
        case AVERROR_HTTP_NOT_FOUND:
            return "服务器返回 404，地址不存在";
        case AVERROR_HTTP_FORBIDDEN:
            return "服务器返回 403，没有访问权限";
        case AVERROR_HTTP_UNAUTHORIZED:
            return "服务器返回 401，需要账号密码";
        case AVERROR_HTTP_BAD_REQUEST:
            return "服务器返回 400，请求无效";
        case AVERROR_HTTP_OTHER_4XX:
            return "服务器拒绝了请求（4xx）";
        case AVERROR_HTTP_SERVER_ERROR:
            return "服务器内部错误（5xx）";
        case AVERROR(ECONNREFUSED):
            return "连接被拒绝，对方没有在这个端口上提供服务";
        case AVERROR(ETIMEDOUT):
            return "连接超时，服务器没有响应";
        case AVERROR(ENETUNREACH):
        case AVERROR(EHOSTUNREACH):
            return "网络不可达";
        case AVERROR_PROTOCOL_NOT_FOUND:
            return "不支持这种协议";
        case AVERROR_INVALIDDATA:
            return network ? "无法识别的数据，这可能不是媒体地址（例如是网页）" : "无法识别的文件格式";
        case AVERROR(EIO):
            if (network) {
                return "网络读取失败（域名解析失败或连接中断）";
            }
            break;
        default:
            break;
    }
    return av::error_string(err);
}

}  // namespace

// 自定义数据源接到 FFmpeg 上：FFmpeg 要数据、要跳转、问总长度时回调这里。
// 数据源抛出的异常不能穿过 FFmpeg 的 C 代码，在这里接住，记下原因，返回错误码
struct Demuxer::CustomIo {
    static constexpr int kBufferSize = 64 * 1024;  // 和加密文件的块一样大：一次回调正好解一块

    std::shared_ptr<ByteSource> source;
    std::uint64_t position = 0;
    AVIOContext* avio = nullptr;
    std::string error;  // 数据源最近一次报的错（中文说明），打开失败时给用户看

    explicit CustomIo(std::shared_ptr<ByteSource> data) : source(std::move(data)) {
        auto* buffer = static_cast<unsigned char*>(av_malloc(kBufferSize));
        if (buffer == nullptr) {
            throw std::bad_alloc();
        }
        avio = avio_alloc_context(buffer, kBufferSize, 0, this, &CustomIo::read, nullptr, &CustomIo::seek);
        if (avio == nullptr) {
            av_free(buffer);
            throw std::bad_alloc();
        }
    }
    ~CustomIo() {
        // 缓冲区可能被 FFmpeg 换过，释放的是 avio 里现在那一块
        av_freep(&avio->buffer);
        avio_context_free(&avio);
    }
    CustomIo(const CustomIo&) = delete;
    CustomIo& operator=(const CustomIo&) = delete;

    static int read(void* opaque, std::uint8_t* buf, int size) {
        auto* self = static_cast<CustomIo*>(opaque);
        try {
            const std::size_t count =
                self->source->read_at(self->position, std::span<std::uint8_t>(buf, static_cast<std::size_t>(size)));
            if (count == 0) {
                return AVERROR_EOF;
            }
            self->position += count;
            return static_cast<int>(count);
        } catch (const std::exception& e) {
            if (self->error.empty()) {
                log_error("读取数据失败：{}", e.what());  // 同一个错误只记一次，FFmpeg 会反复重试
            }
            self->error = e.what();
            return AVERROR(EIO);
        }
    }

    static std::int64_t seek(void* opaque, std::int64_t offset, int whence) {
        auto* self = static_cast<CustomIo*>(opaque);
        // 问总长度时数据源可能才去准备（如去广告的播放列表要先联网），失败会抛异常：同样不能穿过 FFmpeg
        std::int64_t size = 0;
        try {
            size = static_cast<std::int64_t>(self->source->size());
        } catch (const std::exception& e) {
            if (self->error.empty()) {
                log_error("读取数据失败：{}", e.what());
            }
            self->error = e.what();
            return AVERROR(EIO);
        }
        std::int64_t target = 0;
        switch (whence & ~AVSEEK_FORCE) {
            case AVSEEK_SIZE:
                return size;  // FFmpeg 问总长度（算码率、跳到文件末尾读索引时要用）
            case SEEK_SET:
                target = offset;
                break;
            case SEEK_CUR:
                target = static_cast<std::int64_t>(self->position) + offset;
                break;
            case SEEK_END:
                target = size + offset;
                break;
            default:
                return AVERROR(EINVAL);
        }
        if (target < 0) {
            return AVERROR(EINVAL);
        }
        self->position = static_cast<std::uint64_t>(target);
        return target;
    }
};

// 直接打开的网络视频（mp4、mkv 这类一整个文件）：FFmpeg 自己读的话，拖进度条时扔掉已经读出来的数据、
// 按新位置重新发一个 Range 请求，拖回刚看过的地方也要重下。这里在中间垫一层：下过的内容按块留在内存里，
// 读的时候先看内存，没有才找服务器要（从需要的地方重新请求）。知道总长度时才用（直播流没有总长度）。
// 服务器不支持 Range 时 FFmpeg 自己往回跳会读到错位的数据（花屏、解码器报错退出），这里改成：
// 要的在后面就接着往后读，在前面而且已经不在内存里了就重新连、从头读过去——慢，但是对的
struct Demuxer::CachedHttpIo {
    static constexpr int kBufferSize = 64 * 1024;
    static constexpr std::uint64_t kBlockSize = 256 * 1024;      // 按块存：一块 256 KB
    static constexpr std::uint64_t kCacheBytes = 64ULL << 20;    // 最多留 64 MB，超了丢离当前位置最远的块

    AVIOContext* http = nullptr;   // FFmpeg 的 http 连接（真正去服务器读的）
    bool seekable = false;         // 服务器支持 Range：能直接从任意位置请求
    std::string url;               // 不支持 Range 时重新连要用
    AVDictionary* options = nullptr;  // 同上（打开时的选项：超时、重连、User-Agent）
    AVIOInterruptCB interrupt{};   // 同上（停止播放、跳转时打断）
    std::uint64_t http_pos = 0;    // http 连接现在读到文件的哪个位置（出过错为最大值：下次一定重新请求）
    std::uint64_t size = 0;        // 文件总长度
    std::uint64_t position = 0;    // FFmpeg 要读的位置
    std::map<std::uint64_t, std::vector<std::uint8_t>> blocks;  // 块号 → 内容（最后一块可能不满）
    std::uint64_t cached = 0;      // blocks 里一共多少字节
    int requests = 1;              // 向服务器发了几次请求（打开那次算一次），写日志用
    AVIOContext* avio = nullptr;   // 交给 FFmpeg 的那个
    UrlRefresher refresh;          // 地址会过期的（B 站）：重新请求被拒时换个新地址（见 renew）；别的为空

    CachedHttpIo(AVIOContext* opened, std::uint64_t total, std::string address, const AVDictionary* open_options,
                 AVIOInterruptCB interrupt_cb, UrlRefresher refresher)
        : http(opened),
          seekable((opened->seekable & AVIO_SEEKABLE_NORMAL) != 0),
          url(std::move(address)),
          interrupt(interrupt_cb),
          size(total),
          refresh(std::move(refresher)) {
        av_dict_copy(&options, open_options, 0);
        auto* buffer = static_cast<unsigned char*>(av_malloc(kBufferSize));
        if (buffer == nullptr) {
            throw std::bad_alloc();
        }
        avio = avio_alloc_context(buffer, kBufferSize, 0, this, &CachedHttpIo::read, nullptr, &CachedHttpIo::seek);
        if (avio == nullptr) {
            av_free(buffer);
            throw std::bad_alloc();
        }
    }
    ~CachedHttpIo() {
        log_debug("网络视频缓存：一共向服务器请求了 {} 次", requests);
        av_freep(&avio->buffer);
        avio_context_free(&avio);
        avio_closep(&http);
        av_dict_free(&options);
    }
    CachedHttpIo(const CachedHttpIo&) = delete;
    CachedHttpIo& operator=(const CachedHttpIo&) = delete;

    // 第 index 块：内存里有就直接给，没有就从服务器读进来。出错返回 FFmpeg 的错误码（被打断是 AVERROR_EXIT）
    int load(std::uint64_t index, const std::vector<std::uint8_t>** out) {
        if (const auto it = blocks.find(index); it != blocks.end()) {
            *out = &it->second;
            return 0;
        }
        const std::uint64_t start = index * kBlockSize;
        if (http_pos != start) {
            if (seekable) {
                // 不接着上次的地方读：让 http 从这里重新请求（拖进度条、mp4 的索引在文件末尾时会走到这里）
                std::int64_t ret = avio_seek(http, static_cast<std::int64_t>(start), SEEK_SET);
                if (ret < 0 && ret != AVERROR_EXIT && refresh) {
                    ret = renew(start);  // 被拒了多半是地址过期了（B 站两小时）：换个新地址从这里读
                }
                if (ret < 0) {
                    return static_cast<int>(ret);
                }
                http_pos = start;
                ++requests;
                log_debug("网络视频缓存：从 {:.1f} MB 处重新请求", static_cast<double>(start) / (1 << 20));
            } else {
                // 服务器不支持 Range：要的在前面（已经不在内存里了）就重新连、从头读；然后一直往后读到要的地方
                if (http_pos > start) {
                    if (const int ret = reopen(); ret < 0) {
                        return ret;
                    }
                }
                while (http_pos < start) {
                    if (const int ret = fetch(http_pos / kBlockSize, index); ret < 0) {
                        return ret;
                    }
                }
            }
        }
        if (const int ret = fetch(index, index); ret < 0) {
            return ret;
        }
        *out = &blocks.at(index);
        return 0;
    }

    // 从 http 连接现在的位置（正好是第 index 块的开头）读一整块存起来；内存里已经有了就只是往后读过去。
    // keep：正在要的那一块，丢块时不丢它
    int fetch(std::uint64_t index, std::uint64_t keep) {
        std::vector<std::uint8_t> data(static_cast<std::size_t>(std::min(kBlockSize, size - index * kBlockSize)));
        std::size_t filled = 0;
        bool renewed = false;  // 这一块已经换过一次地址了：再出错就是真出错，别来回换
        while (filled < data.size()) {
            const int got = avio_read(http, data.data() + filled, static_cast<int>(data.size() - filled));
            if (got < 0 && got != AVERROR_EXIT && refresh && seekable && !renewed) {
                // 读到一半断了，FFmpeg 自己重连时拿旧地址又被拒（地址过期了）：换个新地址从断的地方接着读
                renewed = true;
                if (renew(index * kBlockSize + filled) == 0) {
                    continue;
                }
            }
            if (got <= 0) {
                http_pos = std::numeric_limits<std::uint64_t>::max();  // 连接状态不明：下次一定重新请求
                return got == 0 ? AVERROR_EOF : got;
            }
            filled += static_cast<std::size_t>(got);
            count_received(static_cast<std::size_t>(got));  // 网速统计（见 net_stats.h）
        }
        http_pos = index * kBlockSize + filled;  // 调用时 http 正好在这一块开头（中途换过地址也一样算）
        if (!blocks.contains(index)) {
            cached += data.size();
            blocks.emplace(index, std::move(data));
            evict(keep);
        }
        return 0;
    }

    // 地址过期了：用 refresh 换个新地址，从文件的 start 处接着读。成功返回 0，http 的位置就是 start；
    // 失败返回 FFmpeg 的错误码（被打断是 AVERROR_EXIT）。
    // 新连接从头打开、再 avio_seek 过去，不用 http 的 offset 选项：那样 AVIOContext 自己记的位置从 0 算起、
    // 和文件里的真实位置差着 start，之后往前跳一小段时它会按自己的位置"往后读过去"，读到错位的数据
    int renew(std::uint64_t start) {
        const auto canceled = [this] { return interrupt.callback != nullptr && interrupt.callback(interrupt.opaque) != 0; };
        std::string fresh;
        try {
            fresh = refresh(canceled);
        } catch (const std::exception& e) {
            if (canceled()) {
                return AVERROR_EXIT;
            }
            log_warn("视频地址可能过期了，换新地址没成功：{}", e.what());
            return AVERROR(EIO);
        }
        avio_closep(&http);
        http_pos = std::numeric_limits<std::uint64_t>::max();
        AVDictionary* opts = nullptr;
        av_dict_copy(&opts, options, 0);
        int ret = avio_open2(&http, fresh.c_str(), AVIO_FLAG_READ, &interrupt, &opts);
        av_dict_free(&opts);
        if (ret >= 0 && start > 0) {
            const std::int64_t moved = avio_seek(http, static_cast<std::int64_t>(start), SEEK_SET);
            ret = moved < 0 ? static_cast<int>(moved) : 0;
        }
        if (ret < 0) {
            log_warn("视频地址换了新的，还是连不上：{}", av::error_string(ret));
            return ret;
        }
        url = std::move(fresh);
        http_pos = start;
        requests += 2;
        log_info("视频地址过期了，换了新地址，从 {:.1f} MB 处接着读", static_cast<double>(start) / (1 << 20));
        return 0;
    }

    // 不支持 Range 的服务器：关掉连接重新连，从文件开头读
    int reopen() {
        avio_closep(&http);
        AVDictionary* opts = nullptr;
        av_dict_copy(&opts, options, 0);
        const int ret = avio_open2(&http, url.c_str(), AVIO_FLAG_READ, &interrupt, &opts);
        av_dict_free(&opts);
        if (ret < 0) {
            http_pos = std::numeric_limits<std::uint64_t>::max();
            return ret;
        }
        http_pos = 0;
        ++requests;
        log_debug("网络视频缓存：服务器不支持按位置读，重新连上从头读");
        return 0;
    }

    // 超过 kCacheBytes 就从离 current 最远的块开始丢（current 本身不丢）
    void evict(std::uint64_t current) {
        while (cached > kCacheBytes && blocks.size() > 1) {
            const auto first = blocks.begin();
            const auto last = std::prev(blocks.end());
            const auto far = current - first->first > last->first - current ? first : last;
            if (far->first == current) {
                break;
            }
            cached -= far->second.size();
            blocks.erase(far);
        }
    }

    static int read(void* opaque, std::uint8_t* buf, int size) {
        auto* self = static_cast<CachedHttpIo*>(opaque);
        if (self->position >= self->size) {
            return AVERROR_EOF;
        }
        const std::vector<std::uint8_t>* block = nullptr;
        if (const int ret = self->load(self->position / kBlockSize, &block); ret < 0) {
            return ret;
        }
        const std::uint64_t offset = self->position % kBlockSize;
        const std::size_t count =
            std::min<std::size_t>(static_cast<std::size_t>(size), block->size() - static_cast<std::size_t>(offset));
        std::memcpy(buf, block->data() + offset, count);
        self->position += count;
        return static_cast<int>(count);
    }

    static std::int64_t seek(void* opaque, std::int64_t offset, int whence) {
        auto* self = static_cast<CachedHttpIo*>(opaque);
        std::int64_t target = 0;
        switch (whence & ~AVSEEK_FORCE) {
            case AVSEEK_SIZE:
                return static_cast<std::int64_t>(self->size);
            case SEEK_SET:
                target = offset;
                break;
            case SEEK_CUR:
                target = static_cast<std::int64_t>(self->position) + offset;
                break;
            case SEEK_END:
                target = static_cast<std::int64_t>(self->size) + offset;
                break;
            default:
                return AVERROR(EINVAL);
        }
        if (target < 0) {
            return AVERROR(EINVAL);
        }
        self->position = static_cast<std::uint64_t>(target);  // 只记位置，真要读时才看内存或者去请求
        return target;
    }
};

namespace {

// 值得垫一层内存缓存的网络地址：http(s)、不是 m3u8（HLS 的分片另有预下载）
bool cacheable_http_url(std::string_view url) {
    if (!url.starts_with("http://") && !url.starts_with("https://")) {
        return false;
    }
    std::string_view path = url.substr(0, url.find_first_of("?#"));
    return !(path.ends_with(".m3u8") || path.ends_with(".M3U8"));
}

}  // namespace

Demuxer::Demuxer(const std::string& url, std::shared_ptr<const std::atomic<bool>> cancel, UrlRefresher refresh)
    : cancel_(std::move(cancel)), network_(is_network_url(url)) {
    // 本地文件先自己查一下是否存在：Windows 上 FFmpeg 打开失败后会用 ANSI 编码重试一次，
    // 中文路径不存在时报的是 "Illegal byte sequence"，让人摸不着头脑
    if (!has_url_scheme(url)) {
        const std::u8string utf8(url.begin(), url.end());
        std::error_code ec;
        if (!std::filesystem::exists(std::filesystem::path(utf8), ec)) {
            throw std::runtime_error(std::format("文件不存在：{}", url));
        }
    }

    AVDictionary* options = nullptr;
    if (network_) {
        set_network_options(&options);
    }
    if (network_ && cacheable_http_url(url)) {
        // 先自己连上看看：知道总长度（直播流不知道）、又不是太小的文件（太小的多半是播放列表）才垫内存缓存；
        // 否则关掉这条连接，照旧交给 FFmpeg（多连一次，代价很小）。服务器支持不支持 Range 都行，见 CachedHttpIo
        constexpr std::int64_t kMinCachedSize = 4LL << 20;
        AVDictionary* http_options = nullptr;
        av_dict_copy(&http_options, options, 0);
        const AVIOInterruptCB interrupt{&Demuxer::interrupt_callback, this};
        AVIOContext* http = nullptr;
        const int ret = avio_open2(&http, url.c_str(), AVIO_FLAG_READ, &interrupt, &http_options);
        av_dict_free(&http_options);
        if (ret == AVERROR_EXIT) {
            av_dict_free(&options);
            throw std::runtime_error("已取消");
        }
        if (ret < 0) {
            av_dict_free(&options);
            throw std::runtime_error(std::format("连接失败：{}", open_error_text(ret, true)));
        }
        const std::int64_t total = avio_size(http);
        if (total >= kMinCachedSize) {
            http_io_ = std::make_unique<CachedHttpIo>(http, static_cast<std::uint64_t>(total), url, options, interrupt,
                                                      std::move(refresh));
            log_debug("网络视频走内存缓存：{:.1f} MB{}", static_cast<double>(total) / (1 << 20),
                      http_io_->seekable ? "" : "（服务器不支持按位置读，往回跳到内存里没有的地方要从头读）");
            open_input(url, http_io_->avio, options);
            return;
        }
        avio_closep(&http);
    }
    open_input(url, nullptr, options);
}

Demuxer::Demuxer(std::shared_ptr<ByteSource> source, const std::string& name,
                 std::shared_ptr<const std::atomic<bool>> cancel)
    : io_(std::make_unique<CustomIo>(source)), cancel_(std::move(cancel)), network_(source->is_network()) {
    AVDictionary* options = nullptr;
    if (network_) {
        // 列表在本机、分片在网上（去广告后的 m3u8）：分片失败照样重试
        av_dict_set(&options, "seg_max_retry", kSegmentRetries, 0);
    }
    open_input(name, io_->avio, options);
}

Demuxer::~Demuxer() = default;

void Demuxer::open_input(const std::string& url, AVIOContext* pb, AVDictionary* options) {
    // 先自己分配上下文，才能在 open 之前装上中断回调（网络流卡住时靠它退出）
    AVFormatContext* raw = avformat_alloc_context();
    if (raw == nullptr) {
        av_dict_free(&options);
        throw std::bad_alloc();
    }
    raw->interrupt_callback.callback = &Demuxer::interrupt_callback;
    raw->interrupt_callback.opaque = this;
    // 嵌套连接（HLS 分片）也要有超时和重连：从网址打开时 FFmpeg 会把播放列表那条连接的选项抄给分片，
    // 从自定义数据源打开（去广告后的列表）时没有可抄的，分片卡住就会一直等下去
    raw->opaque = this;
    default_io_open_ = raw->io_open;
    raw->io_open = &Demuxer::io_open;
    default_io_close2_ = raw->io_close2;
    raw->io_close2 = &Demuxer::io_close2;
    if (pb != nullptr) {
        // 自定义数据源：FFmpeg 不负责释放它（由 io_ 释放），url 只当文件名提示
        raw->pb = pb;
        raw->flags |= AVFMT_FLAG_CUSTOM_IO;
    }

    // 失败时 avformat_open_input 会自己释放 raw；options 里剩下的是没被用到的选项，一律释放
    const int ret = avformat_open_input(&raw, url.c_str(), nullptr, &options);
    av_dict_free(&options);
    if (ret == AVERROR_EXIT) {
        throw std::runtime_error("已取消");
    }
    if (ret < 0) {
        // 数据源自己报的错（如加密文件被改过）比 FFmpeg 的"输入输出错误"有用
        if (io_ && !io_->error.empty()) {
            throw std::runtime_error(io_->error);
        }
        throw std::runtime_error(std::format("{}：{}", network_ ? "连接失败" : "打开失败", open_error_text(ret, network_)));
    }
    ctx_.reset(raw);

    // 很多格式（如 TS、无头 mp3）要读一小段数据才知道流参数
    const int info = avformat_find_stream_info(ctx_.get(), nullptr);
    if (info < 0 && io_ && !io_->error.empty()) {
        throw std::runtime_error(io_->error);
    }
    av::check(info, "读取流信息");
}

// 从预下载的内存里读一个分片：只能顺序读（HLS 读分片本来就是顺序读），没下到的地方等着
// 分片是 AES-128 加密的（#EXT-X-KEY:METHOD=AES-128）时，FFmpeg 平时用它的 crypto 协议边下边解；
// 交给预下载后由这里解：CBC 模式，最后一块去掉 PKCS#7 填充
struct Demuxer::PrefetchedIo {
    static constexpr int kBufferSize = 64 * 1024;
    static constexpr std::size_t kBlock = 16;

    std::shared_ptr<SegmentBuffer> buffer;
    std::uint64_t position = 0;  // 从预下载的内容里读到哪了（加密时是密文的位置）
    Demuxer* demuxer = nullptr;
    // 加密的分片：解密器、当前 IV（CBC 每解一块就往后滚）、攒着还没解的密文、解好还没交出去的明文
    AVAES* aes = nullptr;
    std::uint8_t iv[kBlock]{};
    std::vector<std::uint8_t> cipher;
    std::vector<std::uint8_t> plain;
    std::size_t plain_pos = 0;
    bool ended = false;

    ~PrefetchedIo() { av_free(aes); }

    // 从预下载的内容里接着读一段（原样，加密的就是密文）
    int read_raw(std::uint8_t* buf, int size) {
        const int got = buffer->read(position, std::span<std::uint8_t>(buf, static_cast<std::size_t>(size)),
                                     [this] { return Demuxer::interrupt_callback(demuxer) != 0; });
        if (got > 0) {
            position += static_cast<std::uint64_t>(got);
        }
        return got;
    }

    // 解密 cipher 开头的 bytes 字节（整块）放进 plain
    void decrypt(std::size_t bytes) {
        plain.resize(bytes);
        plain_pos = 0;
        av_aes_crypt(aes, plain.data(), cipher.data(), static_cast<int>(bytes / kBlock), iv, 1);
        cipher.erase(cipher.begin(), cipher.begin() + static_cast<std::ptrdiff_t>(bytes));
    }

    static int error_code(int got) { return got == SegmentBuffer::kInterrupted ? AVERROR_EXIT : AVERROR(EIO); }

    static int read(void* opaque, std::uint8_t* buf, int size) {
        auto* self = static_cast<PrefetchedIo*>(opaque);
        if (self->aes == nullptr) {
            const int got = self->read_raw(buf, size);
            return got > 0 ? got : (got == 0 ? AVERROR_EOF : error_code(got));
        }
        while (self->plain_pos == self->plain.size()) {
            if (self->ended) {
                return AVERROR_EOF;
            }
            std::uint8_t chunk[kBufferSize];
            const int got = self->read_raw(chunk, kBufferSize);
            if (got < 0) {
                return error_code(got);
            }
            if (got > 0) {
                self->cipher.insert(self->cipher.end(), chunk, chunk + got);
                // 最后一块先留着：要等确定是结尾了才知道要不要去填充
                const std::size_t blocks = self->cipher.size() / kBlock;
                if (blocks > 1) {
                    self->decrypt((blocks - 1) * kBlock);
                }
                continue;
            }
            // 下完了：剩下的必须是整块，解完去掉 PKCS#7 填充（最后一个字节是填了几个，1~16）
            self->ended = true;
            if (self->cipher.size() % kBlock != 0) {
                return AVERROR_INVALIDDATA;
            }
            self->decrypt(self->cipher.size());
            if (!self->plain.empty()) {
                const std::uint8_t pad = self->plain.back();
                if (pad >= 1 && pad <= kBlock && pad <= self->plain.size()) {
                    self->plain.resize(self->plain.size() - pad);
                }
            }
        }
        const std::size_t count = std::min(static_cast<std::size_t>(size), self->plain.size() - self->plain_pos);
        std::memcpy(buf, self->plain.data() + self->plain_pos, count);
        self->plain_pos += count;
        return static_cast<int>(count);
    }
};

// 十六进制的 16 字节（hls 传给 crypto 协议的 key、iv）
static bool parse_hex16(const char* text, std::uint8_t (&out)[16]) {
    if (text == nullptr || std::strlen(text) != 32) {
        return false;
    }
    for (std::size_t i = 0; i < 16; ++i) {
        unsigned value = 0;
        if (std::sscanf(text + i * 2, "%2x", &value) != 1) {
            return false;
        }
        out[i] = static_cast<std::uint8_t>(value);
    }
    return true;
}

SegmentPrefetcher* Demuxer::segment_prefetcher() {
    if (!prefetcher_checked_) {
        prefetcher_checked_ = true;
        // 只有去广告后的 m3u8 知道全部分片地址；这时播放列表已经读完（FFmpeg 读完列表才会开分片）
        if (const auto* filter = io_ ? dynamic_cast<const HlsAdFilter*>(io_->source.get()) : nullptr) {
            prefetcher_ = filter->prefetcher();
        }
    }
    return prefetcher_.get();
}

int Demuxer::io_open(AVFormatContext* s, AVIOContext** pb, const char* url, int flags, AVDictionary** options) {
    auto* self = static_cast<Demuxer*>(s->opaque);
    if (!self->network_ || url == nullptr || !is_network_url(url)) {
        return self->default_io_open_(s, pb, url, flags, options);
    }
    // 被打断了（停止播放、有跳转在排队）就不再打开新的分片。FFmpeg 的 HLS 把"读一段时被打断"当成这段读完了，
    // 接着打开下一段；预下载的分片打开时不联网、不会自己发现被打断，不拦的话它会一段接一段空跑到片尾
    // （预下载窗口也跟着跑到片尾，内存里留着的分片被当成"离得远"丢掉）。拦下以后 FFmpeg 马上返回 AVERROR_EXIT
    if (interrupt_callback(self) != 0) {
        return AVERROR_EXIT;
    }
    // 列表里的分片：交给预下载（几个连接同时下），FFmpeg 从内存里读。
    // 加密的分片 FFmpeg 打开的是 "crypto+原地址"，并在选项里给 key、iv：按原地址取，由这里解密
    std::string_view target(url);
    const bool encrypted = target.starts_with("crypto+") || target.starts_with("crypto:");
    if (encrypted) {
        target.remove_prefix(7);
    }
    std::uint8_t key[16]{};
    std::uint8_t iv[16]{};
    auto option = [options](const char* name) -> const char* {
        const AVDictionaryEntry* entry =
            options != nullptr && *options != nullptr ? av_dict_get(*options, name, nullptr, 0) : nullptr;
        return entry != nullptr ? entry->value : nullptr;
    };
    const bool have_key = encrypted && parse_hex16(option("key"), key) && parse_hex16(option("iv"), iv);
    SegmentPrefetcher* prefetcher =
        (flags & AVIO_FLAG_WRITE) || (encrypted && !have_key) ? nullptr : self->segment_prefetcher();
    if (prefetcher != nullptr) {
        if (const std::optional<std::size_t> index = prefetcher->index_of(target)) {
            auto* io = new PrefetchedIo{prefetcher->open(*index), 0, self};
            if (encrypted) {
                io->aes = av_aes_alloc();
                if (io->aes == nullptr || av_aes_init(io->aes, key, 128, 1) < 0) {
                    delete io;
                    return AVERROR(ENOMEM);
                }
                std::memcpy(io->iv, iv, sizeof(iv));
            }
            auto* buffer = static_cast<unsigned char*>(av_malloc(PrefetchedIo::kBufferSize));
            AVIOContext* context = buffer != nullptr ? avio_alloc_context(buffer, PrefetchedIo::kBufferSize, 0, io,
                                                                          &PrefetchedIo::read, nullptr, nullptr)
                                                     : nullptr;
            if (context == nullptr) {
                av_free(buffer);
                delete io;
                return AVERROR(ENOMEM);
            }
            *pb = context;
            return 0;
        }
    }
    AVDictionary* local = nullptr;
    AVDictionary** opts = options != nullptr ? options : &local;
    // 不覆盖已经有的：从网址打开时 FFmpeg 抄过来的是一样的值
    av_dict_set(opts, "rw_timeout", kNetworkTimeoutUs, AV_DICT_DONT_OVERWRITE);
    av_dict_set(opts, "reconnect", "1", AV_DICT_DONT_OVERWRITE);
    av_dict_set(opts, "reconnect_delay_max", kReconnectDelayMaxSeconds, AV_DICT_DONT_OVERWRITE);
    const int ret = self->default_io_open_(s, pb, url, flags, opts);
    av_dict_free(&local);
    return ret;
}

int Demuxer::io_close2(AVFormatContext* s, AVIOContext* pb) {
    auto* self = static_cast<Demuxer*>(s->opaque);
    if (pb != nullptr && pb->read_packet == &PrefetchedIo::read) {
        // 自己建的：opaque 是 PrefetchedIo，不能交给 FFmpeg 的 avio_close（它会把 opaque 当 URLContext 关）
        delete static_cast<PrefetchedIo*>(pb->opaque);
        av_freep(&pb->buffer);
        avio_context_free(&pb);
        return 0;
    }
    return self->default_io_close2_(s, pb);
}

int Demuxer::interrupt_callback(void* opaque) {
    const auto* self = static_cast<const Demuxer*>(opaque);
    const bool canceled = self->cancel_ && self->cancel_->load(std::memory_order_relaxed);
    return canceled || self->interrupted_.load(std::memory_order_relaxed) ||
                   self->seek_interrupted_.load(std::memory_order_relaxed)
               ? 1
               : 0;
}

void Demuxer::select_streams(bool want_audio, bool want_video) {
    AVFormatContext* ctx = ctx_.get();
    video_index_ = want_video ? av_find_best_stream(ctx, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0) : -1;
    // 以视频流为"相关流"挑音频，多节目的 TS 里能挑到同一个节目的音轨
    audio_index_ =
        want_audio ? av_find_best_stream(ctx, AVMEDIA_TYPE_AUDIO, -1, video_index_, nullptr, 0) : -1;
    // av_find_best_stream 失败返回负的错误码，统一成 -1
    video_index_ = video_index_ < 0 ? -1 : video_index_;
    audio_index_ = audio_index_ < 0 ? -1 : audio_index_;

    for (unsigned i = 0; i < ctx->nb_streams; ++i) {
        const auto index = static_cast<int>(i);
        const bool selected = index == audio_index_ || index == video_index_;
        ctx->streams[i]->discard = selected ? AVDISCARD_DEFAULT : AVDISCARD_ALL;
    }
}

AVStream* Demuxer::stream(int index) const {
    if (index < 0 || static_cast<unsigned>(index) >= ctx_->nb_streams) {
        return nullptr;
    }
    return ctx_->streams[index];
}

bool Demuxer::video_is_cover_art() const {
    const AVStream* st = stream(video_index_);
    return st != nullptr && (st->disposition & AV_DISPOSITION_ATTACHED_PIC) != 0;
}

av::PacketPtr Demuxer::clone_cover_art() const {
    const AVStream* st = stream(video_index_);
    if (st == nullptr || !video_is_cover_art()) {
        return nullptr;
    }
    return av::PacketPtr(av_packet_clone(&st->attached_pic));
}

double Demuxer::duration_seconds() const {
    if (ctx_->duration == AV_NOPTS_VALUE || ctx_->duration <= 0) {
        return std::numeric_limits<double>::quiet_NaN();
    }
    return static_cast<double>(ctx_->duration) / AV_TIME_BASE;
}

double Demuxer::start_seconds() const {
    if (ctx_->start_time == AV_NOPTS_VALUE) {
        return 0.0;
    }
    return static_cast<double>(ctx_->start_time) / AV_TIME_BASE;
}

bool Demuxer::seekable() const {
    // 不看 AVIOContext 的 seekable 标志：HLS 点播的播放列表虽然不能按字节跳，但能按时间跳。
    // 时长已知就允许尝试，真跳不了 seek() 会返回错误，播放器只打警告不影响播放。
    const double duration = duration_seconds();
    return std::isfinite(duration) && duration > 0.0;
}

std::string Demuxer::metadata(const char* key) const {
    const AVDictionaryEntry* entry = av_dict_get(ctx_->metadata, key, nullptr, 0);
    return entry != nullptr ? entry->value : std::string();
}

std::string Demuxer::format_name() const {
    const AVInputFormat* format = ctx_->iformat;
    return format->long_name != nullptr ? format->long_name : format->name;
}

std::int64_t Demuxer::bit_rate() const { return ctx_->bit_rate > 0 ? ctx_->bit_rate : 0; }

int Demuxer::read(AVPacket* packet) { return av_read_frame(ctx_.get(), packet); }

bool Demuxer::io_error() const { return ctx_->pb != nullptr && ctx_->pb->error != 0; }

int Demuxer::seek(double target, double min, double max) {
    auto to_ts = [](double seconds) -> int64_t {
        if (std::isinf(seconds)) {
            return seconds < 0 ? std::numeric_limits<int64_t>::min()
                               : std::numeric_limits<int64_t>::max();
        }
        return static_cast<int64_t>(seconds * AV_TIME_BASE);
    };
    // stream_index = -1 时时间单位是 AV_TIME_BASE，FFmpeg 会自己换算到默认流
    return avformat_seek_file(ctx_.get(), -1, to_ts(min), to_ts(target), to_ts(max), 0);
}

std::string Demuxer::describe() const {
    std::string text = std::format("格式 {}，时长 {}", ctx_->iformat->long_name,
                                   format_duration(duration_seconds()));
    auto append = [&](const char* kind, int index) {
        const AVStream* st = stream(index);
        if (st == nullptr) {
            return;
        }
        const AVCodecParameters* par = st->codecpar;
        text += std::format("\n  {} #{}: {}", kind, index, avcodec_get_name(par->codec_id));
        if (par->codec_type == AVMEDIA_TYPE_VIDEO) {
            text += std::format(" {}x{}", par->width, par->height);
        } else {
            text += std::format(" {} Hz {} 声道", par->sample_rate, par->ch_layout.nb_channels);
        }
    };
    append(video_is_cover_art() ? "封面" : "视频", video_index_);
    append("音频", audio_index_);
    return text;
}

}  // namespace mp
