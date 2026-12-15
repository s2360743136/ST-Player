#pragma once

#include <atomic>
#include <condition_variable>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

#include "core/bounded_queue.h"
#include "core/clock.h"
#include "ffmpeg/av.h"
#include "media/frames.h"
#include "media/packet_queue.h"
#include "media/video_converter.h"
#include "player/playback_session.h"

namespace mp {

class AudioOutput;
class AudioResampler;
class Decoder;
class Demuxer;
class VideoOutput;

// PlaybackSession 的实现（内部类，含 FFmpeg 类型，界面层不要直接 include）。
// 一次播放会话：一个媒体文件从打开到关闭的全部状态。
// 线程模型（同 ffplay 的经典结构）：
//
//   读线程 ──包──> PacketQueue ──> 音频解码线程 ──AudioChunk──> BoundedQueue ──> SDL 音频回调
//         └─包──> PacketQueue ──> 视频解码线程 ──VideoFrame──> BoundedQueue ──> 主线程 refresh_video()
//
// 音画同步以音频时钟为主：音频回调每次送数据时更新音频时钟，主线程按它决定
// 视频帧是等待、显示还是丢弃。没有音频时用外部时钟（真实时间）驱动视频。
// seek 通过 PacketQueue 的 serial 让旧数据在各环节自然作废，不需要停线程。
//
// 网络流额外有"缓冲"状态：数据断档时自动暂停时钟和声音，攒够一段再继续，
// 避免网速不稳时声音一卡一卡。
class SessionEngine {
public:
    // 可以在工作线程里调用：只做打开文件、读流信息、建解码器，不碰声卡
    SessionEngine(const std::string& path, const SessionOptions& options);
    ~SessionEngine();

    SessionEngine(const SessionEngine&) = delete;
    SessionEngine& operator=(const SessionEngine&) = delete;

    void start(double start_seconds, float gain);

    // 主线程定时调用：更新缓冲状态，把到时间的画面交给 output 显示
    VideoRefresh refresh_video(VideoOutput& output);

    [[nodiscard]] bool finished() const;
    [[nodiscard]] bool buffering() const noexcept { return stalled_; }

    void seek_to(double position_seconds);
    void seek_relative(double delta);
    void set_paused(bool paused);
    [[nodiscard]] bool paused() const noexcept { return paused_; }
    void set_gain(float gain);

    [[nodiscard]] double position() const;  // 相对文件开头的秒数
    [[nodiscard]] double duration() const noexcept { return duration_; }
    // 网络点播已经缓存到哪了（相对文件开头的秒数，进度条上画出来）；本地文件、直播不适用，返回 NaN
    [[nodiscard]] double buffered_position() const;
    [[nodiscard]] bool seekable() const;
    [[nodiscard]] bool has_audio() const { return audio_decoder_ != nullptr && audio_out_ != nullptr; }
    [[nodiscard]] bool has_video() const { return video_decoder_ != nullptr; }
    [[nodiscard]] const MediaInfo& info() const noexcept { return info_; }

    void report_sync_stats(double now);

private:
    void open_audio();
    void open_video();
    void fill_info(const std::string& path);
    void stop_threads();

    // 读线程
    void read_loop();
    void perform_seek(double target, double min, double max);
    void push_cover_art();
    [[nodiscard]] bool packet_queues_full() const;
    // 网络点播按"往前缓存了多少秒"决定读多少；直播、本地文件还是按包数
    [[nodiscard]] bool read_ahead_by_time() const noexcept { return network_ && !info_.live; }
    // 读到的数据比播放位置超前多少秒；还不知道（没读到带时间戳的包）时 NaN
    [[nodiscard]] double buffered_ahead() const;
    // 音频、视频都读到了哪（两路里少的那个，媒体绝对时间）；有一路还没读到带时间戳的包时 NaN
    [[nodiscard]] double read_end() const;
    // 跳转后两路都从目标位置重新算
    void reset_read_end(double absolute) noexcept;

    // 解码线程的输出
    bool on_audio_frame(AVFrame& frame, int serial);
    bool on_video_frame(AVFrame& frame, int serial);

    // SDL 音频线程
    void on_audio_needed(int bytes_needed);

    // 主线程
    [[nodiscard]] double master_clock() const;
    void display(VideoFrame& frame, int serial, VideoOutput& output);
    void update_buffering();
    [[nodiscard]] bool starving() const;      // 主时钟依赖的那一路已经没有数据了
    [[nodiscard]] bool buffer_ready() const;  // 缓冲够了，可以继续播
    [[nodiscard]] bool halted() const noexcept { return paused_ || stalled_; }
    void apply_pause_state();                 // 按"用户暂停 或 缓冲中"统一设置时钟和声卡

    std::unique_ptr<Demuxer> demuxer_;
    SessionOptions options_;
    MediaInfo info_;
    double start_time_ = 0.0;
    double duration_;
    bool cover_art_ = false;  // 视频流只是一张专辑封面
    bool network_ = false;

    PacketQueue audio_packets_;
    PacketQueue video_packets_;
    BoundedQueue<AudioChunk> audio_chunks_;
    BoundedQueue<VideoFrame> video_frames_;

    // 解码相关（只在各自解码线程里访问）
    std::unique_ptr<Decoder> audio_decoder_;
    std::unique_ptr<Decoder> video_decoder_;
    std::unique_ptr<AudioResampler> resampler_;
    VideoConverter converter_;
    AVRational audio_time_base_{1, 1};
    AVRational video_time_base_{1, 1};
    int audio_rate_ = 0;                    // 送给声卡的采样率（= 源采样率）
    double nominal_frame_duration_ = 0.04;  // 由帧率推出的帧时长，帧里没带 duration 时兜底
    double next_audio_pts_;                 // 音频帧没有时间戳时按上一帧往后推
    int next_audio_pts_serial_ = -1;

    std::unique_ptr<AudioOutput> audio_out_;

    // 时钟
    Clock audio_clock_;
    Clock external_clock_;
    // 以下两个只在 SDL 音频线程里读写
    double audio_written_end_pts_;  // 已写入 SDL 的数据末尾对应的媒体时间
    int audio_written_serial_ = -1;

    // 读线程与控制
    std::thread read_thread_;
    std::atomic<bool> quit_{false};
    std::atomic<bool> eof_{false};
    std::mutex read_mutex_;
    std::condition_variable read_cv_;
    struct SeekRequest {
        double target;
        double min;
        double max;
    };
    std::optional<SeekRequest> seek_request_;  // 受 read_mutex_ 保护
    bool threads_started_ = false;
    // 读线程读到的音频、视频各自最后一个包的结束时间（媒体绝对时间），跳转时重置成目标位置。
    // 缓存进度、往前读得够不够都按两路里少的那一路算（read_end）：跳转后 HLS 往往先来一串视频包，
    // 按多的那路算会以为缓存够了，恢复播放后声音没数据又马上卡住
    std::atomic<double> audio_read_end_{std::numeric_limits<double>::quiet_NaN()};
    std::atomic<double> video_read_end_{std::numeric_limits<double>::quiet_NaN()};
    // 主线程每次刷新时记下的播放位置（相对秒数）：读线程据此判断往前读得够不够，不用去碰主线程的状态
    std::atomic<double> play_position_{0.0};
    // 最近一次跳转的目标（相对秒数）。跳转刚发出、读线程还没真正跳的那一下，主线程还在显示旧画面，
    // play_position_ 会被写回跳转前的位置；往后跳时它比目标小，算出来的"已缓存"就虚高了，
    // 读线程以为够了不读、播放这边又没数据，两边互相等。算缓存时播放位置取它俩里大的
    std::atomic<double> seek_floor_{0.0};

    // 主线程状态
    std::optional<VideoFrame> pending_frame_;  // 已取出但还没到显示时间的帧
    int displayed_serial_ = -1;                // 最近显示的画面属于哪个 serial
    double last_position_ = 0.0;               // 时钟暂时无效（刚 seek）时显示的进度
    bool paused_ = false;                      // 用户暂停
    bool stalled_ = false;                     // 网络缓冲中（自动暂停）
    bool rebuffering_ = false;                 // 这次缓冲是播放途中卡住的（要多攒一些才继续），不是刚打开、刚跳转

    // 同步统计
    double sync_diff_sum_ = 0.0;  // 显示时刻"帧时间戳 - 主时钟"的累计值，负数表示画面偏晚
    double sync_diff_worst_ = 0.0;
    int sync_samples_ = 0;
    int frames_dropped_ = 0;
    double sync_report_at_ = 0.0;
};

}  // namespace mp
