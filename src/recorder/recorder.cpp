#include "recorder/recorder.h"

#if defined(_WIN32)
#include <windows.h>
#endif

#include <algorithm>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <format>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <vector>

#include "core/audio_timeline.h"
#include "core/bounded_queue.h"
#include "core/log.h"
#include "recorder/audio_capture.h"
#include "recorder/media_writer.h"
#include "recorder/screen_capture.h"
#include "recorder/win_util.h"

namespace mp {

namespace {

constexpr std::int64_t kUnitsPerSecond = 10'000'000;  // QPC 时间戳的单位是 100 纳秒
constexpr int kSampleRate = AudioCapture::kSampleRate;
constexpr int kChannels = AudioCapture::kChannels;
// 混音要等各路数据都到齐：WASAPI 每 10ms 左右交一包，留 150ms 足够
constexpr std::int64_t kMixLatencyFrames = kSampleRate * 150 / 1000;
constexpr auto kMixInterval = std::chrono::milliseconds(20);
// 时间戳抖动容差 20ms：差这么多以内当作连续数据，不插静音
constexpr std::int64_t kJitterToleranceFrames = kSampleRate * 20 / 1000;
constexpr std::size_t kFrameQueueSize = 4;      // 画面编码队列：满了就丢帧，不拖慢抓屏
constexpr std::size_t kMaxPooledBuffers = 8;    // 缓冲池最多留几块帧缓冲
// 码率：每像素每帧的比特数，录屏内容（大片静止、文字多）0.08 就很清楚
constexpr double kBitsPerPixel = 0.08;
constexpr std::int64_t kMinBitRate = 1'500'000;
constexpr std::int64_t kMaxBitRate = 40'000'000;

// 时间（100ns）-> 时间轴上的采样帧序号
std::int64_t to_frame_index(std::int64_t elapsed_100ns) { return elapsed_100ns * kSampleRate / kUnitsPerSecond; }

// 抓到的一帧画面。end 为 true 是"后面没有了"的标记，编码线程收到就收尾
struct CapturedFrame {
    std::vector<std::uint8_t> pixels;
    std::int64_t pts = 0;
    bool end = false;
};

// 帧缓冲池：一帧 2560x1440 就有 14MB，每秒 30 次申请释放会频繁缺页，所以循环使用
class BufferPool {
public:
    explicit BufferPool(std::size_t bytes) : bytes_(bytes) {}

    std::vector<std::uint8_t> take() {
        std::lock_guard lock(mutex_);
        if (free_.empty()) {
            return std::vector<std::uint8_t>(bytes_);
        }
        std::vector<std::uint8_t> buffer = std::move(free_.back());
        free_.pop_back();
        return buffer;
    }

    void give_back(std::vector<std::uint8_t>&& buffer) {
        std::lock_guard lock(mutex_);
        if (free_.size() < kMaxPooledBuffers && buffer.size() == bytes_) {
            free_.push_back(std::move(buffer));
        }
    }

private:
    std::size_t bytes_;
    std::mutex mutex_;
    std::vector<std::vector<std::uint8_t>> free_;
};

// 高精度等待：Windows 下使用高分辨率 WaitableTimer；macOS/Linux 直接用 steady_clock 纳秒级休眠
class PreciseWaiter {
public:
#if defined(_WIN32)
    PreciseWaiter() {
        timer_ = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
        if (timer_ == nullptr) {
            timer_ = CreateWaitableTimerExW(nullptr, nullptr, 0, TIMER_ALL_ACCESS);
        }
    }
    ~PreciseWaiter() {
        if (timer_ != nullptr) {
            CloseHandle(timer_);
        }
    }
#else
    PreciseWaiter() = default;
    ~PreciseWaiter() = default;
#endif
    PreciseWaiter(const PreciseWaiter&) = delete;
    PreciseWaiter& operator=(const PreciseWaiter&) = delete;

    // 等到 deadline（win::qpc_now_100ns 的时间）
    void wait_until(std::int64_t deadline_100ns) const {
        const std::int64_t remaining = deadline_100ns - win::qpc_now_100ns();
        if (remaining <= 0) {
            return;
        }
#if defined(_WIN32)
        if (timer_ == nullptr) {
            Sleep(static_cast<DWORD>(remaining / 10'000));
            return;
        }
        LARGE_INTEGER due;
        due.QuadPart = -remaining;  // 负数表示相对时间
        if (SetWaitableTimer(timer_, &due, 0, nullptr, nullptr, FALSE)) {
            WaitForSingleObject(timer_, INFINITE);
        }
#else
        std::this_thread::sleep_for(std::chrono::nanoseconds(remaining * 100));
#endif
    }

#if defined(_WIN32)
private:
    HANDLE timer_ = nullptr;
#endif
};

// 在一个多线程套间（MTA）的临时线程里执行 fn 并等它结束，异常原样抛回。
// Media Foundation 编码器（h264_mf、mp3_mf）不能在单线程套间里创建和收尾（FFmpeg 会报
// "COM must not be in STA mode"），而调用 Recorder 的 Qt 主线程恰好是单线程套间。
template <typename F>
void run_in_mta(F&& fn) {
    std::exception_ptr error;
    std::thread worker([&] {
        win::ComScope com;
        try {
            fn();
        } catch (...) {
            error = std::current_exception();
        }
    });
    worker.join();
    if (error) {
        std::rethrow_exception(error);
    }
}

// 一路声音的时间轴，采集线程写、混音线程读，自带锁
struct AudioTrack {
    std::mutex mutex;
    AudioTimeline timeline{kChannels, kJitterToleranceFrames};
};

}  // namespace

const char* file_extension(AudioFileFormat format) {
    switch (format) {
        case AudioFileFormat::M4A:
            return "m4a";
        case AudioFileFormat::MP3:
            return "mp3";
        case AudioFileFormat::WAV:
            return "wav";
        case AudioFileFormat::FLAC:
            return "flac";
    }
    return "m4a";
}

std::vector<ScreenInfo> list_screens() {
    try {
        return enumerate_screens();
    } catch (const std::exception& e) {
        log_warn("枚举显示器失败：{}", e.what());
        return {};
    }
}

class Recorder::Impl {
public:
    explicit Impl(RecordOptions options) : options_(std::move(options)) {
        if (!options_.record_screen && !options_.system_audio && !options_.microphone) {
            throw std::runtime_error("请至少选择一个声音来源");
        }
        options_.fps = std::clamp(options_.fps, 1, 120);
        try {
            open();
        } catch (...) {
            // 打开失败时删掉可能已经创建的空文件
            close_sources();
            release_writer();
            std::error_code ec;
            std::filesystem::remove(std::filesystem::path(std::u8string(options_.output_path.begin(),
                                                                        options_.output_path.end())),
                                    ec);
            throw;
        }
    }

    ~Impl() {
        try {
            stop();
        } catch (const std::exception& e) {
            log_error("停止录制失败：{}", e.what());
        }
        release_writer();
    }

    void start() {
        if (started_) {
            return;
        }
        started_ = true;
        running_ = true;
        start_time_ = win::qpc_now_100ns();
        for (auto& source : audio_sources_) {
            source->start();
        }
        if (screen_) {
            video_capture_thread_ = std::thread([this] {
                guarded("抓屏", [this] { capture_video(); });
                // 不管正常结束还是出错，都要送出结束标记，否则编码线程会一直等下去。
                // 编码线程已经因出错退出时队列是关闭的，push 立即返回，不会卡住
                CapturedFrame end;
                end.end = true;
                queue_.push(std::move(end));
            });
            video_encode_thread_ = std::thread([this] {
                win::ComScope com;  // h264_mf 要求在多线程套间里使用
                guarded("画面编码", [this] { encode_video(); });
                queue_.close();  // 不再取帧了：关掉队列，抓屏线程放东西时不会因为队列满而卡住
            });
        }
        if (!audio_sources_.empty()) {
            audio_thread_ = std::thread([this] {
                win::ComScope com;  // mp3_mf 要求在多线程套间里使用
                guarded("声音编码", [this] { mix_audio(); });
            });
        }
        log_info("开始录制：{}", options_.output_path);
    }

    void stop() {
        if (!started_ || stopped_) {
            return;
        }
        stopped_ = true;
        stop_time_ = win::qpc_now_100ns();

        // 1. 先停画面：抓屏线程退出时会往队列里放结束标记，编码线程写完剩下的帧再退出
        stop_video_ = true;
        join(video_capture_thread_);
        join(video_encode_thread_);
        // 2. 声音：混音线程把数据一直补到停止那一刻（会多等一小会儿让最后的数据到齐），然后退出
        {
            std::lock_guard lock(audio_mutex_);
            stop_audio_ = true;
        }
        audio_cv_.notify_all();
        join(audio_thread_);
        close_sources();
        // 3. 写文件尾（冲刷 Media Foundation 编码器，必须在多线程套间里）
        run_in_mta([this] { writer_->finish(); });
        running_ = false;
        log_info("录制结束：{}，{:.1f} 秒，{} 帧（丢 {} 帧），{} 字节", options_.output_path,
                 static_cast<double>(stop_time_ - start_time_) / kUnitsPerSecond, frames_.load(), dropped_.load(),
                 writer_->bytes_written());
    }

    [[nodiscard]] bool running() const { return running_ && error().empty(); }

    [[nodiscard]] RecordStats stats() const {
        RecordStats stats;
        if (started_) {
            const std::int64_t end = stopped_ ? stop_time_ : win::qpc_now_100ns();
            stats.seconds = static_cast<double>(end - start_time_) / kUnitsPerSecond;
        }
        stats.bytes = writer_ ? writer_->bytes_written() : 0;
        stats.frames = frames_.load();
        stats.dropped = dropped_.load();
        stats.width = screen_ ? screen_->width() : 0;
        stats.height = screen_ ? screen_->height() : 0;
        return stats;
    }

    [[nodiscard]] std::string error() const {
        std::lock_guard lock(error_mutex_);
        return error_;
    }

    [[nodiscard]] const RecordOptions& options() const { return options_; }

private:
    void open() {
        std::optional<VideoEncodeConfig> video;
        if (options_.record_screen) {
            screen_ = std::make_unique<ScreenCapture>(options_.screen_device, options_.region, options_.draw_cursor);
            const double pixels = static_cast<double>(screen_->width()) * screen_->height();
            const auto bit_rate = static_cast<std::int64_t>(pixels * options_.fps * kBitsPerPixel * options_.quality);
            video = VideoEncodeConfig{screen_->width(), screen_->height(), options_.fps,
                                      std::clamp(bit_rate, kMinBitRate, kMaxBitRate)};
            pool_ = std::make_unique<BufferPool>(static_cast<std::size_t>(screen_->width()) * screen_->height() * 4);
        }

        // 声音来源：每一路一条时间轴，采集回调按时间戳把数据放到对应位置
        auto add_source = [this](AudioSource source) {
            auto track = std::make_unique<AudioTrack>();
            AudioTrack* raw = track.get();
            audio_sources_.push_back(std::make_unique<AudioCapture>(
                source, [this, raw](const float* data, int frames, std::int64_t qpc) {
                    const std::int64_t index = to_frame_index(qpc - start_time_);
                    std::lock_guard lock(raw->mutex);
                    raw->timeline.write(index, data, frames);
                },
                [this](const std::string& message) { fail(message); }));
            tracks_.push_back(std::move(track));
        };
        if (options_.system_audio) {
            add_source(AudioSource::System);
        }
        if (options_.microphone) {
            add_source(AudioSource::Microphone);
        }

        std::optional<AudioEncodeConfig> audio;
        if (!audio_sources_.empty()) {
            // 录屏的声音固定用 AAC（MP4 标配），只录声音时按用户选的格式
            audio = AudioEncodeConfig{options_.record_screen ? AudioFileFormat::M4A : options_.audio_format,
                                      kSampleRate, kChannels};
        }
        // 编码器要在多线程套间里创建（见 run_in_mta）
        run_in_mta([&] { writer_ = std::make_unique<MediaWriter>(options_.output_path, video, audio); });
    }

    // 编码器同样在多线程套间里释放
    void release_writer() noexcept {
        if (!writer_) {
            return;
        }
        try {
            run_in_mta([this] { writer_.reset(); });
        } catch (...) {
            writer_.reset();
        }
    }

    void close_sources() {
        for (auto& source : audio_sources_) {
            source->stop();
        }
    }

    // 后台线程统一的异常处理：记下原因并让其它线程尽快停下
    template <typename F>
    void guarded(const char* name, F&& body) {
        try {
            body();
        } catch (const std::exception& e) {
            log_error("{}线程出错：{}", name, e.what());
            fail(std::format("{}出错：{}", name, e.what()));
        }
    }

    void fail(const std::string& message) {
        {
            std::lock_guard lock(error_mutex_);
            if (error_.empty()) {
                error_ = message;
            }
        }
        stop_video_ = true;
    }

    // ---------------------------------------------------------------- 画面
    void capture_video() {
        PreciseWaiter waiter;
        const std::int64_t period = kUnitsPerSecond / options_.fps;
        std::int64_t next_pts = 0;
        while (!stop_video_) {
            waiter.wait_until(start_time_ + next_pts * period);
            if (stop_video_) {
                break;
            }
            // 按真实时间算这是第几帧：抓屏或系统调度慢了就跳号（丢帧），保证画面不会越录越慢
            const std::int64_t elapsed = win::qpc_now_100ns() - start_time_;
            const std::int64_t pts = std::max(next_pts, elapsed / period);
            dropped_ += pts - next_pts;

            CapturedFrame frame;
            frame.pixels = pool_->take();
            screen_->grab(frame.pixels.data());
            frame.pts = pts;
            if (queue_.try_push(frame)) {
                ++frames_;
            } else {
                ++dropped_;  // 编码跟不上：丢掉这一帧，不拖慢抓屏
                pool_->give_back(std::move(frame.pixels));
            }
            next_pts = pts + 1;
        }
    }

    void encode_video() {
        while (std::optional<CapturedFrame> frame = queue_.pop()) {
            if (frame->end) {
                break;
            }
            if (error().empty()) {
                writer_->write_video(frame->pixels.data(), screen_->width(), screen_->height(), frame->pts);
            }
            pool_->give_back(std::move(frame->pixels));
        }
    }

    // ---------------------------------------------------------------- 声音
    void mix_audio() {
        std::int64_t mixed = 0;  // 已经混好并送去编码的帧数
        std::vector<float> buffer;
        while (true) {
            bool final_round = false;
            {
                std::unique_lock lock(audio_mutex_);
                audio_cv_.wait_for(lock, kMixInterval, [this] { return stop_audio_; });
                final_round = stop_audio_;
            }
            std::int64_t target = to_frame_index(win::qpc_now_100ns() - start_time_) - kMixLatencyFrames;
            if (final_round) {
                // 停止时一直补到停止那一刻。先等一个"延迟"的时间，让最后那点数据到齐
                std::this_thread::sleep_for(std::chrono::milliseconds(kMixLatencyFrames * 1000 / kSampleRate));
                target = to_frame_index(stop_time_ - start_time_);
            }
            if (target > mixed) {
                const std::int64_t frames = target - mixed;
                buffer.assign(static_cast<std::size_t>(frames * kChannels), 0.0f);
                for (auto& track : tracks_) {
                    std::lock_guard lock(track->mutex);
                    track->timeline.mix_into(mixed, frames, buffer.data());
                    track->timeline.discard_before(target);
                }
                // 两路声音相加可能超过满幅，削到 [-1, 1] 防止爆音变成刺耳的回绕
                for (float& sample : buffer) {
                    sample = std::clamp(sample, -1.0f, 1.0f);
                }
                if (error().empty()) {
                    writer_->write_audio(buffer.data(), static_cast<int>(frames));
                }
                mixed = target;
            }
            if (final_round) {
                return;
            }
        }
    }

    static void join(std::thread& thread) {
        if (thread.joinable()) {
            thread.join();
        }
    }

    RecordOptions options_;
    std::unique_ptr<ScreenCapture> screen_;
    std::vector<std::unique_ptr<AudioTrack>> tracks_;
    std::vector<std::unique_ptr<AudioCapture>> audio_sources_;
    std::unique_ptr<MediaWriter> writer_;
    std::unique_ptr<BufferPool> pool_;
    BoundedQueue<CapturedFrame> queue_{kFrameQueueSize};

    std::thread video_capture_thread_;
    std::thread video_encode_thread_;
    std::thread audio_thread_;
    std::atomic<bool> stop_video_{false};
    std::mutex audio_mutex_;
    std::condition_variable audio_cv_;
    bool stop_audio_ = false;  // 受 audio_mutex_ 保护

    std::int64_t start_time_ = 0;
    std::int64_t stop_time_ = 0;
    bool started_ = false;
    bool stopped_ = false;
    std::atomic<bool> running_{false};
    std::atomic<std::int64_t> frames_{0};
    std::atomic<std::int64_t> dropped_{0};

    mutable std::mutex error_mutex_;
    std::string error_;
};

Recorder::Recorder(RecordOptions options) : impl_(std::make_unique<Impl>(std::move(options))) {}

Recorder::~Recorder() = default;

void Recorder::start() { impl_->start(); }

void Recorder::stop() { impl_->stop(); }

bool Recorder::running() const { return impl_->running(); }

RecordStats Recorder::stats() const { return impl_->stats(); }

std::string Recorder::error() const { return impl_->error(); }

const RecordOptions& Recorder::options() const { return impl_->options(); }

}  // namespace mp
