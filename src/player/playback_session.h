#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <string>

namespace mp {

class ByteSource;
class SessionEngine;
class VideoOutput;

// 打开一个文件时的选项
struct SessionOptions {
    bool want_audio = true;  // 用户没禁用音频，且音频子系统可用
    bool want_video = true;
    // 取消标志（可为空）：在其它线程置位后，正在进行的打开/网络读写会尽快失败返回
    std::shared_ptr<const std::atomic<bool>> cancel;
    // 数据不从 path 读，而是由程序提供（加密文件边读边解密，明文不落盘）。这时 path 只用来显示和记日志；
    // source_name 是原来的文件名（如 "电影.mp4"）：FFmpeg 靠扩展名辅助判断格式，没有标题时也拿它当标题
    std::shared_ptr<ByteSource> source;
    std::string source_name;
    // 地址要先换算才能打开（B 站的一集 "bilibili://video/BV号/cid"：先请求接口拿到真正的视频地址，地址两小时后过期）。
    // 参数是 path 和"要不要放弃"（停止播放、取消打开时为真：尽快抛出异常返回），返回真正的视频地址；
    // 拿不到抛 std::runtime_error（说明是中文）。先在打开的工作线程里调一次；播放中途重新请求被拒（地址过期了）时，
    // 在读数据的线程里再调一次换新地址。为空时 path 本身就是地址
    std::function<std::string(const std::string& path, const std::function<bool()>& canceled)> resolve;
};

// refresh_video() 的结果
struct VideoRefresh {
    double wait = 0.0;         // 建议多少秒后再来
    bool new_picture = false;  // 是否显示了新画面
};

// 打开后得到的媒体信息，给界面显示用
struct MediaInfo {
    std::string source;  // 打开时给的路径或 URL
    std::string title;   // 元数据标题；没有时为文件名或 URL 最后一段
    std::string artist;
    std::string album;
    std::string format;  // 容器格式全名
    double duration = std::numeric_limits<double>::quiet_NaN();  // 秒，未知为 NaN
    std::int64_t bit_rate = 0;                                    // 总码率 bps，未知为 0
    bool network = false;  // 网络地址
    bool live = false;     // 网络流且时长未知（直播），不能拖进度

    std::string video_codec;  // 没有视频时为空
    int width = 0;
    int height = 0;
    double frame_rate = 0.0;
    bool cover_art = false;   // 视频流只是音乐文件的专辑封面

    std::string audio_codec;  // 没有音频时为空
    int sample_rate = 0;
    int channels = 0;
};

// 一次播放会话：打开一个媒体文件并播放它，换文件就换一个会话对象。
// 这是对界面层公开的接口，不含任何 FFmpeg/SDL 类型；实现细节见 session_engine.h。
//
// 线程约定：构造函数可以在工作线程里调用（打开网络地址可能要好几秒，不能卡住界面），
// 其余方法（包括 start）只能在主线程调用。
class PlaybackSession {
public:
    // 打开文件、读取流信息、建解码器，失败抛异常。不碰声卡，线程在 start() 时才启动。
    PlaybackSession(const std::string& path, const SessionOptions& options);
    ~PlaybackSession();

    PlaybackSession(const PlaybackSession&) = delete;
    PlaybackSession& operator=(const PlaybackSession&) = delete;

    // 打开声卡、启动读取/解码线程；start_seconds > 0 时先跳到该位置
    void start(double start_seconds, float gain);

    // 主线程定时调用：把到时间的画面交给 output 显示，同时更新网络缓冲状态
    VideoRefresh refresh_video(VideoOutput& output);

    // 所有数据都已播放完毕
    [[nodiscard]] bool finished() const;
    // 网络流数据不够，暂停等待缓冲中
    [[nodiscard]] bool buffering() const;

    void seek_to(double position_seconds);
    void seek_relative(double delta);
    void set_paused(bool paused);
    [[nodiscard]] bool paused() const;
    void set_gain(float gain);  // 0.0 静音，1.0 原始音量

    [[nodiscard]] double position() const;  // 相对文件开头的秒数
    [[nodiscard]] double duration() const;  // 未知时 NaN
    // 网络点播已经缓存到哪了（相对文件开头的秒数）；本地文件、直播不适用，返回 NaN
    [[nodiscard]] double buffered_position() const;
    [[nodiscard]] bool seekable() const;
    [[nodiscard]] bool has_audio() const;   // start() 之后才准确（声卡可能打不开）
    [[nodiscard]] bool has_video() const;
    [[nodiscard]] const MediaInfo& info() const;

    // --verbose 时周期性打印音画同步统计
    void report_sync_stats(double now);

private:
    std::unique_ptr<SessionEngine> engine_;
};

}  // namespace mp
