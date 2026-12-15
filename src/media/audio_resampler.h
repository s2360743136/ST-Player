#pragma once

#include <cstddef>
#include <vector>

#include "ffmpeg/av.h"

namespace mp {

// 把任意格式的解码音频统一转成 F32 交错立体声。
// 采样率固定为构造时给的值（通常就是源采样率），中途源格式变了会自动重建转换器。
// 声卡实际采样率的适配交给 SDL 音频流完成。
class AudioResampler {
public:
    static constexpr int kChannels = 2;
    static constexpr std::size_t kBytesPerSample = sizeof(float);
    static constexpr std::size_t kBytesPerFrame = kChannels * kBytesPerSample;  // 一个采样点（两个声道）

    explicit AudioResampler(int output_rate);
    ~AudioResampler();

    AudioResampler(const AudioResampler&) = delete;
    AudioResampler& operator=(const AudioResampler&) = delete;

    [[nodiscard]] int output_rate() const noexcept { return output_rate_; }

    // 转换一帧，返回交错的 F32 数据；失败抛 av::Error
    [[nodiscard]] std::vector<std::byte> convert(const AVFrame& frame);

private:
    void ensure_context(const AVFrame& frame);

    int output_rate_;
    av::SwrContextPtr swr_;
    // 记录当前转换器对应的输入格式，变了就重建
    int in_rate_ = 0;
    int in_format_ = -1;
    AVChannelLayout in_layout_{};
};

}  // namespace mp
