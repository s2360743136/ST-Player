#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <string>

#include "recorder/recorder.h"

namespace mp {

struct VideoEncodeConfig {
    int width = 0;   // 必须是偶数
    int height = 0;
    int fps = 30;
    std::int64_t bit_rate = 0;
};

struct AudioEncodeConfig {
    AudioFileFormat format = AudioFileFormat::M4A;  // 录屏时用 M4A（即 AAC）
    int sample_rate = 48000;                        // 输入采样率，和输出一致
    int channels = 2;
};

// 把采集到的画面和声音编码并写成文件：
//   视频 H.264（Windows 自带的 Media Foundation 编码器，不可用时退回 MPEG-4）
//   音频 AAC / MP3 / FLAC / PCM，按文件格式选择
// 封装格式由文件扩展名决定（.mp4 / .m4a / .mp3 / .wav / .flac）。
// 线程约定：write_video 和 write_audio 可以分别在两个线程里调用，finish 要在它们都停下后调用。
class MediaWriter {
public:
    MediaWriter(const std::string& path, const std::optional<VideoEncodeConfig>& video,
                const std::optional<AudioEncodeConfig>& audio);
    ~MediaWriter();

    MediaWriter(const MediaWriter&) = delete;
    MediaWriter& operator=(const MediaWriter&) = delete;

    // 写一帧画面：BGRA 紧凑排列；尺寸和编码尺寸不同时会自动缩放；pts 以 1/fps 秒为单位
    void write_video(const std::uint8_t* bgra, int width, int height, std::int64_t pts);
    // 写一段声音：交错 float，接在上一段后面
    void write_audio(const float* samples, int frames);
    // 冲刷编码器、写文件尾并关闭文件；之后不能再写。重复调用无害
    void finish();

    [[nodiscard]] std::int64_t bytes_written() const;
    [[nodiscard]] std::string video_codec_name() const;  // 实际使用的视频编码器，如 "h264_mf"

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace mp
