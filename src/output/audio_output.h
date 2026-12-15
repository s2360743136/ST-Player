#pragma once

#include <cstddef>
#include <functional>
#include <span>

struct SDL_AudioStream;

namespace mp {

// 基于 SDL3 音频流的声音输出，输入固定为 F32 交错立体声。
// SDL 在自己的音频线程里通过 PullCallback 要数据；采样率和声卡不一致时 SDL 内部负责转换。
class AudioOutput {
public:
    // 声卡需要更多数据时调用（在 SDL 音频线程里），参数是还需要的字节数，
    // 回调里应调用 write() 提供数据，给不够时 SDL 会补静音。
    using PullCallback = std::function<void(int bytes_needed)>;

    // 打开默认播放设备，失败抛 std::runtime_error
    AudioOutput(int sample_rate, PullCallback pull);
    ~AudioOutput();

    AudioOutput(const AudioOutput&) = delete;
    AudioOutput& operator=(const AudioOutput&) = delete;

    void write(std::span<const std::byte> data);

    // 丢弃还没播出去的数据（seek 时调用，避免先听到一小段旧声音）
    void clear();

    void pause();
    void resume();
    void set_gain(float gain);  // 0.0 静音，1.0 原始音量

    // 已写入但还没真正从喇叭出来的时长（秒）：流里排队的数据 + 设备缓冲区
    [[nodiscard]] double latency_seconds() const;
    [[nodiscard]] int queued_bytes() const;
    [[nodiscard]] int bytes_per_second() const noexcept { return bytes_per_second_; }

private:
    static void on_audio(void* userdata, SDL_AudioStream* stream, int additional, int total);

    SDL_AudioStream* stream_ = nullptr;
    PullCallback pull_;
    int bytes_per_second_ = 0;
    double device_buffer_seconds_ = 0.0;
};

}  // namespace mp
