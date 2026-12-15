#include "media/audio_resampler.h"

#include <stdexcept>

namespace mp {

namespace {

// 有的文件只写了声道数没写声道布局（order = UNSPEC），给它补一个默认布局，否则 swr 无法下混
AVChannelLayout effective_layout(const AVFrame& frame) {
    AVChannelLayout layout{};
    if (frame.ch_layout.order == AV_CHANNEL_ORDER_UNSPEC) {
        av_channel_layout_default(&layout, frame.ch_layout.nb_channels);
    } else {
        av::check(av_channel_layout_copy(&layout, &frame.ch_layout), "复制声道布局");
    }
    return layout;
}

}  // namespace

AudioResampler::AudioResampler(int output_rate) : output_rate_(output_rate) {
    if (output_rate_ <= 0) {
        throw std::invalid_argument("输出采样率必须大于 0");
    }
}

AudioResampler::~AudioResampler() { av_channel_layout_uninit(&in_layout_); }

void AudioResampler::ensure_context(const AVFrame& frame) {
    AVChannelLayout layout = effective_layout(frame);
    const bool same = swr_ && in_rate_ == frame.sample_rate && in_format_ == frame.format &&
                      av_channel_layout_compare(&in_layout_, &layout) == 0;
    if (same) {
        av_channel_layout_uninit(&layout);
        return;
    }

    AVChannelLayout out_layout{};
    av_channel_layout_default(&out_layout, kChannels);

    SwrContext* raw = nullptr;
    const int ret = swr_alloc_set_opts2(&raw, &out_layout, AV_SAMPLE_FMT_FLT, output_rate_, &layout,
                                        static_cast<AVSampleFormat>(frame.format), frame.sample_rate,
                                        0, nullptr);
    av_channel_layout_uninit(&out_layout);
    av::SwrContextPtr swr(raw);
    if (ret < 0) {
        av_channel_layout_uninit(&layout);
        throw av::Error("创建音频重采样器", ret);
    }
    if (const int init = swr_init(swr.get()); init < 0) {
        av_channel_layout_uninit(&layout);
        throw av::Error("初始化音频重采样器", init);
    }

    swr_ = std::move(swr);
    in_rate_ = frame.sample_rate;
    in_format_ = frame.format;
    av_channel_layout_uninit(&in_layout_);
    in_layout_ = layout;  // 转移所有权，析构时释放
}

std::vector<std::byte> AudioResampler::convert(const AVFrame& frame) {
    ensure_context(frame);

    // 上限估算：包含转换器内部缓存的延迟样本
    const int capacity = av::check(swr_get_out_samples(swr_.get(), frame.nb_samples), "估算输出样本数");
    std::vector<std::byte> buffer(static_cast<std::size_t>(capacity) * kBytesPerFrame);

    uint8_t* out[] = {reinterpret_cast<uint8_t*>(buffer.data())};
    const int converted = av::check(
        swr_convert(swr_.get(), out, capacity, frame.extended_data, frame.nb_samples), "音频重采样");
    buffer.resize(static_cast<std::size_t>(converted) * kBytesPerFrame);
    return buffer;
}

}  // namespace mp
