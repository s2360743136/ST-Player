#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

#include "ffmpeg/av.h"

namespace mp {

class ByteSource;
class SegmentPrefetcher;

// 解封装：打开文件或网络地址，挑出要播放的音视频流，按顺序读出数据包。
// 只在读线程里使用（interrupt() 例外，可在任意线程调用）。
class Demuxer {
public:
    // 地址过期后换新地址（见 SessionOptions::resolve）：参数是"要不要放弃"，返回新地址，拿不到抛 std::runtime_error
    using UrlRefresher = std::function<std::string(const std::function<bool()>& canceled)>;

    // 打开失败抛 av::Error / std::runtime_error。
    // cancel 是外部取消标志（可为空）：置位后正在进行的网络读写会尽快以失败返回，
    // 用于用户在"正在打开"时按取消。
    // refresh（可为空）：地址会过期的网络视频（B 站的视频地址两小时后失效）。播放中途重新请求被拒时用它换个新地址、
    // 从原来的位置接着读，不然拖进度条、断线重连都会失败，播放器当成放完了
    explicit Demuxer(const std::string& url, std::shared_ptr<const std::atomic<bool>> cancel = nullptr,
                     UrlRefresher refresh = {});
    // 从程序提供的数据源打开（加密文件边读边解密，明文不落盘）。
    // name 是原来的文件名（如 "电影.mp4"）：只用来帮 FFmpeg 按扩展名判断格式，不会去打开这个文件
    Demuxer(std::shared_ptr<ByteSource> source, const std::string& name,
            std::shared_ptr<const std::atomic<bool>> cancel = nullptr);
    ~Demuxer();

    // interrupt 回调里保存了 this，不能拷贝也不能移动
    Demuxer(const Demuxer&) = delete;
    Demuxer& operator=(const Demuxer&) = delete;

    // 按开关选择流，未选中的流设为 AVDISCARD_ALL，读包时 FFmpeg 直接跳过
    void select_streams(bool want_audio, bool want_video);

    [[nodiscard]] int audio_index() const noexcept { return audio_index_; }
    [[nodiscard]] int video_index() const noexcept { return video_index_; }
    [[nodiscard]] AVStream* stream(int index) const;

    // 视频流其实是音乐文件里的专辑封面（只有一张图）
    [[nodiscard]] bool video_is_cover_art() const;
    // 封面图那唯一的数据包的拷贝，每次 seek 后都要重新送给解码器
    [[nodiscard]] av::PacketPtr clone_cover_art() const;

    [[nodiscard]] double duration_seconds() const;  // 未知（如直播）时 NaN
    [[nodiscard]] double start_seconds() const;     // 未知时 0
    // 时长已知才允许跳转；直播流不能跳
    [[nodiscard]] bool seekable() const;
    [[nodiscard]] bool network() const noexcept { return network_; }

    [[nodiscard]] std::string metadata(const char* key) const;  // 容器元数据（title/artist/album…），没有为空
    [[nodiscard]] std::string format_name() const;              // 容器格式全名
    [[nodiscard]] std::int64_t bit_rate() const;                // 总码率 bps，未知为 0

    // av_read_frame 的薄包装：0 成功，AVERROR_EOF 结束，其它负值出错
    int read(AVPacket* packet);
    [[nodiscard]] bool io_error() const;

    // 跳转到 target 秒（媒体绝对时间），[min, max] 为允许落点范围
    int seek(double target, double min, double max);

    // 让阻塞中的网络读取尽快返回，停止播放时调用
    void interrupt() noexcept { interrupted_.store(true, std::memory_order_relaxed); }
    // 有跳转在排队：让正在等网络数据的读取尽快返回（read 返回 AVERROR_EXIT），读线程好马上去跳转，
    // 不用等一个下得很慢的分片下完。和 interrupt() 不同，读线程处理跳转前用 clear_seek_interrupt() 清掉，之后照常读
    void interrupt_for_seek() noexcept { seek_interrupted_.store(true, std::memory_order_relaxed); }
    void clear_seek_interrupt() noexcept { seek_interrupted_.store(false, std::memory_order_relaxed); }

    [[nodiscard]] std::string describe() const;  // 打印用的概要信息

private:
    struct CustomIo;  // 把 ByteSource 接到 FFmpeg 上的那层（见 demuxer.cpp）
    struct CachedHttpIo;  // 直接打开的网络视频：下过的内容留在内存里，拖进度条不用重下（见 demuxer.cpp）

    // 两个构造函数共用的部分：分配上下文、装中断回调、打开、读流信息。pb 非空时用自定义数据源
    void open_input(const std::string& url, AVIOContext* pb, AVDictionary* options);
    static int interrupt_callback(void* opaque);
    // FFmpeg 打开嵌套连接（HLS 的每个分片、密钥）时走这里：预下载列表里的分片从内存读（见 segment_prefetcher.h），
    // 别的补上超时、断线重连，再交给 FFmpeg 原来的实现
    static int io_open(AVFormatContext* s, AVIOContext** pb, const char* url, int flags, AVDictionary** options);
    // 关嵌套连接：从内存读的那种由这里释放，别的交给 FFmpeg 原来的实现
    static int io_close2(AVFormatContext* s, AVIOContext* pb);
    struct PrefetchedIo;  // 从预下载的内存里读一个分片的那层（见 demuxer.cpp）
    // 分片预下载：数据源是去广告后的 m3u8 时，向它要（第一次打开分片时要一次）；别的情况为空
    [[nodiscard]] SegmentPrefetcher* segment_prefetcher();

    // 声明顺序有讲究：io_、http_io_ 必须比 ctx_ 后析构（ctx_ 关闭时还会用到自定义数据源）；
    // prefetcher_ 也要比 ctx_ 后析构（ctx_ 关闭时会关掉还开着的分片，那时还要用到它）
    std::unique_ptr<CustomIo> io_;
    std::unique_ptr<CachedHttpIo> http_io_;
    std::shared_ptr<SegmentPrefetcher> prefetcher_;
    bool prefetcher_checked_ = false;  // 已经看过要不要建预下载（只看一次）
    av::FormatContextPtr ctx_;
    std::shared_ptr<const std::atomic<bool>> cancel_;
    std::atomic<bool> interrupted_{false};
    std::atomic<bool> seek_interrupted_{false};  // 见 interrupt_for_seek()
    bool network_ = false;
    int audio_index_ = -1;
    int video_index_ = -1;
    decltype(AVFormatContext::io_open) default_io_open_ = nullptr;      // FFmpeg 原来的 io_open（见 io_open）
    decltype(AVFormatContext::io_close2) default_io_close2_ = nullptr;  // FFmpeg 原来的 io_close2
};

}  // namespace mp
